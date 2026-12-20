// fix29 A组主机测试: GPS 跳点门控 (速度门 + HDOP 门 + 候选重建锚点)
// + 轨迹 600 点满后抽稀续记。
// 不是镜像: 直接 #include 真实 gauge/sensors.cpp 编译运行, 喂合成
// NMEA (GGA+RMC, 带真校验和) 驱动 gpsTask(), 断言 tripKm/轨迹。
// 桩头 (Arduino.h / driver/gpio.h / config.h) 由 run_tests.sh 生成
// 到 /tmp/fix29a-stub 并以 -I 置于 gauge 目录之前; 手工编译见
// run_tests.sh 中 test_fix29a 一节。坐标为合成测试坐标 (北向位移),
// 非真实行车数据。
#include <cstdio>
#include <cstdint>
#include <cstring>
#include <cstdlib>
#include <cmath>
#include <fstream>
#include <sstream>
#include <string>
#include <Arduino.h>  // /tmp 桩头: 可控 millis + 串口队列

uint32_t g_testMs = 1000000;
TestSerial Serial, Serial0;

#include "sensors.cpp"  // 真实固件源码 (含 trackAdd/gpsTask)

VehicleData g_vd;
RunMode g_mode = MODE_NORMAL;

static int g_pass = 0, g_fail = 0;
#define CHECK(cond, msg) do { \
  if (cond) { g_pass++; } \
  else { g_fail++; printf("FAIL: %s (line %d) tripKm=%.4f trackN=%u\n", \
                          msg, __LINE__, g_vd.tripKm, g_trackN); } \
} while (0)
static bool nearM(float km, double m, double tolM) {
  return fabs(km * 1000.0 - m) <= tolM;
}

// ---- 合成 NMEA ----
static const double kBaseLat = 22.0, kBaseLon = 108.0;
static double latAt(double northM) {  // haversine R=6371km: 1deg=111194.93m
  return kBaseLat + northM / 111194.9266;
}
static std::string nmeaLat(double lat) {
  int deg = (int)lat;
  double min = (lat - deg) * 60.0;
  char buf[32];
  snprintf(buf, sizeof buf, "%02d%08.5f", deg, min);
  return buf;
}
static std::string nmeaLon(double lon) {
  int deg = (int)lon;
  double min = (lon - deg) * 60.0;
  char buf[32];
  snprintf(buf, sizeof buf, "%03d%08.5f", deg, min);
  return buf;
}
static std::string withChecksum(const std::string& body) {
  uint8_t cs = 0;
  for (char c : body) cs ^= (uint8_t)c;
  char tail[8];
  snprintf(tail, sizeof tail, "*%02X\r\n", cs);
  return "$" + body + tail;
}
// 一笔定位: 先 GGA (HDOP) 后 RMC (坐标/速度), 时钟前进 dtMs。
// hdop < 0 表示本笔不发 GGA (HDOP 保持原状态/无效)。
static void feedFix(double northM, float speedKmh, float hdop,
                    uint32_t dtMs = 1000) {
  g_testMs += dtMs;
  double lat = latAt(northM);
  if (hdop >= 0) {
    char body[160];
    snprintf(body, sizeof body, "GNGGA,120000.00,%s,N,%s,E,1,13,%.2f,100.0,M,,M,,",
             nmeaLat(lat).c_str(), nmeaLon(kBaseLon).c_str(), hdop);
    Serial0.in += withChecksum(body);
  }
  char body[192];
  snprintf(body, sizeof body, "GNRMC,120000.00,A,%s,N,%s,E,%.2f,0.0,141226,,,A",
           nmeaLat(lat).c_str(), nmeaLon(kBaseLon).c_str(),
           speedKmh / 1.852);
  Serial0.in += withChecksum(body);
  gpsTask();
}
static void resetTrip(float obdSpeedKmh) {
  trackClear();
  g_vd = VehicleData();
  g_vd.speed = obdSpeedKmh;
  g_mode = MODE_NORMAL;
  Serial0.in.clear();
  Serial0.pos = 0;
  g_testMs += 100000;  // 跳过轨迹 5 秒节流/HDOP 新鲜度等旧时钟状态
}

int main(int argc, char** argv) {
  std::string gauge = argc > 1 ? argv[1] : ".";
  // 门控参数钉死 (改参数须同步改测试预期)
  CHECK(GPS_STEP_MAX_SPEED_MPS == 60.0, "max step speed 60m/s");
  CHECK(GPS_STEP_MARGIN_M == 30.0, "step margin 30m");
  CHECK(GPS_HDOP_MAX_FOR_TRIP == 5.0f, "hdop gate 5.0");
  CHECK(GPS_JUMP_REANCHOR_MS == 4000, "reanchor 4s");

  // 1) 正常行驶 + HDOP 无效不否决: 无 GGA, 10m/s x5 = 50m
  resetTrip(36);
  feedFix(0, 36, -1);
  for (int i = 1; i <= 5; i++) feedFix(i * 10, 36, -1);
  CHECK(nearM(g_vd.tripKm, 50, 1.5), "normal 50m counted, no-HDOP ok");

  // 2) 单笔尖峰跳点 1000m 后跳回: 不计跳出、不计跳回, 真实位移照计
  resetTrip(36);
  feedFix(0, 36, 1.0f);
  for (int i = 1; i <= 5; i++) feedFix(i * 10, 36, 1.0f);  // 到 50m
  feedFix(1050, 36, 1.0f);                                  // 跳点
  CHECK(nearM(g_vd.tripKm, 50, 1.5), "spike jump not counted");
  feedFix(60, 36, 1.0f);                                    // 跳回真实轨迹
  CHECK(nearM(g_vd.tripKm, 60, 1.5), "return counted once, anchor clean");
  feedFix(70, 36, 1.0f);
  CHECK(nearM(g_vd.tripKm, 70, 1.5), "normal resumes after spike");

  // 3) 小跳点持续偏移 100m: 速度门间隔变长后本会"追上", 候选机制
  //    必须拦住不计; 满 4 秒重建锚点后真实位移恢复计数
  resetTrip(36);
  feedFix(0, 36, 1.0f);
  feedFix(10, 36, 1.0f);
  feedFix(20, 36, 1.0f);
  for (int i = 0; i < 6; i++) feedFix(120 + i * 10, 36, 1.0f);  // 偏移后继续开
  CHECK(g_vd.tripKm * 1000.0 < 60.0, "persistent 100m offset not counted");
  CHECK(g_vd.tripKm * 1000.0 > 20.0, "counting resumed after reanchor");

  // 4) 大跳点持续偏移 1000m 后继续开: 跳距永不入账, 重建后恢复
  resetTrip(36);
  feedFix(0, 36, 1.0f);
  feedFix(10, 36, 1.0f);
  feedFix(20, 36, 1.0f);
  for (int i = 0; i < 8; i++) feedFix(1020 + i * 10, 36, 1.0f);
  CHECK(g_vd.tripKm * 1000.0 < 80.0, "persistent 1000m offset not counted");
  CHECK(g_vd.tripKm * 1000.0 > 20.0, "resumed after big-offset reanchor");

  // 5) HDOP 门: >5 不计且不污染锚点, 恢复后按锚点弦长计; =5 放行
  resetTrip(36);
  feedFix(0, 36, 1.0f);
  feedFix(10, 36, 1.0f);
  feedFix(20, 36, 1.0f);
  feedFix(30, 36, 9.9f);
  feedFix(40, 36, 9.9f);
  feedFix(50, 36, 9.9f);
  CHECK(nearM(g_vd.tripKm, 20, 1.5), "HDOP>5 steps not counted");
  feedFix(60, 36, 1.0f);
  CHECK(nearM(g_vd.tripKm, 60, 2.0), "HDOP recovery counts chord from anchor");
  feedFix(70, 36, 5.0f);
  CHECK(nearM(g_vd.tripKm, 70, 2.0), "HDOP==5 allowed");
  feedFix(80, 36, 5.1f);
  CHECK(nearM(g_vd.tripKm, 70, 2.0), "HDOP 5.1 rejected");

  // 6) 首笔定位 HDOP 差: 不建锚点; 恢复后首笔只建锚点不补计
  resetTrip(36);
  feedFix(0, 36, 9.9f);
  feedFix(10, 36, 9.9f);
  feedFix(20, 36, 1.0f);
  CHECK(nearM(g_vd.tripKm, 0, 0.5), "bad-HDOP start builds no anchor");
  feedFix(30, 36, 1.0f);
  CHECK(nearM(g_vd.tripKm, 10, 1.5), "counting starts from good anchor");

  // 7) 静止跳点不跟随污染锚点; 跳回后起步按真实锚点计
  resetTrip(0);
  feedFix(0, 0, 1.0f);
  feedFix(3, 0, 1.0f);      // 小漂移跟随
  feedFix(503, 0, 1.0f);    // 静止跳点
  feedFix(503, 0, 1.0f);
  feedFix(4, 0, 1.0f);      // 跳回
  CHECK(nearM(g_vd.tripKm, 0, 0.5), "stopped jump counts nothing");
  g_vd.speed = 36;
  feedFix(14, 36, 1.0f);
  CHECK(nearM(g_vd.tripKm, 10, 1.5), "drive-off from true anchor");

  // 8) 静止定位整体偏移持续 >4 秒: 重建锚点, 起步只计真实位移
  resetTrip(0);
  feedFix(0, 0, 1.0f);
  for (int i = 0; i < 6; i++) feedFix(500, 0, 1.0f);
  CHECK(nearM(g_vd.tripKm, 0, 0.5), "stopped offset counts nothing");
  g_vd.speed = 36;
  feedFix(510, 36, 1.0f);
  feedFix(520, 36, 1.0f);
  CHECK(nearM(g_vd.tripKm, 20, 1.5), "drive-off from reanchored offset");

  // 9) 高速真实位移不误杀: 50m/s (180km/h) 单步 50m <= 60+30 放行
  resetTrip(180);
  feedFix(0, 180, 1.0f);
  feedFix(50, 180, 1.0f);
  feedFix(100, 180, 1.0f);
  CHECK(nearM(g_vd.tripKm, 100, 2.0), "180km/h steps accepted");

  // 10) 轨迹满 600 抽稀续记: 不停、保起点/全程、末点最新、单调
  resetTrip(36);
  for (int i = 0; i < 600; i++) trackAdd(i * 0.001f, 108.0f, 36);
  CHECK(g_trackN == 600 && g_trackCap == 600, "track fills to 600");
  trackAdd(0.600f, 108.0f, 36);
  CHECK(g_trackN == 301, "full track decimates to 300 + new point");
  CHECK(fabsf(g_track[0].lat - 0.0f) < 1e-6, "decimation keeps start");
  CHECK(fabsf(g_track[1].lat - 0.002f) < 1e-6, "decimation keeps even idx");
  CHECK(fabsf(g_track[g_trackN - 1].lat - 0.600f) < 1e-6,
        "newest point appended after decimation");
  for (int i = 601; i < 2000; i++) {
    trackAdd(i * 0.001f, 108.0f, 36);
    if (g_trackN > 600) break;
  }
  CHECK(g_trackN <= 600, "track never exceeds cap");
  CHECK(fabsf(g_track[g_trackN - 1].lat - 1.999f) < 1e-6,
        "track still recording at point 2000 (not stopped)");
  CHECK(fabsf(g_track[0].lat - 0.0f) < 1e-6, "start retained after decimations");
  bool mono = true;
  for (int i = 1; i < g_trackN; i++)
    if (g_track[i].lat <= g_track[i - 1].lat) mono = false;
  CHECK(mono, "track order preserved (monotonic)");

  // 11) 真实源码检查 (防回退): 旧"满了就停"与无门控计数不得回来
  {
    std::ifstream f(gauge + "/sensors.cpp");
    std::ostringstream ss; ss << f.rdbuf();
    std::string src = ss.str();
    CHECK(!src.empty(), "sensors.cpp readable");
    CHECK(src.find("满了就停") == std::string::npos, "old stop-when-full gone");
    CHECK(src.find("gpsJumpCandFeed") != std::string::npos,
          "jump candidate wired");
    CHECK(src.find("GPS_HDOP_MAX_FOR_TRIP") != std::string::npos,
          "HDOP gate wired");
    CHECK(src.find("isRmc && g_mode") != std::string::npos,
          "mileage evaluated on RMC only");
  }

  printf("test_fix29a: %d pass, %d fail\n", g_pass, g_fail);
  return g_fail ? 1 : 0;
}

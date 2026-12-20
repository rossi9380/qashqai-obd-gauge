// fix30 主机测试: 休眠GPS硬门控/语音活动, 激活失败恢复(源码),
// OBD tick向上取整/迟到7E8锁, GPS<=90m尖峰门(真sensors.cpp),
// trip/odo口径(源码), 读码切片>=1tick(源码), DTC新鲜度门(源码),
// 短按队列扩容(源码)。桩头同 test_fix29a (run_tests.sh 生成)。
#include <cstdio>
#include <cstdint>
#include <cstring>
#include <cstdlib>
#include <cmath>
#include <fstream>
#include <sstream>
#include <string>
#include <Arduino.h>
uint32_t g_testMs = 2000000;
TestSerial Serial, Serial0;
#include "sensors.cpp"
#include "deepsleep.h"
#define OBD_PURE_ONLY 1
#include "obd.h"
VehicleData g_vd;
RunMode g_mode = MODE_NORMAL;
static int g_pass = 0, g_fail = 0;
#define CHECK(c, m) do { if (c) g_pass++; else { g_fail++; \
  printf("FAIL: %s (line %d) tripKm=%.4f\n", m, __LINE__, g_vd.tripKm); } } while (0)
static bool nearM(float km, double m, double tol) { return fabs(km*1000.0-m) <= tol; }
static std::string slurp(const std::string& p) {
  std::ifstream f(p); std::stringstream ss; ss << f.rdbuf(); return ss.str();
}
static bool has(const std::string& s, const char* sub) {
  return s.find(sub) != std::string::npos;
}
// NMEA helpers (同 fix29a)
static const double kBaseLat = 22.0, kBaseLon = 108.0;
static double latAt(double northM) { return kBaseLat + northM / 111194.9266; }
static std::string nmeaLat(double lat) {
  char b[32]; snprintf(b, sizeof b, "%02d%08.5f", (int)lat, (lat-(int)lat)*60.0); return b;
}
static std::string nmeaLon(double lon) {
  char b[32]; snprintf(b, sizeof b, "%03d%08.5f", (int)lon, (lon-(int)lon)*60.0); return b;
}
static std::string withChecksum(const std::string& body) {
  uint8_t cs = 0; for (char c : body) cs ^= (uint8_t)c;
  char t[8]; snprintf(t, sizeof t, "*%02X\r\n", cs); return "$" + body + t;
}
static void feedFix(double northM, float speedKmh, uint32_t dtMs = 1000) {
  g_testMs += dtMs;
  double lat = latAt(northM);
  char body[192];
  snprintf(body, sizeof body, "GNGGA,120000.00,%s,N,%s,E,1,13,1.00,100.0,M,,M,,",
           nmeaLat(lat).c_str(), nmeaLon(kBaseLon).c_str());
  Serial0.in += withChecksum(body);
  snprintf(body, sizeof body, "GNRMC,120000.00,A,%s,N,%s,E,%.2f,0.0,141226,,,A",
           nmeaLat(lat).c_str(), nmeaLon(kBaseLon).c_str(), speedKmh / 1.852);
  Serial0.in += withChecksum(body);
  gpsTask();
}
static void resetTrip(float obdSpeed) {
  trackClear(); g_vd = VehicleData(); g_vd.speed = obdSpeed;
  g_mode = MODE_NORMAL; Serial0.in.clear(); Serial0.pos = 0;
  g_testMs += 100000;
}
int main(int argc, char** argv) {
  std::string gauge = argc > 1 ? argv[1] : ".";
  std::string board = argc > 2 ? argv[2] : ".";
  // 1) 休眠 GPS 硬门控: park 路径本可睡, GPS 动则不睡; 陈旧不挡
  {
    deepsleep::SleepInputs in;
    in.nowMs = 1000000; in.bootMs = 0; in.carSeen = true;
    CHECK(deepsleep::decideSleep(in) == deepsleep::SleepReason::PARK,
          "park baseline sleeps");
    in.gpsSpeedValid = true; in.gpsSpeedKmh = 10;
    CHECK(deepsleep::decideSleep(in) == deepsleep::SleepReason::NONE,
          "gps moving blocks park sleep");
    in.gpsSpeedKmh = 2.0f;
    CHECK(deepsleep::decideSleep(in) == deepsleep::SleepReason::PARK,
          "gps drift speed does not block");
    in.gpsSpeedValid = false; in.gpsSpeedKmh = 50;
    CHECK(deepsleep::decideSleep(in) == deepsleep::SleepReason::PARK,
          "stale gps does not block");
    in.voiceActive = true;
    CHECK(deepsleep::decideSleep(in) == deepsleep::SleepReason::NONE,
          "voice active blocks sleep");
    // 定时唤醒路径同样被 GPS 挡
    deepsleep::SleepInputs tw;
    tw.nowMs = 100000; tw.bootMs = 0; tw.carSeen = true; tw.timerWake = true;
    CHECK(deepsleep::decideSleep(tw) == deepsleep::SleepReason::TIMER_WAKE,
          "timer wake baseline resleeps");
    tw.gpsSpeedValid = true; tw.gpsSpeedKmh = 20;
    CHECK(deepsleep::decideSleep(tw) == deepsleep::SleepReason::NONE,
          "gps moving blocks timer resleep");
    // 熄火路径同样被挡
    deepsleep::SleepInputs off;
    off.nowMs = 2000000; off.bootMs = 0; off.carSeen = true;
    off.engOffEdgeMs = 1000000; off.stopEvidenceLatched = true;
    CHECK(deepsleep::decideSleep(off) == deepsleep::SleepReason::OFF_EDGE,
          "off edge baseline sleeps");
    off.gpsSpeedValid = true; off.gpsSpeedKmh = 30;
    CHECK(deepsleep::decideSleep(off) == deepsleep::SleepReason::NONE,
          "gps moving blocks off-edge sleep");
    // 静默核查: GPS 动 -> 退出静默
    deepsleep::SilentInputs si;
    si.nowMs = 10000; si.bootMs = 0; si.carSeen = true; si.gpsMoving = true;
    CHECK(deepsleep::decideSilentCheck(si) ==
              deepsleep::SilentOutcome::EXIT_ACTIVITY,
          "silent check exits on gps moving");
  }
  // 3) tick 向上取整
  CHECK(obdlogic::msToTicksCeil(5, 100) == 1, "5ms@100Hz = 1 tick not 0");
  CHECK(obdlogic::msToTicksCeil(1, 100) == 1, "1ms@100Hz = 1 tick");
  CHECK(obdlogic::msToTicksCeil(10, 100) == 1, "10ms@100Hz = 1 tick");
  CHECK(obdlogic::msToTicksCeil(11, 100) == 2, "11ms@100Hz = 2 ticks");
  CHECK(obdlogic::msToTicksCeil(150, 100) == 15, "150ms@100Hz = 15");
  CHECK(obdlogic::msToTicksCeil(0, 100) == 0, "0ms = 0");
  // 4) GPS 尖峰 <=90m: 36km/h 行进中单点跳 80m 后跳回, 不虚增
  resetTrip(36);
  feedFix(0, 36); feedFix(10, 36); feedFix(20, 36);
  feedFix(100, 36);  // 尖峰 +80m (速度门内)
  CHECK(nearM(g_vd.tripKm, 20, 1.5), "80m spike held, not counted");
  feedFix(40, 36);   // 回到轨迹 (真实已行至40)
  CHECK(nearM(g_vd.tripKm, 40, 2.0), "spike discarded, chord counted once");
  feedFix(50, 36);
  CHECK(nearM(g_vd.tripKm, 50, 2.0), "normal after spike");
  // 真位移衔接: 跳 80m 后继续从新位置行进, 下一笔确认后弦长计
  resetTrip(36);
  feedFix(0, 36); feedFix(10, 36);
  feedFix(90, 36);   // 扣住
  CHECK(nearM(g_vd.tripKm, 10, 1.5), "suspect step held one sample");
  feedFix(100, 36);  // 与扣住点衔接 10m
  CHECK(nearM(g_vd.tripKm, 100, 2.5), "confirmed displacement counted as chord");
  // 高速真实步长不误扣: 108km/h 30m/s
  resetTrip(108);
  feedFix(0, 108); feedFix(30, 108); feedFix(60, 108);
  CHECK(nearM(g_vd.tripKm, 60, 2.0), "highway steps not held");
  // 源码检查: 2/3b/4口径/5/6/短按
  std::string app = slurp(board + "/../../application.cc");
  CHECK(has(app, "created != pdPASS"), "activation create checked");
  CHECK(has(app, "kDeviceStateWifiConfiguring"), "activation state restored");
  CHECK(has(app, "act_retry"), "activation retry timer");
  std::string obd = slurp(gauge + "/obd.cpp");
  CHECK(has(obd, "obdWaitTicks(remain < 5 ? remain : 5)"),
        "dtc slice at least 1 tick");
  CHECK(!has(obd, "pdMS_TO_TICKS(remain"), "no truncating window ticks");
  CHECK(has(obd, "迟到的 7E8"), "late 7E8 locks ECM");
  std::string mainc = slurp(gauge + "/main.cpp");
  CHECK(has(mainc, "s_lastTripKmOdo"), "trip/odo unified baseline");
  CHECK(!has(mainc, "float jumpMax"), "odo second gate removed");
  CHECK(has(mainc, "in.gpsSpeedValid"), "sleep gps input filled");
  CHECK(has(mainc, "in.voiceActive"), "sleep voice input filled");
  std::string vb = slurp(gauge + "/vbpages.cpp");
  CHECK(has(vb, "millis() - g_vd.dtcReadMs) < 60000"), "vbpages dtc 60s gate");
  std::string xz = slurp(board + "/gauge_page_xiaozhi.cc");
  CHECK(has(xz, "millis() - g_vd.dtcReadMs) >= 60000"), "xiaozhi dtc 60s gate");
  std::string inp = slurp(gauge + "/input.cpp");
  CHECK(has(inp, "kBtnEdgeCap = 64"), "button edge queue enlarged");
  printf("fix30: %d pass, %d fail\n", g_pass, g_fail);
  return g_fail ? 1 : 0;
}

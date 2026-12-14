// ============================================================
// GPS 无定位仍有数据专项主机测试 (GPS-FIX 2026-12-08)
// 根因: 室内无定位时 RMC-V 直接全清 return (时间被丢)、GGA 只在质量>0
// 时刷新 gpsLastMs (5 秒超时一直触发清数据)、GSV 完全不解析、GPS 页
// 全部字段以 gpsFix 门控。模块正常发 NMEA, 页面却全 --。
// 测: 镜像修正后解析 (喂真实室内句) + 真实源码检查 (防镜像漂移)。
// 用法: g++ -std=c++17 test_gps_fix.cc -o test_gps_fix
//       ./test_gps_fix [gauge 源码目录]
// ============================================================
#include <cstdio>
#include <cstdint>
#include <cstring>
#include <cstdlib>
#include <cmath>
#include <fstream>
#include <sstream>
#include <string>

static int g_pass = 0, g_fail = 0;
#define CHECK(cond, msg) do { \
  if (cond) { g_pass++; } \
  else { g_fail++; printf("FAIL: %s (line %d)\n", msg, __LINE__); } \
} while (0)

static std::string readFile(const std::string& path) {
  std::ifstream f(path);
  if (!f) return std::string();
  std::ostringstream ss;
  ss << f.rdbuf();
  return ss.str();
}
static bool contains(const std::string& hay, const std::string& needle) {
  return hay.find(needle) != std::string::npos;
}

// ---- 模拟时钟 (测试可控) ----
static uint32_t g_ms = 0;
static uint32_t testMillis() { return g_ms; }

// ---- 镜像 g_vd GPS 字段 (与固件 data.h 同名同义) ----
struct Vd {
  bool gpsFix = false;
  uint8_t gpsSats = 0, gpsSatsInView = 0, gpsSnrMax = 0;
  float gpsSpeed = 0, gpsAlt = 0, gpsCourse = 0;
  double gpsLat = 0, gpsLon = 0;
  uint8_t gpsHour = 0, gpsMin = 0, gpsSec = 0, gpsDay = 0, gpsMon = 0;
  uint16_t gpsYear = 0;
  bool gpsTimeValid = false, gpsCourseValid = false;
  uint32_t gpsLastMs = 0;
};
static Vd vd;
static uint32_t s_lastGpsFixMs = 0;
static uint32_t s_ok = 0, s_bad = 0, s_bytes = 0;

// ---- 镜像 sensors.cpp (修正后版本, 与固件同款实现) ----
static double nmeaDeg(const char* s) {
  double v = atof(s);
  int deg = (int)(v / 100);
  return deg + (v - deg * 100) / 60.0;
}
static bool splitField(const char* line, int idx, char* out, int outLen) {
  int cur = 0, p = 0;
  for (int i = 0; line[i] && cur <= idx; i++) {
    if (line[i] == ',' || line[i] == '*') {
      if (cur == idx) { out[p] = 0; return true; }
      cur++; p = 0;
      continue;
    }
    if (cur == idx && p < outLen - 1) out[p++] = line[i];
  }
  if (cur == idx) { out[p] = 0; return true; }
  out[0] = 0; return false;
}
static bool nmeaChecksumOk(const char* line) {
  if (line[0] != '$') return false;
  const char* star = strchr(line, '*');
  if (!star || strlen(star) < 3) return false;
  uint8_t x = 0;
  for (const char* p = line + 1; p < star; p++) x ^= (uint8_t)*p;
  auto hexVal = [](char c) -> int {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    return -1;
  };
  int hi = hexVal(star[1]), lo = hexVal(star[2]);
  if (hi < 0 || lo < 0) return false;
  return x == (uint8_t)((hi << 4) | lo);
}
struct GsvTalker { char id[3] = {0,0,0}; uint8_t total=0, snrCycle=0, snrMax=0; uint32_t lastMs=0; bool used=false; };
static GsvTalker s_gsv[6];
static void gpsPublishGsv() {
  int sum = 0; uint8_t snr = 0;
  for (auto& t : s_gsv) {
    if (!t.used || (uint32_t)(testMillis() - t.lastMs) > 3000) continue;
    sum += t.total; if (t.snrMax > snr) snr = t.snrMax;
  }
  if (sum > 99) sum = 99;
  vd.gpsSatsInView = (uint8_t)sum; vd.gpsSnrMax = snr;
}
static void gpsClearGsv() {
  for (auto& t : s_gsv) t = GsvTalker();
  vd.gpsSatsInView = 0; vd.gpsSnrMax = 0;
}
static void gpsClearStale() {
  vd.gpsFix = false; vd.gpsTimeValid = false;
  vd.gpsSpeed = 0; vd.gpsSats = 0; gpsClearGsv();
  vd.gpsLat = 0; vd.gpsLon = 0; vd.gpsAlt = 0;
  vd.gpsCourse = 0; vd.gpsCourseValid = false;
}
static void gpsClearPosition() {
  vd.gpsFix = false;
  vd.gpsSpeed = 0; vd.gpsLat = 0; vd.gpsLon = 0;
  vd.gpsCourse = 0; vd.gpsCourseValid = false;
}
static void parseRmc(const char* line) {
  char f[16];
  int dDay = vd.gpsDay, dMon = vd.gpsMon, dYear = vd.gpsYear;
  bool hasDate = false;
  if (splitField(line, 9, f, sizeof(f)) && strlen(f) >= 6) {
    bool dDigits = true;
    for (int i = 0; i < 6; i++) if (f[i] < '0' || f[i] > '9') { dDigits = false; break; }
    if (dDigits) {
      int dd = (f[0] - '0') * 10 + (f[1] - '0');
      int mm = (f[2] - '0') * 10 + (f[3] - '0');
      int yy = 2000 + (f[4] - '0') * 10 + (f[5] - '0');
      static const uint8_t dim0[12] = {31,28,31,30,31,30,31,31,30,31,30,31};
      int md = 0;
      if (mm >= 1 && mm <= 12) {
        md = dim0[mm - 1];
        if (mm == 2 && ((yy % 4 == 0 && yy % 100 != 0) || yy % 400 == 0)) md = 29;
      }
      if (md > 0 && dd >= 1 && dd <= md) { dDay = dd; dMon = mm; dYear = yy; hasDate = true; }
    }
  }
  if (splitField(line, 1, f, sizeof(f)) && strlen(f) >= 6) {
    bool tDigits = true;
    for (int i = 0; i < 6; i++) if (f[i] < '0' || f[i] > '9') { tDigits = false; break; }
    int hUtc = tDigits ? (f[0] - '0') * 10 + (f[1] - '0') : -1;
    int tMin = tDigits ? (f[2] - '0') * 10 + (f[3] - '0') : -1;
    int tSec = tDigits ? (f[4] - '0') * 10 + (f[5] - '0') : -1;
    if (hUtc >= 0 && hUtc <= 23 && tMin >= 0 && tMin <= 59 && tSec >= 0 && tSec <= 59) {
      vd.gpsMin = tMin; vd.gpsSec = tSec; vd.gpsHour = (hUtc + 8) % 24;
      if (hasDate) {
        if (hUtc + 8 >= 24) {
          static const uint8_t dim[12] = {31,28,31,30,31,30,31,31,30,31,30,31};
          int md = dim[dMon - 1];
          if (dMon == 2 && ((dYear % 4 == 0 && dYear % 100 != 0) || dYear % 400 == 0)) md = 29;
          if (++dDay > md) { dDay = 1; if (++dMon > 12) { dMon = 1; dYear++; } }
        }
        vd.gpsDay = dDay; vd.gpsMon = dMon; vd.gpsYear = dYear;
      }
      vd.gpsTimeValid = true;
    }
  }
  if (!splitField(line, 2, f, sizeof(f)) || f[0] != 'A') {
    gpsClearPosition();
    vd.gpsLastMs = testMillis();
    return;
  }
  vd.gpsFix = true;
  char ns[2] = {0}, ew[2] = {0};
  bool hasLat = false, hasLon = false;
  if (splitField(line, 3, f, sizeof(f)) && f[0]) {
    double lat = nmeaDeg(f);
    splitField(line, 4, ns, sizeof(ns));
    if (ns[0] == 'S') lat = -lat;
    vd.gpsLat = lat; hasLat = true;
  }
  if (splitField(line, 5, f, sizeof(f)) && f[0]) {
    double lon = nmeaDeg(f);
    splitField(line, 6, ew, sizeof(ew));
    if (ew[0] == 'W') lon = -lon;
    vd.gpsLon = lon; hasLon = true;
  }
  if (splitField(line, 7, f, sizeof(f)) && f[0]) vd.gpsSpeed = (float)(atof(f) * 1.852);
  else vd.gpsSpeed = 0;
  vd.gpsCourseValid = false;
  if (splitField(line, 8, f, sizeof(f)) && f[0] && vd.gpsSpeed > 2.0f) {
    float c = (float)atof(f);
    if (c >= 0.0f && c < 360.0f) { vd.gpsCourse = c; vd.gpsCourseValid = true; }
  }
  vd.gpsLastMs = testMillis();
  if (hasLat && hasLon) s_lastGpsFixMs = testMillis();
}
static void parseGga(const char* line) {
  char f[16];
  if (splitField(line, 7, f, sizeof(f)) && f[0]) vd.gpsSats = (uint8_t)atoi(f);
  if (splitField(line, 9, f, sizeof(f)) && f[0]) vd.gpsAlt = (float)atof(f);
  vd.gpsLastMs = testMillis();
}
static void parseGsv(const char* line) {
  char f[16];
  GsvTalker* slot = nullptr;
  for (auto& t : s_gsv)
    if (t.used && t.id[0] == line[1] && t.id[1] == line[2]) { slot = &t; break; }
  if (!slot) for (auto& t : s_gsv) if (!t.used) {
    t = GsvTalker(); t.id[0]=line[1]; t.id[1]=line[2]; t.used=true; slot=&t; break;
  }
  if (slot) {
    int totalMsgs = 1, msgNum = 1;
    if (splitField(line, 1, f, sizeof(f)) && f[0]) totalMsgs = atoi(f);
    if (splitField(line, 2, f, sizeof(f)) && f[0]) msgNum = atoi(f);
    if (splitField(line, 3, f, sizeof(f)) && f[0]) {
      int n = atoi(f);
      if (n >= 0 && n <= 99) slot->total = (uint8_t)n;
    }
    if (msgNum <= 1) slot->snrCycle = 0;
    for (int k = 0; k < 4; k++)
      if (splitField(line, 7 + k * 4, f, sizeof(f)) && f[0]) {
        int s = atoi(f);
        if (s > slot->snrCycle && s <= 99) slot->snrCycle = (uint8_t)s;
      }
    if (msgNum >= totalMsgs) slot->snrMax = slot->snrCycle;
    slot->lastMs = testMillis();
    gpsPublishGsv();
  }
  vd.gpsLastMs = testMillis();
}
// 镜像 gpsTask 的收句+分发+5 秒超时 (去掉里程/轨迹, 与本次修法无关)
static void feedLine(const char* line) {
  s_bytes += (uint32_t)strlen(line);
  if (strlen(line) > 6 && nmeaChecksumOk(line)) {
    s_ok++;
    if (strncmp(line, "$GPRMC", 6) == 0 || strncmp(line, "$GNRMC", 6) == 0) parseRmc(line);
    else if (strncmp(line, "$GPGGA", 6) == 0 || strncmp(line, "$GNGGA", 6) == 0) parseGga(line);
    else if (line[0] == '$' && strncmp(line + 3, "GSV", 3) == 0) parseGsv(line);
  } else if (strlen(line) > 6) {
    s_bad++;
  }
}
static void tickTimeout() {
  if (testMillis() - vd.gpsLastMs > 5000) gpsClearStale();
}
// 镜像 vbpages.cpp GPS 页卫星数行显示规则 (修正后)
static std::string satsText() {
  char b[32];
  if (vd.gpsFix) snprintf(b, sizeof b, "%u", vd.gpsSats);
  else if ((uint32_t)(testMillis() - vd.gpsLastMs) <= 5000)
    snprintf(b, sizeof b, "%u/%u", vd.gpsSats, vd.gpsSatsInView);
  else snprintf(b, sizeof b, "--");
  return std::string(b);
}

int main(int argc, char** argv) {
  std::string dir = argc > 1 ? argv[1]
    : "../main/boards/es3n28p-gauge/gauge";
  // ---- 1. 实测句校验和 (2026-12-08 03:03 i3 实测原句) ----
  CHECK(nmeaChecksumOk("$GNGGA,,,,,,0,00,25.5,,,,,,*64"),
        "real indoor GGA checksum *64 passes");
  CHECK(nmeaChecksumOk("$GNGLL,,,,,,V,M*79"), "real indoor GLL checksum passes");
  CHECK(nmeaChecksumOk("$GNGSA,A,1,,,,,,,,,,,,,25.5,25.5,25.5,1*01"),
        "real indoor GSA checksum passes");
  CHECK(!nmeaChecksumOk("$GNRMC,053000.00,V,,,,,,,081226,,,N*00"),
        "bad checksum rejected");
  // ---- 2. 室内无定位一秒数据流 (RMC-V + GGA 质量 0 + GSV 3 颗) ----
  g_ms = 10000;
  vd = Vd(); gpsClearGsv();
  feedLine("$GNRMC,053000.00,V,,,,,,,081226,,,N*6A");
  feedLine("$GNGGA,053000.00,,,,,0,00,25.5,,,,,,*4C");
  feedLine("$GPGSV,1,1,03,07,45,120,23,08,30,045,23,25,10,300,22*40");
  CHECK(s_ok == 3, "3 valid indoor sentences accepted");
  CHECK(s_bad == 0, "0 checksum failures");
  CHECK(vd.gpsTimeValid, "RMC-V still yields valid time");
  CHECK(vd.gpsHour == 13 && vd.gpsMin == 30 && vd.gpsSec == 0,
        "UTC 05:30 -> Beijing 13:30");
  CHECK(vd.gpsDay == 8 && vd.gpsMon == 12 && vd.gpsYear == 2026, "date 2026-12-08");
  CHECK(!vd.gpsFix, "no fix indoors");
  CHECK(vd.gpsSats == 0, "GGA sats-used is 0");
  CHECK(vd.gpsSatsInView == 3, "GSV sats-in-view is 3");
  CHECK(vd.gpsLastMs == 10000, "gpsLastMs refreshed by no-fix sentences");
  CHECK(satsText() == "0/3", "GPS page sats row shows 0/3 when flowing without fix");
  // ---- 3. 持续有数据: 5 秒超时不再误触发 ----
  g_ms = 15000;
  feedLine("$GNRMC,053005.00,V,,,,,,,081226,,,N*6F");
  tickTimeout();
  CHECK(vd.gpsTimeValid && vd.gpsSatsInView == 3,
        "5s timeout does not fire while data flows");
  // ---- 4. 数据中断 6 秒: 超时清掉时间与可见卫星 ----
  g_ms = 21000;
  tickTimeout();
  CHECK(!vd.gpsTimeValid && vd.gpsSatsInView == 0, "timeout clears time + in-view");
  CHECK(satsText() == "--", "GPS page sats row shows -- when no data");
  // ---- 5. 回归: 有定位 RMC-A + GGA 仍正常 ----
  g_ms = 30000;
  vd = Vd(); gpsClearGsv();
  feedLine("$GNRMC,053000.00,A,2233.1234,N,10822.5678,E,5.5,90.0,081226,,,A*71");
  feedLine("$GNGGA,053000.00,2233.1234,N,10822.5678,E,1,08,1.0,100.0,M,20.0,M,,*7F");
  feedLine("$GPGSV,1,1,12,07,45,120,23,08,30,045,23,25,10,300,22*40");
  CHECK(vd.gpsFix, "RMC-A sets fix");
  CHECK(fabs(vd.gpsLat - 22.5520567) < 0.0001, "RMC-A latitude parsed");
  CHECK(fabs(vd.gpsLon - 108.37613) < 0.0001, "RMC-A longitude parsed");
  CHECK(fabs(vd.gpsSpeed - 10.186) < 0.01, "RMC-A speed knots->km/h");
  CHECK(vd.gpsCourseValid && fabs(vd.gpsCourse - 90.0f) < 0.01, "RMC-A course valid");
  CHECK(vd.gpsSats == 8 && fabs(vd.gpsAlt - 100.0) < 0.01, "GGA sats/alt parsed");
  CHECK(vd.gpsSatsInView == 12, "GSV in-view 12");
  CHECK(satsText() == "8", "GPS page sats row shows used count when fixed");
  CHECK(s_lastGpsFixMs == 30000, "RMC-A refreshes last-fix clock");
  // ---- 6. 校验错句不污染状态 ----
  g_ms = 31000;
  feedLine("$GNRMC,053001.00,A,2233.1234,N,10822.5678,E,5.5,90.0,081226,,,A*00");
  CHECK(s_bad == 1 && vd.gpsHour == 13, "bad-checksum sentence ignored");
  // ---- 6b. fix15: 多星座 GSV 求和 + 最强 SNR (组末发布) ----
  g_ms = 40000;
  vd = Vd(); gpsClearGsv();
  feedLine("$GPGSV,2,1,08,07,45,120,38,08,30,045,35,25,10,300,30,12,60,200,33*71");
  CHECK(vd.gpsSatsInView == 8, "fix15 GP total 8 after msg1");
  CHECK(vd.gpsSnrMax == 0, "fix15 SNR not published mid-group");
  feedLine("$GPGSV,2,2,08,15,20,100,28,18,15,250,,21,05,180,20,30,70,090,36*73");
  CHECK(vd.gpsSatsInView == 8 && vd.gpsSnrMax == 38,
        "fix15 GP group done: in-view 8, SNR max 38 (empty SNR skipped)");
  feedLine("$GBGSV,1,1,06,01,40,110,32,02,35,060,29,03,25,280,26,04,50,190,34*64");
  CHECK(vd.gpsSatsInView == 14, "fix15 GP+GB in-view summed 8+6=14 (no jump)");
  CHECK(vd.gpsSnrMax == 38, "fix15 SNR max across talkers 38");
  g_ms = 44000;  // 4 秒后两 talker 均过期 (>3s), 下一句发布时剔除
  feedLine("$GBGSV,1,1,06,01,40,110,32,02,35,060,29,03,25,280,26,04,50,190,34*64");
  CHECK(vd.gpsSatsInView == 6 && vd.gpsSnrMax == 34,
        "fix15 stale talker excluded from sum/SNR");
  tickTimeout();  // gpsLastMs=44000 未超时
  g_ms = 50000; tickTimeout();
  CHECK(vd.gpsSatsInView == 0 && vd.gpsSnrMax == 0,
        "fix15 timeout clears in-view + SNR");
  // ---- 7. 真实源码检查 (防镜像漂移) ----
  std::string sensors = readFile(dir + "/sensors.cpp");
  std::string vb = readFile(dir + "/vbpages.cpp");
  std::string datah = readFile(dir + "/data.h");
  std::string maincpp = readFile(dir + "/main.cpp");
  std::string diag = readFile(dir + "/diagpage.cpp");
  CHECK(contains(sensors, "parseGsv"), "sensors.cpp has parseGsv");
  CHECK(contains(sensors, "gpsSatsInView"), "sensors.cpp uses gpsSatsInView");
  CHECK(contains(sensors, "gpsClearPosition"), "sensors.cpp has gpsClearPosition");
  CHECK(contains(sensors, "strncmp(s_nmea + 3, \"GSV\", 3)"),
        "gpsTask dispatches GSV by suffix");
  CHECK(contains(sensors, "s_nmeaOk"), "sensors.cpp has NMEA counters");
  CHECK(contains(sensors, "GpsStats gpsStats(void)"), "sensors.cpp has gpsStats()");
  CHECK(contains(datah, "gpsSatsInView"), "data.h has gpsSatsInView field");
  CHECK(contains(vb, "gpsSatsInView"), "vbpages.cpp sats row uses gpsSatsInView");
  CHECK(contains(maincpp, "GPSSTAT"), "main.cpp has GPSSTAT command");
  CHECK(contains(diag, "gpsSatsInView"), "diagpage.cpp uses gpsSatsInView");
  CHECK(contains(diag, "gpsStats()"), "diagpage.cpp uses gpsStats()");
  CHECK(contains(sensors, "gpsPublishGsv") && contains(sensors, "gpsSnrMax"),
        "fix15 sensors per-talker GSV sum + SNR");
  CHECK(!contains(sensors, "Serial0.println(\"$PMTK"),
        "fix15 no PMTK config sent to CASIC module");
  CHECK(contains(datah, "gpsSnrMax"), "fix15 data.h has gpsSnrMax");
  // fix25: 最强 SNR 数字改为每星 SNR 信号柱 (用户确认全信息页)
  CHECK(contains(vb, "gpsSnrBars") && contains(sensors, "gpsSnrMax"),
        "fix25 GPS page shows per-sat SNR bars");
  printf("test_gps_fix: %d passed, %d failed\n", g_pass, g_fail);
  return g_fail ? 1 : 0;
}

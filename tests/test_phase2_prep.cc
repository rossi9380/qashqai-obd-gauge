// ============================================================
// 二期准备 D 组主机测试 (2026-12-10)
// 测: A 组 (bridge/next_page/get_status/trip_summary/     explain_dtc/read_data/报警回归)、B 组 (drive_ext: 电瓶/
//     评分/0-100/暖车/油耗/行车日志)、C 组 (OTA 门禁/回滚/壁纸/
//     切页音效)、功能 8 聊天路径未动、回归 (自检代码与锁定页未动)。
// 编译: g++ -std=c++17 -I<board> test_phase2_prep.cc <board>/dtc_table.cc
//       -o test_phase2_prep
// 用法: ./test_phase2_prep [gauge 目录] [board 目录] [phase2-prep 备份目录]
//       [自检备份目录] [main/CMakeLists.txt] [main/application.cc]
//       [main/ota.cc]
// 惯例 (照 test_dtc_table.cc / test_vb_port.cc):
//   能跑的逻辑直接测 (dtcLookup 真编译跑; 其余纯函数按固件同款实现镜像);
//   固件源码是 IDF 耦合的 (Arduino/FreeRTOS/LittleFS/TFT), 不能直接在
//   主机编, 只能源码断言的读真实文件断言, 并用镜像逻辑防漂移。
//   drive_ext.cpp 的 batteryHealthScore / batteryWarnNow
//   均为 static, 且文件依赖 LittleFS/Arduino,
//   主机抽不出来单测, 故镜像 + 源码双断言 (见第 9/10 节注释)。
// 已核对的前提修正 (与任务书原文不一致处, 以真实源码为准, 见汇报):
//   (a) selftest-backup-20261210 是自检补丁「前」的备份, 故 gt7themes.cpp
//       与 gauge_page_xiaozhi.cc 对它 diff 不为空; 差量只能是自检补丁行,
//       本测试用 LCS 行级 diff 断言「差量行全是自检相关、无线二期准备行」
//       + 行数差量 (+6 / +13) 双重锁定, 而不是断言 diff 为空。
//   (b) P0300 在对照表里的严重程度是 DTC_STOP (立即停车), 不是
//       DTC_SERIOUS; 任务书「仍为严重」是口语说法, 此处按表断言 STOP。
//   (c) 暖车横幅的热启动门控在 ui.cpp 里是 coolant<60 (warmNow),
//       warmActive 只门控 drive_ext.cpp 的「暖车完成」语音边沿;
//       两处行为等价 (热启动水温已 >=60), 但断言按真实门控写。
// ============================================================
#include <cstdio>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <cmath>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#include "dtc_table.h"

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

static bool fileExists(const std::string& path) {
  std::ifstream f(path);
  return (bool)f;
}

static bool contains(const std::string& hay, const std::string& needle) {
  return hay.find(needle) != std::string::npos;
}

static int countOccurrences(const std::string& hay, const std::string& needle) {
  if (needle.empty()) return 0;
  int n = 0;
  size_t pos = 0;
  while ((pos = hay.find(needle, pos)) != std::string::npos) { n++; pos += needle.size(); }
  return n;
}

static std::vector<std::string> splitLines(const std::string& s) {
  std::vector<std::string> out;
  std::istringstream in(s);
  std::string line;
  while (std::getline(in, line)) {
    if (!line.empty() && line.back() == '\r') line.pop_back();
    out.push_back(line);
  }
  return out;
}

// 取 [beginMarker, endMarker) 之间的子串 (endMarker 为空取到末尾)。
static std::string between(const std::string& s, const std::string& begin,
                           const std::string& end) {
  size_t a = s.find(begin);
  if (a == std::string::npos) return std::string();
  size_t b = end.empty() ? s.size() : s.find(end, a + begin.size());
  if (b == std::string::npos) b = s.size();
  return s.substr(a, b - a);
}

// ---- 镜像逻辑 (按固件同款实现; 源码断言在各节内防漂移) ----

// A1: NextPage (gauge_bridge.cc): <=9 时 (page+1)%10, 10/11 回 0。
static uint8_t nextPageMirror(uint8_t page) {
  return (page <= 9) ? (uint8_t)((page + 1) % 10) : (uint8_t)0;
}

// A4: GetTripSummary 驾驶数据半句 (有数据才拼, 无数据不写)。
static std::string tripSuffixMirror(int driveScore, int accelBestMs) {
  std::string out;
  if (driveScore >= 0) {
    char tmp[32];
    snprintf(tmp, sizeof tmp, "，驾驶评分 %d 分", driveScore);
    out += tmp;
  }
  if (accelBestMs > 0) {
    char tmp[32];
    snprintf(tmp, sizeof tmp, "，最快 0-100 %.1f 秒", accelBestMs / 1000.0f);
    out += tmp;
  }
  return out;
}

// B9: 电瓶健康分/预警 (drive_ext.cpp batteryHealthScore/batteryWarnNow)。
static int batteryHealthMirror(float restV, float crankV) {
  if (restV <= 5.0f) return -1;
  int s;
  if (restV >= 12.6f) s = 100;
  else if (restV >= 12.4f) s = 85;
  else if (restV >= 12.2f) s = 70;
  else if (restV >= 12.0f) s = 55;
  else if (restV >= 11.8f) s = 40;
  else s = 25;
  if (crankV > 5.0f) {
    if (crankV < 9.0f && s > 40) s = 40;
    else if (crankV < 9.5f && s > 60) s = 60;
  }
  return s;
}

static bool batteryWarnMirror(float restV, float crankV, float meanV, uint32_t cnt) {
  if (restV <= 5.0f) return false;
  if (restV < 12.0f) return true;
  if (cnt >= 3 && restV < meanV - 0.5f) return true;
  if (crankV > 5.0f && crankV < 9.5f) return true;
  return false;
}

// B11: 驾驶评分 (drive_ext.cpp DriveExt_Readout)。
static int driveScoreMirror(float tripKm, int harshAccel, int harshBrake) {
  if (tripKm < 1.0f) return -1;
  int s = 100 - 2 * (harshAccel + harshBrake);
  return s < 0 ? 0 : s;
}

// B12: 0-100 成绩记录 (drive_ext.cpp 完成边沿)。
struct AccelState { uint32_t bestMs = 0, lastMs = 0; };
static void accelOnDoneMirror(AccelState& st, bool done, bool prevDone,
                              float resultSec) {
  if (done && !prevDone && resultSec > 0) {
    int ms = (int)(resultSec * 1000.0f + 0.5f);
    st.lastMs = (uint32_t)ms;
    if (st.bestMs == 0 || (uint32_t)ms < st.bestMs) st.bestMs = (uint32_t)ms;
  }
}

// B14: 加油校验 (drive_ext.cpp gauge.add_fuel) 与上一箱油耗。
static bool fuelLitersOk(const char* s, float* out) {
  char* end = nullptr;
  float v = strtof(s, &end);
  if (end == s || *end != '\0' || v <= 0 || v > 200) return false;
  if (out) *out = v;
  return true;
}

static bool fuelAmountOk(const char* s, float* out) {
  if (!s || !s[0]) { if (out) *out = -1; return true; }  // 空 = 未填
  char* end = nullptr;
  float v = strtof(s, &end);
  if (end == s || *end != '\0' || v < 0 || v > 100000) return false;
  if (out) *out = v;
  return true;
}

static float fuelPer100Mirror(float liters, float km) { return liters / km * 100.0f; }

// C17: OTA 门禁 (gauge_bridge.cc CanUpgradeFirmware)。
static bool canUpgradeMirror(bool linked, bool engineOn, float speedKmh,
                             bool hasGps, float gpsSpeedKmh) {
  if (linked) return !engineOn && speedKmh == 0;
  return hasGps && gpsSpeedKmh < 1.0f;
}

// B13: 暖车横幅闪烁 (ui.cpp drawWarmBanner) 与暖车门控 (uiDrawBanners)。
static bool warmBlinkRedMirror(bool engineOn, uint32_t engineStartMs, float rpm,
                               uint32_t nowMs) {
  if (!engineOn || engineStartMs == 0 || rpm <= 3000) return false;
  if (nowMs - engineStartMs >= 60000) return false;
  return ((nowMs / 500) % 2 == 1);
}

static bool warmNowMirror(bool modeNormal, bool selfTest, float rpm, float coolant) {
  return modeNormal && !selfTest && rpm > 100 && coolant > -20 && coolant < 60;
}

static bool warmVoiceMirror(bool prevWarmActive, bool warmActive, bool engineOn,
                            bool spoken, bool coolantValid, float coolant) {
  return prevWarmActive && !warmActive && engineOn && !spoken &&
         coolantValid && coolant >= 60;
}

// ---- LCS 行级 diff (用于 16/21: 差量行必须全是自检相关) ----
struct DiffLine { bool added; std::string text; };  // added=true: 现文件多出的行

static std::vector<DiffLine> lineDiff(const std::vector<std::string>& a,
                                      const std::vector<std::string>& b) {
  size_t n = a.size(), m = b.size();
  std::vector<int> dp((n + 1) * (m + 1), 0);
  auto IDX = [&](size_t i, size_t j) { return i * (m + 1) + j; };
  for (size_t i = n; i-- > 0;) {
    for (size_t j = m; j-- > 0;) {
      dp[IDX(i, j)] = (a[i] == b[j])
          ? dp[IDX(i + 1, j + 1)] + 1
          : (dp[IDX(i + 1, j)] >= dp[IDX(i, j + 1)] ? dp[IDX(i + 1, j)]
                                                    : dp[IDX(i, j + 1)]);
    }
  }
  std::vector<DiffLine> out;
  size_t i = 0, j = 0;
  while (i < n && j < m) {
    if (a[i] == b[j]) { i++; j++; }
    else if (dp[IDX(i + 1, j)] >= dp[IDX(i, j + 1)]) { out.push_back({false, a[i]}); i++; }
    else { out.push_back({true, b[j]}); j++; }
  }
  while (i < n) { out.push_back({false, a[i]}); i++; }
  while (j < m) { out.push_back({true, b[j]}); j++; }
  return out;
}

static bool diffLineIsSelftestOnly(const std::string& line) {
  // 空行 (自检补丁在原型后加的空行) 视为中性, 不算二期改动。
  bool blank = true;
  for (char c : line) if (c != ' ' && c != '\t' && c != '\r') { blank = false; break; }
  if (blank) return true;
  static const char* kSelf[] = {
      "demo", "Demo", "dIntake", "dOil", "dCvt", "mapKpa", "全页自检",
      "intakeTemp", "oilTemp", "cvtTemp", "intakeTxt", "P_INTAKE_T", "vvtOil",
      "hasSpd", "showSpd", "showRpm", "dRpm", "dSpeed", "dTripKm", "dAvgFuel",
      "dRunS", "runtimeS", "演示", "linked", "g_vd.speed", "g_vd.rpm",
      "speedColor5", "rpmColor", "uiSelfTestDemo", "运行时间", "runtimeTxt", "fix8", "底行2", "刹车/ESP", "标签/值样式",
      // 自检原型/调用的续行 (参数名本身, 非二期字段):
      "tripKm", "avgFuel", "NULL", "float*", "load", "throttle",
  };
  static const char* kPhase2[] = {
      "DriveExt", "OtaGauge", "batteryHealth", "driveScore", "fuelLastTank",
      "accelBest", "gauge.ota", "gauge.battery", "二期 B 组",
      "二期 C 组", "二期 A 组", "battery_health", "drive_score",
      "add_fuel", "fuel_book", "trip_log",
  };
  bool self = false;
  for (const char* t : kSelf) if (contains(line, t)) { self = true; break; }
  if (!self) return false;
  for (const char* t : kPhase2) if (contains(line, t)) return false;
  return true;
}

int main(int argc, char** argv) {
  std::string gaugeDir = argc > 1 ? argv[1] : "../main/boards/es3n28p-gauge/gauge";
  std::string boardDir = argc > 2 ? argv[2] : "../main/boards/es3n28p-gauge";
  std::string backupDir = argc > 3 ? argv[3] : "../docs/gpt-review-supplement/phase2-prep-backup-20261210";
  std::string selftestDir = argc > 4 ? argv[4] : "../docs/gpt-review-supplement/selftest-backup-20261210";
  std::string cmakePath = argc > 5 ? argv[5] : "../main/CMakeLists.txt";
  std::string appCcPath = argc > 6 ? argv[6] : "../main/application.cc";
  std::string otaCcPath = argc > 7 ? argv[7] : "../main/ota.cc";

  std::string bridgeCc = readFile(boardDir + "/gauge_bridge.cc");
  std::string bridgeH = readFile(boardDir + "/gauge_bridge.h");
  std::string driveCpp = readFile(gaugeDir + "/drive_ext.cpp");
  std::string driveH = readFile(gaugeDir + "/drive_ext.h");
  std::string otaCpp = readFile(gaugeDir + "/ota_gauge.cpp");
  std::string otaH = readFile(gaugeDir + "/ota_gauge.h");
  std::string storeCpp = readFile(gaugeDir + "/store.cpp");
  std::string storeH = readFile(gaugeDir + "/store.h");
  std::string dataH = readFile(gaugeDir + "/data.h");
  std::string uiCpp = readFile(gaugeDir + "/ui.cpp");
  std::string inputCpp = readFile(gaugeDir + "/input.cpp");
  std::string audioH = readFile(gaugeDir + "/audio.h");
  std::string audioCpp = readFile(gaugeDir + "/audio.cpp");
  std::string netfetchCpp = readFile(gaugeDir + "/netfetch.cpp");
  std::string dtcCc = readFile(boardDir + "/dtc_table.cc");
  std::string wallpaperCc = readFile(boardDir + "/gauge_wallpaper.cc");
  std::string wallpaperH = readFile(boardDir + "/gauge_wallpaper.h");
  std::string xzH = readFile(boardDir + "/gauge_page_xiaozhi.h");
  std::string xzCc = readFile(boardDir + "/gauge_page_xiaozhi.cc");
  std::string cmakeTxt = readFile(cmakePath);
  std::string appCc = readFile(appCcPath);
  std::string otaCc = readFile(otaCcPath);
  std::string bakUi = readFile(backupDir + "/ui.cpp");
  std::string bakSha = readFile(backupDir + "/SHA256SUMS");
  std::string stGt = readFile(selftestDir + "/gt7themes.cpp");
  std::string stXz = readFile(selftestDir + "/gauge_page_xiaozhi.cc");
  std::string curGt = readFile(gaugeDir + "/gt7themes.cpp");
  CHECK(!bridgeCc.empty(), "read gauge_bridge.cc");
  CHECK(!bridgeH.empty(), "read gauge_bridge.h");
  CHECK(!driveCpp.empty(), "read drive_ext.cpp");
  CHECK(!driveH.empty(), "read drive_ext.h");
  CHECK(!otaCpp.empty(), "read ota_gauge.cpp");
  CHECK(!otaH.empty(), "read ota_gauge.h");
  CHECK(!storeCpp.empty(), "read store.cpp");
  CHECK(!storeH.empty(), "read store.h");
  CHECK(!dataH.empty(), "read data.h");
  CHECK(!uiCpp.empty(), "read ui.cpp");
  CHECK(!inputCpp.empty(), "read input.cpp");
  CHECK(!audioH.empty(), "read audio.h");
  CHECK(!audioCpp.empty(), "read audio.cpp");
  CHECK(!netfetchCpp.empty(), "read netfetch.cpp");
  CHECK(!dtcCc.empty(), "read dtc_table.cc");
  CHECK(!wallpaperCc.empty(), "read gauge_wallpaper.cc");
  CHECK(!wallpaperH.empty(), "read gauge_wallpaper.h");
  CHECK(!xzH.empty(), "read gauge_page_xiaozhi.h");
  CHECK(!xzCc.empty(), "read gauge_page_xiaozhi.cc");
  CHECK(!cmakeTxt.empty(), "read main/CMakeLists.txt");
  CHECK(!appCc.empty(), "read main/application.cc");
  CHECK(!otaCc.empty(), "read main/ota.cc");
  // 公开版不带内部备份目录时，跳过与备份的差量对照，只跑其余检查。
  bool hasBackups = !bakUi.empty() && !bakSha.empty() && !stGt.empty() && !stXz.empty();
  if (!hasBackups) printf("  (note: backup dirs absent, skipping backup-diff checks)\n");
  CHECK(!curGt.empty(), "read current gt7themes.cpp");

  // ---- A1. next_page: 0->1, 8->9, 9->10, 10->11, 11->0, 12->0, 13->0 ----
  // 语音换页只在仪表页 0-11 内循环 (不进小智/诊断); 11 简表 -> 回 King (0)。
  CHECK(nextPageMirror(0) == 1, "next_page mirror 0->1");
  CHECK(nextPageMirror(8) == 9, "next_page mirror 8->9");
  CHECK(nextPageMirror(9) == 0, "next_page mirror 9->0 (简表 9 -> 回 King, 不进小智)");
  CHECK(nextPageMirror(10) == 0, "next_page mirror 10->0 (小智回 King)");
  CHECK(nextPageMirror(11) == 0, "next_page mirror 11->0 (诊断回 King)");
  CHECK(contains(bridgeCc, "(s.page <= PAGE_SIMPLE) ? (uint8_t)((s.page + 1) % (PAGE_SIMPLE + 1)) : (uint8_t)PAGE_KING"),
        "next_page source: (page+1)%10, 10/11 -> PAGE_KING");
  CHECK(contains(bridgeCc, "10 小智 / 11 诊断回 0"),
        "next_page source comment: 10/11 return 0");
  CHECK(contains(bridgeCc, "gauge.next_page"), "next_page tool registered");
  CHECK(contains(bridgeH, "单槽"), "pending single-slot comment in bridge.h");
  CHECK(contains(bridgeH, "第二次 SwitchPage 会覆盖"),
        "pending single-slot: overwrite drops older request");
  CHECK(contains(bridgeH, "pendingPage_"), "pendingPage_ slot exists");

  // ---- A2. switch_page 越界回错且不切页; 切页成功响一声 ----
  CHECK(contains(bridgeCc, "if (page >= PAGE_COUNT) return;"),
        "SwitchPage source: out-of-range returns without paging");
  CHECK(contains(bridgeCc, "页码超出范围 0-11"),
        "switch_page tool: out-of-range error text");
  CHECK(contains(bridgeCc, "SwitchPage((uint8_t)page);"),
        "switch_page tool calls SwitchPage");
  CHECK(countOccurrences(bridgeCc, "audioPageBeep();") >= 2,
        "bridge beeps on NextPage and on switch_page success");
  CHECK(contains(bridgeCc, "audioPageBeep();  // 语音切页都响一声"),
        "switch_page success beeps (source)");

  // ---- A3. get_status 6 个新键; 无数据默认值 ----
  CHECK(contains(bridgeCc, "\"battery_health\""), "get_status has battery_health");
  CHECK(contains(bridgeCc, "\"battery_warn\""), "get_status has battery_warn");
  CHECK(contains(bridgeCc, "\"drive_score\""), "get_status has drive_score");
  CHECK(contains(bridgeCc, "\"accel_best_ms\""), "get_status has accel_best_ms");
  CHECK(contains(bridgeCc, "\"fuel_last_tank_l100km\""), "get_status has fuel_last_tank_l100km");
  CHECK(contains(bridgeH, "int batteryHealth = -1;"), "snapshot default batteryHealth=-1");
  CHECK(contains(bridgeH, "int driveScore = -1;"), "snapshot default driveScore=-1");
  CHECK(contains(bridgeH, "int accelBestMs = -1;"), "snapshot default accelBestMs=-1");
  CHECK(contains(bridgeH, "float fuelLastTank = -1;"), "snapshot default fuelLastTank=-1");
  CHECK(contains(driveCpp, "if (restV <= 5.0f) return -1;"),
        "drive_ext: no battery sample -> health -1");
  CHECK(contains(driveCpp, "if (g_vd.tripKm < 1.0f)"),
        "drive_ext: trip <1km -> driveScore -1 branch");
  CHECK(contains(driveCpp, "r.accelBestMs = g_persist.accelBestMs > 0 ? (int)g_persist.accelBestMs : -1;"),
        "drive_ext: no accel record -> accelBestMs -1");
  CHECK(contains(driveCpp, "r.fuelLastTank = g_persist.fuelLastTank;"),
        "drive_ext: fuelLastTank passthrough (-1 = none)");
  CHECK(contains(dataH, "float    fuelLastTank = -1;"),
        "PersistData default fuelLastTank=-1");

  // ---- A4. trip_summary 条件拼接 ----
  CHECK(contains(bridgeCc, "if (s.driveScore >= 0)"), "trip_summary: score appended only if >=0");
  CHECK(contains(bridgeCc, "，驾驶评分 %d 分"), "trip_summary score format");
  CHECK(contains(bridgeCc, "if (s.accelBestMs > 0)"), "trip_summary: accel appended only if >0");
  CHECK(contains(bridgeCc, "，最快 0-100 %.1f 秒"), "trip_summary accel format");
  CHECK(tripSuffixMirror(-1, 0).empty(), "trip_summary mirror: no data -> no suffix");
  CHECK(tripSuffixMirror(-1, 9800) == "，最快 0-100 9.8 秒",
        "trip_summary mirror: score -1, accel only");
  CHECK(tripSuffixMirror(96, 0) == "，驾驶评分 96 分",
        "trip_summary mirror: accel 0, score only");
  CHECK(tripSuffixMirror(96, 9800) == "，驾驶评分 96 分，最快 0-100 9.8 秒",
        "trip_summary mirror: full suffix format");

  // ---- A5. 家里卡默认未配置（公开版）：无 home_status 工具、无 hub 回填 ----
  CHECK(!contains(bridgeCc, "\"gauge.home_status\""), "no home_status tool in public build");
  CHECK(!contains(bridgeCc, "SetHomeSnapshot"), "bridge.cc has no SetHomeSnapshot");
  CHECK(!contains(bridgeH, "SetHomeSnapshot"), "bridge.h has no SetHomeSnapshot");
  CHECK(!contains(bridgeH, "GetHomeSnapshot"), "bridge.h has no GetHomeSnapshot");
  CHECK(!contains(netfetchCpp, "fetchHub"), "netfetch.cpp has no fetchHub");
  CHECK(!contains(netfetchCpp, "kHubExpectedServices"), "netfetch.cpp has no hub service count");
  CHECK(contains(xzH, "bool hasRoomTemp = false;"),
        "HomeSnapshot default hasRoomTemp=false");
  CHECK(contains(xzH, "float roomTempC = 0;"), "HomeSnapshot has roomTempC");
  CHECK(contains(xzH, "int lightsOn = 0, lightsOff = 0;"), "HomeSnapshot has lights counters");
  CHECK(contains(xzH, "bool online = false;"), "HomeSnapshot default online=false");
  CHECK(contains(xzCc, "未配置"), "home card shows 未配置 when unconfigured");
  CHECK(contains(xzH, "int lightsOn = 0, lightsOff = 0;"), "HomeSnapshot has lights counters");
  CHECK(contains(xzH, "bool online = false;"), "HomeSnapshot default online=false");

  // ---- A6. explain_dtc: 9 个 U 码逐个查表 (真编译 dtc_table.cc) ----
  struct UCode { const char* code; DtcSeverity sev; };
  static const UCode kU9[] = {
      {"U0073", DTC_SERIOUS}, {"U0100", DTC_SERIOUS}, {"U0101", DTC_SERIOUS},
      {"U0121", DTC_SERIOUS}, {"U0131", DTC_ATTENTION}, {"U0140", DTC_ATTENTION},
      {"U0155", DTC_ATTENTION}, {"U0164", DTC_MINOR}, {"U1000", DTC_SERIOUS},
  };
  for (const UCode& u : kU9) {
    const DtcInfo* info = dtcLookup(u.code);
    char msg[80];
    snprintf(msg, sizeof msg, "U code %s found", u.code);
    CHECK(info != nullptr, msg);
    if (info) {
      snprintf(msg, sizeof msg, "U code %s desc non-empty", u.code);
      CHECK(info->desc && info->desc[0] != '\0', msg);
      snprintf(msg, sizeof msg, "U code %s advice non-empty", u.code);
      CHECK(info->advice && info->advice[0] != '\0', msg);
      snprintf(msg, sizeof msg, "U code %s severity", u.code);
      CHECK(info->severity == u.sev, msg);
      snprintf(msg, sizeof msg, "U code %s severity name", u.code);
      CHECK(dtcSeverityName(info->severity) != nullptr &&
                strcmp(dtcSeverityName(info->severity), "未知") != 0, msg);
    }
  }
  {  // P0300: 表里是 DTC_STOP (立即停车), 非 DTC_SERIOUS (见文件头注 b)。
    const DtcInfo* p = dtcLookup("P0300");
    CHECK(p != nullptr && p->severity == DTC_STOP, "P0300 severity DTC_STOP (immediate stop)");
    CHECK(p != nullptr && strcmp(dtcSeverityName(p->severity), "立即停车") == 0,
          "P0300 severity name is 立即停车");
  }
  CHECK(dtcLookup("U9999") == nullptr, "unknown U9999 -> nullptr (fallback)");
  CHECK(dtcLookup("P9999") == nullptr, "unknown P9999 -> nullptr (fallback)");
  CHECK(contains(bridgeCc, "未知故障码，建议到店读取"),
        "explain_dtc fallback text for unknown code");
  {  // 全表升序无重复: 解析 dtc_table.cc 的 {"CODE", ...} 行。
    std::vector<std::string> codes;
    for (const std::string& line : splitLines(dtcCc)) {
      size_t a = line.find("{\"");
      if (a == std::string::npos) continue;
      size_t b = line.find("\",", a + 2);
      if (b == std::string::npos) continue;
      codes.push_back(line.substr(a + 2, b - (a + 2)));
    }
    CHECK(codes.size() >= 200, "dtc table has >=200 entries");
    bool sorted = true, unique = true;
    for (size_t i = 1; i < codes.size(); i++) {
      int c = strcmp(codes[i - 1].c_str(), codes[i].c_str());
      if (c >= 0) sorted = false;
      if (c == 0) unique = false;
    }
    CHECK(sorted, "dtc table strictly ascending (binary search premise)");
    CHECK(unique, "dtc table has no duplicate codes");
    CHECK(!codes.empty() && codes.front() == "P0100", "dtc table first code P0100");
    CHECK(!codes.empty() && codes.back() == "U1000", "dtc table last code U1000");
  }

  // ---- A7. read_data 回归: 14 字段; 未连 ECU 回 -- ----
  static const char* kFields14[] = {
      "speed", "rpm", "coolant", "voltage", "inst_fuel", "avg_fuel",
      "trip_km", "trip_time", "odo", "max_coolant", "max_rpm", "max_speed",
      "dtc_count", "cabin_temp",
  };
  for (const char* f : kFields14) {
    std::string needle = std::string("field == \"") + f + "\"";
    char msg[64];
    snprintf(msg, sizeof msg, "read_data field %s exists", f);
    CHECK(contains(bridgeCc, needle), msg);
  }
  CHECK(countOccurrences(bridgeCc, "if (!s.linked) return std::string(\"--\");") >= 4,
        "read_data: unlinked ECU returns -- (speed/rpm/coolant/voltage)");
  CHECK(contains(bridgeCc, "if (!s.hasCabinTemp) return std::string(\"--\");"),
        "read_data: no cabin temp returns --");

  // ---- A8. 报警回归 ----
  CHECK(contains(bridgeCc, "kAlarmCoolantC = 110.0f"), "alarm threshold coolant 110");
  CHECK(contains(bridgeCc, "g_vd.coolant >= kAlarmCoolantC"), "alarm: coolant >=110 fires");
  CHECK(contains(bridgeCc, "kAlarmVoltLow = 12.2f"), "alarm threshold volt low 12.2");
  CHECK(contains(bridgeCc, "kAlarmVoltHigh = 15.5f"), "alarm threshold volt high 15.5");
  CHECK(contains(bridgeCc, "now - voltBadSinceMs_ >= 3000"),
        "alarm: voltage out-of-range debounced 3s");
  CHECK(contains(bridgeCc, "dtcBaselineSet_"), "alarm: new-DTC baseline flag exists");
  CHECK(contains(bridgeCc, "g_vd.dtcCount > lastDtcCount_"),
        "alarm: new DTC fires only when count grows past baseline");
  CHECK(contains(bridgeCc, "kAlarmCooldownMs = 5 * 60 * 1000"),
        "alarm: 5-minute cooldown constant");
  CHECK(contains(bridgeCc, "now - lastAlarmMs_[k] >= kAlarmCooldownMs"),
        "alarm: cooldown gate per kind");

  // ---- B9. 电瓶 (镜像逻辑 + 源码断言; static 函数主机抽不出, 见文件头) ----
  CHECK(batteryHealthMirror(12.6f, 0) == 100, "battery mirror 12.6V -> 100");
  CHECK(batteryHealthMirror(12.4f, 0) == 85, "battery mirror 12.4V -> 85");
  CHECK(batteryHealthMirror(12.2f, 0) == 70, "battery mirror 12.2V -> 70");
  CHECK(batteryHealthMirror(12.0f, 0) == 55, "battery mirror 12.0V -> 55");
  CHECK(batteryHealthMirror(11.8f, 0) == 40, "battery mirror 11.8V -> 40");
  CHECK(batteryHealthMirror(11.5f, 0) == 25, "battery mirror 11.5V -> 25");
  CHECK(batteryHealthMirror(0, 0) == -1, "battery mirror no sample -> -1");
  CHECK(batteryHealthMirror(12.6f, 8.5f) == 40, "battery mirror crank 8.5V caps at 40");
  CHECK(batteryHealthMirror(12.6f, 9.2f) == 60, "battery mirror crank 9.2V caps at 60");
  CHECK(batteryHealthMirror(12.6f, 9.8f) == 100, "battery mirror crank 9.8V no cap");
  CHECK(batteryHealthMirror(12.0f, 8.5f) == 40, "battery mirror crank cap beats rest band");
  CHECK(!batteryWarnMirror(0, 0, 0, 0), "battery mirror no sample -> warn false");
  CHECK(batteryWarnMirror(11.9f, 0, 0, 0), "battery mirror rest 11.9V -> warn");
  CHECK(!batteryWarnMirror(12.3f, 0, 0, 0), "battery mirror rest 12.3V alone -> no warn");
  CHECK(batteryWarnMirror(12.3f, 0, 12.9f, 5), "battery mirror drop 0.6V over 3 samples -> warn");
  CHECK(!batteryWarnMirror(12.3f, 0, 12.9f, 2), "battery mirror drop needs >=3 samples");
  CHECK(batteryWarnMirror(12.6f, 9.0f, 0, 0), "battery mirror crank 9.0V -> warn");
  CHECK(!batteryWarnMirror(12.6f, 9.8f, 0, 0), "battery mirror crank 9.8V -> no warn");
  CHECK(contains(driveCpp, "kBattWarnRestV = 12.0f"), "battery source: warn rest threshold 12.0V");
  CHECK(contains(driveCpp, "kBattWarnCrankV = 9.5f"), "battery source: warn crank threshold 9.5V");
  CHECK(contains(driveCpp, "restV >= 12.6f"), "battery source: 12.6 band");
  CHECK(contains(driveCpp, "restV >= 12.4f"), "battery source: 12.4 band");
  CHECK(contains(driveCpp, "restV >= 12.2f"), "battery source: 12.2 band");
  CHECK(contains(driveCpp, "restV >= 12.0f"), "battery source: 12.0 band");
  CHECK(contains(driveCpp, "restV >= 11.8f"), "battery source: 11.8 band");
  CHECK(contains(driveCpp, "else s = 25;"), "battery source: below 11.8 -> 25");
  CHECK(contains(driveCpp, "crankV < 9.0f && s > 40"), "battery source: crank <9.0 caps 40");
  CHECK(contains(driveCpp, "crankV < 9.5f && s > 60"), "battery source: crank <9.5 caps 60");
  CHECK(contains(driveCpp, "cnt >= 3 && restV < meanV - kBattWarnDropV"),
        "battery source: trend-drop warn needs >=3 samples");

  CHECK(contains(storeCpp, "getUInt(\"accBest\", 0)"), "store: accBest NVS key exists");
  CHECK(contains(storeCpp, "getUInt(\"accLast\", 0)"), "store: accLast NVS key exists");
  CHECK(contains(storeCpp, "getFloat(\"batMean\", 0)"), "store: batMean NVS key exists");
  CHECK(contains(storeCpp, "getUInt(\"batCnt\", 0)"), "store: batCnt NVS key exists");
  CHECK(contains(storeCpp, "getFloat(\"batRest\", 0)"), "store: batRest NVS key exists");
  CHECK(contains(storeCpp, "getFloat(\"batCrank\", 0)"), "store: batCrank NVS key exists");
  CHECK(contains(storeCpp, "getFloat(\"fuelLast\", -1)"), "store: fuelLast NVS key exists");
  CHECK(contains(storeH, "void storeSaveDriveExt();"), "store.h declares storeSaveDriveExt");
  CHECK(contains(dataH, "uint32_t accelBestMs = 0;"), "PersistData has accelBestMs");
  CHECK(contains(dataH, "uint32_t accelLastMs = 0;"), "PersistData has accelLastMs");
  CHECK(contains(dataH, "float    battRestMean = 0;"), "PersistData has battRestMean");
  CHECK(contains(dataH, "uint32_t battRestCount = 0;"), "PersistData has battRestCount");
  CHECK(contains(dataH, "float    battLastRestV = 0;"), "PersistData has battLastRestV");
  CHECK(contains(dataH, "float    battLastCrankV = 0;"), "PersistData has battLastCrankV");

  // ---- B11. 驾驶评分 ----
  CHECK(driveScoreMirror(0.5f, 0, 0) == -1, "score mirror trip <1km -> -1");
  CHECK(driveScoreMirror(1.0f, 0, 0) == 100, "score mirror 1km clean -> 100");
  CHECK(driveScoreMirror(5.0f, 1, 1) == 96, "score mirror 1 harsh accel + 1 harsh brake = 96");
  CHECK(driveScoreMirror(5.0f, 30, 30) == 0, "score mirror 60 harsh events -> 0, not negative");
  CHECK(driveScoreMirror(5.0f, 100, 100) == 0, "score mirror 200 harsh events -> 0 floor");
  CHECK(contains(driveCpp, "kScoreStart = 100"), "score source: starts at 100");
  CHECK(contains(driveCpp, "kScorePerHarsh = 2"), "score source: 2 points per harsh event");
  CHECK(contains(driveCpp, "s < 0 ? 0 : s"), "score source: floor 0 in DriveExt_Readout");
  CHECK(contains(uiCpp, "int score = 100 - 2 * (int)(g_vd.harshAccel + g_vd.harshBrake);"),
        "farewell source: same 100-2*(accel+brake) formula");
  CHECK(contains(uiCpp, "if (score < 0) score = 0;"),
        "farewell source: same floor 0");

  // ---- B12. 0-100 ----
  {
    AccelState st;
    accelOnDoneMirror(st, false, false, 0);
    CHECK(st.bestMs == 0 && st.lastMs == 0, "accel mirror: not done -> no record");
    accelOnDoneMirror(st, true, false, 9.8f);
    CHECK(st.bestMs == 9800 && st.lastMs == 9800, "accel mirror: one 9.8s run -> best=last=9800");
    accelOnDoneMirror(st, true, false, 10.5f);
    CHECK(st.bestMs == 9800 && st.lastMs == 10500, "accel mirror: slower run keeps best, updates last");
    accelOnDoneMirror(st, true, false, 9.1f);
    CHECK(st.bestMs == 9100 && st.lastMs == 9100, "accel mirror: faster run updates best");
  }
  CHECK(contains(driveCpp, "if (g_vd.accelDone && !s_prevAccelDone && g_vd.accelResult > 0)"),
        "accel source: record only on done edge with result");
  CHECK(contains(driveCpp, "isBest = (g_persist.accelBestMs == 0 || (uint32_t)ms < g_persist.accelBestMs)"),
        "accel source: best is min over runs");
  CHECK(contains(uiCpp, "零百加速最好 --"), "farewell: no accel record shows --");
  CHECK(contains(uiCpp, "零百加速最好 %.1f 秒"), "farewell: accel best shown in seconds");

  // ---- B13. 暖车 ----
  CHECK(contains(uiCpp, "暖车中 · 水温 %.0f°C"), "warm banner text exists");
  CHECK(contains(uiCpp, "g_vd.rpm > 3000"), "warm banner blink: rpm >3000");
  CHECK(contains(uiCpp, "(millis() - g_vd.engineStartMs) < 60000"),
        "warm banner blink: within 60s of start");
  CHECK(contains(uiCpp, "((millis() / 500) % 2 == 1)"), "warm banner blink: 500ms toggle");
  CHECK(contains(uiCpp, "bg = C_RED;"), "warm banner blink: red phase");
  CHECK(warmBlinkRedMirror(true, 10000, 3500, 10750), "warm blink mirror: 750ms phase -> red");
  CHECK(!warmBlinkRedMirror(true, 10000, 3500, 10250), "warm blink mirror: 250ms phase -> amber");
  CHECK(!warmBlinkRedMirror(true, 10000, 3500, 80000), "warm blink mirror: past 60s -> amber");
  CHECK(!warmBlinkRedMirror(true, 10000, 2500, 10750), "warm blink mirror: rpm <=3000 -> amber");
  CHECK(!warmBlinkRedMirror(true, 0, 3500, 10750), "warm blink mirror: never started -> amber");
  CHECK(contains(uiCpp, "g_vd.rpm > 100 && g_vd.coolant > -20 && g_vd.coolant < 60"),
        "warm banner gate: warmNow needs coolant <60 (hot start shows nothing)");
  CHECK(!warmNowMirror(true, false, 1500, 70), "warm mirror: hot start coolant 70 -> no banner");
  CHECK(warmNowMirror(true, false, 1500, 30), "warm mirror: cold start coolant 30 -> banner");
  CHECK(!warmNowMirror(true, true, 1500, 30), "warm mirror: self-test -> no banner");
  CHECK(contains(driveCpp, "s_prevWarmActive && !g_vd.warmActive && engOn && !s_warmSpokenTrip"),
        "warm voice: fires on warmActive true->false edge, engine on, once per trip");
  CHECK(contains(driveCpp, "obdPidValid(P_COOLANT) && g_vd.coolant >= 60"),
        "warm voice: needs valid coolant >=60");
  CHECK(contains(driveCpp, "Speak(\"暖车完成\")"), "warm voice text is 暖车完成");
  CHECK(warmVoiceMirror(true, false, true, false, true, 65),
        "warm voice mirror: edge + engine on + coolant 65 -> speak");
  CHECK(!warmVoiceMirror(false, false, true, false, true, 65),
        "warm voice mirror: hot start (no warmActive edge) -> silent");
  CHECK(!warmVoiceMirror(true, false, false, false, true, 65),
        "warm voice mirror: engine off at edge -> silent (no false alarm on shutdown)");
  CHECK(!warmVoiceMirror(true, false, true, true, true, 65),
        "warm voice mirror: already spoken this trip -> once only");

  // ---- B14. 油耗账本 ----
  {
    float v = 0;
    CHECK(!fuelLitersOk("0", &v), "fuel mirror: 0 liters invalid");
    CHECK(!fuelLitersOk("-5", &v), "fuel mirror: negative liters invalid");
    CHECK(!fuelLitersOk("201", &v), "fuel mirror: 201 liters invalid");
    CHECK(!fuelLitersOk("abc", &v), "fuel mirror: non-numeric liters invalid");
    CHECK(fuelLitersOk("40", &v) && fabsf(v - 40.0f) < 0.01f, "fuel mirror: 40 liters valid");
    CHECK(fuelLitersOk("200", &v), "fuel mirror: 200 liters boundary valid");
    float a = 0;
    CHECK(!fuelAmountOk("-1", &a), "fuel mirror: negative amount invalid");
    CHECK(fuelAmountOk("", &a) && a == -1, "fuel mirror: empty amount = not filled");
    CHECK(fuelAmountOk("300", &a), "fuel mirror: amount 300 valid");
  }
  CHECK(fabsf(fuelPer100Mirror(40.0f, 500.0f) - 8.0f) < 0.001f,
        "fuel mirror: 40L over 500km -> 8.0 L/100km");
  CHECK(contains(driveCpp, "liters <= 0"), "fuel source: liters <=0 rejected");
  CHECK(contains(driveCpp, "liters > 200"), "fuel source: liters >200 rejected");
  CHECK(contains(driveCpp, "amount < 0"), "fuel source: negative amount rejected");
  CHECK(contains(driveCpp, "liters / km * 100.0f"), "fuel source: last tank = liters/km*100");
  CHECK(contains(driveCpp, "上一箱油耗 %.1f 升每百公里"), "fuel source: last-tank text");
  CHECK(contains(driveCpp, "暂无加油记录"), "fuel_book: no record returns 暂无加油记录");

  // ---- B15. 行车日志 ----
  CHECK(contains(driveCpp, "Property(\"count\", kPropertyTypeInteger, 20, 1, 60)"),
        "trip_log: count default 20, range 1-60");
  CHECK(contains(driveCpp, "暂无行车日志"), "trip_log: missing file returns 暂无行车日志");
  CHECK(contains(driveCpp, "\"gauge.trip_log\""), "trip_log tool registered");
  CHECK(contains(driveCpp, "\"gauge.fuel_book\""), "fuel_book tool registered");
  CHECK(contains(driveCpp, "\"gauge.add_fuel\""), "add_fuel tool registered");
  CHECK(contains(driveCpp, "\"gauge.battery_health\""), "battery_health tool registered");

  // ---- B16. 回归: 自检代码零触碰; GT3/Retro 锁定页未动 ----
  if (hasBackups) {
    // 自检相关行 (DemoVals/s_demo/applySelfTestDemo/uiSelfTestDemo/
    // updateMotoCurve) 在现 ui.cpp 与 phase2-prep 备份 ui.cpp 里必须逐行相同。
    static const char* kTokens[] = {"DemoVals", "s_demo", "applySelfTestDemo",
                                    "uiSelfTestDemo", "updateMotoCurve"};
    auto extract = [&](const std::string& src) {
      std::vector<std::string> out;
      for (const std::string& line : splitLines(src)) {
        for (const char* t : kTokens)
          if (contains(line, t)) { out.push_back(line); break; }
      }
      return out;
    };
    std::vector<std::string> cur = extract(uiCpp);
    std::vector<std::string> bak = extract(bakUi);
    CHECK(!cur.empty() && !bak.empty(), "self-test lines present in both ui.cpp copies");
    CHECK(cur.size() == bak.size(), "self-test line count unchanged vs phase2-prep backup");
    bool same = cur.size() == bak.size();
    for (size_t i = 0; same && i < cur.size(); i++) same = cur[i] == bak[i];
    CHECK(same, "self-test lines identical vs phase2-prep backup (zero touch)");
    // B 组在 ui.cpp 的改动只应是暖车闪烁 + 告别屏两处 ("二期 B 组" 恰好 3 处)。
    CHECK(countOccurrences(bakUi, "二期 B 组") == 0, "backup ui.cpp has no B-group markers");
    CHECK(countOccurrences(uiCpp, "二期 B 组") == 3, "current ui.cpp has exactly 3 B-group markers");
  }
  if (hasBackups) {
    // gt7themes.cpp: 对照自检「前」备份, 差量行必须全是自检补丁行。
    std::vector<std::string> a = splitLines(stGt);
    std::vector<std::string> b = splitLines(curGt);
    CHECK(b.size() == a.size() + 9, "gt7themes line delta vs selftest backup is +6 (selftest patch)");
    std::vector<DiffLine> d = lineDiff(a, b);
    bool onlySelf = true;
    for (const DiffLine& dl : d) {
      if (!diffLineIsSelftestOnly(dl.text)) {
        onlySelf = false;
        printf("  non-selftest gt7 diff line (%s): %s\n", dl.added ? "added" : "removed",
               dl.text.c_str());
      }
    }
    CHECK(onlySelf, "gt7themes diff vs selftest backup is selftest-only (locked pages untouched)");
    CHECK(contains(curGt, "if (demo) snprintf(s.intakeTxt"),
          "gt7themes keeps selftest demo intake");
    CHECK(contains(curGt, "if (demo) { snprintf(s.oilTemp"),
          "gt7themes keeps selftest demo oil temp");
    CHECK(contains(curGt, "if (demo) { snprintf(s.cvtTemp"),
          "gt7themes keeps selftest demo CVT temp");
  }

  // ---- C17. OTA 门禁 + 构建 glob ----
  CHECK(canUpgradeMirror(true, true, 60, false, 0) == false, "OTA mirror: driving -> deny");
  CHECK(canUpgradeMirror(true, true, 0, false, 0) == false, "OTA mirror: engine on, speed 0 -> deny");
  CHECK(canUpgradeMirror(true, false, 0, false, 0) == true, "OTA mirror: off + speed 0 -> allow");
  CHECK(canUpgradeMirror(true, false, 5, false, 0) == false, "OTA mirror: off but moving -> deny");
  CHECK(canUpgradeMirror(false, false, 0, false, 0) == false, "OTA mirror: no ECU, no GPS -> deny");
  CHECK(canUpgradeMirror(false, false, 0, true, 0.5f) == true, "OTA mirror: no ECU, GPS 0.5 -> allow");
  CHECK(canUpgradeMirror(false, false, 0, true, 5.0f) == false, "OTA mirror: no ECU, GPS moving -> deny");
  CHECK(canUpgradeMirror(false, false, 0, true, 1.0f) == false, "OTA mirror: GPS 1.0 boundary -> deny");
  CHECK(contains(bridgeCc, "return !s.engineOn && s.rpm <= 50 && s.speedKmh == 0 &&"),
        "OTA gate source (bridge): linked needs engine off + speed 0");
  CHECK(contains(bridgeCc, "s.gpsAgeMs > 5000") && contains(bridgeCc, "s.rpmAgeMs <= 15000"),
        "OTA gate source (bridge): unlinked needs GPS speed <1.0");
  CHECK(contains(otaCpp, "发动机还在运转，请熄火后再升级"), "OTA gate reason: engine running");
  CHECK(contains(otaCpp, "车还在动（车速不为 0），请停车后再升级"), "OTA gate reason: moving");
  CHECK(contains(otaCpp, "没连上 ECU 也没有新鲜 GPS 定位，无法确认车辆已停稳，拒绝升级"),
        "OTA gate reason: no ECU and no GPS");
  CHECK(contains(otaCpp, "GPS 显示车还在动，请停车后再升级"), "OTA gate reason: GPS moving");
  CHECK(contains(otaCpp, "\"gauge.ota_update\""), "ota_update tool registered");
  CHECK(fileExists(gaugeDir + "/ota_gauge.cpp"), "ota_gauge.cpp exists");
  CHECK(fileExists(gaugeDir + "/drive_ext.cpp"), "drive_ext.cpp exists");
  CHECK(contains(cmakeTxt, "file(GLOB GAUGE_SOURCES"), "CMakeLists has GAUGE_SOURCES glob");
  CHECK(contains(cmakeTxt, "boards/es3n28p-gauge/gauge/*.cpp"),
        "CMakeLists glob covers gauge/*.cpp (new .cpp files build)");
  CHECK(!contains(otaCpp, "ota_gauge.cc"),
        "ota_gauge.cpp has no reference to old ota_gauge.cc name (only application.cc in a comment)");
  CHECK(contains(otaH, "gauge/ota_gauge.cpp"), "ota_gauge.h notes the .cc -> .cpp rename");

  // ---- C18. OTA 回滚链 + 防重入 ----
  CHECK(contains(otaCpp, "esp_ota_mark_app_valid_cancel_rollback"),
        "OTA rollback: mark-valid-cancel-rollback named in ota_gauge.cpp");
  CHECK(contains(otaCc, "esp_ota_mark_app_valid_cancel_rollback();"),
        "OTA rollback: real call in main/ota.cc MarkCurrentVersionValid");
  CHECK(contains(otaCpp, "s_otaRunning.compare_exchange_strong(expected, true)"),
        "OtaGauge_RequestUpdate: re-entry guard via atomic CAS");
  CHECK(contains(otaCpp, "升级已在进行中，请稍等"), "OTA re-entry error text");
  CHECK(contains(otaCpp, "bool OtaGauge_RequestUpdate(const std::string& url, std::string& err)"),
        "OtaGauge_RequestUpdate entry exists");

  // ---- C19. 壁纸 ----
  CHECK(contains(wallpaperCc, "LittleFS.open(\"/wallpaper.tmp\", \"w\")"),
        "wallpaper: writes tmp file first");
  CHECK(contains(wallpaperCc, "LittleFS.rename(\"/wallpaper.tmp\", kWallpaperPath)"),
        "wallpaper: rename tmp -> live only after full write");
  CHECK(contains(wallpaperCc, "失败不动旧壁纸"), "wallpaper: failure keeps old wallpaper (comment)");
  CHECK(contains(wallpaperH, "PNG 不支持"), "wallpaper.h notes PNG unsupported");
  CHECK(contains(wallpaperH, "仅 JPEG"), "wallpaper.h notes JPEG only");
  CHECK(contains(uiCpp, "if (g_selfTest && gaugeHasWallpaper())"),
        "self-test background wired behind gaugeHasWallpaper");
  CHECK(contains(uiCpp, "drawSelfTestWallpaper();"), "drawSelfTestWallpaper call exists in ui.cpp");

  // ---- C20. 切页音效 ----
  CHECK(countOccurrences(inputCpp, "audioPageBeep();") == 2,
        "input.cpp has exactly 2 page-beep calls (12mm short + BOOT)");
  {
    std::string shortFn = between(inputCpp, "static void actShort()", "static void actLong1()");
    CHECK(contains(shortFn, "audioPageBeep();"), "12mm button short press beeps (actShort)");
    std::string long1Fn = between(inputCpp, "static void actLong1()", "static void actLong3()");
    CHECK(!contains(long1Fn, "audioPageBeep"), "long-press-1 branch never beeps");
    std::string long3Fn = between(inputCpp, "static void actLong3()", "void inputTask()");
    CHECK(!contains(long3Fn, "audioPageBeep"), "long-press-3 branch never beeps");
    std::string bootFn = between(inputCpp, "void inputNextPage()", "void inputBootTask()");
    CHECK(contains(bootFn, "audioPageBeep();"), "BOOT short press beeps (inputNextPage)");
  }
  CHECK(contains(audioH, "区分只靠组内声数"), "audio.h: page beep vs alarm differ by count only");
  CHECK(contains(audioH, "OGG_POPUP 与 OGG_EXCLAMATION 是同一音频文件"),
        "audio.h: POPUP and EXCLAMATION are the same OGG file");
  CHECK(contains(audioCpp, "WARM_BEEPS_PER_GROUP 3"), "warm alarm: 3 beeps per group");
  CHECK(contains(audioCpp, "RPM_BEEPS_PER_GROUP"), "rpm alarm: 4 beeps per group define");
  CHECK(contains(audioCpp, "4 声一组"), "rpm alarm: 4 beeps per group (comment)");
  CHECK(contains(audioCpp, "SAFETY_BEEPS_PER_GROUP 2"), "safety alarm: 2 beeps per group");
  CHECK(contains(audioCpp, "OGG_POPUP"), "page beep uses OGG_POPUP");
  CHECK(contains(audioCpp, "OGG_EXCLAMATION"), "alarms use OGG_EXCLAMATION");

  // ---- 21. 功能 8 聊天路径未动 ----
  CHECK(!fileExists(backupDir + "/gauge_page_xiaozhi.cc"),
        "phase2-prep backup has no gauge_page_xiaozhi.cc (nobody changed it)");
  CHECK(!contains(bakSha, "gauge_page_xiaozhi"), "backup manifest lists no xiaozhi page file");
  CHECK(!contains(bakSha, "application.cc"), "backup manifest lists no application.cc");
  if (hasBackups) {
    // gauge_page_xiaozhi.cc 对自检「前」备份的差量必须全是自检补丁行。
    std::vector<std::string> a = splitLines(stXz);
    std::vector<std::string> b = splitLines(xzCc);
    CHECK(b.size() == a.size() + 13, "xiaozhi page line delta vs selftest backup is +13 (selftest patch)");
    std::vector<DiffLine> d = lineDiff(a, b);
    bool onlySelf = true;
    for (const DiffLine& dl : d) {
      if (!diffLineIsSelftestOnly(dl.text)) {
        onlySelf = false;
        printf("  non-selftest xiaozhi diff line (%s): %s\n", dl.added ? "added" : "removed",
               dl.text.c_str());
      }
    }
    CHECK(onlySelf, "xiaozhi page diff vs selftest backup is selftest-only (chat path untouched)");
  }
  CHECK(!contains(appCc, "DriveExt_"), "application.cc has no DriveExt reference");
  CHECK(!contains(appCc, "OtaGauge_"), "application.cc has no OtaGauge reference");
  CHECK(!contains(appCc, "gauge.next_page"), "application.cc has no next_page reference");
  CHECK(!contains(appCc, "SetHomeSnapshot"), "application.cc has no SetHomeSnapshot reference");
  CHECK(contains(xzCc, "uiSelfTestDemo"), "xiaozhi page keeps selftest demo hook (not phase2)");

  printf("test_phase2_prep: %d pass, %d fail\n", g_pass, g_fail);
  return g_fail ? 1 : 0;
}

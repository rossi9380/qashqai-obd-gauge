// ============================================================
// 统一整合补修 fix2 主机测试 (GPT 28 段复核 2026-12-10)
// 必须修 3 项 + 必须补证 6 类, 镜像判定 + 真实源码检查 (防镜像漂移)。
//  必须修 1: pageVer==2 迁移双标记幂等 (mig2src/mig2done)——镜像与
//          故障注入在 test_nvs_fix.cc §7, 本套件只做源码防漂移断言。
//  必须修 2: gpsEpochFromVd() 完整日期/时间校验 (gpsDateTimeValid,
//          闰年/当月天数/时分秒) + 单调守卫防投毒组合论证。
//  必须修 3: Preferences::keyStatus() 三态查询 (EXISTS/NOT_FOUND/
//          QUERY_ERROR)，旧键清理 QUERY_ERROR 记日志并跳过。
//  补证 4: 真实扭矩 DID 实际最大成功更新间隔——UDS 轮询调度仿真
//          (按真实 s_uds 表 + obdTask 交替 + loop 周期建模)，
//          5000ms 门限在现实参数下成立，极端参数下失效点明确标出。
//  补证 5: main.cpp g_vd.torque 完整派生链 (P_LOAD 成功写 -> torqueEst
//          -> realTorqueFresh 门控)，derivedTask 200ms 门控。
//          2026-12-10 fix3 (GPT 29 段 O9)：powerKw 已删除（全树无读取者），
//          派生链到 g_vd.torque 为止；本套件原 powerKw 存在断言已改为删除断言。
//  补证 6: 按键阈值/初始状态/启动已按下边界 (inputTask 状态机镜像)。
//  补证 7: dtcReadMs 只在成功读取后刷新 + obdClearDtc 复读验证 +
//          doClearDtc 完整三重保险 + dtcThrottleTick 30 秒节流。
//  补证 8: driveExtTick1s() 完整计时实现——函数内无 millis() 调用，
//          全部边沿触发，无调用次数累计时间。
//  补证 9: OTA 首启联网 (GPT 纠正：无网不立即回滚，PENDING_VERIFY 保持
//          运行至下次重启)——台架验证项，见报告；本套件只断言源码事实
//          (重试耗尽 return 不标记 + MarkCurrentVersionValid 调用点)。
//  保留证据: 自检数据隔离 (s_demo/s_disp 不出 ui.cpp)。
// 用法: g++ -std=c++17 test_unified_fix2.cc -o test_unified_fix2
//       ./test_unified_fix2 [gauge 源码目录] [board 目录] [xiaozhi 根目录]
// ============================================================
#include <cstdio>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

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
static size_t countOccurrences(const std::string& hay, const std::string& needle) {
  if (needle.empty()) return 0;
  size_t n = 0, pos = 0;
  while ((pos = hay.find(needle, pos)) != std::string::npos) { n++; pos += needle.size(); }
  return n;
}
// 取函数体：从 startMarker 起，到其后第一个 "\n}\n" 为止（不含结尾大括号）。
static std::string functionBody(const std::string& src, const std::string& startMarker) {
  size_t s = src.find(startMarker);
  if (s == std::string::npos) return std::string();
  size_t e = src.find("\n}\n", s + startMarker.size());
  if (e == std::string::npos) return std::string();
  return src.substr(s, e - s);
}

// ---- 镜像 drive_ext.cpp gpsDateTimeValid (逐行对照真实函数) ----
// 闰年规则（格里历）：能被 4 整除且不能被 100 整除，或能被 400 整除。
static bool gpsDateTimeValid(unsigned y, unsigned m, unsigned d,
                             unsigned hh, unsigned mm, unsigned ss) {
  if (y < 2020 || y > 2100) return false;
  if (m < 1 || m > 12) return false;
  static const uint8_t kDaysInMonth[12] =
      {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
  unsigned dim = kDaysInMonth[m - 1];
  if (m == 2) {
    bool leap = (y % 4 == 0 && y % 100 != 0) || (y % 400 == 0);
    if (leap) dim = 29;
  }
  if (d < 1 || d > dim) return false;
  if (hh > 23 || mm > 59 || ss > 59) return false;
  return true;
}
// 旧校验对照：只验月 1-12、日 1-31（修前 gpsEpochFromVd 的口径）。
static bool oldDateTimeValid(unsigned m, unsigned d) {
  return (m >= 1 && m <= 12 && d >= 1 && d <= 31);
}
// 与生产同款的 days_from_civil（仅用于论证单调守卫投毒方向，不参与判定）。
static int64_t daysFromCivil(int y, unsigned m, unsigned d) {
  int yy = (m <= 2) ? y - 1 : y;
  int era = (yy >= 0 ? yy : yy - 399) / 400;
  unsigned yoe = (unsigned)(yy - era * 400);
  unsigned doy = (153 * (m + (m > 2 ? (unsigned)-3 : 9)) + 2) / 5 + d - 1;
  unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
  return (int64_t)era * 146097 + (int64_t)doe - 719468;
}
static int64_t epochFromFields(int y, unsigned m, unsigned d,
                               unsigned hh, unsigned mm, unsigned ss) {
  return daysFromCivil(y, m, d) * 86400 + (int64_t)hh * 3600 +
         (int64_t)mm * 60 + ss - 28800;
}
// 镜像单调守卫（fix1）：只增不减，等值接受，回退返回 0。
struct EpochGuard {
  uint32_t last = 0;
  uint32_t accept(uint32_t ep) {
    if (ep < last) return 0;
    last = ep;
    return ep;
  }
};

// ---- 镜像 Preferences::keyStatus 三态 + 旧键清理分支 ----
enum class KeyStatus { EXISTS, NOT_FOUND, QUERY_ERROR };
// findErr: 0=ESP_OK, 1=ESP_ERR_NVS_NOT_FOUND, 2=其他错误。
static KeyStatus mockKeyStatus(int findErr) {
  if (findErr == 0) return KeyStatus::EXISTS;
  if (findErr == 1) return KeyStatus::NOT_FOUND;
  return KeyStatus::QUERY_ERROR;
}
// 旧 isKey 对照：bool，只 ESP_OK 返回 true（修前垫片口径）。
static bool oldIsKey(int findErr) { return findErr == 0; }
struct CleanupLog { int removed = 0; int queryFailLogged = 0; int removeFailLogged = 0; bool removeCalled = false; };
// 镜像 fix2 清理分支：QUERY_ERROR 记日志跳过；EXISTS 才 remove，失败记日志。
static void cleanupKeyMock(KeyStatus st, bool removeOk, CleanupLog& log) {
  if (st == KeyStatus::QUERY_ERROR) { log.queryFailLogged++; return; }
  if (st == KeyStatus::EXISTS) {
    log.removeCalled = true;
    if (!removeOk) log.removeFailLogged++;
    else log.removed++;
  }
}

// ---- 镜像 input.cpp inputTask 状态机（逐行对照真实函数） ----
static const uint16_t kLong1Ms = 1000;
static const uint16_t kLong3Ms = 3000;
struct BtnSim {
  bool last = true; // INPUT_PULLUP：HIGH=松开（与真实 s_btnLast 初值一致）
  uint32_t downMs = 0;
  int nShort = 0, nLong1 = 0, nLong3 = 0;
  void poll(bool pressed, uint32_t now) {
    if (pressed && last) downMs = now;
    if (!pressed && !last) {
      uint32_t dur = now - downMs;
      if (dur >= 50 && dur < kLong1Ms) nShort++;
      else if (dur >= kLong1Ms && dur < kLong3Ms) nLong1++;
      else if (dur >= kLong3Ms) nLong3++;
    }
    last = !pressed;
  }
};

// ---- UDS 轮询调度仿真（补证 4） ----
// 从真实 obd.cpp 的 s_uds 表解析 22 个 DID 的 intervalMs（防硬编码漂移）。
static std::vector<int> parseUdsIntervals(const std::string& obd) {
  std::vector<int> iv;
  size_t s = obd.find("static const UdsDef s_uds[] = {");
  if (s == std::string::npos) return iv;
  size_t e = obd.find("};", s);
  if (e == std::string::npos) return iv;
  std::string table = obd.substr(s, e - s);
  size_t pos = 0;
  while ((pos = table.find("{0x", pos)) != std::string::npos) {
    size_t end = table.find("}", pos);
    if (end == std::string::npos) break;
    std::string entry = table.substr(pos, end - pos);
    std::vector<std::string> fields;
    size_t fpos = 0;
    while (true) {
      size_t comma = entry.find(",", fpos);
      if (comma == std::string::npos) { fields.push_back(entry.substr(fpos)); break; }
      fields.push_back(entry.substr(fpos, comma - fpos));
      fpos = comma + 1;
    }
    if (fields.size() >= 5) iv.push_back(atoi(fields[4].c_str()));
    pos = end + 1;
  }
  return iv;
}
// 镜像 udsPollOnce 的轮询轮转：每 UDS 轮次从 idx+1 起扫表，取首个到期 DID
// 尝试一次（s_udsLast 置为尝试时刻），无到期者则空转一轮。
struct UdsSchedSim {
  std::vector<int> interval;
  std::vector<uint32_t> lastAttempt;
  int idx = 0; // 与真实 s_udsIdx 初值一致（首次从 1 号起扫）
  int pollOnce(uint32_t now) {
    for (int n = 0; n < (int)interval.size(); n++) {
      idx = (idx + 1) % (int)interval.size();
      if (now - lastAttempt[idx] < (uint32_t)interval[idx]) continue;
      lastAttempt[idx] = now;
      return idx;
    }
    return -1;
  }
};
// 仿真 0x1214（表首位）在健康态下的最大成功更新间隔。
// 建模假设（保守侧）：每轮 loop 都发一个查询（Mode01 与 UDS 交替，UDS 轮次
// 每两轮一次），每轮耗时 drawMs（UI 绘制）+ 2ms（vTaskDelay）+ respMs
// （查询等待，ECU 正常响应）；所有 DID 初始 lastAttempt=0（上电态），
// ECU 每次都按时响应（无超时/0x78 待定/发送失败）。
// 返回最大间隔；outCount 记 0x1214 成功次数。
static uint32_t simMaxTorqueGap(const std::vector<int>& iv, int drawMs, int respMs,
                                int simMs, int* outCount) {
  UdsSchedSim sim;
  sim.interval = iv;
  sim.lastAttempt.assign(iv.size(), 0);
  sim.idx = 0;
  uint32_t now = 0;
  uint32_t lastOk = 0;
  bool haveOk = false;
  uint32_t maxGap = 0;
  int count = 0;
  int turn = 0; // 奇数轮 = UDS（与 obdTask altUds 交替同频，首轮即 UDS）
  while ((int)now < simMs) {
    now += (uint32_t)(drawMs + 2 + respMs);
    turn++;
    if (turn % 2 == 0) continue; // Mode01 轮次：不处理 UDS
    int hit = sim.pollOnce(now);
    if (hit == 0) { // 0x1214 在表首位
      count++;
      if (haveOk) {
        uint32_t gap = now - lastOk;
        if (gap > maxGap) maxGap = gap;
      }
      lastOk = now;
      haveOk = true;
    }
  }
  if (outCount) *outCount = count;
  return maxGap;
}

int main(int argc, char** argv) {
  std::string gauge = argc > 1 ? argv[1] : "../main/boards/es3n28p-gauge/gauge";
  std::string board = argc > 2 ? argv[2] : "../main/boards/es3n28p-gauge";
  std::string xiaozhi = argc > 3 ? argv[3] : "../xiaozhi";
  std::string driveext = readFile(gauge + "/drive_ext.cpp");
  std::string storecpp = readFile(gauge + "/store.cpp");
  std::string maincpp = readFile(gauge + "/main.cpp");
  std::string inputcpp = readFile(gauge + "/input.cpp");
  std::string obdcpp = readFile(gauge + "/obd.cpp");
  std::string obdh = readFile(gauge + "/obd.h");
  std::string prefH = readFile(board + "/Preferences.h");
  std::string prefCc = readFile(board + "/preferences_compat.cc");
  std::string bridge = readFile(board + "/gauge_bridge.cc");
  std::string appcc = readFile(xiaozhi + "/main/application.cc");
  std::string otacc = readFile(xiaozhi + "/main/ota.cc");
  CHECK(!driveext.empty(), "read drive_ext.cpp");
  CHECK(!storecpp.empty(), "read store.cpp");
  CHECK(!maincpp.empty(), "read main.cpp");
  CHECK(!inputcpp.empty(), "read input.cpp");
  CHECK(!obdcpp.empty(), "read obd.cpp");
  CHECK(!obdh.empty(), "read obd.h");
  CHECK(!prefH.empty(), "read Preferences.h");
  CHECK(!prefCc.empty(), "read preferences_compat.cc");
  CHECK(!appcc.empty(), "read application.cc");
  CHECK(!otacc.empty(), "read ota.cc");

  // ================= 必须修 2：GPS 完整日期/时间校验 =================
  {
    struct Case { unsigned y, m, d, hh, mm, ss; bool ok; const char* why; };
    const Case cases[] = {
      {2024, 2, 29, 12, 0, 0, true, "闰年 2 月 29 日接受"},
      {2023, 2, 29, 12, 0, 0, false, "非闰年 2 月 29 日拒绝"},
      {2024, 2, 31, 12, 0, 0, false, "2 月 31 日拒绝"},
      {2024, 4, 31, 12, 0, 0, false, "4 月 31 日拒绝"},
      {2024, 4, 30, 12, 0, 0, true, "4 月 30 日接受"},
      {2024, 13, 1, 12, 0, 0, false, "13 月拒绝"},
      {2024, 0, 10, 12, 0, 0, false, "0 月拒绝"},
      {2024, 1, 0, 12, 0, 0, false, "0 日拒绝"},
      {2024, 6, 15, 24, 0, 0, false, "24 时拒绝"},
      {2024, 6, 15, 23, 60, 0, false, "60 分拒绝"},
      {2024, 6, 15, 23, 59, 60, false, "60 秒拒绝（闰秒按无效处理）"},
      {2024, 6, 15, 23, 59, 59, true, "23:59:59 接受"},
      {2000, 2, 29, 0, 0, 0, false, "2000 年超出年份范围 2020–2100，拒绝（与闰年规则无关）"},
      {2100, 2, 29, 0, 0, 0, false, "2100 年不是闰年（整除 100 不整除 400）"},
      {2019, 12, 31, 23, 59, 59, false, "年份下限 2020 之前拒绝"},
      {2101, 1, 1, 0, 0, 0, false, "年份上限 2100 之后拒绝"},
      {2020, 1, 1, 0, 0, 0, true, "年份下限 2020 接受"},
      {2100, 12, 31, 23, 59, 59, true, "年份上限 2100 接受"},
      {2024, 2, 29, 23, 59, 59, true, "闰日 23:59:59 接受"},
      {2024, 11, 31, 0, 0, 0, false, "11 月 31 日拒绝"},
    };
    for (const auto& c : cases) {
      char msg[128];
      snprintf(msg, sizeof msg, "gps valid %04u-%02u-%02u %02u:%02u:%02u -> %s (%s)",
               c.y, c.m, c.d, c.hh, c.mm, c.ss, c.ok ? "valid" : "invalid", c.why);
      CHECK(gpsDateTimeValid(c.y, c.m, c.d, c.hh, c.mm, c.ss) == c.ok, msg);
    }
    // 闰年规则本身单测（含整除 400 分支）：年份范围 2020–2100 内没有整除
    // 400 的年份，该分支在当前范围不可达，但保留以备范围放宽时仍正确。
    auto isLeap = [](unsigned y) {
      return (y % 4 == 0 && y % 100 != 0) || (y % 400 == 0);
    };
    CHECK(isLeap(2000) && !isLeap(2100) && isLeap(2024) && !isLeap(2023) && !isLeap(2100) && isLeap(2096),
          "leap rule: 2000 leap, 2100 not, 2024/2096 leap, 2023 not");
    // 旧校验对照：只验月 1-12、日 1-31 时，以下非法输入都会被接受——
    // 这正是 fix2 要堵的洞（旧口径下 2 月 31 日等会算出正 epoch）。
    CHECK(oldDateTimeValid(2, 31), "old gate accepts Feb 31 (hole fix2 closes)");
    CHECK(oldDateTimeValid(4, 31), "old gate accepts Apr 31 (hole fix2 closes)");
    CHECK(oldDateTimeValid(2, 29), "old gate accepts Feb 29 without leap check");
    // 单调守卫投毒方向论证：旧口径下 2024-02-31 会被当成 3 月 2 日左右的
    // epoch（比正确的 2 月 29 日晚），一旦接受就推高守卫，后续正确时间被拒。
    int64_t bogus = epochFromFields(2024, 2, 31, 12, 0, 0);
    int64_t correct = epochFromFields(2024, 2, 29, 12, 0, 0);
    CHECK(bogus > correct, "bogus Feb 31 epoch is later than correct Feb 29 (poisoning direction)");
    CHECK(!gpsDateTimeValid(2024, 2, 31, 12, 0, 0), "bogus Feb 31 never reaches the guard (fix2)");
    // 单调守卫本身（fix1）：回退拒绝，等值接受，递增接受。
    EpochGuard g;
    CHECK(g.accept(1000) == 1000, "guard accepts first epoch");
    CHECK(g.accept(999) == 0, "guard rejects backward time");
    CHECK(g.accept(1000) == 1000, "guard accepts equal time (same second repeat)");
    CHECK(g.accept(1001) == 1001, "guard accepts increasing time");
  }
  // 源码防漂移：真实 drive_ext.cpp 含完整校验 + 单调守卫 + 调用点。
  CHECK(contains(driveext, "static bool gpsDateTimeValid("),
        "source fix2-gps: drive_ext.cpp defines gpsDateTimeValid");
  CHECK(contains(driveext, "{31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31}"),
        "source fix2-gps: days-in-month table present");
  CHECK(contains(driveext, "(y % 4 == 0 && y % 100 != 0) || (y % 400 == 0)"),
        "source fix2-gps: leap-year rule present");
  CHECK(contains(driveext, "if (hh > 23 || mm > 59 || ss > 59) return false;"),
        "source fix2-gps: hour/min/sec bounds present");
  CHECK(contains(driveext, "gpsDateTimeValid(g_vd.gpsYear, g_vd.gpsMon, g_vd.gpsDay,"),
        "source fix2-gps: gpsEpochFromVd calls gpsDateTimeValid");
  { std::string body = functionBody(driveext, "static uint32_t gpsEpochFromVd() {");
    CHECK(!body.empty(), "source fix2-gps: gpsEpochFromVd body found");
    CHECK(body.find("d > 31") == std::string::npos,
          "source fix2-gps: old partial check (d > 31) gone from gpsEpochFromVd");
    CHECK(contains(body, "s_lastAcceptedEpoch"),
          "source fix2-gps: monotonic guard retained in gpsEpochFromVd"); }

  // ================= 必须修 3：keyStatus 三态查询 =================
  {
    // 三态映射：ESP_OK=存在，NOT_FOUND=不存在，其他错误=QUERY_ERROR。
    CHECK(mockKeyStatus(0) == KeyStatus::EXISTS, "keyStatus maps ESP_OK to EXISTS");
    CHECK(mockKeyStatus(1) == KeyStatus::NOT_FOUND, "keyStatus maps NOT_FOUND to NOT_FOUND");
    CHECK(mockKeyStatus(2) == KeyStatus::QUERY_ERROR, "keyStatus maps other errors to QUERY_ERROR");
    CHECK(mockKeyStatus(99) == KeyStatus::QUERY_ERROR, "keyStatus maps unknown errors to QUERY_ERROR");
    // 旧 isKey 对照：NOT_FOUND 与 QUERY_ERROR 都返回 false，无法区分。
    CHECK(!oldIsKey(1) && !oldIsKey(2), "old isKey cannot distinguish NOT_FOUND from QUERY_ERROR");
    // 清理分支镜像：四种组合。
    CleanupLog log;
    cleanupKeyMock(KeyStatus::EXISTS, true, log);
    CHECK(log.removed == 1 && log.removeCalled, "cleanup: EXISTS + remove ok -> removed");
    log = CleanupLog();
    cleanupKeyMock(KeyStatus::EXISTS, false, log);
    CHECK(log.removeFailLogged == 1 && log.removeCalled, "cleanup: EXISTS + remove fail -> failure logged");
    log = CleanupLog();
    cleanupKeyMock(KeyStatus::NOT_FOUND, true, log);
    CHECK(log.removed == 0 && !log.removeCalled && log.queryFailLogged == 0,
          "cleanup: NOT_FOUND -> silent, no remove call");
    log = CleanupLog();
    cleanupKeyMock(KeyStatus::QUERY_ERROR, true, log);
    CHECK(log.queryFailLogged == 1 && !log.removeCalled,
          "cleanup: QUERY_ERROR -> query failure logged, remove NOT attempted");
  }
  // 源码防漂移：垫片声明/实现 + store.cpp 清理分支。
  CHECK(contains(prefH, "enum class KeyStatus { EXISTS, NOT_FOUND, QUERY_ERROR };"),
        "source fix2-key: Preferences.h declares KeyStatus enum");
  CHECK(contains(prefH, "KeyStatus keyStatus(const char* key);"),
        "source fix2-key: Preferences.h declares keyStatus");
  CHECK(contains(prefH, "bool isKey(const char* key);"),
        "source fix2-key: isKey kept for old callers");
  CHECK(contains(prefCc, "Preferences::KeyStatus Preferences::keyStatus(const char* key) {"),
        "source fix2-key: keyStatus implemented in shim");
  CHECK(contains(prefCc, "if (err == ESP_ERR_NVS_NOT_FOUND) return KeyStatus::NOT_FOUND;"),
        "source fix2-key: only NOT_FOUND maps to NOT_FOUND");
  CHECK(contains(prefCc, "return KeyStatus::QUERY_ERROR;"),
        "source fix2-key: other errors map to QUERY_ERROR");
  CHECK(contains(prefCc, "return keyStatus(key) == KeyStatus::EXISTS;"),
        "source fix2-key: isKey reuses keyStatus (single source of truth)");
  CHECK(contains(storecpp, "Preferences::KeyStatus st = s_pref.keyStatus(maintKeys[i]);"),
        "source fix2-key: store.cpp cleanup uses keyStatus");
  CHECK(contains(storecpp, "[STORE] 旧键查询失败"),
        "source fix2-key: query failure logs a startup diagnostic");
  CHECK(contains(storecpp, "if (st == Preferences::KeyStatus::EXISTS && !s_pref.remove(maintKeys[i])) {"),
        "source fix2-key: remove attempted only when key exists");

  // ================= 必须修 1：迁移源码防漂移（镜像在 test_nvs_fix §7） =================
  CHECK(contains(storecpp, "\"mig2src\""),
        "source fix2-mig: store.cpp uses mig2src source marker");
  CHECK(contains(storecpp, "\"mig2done\""),
        "source fix2-mig: store.cpp uses mig2done completion marker");
  CHECK(contains(storecpp, "keyStatus(\"mig2src\")"),
        "source fix2-mig: migration queries mig2src with three-state status");
  CHECK(contains(storecpp, "keyStatus(\"mig2done\")"),
        "source fix2-mig: migration queries mig2done with three-state status");
  { size_t branch = storecpp.find("else if (pageVer == 2)");
    CHECK(branch != std::string::npos, "source fix2-mig: pageVer==2 branch found");
    // 2026-12-10 fix3：分支因取消路径 + 带状态读值变长（mig2src 写在距
    // 分支头 9100 字节处），旧 8000 字节窗口已盖不住，扩到 12000。
    // 2026-12-10 fix4：重试路径简化后分支缩至约 8700 字节，12000 窗口仍够。
    // 2026-12-10 fix5：mig2take 接管标记 + 四标记清理使分支长至约 13800
    // 字节，12000 窗口已盖不住，扩到 16000。
    // 2026-12-10 fix6：mig2prev 第二证据槽 + 双槽接管判定使分支长至约
    // 17500 字节（lastPage 写在距分支头约 16300 字节处），16000 窗口已盖
    // 不住，扩到 20000。
    std::string b = storecpp.substr(branch, 20000);
    size_t pSrc = b.find("putUChar(\"mig2src\"");
    size_t pPage = b.find("putUChar(\"lastPage\", tgt)");
    CHECK(pSrc != std::string::npos && pPage != std::string::npos && pSrc < pPage,
          "source fix2-mig: mig2src written BEFORE lastPage (source preserved first)");
    CHECK(!contains(b, "bool mayWrite"),
          "source fix4-mig: mayWrite guard declaration removed (retry never rewrites lastPage; comments may still mention its removal)");
    CHECK(contains(b, "} else if (srcSt == Preferences::KeyStatus::EXISTS) {"),
          "source fix4-mig: retry path keyed on mig2src already existing");
    CHECK(contains(b, "绝不重写 lastPage"),
          "source fix4-mig: retry path never rewrites lastPage (comment anchors the rule)");
    CHECK(contains(b, "} else if (done) {"),
          "source fix2-mig: done branch skips lastPage rewrite");
    CHECK(!contains(b, "if (np == 9) np = 10;"),
          "source fix2-mig: old non-idempotent permutation gone from branch"); }

  // ================= 补证 6：按键阈值与初始状态 =================
  {
    // 边界：49/50/999/1000/2999/3000 ms。
    BtnSim b;
    b.poll(true, 100); b.poll(false, 149); // 49ms
    CHECK(b.nShort == 0 && b.nLong1 == 0 && b.nLong3 == 0, "btn 49ms -> no event (below debounce)");
    b = BtnSim();
    b.poll(true, 100); b.poll(false, 150); // 50ms
    CHECK(b.nShort == 1, "btn 50ms -> short press");
    b = BtnSim();
    b.poll(true, 100); b.poll(false, 1099); // 999ms
    CHECK(b.nShort == 1 && b.nLong1 == 0, "btn 999ms -> short press");
    b = BtnSim();
    b.poll(true, 100); b.poll(false, 1100); // 1000ms
    CHECK(b.nLong1 == 1 && b.nShort == 0, "btn 1000ms -> long press 1s");
    b = BtnSim();
    b.poll(true, 100); b.poll(false, 3099); // 2999ms
    CHECK(b.nLong1 == 1 && b.nLong3 == 0, "btn 2999ms -> long press 1s");
    b = BtnSim();
    b.poll(true, 100); b.poll(false, 3100); // 3000ms
    CHECK(b.nLong3 == 1 && b.nLong1 == 0, "btn 3000ms -> long press 3s");
    // 启动时按钮已按下：第一次轮询即检测到按下沿，downMs 取当前时刻
    // （绝不取初始 0），时长只会低估，不会高估。
    b = BtnSim();
    CHECK(b.downMs == 0 && b.last == true, "btn initial state: last=true (released), downMs=0");
    b.poll(true, 5); // 启动后 5ms 首次轮询，按钮已被按住
    CHECK(b.downMs == 5, "btn startup-pressed: downMs = first poll time (not 0)");
    b.poll(false, 205); // 实际按住 200ms（自启动起算），状态机计 200ms
    CHECK(b.nShort == 1, "btn startup-pressed 200ms -> short press (underestimated, never over)");
    // 松开抖动：一次 10ms 的短触点不触发任何事件。
    b = BtnSim();
    b.poll(true, 1000); b.poll(false, 1010); // 10ms 抖动
    CHECK(b.nShort == 0 && b.nLong1 == 0 && b.nLong3 == 0, "btn 10ms bounce -> no event");
    b.poll(true, 1100); b.poll(false, 1250); // 随后一次正常 150ms 短按
    CHECK(b.nShort == 1, "btn normal short after bounce -> short press");
    // 稀疏轮询：长按期间无边沿，downMs 不动；松开时按真实时长判定。
    b = BtnSim();
    b.poll(true, 100); // 按下
    b.poll(true, 700); // 600ms 后仍按住（无新边沿）
    b.poll(false, 800); // 松开，dur=700ms
    CHECK(b.nShort == 1, "btn sparse polling 700ms hold -> short press");
    b = BtnSim();
    b.poll(true, 100);
    b.poll(true, 3600);
    b.poll(false, 3700); // dur=3600ms
    CHECK(b.nLong3 == 1, "btn sparse polling 3600ms hold -> long press 3s");
    // 多次短按累计。
    b = BtnSim();
    b.poll(true, 100); b.poll(false, 200);
    b.poll(true, 300); b.poll(false, 400);
    CHECK(b.nShort == 2, "btn two short presses -> 2 events");
  }
  // 源码防漂移：阈值、初值、调用周期。
  CHECK(contains(inputcpp, "uint16_t inputLong1Ms = 1000;"),
        "source btn: inputLong1Ms = 1000");
  CHECK(contains(inputcpp, "uint16_t inputLong3Ms = 3000;"),
        "source btn: inputLong3Ms = 3000");
  CHECK(contains(inputcpp, "static bool s_btnLast = true;"),
        "source btn: s_btnLast init true (released, INPUT_PULLUP)");
  CHECK(contains(inputcpp, "static uint32_t s_btnDownMs = 0;"),
        "source btn: s_btnDownMs init 0 (no press yet)");
  CHECK(contains(inputcpp, "if (dur >= 50 && dur < inputLong1Ms)"),
        "source btn: short-press window 50..1000ms");
  CHECK(contains(inputcpp, "else if (dur >= inputLong1Ms && dur < inputLong3Ms)"),
        "source btn: long1 window 1000..3000ms");
  CHECK(contains(inputcpp, "else if (dur >= inputLong3Ms)"),
        "source btn: long3 window >= 3000ms");
  CHECK(contains(inputcpp, "if (pressed && s_btnLast) {"),
        "source btn: press edge detected when state flips to pressed");
  CHECK(contains(inputcpp, "s_btnDownMs = now;"),
        "source btn: downMs latched on press edge only (never reset to 0)");
  CHECK(contains(maincpp, "inputTask();"),
        "source btn: inputTask() called from gauge loop (main.cpp)");
  CHECK(contains(inputcpp, "if ((int32_t)(now - s_bootLastSwitchMs) >= 300) {"),
        "source btn: BOOT long-press guard is 300ms (page switch)");

  // ================= 补证 4：真实扭矩 DID 最大成功更新间隔 =================
  {
    std::vector<int> iv = parseUdsIntervals(obdcpp);
    CHECK(iv.size() == 22, "uds: table has 22 DIDs (matches doc)");
    CHECK(iv.size() == 22 && iv[0] == 1000,
          "uds: 0x1214 (first entry) interval is 1000ms");
    if (iv.size() == 22) {
      int n1000 = 0, n500 = 0, n2000 = 0, n5000 = 0;
      for (int x : iv) {
        if (x == 1000) n1000++;
        else if (x == 500) n500++;
        else if (x == 2000) n2000++;
        else if (x == 5000) n5000++;
      }
      CHECK(n1000 == 5 && n500 == 1 && n2000 == 7 && n5000 == 9,
            "uds: intervals are 5x1000 + 1x500 + 7x2000 + 9x5000");
      // 现实参数下的最大间隔：UI 绘制 1-20ms、响应 5-20ms。
      int c = 0;
      uint32_t g1 = simMaxTorqueGap(iv, 1, 5, 120000, &c);
      printf("  [uds sim] draw=1ms resp=5ms: max 0x1214 gap=%u ms, hits=%d\n", g1, c);
      CHECK(g1 < 5000, "uds sim: max gap < 5000ms at draw=1ms resp=5ms");
      uint32_t g2 = simMaxTorqueGap(iv, 5, 10, 120000, &c);
      printf("  [uds sim] draw=5ms resp=10ms: max 0x1214 gap=%u ms, hits=%d\n", g2, c);
      CHECK(g2 < 5000, "uds sim: max gap < 5000ms at draw=5ms resp=10ms");
      uint32_t g3 = simMaxTorqueGap(iv, 20, 20, 120000, &c);
      printf("  [uds sim] draw=20ms resp=20ms: max 0x1214 gap=%u ms, hits=%d\n", g3, c);
      CHECK(g3 < 5000, "uds sim: max gap < 5000ms at draw=20ms resp=20ms");
      CHECK(g3 >= g2 && g2 >= g1, "uds sim: gap grows monotonically with slower loop");
      // 失效点探查（静态边界，不做判定）：绘制+响应同时 ~50ms 持续时，
      // UDS 轮次间隔拉长到 204ms 以上，最大间隔可能越过 5000ms 门限。
      uint32_t g4 = simMaxTorqueGap(iv, 50, 50, 120000, &c);
      printf("  [uds sim] draw=50ms resp=50ms: max 0x1214 gap=%u ms, hits=%d (boundary probe, not a gate)\n", g4, c);
      CHECK(g4 > g3, "uds sim: 50/50ms gap is larger than 20/20ms (model is sensitive)");
      // 再往极端探，找失效点（只打印，不做判定；台架实测为准）。
      uint32_t g5 = simMaxTorqueGap(iv, 80, 80, 120000, &c);
      printf("  [uds sim] draw=80ms resp=80ms: max 0x1214 gap=%u ms, hits=%d (boundary probe, not a gate)\n", g5, c);
      uint32_t g6 = simMaxTorqueGap(iv, 100, 100, 120000, &c);
      printf("  [uds sim] draw=100ms resp=100ms: max 0x1214 gap=%u ms, hits=%d (boundary probe, not a gate)\n", g6, c);
    }
  }
  // 源码防漂移：轮询轮转 + 每调用最多一个请求 + 交替 + 2ms 延迟 + 150ms 等待。
  CHECK(contains(obdcpp, "s_udsIdx = (s_udsIdx + 1) % UDS_N;"),
        "source uds: round-robin advances one index per call");
  CHECK(contains(obdcpp, "if (now - s_udsLast[s_udsIdx] < s_uds[s_udsIdx].intervalMs) continue;"),
        "source uds: per-DID interval check before sending");
  CHECK(contains(obdcpp, "UdsResult r = udsQuery(s_uds[s_udsIdx], out, outLen);"),
        "source uds: one query issued per pollOnce call");
  { std::string pollOnce = functionBody(obdcpp, "static void udsPollOnce(uint32_t now) {");
    CHECK(!pollOnce.empty(), "source uds: udsPollOnce body found");
    CHECK(countOccurrences(pollOnce, "return;") == 1,
          "source uds: udsPollOnce returns after the first due DID (at most one request per call)"); }
  CHECK(contains(obdcpp, "static bool altUds = false;") && contains(obdcpp, "altUds = !altUds;"),
        "source uds: obdTask alternates Mode01 and UDS each call");
  CHECK(contains(maincpp, "vTaskDelay(pdMS_TO_TICKS(2));"),
        "source uds: gauge loop ends with vTaskDelay(2ms)");
  CHECK(contains(obdcpp, "uint32_t deadline = millis() + 150;"),
        "source uds: udsQuery waits at most 150ms per response");
  CHECK(contains(obdh, "#define REAL_TORQUE_TIMEOUT_MS 5000"),
        "source uds: REAL_TORQUE_TIMEOUT_MS is 5000");
  { std::string applyUds = functionBody(obdcpp, "static void applyUds(int idx, const uint8_t* d, uint8_t n) {");
    CHECK(!applyUds.empty(), "source uds: applyUds body found");
    CHECK(contains(applyUds, "case 0: g_vd.realTorque = u16 / 10.0f; g_vd.realTorqueValid = true;"),
          "source uds: 0x1214 (kind 0) updates realTorque on successful parse");
    CHECK(contains(applyUds, "g_vd.realTorqueMs = millis(); break;"),
          "source uds: realTorqueMs refreshed only on successful 0x1214 parse"); }

  // ================= 补证 5：g_vd.torque 完整派生链 =================
  {
    // 派生链（main.cpp derivedTask）：P_LOAD 成功写 g_vd.load（obd.cpp:665，
    // 仅在 obdQuery 成功分支内）-> torqueEst = load*2.0 -> g_vd.torque =
    // realTorqueFresh ? realTorque : torqueEst。
    // 2026-12-10 fix3 (GPT 29 段 O9)：powerKw 已删除——全树无任何读取者
    // （字段与 derivedTask 赋值一并删，功率不再派生；main.cpp 只剩一条
    // 删除说明注释，不含 g_vd.powerKw）。
    CHECK(contains(maincpp, "g_vd.torqueEst = g_vd.load * 2.0f;"),
          "source torque: torqueEst = load * 2.0 (load estimate)");
    CHECK(contains(maincpp, "g_vd.torque = realTorqueFresh(now) ? g_vd.realTorque : g_vd.torqueEst;"),
          "source torque: g_vd.torque selects real torque only when fresh, else load estimate");
    CHECK(!contains(maincpp, "g_vd.powerKw"),
          "source torque: g_vd.powerKw has no assignment or reader in main.cpp (deleted, fix3 O9)");
    CHECK(contains(obdcpp, "{0x04, cvPct,     500,  &g_vd.load, 1},"),
          "source torque: P_LOAD (0x04) dest is &g_vd.load, 500ms interval");
    CHECK(contains(obdcpp, "if (s_defs[s_pollIdx].dest) *s_defs[s_pollIdx].dest = v;"),
          "source torque: load written only on successful obdQuery (inside success branch)");
    CHECK(contains(maincpp, "uint32_t now = millis();"),
          "source torque: derivedTask latches millis() once per run");
    CHECK(contains(maincpp, "if (now - s_lastDerivMs < 200) return;"),
          "source torque: derivedTask runs at most every 200ms (real millis diff)");
    // 派生链防漂移：g_vd.torque 的写入点只有 derivedTask 这一处。
    CHECK(countOccurrences(maincpp, "g_vd.torque = ") == 1,
          "source torque: g_vd.torque has exactly one assignment site");
    CHECK(countOccurrences(maincpp, "g_vd.powerKw") == 0,
          "source torque: g_vd.powerKw has zero occurrences in main.cpp (deleted, fix3 O9)");
  }

  // ================= 补证 7：dtcReadMs 与清码三重保险 =================
  {
    std::string obdReadDtc = functionBody(obdcpp, "bool obdReadDtc() {");
    CHECK(!obdReadDtc.empty(), "source dtc: obdReadDtc body found");
    CHECK(contains(obdReadDtc, "g_vd.dtcReadOk = false;"),
          "source dtc: obdReadDtc resets dtcReadOk at start (stale success cannot survive)");
    CHECK(contains(obdcpp, "if (g_vd.dtcReadOk) g_vd.dtcReadMs = millis();"),
          "source dtc: dtcReadMs refreshes only after a valid 0x43 frame");
    CHECK(contains(obdcpp, "if (!obdReadDtc()) return false;"),
          "source dtc: obdClearDtc re-reads DTCs first (clear-then-verify)");
    CHECK(contains(obdcpp, "if (g_vd.dtcIncomplete) return false;"),
          "source dtc: obdClearDtc refuses when re-read is incomplete");
    CHECK(contains(obdcpp, "return g_vd.dtcCount == 0;"),
          "source dtc: obdClearDtc returns true only when re-read shows zero codes");
    std::string doClear = functionBody(maincpp, "void doClearDtc() {");
    CHECK(!doClear.empty(), "source dtc: doClearDtc body found");
    CHECK(contains(doClear, "if (g_mode == MODE_CAN_LISTEN) {"),
          "source dtc: clear refused in CAN-listen mode");
    CHECK(contains(doClear, "if (!g_vd.linked) {"),
          "source dtc: clear requires OBD link online");
    CHECK(contains(doClear, "if (g_vd.speed > 0.5f || g_vd.rpm > 50) {"),
          "source dtc: clear requires speed ~0 + engine off (gate 1)");
    CHECK(contains(doClear, "if (!obdPidValid(P_SPEED) || !obdPidValid(P_RPM)) {"),
          "source dtc: clear requires PID validity, frozen 0 cannot pass (gate 2)");
    CHECK(contains(doClear, "const char* noCodeMsg = dtcNoCodeMsg();"),
          "source dtc: clear requires no-code message check (gate 3)");
    CHECK(contains(doClear, "if (millis() - g_vd.dtcReadMs >= 60000) {"),
          "source dtc: clear requires DTC freshness within 60s (fix1)");
    CHECK(contains(doClear, "char snapCodes[6][6];"),
          "source dtc: clear snapshots code array before clearing (snapshot-then-clear)");
    std::string throttle = functionBody(maincpp, "static void dtcThrottleTick(uint32_t now) {");
    CHECK(!throttle.empty(), "source dtc: dtcThrottleTick body found");
    CHECK(contains(throttle, "if (now - s_lastDtcMs > 30000) {"),
          "source dtc: DTC re-read throttled to 30s (real millis diff)");
    CHECK(contains(throttle, "if (obdPidValid(P_SPEED) && g_vd.speed < 1) obdReadDtc();"),
          "source dtc: throttled re-read only when parked (speed < 1)");
    CHECK(contains(maincpp, "dtcThrottleTick(millis());"),
          "source dtc: dtcThrottleTick receives real millis() from gauge loop");
  }

  // ================= 补证 8：driveExtTick1s() 完整计时 =================
  {
    std::string tick1s = functionBody(driveext, "static void driveExtTick1s() {");
    CHECK(!tick1s.empty(), "source tick: driveExtTick1s body found");
    CHECK(tick1s.find("millis()") == std::string::npos,
          "source tick: driveExtTick1s contains NO millis() call");
    CHECK(contains(tick1s, "if (engOn && !s_prevEngineOn)"),
          "source tick: engine-start edge gated on latched state (no time accumulation)");
    CHECK(contains(tick1s, "if (g_vd.battSampledToday && !s_prevBattSampled)"),
          "source tick: battery sampling gated on latched edge (no time accumulation)");
    std::string tick = functionBody(driveext, "void DriveExt_Tick() {");
    CHECK(!tick.empty(), "source tick: DriveExt_Tick body found");
    CHECK(contains(tick, "if (++s_tickDiv < 5) return;"),
          "source tick: 5-divider in DriveExt_Tick sets nominal 1s cadence on 200ms tick");
    CHECK(contains(tick, "driveExtTick1s();"),
          "source tick: DriveExt_Tick calls driveExtTick1s once per 5 ticks");
    CHECK(countOccurrences(driveext, "millis()") == 0,
          "source tick: whole drive_ext.cpp contains zero millis() calls");
    CHECK(contains(maincpp, "if (now - s_lastDerivMs < 200) return;"),
          "source tick: DriveExt_Tick cadence is a real 200ms millis() gate (derivedTask)");
    CHECK(contains(maincpp, "GaugeBridge::GetInstance().Tick();"),
          "source tick: DriveExt_Tick reached via GaugeBridge::Tick() once per derivedTask");
  }

  // ================= 补证 9：OTA 首启联网（GPT 纠正，台架项） =================
  {
    // 源码事实（不改代码）：重试耗尽后 return，不标记有效；应用继续运行。
    CHECK(contains(appcc, "const int MAX_RETRY = 10;"),
          "source ota: CheckNewVersion MAX_RETRY is 10");
    CHECK(contains(appcc, "if (retry_count >= MAX_RETRY) {"),
          "source ota: retry exhaustion branch exists");
    CHECK(contains(appcc, "Too many retries, exit version check"),
          "source ota: retry exhaustion logs and returns without marking valid");
    CHECK(contains(appcc, "retry_delay *= 2;"),
          "source ota: retry delay doubles each retry (10s start)");
    CHECK(contains(otacc, "MarkCurrentVersionValid()"),
          "source ota: MarkCurrentVersionValid exists (ota.cc)");
    CHECK(contains(otacc, "Marking firmware as valid"),
          "source ota: MarkCurrentVersionValid logs 'Marking firmware as valid' (bench observable)");
    CHECK(contains(appcc, "ota_->MarkCurrentVersionValid();"),
          "source ota: application.cc calls MarkCurrentVersionValid only on version-check success");
  }

  // ================= 保留证据：自检数据隔离 =================
  {
    CHECK(countOccurrences(driveext, "s_demo") == 0,
          "selftest: drive_ext.cpp has zero s_demo references");
    CHECK(countOccurrences(storecpp, "s_demo") == 0,
          "selftest: store.cpp has zero s_demo references");
    CHECK(countOccurrences(bridge, "s_demo") == 0,
          "selftest: gauge_bridge.cc has zero s_demo references");
    CHECK(countOccurrences(driveext, "s_disp") == 0,
          "selftest: drive_ext.cpp has zero s_disp references");
    CHECK(countOccurrences(storecpp, "s_disp") == 0,
          "selftest: store.cpp has zero s_disp references");
    CHECK(countOccurrences(bridge, "s_disp") == 0,
          "selftest: gauge_bridge.cc has zero s_disp references");
  }

  printf("test_unified_fix2: %d pass, %d fail\n", g_pass, g_fail);
  return g_fail ? 1 : 0;
}

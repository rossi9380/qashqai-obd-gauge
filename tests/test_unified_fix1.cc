// ============================================================
// 统一整合补修 fix1 主机测试 (GPT 27 段第二轮 2026-12-10)
// 补修 3 项 + 静态补证 5 类, 镜像判定 + 真实源码检查 (防镜像漂移)。
//  补修 1: obd.cpp 真实扭矩独立时间戳 realTorqueMs + realTorqueFresh(now),
//          超时 5000ms (DID 0x1214 轮询周期 1000ms, 约 5 个正常周期)。
//  补修 2: T_POWER_HP / T_TORQUE_REAL / g_vd.torque 源头 / s_disp.torque 门控
//          统一用 realTorqueFresh; 其他 realTorqueValid 消费点已核:
//          语音查数据/驾驶评分无扭矩字段, g_vd.torque 唯一源头在 main.cpp
//          derivedTask (已改), 其余读 g_vd.torque。
//  补修 3: uiSampleHistory() 逐 PID 门控 (主历史成对、遥测三元组成对)。
//  补证 1: actLong3() 自检在最前、单次触发、tripConfirm/tripResetAll 已删、
//          doClearDtc 加 60 秒 DTC 新鲜度、input.h 注释同步两分支。
//  补证 2: 自检数据隔离 (演示值只进 s_demo/s_disp, 不进 g_vd, 不进 NVS/日志)。
//  补证 3: DriveExt_Tick() 唯一调用点 + storeSaveDriveExt() 调用闭环。
//  补证 4: 日志兼容 + NVS 三旧键清理 (isKey 守卫 + 失败日志) + 两个反向断言。
//  补证 5: 实际 OTA 分区表 (partitions/v2/16m-gauge.csv) + 首次启动标记/回滚。
//  另核: gpsEpochFromVd() 单调守卫 (时间回退返回 0)。
// 用法: g++ -std=c++17 test_unified_fix1.cc -o test_unified_fix1
//       ./test_unified_fix1 [gauge 源码目录] [board 目录] [xiaozhi 根目录]
// ============================================================
#include <cstdio>
#include <cstdint>
#include <cstring>
#include <cstdlib>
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
// 取函数体: 从 startMarker 起, 到其后第一个 "\n}\n" 为止 (不含结尾大括号)。
static std::string functionBody(const std::string& src, const std::string& startMarker) {
  size_t s = src.find(startMarker);
  if (s == std::string::npos) return std::string();
  size_t e = src.find("\n}\n", s + startMarker.size());
  if (e == std::string::npos) return std::string();
  return src.substr(s, e - s);
}

// ---- 镜像 obd.cpp realTorqueFresh (补修 1) ----
// 超时按 DID 实际轮询周期: intervalMs=1000ms, 健康间隔 ≤约 1.5 秒,
// 5000ms ≈ 5 个正常周期 (3 个以上健康更新周期 + 余量)。
static const uint32_t REAL_TORQUE_TIMEOUT_MS = 5000;
static bool realTorqueFresh(bool valid, uint32_t now, uint32_t ms) {
  return valid && (now - ms) < REAL_TORQUE_TIMEOUT_MS;
}
// 旧口径对照: 只看 valid 标志 (修前 T_TORQUE_REAL/T_POWER_HP/扭矩源头所用)。
static bool realTorqueValidOnly(bool valid) { return valid; }

// ---- 镜像 ui.cpp uiSampleHistory 门控 (补修 3) ----
// 主历史 (扭矩+车速) 成对: 扭矩源有效 (真扭矩新鲜 或 负荷 PID 有效) 且车速有效;
// 遥测三元组 (GPS 车速+转速+海拔) 成对: GPS 定位 且 转速有效。
struct Gates { bool pairOk; bool telOk; };
static Gates sampleGates(bool fresh, bool loadValid, bool speedValid,
                         bool gpsFix, bool rpmValid) {
  return {(fresh || loadValid) && speedValid, gpsFix && rpmValid};
}
// 旧门控对照: 车速/转速双双无效才跳过 (一有效即采, 含无效 PID 的旧值)。
static bool oldGateSamples(bool speedValid, bool rpmValid) {
  return speedValid || rpmValid;
}

// ---- 镜像 drive_ext.cpp gpsEpochFromVd 单调守卫 (另核) ----
struct EpochGuard {
  uint32_t last = 0;
  uint32_t accept(uint32_t ep) {
    if (ep == 0) return 0;
    if (ep < last) return 0;  // 时间回退: 拒绝, 不更新最后接受值
    last = ep;
    return ep;
  }
};

int main(int argc, char** argv) {
  std::string gauge = argc > 1 ? argv[1]
      : "../main/boards/es3n28p-gauge/gauge";
  std::string board = argc > 2 ? argv[2]
      : "../main/boards/es3n28p-gauge";
  std::string xiaozhi = argc > 3 ? argv[3] : "../xiaozhi";

  // ================= 补修 1: realTorqueFresh 镜像 =================
  // 健康运行: DID 每 1000ms 成功更新一次, 始终新鲜。
  CHECK(realTorqueFresh(true, 10000, 9500), "fix1: healthy 500ms after update -> fresh");
  CHECK(realTorqueFresh(true, 10500, 9500), "fix1: healthy 1000ms after update -> fresh");
  CHECK(realTorqueFresh(true, 11000, 9500), "fix1: healthy 1500ms after update -> fresh");
  // 边界: 严格小于 5000ms 才新鲜。
  CHECK(realTorqueFresh(true, 14999, 10000), "fix1: 4999ms after update -> fresh");
  CHECK(!realTorqueFresh(true, 15000, 10000), "fix1: exactly 5000ms after update -> stale");
  CHECK(!realTorqueFresh(true, 16000, 10000), "fix1: 6000ms stall -> stale");
  // valid 为假时永不新鲜 (未收到过响应 / 3 次失败已清 valid)。
  CHECK(!realTorqueFresh(false, 10000, 9500), "fix1: valid false -> not fresh even if ms recent");
  CHECK(!realTorqueFresh(false, 1000, 0), "fix1: never received (valid false, ms 0) -> not fresh");
  // millis 回绕: 无符号减法, 差值 < 2^31 时恒正确。
  CHECK(realTorqueFresh(true, 100, 0xFFFFFF00u), "fix1: millis wrap (100-0xFFFFFF00=356) -> fresh");
  CHECK(!realTorqueFresh(true, 6000, 0xFFFFFF00u), "fix1: millis wrap, 6000+356ms gap -> stale");
  // 旧口径对照: 轮询循环停转 6 秒, valid 标志仍 true (失败从未被记),
  // 旧口径继续认冻结值, 新口径判过期 —— 补修 1 正是修这个场景。
  CHECK(realTorqueValidOnly(true), "fix1: OLD logic still valid after 6s stall (proves the fix)");
  CHECK(!realTorqueFresh(true, 16000, 10000), "fix1: NEW logic stale after 6s stall");
  // 3 次失败进 TEMP_DISABLED 时 valid 已清: 两层防线不冲突。
  CHECK(!realTorqueFresh(false, 11000, 10000), "fix1: TEMP_DISABLED clears valid -> not fresh");

  // ================= 补修 3: uiSampleHistory 门控镜像 =================
  // 行车正常: 两组都采。
  { Gates g = sampleGates(true, true, true, true, true);
    CHECK(g.pairOk && g.telOk, "fix3: driving normal -> both groups sampled"); }
  // 车速有效、转速无效: 主历史采 (扭矩+车速同索引), 遥测三元组不采。
  { Gates g = sampleGates(true, true, true, true, false);
    CHECK(g.pairOk, "fix3: speed ok, rpm bad -> main pair sampled");
    CHECK(!g.telOk, "fix3: speed ok, rpm bad -> telemetry skipped (no stale rpm)");
    CHECK(oldGateSamples(true, false), "fix3: OLD gate would sample telemetry too (stale rpm)"); }
  // 车速无效、转速有效: 主历史不采 (旧门控会采冻结车速+扭矩), 遥测采。
  { Gates g = sampleGates(true, true, false, true, true);
    CHECK(!g.pairOk, "fix3: speed bad, rpm ok -> main pair skipped (no stale speed/torque)");
    CHECK(g.telOk, "fix3: speed bad, rpm ok -> telemetry sampled");
    CHECK(oldGateSamples(false, true), "fix3: OLD gate would sample main pair (stale speed)"); }
  // 双双无效: 两组都不采 (与旧门控一致, 不回归)。
  { Gates g = sampleGates(true, true, false, true, false);
    CHECK(!g.pairOk && !g.telOk, "fix3: both invalid -> nothing sampled");
    CHECK(!oldGateSamples(false, false), "fix3: OLD gate also skips when both invalid"); }
  // 真扭矩过期、负荷无效、车速有效: 主历史不采 (旧门控采冻结真扭矩)。
  { Gates g = sampleGates(false, false, true, true, true);
    CHECK(!g.pairOk, "fix3: torque stale + load invalid -> main pair skipped");
    CHECK(oldGateSamples(true, true), "fix3: OLD gate would sample stale torque"); }
  // 真扭矩过期、负荷有效、车速有效: 主历史采 (负荷估算口径, 与 s_disp 一致)。
  { Gates g = sampleGates(false, true, true, true, true);
    CHECK(g.pairOk, "fix3: torque stale + load valid -> main pair sampled (estimate)"); }
  // GPS 无定位、转速有效: 遥测不采 (旧门控采冻结 GPS 车速/海拔)。
  { Gates g = sampleGates(true, true, true, false, true);
    CHECK(!g.telOk, "fix3: no gps fix + rpm ok -> telemetry skipped (no stale gps)");
    CHECK(oldGateSamples(true, true), "fix3: OLD gate would sample telemetry (stale gps)"); }
  // s_histSeq 只在主历史有新采样时递增 (updateMotoCurve 的新采样信号)。
  { Gates g1 = sampleGates(true, true, false, true, true);   // 只采遥测
    Gates g2 = sampleGates(true, true, true, true, true);    // 两组都采
    int seq = 0;
    if (g1.pairOk) seq++;
    CHECK(seq == 0, "fix3: telemetry-only sample does not bump s_histSeq");
    if (g2.pairOk) seq++;
    CHECK(seq == 1, "fix3: main-pair sample bumps s_histSeq once"); }

  // ================= 另核: gpsEpochFromVd 单调守卫镜像 =================
  { EpochGuard g;
    CHECK(g.accept(1700000000u) == 1700000000u, "epoch: first valid time accepted");
    CHECK(g.accept(1700000060u) == 1700000060u, "epoch: increasing time accepted");
    CHECK(g.accept(1700000030u) == 0, "epoch: regression to older time rejected");
    CHECK(g.accept(1700000060u) == 1700000060u, "epoch: same second (repeat call) accepted");
    CHECK(g.accept(0) == 0, "epoch: 0 rejected");
    CHECK(g.accept(1700000120u) == 1700000120u, "epoch: later time accepted after a rejection");
    CHECK(g.last == 1700000120u, "epoch: rejected value did not move last accepted"); }

  // ================= 真实源码检查 (防镜像漂移) =================
  std::string obd = readFile(gauge + "/obd.cpp");
  std::string obdh = readFile(gauge + "/obd.h");
  std::string datah = readFile(gauge + "/data.h");
  std::string ui = readFile(gauge + "/ui.cpp");
  std::string maincpp = readFile(gauge + "/main.cpp");
  std::string inputcpp = readFile(gauge + "/input.cpp");
  std::string inputh = readFile(gauge + "/input.h");
  std::string storecpp = readFile(gauge + "/store.cpp");
  std::string driveext = readFile(gauge + "/drive_ext.cpp");
  std::string bridge = readFile(board + "/gauge_bridge.cc");
  CHECK(!obd.empty() && !obdh.empty() && !datah.empty() && !ui.empty() &&
        !maincpp.empty() && !inputcpp.empty() && !inputh.empty() &&
        !storecpp.empty() && !driveext.empty() && !bridge.empty(),
        "source: all fix1 files readable");

  // ---- 补修 1 源码 ----
  CHECK(contains(datah, "uint32_t realTorqueMs = 0;"),
        "source fix1: VehicleData has realTorqueMs field");
  CHECK(contains(obdh, "#define REAL_TORQUE_TIMEOUT_MS 5000"),
        "source fix1: timeout 5000ms (5x DID interval, not blind 2s)");
  CHECK(contains(obdh, "bool realTorqueFresh(uint32_t now);"),
        "source fix1: realTorqueFresh declared in obd.h");
  CHECK(contains(obd, "case 0: g_vd.realTorque = u16 / 10.0f; g_vd.realTorqueValid = true;"),
        "source fix1: applyUds case 0 parses real torque");
  CHECK(contains(obd, "g_vd.realTorqueMs = millis();"),
        "source fix1: timestamp updated only on successful parse (applyUds case 0)");
  CHECK(contains(obd, "bool realTorqueFresh(uint32_t now) {"),
        "source fix1: realTorqueFresh implemented in obd.cpp");
  CHECK(contains(obd, "(now - g_vd.realTorqueMs) < REAL_TORQUE_TIMEOUT_MS"),
        "source fix1: freshness is valid && (now - ms) < timeout");
  // 时间戳只在 case 0 出现一次: 发请求/超时/解析失败不刷新。
  CHECK(countOccurrences(obd, "realTorqueMs = ") == 1,
        "source fix1: realTorqueMs assigned exactly once (parse success only)");

  // ---- 补修 2 源码 ----
  CHECK(contains(maincpp, "g_vd.torque = realTorqueFresh(now) ? g_vd.realTorque : g_vd.torqueEst;"),
        "source fix2: torque source gated by realTorqueFresh (derivedTask)");
  CHECK(contains(ui, "if (realTorqueFresh(millis())) { num(g_vd.realTorque"),
        "source fix2: T_TORQUE_REAL uses realTorqueFresh");
  CHECK(contains(ui, "float tq = (realTorqueFresh(millis()) && g_vd.linked) ? g_vd.realTorque"),
        "source fix2: T_POWER_HP uses realTorqueFresh && linked (2s bound kept)");
  CHECK(contains(ui, "((realTorqueFresh(millis()) || obdPidValid(P_LOAD)) ? g_vd.torque : 0.0f)"),
        "source fix2: s_disp.torque gate uses realTorqueFresh (same caliber)");
  // 其余 realTorqueValid 消费点: 语音查数据/驾驶评分无扭矩字段;
  // s_disp.torque 门控已同步改用 realTorqueFresh (同口径)。
  // (注释里仍有 realTorqueValid 字样, 故按代码引用 g_vd.realTorqueValid 计数。)
  CHECK(countOccurrences(ui, "g_vd.realTorqueValid") == 0,
        "source fix2: ui.cpp no longer reads bare realTorqueValid in code");
  CHECK(countOccurrences(maincpp, "g_vd.realTorqueValid") == 0,
        "source fix2: main.cpp no longer reads bare realTorqueValid in code");

  // ---- 补修 3 源码 ----
  CHECK(contains(ui, "bool pairOk = (realTorqueFresh(nowMs) || obdPidValid(P_LOAD)) && obdPidValid(P_SPEED);"),
        "source fix3: main pair gated per-PID (fresh-or-load) && speed");
  CHECK(contains(ui, "bool telOk = g_vd.gpsFix && obdPidValid(P_RPM);"),
        "source fix3: telemetry triple gated per-PID (gpsFix && rpm)");
  CHECK(contains(ui, "if (!pairOk && !telOk) return;"),
        "source fix3: nothing sampled when both groups invalid");
  CHECK(countOccurrences(ui, "if (!obdPidValid(P_SPEED) && !obdPidValid(P_RPM)) return;") == 0,
        "source fix3: old either-valid gate gone from ui.cpp");
  CHECK(contains(ui, "// 阶段 4: 只在主历史有新采样时递增 (曲线刷新的新采样信号)。\n    s_histSeq++;"),
        "source fix3: s_histSeq bumps only on main-pair sample");
  CHECK(countOccurrences(ui, "s_histSeq++") == 1,
        "source fix3: s_histSeq++ appears once (main-pair branch only; demo uses s_demoHistSeq++)");

  // ---- 补证 1: actLong3 + tripConfirm ----
  CHECK(countOccurrences(inputcpp, "tripConfirm") == 0,
        "source ev1: tripConfirm gone from input.cpp");
  CHECK(countOccurrences(inputcpp, "tripResetAll") == 0,
        "source ev1: tripResetAll gone from input.cpp");
  CHECK(countOccurrences(inputh, "bool tripConfirm") == 0,
        "source ev1: tripConfirm field gone from NavState");
  CHECK(countOccurrences(datah, "void tripResetAll();") == 0,
        "source ev1: tripResetAll declaration gone from data.h");
  // actLong3 自检判断在最前: 在 actLong3 体内, g_selfTest 出现在 canToggleRecord 之前。
  { std::string body = functionBody(inputcpp, "static void actLong3() {");
    CHECK(!body.empty(), "source ev1: actLong3 body readable");
    size_t pSelf = body.find("g_selfTest");
    size_t pRec = body.find("canToggleRecord");
    size_t pDtc = body.find("doClearDtc");
    CHECK(pSelf != std::string::npos && pRec != std::string::npos && pSelf < pRec,
          "source ev1: actLong3 self-test check comes before record toggle");
    CHECK(pSelf != std::string::npos && pDtc != std::string::npos && pSelf < pDtc,
          "source ev1: actLong3 self-test check comes before clear-code");
    CHECK(contains(body, "if (g_vd.dtcCount > 0)"),
          "source ev1: actLong3 clear-code branch still requires dtcCount>0"); }
  // inputTask 只在松开时按总时长触发一次, 无重复: 动作调用只在松开分支。
  CHECK(contains(inputcpp, "if (!pressed && !s_btnLast) {  // 松开"),
        "source ev1: inputTask fires on release only (single trigger per press)");
  CHECK(countOccurrences(inputcpp, "actShort();") == 1 &&
        countOccurrences(inputcpp, "actLong1();") == 1 &&
        countOccurrences(inputcpp, "actLong3();") == 1,
        "source ev1: each action invoked exactly once per release cycle");
  // input.h 注释同步: 两分支, 无"保养确认"旧描述, 无"只在主页面生效"旧说法。
  CHECK(contains(inputh, "长按 3 秒: 两分支"),
        "source ev1: input.h header describes two branches");
  CHECK(countOccurrences(inputh, "保养确认") == 0,
        "source ev1: input.h has no stale maintenance-confirm description");
  CHECK(countOccurrences(inputh, "只在主页面生效") == 0,
        "source ev1: input.h drops inaccurate 'main page only' claim");
  CHECK(countOccurrences(inputcpp, "保养确认") == 0,
        "source ev1: input.cpp has no stale maintenance-confirm description");

  // ---- 补证 1 续: doClearDtc 60 秒新鲜度 ----
  CHECK(contains(maincpp, "if (millis() - g_vd.dtcReadMs >= 60000) {"),
        "source ev1: doClearDtc refuses when DTC data older than 60s");
  CHECK(contains(maincpp, "[DTC] 清码被拒: 故障码数据过期"),
        "source ev1: stale-DTC refusal logs a clear reason");

  // ---- 补证 2: 自检数据隔离 ----
  { std::string body = functionBody(ui, "static void applySelfTestDemo() {");
    CHECK(!body.empty(), "source ev2: applySelfTestDemo body readable");
    CHECK(countOccurrences(body, "g_vd.") == 0,
          "source ev2: applySelfTestDemo writes no g_vd (demo only enters s_demo)");
    CHECK(contains(body, "s_demo.rpm = rpm;"),
          "source ev2: applySelfTestDemo writes s_demo"); }
  CHECK(countOccurrences(driveext, "s_demo") == 0 && countOccurrences(driveext, "s_disp") == 0,
        "source ev2: drive_ext never reads demo/shadow values");
  CHECK(countOccurrences(storecpp, "s_demo") == 0 && countOccurrences(storecpp, "s_disp") == 0,
        "source ev2: store never reads demo/shadow values");
  CHECK(countOccurrences(bridge, "s_demo") == 0 && countOccurrences(bridge, "s_disp") == 0,
        "source ev2: gauge_bridge never reads demo/shadow values");
  // main.cpp 里 s_demo/s_disp 只出现在注释中 (自检影子变量说明), 无代码引用。
  { bool codeRef = false;
    std::istringstream lines(maincpp);
    std::string line;
    while (std::getline(lines, line)) {
      if (line.find("s_demo") == std::string::npos && line.find("s_disp") == std::string::npos) continue;
      size_t first = line.find_first_not_of(" \t");
      std::string trimmed = (first == std::string::npos) ? "" : line.substr(first);
      if (trimmed.rfind("//", 0) != 0) codeRef = true;
    }
    CHECK(!codeRef, "source ev2: main.cpp mentions s_demo/s_disp only in comments"); }

  // ---- 补证 3: DriveExt_Tick 唯一调用点 + storeSaveDriveExt 闭环 ----
  CHECK(countOccurrences(bridge, "DriveExt_Tick();") == 1,
        "source ev3: DriveExt_Tick() called exactly once (gauge_bridge Tick)");
  CHECK(countOccurrences(maincpp, "GaugeBridge::GetInstance().Tick()") == 1,
        "source ev3: GaugeBridge Tick() called exactly once (main derivedTask)");
  CHECK(countOccurrences(driveext, "void DriveExt_Tick() {") == 1,
        "source ev3: DriveExt_Tick() defined once");
  CHECK(countOccurrences(driveext, "storeSaveDriveExt();") == 3,
        "source ev3: storeSaveDriveExt() called at 3 sites, all in drive_ext.cpp");
  CHECK(countOccurrences(storecpp, "void storeSaveDriveExt() {") == 1,
        "source ev3: storeSaveDriveExt() defined once in store.cpp");
  CHECK(countOccurrences(maincpp, "storeSaveDriveExt()") == 0 &&
        countOccurrences(ui, "storeSaveDriveExt()") == 0 &&
        countOccurrences(bridge, "storeSaveDriveExt()") == 0,
        "source ev3: no storeSaveDriveExt() call outside drive_ext.cpp");
  // 5 分频: ++s_tickDiv < 5 时返回, 满 5 清零后执行 1 秒逻辑。
  CHECK(contains(driveext, "if (++s_tickDiv < 5) return;"),
        "source ev3: DriveExt_Tick 5-divider (200ms x5 = 1s)");
  CHECK(contains(driveext, "s_tickDiv = 0;"),
        "source ev3: divider resets after firing (no missed reset)");

  // ---- 补证 4: 日志兼容 + NVS 旧键清理 + 反向断言 ----
  // NVS 三旧键: begin() 成功后才删 (begin 失败提前 return 在 remove 之前)。
  { size_t pBegin = storecpp.find("if (!s_pref.begin(\"gauge\", false))");
    size_t pRemove = storecpp.find("keyStatus(maintKeys[i])");
    CHECK(pBegin != std::string::npos && pRemove != std::string::npos && pBegin < pRemove,
          "source ev4: NVS cleanup runs only after Preferences.begin() succeeds"); }
  CHECK(contains(storecpp, "const char* maintKeys[] = {\"maintBaseKm\", \"maintIntKm\", \"maintEp\"};"),
        "source ev4: three old maintenance keys listed for cleanup");
  // 2026-12-10 fix2: 清理改用三态 keyStatus()（GPT 28 段），QUERY_ERROR 记
  // 日志并跳过本键；存在而删除失败时记清理失败日志。isKey 的旧写法已替换。
  CHECK(contains(storecpp, "if (st == Preferences::KeyStatus::EXISTS && !s_pref.remove(maintKeys[i])) {"),
        "source ev4: remove() return value handled (keyStatus guard + failure branch)");
  CHECK(contains(storecpp, "[STORE] 旧键清理失败"),
        "source ev4: failed old-key removal logs a startup diagnostic");
  CHECK(contains(storecpp, "[STORE] 旧键查询失败"),
        "source ev4: keyStatus query failure logs a startup diagnostic (fix2)");
  // isKey 由板级 Preferences 垫片提供 (fix1 新增, 否则 remove() 的 false 无法
  // 区分"键不存在"与"删除失败")；fix2 补三态 keyStatus()（GPT 28 段）。
  { std::string prefH = readFile(board + "/Preferences.h");
    std::string prefCc = readFile(board + "/preferences_compat.cc");
    CHECK(!prefH.empty() && !prefCc.empty(), "source ev4: Preferences shim files readable");
    CHECK(contains(prefH, "bool isKey(const char* key);"),
          "source ev4: Preferences shim declares isKey");
    CHECK(contains(prefH, "KeyStatus keyStatus(const char* key);"),
          "source ev4: Preferences shim declares keyStatus (fix2)");
    CHECK(contains(prefCc, "nvs_find_key"),
          "source ev4: isKey/keyStatus implemented via nvs_find_key"); }
  // 反向断言 (GPT 建议): MCP 工具列表无 gauge.maintenance_done; get_status 无 maint_due。
  CHECK(countOccurrences(bridge, "maintenance_done") == 0,
        "source ev4: MCP tool list has no gauge.maintenance_done");
  CHECK(countOccurrences(bridge, "maint_due") == 0,
        "source ev4: get_status has no maint_due");
  CHECK(countOccurrences(driveext, "maintenance_done") == 0,
        "source ev4: drive_ext MCP tools have no gauge.maintenance_done");
  CHECK(countOccurrences(storecpp, "maintBaseKm") == 2 &&
        countOccurrences(storecpp, "maintIntKm") == 2 &&
        countOccurrences(storecpp, "maintEp") == 2,
        "source ev4: old maintenance keys appear twice (cleanup comment + cleanup list, no NVS read/write)");
  // 日志格式未动: tripLogSample / tripLogSummary / 加油 / 故障码记录不含保养字段。
  CHECK(contains(storecpp, "# TRIP END") || contains(maincpp, "# TRIP END"),
        "source ev4: trip summary log format still present (no field shift)");

  // ---- 补证 5: 实际 OTA 分区表 + 回滚 ----
  // sdkconfig is generated by the build and not in the repo, so a fresh
  // clone (CI) does not have it. The board config.json is the source of
  // truth that selects the partition table via sdkconfig_append.
  std::string boardConfig =
      readFile(xiaozhi + "/main/boards/es3n28p-gauge/config.json");
  std::string partCsv = readFile(xiaozhi + "/partitions/v2/16m-gauge.csv");
  std::string appcc = readFile(xiaozhi + "/main/application.cc");
  std::string otacc = readFile(xiaozhi + "/main/ota.cc");
  CHECK(!boardConfig.empty() && !partCsv.empty() && !appcc.empty() && !otacc.empty(),
        "source ev5: board config + partition csv + application.cc + ota.cc readable");
  CHECK(contains(boardConfig, "CONFIG_PARTITION_TABLE_CUSTOM_FILENAME=") &&
            contains(boardConfig, "partitions/v2/16m-gauge.csv"),
        "source ev5: build selects partitions/v2/16m-gauge.csv");
  CHECK(contains(partCsv, "ota_0,") && contains(partCsv, "ota_1,") && contains(partCsv, "otadata,"),
        "source ev5: partition table has dual OTA slots + otadata");
  CHECK(contains(partCsv, "0x10000,  0x400000"),
        "source ev5: ota_0 at 0x10000 size 0x400000 (4MB)");
  CHECK(contains(partCsv, "0x410000") && contains(partCsv, "0x810000") && contains(partCsv, "0xD10000"),
        "source ev5: slot boundaries ota_1 0x410000 / assets 0x810000 / littlefs 0xD10000 (no overlap)");
  CHECK(contains(appcc, "ota_->MarkCurrentVersionValid();"),
        "source ev5: first boot marks valid only after successful version check");
  CHECK(contains(appcc, "const int MAX_RETRY = 10;"),
        "source ev5: version check retries at most 10 times");
  CHECK(contains(appcc, "Too many retries, exit version check"),
        "source ev5: retry exhaustion returns WITHOUT marking valid (rollback risk confirmed)");
  CHECK(contains(otacc, "void Ota::MarkCurrentVersionValid()"),
        "source ev5: Ota::MarkCurrentVersionValid defined");
  CHECK(contains(otacc, "ESP_OTA_IMG_PENDING_VERIFY"),
        "source ev5: mark-valid only applies to PENDING_VERIFY images");

  // ---- 另核: gpsEpochFromVd 单调守卫源码 ----
  CHECK(contains(driveext, "static uint32_t s_lastAcceptedEpoch = 0;"),
        "source epoch: monotonic guard state exists");
  CHECK(contains(driveext, "if (epU < s_lastAcceptedEpoch) return 0;"),
        "source epoch: regression returns 0 without updating last accepted");

  printf("test_unified_fix1: %d passed, %d failed\n", g_pass, g_fail);
  return g_fail ? 1 : 0;
}

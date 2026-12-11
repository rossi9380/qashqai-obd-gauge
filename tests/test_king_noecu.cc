// ============================================================
// King 无 ECU 仍显数字专项主机测试 (58 号 2026-12-09)
// 根因: obdPidValid() (obd.cpp) 是锁存式有效标志, 无时效、无链路输入,
//   只在该 PID 连续 3 次轮询失败后才失效。ECU 断开后 King 须等约 8-12 秒
//   (22 个 PID 轮询 + UDS 交替, 每失败查询最长阻塞约 200ms) 才变 "--";
//   监听模式下 obdTask 直接返回、轮询停跑, valid 永不失效, 退出监听后
//   仍显示断开前的旧车速/转速。g_vd.linked (最近 2 秒内收到响应) 早已
//   存在但 obdPidValid 从不查它。
// 修: obdPidValid 增加 g_vd.linked && 门控 (仅此一处判断, 不动布局、
//   不动其他页代码、不清 g_vd 原始值、不动 obdPidHeld 诊断保持态)。
// 测: 镜像修正后判定 (含旧逻辑对照, 证明修的正是断开场景) + 真实源码
//   检查 (防镜像漂移)。台架无 ECU 本就显 "--" (B8 formatBigNum +
//   valid 初值 false, 54 号长跑帧 p54_t0_king.png 已证), 本测试覆盖
//   该场景不回归; 断开/超时/重连的板级时序须板测 (见 58 号报告)。
// 用法: g++ -std=c++17 test_king_noecu.cc -o test_king_noecu
//       ./test_king_noecu [gauge 源码目录]
// ============================================================
#include <cstdio>
#include <cstdint>
#include <cstring>
#include <cstdlib>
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

// ---- 镜像 obd.cpp (修正后版本, 与固件同款判定) ----
// obdPidValid: 越界 false; linked && valid && failCnt<3 && (未探明支持 || 支持)。
static bool pidValid(bool linked, bool valid, int failCnt,
                     bool supportKnown, bool supported) {
  return linked && valid && failCnt < 3 && (!supportKnown || supported);
}
// 旧逻辑 (修前, 无 linked 门控): 仅用于对照, 证明断开场景是本次修复点。
static bool pidValidOld(bool valid, int failCnt,
                        bool supportKnown, bool supported) {
  return valid && failCnt < 3 && (!supportKnown || supported);
}
// 镜像 obd.cpp g_vd.linked 维护: everLinked && now-lastRxMs<2000。
static bool linkedUpdate(bool everLinked, uint32_t now, uint32_t lastRxMs) {
  return everLinked && (now - lastRxMs < 2000);
}
// ---- 镜像 ui.cpp formatBigNum / dispRpmEff ----
static std::string formatBigNum(bool selfTest, bool valid, float v) {
  char buf[16];
  if (!selfTest && !valid) snprintf(buf, sizeof buf, "--");
  else snprintf(buf, sizeof buf, "%.0f", v);
  return std::string(buf);
}
static float dispRpmEff(bool selfTest, bool valid, float dispRpm) {
  return (selfTest || valid) ? dispRpm : 0.0f;
}

int main(int argc, char** argv) {
  std::string gauge = argc > 1 ? argv[1]
      : "../main/boards/es3n28p-gauge/gauge";

  // ---- 场景 1: 台架从未连过 ECU (bench no-ECU) ----
  // linked=false (everLinked 恒 false), valid 初值 false -> 无效 -> "--"。
  CHECK(!pidValid(false, false, 0, false, false),
        "bench: never linked + never valid -> invalid");
  CHECK(formatBigNum(false, pidValid(false, false, 0, false, false), 0.0f) == "--",
        "bench: speed shows --");
  CHECK(formatBigNum(false, pidValid(false, false, 0, false, false), 0.0f) == "--",
        "bench: rpm shows --");
  CHECK(dispRpmEff(false, pidValid(false, false, 0, false, false), 3000.0f) == 0.0f,
        "bench: needle/sweep rpmEff 0");

  // ---- 场景 2: 自检演示 (6 秒, 按设计显示演示值, 不受门控) ----
  CHECK(formatBigNum(true, false, 83.0f) == "83",
        "selftest: speed shows demo number");
  CHECK(formatBigNum(true, false, 6500.0f) == "6500",
        "selftest: rpm shows demo number");
  CHECK(dispRpmEff(true, false, 6500.0f) == 6500.0f,
        "selftest: needle follows demo rpm");

  // ---- 场景 3: 行车中正常 (ECU 在线, 两 PID 成功) ----
  CHECK(pidValid(true, true, 0, false, false),
        "driving: linked + valid -> valid (support unknown yet)");
  CHECK(pidValid(true, true, 0, true, true),
        "driving: linked + valid + supported -> valid");
  CHECK(formatBigNum(false, pidValid(true, true, 0, true, true), 68.0f) == "68",
        "driving: speed shows number");
  CHECK(dispRpmEff(false, pidValid(true, true, 0, true, true), 3200.0f) == 3200.0f,
        "driving: needle follows live rpm");

  // ---- 场景 4: ECU 断开 (本次缺陷核心) ----
  // 断开后 valid 标志仍 true、failCnt 仍 0 (须等 3 次失败轮询才清),
  // 但 linked 在末帧 2 秒后翻 false -> 新判定立即无效, 显 "--"。
  CHECK(!linkedUpdate(true, 10000, 8000),
        "disconnect: linked false 2s after last RX (10000-8000=2000)");
  CHECK(linkedUpdate(true, 9999, 8000),
        "disconnect: linked still true at 1999ms after last RX");
  CHECK(!linkedUpdate(false, 10000, 9000),
        "disconnect: everLinked false -> linked false");
  bool newInvalid = !pidValid(false, true, 0, true, true);
  bool oldStillValid = pidValidOld(true, 0, true, true);
  CHECK(newInvalid, "disconnect: new logic invalid despite valid flag still true");
  CHECK(oldStillValid,
        "disconnect: OLD logic still valid (proves the fix targets this case)");
  CHECK(formatBigNum(false, pidValid(false, true, 0, true, true), 68.0f) == "--",
        "disconnect: speed shows -- not stale 68");
  CHECK(formatBigNum(false, pidValid(false, true, 0, true, true), 3200.0f) == "--",
        "disconnect: rpm shows -- not stale 3200");
  CHECK(dispRpmEff(false, pidValid(false, true, 0, true, true), 3200.0f) == 0.0f,
        "disconnect: needle/sweep drop to 0");

  // ---- 场景 5: 重连恢复 ----
  // 首帧恢复 linked, 随后成功轮询恢复 valid -> 数字回来 (不锁死在 "--")。
  CHECK(linkedUpdate(true, 20000, 19900),
        "reconnect: linked true on first RX after reconnect");
  CHECK(pidValid(true, true, 0, true, true),
        "reconnect: valid again after success poll");
  CHECK(formatBigNum(false, pidValid(true, true, 0, true, true), 12.0f) == "12",
        "reconnect: speed shows number again");
  // 成功一次清 failCnt: 之前攒了 2 次失败, 成功后 failCnt=0 -> 仍有效。
  CHECK(pidValid(true, true, 0, true, true),
        "reconnect: failCnt reset by success keeps valid");

  // ---- 场景 6: 其他失效口径不变 (不放宽、不收错) ----
  CHECK(!pidValid(true, true, 3, true, true),
        "failCnt>=3 -> invalid even when linked");
  CHECK(!pidValid(true, true, 250, true, true),
        "failCnt capped 250 -> invalid even when linked");
  CHECK(!pidValid(true, false, 0, true, true),
        "valid flag false -> invalid even when linked");
  CHECK(!pidValid(true, true, 0, true, false),
        "unsupported PID -> invalid even when linked");
  CHECK(pidValid(true, true, 2, true, true),
        "failCnt 2 (B14 容忍窗) -> still valid when linked");

  // ---- 真实源码检查 (防镜像漂移) ----
  std::string obd = readFile(gauge + "/obd.cpp");
  std::string ui = readFile(gauge + "/ui.cpp");
  CHECK(!obd.empty(), "source: obd.cpp readable");
  CHECK(!ui.empty(), "source: ui.cpp readable");
  CHECK(contains(obd, "return g_vd.linked && s_pids[idx].valid"),
        "source: obdPidValid gates on g_vd.linked");
  CHECK(contains(obd, "g_vd.linked = g_vd.everLinked && (now - s_lastRxMs < 2000);"),
        "source: linked is 2s RX freshness");
  CHECK(contains(obd, "if (s_listenMode) return;  // 监听模式不发 OBD"),
        "source: obdTask early-returns in listen mode (valid freezes there)");
  CHECK(contains(ui, "formatBigNum(spd, sizeof spd, s_disp.speed, P_SPEED);"),
        "source: King speed uses formatBigNum(P_SPEED)");
  CHECK(contains(ui, "formatBigNum(rpm, sizeof rpm, s_disp.rpm, P_RPM);"),
        "source: King rpm uses formatBigNum(P_RPM)");
  CHECK(contains(ui, "return (g_selfTest || obdPidValid(P_RPM)) ? s_disp.rpm : 0.0f;"),
        "source: dispRpmEff zeroes needle/sweep when invalid");
  CHECK(contains(obd, "return s_pids[idx].valid && s_pids[idx].failCnt > 0;"),
        "source: obdPidHeld unchanged (diag hold state, no linked gate)");

  // ---- fix4 2026-12-11: 首次上车无数据 bug 重探判定 (镜像 obdTask) ----
  // 根因: 熄火常电, ECU 未醒时支持探测放弃 -> 位图全空 + 永不重探。
  // 修: 位图空 + 听到广播 (ECU 已醒) 限速 10s 重探; 120s 周期安全网。
  auto shouldReprobe = [](bool supportKnown, bool bitmapEmpty, bool heard,
                          uint32_t now, uint32_t lastReset) {
    if (!supportKnown || !bitmapEmpty) return false;
    return (heard && now - lastReset >= 10000) || (now - lastReset >= 120000);
  };
  CHECK(!shouldReprobe(true, false, true, 200000, 0),
        "reprobe: normal running (bitmap non-empty) never reprobes");
  CHECK(!shouldReprobe(false, true, true, 200000, 0),
        "reprobe: probe in progress (not known) does not reprobe");
  CHECK(shouldReprobe(true, true, true, 100000, 0),
        "reprobe: empty bitmap + broadcast heard + 10s elapsed -> reprobe");
  CHECK(!shouldReprobe(true, true, true, 5000, 0),
        "reprobe: empty bitmap + heard but <10s since reset -> rate limited");
  CHECK(!shouldReprobe(true, true, false, 60000, 0),
        "reprobe: empty bitmap + no broadcast + <120s -> wait");
  CHECK(shouldReprobe(true, true, false, 120000, 0),
        "reprobe: empty bitmap + 120s safety net -> reprobe");
  CHECK(contains(obd, "if (s_supportKnown && supportBitmapEmpty())"),
        "source: reprobe gated on known + empty bitmap");
  CHECK(contains(obd, "canbusHeard(0x453) || canbusHeard(0x454)"),
        "source: reprobe listens for broadcast frames");
  CHECK(contains(obd, "resetSupportProbe();\n      resetUdsForReprobe();"),
        "source: reprobe resets support probe and UDS states");
  CHECK(contains(obd, "while (n++ < 128 && twai_receive(&rx, 0) == ESP_OK) canbusDecode(rx);"),
        "source: RX pump drains queue decoding broadcast frames");

  printf("test_king_noecu: %d passed, %d failed\n", g_pass, g_fail);
  return g_fail ? 1 : 0;
}

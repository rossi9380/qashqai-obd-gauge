// fix29 C组 (2026-12-14): 短按边沿锁存 / gauge 循环延时保底 1 tick /
// 串口帮助 WIFISAVE 示例去样例字符串。
// 镜像仿真 input.cpp 抖动簇状态机 + tick 换算模型 + 真实源码检查。
// 用法: ./test_fix29c [gauge目录] [board目录]
#include <cstdint>
#include <cstdio>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>
static int g_pass = 0, g_fail = 0;
#define CHECK(cond, msg) do { \
  if (cond) { g_pass++; } \
  else { g_fail++; printf("FAIL: %s (line %d)\n", msg, __LINE__); } \
} while (0)
static std::string readFile(const std::string& p) {
  std::ifstream f(p); if (!f) return std::string();
  std::ostringstream ss; ss << f.rdbuf(); return ss.str();
}
static bool has(const std::string& h, const std::string& n) {
  return h.find(n) != std::string::npos;
}

// ---- 镜像 input.cpp 状态机 (常量与源码断言绑定, 改一处须改两处) ----
static constexpr uint32_t kDebounceMs = 12;
static constexpr uint32_t kMinPressMs = 20;
static constexpr uint32_t kLong1Ms = 1000;
static constexpr uint32_t kLong3Ms = 3000;
struct Sim {
  struct Edge { uint32_t ms; bool pressed; };
  static constexpr size_t kCap = 16;  // 与源码一致: 留一格判空存 15 沿
  std::vector<Edge> q;
  bool overflow = false;
  bool stable = false, downValid = false, cluster = false;
  uint32_t downMs = 0, cStart = 0, cLast = 0, activity = 0;
  bool cFinal = false;
  int nShort = 0, nLong1 = 0, nLong3 = 0;
  void push(uint32_t ms, bool pressed) {  // ISR 锁存
    if (q.size() >= kCap - 1) { overflow = true; return; }
    q.push_back({ms, pressed});
  }
  void confirm() {
    if (!cluster) return;
    cluster = false;
    if (cFinal == stable) return;
    stable = cFinal;
    if (stable) { downMs = cStart; downValid = true; activity = cStart; return; }
    if (!downValid) return;
    downValid = false;
    uint32_t dur = cStart - downMs;
    if (dur >= kMinPressMs && dur < kLong1Ms) nShort++;
    else if (dur >= kLong1Ms && dur < kLong3Ms) nLong1++;
    else if (dur >= kLong3Ms) nLong3++;
  }
  void run(uint32_t now, bool pinPressed = false) {  // inputTask 一轮
    if (overflow) {
      overflow = false; q.clear(); cluster = false; downValid = false;
      stable = pinPressed;
      if (stable) activity = now;
      return;
    }
    std::vector<Edge> edges = q; q.clear();
    for (auto e : edges) {
      if (!cluster) {
        if (e.pressed == stable) continue;
        cluster = true; cStart = cLast = e.ms; cFinal = e.pressed;
      } else if ((uint32_t)(e.ms - cLast) < kDebounceMs) {
        cLast = e.ms; cFinal = e.pressed;
      } else {
        confirm();
        if (e.pressed != stable) {
          cluster = true; cStart = cLast = e.ms; cFinal = e.pressed;
        }
      }
    }
    if (cluster && (uint32_t)(now - cLast) >= kDebounceMs) confirm();
  }
  int actions() const { return nShort + nLong1 + nLong3; }
};
// 一次干净点按: down@t, up@t+dur, 之后跑一轮 inputTask
static Sim tap(uint32_t dur) {
  Sim s; s.push(1000, true); s.push(1000 + dur, false);
  s.run(1000 + dur + 50);
  return s;
}

int main(int argc, char** argv) {
  std::string gauge = argc > 1 ? argv[1] : "../main/boards/es3n28p-gauge/gauge";
  std::string board = argc > 2 ? argv[2] : "../main/boards/es3n28p-gauge";
  (void)board;
  std::string input = readFile(gauge + "/input.cpp");
  std::string maincpp = readFile(gauge + "/main.cpp");
  CHECK(!input.empty() && !maincpp.empty(), "read sources");

  // ---- 1 短按: 20-49ms 不再丢 (旧 dur>=50 全丢) ----
  CHECK(tap(20).nShort == 1, "20ms tap = short (new floor)");
  CHECK(tap(30).nShort == 1, "30ms tap = short (was lost)");
  CHECK(tap(49).nShort == 1, "49ms tap = short (was lost)");
  CHECK(tap(50).nShort == 1, "50ms tap = short (unchanged)");
  CHECK(tap(19).actions() == 0, "19ms = glitch ignored");
  CHECK(tap(5).actions() == 0, "5ms = glitch ignored");
  { // 按下+松开都落在两次轮询之间: 边沿锁存, 一轮回放仍出短按
    Sim s; s.push(100, true); s.push(130, false);
    s.run(500);  // 400ms 后才轮询到
    CHECK(s.nShort == 1, "tap between polls latched, not lost");
    CHECK(s.activity == 100, "activity = real press time, not poll time");
  }
  { // 按下/松开两端都抖动: 只出一下, 时长按簇首边沿算 (30ms)
    Sim s;
    s.push(0, true); s.push(3, false); s.push(6, true);   // 按下抖动簇
    s.push(30, false); s.push(33, true); s.push(36, false);  // 松开抖动簇
    s.run(200);
    CHECK(s.nShort == 1 && s.actions() == 1, "bounce both ends = one short");
  }
  { // 纯抖动簇末态回松开 (40ms 抖动串): 不误触
    Sim s;
    s.push(0, true); s.push(4, false); s.push(8, true); s.push(12, false);
    s.push(16, true); s.push(20, false); s.push(24, true); s.push(28, false);
    s.run(200);
    CHECK(s.actions() == 0, "bounce burst ending released = no action");
  }
  { // 快速双击 (间隔 30ms): 两下短按
    Sim s;
    s.push(0, true); s.push(30, false); s.push(60, true); s.push(90, false);
    s.run(300);
    CHECK(s.nShort == 2, "double tap 30ms apart = two shorts");
  }
  // 长按边界不变, 且只在松开时触发
  CHECK(tap(999).nShort == 1, "999ms = short");
  CHECK(tap(1000).nLong1 == 1, "1000ms = long1");
  CHECK(tap(2999).nLong1 == 1, "2999ms = long1");
  CHECK(tap(3000).nLong3 == 1, "3000ms = long3");
  {
    Sim s; s.push(0, true); s.run(100);
    CHECK(s.stable && s.actions() == 0, "held: press confirmed, no action yet");
    s.push(1500, false); s.run(1600);
    CHECK(s.nLong1 == 1, "release after hold = long1 once");
  }
  { // 边沿队列溢出: 重同步不产生幻影动作, 之后正常点按恢复
    Sim s;
    for (int i = 0; i < 20; i++) s.push(i * 2, i % 2 == 0);
    CHECK(s.overflow, "edge queue overflow flagged");
    s.run(100, true);  // 重同步时正按住
    s.push(130, false); s.run(200);
    CHECK(s.actions() == 0, "overflow resync release = no phantom action");
    s.push(300, true); s.push(330, false); s.run(400);
    CHECK(s.nShort == 1, "normal tap works after overflow resync");
  }
  // 源码: 边沿锁存接线与阈值
  CHECK(has(input, "attachInterrupt(digitalPinToInterrupt(BTN_PIN), btnIsr, CHANGE)"),
        "source: IO3 CHANGE interrupt latched");
  CHECK(has(input, "kBtnDebounceMs = 12"), "source: debounce cluster 12ms");
  CHECK(has(input, "kBtnMinPressMs = 20"), "source: min press 20ms");
  CHECK(has(input, "dur >= kBtnMinPressMs && dur < inputLong1Ms"),
        "source: short dispatch uses new floor");
  CHECK(!has(input, "dur >= 50"), "source: old 50ms floor gone");
  CHECK(has(input, "if (digitalRead(BTN_PIN) == LOW) btnPushEdge(true);"),
        "source: held-at-boot seeded");
  CHECK(has(input, "s_btnEdgeOverflow"), "source: overflow resync present");

  // ---- 2 循环延时: pdMS_TO_TICKS 整数换算模型 ----
  auto pdMsToTicks = [](uint32_t ms, uint32_t hz) { return ms * hz / 1000; };
  auto loopDelay = [&](uint32_t hz) {
    uint32_t d = pdMsToTicks(2, hz);
    return d == 0 ? 1u : d;
  };
  CHECK(pdMsToTicks(2, 100) == 0, "HZ=100: pdMS_TO_TICKS(2)=0 (busy wait, verified)");
  CHECK(loopDelay(100) == 1, "HZ=100: clamped to 1 tick");
  CHECK(loopDelay(1000) == 2, "HZ=1000: still 2ms");
  CHECK(1000 / 100 <= 33, "1 tick at HZ=100 (<=10ms) within uiTask 33ms frame gate");
  CHECK(has(maincpp, "TickType_t loopDelay = pdMS_TO_TICKS(2);"),
        "source: loop delay computed");
  CHECK(has(maincpp, "if (loopDelay == 0) loopDelay = 1;"),
        "source: loop delay clamped >=1 tick");
  CHECK(has(maincpp, "vTaskDelay(loopDelay);"), "source: clamped delay used");
  CHECK(!has(maincpp, "vTaskDelay(pdMS_TO_TICKS(2));"),
        "source: unclamped 2ms delay gone");

  // ---- 3 WIFISAVE 帮助: 只留占位符, 无样例热点名/密码样字符串 ----
  {
    std::string line;
    std::istringstream ss(maincpp);
    std::string l;
    while (std::getline(ss, l)) {
      if (has(l, "[CMD] WIFISAVE") && has(l, "保存 WiFi")) { line = l; break; }
    }
    CHECK(!line.empty(), "source: WIFISAVE help line found");
    CHECK(has(line, "WIFISAVE <SSID> <密码>"), "help uses placeholders");
    CHECK(!has(line, "如 WIFISAVE"), "help has no worked example");
  }

  printf("test_fix29c: %d pass, %d fail\n", g_pass, g_fail);
  return g_fail ? 1 : 0;
}

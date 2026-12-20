// P1-01 主机故障注入测试 (2026-12-14): 深度休眠通信丢失误判熄火
// + 定时唤醒静默核查 + 睡前外设关断。
// 核实背景: 旧 candCond=rpmGone&&spdGone&&!linked, gone 含样本
// 超时, 运行中拔 OBD 10 秒即误结算+误睡。修: 置信度四态, 超时
// 只进 UNKNOWN; 熄火确认须新鲜零转速+新鲜零车速+新鲜低压齐;
// 仅通信丢失禁结算禁睡 (任意久); 真熄火约 3 秒结束页、5 分钟睡。
// 本测试真编译生产 deepsleep.h (classifyEngine/decideSleep/
// decideSilentCheck), 状态机转移镜像 main.cpp engineStateTask,
// 另加真实源码检查防镜像漂移。
// 用法: g++ -std=c++17 -I<gauge> test_p1_01_deepsleep.cc -o test_p1_01_deepsleep
//       ./test_p1_01_deepsleep [gauge 源码目录] [board 目录]
#include <cstdio>
#include <cstdint>
#include <cstring>
#include <string>
#include "deepsleep.h"

static int pass = 0, fail = 0;
#define CHECK(c, name) do { if (c) { pass++; } else { fail++; \
  printf("FAIL: %s (line %d)\n", name, __LINE__); } } while (0)

using namespace deepsleep;

static std::string readFile(const std::string& p) {
  FILE* f = fopen(p.c_str(), "rb");
  if (!f) return "";
  std::string s; char buf[8192]; size_t n;
  while ((n = fread(buf, 1, sizeof buf, f)) > 0) s.append(buf, n);
  fclose(f); return s;
}
static bool contains(const std::string& s, const char* sub) {
  return s.find(sub) != std::string::npos;
}

// ---- 镜像 main.cpp engineStateTask 转移 + decideSleep 接线 ----
// 每拍 200ms。fresh* = 本拍有新样本 (时间戳推进); 不 fresh 时
// 样本变陈旧, 新鲜度按 main 同口径过期 (rpm/车速 2 秒, 电压 3 秒)。
enum EngState : uint8_t { ENG_OFF, ENG_RUNNING, ENG_CANDIDATE, ENG_UNKNOWN };
struct Sim {
  uint32_t now = 100000;
  uint32_t bootMs = 100000;
  EngState state = ENG_OFF;
  EngineConfidence conf = EngineConfidence::UNKNOWN;
  bool engineOn = false;
  bool latch = false;        // s_stopEvidenceLatched
  bool ran = false;          // s_ranSinceStopConfirmed
  uint32_t engOffEdgeMs = 0;
  uint32_t rpmZeroAcc = 0, voltLowAcc = 0;
  bool rpmZeroAnchored = false, voltLowAnchored = false;
  uint8_t startSamples = 0;
  int offCount = 0, startCount = 0;
  uint32_t lastOffAt = 0;
  uint32_t lastCanMs = 0, lastActivityMs = 0;
  bool timerWake = false, carSeen = true;
  SleepReason slept = SleepReason::NONE;
  uint32_t sleptAt = 0;
  // 输入
  float rpm = 0, speed = 0, voltage = 0;
  bool linked = false;
  uint32_t lastRpmOk = 0, lastSpdOk = 0, lastVoltOk = 0;

  void tick() {
    now += 200;
    bool rpmFresh = lastRpmOk && (int32_t)(now - lastRpmOk) < 2000;
    bool spdFresh = lastSpdOk && (int32_t)(now - lastSpdOk) < 2000;
    bool voltFresh = lastVoltOk && (int32_t)(now - lastVoltOk) < 3000;
    // 累计器 (镜像 B24/fix21: 只按新样本推进, 陈旧冻结, 推翻清零;
    // 电压陈旧 >=3 秒过期清零)
    if (rpmFresh && rpm <= 0.5f) {
      if (lastRpmOk == now) {  // 本拍新样本
        if (rpmZeroAnchored) rpmZeroAcc += 200;
        rpmZeroAnchored = true;
      }
    } else if (rpmFresh && rpm > 0.5f) {
      rpmZeroAcc = 0; rpmZeroAnchored = false;
    }
    if (voltFresh && voltage < kChargeVoltMinV) {
      if (lastVoltOk == now) {
        if (voltLowAnchored) voltLowAcc += 200;
        voltLowAnchored = true;
      }
    } else if (voltFresh) {
      voltLowAcc = 0; voltLowAnchored = false;
    } else if (!lastVoltOk || (int32_t)(now - lastVoltOk) >= 3000) {
      voltLowAcc = 0; voltLowAnchored = false;
    }

    EngineEvidence ev;
    ev.rpmFresh = rpmFresh; ev.rpm = rpm;
    ev.speedFresh = spdFresh; ev.speed = speed;
    ev.voltFresh = voltFresh; ev.voltage = voltage;
    ev.linked = linked;
    ev.rpmZeroAccMs = rpmZeroAcc;
    ev.voltLowAccMs = voltLowAcc;
    conf = classifyEngine(ev);

    if (conf == EngineConfidence::RUNNING) {
      if (state == ENG_OFF) {
        if (lastRpmOk == now && ++startSamples >= 2) {
          state = ENG_RUNNING; engineOn = true; startCount++;
          ran = true; latch = false; engOffEdgeMs = 0;
          rpmZeroAcc = 0; voltLowAcc = 0;
          rpmZeroAnchored = voltLowAnchored = false;
        }
      } else if (state != ENG_RUNNING) {
        state = ENG_RUNNING; engineOn = true;
      }
    } else {
      startSamples = 0;
      if (conf == EngineConfidence::STOP_CONFIRMED) {
        if (state != ENG_OFF) {
          state = ENG_OFF; engineOn = false; offCount++; lastOffAt = now;
          engOffEdgeMs = now; latch = true; ran = false;
          rpmZeroAcc = 0; voltLowAcc = 0;
          rpmZeroAnchored = voltLowAnchored = false;
        } else {
          latch = true;
        }
      } else if (state != ENG_OFF) {
        state = (conf == EngineConfidence::STOP_CANDIDATE) ? ENG_CANDIDATE
                                                           : ENG_UNKNOWN;
        engineOn = false;
      }
    }

    // 休眠判定 (镜像 derivedTask 接线)
    SleepInputs in;
    in.nowMs = now; in.bootMs = bootMs; in.carSeen = carSeen;
    in.engineOn = engineOn;
    in.rpmValid = rpmFresh && linked; in.rpm = rpm;
    in.speedValid = spdFresh && linked; in.speed = speed;
    in.voltValid = voltFresh && linked; in.voltage = voltage;
    in.engOffEdgeMs = engOffEdgeMs;
    in.lastCanMs = lastCanMs;
    in.lastActivityMs = lastActivityMs;
    in.timerWake = timerWake;
    in.confidence = conf;
    in.stopEvidenceLatched = latch;
    in.ranSinceStopConfirmed = ran;
    SleepReason r = decideSleep(in);
    if (r != SleepReason::NONE && slept == SleepReason::NONE) {
      slept = r; sleptAt = now;
    }
  }

  // 驱动一拍: fresh 标志决定样本时间戳是否推进; canFrame 决定
  // lastCanMs 是否刷新 (广播帧/OBD 应答)。
  void step(float r, float sp, float v, bool link,
            bool fRpm = true, bool fSpd = true, bool fVolt = true,
            bool canFrame = true) {
    rpm = r; speed = sp; voltage = v; linked = link;
    uint32_t t = now + 200;
    if (fRpm) lastRpmOk = t;
    if (fSpd) lastSpdOk = t;
    if (fVolt) lastVoltOk = t;
    if (canFrame) lastCanMs = t;
    tick();
  }
  void run(int ms, float r, float sp, float v, bool link,
           bool fRpm = true, bool fSpd = true, bool fVolt = true,
           bool canFrame = true) {
    for (int t = 0; t < ms; t += 200)
      step(r, sp, v, link, fRpm, fSpd, fVolt, canFrame);
  }
  // 通信全丢: 无新样本、无链路、无 CAN 帧 (拔 OBD/CAN 中断/TWAI 停
  // 在仪表侧的共同表现)。数值保持冻结旧值。
  void commLoss(int ms) { run(ms, rpm, speed, voltage, false,
                               false, false, false, false); }
  void startEngine() { run(1000, 800, 0, 14.2f, true); }
};

int main(int argc, char** argv) {
  // ---- 分类器单元 ----
  {
    EngineEvidence ev;  // 全无样本, 数值恰为 0
    CHECK(classifyEngine(ev) == EngineConfidence::UNKNOWN,
          "classify: no samples -> UNKNOWN not stop");
    ev.rpm = 0; ev.speed = 0; ev.voltage = 12.6f;  // 陈旧零值
    ev.rpmZeroAccMs = 99999; ev.voltLowAccMs = 99999;
    CHECK(classifyEngine(ev) == EngineConfidence::UNKNOWN,
          "classify: stale zero values -> UNKNOWN (timeout != stop)");
    ev.rpmFresh = true;  // 只有转速新鲜为 0
    CHECK(classifyEngine(ev) == EngineConfidence::STOP_CANDIDATE,
          "classify: fresh rpm0 partial -> CANDIDATE");
    ev.speedFresh = true; ev.voltFresh = true;
    CHECK(classifyEngine(ev) == EngineConfidence::STOP_CONFIRMED,
          "classify: fresh rpm0+speed0+lowvolt+durations -> CONFIRMED");
    ev.speed = 30;
    CHECK(classifyEngine(ev) == EngineConfidence::STOP_CANDIDATE,
          "classify: coasting speed>0 -> not confirmed");
    ev.speed = 0; ev.voltage = 14.2f;
    CHECK(classifyEngine(ev) == EngineConfidence::STOP_CANDIDATE,
          "classify: charging voltage -> not confirmed");
    ev.voltage = 12.6f; ev.rpm = 800;
    CHECK(classifyEngine(ev) == EngineConfidence::RUNNING,
          "classify: fresh rpm800 -> RUNNING");
    ev.rpm = 20;
    CHECK(classifyEngine(ev) == EngineConfidence::UNKNOWN,
          "classify: transition rpm20 -> UNKNOWN");
  }

  // ---- 故障注入 1: 运行中拔 OBD, 等 2 小时不睡不结算 ----
  {
    Sim s; s.startEngine();
    CHECK(s.state == ENG_RUNNING && s.startCount == 1, "fi1: engine running");
    s.run(60000, 2500, 60, 14.2f, true);  // 行驶 1 分钟
    s.commLoss(2 * 3600 * 1000);          // 拔掉, 等 2 小时
    CHECK(s.state == ENG_UNKNOWN, "fi1: pull OBD -> UNKNOWN");
    CHECK(s.offCount == 0, "fi1: pull OBD never settles/farewell");
    CHECK(s.slept == SleepReason::NONE, "fi1: pull OBD never sleeps (2h)");
    CHECK(s.engOffEdgeMs == 0, "fi1: no off edge, no sleep countdown");
  }
  // ---- 故障注入 2: CAN 中断 (广播+应答全停, 电压冻结 14.2) ----
  {
    Sim s; s.startEngine();
    s.run(30000, 1500, 0, 14.2f, true);   // 红灯怠速后 CAN 中断
    s.commLoss(3600 * 1000);
    CHECK(s.offCount == 0 && s.slept == SleepReason::NONE,
          "fi2: CAN interrupt 1h no settle no sleep");
  }
  // ---- 故障注入 3: TWAI 停 (同上, 但先有新鲜零转速候选再全丢) ----
  {
    Sim s; s.startEngine();
    s.run(1000, 0, 0, 14.2f, true);  // 熄火瞬间 rpm0 但电压还高: 候选
    CHECK(s.state == ENG_CANDIDATE, "fi3: fresh rpm0 high volt -> CANDIDATE");
    s.commLoss(3600 * 1000);         // TWAI 停, 证据永远补不齐
    CHECK(s.state == ENG_UNKNOWN && s.offCount == 0 &&
          s.slept == SleepReason::NONE,
          "fi3: TWAI stop after candidate -> UNKNOWN, no settle/sleep");
  }
  // ---- 故障注入 4: 拔后插回, 发动机还在转 -> 同趟继续 ----
  {
    Sim s; s.startEngine();
    s.commLoss(600000);  // 拔 10 分钟
    CHECK(s.state == ENG_UNKNOWN && s.offCount == 0, "fi4: unknown while unplugged");
    s.run(2000, 900, 0, 14.2f, true);  // 插回, 还在转
    CHECK(s.state == ENG_RUNNING && s.offCount == 0 && s.startCount == 1,
          "fi4: replug running -> resume same trip, no settle");
  }
  // ---- 故障注入 5: 拔期间真熄火, 插回钥匙 ON -> 证据齐才结算 ----
  {
    Sim s; s.startEngine();
    s.commLoss(600000);
    uint32_t t0 = s.now;
    s.run(10000, 0, 0, 12.6f, true);  // 插回, ECU 应答 rpm0/车速0/低压
    CHECK(s.offCount == 1, "fi5: replug after real stop settles once");
    CHECK(s.lastOffAt - t0 >= 2800 && s.lastOffAt - t0 <= 3800,
          "fi5: settle after ~3s fresh evidence, not instantly");
    s.commLoss(360000);  // ECU 休眠停答, 证据已锁存
    CHECK(s.slept == SleepReason::OFF_EDGE,
          "fi5: latched evidence sleeps after quiet (ECU asleep)");
  }

  // ---- 真熄火: 约 3 秒结束页, 5 分钟睡, 睡前不提前 ----
  {
    Sim s; s.startEngine();
    s.run(60000, 2000, 50, 14.2f, true);
    s.run(5000, 800, 0, 14.2f, true);  // 停车怠速
    uint32_t t0 = s.now;
    // 熄火: rpm0/车速0 新鲜, 电压跌 12.6, ECU 仍应答 (CAN 帧在)
    s.run(10000, 0, 0, 12.6f, true);
    CHECK(s.offCount == 1, "true-off: settles once");
    CHECK(s.lastOffAt - t0 >= 2800 && s.lastOffAt - t0 <= 3800,
          "true-off: farewell ~3s after stop");
    CHECK(s.slept == SleepReason::NONE, "true-off: no sleep before 5min");
    // ECU 休眠停答 + CAN 静默: 满 5 分钟睡 (活动静默同起算)
    s.commLoss(300000);
    CHECK(s.slept == SleepReason::OFF_EDGE, "true-off: sleeps at 5min quiet");
    CHECK(s.sleptAt - s.lastOffAt >= 300000 &&
          s.sleptAt - s.lastOffAt <= 320000,
          "true-off: sleep ~5min after off edge");
  }
  // ---- fix28 真熄火 CAN 一直活跃: 10分钟上限强制睡 ----
  {
    Sim s; s.startEngine();
    s.run(10000, 0, 0, 12.6f, true);  // 确认熄火
    CHECK(s.offCount == 1, "can-active: off confirmed");
    s.run(3600000, 0, 0, 12.6f, true);  // 模块一直广播/应答 1 小时
    CHECK(s.slept == SleepReason::OFF_EDGE, "fix28 can-active forced at cap");
  }
  // ---- 滑行熄火: 车速新鲜 >0 不确认, 停稳后才确认 ----
  {
    Sim s; s.startEngine();
    s.run(20000, 0, 40, 12.6f, true);
    CHECK(s.offCount == 0 && s.state == ENG_CANDIDATE,
          "coast: speed>0 blocks confirmation");
    s.run(10000, 0, 0, 12.6f, true);
    CHECK(s.offCount == 1, "coast: confirms after stop");
  }
  // ---- 车速 PID 超时 (其余证据齐): 不确认 (新鲜车速必须) ----
  {
    Sim s; s.startEngine();
    // rpm/电压新鲜, 车速样本停更 (fSpd=false), CAN 帧仍在
    s.run(30000, 0, 0, 12.6f, true, true, false, true, true);
    CHECK(s.offCount == 0 && s.slept == SleepReason::NONE,
          "speed-timeout: no confirmation without fresh speed");
  }
  // ---- 通电未启动: 证据齐只锁存, 不弹结束页, park 静默睡 ----
  {
    Sim s;  // 从未运转
    s.run(10000, 0, 0, 12.6f, true);
    CHECK(s.offCount == 0 && s.latch, "key-on-never-started: latch, no farewell");
    s.commLoss(400000);
    CHECK(s.slept == SleepReason::PARK, "key-on-never-started: park sleeps");
  }
  // ---- park: 开门 CAN 唤醒后无人打火, 静默 5 分钟睡 ----
  {
    Sim s;
    s.run(60000, 0, 0, 0, false, false, false, false, true);  // 只有广播帧
    CHECK(s.slept == SleepReason::NONE, "park: can activity defers");
    s.commLoss(400000);
    CHECK(s.slept == SleepReason::PARK, "park: quiet 5min sleeps");
  }

  // ---- 静默核查裁决 ----
  {
    SilentInputs si;
    si.bootMs = 100000; si.carSeen = true;
    si.nowMs = si.bootMs + 44000;
    CHECK(decideSilentCheck(si) == SilentOutcome::CONTINUE,
          "silent: quiet 44s continues");
    si.nowMs = si.bootMs + 45000;
    CHECK(decideSilentCheck(si) == SilentOutcome::RESLEEP,
          "silent: quiet 45s resleeps");
    si.carSeen = false;
    CHECK(decideSilentCheck(si) == SilentOutcome::EXIT_FAILSAFE,
          "silent: bench no-carSeen -> failsafe normal boot");
    si.carSeen = true; si.nowMs = si.bootMs + 10000; si.canSeen = true;
    CHECK(decideSilentCheck(si) == SilentOutcome::EXIT_ACTIVITY,
          "silent: CAN frame -> normal boot");
    si.canSeen = false; si.voltFresh = true;
    CHECK(decideSilentCheck(si) == SilentOutcome::EXIT_ACTIVITY,
          "silent: fresh voltage (ECU answering) -> normal boot");
    si.voltFresh = false; si.activity = true;
    CHECK(decideSilentCheck(si) == SilentOutcome::EXIT_ACTIVITY,
          "silent: button/serial -> normal boot");
    si.activity = false; si.confidence = EngineConfidence::RUNNING;
    CHECK(decideSilentCheck(si) == SilentOutcome::EXIT_ACTIVITY,
          "silent: running evidence -> normal boot");
  }
  // ---- 静默核查中打着车又通信丢失: 之后任意久不睡 ----
  {
    Sim s; s.timerWake = true;
    s.run(2000, 800, 0, 14.2f, true);  // 核查中打着车 (活动, 已退出静默)
    CHECK(s.state == ENG_RUNNING, "silent-then-run: running");
    s.commLoss(2 * 3600 * 1000);
    CHECK(s.offCount == 0 && s.slept == SleepReason::NONE,
          "silent-then-run: comm loss after run never sleeps");
  }
  // ---- decideSleep 直查: 运转后 UNKNOWN 三路径全禁 ----
  {
    SleepInputs in;
    in.nowMs = 10000000; in.bootMs = 0; in.carSeen = true;
    in.confidence = EngineConfidence::UNKNOWN;
    in.ranSinceStopConfirmed = true; in.stopEvidenceLatched = false;
    in.engOffEdgeMs = in.nowMs - 3600000;  // 即便有边沿时刻
    CHECK(decideSleep(in) == SleepReason::NONE,
          "decide: ran+unknown+no-latch off-edge blocked");
    in.engOffEdgeMs = 0; in.timerWake = true;
    CHECK(decideSleep(in) == SleepReason::NONE,
          "decide: ran+unknown timer path blocked");
    in.timerWake = false;
    CHECK(decideSleep(in) == SleepReason::NONE,
          "decide: ran+unknown park blocked");
    in.ranSinceStopConfirmed = false;  // 从未运转: park 放行
    CHECK(decideSleep(in) == SleepReason::PARK,
          "decide: never-ran park allowed");
  }
  // ---- PCAS 校验和期望值 (与 sensors.cpp 动态计算对照) ----
  {
    auto cs = [](const char* b) {
      uint8_t c = 0; for (const char* p = b; *p; p++) c ^= (uint8_t)*p;
      return c;
    };
    CHECK(cs("PCAS12,65535") == 0x1E, "pcas12 checksum 1E");
    CHECK(cs("PCAS06,0") == 0x1B, "pcas06 checksum 1B");
  }

  if (argc >= 3) {
    std::string gauge = argv[1], board = argv[2];
    std::string main = readFile(gauge + "/main.cpp");
    std::string ds = readFile(gauge + "/deepsleep.cpp");
    std::string dsh = readFile(gauge + "/deepsleep.h");
    std::string sensors = readFile(gauge + "/sensors.cpp");
    std::string audio = readFile(gauge + "/audio.cpp");
    std::string ui = readFile(gauge + "/ui.cpp");
    std::string boardcc = readFile(board + "/es3n28p_gauge_board.cc");
    std::string tft = readFile(board + "/tft_shim.cc");
    // 旧误判路径已删
    CHECK(!contains(main, "bool candCond"), "src: candCond deleted");
    CHECK(!contains(main, "bool rpmGone") && !contains(main, "bool spdGone"),
          "src: rpmGone/spdGone deleted");
    CHECK(contains(main, "ENG_UNKNOWN"), "src: UNKNOWN state in main");
    CHECK(contains(main, "classifyEngine"), "src: main uses classifier");
    CHECK(contains(main, "ranSinceStopConfirmed"), "src: sleep inputs carry latch flags");
    CHECK(contains(dsh, "freshStopEvidence"), "src: fresh evidence in deepsleep.h");
    // 静默核查
    CHECK(contains(main, "uiBegin(deepSleepSilentActive())"),
          "src: silent dark uiBegin");
    CHECK(contains(main, "gpsBegin(!deepSleepSilentActive())"),
          "src: silent keeps GPS standby");
    CHECK(contains(main, "decideSilentCheck"), "src: silent outcome in derived");
    CHECK(contains(main, "exitSilentCheck"), "src: silent exit normal boot");
    CHECK(contains(boardcc, "deepSleepWaitSilentCheck"),
          "src: board waits silent check before core start");
    CHECK(contains(boardcc, "ESP_SLEEP_WAKEUP_TIMER"),
          "src: board PA muted on timer wake");
    CHECK(contains(audio, "deepSleepSilentActive"),
          "src: audio silent guard");
    CHECK(contains(ui, "void uiBegin(bool dark)"), "src: ui dark begin");
    // 睡前外设关断 + 三路唤醒保留
    CHECK(contains(ds, "gpsStandby()"), "src: sleep entry GPS standby");
    CHECK(contains(ds, "uiPanelSleepNow()"), "src: sleep entry LCD sleep");
    CHECK(contains(ds, "rgbLedOffNow()"), "src: sleep entry RGB off");
    CHECK(contains(ds, "gpio_hold_en(kPaEnablePin)"), "src: PA disabled+hold");
    CHECK(contains(ds, "ESP_EXT1_WAKEUP_ANY_LOW"), "src: ext1 wake kept");
    CHECK(contains(ds, "(1ULL << GAUGE_PAGE_BUTTON_GPIO)") &&
          contains(ds, "(1ULL << CAN_RX_PIN)"), "src: wake IO3+IO21 kept");
    CHECK(contains(ds, "esp_sleep_enable_timer_wakeup"), "src: timer wake kept");
    CHECK(contains(sensors, "PCAS12,65535"), "src: GPS standby sentence");
    CHECK(contains(sensors, "PCAS06,0"), "src: GPS wake sentence");
    CHECK(contains(tft, "0x28") && contains(tft, "0x10") &&
          contains(tft, "0x11") && contains(tft, "0x29"),
          "src: LCD DISPOFF/SLPIN/SLPOUT/DISPON");
  }
  printf("test_p1_01_deepsleep: %d pass, %d fail\n", pass, fail);
  return fail ? 1 : 0;
}

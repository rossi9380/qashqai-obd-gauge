// ============================================================
// fix21 主机测试 (2026-12-13): 熄火结束页有时不显示 + 滴滴横幅
// 实车证据: 板子亮着、无结束页, 非断电, 判定未达。根因: 熄火后 ECU
// 仍应答 (休眠延迟) linked=true 挡住旧候选三条件, 结束页拖到 ECU
// 休眠+候选10秒; 候选期间任意 CAN 帧使 linked 闪回即清零重计。
// 修: (1) 电压辅助熄火: 新鲜 rpm=0 累计>=3s + 车速0/无新鲜车速 +
//   电压 PID 新鲜且 <13.0V 低压累计>=2s, linked=true 也触发;
//   电压无效/陈旧回落旧链路丢失路径。(2) 候选闪断容忍 <3s 冻结
//   时钟不清零, >=3s 回 RUNNING, 链路恢复+rpm>50 立即撤销。
//   (3) 结束页 5s->8s。(4) 滴滴横幅: 与滴滴同触发同优先级
//   (转速>安全>暖车), 持续保持刷新, 解除后保持 2s 消失,
//   安全带真实数值, 换页 1 声无横幅, 结束页期间抑制。
// 测: 镜像状态机/横幅逻辑时序仿真 + 真实源码检查 (防镜像漂移)。
// 用法: g++ -std=c++17 test_fix21.cc -o test_fix21
//       ./test_fix21 [gauge 源码目录] [board 目录]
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

// ---- 镜像 gauge/main.cpp engineStateTask (fix21) ----
// 常量与固件一致: kVoltOffMaxV=13.0, kRpmZeroOffMs=3000,
// kVoltLowConfirmMs=2000, kCandBadTolerateMs=3000, 候选 10000。
enum EngState : uint8_t { ENG_OFF = 0, ENG_RUNNING, ENG_CANDIDATE };
struct Sim {
  EngState state = ENG_OFF;
  bool engineOn = false;
  uint32_t offCandMs = 0, rpmZeroAccMs = 0, rpmZeroRpmMs = 0;
  uint8_t startSamples = 0;
  uint32_t startRpmMs = 0;
  uint32_t voltLowAccMs = 0, voltLowVoltMs = 0, candBadSinceMs = 0;
  int offCount = 0, startCount = 0;
  uint32_t lastOffAt = 0, lastStartAt = 0;
  // 输入 (每拍设置)
  float rpm = 0, speed = 0, voltage = 0;
  bool linked = false, voltValid = false;
  uint32_t lastRpmOk = 0, lastSpdOk = 0, lastVoltOk = 0;

  void clearAcc() {
    offCandMs = 0; rpmZeroAccMs = 0; rpmZeroRpmMs = 0;
    startSamples = 0; startRpmMs = 0;
    voltLowAccMs = 0; voltLowVoltMs = 0; candBadSinceMs = 0;
  }
  void startEdge(uint32_t now) {
    state = ENG_RUNNING; engineOn = true; clearAcc();
    startCount++; lastStartAt = now;
  }
  void offEdge(uint32_t now) {
    state = ENG_OFF; engineOn = false; clearAcc();
    offCount++; lastOffAt = now;
  }
  void tick(uint32_t now) {
    bool rpmFresh = (lastRpmOk != 0) && ((int32_t)(now - lastRpmOk) < 5000);
    bool spdFresh = (lastSpdOk != 0) && ((int32_t)(now - lastSpdOk) < 5000);
    if (rpmFresh && rpm <= 0.5f) {
      if (lastRpmOk != rpmZeroRpmMs) {
        if (rpmZeroRpmMs != 0) {
          uint32_t gap = lastRpmOk - rpmZeroRpmMs;
          if (gap <= 1000) rpmZeroAccMs += gap;
        }
        rpmZeroRpmMs = lastRpmOk;
      }
    } else if (rpmFresh && rpm > 0.5f) {
      rpmZeroAccMs = 0; rpmZeroRpmMs = 0;
    }
    bool rpmZero2s = (rpmZeroAccMs >= 2000);
    bool voltFresh = voltValid && (lastVoltOk != 0) &&
                     ((int32_t)(now - lastVoltOk) < 3000);
    if (voltFresh && voltage < 13.0f) {
      if (lastVoltOk != voltLowVoltMs) {
        if (voltLowVoltMs != 0) {
          uint32_t gap = lastVoltOk - voltLowVoltMs;
          if (gap <= 2000) voltLowAccMs += gap;
        }
        voltLowVoltMs = lastVoltOk;
      }
    } else if (voltFresh) {
      voltLowAccMs = 0; voltLowVoltMs = 0;
    } else if (lastVoltOk == 0 || (int32_t)(now - lastVoltOk) >= 3000) {
      voltLowAccMs = 0; voltLowVoltMs = 0;
    }
    bool rpmGone = (lastRpmOk == 0) || ((int32_t)(now - lastRpmOk) >= 5000) || rpmZero2s;
    bool spdGone = (lastSpdOk == 0) || ((int32_t)(now - lastSpdOk) >= 5000) ||
                   (spdFresh && speed < 1.0f);
    bool candCond = rpmGone && spdGone && !linked;
    bool voltOffCond = (rpmZeroAccMs >= 3000) && spdGone &&
                       voltFresh && voltage < 13.0f && (voltLowAccMs >= 2000);
    if (state != ENG_OFF && voltOffCond) { offEdge(now); return; }
    if (state == ENG_OFF) {
      if (rpmFresh && rpm > 50) {
        if (lastRpmOk != startRpmMs) {
          startRpmMs = lastRpmOk;
          if (++startSamples >= 2) { startEdge(now); return; }
        }
      } else { startSamples = 0; startRpmMs = 0; }
      return;
    }
    if (state == ENG_RUNNING) {
      if (candCond) {
        state = ENG_CANDIDATE; offCandMs = now; candBadSinceMs = 0;
        engineOn = false;
      }
      return;
    }
    // ENG_CANDIDATE
    if (linked && rpmFresh && rpm > 50) {
      state = ENG_RUNNING; engineOn = true;
      offCandMs = 0; candBadSinceMs = 0;
      return;
    }
    if (candCond) {
      if (candBadSinceMs != 0) {
        offCandMs += (now - candBadSinceMs);
        candBadSinceMs = 0;
      }
      if ((int32_t)(now - offCandMs) >= 10000) { offEdge(now); return; }
      return;
    }
    if (candBadSinceMs == 0) candBadSinceMs = now;
    if ((int32_t)(now - candBadSinceMs) >= 3000) {
      state = ENG_RUNNING; engineOn = true;
      offCandMs = 0; candBadSinceMs = 0;
    }
  }
};

// 仿真驱动: 每 200ms 一拍; fresh* 表示该 PID 本拍有新样本。
struct Drive {
  Sim s;
  uint32_t now = 100000;
  void step(float rpm, float spd, bool linked, float volt, bool voltValid,
            bool freshRpm = true, bool freshSpd = true, bool freshVolt = true) {
    now += 200;
    s.rpm = rpm; s.speed = spd; s.linked = linked;
    s.voltage = volt; s.voltValid = voltValid;
    if (freshRpm) s.lastRpmOk = now;
    if (freshSpd) s.lastSpdOk = now;
    if (freshVolt) s.lastVoltOk = now;
    s.tick(now);
  }
  void run(int ms, float rpm, float spd, bool linked, float volt, bool voltValid,
           bool freshRpm = true, bool freshSpd = true, bool freshVolt = true) {
    for (int t = 0; t < ms; t += 200)
      step(rpm, spd, linked, volt, voltValid, freshRpm, freshSpd, freshVolt);
  }
  void startEngine() {  // rpm 800 两笔新鲜样本 -> 启动边沿
    run(1000, 800, 0, true, 14.2f, true);
  }
};

// ---- 镜像 audio.cpp 优先级 + ui.cpp beepBannerActive ----
enum AudioAlarmKind : uint8_t {
  AUDIO_ALARM_NONE = 0, AUDIO_ALARM_WARM, AUDIO_ALARM_RPM, AUDIO_ALARM_SAFETY
};
struct BannerSim {
  bool rpmAlarmOn = false, safetyReq = false;
  char safetyTxt[48] = "";
  AudioAlarmKind bannerKind = AUDIO_ALARM_NONE;
  // ui 侧保持
  AudioAlarmKind holdKind = AUDIO_ALARM_NONE;
  char holdTxt[48] = "";
  uint32_t holdUntil = 0;
  void safetyBeep(const char* txt) {
    strncpy(safetyTxt, txt, sizeof safetyTxt - 1);
    safetyTxt[sizeof safetyTxt - 1] = 0;
    safetyReq = true;
  }
  // audioBeepTask 种类裁决 (engineOn/startMs/rpm 输入)
  void audioTick(bool engineOn, uint32_t now, uint32_t startMs, float rpm) {
    if (!engineOn) rpmAlarmOn = false;
    else if (!rpmAlarmOn && rpm > 4000) rpmAlarmOn = true;
    else if (rpmAlarmOn && rpm < 3900) rpmAlarmOn = false;
    bool warmCond = engineOn && (now - startMs < 60000) && rpm > 3000;
    AudioAlarmKind kind = AUDIO_ALARM_NONE;
    if (rpmAlarmOn) kind = AUDIO_ALARM_RPM;
    else if (safetyReq) kind = AUDIO_ALARM_SAFETY;
    else if (warmCond) kind = AUDIO_ALARM_WARM;
    bannerKind = kind;
  }
  bool bannerActive(uint32_t now) {
    if (bannerKind != AUDIO_ALARM_NONE) {
      const char* txt = bannerKind == AUDIO_ALARM_WARM ? "暖车提醒：转速过高"
                      : bannerKind == AUDIO_ALARM_RPM  ? "转速过高"
                      : safetyTxt;
      if (!txt || !txt[0]) txt = "安全报警";
      strncpy(holdTxt, txt, sizeof holdTxt - 1);
      holdTxt[sizeof holdTxt - 1] = 0;
      holdKind = bannerKind;
      holdUntil = now + 2000;
      return true;
    }
    if (holdKind != AUDIO_ALARM_NONE && (int32_t)(now - holdUntil) < 0)
      return true;
    holdKind = AUDIO_ALARM_NONE;
    return false;
  }
};

int main(int argc, char** argv) {
  std::string gauge = argc > 1 ? argv[1]
      : "../main/boards/es3n28p-gauge/gauge";
  std::string board = argc > 2 ? argv[2]
      : "../main/boards/es3n28p-gauge";

  // ---- 场景 1: ECU 应答中熄火 (linked=true, rpm0, 12.6V) 触发 ----
  {
    Drive d; d.startEngine();
    CHECK(d.s.state == ENG_RUNNING && d.s.startCount == 1, "s1: engine started");
    uint32_t stopAt = d.now;
    d.run(10000, 0, 0, true, 12.6f, true);  // ECU 仍应答, linked 不断
    CHECK(d.s.offCount == 1, "s1: volt path triggers while linked");
    CHECK(d.s.lastOffAt - stopAt <= 3600, "s1: triggers ~3s after stop, not ECU-sleep+10s");
    CHECK(d.s.state == ENG_OFF, "s1: state OFF after edge");
    d.run(10000, 0, 0, true, 12.6f, true);  // 钥匙 ON 长时间停车
    CHECK(d.s.offCount == 1, "s1: no repeat settle in ENG_OFF");
  }
  // ---- 场景 2: 红灯怠速 14.2V 不触发; rpm0 但电压高也不触发 ----
  {
    Drive d; d.startEngine();
    d.run(15000, 750, 0, true, 14.2f, true);
    CHECK(d.s.offCount == 0 && d.s.state == ENG_RUNNING, "s2: idle 14.2V no trigger");
    d.run(10000, 0, 0, true, 14.2f, true);  // rpm 读 0 但发电机电压在
    CHECK(d.s.offCount == 0, "s2: rpm0 + 14.2V no volt trigger");
  }
  // ---- 场景 3a: 电压无效不走新路, ECU 休眠后回落旧路径触发 ----
  {
    Drive d; d.startEngine();
    // ECU 应答 rpm0/spd0 但电压 PID 无效: 新路不走, linked 挡候选
    d.run(6000, 0, 0, true, 12.6f, false, true, true, false);
    CHECK(d.s.offCount == 0, "s3a: volt invalid -> no volt path while linked");
    uint32_t sleepAt = d.now;
    // ECU 休眠: linked 断, rpm/spd/volt 样本全停 (时间戳冻结)
    d.run(20000, 0, 0, false, 12.6f, false, false, false, false);
    CHECK(d.s.offCount == 1, "s3a: old link-loss path still triggers after ECU sleep");
    CHECK(d.s.lastOffAt - sleepAt >= 10000 && d.s.lastOffAt - sleepAt <= 16000,
          "s3a: old path candidate 10s after link loss");
  }
  // ---- 场景 3b: ECU 立即休眠 (无 rpm0 样本) 旧路径触发 ----
  {
    Drive d; d.startEngine();
    uint32_t keyOff = d.now;
    d.run(25000, 750, 0, false, 14.2f, false, false, false, false);
    CHECK(d.s.offCount == 1, "s3b: instant ECU sleep triggers via old path");
    CHECK(d.s.lastOffAt - keyOff >= 14000 && d.s.lastOffAt - keyOff <= 17000,
          "s3b: ~5s stale + 10s candidate");
  }
  // ---- 场景 4: 候选闪断 <3s 冻结不清零, 仍触发 ----
  {
    Drive d; d.startEngine();
    // 电压无效隔离电压路径; rpm0/spd0 新鲜但 linked 断 -> 进候选
    d.run(3000, 0, 0, false, 12.6f, false, true, true, false);
    CHECK(d.s.state == ENG_CANDIDATE, "s4: entered candidate");
    uint32_t candAt = d.now - 1000;  // rpmZero2s 在 2s 时进候选 (近似)
    d.run(4000, 0, 0, false, 12.6f, false, true, true, false);
    d.run(2000, 0, 0, true, 12.6f, false, true, true, false);   // linked 闪回 2s
    CHECK(d.s.state == ENG_CANDIDATE, "s4: flash <3s keeps candidate (frozen)");
    d.run(10000, 0, 0, false, 12.6f, false, true, true, false);
    CHECK(d.s.offCount == 1, "s4: triggers after 10s good candidate time");
    CHECK(d.s.lastOffAt - candAt >= 11000 && d.s.lastOffAt - candAt <= 13500,
          "s4: wall time = 10s good + 2s frozen flash");
  }
  // ---- 场景 5: 候选闪断 >=3s 撤销回 RUNNING, 须重新计满 10s ----
  {
    Drive d; d.startEngine();
    d.run(3000, 0, 0, false, 12.6f, false, true, true, false);
    CHECK(d.s.state == ENG_CANDIDATE, "s5: entered candidate");
    d.run(4000, 0, 0, false, 12.6f, false, true, true, false);
    d.run(3400, 0, 0, true, 12.6f, false, true, true, false);   // 不满足 >=3s
    CHECK(d.s.state == ENG_RUNNING, "s5: bad >=3s revokes to RUNNING");
    CHECK(d.s.offCount == 0, "s5: no trigger on revoke");
    d.run(3000, 0, 0, false, 12.6f, false, true, true, false);  // 重新进候选
    CHECK(d.s.state == ENG_CANDIDATE, "s5: re-entered candidate");
    d.run(6000, 0, 0, false, 12.6f, false, true, true, false);
    CHECK(d.s.offCount == 0, "s5: fresh candidate needs full 10s");
    d.run(4000, 0, 0, false, 12.6f, false, true, true, false);
    CHECK(d.s.offCount == 1, "s5: triggers after new full 10s");
  }
  // ---- 场景 6: 候选期间链路恢复 + rpm>50 立即撤销 ----
  {
    Drive d; d.startEngine();
    d.run(3000, 0, 0, false, 12.6f, false, true, true, false);
    CHECK(d.s.state == ENG_CANDIDATE, "s6: entered candidate");
    d.step(800, 0, true, 14.2f, true);
    CHECK(d.s.state == ENG_RUNNING && d.s.engineOn, "s6: linked+rpm>50 immediate revoke");
    d.run(15000, 800, 0, true, 14.2f, true);
    CHECK(d.s.offCount == 0, "s6: no off after revoke");
  }
  // ---- 场景 7: 滑行熄火车速>0 不触发, 停稳后触发 ----
  {
    Drive d; d.startEngine();
    d.run(10000, 0, 60, true, 12.6f, true);
    CHECK(d.s.offCount == 0, "s7: coasting speed>0 no trigger");
    d.run(2000, 0, 0, true, 12.6f, true);
    CHECK(d.s.offCount == 1, "s7: triggers once stopped (evidence already confirmed)");
  }
  // ---- 场景 8: 钥匙 ON 未启动不弹; 启动->熄火->再启动新一趟 ----
  {
    Drive d;
    d.run(8000, 0, 0, true, 12.6f, true);  // 开机钥匙 ON, 从未启动
    CHECK(d.s.offCount == 0 && d.s.state == ENG_OFF, "s8: key-on never-started no farewell");
    d.run(600, 300, 0, true, 10.5f, true);   // 马达瞬间 rpm>50 低压
    CHECK(d.s.offCount == 0, "s8: crank dip no off trigger");
    d.startEngine();
    CHECK(d.s.startCount == 1, "s8: started");
    d.run(6000, 0, 0, true, 12.6f, true);
    CHECK(d.s.offCount == 1, "s8: settled once");
    d.startEngine();
    CHECK(d.s.startCount == 2 && d.s.state == ENG_RUNNING, "s8: restart new trip");
    d.run(6000, 0, 0, true, 12.6f, true);
    CHECK(d.s.offCount == 2, "s8: second trip settles separately");
  }
  // ---- 场景 9: 电压短暂跌落 <2s 确认不清零误触发 ----
  {
    Drive d; d.startEngine();
    d.run(4000, 0, 0, true, 12.6f, true);  // rpm0 已 4s, 低压本应触发...
    // 上面 4s 低压已满足确认, 换独立 Drive 测短跌:
    Drive e; e.startEngine();
    e.run(1000, 0, 0, true, 12.6f, true);   // 低压 1s (<2s 确认)
    e.run(6000, 0, 0, true, 14.2f, true);   // 电压恢复高压清零
    CHECK(e.s.offCount == 0, "s9: brief volt dip no trigger");
    e.run(6000, 0, 0, true, 12.6f, true);   // 持续低压
    CHECK(e.s.offCount == 1, "s9: sustained low volt triggers");
    (void)d;
  }
  // ---- 场景 10: 滴滴横幅触发/优先级/保持消失 ----
  {
    BannerSim b;
    uint32_t t0 = 200000;
    // 暖车: 启动 10s 内 rpm3200
    b.audioTick(true, t0 + 10000, t0, 3200);
    CHECK(b.bannerKind == AUDIO_ALARM_WARM, "s10: warm kind");
    CHECK(b.bannerActive(t0 + 10000) &&
          std::string(b.holdTxt) == "暖车提醒：转速过高", "s10: warm banner text");
    // 转速冲 4500 + 安全请求同时: 转速优先
    b.safetyBeep("水温过高 112°C");
    b.audioTick(true, t0 + 11000, t0, 4500);
    CHECK(b.bannerKind == AUDIO_ALARM_RPM, "s10: rpm > safety > warm priority");
    CHECK(b.bannerActive(t0 + 11000) &&
          std::string(b.holdTxt) == "转速过高", "s10: rpm banner text");
    // 转速回落 3200 (仍暖车窗): 安全组播出, 安全优先于暖车
    b.audioTick(true, t0 + 12000, t0, 3200);
    CHECK(b.bannerKind == AUDIO_ALARM_SAFETY, "s10: safety > warm after rpm clears");
    CHECK(b.bannerActive(t0 + 12000) &&
          std::string(b.holdTxt) == "水温过高 112°C", "s10: safety banner real value");
    // 安全组播完 (请求清零), rpm 回怠速: 横幅保持 2s 后消失
    // (真实 ui 每帧调 bannerActive 续期, 解除前最后一帧在 12500)
    CHECK(b.bannerActive(t0 + 12500), "s10: banner refreshed while active");
    b.safetyReq = false;
    b.audioTick(true, t0 + 12600, t0, 800);
    CHECK(b.bannerKind == AUDIO_ALARM_NONE, "s10: alarm cleared");
    CHECK(b.bannerActive(t0 + 14499), "s10: banner holds ~2s after clear");
    CHECK(!b.bannerActive(t0 + 14501), "s10: banner gone within 1-3s after clear");
    // 电压安全文案
    b.safetyBeep("电压过低 11.8V");
    b.audioTick(true, t0 + 70000, t0, 800);
    CHECK(b.bannerActive(t0 + 70000) &&
          std::string(b.holdTxt) == "电压过低 11.8V", "s10: volt safety banner text");
    // 无报警无横幅 (换页 1 声不进种类枚举)
    BannerSim c;
    c.audioTick(true, t0, t0, 800);
    CHECK(!c.bannerActive(t0), "s10: no alarm no banner (page beep excluded)");
  }

  // ---- 场景 11: 小智页家里卡失败保留/恢复刷新/kick (fix21) ----
  {
    // 镜像 netfetch 调度口径: 成功覆盖+60s, 失败保留+15s重试;
    // 显示门控只看快照 online, 不看当前在线态; 从未取到显 --。
    struct HomeSim {
      bool snapOnline = false;
      int lightsOn = 0, lightsOff = 0;
      uint32_t lastAttempt = 0;
      uint32_t attempt(uint32_t now, bool ok, int on, int off) {
        lastAttempt = now;
        if (ok) { snapOnline = true; lightsOn = on; lightsOff = off; return 60000; }
        return 15000;  // 失败保留上次快照
      }
      bool showValues(bool bridgeOnline) const {
        (void)bridgeOnline;
        return snapOnline;
      }
      bool kickBreaksWait(uint32_t now) const {
        return (uint32_t)(now - lastAttempt) >= 10000;
      }
    };
    HomeSim h;
    CHECK(!h.showValues(true), "s11: never fetched shows -- even online");
    CHECK(h.attempt(100000, false, 0, 0) == 15000, "s11: fail retry 15s");
    CHECK(!h.showValues(true), "s11: still -- after first fail");
    CHECK(h.attempt(115000, true, 2, 4) == 60000, "s11: success interval 60s");
    CHECK(h.showValues(true) && h.lightsOn == 2 && h.lightsOff == 4,
          "s11: values shown after success");
    // MiFi 掉线/取数失败: 保留上次值不空白
    CHECK(h.attempt(175000, false, 0, 0) == 15000, "s11: fail again retry 15s");
    CHECK(h.showValues(false) && h.lightsOn == 2 && h.lightsOff == 4,
          "s11: offline/fail retains last lights");
    // 联网恢复立即刷新
    h.attempt(190000, true, 3, 3);
    CHECK(h.lightsOn == 3 && h.lightsOff == 3, "s11: recovery refresh updates");
    // 进页 kick: 10s 内刚拉过忽略, 超过立即拉
    CHECK(!h.kickBreaksWait(195000), "s11: kick within 10s ignored");
    CHECK(h.kickBreaksWait(200000), "s11: kick after 10s breaks wait");
    // 部分数据 (extra/ha/lights 缺一) 算失败
    auto parseOk = [](bool extra, bool ha, bool lights) {
      return extra && ha && lights;
    };
    CHECK(parseOk(true, true, true), "s11: full hub JSON ok");
    CHECK(!parseOk(true, false, false), "s11: missing ha -> fail retain");
    CHECK(!parseOk(true, true, false), "s11: missing lights -> fail retain");
    CHECK(!parseOk(false, false, false), "s11: down JSON -> fail retain");
  }

  // ---- 真实源码检查 (防镜像漂移) ----
  std::string mainCpp = readFile(gauge + "/main.cpp");
  std::string uiCpp = readFile(gauge + "/ui.cpp");
  std::string audioCpp = readFile(gauge + "/audio.cpp");
  std::string audioH = readFile(gauge + "/audio.h");
  std::string bridgeCc = readFile(board + "/gauge_bridge.cc");
  CHECK(!mainCpp.empty() && !uiCpp.empty() && !audioCpp.empty() &&
        !audioH.empty() && !bridgeCc.empty(), "src: files readable");
  CHECK(contains(mainCpp, "kVoltOffMaxV = 13.0f"), "src: volt threshold 13.0V");
  CHECK(contains(mainCpp, "kRpmZeroOffMs = 3000"), "src: rpm0 confirm 3s");
  CHECK(contains(mainCpp, "kVoltLowConfirmMs = 2000"), "src: volt low confirm 2s");
  CHECK(contains(mainCpp, "kCandBadTolerateMs = 3000"), "src: candidate flash tolerate 3s");
  CHECK(contains(mainCpp, "obdPidLastOkMs(P_VOLT)"), "src: volt freshness via lastOkMs");
  CHECK(contains(mainCpp, "obdPidValid(P_VOLT)"), "src: volt validity gate");
  CHECK(contains(mainCpp, "s_engState != ENG_OFF && voltOffCond"),
        "src: volt path gated ENG_OFF (no repeat settle)");
  CHECK(contains(mainCpp, "s_offCandMs += (now - s_candBadSinceMs)"),
        "src: candidate clock frozen during flash");
  CHECK(contains(mainCpp, "if (g_vd.linked && rpmFresh && g_vd.rpm > 50)"),
        "src: linked+rpm>50 immediate revoke kept");
  CHECK(contains(uiCpp, "s_farewellUntil = millis() + 8000"), "src: farewell 8s");
  CHECK(contains(uiCpp, "if (!s_farewell) uiDrawBanners();"),
        "src: banners suppressed during farewell");
  CHECK(contains(uiCpp, "暖车提醒：转速过高"), "src: warm banner text");
  CHECK(contains(uiCpp, "\"转速过高\""), "src: rpm banner text");
  CHECK(contains(uiCpp, "beepBannerActive()"), "src: beep banner in uiDrawBanners");
  CHECK(contains(uiCpp, "s_beepHoldUntil = now + 2000"), "src: banner hold 2s after clear");
  CHECK(contains(audioCpp, "if (s_rpmAlarmOn) kind = AUDIO_ALARM_RPM;") &&
        contains(audioCpp, "else if (s_safetyReq) kind = AUDIO_ALARM_SAFETY;") &&
        contains(audioCpp, "else if (warmCond) kind = AUDIO_ALARM_WARM;"),
        "src: audio priority rpm>safety>warm");
  CHECK(contains(audioCpp, "s_bannerKind = s_audioOk ? kind : AUDIO_ALARM_NONE;"),
        "src: banner kind published from beep task");
  CHECK(!contains(audioH, "AUDIO_ALARM_PAGE"), "src: page beep has no banner kind");
  CHECK(contains(bridgeCc, "\"水温过高 %.0f°C\""), "src: safety banner coolant real value");
  CHECK(contains(bridgeCc, "\"电压过低 %.1fV\""), "src: safety banner volt low real value");
  CHECK(contains(bridgeCc, "\"电压过高 %.1fV\""), "src: safety banner volt high real value");
  CHECK(contains(bridgeCc, "audioSafetyBeep(banner);"), "src: banner txt passed with beep");

  std::string netfetchCpp = readFile(gauge + "/netfetch.cpp");
  std::string xzPage = readFile(board + "/gauge_page_xiaozhi.cc");
  CHECK(contains(netfetchCpp, "kHomeIntervalMs = 60UL * 1000"), "src home: hub 60s interval");
  CHECK(contains(netfetchCpp, "kHomeRetryMs = 15UL * 1000"), "src home: hub fail retry 15s");
  CHECK(contains(netfetchCpp, "keep last snapshot"),
        "src home: failure retains snapshot");
  CHECK(!contains(netfetchCpp, "home set offline"), "src home: no offline overwrite");
  CHECK(contains(netfetchCpp, "void netfetchKick()"), "src home: kick entry");
  CHECK(contains(netfetchCpp, "公开版默认未配置"),
        "src home: public build unconfigured by default");
  CHECK(contains(uiCpp, "netfetchKick();"), "src home: page entry kicks fetch");
  CHECK(contains(xzPage, "if (!s_home.online)"),
        "src home: display gate snapshot only");
  CHECK(contains(xzPage, "\"未配置\""), "src home: unconfigured card");
  CHECK(!contains(xzPage, "状态未知"), "src home: no blank unknown card");

  printf("test_fix21: %d pass, %d fail\n", g_pass, g_fail);
  return g_fail ? 1 : 0;
}

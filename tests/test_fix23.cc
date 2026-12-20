// fix23 深度休眠判定 (真 deepsleep.h) + 天气重试源码检查
#include <cstdio>
#include <cstring>
#include <string>
#include "deepsleep.h"

static int pass = 0, fail = 0;
#define CHECK(c, name) do { if (c) { pass++; } else { fail++; \
  printf("FAIL: %s\n", name); } } while (0)

using deepsleep::SleepInputs;
using deepsleep::SleepReason;
using deepsleep::decideSleep;

static SleepInputs base() {
  SleepInputs in;
  in.nowMs = 10000000;
  in.bootMs = 0;
  in.carSeen = true;
  in.stopEvidenceLatched = true;  // P1-01: 熄火边沿须有锁存新鲜证据背书
  return in;
}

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

int main(int argc, char** argv) {
  // 路径A: 熄火持续5分钟+CAN静默60秒 -> 睡
  { auto in = base(); in.engOffEdgeMs = in.nowMs - 300000;
    in.lastCanMs = in.nowMs - 60000;
    CHECK(decideSleep(in) == SleepReason::OFF_EDGE, "off edge 5min+can quiet60s sleeps"); }
  // 熄火未满5分钟不睡 (防行车误判灭屏)
  { auto in = base(); in.engOffEdgeMs = in.nowMs - 299000;
    in.lastCanMs = in.nowMs - 120000;
    CHECK(decideSleep(in) == SleepReason::NONE, "off edge 4min59s no sleep"); }
  // fix28: CAN 活跃推迟但有上限 (熄火9分钟CAN活跃不睡, 满10分钟强制睡)
  { auto in = base(); in.engOffEdgeMs = in.nowMs - 540000;
    in.lastCanMs = in.nowMs - 30000;
    CHECK(decideSleep(in) == SleepReason::NONE, "can active defers before cap");
    in.engOffEdgeMs = in.nowMs - 600000;
    CHECK(decideSleep(in) == SleepReason::OFF_EDGE, "can active forced at 10min cap"); }
  // 熄火后按按钮推迟
  { auto in = base(); in.engOffEdgeMs = in.nowMs - 600000;
    in.lastCanMs = in.nowMs - 120000; in.lastActivityMs = in.nowMs - 10000;
    CHECK(decideSleep(in) == SleepReason::NONE, "button activity defers");
    in.lastActivityMs = in.nowMs - 300000;
    CHECK(decideSleep(in) == SleepReason::OFF_EDGE, "activity quiet 5min sleeps"); }
  // 硬门控
  { auto in = base(); in.engOffEdgeMs = in.nowMs - 600000;
    in.lastCanMs = in.nowMs - 120000; in.carSeen = false;
    CHECK(decideSleep(in) == SleepReason::NONE, "bench no carSeen never sleeps"); }
  { auto in = base(); in.engOffEdgeMs = in.nowMs - 600000;
    in.lastCanMs = in.nowMs - 120000; in.inhibited = true;
    CHECK(decideSleep(in) == SleepReason::NONE, "NOSLEEP inhibits"); }
  { auto in = base(); in.engOffEdgeMs = in.nowMs - 600000;
    in.lastCanMs = in.nowMs - 120000; in.engineOn = true;
    CHECK(decideSleep(in) == SleepReason::NONE, "engineOn no sleep"); }
  { auto in = base(); in.engOffEdgeMs = in.nowMs - 600000;
    in.lastCanMs = in.nowMs - 120000; in.rpmValid = true; in.rpm = 775;
    CHECK(decideSleep(in) == SleepReason::NONE, "rpm>0 no sleep");
    in.rpm = 1;
    CHECK(decideSleep(in) == SleepReason::NONE, "rpm=1 hard gate no sleep"); }
  { auto in = base(); in.engOffEdgeMs = in.nowMs - 600000;
    in.lastCanMs = in.nowMs - 120000; in.speedValid = true; in.speed = 30;
    CHECK(decideSleep(in) == SleepReason::NONE, "speed>0 no sleep");
    in.speed = 0.5f;
    CHECK(decideSleep(in) == SleepReason::NONE, "speed=0.5 hard gate no sleep"); }
  { auto in = base(); in.engOffEdgeMs = in.nowMs - 600000;
    in.lastCanMs = in.nowMs - 120000; in.voltValid = true; in.voltage = 14.2f;
    CHECK(decideSleep(in) == SleepReason::NONE, "charging 14.2V no sleep");
    in.voltage = 13.2f;
    CHECK(decideSleep(in) == SleepReason::NONE, "volt 13.2 hard gate no sleep");
    in.voltage = 12.6f;
    CHECK(decideSleep(in) == SleepReason::OFF_EDGE, "rest 12.6V sleeps"); }
  { auto in = base(); in.engOffEdgeMs = in.nowMs - 600000;
    in.lastCanMs = in.nowMs - 120000; in.farewellActive = true;
    CHECK(decideSleep(in) == SleepReason::NONE, "farewell showing no sleep"); }
  { auto in = base(); in.engOffEdgeMs = in.nowMs - 600000;
    in.lastCanMs = in.nowMs - 120000; in.listening = true;
    CHECK(decideSleep(in) == SleepReason::NONE, "can listen no sleep"); }
  // 行车场景模拟: 转速/车速/充电/CAN 任一成立绝不睡 (即便误报熄火边沿)
  { auto in = base(); in.engOffEdgeMs = in.nowMs - 3600000;
    in.rpmValid = true; in.rpm = 2500; in.speedValid = true; in.speed = 60;
    in.voltValid = true; in.voltage = 14.2f; in.lastCanMs = in.nowMs - 100;
    CHECK(decideSleep(in) == SleepReason::NONE, "driving never sleeps");
    in.rpm = 0; in.speed = 0; in.voltage = 12.6f;  // 只剩CAN活跃
    CHECK(decideSleep(in) == SleepReason::OFF_EDGE, "fix28 can-only forced after cap, no driving evidence"); }
  // 路径B: 定时唤醒45秒无活动再睡; 见过CAN不走快速再睡
  { auto in = base(); in.timerWake = true; in.bootMs = in.nowMs - 45000;
    CHECK(decideSleep(in) == SleepReason::TIMER_WAKE, "timer wake quiet resleeps");
    in.lastCanMs = in.nowMs - 1000;
    CHECK(decideSleep(in) == SleepReason::NONE, "timer wake can seen no fast resleep"); }
  { auto in = base(); in.timerWake = true; in.bootMs = in.nowMs - 44000;
    CHECK(decideSleep(in) == SleepReason::NONE, "timer wake 44s still checking"); }
  // 路径C: park 静默5分钟
  { auto in = base(); in.bootMs = in.nowMs - 300000;
    in.lastCanMs = in.nowMs - 300000;
    CHECK(decideSleep(in) == SleepReason::PARK, "park quiet 5min sleeps");
    in.lastCanMs = in.nowMs - 60000;
    CHECK(decideSleep(in) == SleepReason::NONE, "park can recent no sleep"); }
  // 刚开机不睡 (CAN唤醒留窗口)
  { auto in = base(); in.bootMs = in.nowMs - 60000;
    CHECK(decideSleep(in) == SleepReason::NONE, "fresh boot no sleep"); }

  if (argc >= 3) {
    std::string gauge = argv[1], board = argv[2];
    std::string main = readFile(gauge + "/main.cpp");
    std::string ds = readFile(gauge + "/deepsleep.cpp");
    std::string nf = readFile(gauge + "/netfetch.cpp");
    std::string obd = readFile(gauge + "/obd.cpp");
    CHECK(contains(ds, "ESP_EXT1_WAKEUP_ANY_LOW"), "src ext1 any-low wake");
    // P2 引脚统一 config.h: 掩码用宏, 数值在 config.h 核对仍是 IO3/IO21。
    CHECK(contains(ds, "(1ULL << GAUGE_PAGE_BUTTON_GPIO)") &&
              contains(ds, "(1ULL << CAN_RX_PIN)"),
          "src wake IO3+IO21 (config macros)");
    { std::string cfg = readFile(board + "/config.h");
      CHECK(contains(cfg, "#define GAUGE_PAGE_BUTTON_GPIO  GPIO_NUM_3") &&
                contains(cfg, "#define CAN_RX_PIN GPIO_NUM_21"),
            "src config wake pins IO3+IO21"); }
    CHECK(contains(ds, "esp_sleep_enable_timer_wakeup"), "src timer wake");
    CHECK(contains(ds, "uiBacklightOffNow"), "src backlight off before sleep");
    CHECK(contains(obd, "obdPrepareDeepSleep"), "src twai stop before sleep");
    CHECK(contains(main, "decideSleep"), "src main decides sleep");
    CHECK(contains(main, "SLEEPSTAT"), "src SLEEPSTAT cmd");
    CHECK(contains(main, "NOSLEEP"), "src NOSLEEP cmd");
    CHECK(contains(nf, "kWeatherFirstRetryMs = 30UL * 1000"), "src weather first retry 30s");
    CHECK(contains(nf, "weatherEverOk ? kWeatherRetryMs : kWeatherFirstRetryMs"),
          "src weather retry split");
    CHECK(contains(nf, "s_kickWeather"), "src kick fetches weather when no data");
    std::string bridge = readFile(board + "/gauge_bridge.cc");
    std::string page = readFile(board + "/gauge_page_xiaozhi.cc");
    std::string disp = readFile(board + "/gauge_display.cc");
    CHECK(contains(bridge, "WakeFeedback::Listening"), "src wake feedback listening");
    CHECK(contains(bridge, "WakeFeedback::NoHear"), "src wake feedback nohear");
    CHECK(contains(bridge, "NoteUserMessage"), "src user msg to thinking");
    CHECK(contains(disp, "NoteUserMessage"), "src display notes user role");
    CHECK(contains(page, "我在听") && contains(page, "没听清"), "src overlay text");
    CHECK(contains(main, "TakeWakeFeedbackPending"), "src main beep+switch page");
  }
  printf("test_fix23: %d pass, %d fail\n", pass, fail);
  return fail ? 1 : 0;
}

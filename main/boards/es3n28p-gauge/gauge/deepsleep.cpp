// Copyright (c) 2026 抖音搜索啊赛 (Douyin search Asai) / rossi9380 - Qashqai OBD Gauge (see NOTICE / LICENSE)
// ============================================================
// fix23 深度休眠 ESP 侧 (判定纯逻辑见 deepsleep.h)
// P1-01: 静默核查标志/板级等待 + 睡前外设关断 (GPS 待机/LCD
// 面板睡眠/RGB 灭/功放禁用)。CAN 收发器 RS 脚未接 GPIO, 软件
// 进不了待机, 且接收器须保持活跃做 CAN 唤醒, 不关 (见 .h 电流
// 估算注)。
// ============================================================
#include "deepsleep.h"

#include <Arduino.h>
#include <driver/gpio.h>
#include <driver/rtc_io.h>
#include <esp_sleep.h>
#include <esp_system.h>

#include "config.h"  // 板级引脚宏 (背光/功放/CAN/按钮)
#include "obd.h"
#include "rgbled.h"
#include "sensors.h"
#include "ui.h"

// RTC 内存跨 deep sleep 保留、断电内容不定: magic 校验 (同 bootDiag
// 口径)。carSeen 断电清零是刻意的: 拔下上台架 USB 供电不自动睡。
static RTC_NOINIT_ATTR uint32_t s_magic;  // magic 0xD33D
static RTC_NOINIT_ATTR uint32_t s_carSeen;
static RTC_NOINIT_ATTR uint32_t s_sleepCount;
static RTC_NOINIT_ATTR uint32_t s_timerWakeCount;
static RTC_NOINIT_ATTR uint32_t s_lastWakeCause;

static bool s_timerWake = false;
static bool s_inhibited = false;
// P1-01 静默核查标志。初值 true: 板级构造在小智核心启动前就
// 要等核查结论, 仪表任务 deepSleepInit 尚未跑时也不能让任何
// 出声/亮屏路径抢先; 非定时唤醒时 deepSleepInit 立即清掉。
static volatile bool s_silentCheck = true;

// 功放使能脚 (config.h AUDIO_PA_ENABLE_PIN=GPIO1, 低使能, RTC
// 脚可 hold 跨 deep sleep)。
static constexpr gpio_num_t kPaEnablePin = AUDIO_PA_ENABLE_PIN;

static const char* wakeCauseName(esp_sleep_wakeup_cause_t c) {
  switch (c) {
    case ESP_SLEEP_WAKEUP_EXT1: return "EXT1(按钮/CAN)";
    case ESP_SLEEP_WAKEUP_TIMER: return "TIMER";
    case ESP_SLEEP_WAKEUP_UNDEFINED: return "NONE(上电/复位)";
    default: return "OTHER";
  }
}

void deepSleepInit() {
  esp_sleep_wakeup_cause_t cause = esp_sleep_get_wakeup_cause();
  s_timerWake = (cause == ESP_SLEEP_WAKEUP_TIMER);
  // fix23 醒后释放睡前 hold/RTC 配置, 否则背光 IO45 被 hold 在低
  // (醒后黑屏)、CAN TX IO14 被 hold 在高 (TWAI 发不出帧)。
  // P1-01 例外: 定时唤醒进静默核查, 背光 hold 与功放禁用 hold
  // 保留到静默退出 (deepSleepExitSilent), 核查期不亮屏不出声;
  // CAN TX 必须释放, 核查要靠 OBD 轮询看电压/链路活动。
  if (!s_timerWake) {
    gpio_hold_dis(DISPLAY_BACKLIGHT_PIN);
    gpio_hold_dis(kPaEnablePin);
  }
  gpio_hold_dis(CAN_TX_PIN);
  rtc_gpio_deinit(GAUGE_PAGE_BUTTON_GPIO);
  rtc_gpio_deinit(CAN_RX_PIN);
  if (s_magic != 0xD33Du || esp_reset_reason() == ESP_RST_POWERON) {
    // 首次上电/断电后: RTC 内容不可信, 全部清零 (carSeen 清零 =
    // 台架不自动睡; 车上见到 CAN 后重新置位)。
    s_magic = 0xD33Du;
    s_carSeen = 0;
    s_sleepCount = 0;
    s_timerWakeCount = 0;
    s_lastWakeCause = (uint32_t)ESP_SLEEP_WAKEUP_UNDEFINED;
  }
  if (s_timerWake) s_timerWakeCount++;
  s_lastWakeCause = (uint32_t)cause;
  s_silentCheck = s_timerWake;
  Serial.printf("[SLEEP] wake=%s carSeen=%lu sleeps=%lu timerWakes=%lu%s\n",
                wakeCauseName(cause), (unsigned long)s_carSeen,
                (unsigned long)s_sleepCount,
                (unsigned long)s_timerWakeCount,
                s_silentCheck ? " 静默核查中 (不亮屏/不自检/不出声)" : "");
}

void deepSleepMarkCarSeen() {
  if (s_magic == 0xD33Du) s_carSeen = 1;
}
bool deepSleepCarSeen() { return s_magic == 0xD33Du && s_carSeen != 0; }
bool deepSleepTimerWake() { return s_timerWake; }
void deepSleepSetInhibited(bool v) { s_inhibited = v; }
bool deepSleepInhibited() { return s_inhibited; }
bool deepSleepSilentActive() { return s_silentCheck; }

void deepSleepExitSilent() {
  if (!s_silentCheck) return;
  s_silentCheck = false;
  // 释放背光 hold (uiTask 渐变拉起), 功放使能 (GPIO1 低)。
  gpio_hold_dis(DISPLAY_BACKLIGHT_PIN);
  gpio_hold_dis(kPaEnablePin);
  pinMode((int)kPaEnablePin, OUTPUT);
  digitalWrite((int)kPaEnablePin, LOW);
  Serial.println("[SLEEP] 静默核查结束, 转正常开机");
}

void deepSleepWaitSilentCheck() {
  // 板级构造调用, 在小智核心 (音频/WiFi/唤醒词) 启动之前。
  // 非定时唤醒 (上电/按钮/CAN) 立即返回, 正常开机时序不变。
  if (esp_sleep_get_wakeup_cause() != ESP_SLEEP_WAKEUP_TIMER) {
    s_silentCheck = false;
    return;
  }
  // 等仪表任务静默核查结论: 有活动 -> deepSleepExitSilent 清
  // 标志后返回, 继续正常开机; 全静默 -> 仪表任务直接再睡,
  // 本函数不返回。超时兜底 (仪表任务异常未裁决) 转正常开机,
  // 防停车场黑屏失联; 核查窗 45 秒 + 仪表 setup 余量取 75 秒。
  const uint32_t deadlineMs = millis() + 75000;
  while (s_silentCheck && (int32_t)(millis() - deadlineMs) < 0) {
    delay(100);
  }
  if (s_silentCheck) {
    Serial.println("[SLEEP] 静默核查等待超时, 兜底转正常开机");
    deepSleepExitSilent();
  }
}

void deepSleepPrintStat() {
  Serial.printf(
      "[SLEEP] carSeen=%d inhibited=%d timerWake=%d silent=%d lastWake=%s "
      "sleeps=%lu timerWakes=%lu (SLEEP [秒] 强制睡 / NOSLEEP 禁用)\n",
      deepSleepCarSeen() ? 1 : 0, s_inhibited ? 1 : 0,
      s_timerWake ? 1 : 0, s_silentCheck ? 1 : 0,
      wakeCauseName((esp_sleep_wakeup_cause_t)s_lastWakeCause),
      (unsigned long)s_sleepCount, (unsigned long)s_timerWakeCount);
}

void deepSleepEnter(uint32_t timerSec) {
  if (timerSec == 0) timerSec = deepsleep::kTimerWakeSec;
  Serial.printf("[SLEEP] 进深度休眠, 定时唤醒 %lu 秒, 按钮/CAN 可唤醒\n",
                (unsigned long)timerSec);
  delay(50);  // 串口尾巴发完 (ArduinoSerial 无 flush)

  // P1-01 睡前关外设 (软件能关的都关, 电流估算见 deepsleep.h):
  // GPS 待机 (运行 25-42mA -> 待机 uA 级, 本机未实测)、RGB 灭、
  // LCD 面板 DISPOFF+SLPIN、功放禁用并 hold。CAN 收发器关不了
  // (RS 未接 GPIO) 且接收器须留做 CAN 唤醒, 见头文件注。
  gpsStandby();
  rgbLedOffNow();
  uiPanelSleepNow();

  // 功放禁用: GPIO1 拉高并 hold 跨睡眠, 定时唤醒静默期不出声;
  // 正常开机 deepSleepInit/ExitSilent 释放并使能。
  pinMode((int)kPaEnablePin, OUTPUT);
  digitalWrite((int)kPaEnablePin, HIGH);
  gpio_hold_en(kPaEnablePin);

  // 关背光 (IO45): 立即熄灭后拉低并 hold, 防睡后浮空点亮。
  uiBacklightOffNow();
  pinMode((int)DISPLAY_BACKLIGHT_PIN, OUTPUT);
  digitalWrite((int)DISPLAY_BACKLIGHT_PIN, LOW);
  gpio_hold_en(DISPLAY_BACKLIGHT_PIN);

  // 停 TWAI + CAN TX 拉高隐性并 hold (防钳总线, 见 obd.cpp)。
  obdPrepareDeepSleep();
  gpio_hold_en(CAN_TX_PIN);

  // 唤醒源: IO3 按钮 (上拉, 按下低) + IO21 CAN RX (收发器驱动,
  // 空闲高/帧显性低), ext1 任一低电平唤醒。两脚均 RTC 脚。
  rtc_gpio_init(GAUGE_PAGE_BUTTON_GPIO);
  rtc_gpio_set_direction(GAUGE_PAGE_BUTTON_GPIO, RTC_GPIO_MODE_INPUT_ONLY);
  rtc_gpio_pullup_en(GAUGE_PAGE_BUTTON_GPIO);
  rtc_gpio_pulldown_dis(GAUGE_PAGE_BUTTON_GPIO);
  rtc_gpio_init(CAN_RX_PIN);
  rtc_gpio_set_direction(CAN_RX_PIN, RTC_GPIO_MODE_INPUT_ONLY);
  rtc_gpio_pullup_en(CAN_RX_PIN);  // 收发器断电/浮空时也不误醒
  rtc_gpio_pulldown_dis(CAN_RX_PIN);
  const uint64_t mask =
      (1ULL << GAUGE_PAGE_BUTTON_GPIO) | (1ULL << CAN_RX_PIN);
  esp_sleep_enable_ext1_wakeup_io(mask, ESP_EXT1_WAKEUP_ANY_LOW);
  esp_sleep_enable_timer_wakeup((uint64_t)timerSec * 1000000ULL);

  if (s_magic == 0xD33Du) s_sleepCount++;
  delay(50);  // 串口尾巴发完
  esp_deep_sleep_start();
  // 不返回; 若返回说明唤醒源配置失败, 打日志继续运行 (不假装睡了)。
  // 外设已关: 面板/GPS/功放/背光恢复, 避免假睡后黑屏无声。
  Serial.println("[SLEEP] esp_deep_sleep_start 返回, 休眠失败继续运行");
  gpio_hold_dis(DISPLAY_BACKLIGHT_PIN);
  gpio_hold_dis(CAN_TX_PIN);
  gpio_hold_dis(kPaEnablePin);
  pinMode((int)kPaEnablePin, OUTPUT);
  digitalWrite((int)kPaEnablePin, LOW);
  uiPanelWakeNow();
  gpsWake();
  uiSetBrightness(255);
}

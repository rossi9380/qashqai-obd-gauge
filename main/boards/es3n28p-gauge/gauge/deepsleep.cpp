// Copyright (c) 2026 抖音搜索啊赛 (Douyin search Asai) / rossi9380 - Qashqai OBD Gauge (see NOTICE / LICENSE)
// ============================================================
// fix23 深度休眠 ESP 侧 (判定纯逻辑见 deepsleep.h)
// ============================================================
#include "deepsleep.h"

#include <Arduino.h>
#include <driver/gpio.h>
#include <driver/rtc_io.h>
#include <esp_sleep.h>
#include <esp_system.h>

#include "obd.h"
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

static const char* wakeCauseName(esp_sleep_wakeup_cause_t c) {
  switch (c) {
    case ESP_SLEEP_WAKEUP_EXT1: return "EXT1(按钮/CAN)";
    case ESP_SLEEP_WAKEUP_TIMER: return "TIMER";
    case ESP_SLEEP_WAKEUP_UNDEFINED: return "NONE(上电/复位)";
    default: return "OTHER";
  }
}

void deepSleepInit() {
  // fix23 醒后释放睡前 hold/RTC 配置, 否则背光 IO45 被 hold 在低
  // (醒后黑屏)、CAN TX IO14 被 hold 在高 (TWAI 发不出帧)。
  gpio_hold_dis(GPIO_NUM_45);
  gpio_hold_dis(GPIO_NUM_14);
  rtc_gpio_deinit(GPIO_NUM_3);
  rtc_gpio_deinit(GPIO_NUM_21);
  esp_sleep_wakeup_cause_t cause = esp_sleep_get_wakeup_cause();
  if (s_magic != 0xD33Du || esp_reset_reason() == ESP_RST_POWERON) {
    // 首次上电/断电后: RTC 内容不可信, 全部清零 (carSeen 清零 =
    // 台架不自动睡; 车上见到 CAN 后重新置位)。
    s_magic = 0xD33Du;
    s_carSeen = 0;
    s_sleepCount = 0;
    s_timerWakeCount = 0;
    s_lastWakeCause = (uint32_t)ESP_SLEEP_WAKEUP_UNDEFINED;
  }
  s_timerWake = (cause == ESP_SLEEP_WAKEUP_TIMER);
  if (s_timerWake) s_timerWakeCount++;
  s_lastWakeCause = (uint32_t)cause;
  Serial.printf("[SLEEP] wake=%s carSeen=%lu sleeps=%lu timerWakes=%lu\n",
                wakeCauseName(cause), (unsigned long)s_carSeen,
                (unsigned long)s_sleepCount,
                (unsigned long)s_timerWakeCount);
}

void deepSleepMarkCarSeen() {
  if (s_magic == 0xD33Du) s_carSeen = 1;
}
bool deepSleepCarSeen() { return s_magic == 0xD33Du && s_carSeen != 0; }
bool deepSleepTimerWake() { return s_timerWake; }
void deepSleepSetInhibited(bool v) { s_inhibited = v; }
bool deepSleepInhibited() { return s_inhibited; }

void deepSleepPrintStat() {
  Serial.printf(
      "[SLEEP] carSeen=%d inhibited=%d timerWake=%d lastWake=%s "
      "sleeps=%lu timerWakes=%lu (SLEEP [秒] 强制睡 / NOSLEEP 禁用)\n",
      deepSleepCarSeen() ? 1 : 0, s_inhibited ? 1 : 0,
      s_timerWake ? 1 : 0,
      wakeCauseName((esp_sleep_wakeup_cause_t)s_lastWakeCause),
      (unsigned long)s_sleepCount, (unsigned long)s_timerWakeCount);
}

void deepSleepEnter(uint32_t timerSec) {
  if (timerSec == 0) timerSec = deepsleep::kTimerWakeSec;
  Serial.printf("[SLEEP] 进深度休眠, 定时唤醒 %lu 秒, 按钮/CAN 可唤醒\n",
                (unsigned long)timerSec);
  delay(50);  // 串口尾巴发完 (ArduinoSerial 无 flush)

  // 关背光 (IO45): 立即熄灭后拉低并 hold, 防睡后浮空点亮。
  uiBacklightOffNow();
  pinMode(45, OUTPUT);
  digitalWrite(45, LOW);
  gpio_hold_en(GPIO_NUM_45);

  // 停 TWAI + CAN TX 拉高隐性并 hold (防钳总线, 见 obd.cpp)。
  obdPrepareDeepSleep();
  gpio_hold_en(GPIO_NUM_14);

  // 唤醒源: IO3 按钮 (上拉, 按下低) + IO21 CAN RX (收发器驱动,
  // 空闲高/帧显性低), ext1 任一低电平唤醒。两脚均 RTC 脚。
  rtc_gpio_init(GPIO_NUM_3);
  rtc_gpio_set_direction(GPIO_NUM_3, RTC_GPIO_MODE_INPUT_ONLY);
  rtc_gpio_pullup_en(GPIO_NUM_3);
  rtc_gpio_pulldown_dis(GPIO_NUM_3);
  rtc_gpio_init(GPIO_NUM_21);
  rtc_gpio_set_direction(GPIO_NUM_21, RTC_GPIO_MODE_INPUT_ONLY);
  rtc_gpio_pullup_en(GPIO_NUM_21);  // 收发器断电/浮空时也不误醒
  rtc_gpio_pulldown_dis(GPIO_NUM_21);
  const uint64_t mask = (1ULL << 3) | (1ULL << 21);
  esp_sleep_enable_ext1_wakeup_io(mask, ESP_EXT1_WAKEUP_ANY_LOW);
  esp_sleep_enable_timer_wakeup((uint64_t)timerSec * 1000000ULL);

  if (s_magic == 0xD33Du) s_sleepCount++;
  delay(50);  // 串口尾巴发完
  esp_deep_sleep_start();
  // 不返回; 若返回说明唤醒源配置失败, 打日志继续运行 (不假装睡了)。
  Serial.println("[SLEEP] esp_deep_sleep_start 返回, 休眠失败继续运行");
  gpio_hold_dis(GPIO_NUM_45);
  gpio_hold_dis(GPIO_NUM_14);
}

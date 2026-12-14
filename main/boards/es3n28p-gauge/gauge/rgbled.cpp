// Copyright (c) 2026 抖音搜索啊赛 (Douyin search Asai) / rossi9380 - Qashqai OBD Gauge (see NOTICE / LICENSE)
// ============================================================
// 板子背面 WS2812B RGB 灯联动（2026-12-02 用户定）
// 硬件：LCDWiki ES3N28P 板载 WS2812B，数据脚 GPIO42（已核对厂商规格书与三份独立资料，
//       不是 DevKitC 的 GPIO48），本 core 用 neopixelWrite(42, r, g, b)（esp32-hal-rgb-led.h）
// 联动规则（2026-12-08 用户定：只跟转速联动，其他全部取消）：
//   仅转速分档（B15 2026-12-05 数据审计修：全程跟转速，与 King 人物分档一致；
//      原实现只在 ≥4500 变红、其余跟车速五段色，用户 2026-12-05 明示“后面的灯也要和转速联动”，
//      按 2026-11-24 扩展功能原 spec“低转蓝、高转红、红温同步闪”改）
//      <3000 蓝（平静）/ 3000–4000 琥珀（不耐烦）/ 4000–4500 橙（生气）/
//      ≥4500 红色快闪，与屏上人物红温同步（同 (millis()/42)%2 相位；状态每 42ms 翻转一次，
//      完整亮灭周期约 84ms、约 12Hz（84ms 周期实际是 11.9Hz；V-A.2 P2-32 更正此前“约 6Hz”写法，
//      6Hz 是把半个周期当成完整周期算错了）
//   已取消的联动（2026-12-08 用户令“只根据转速变化，其他的不要联动”）：
//      ① 水温 >110°C 或有故障码 → 红色闪烁（约 1.5Hz）
//      ② 转向灯亮（DBC 0x453） → 绿色闪烁（约 1.5Hz）
//   自检时彩虹循环（约 6 秒，跟着仪表自检扫）；发动机未启动时熄灭
//   亮度：白天 100%、夜间 80%（跟屏幕同规则，g_night）
// ============================================================
#include "rgbled.h"
#include "data.h"
#include "ui.h"
#include <Arduino.h>
#include "esp32-hal-rgb-led.h"  // neopixelWrite (本 core 无 rgbLedWrite)
#include "config.h"            // 引脚唯一出处 (板级 config.h)

// 本地名保留, 数值只认 config.h (BUILTIN_LED_GPIO=IO42)。
#define RGB_LED_PIN BUILTIN_LED_GPIO

static void setLed(uint8_t r, uint8_t g, uint8_t b) {
  // 夜间 80%（跟屏幕同规则），白天 100%
  uint16_t scale = g_night ? 204 : 255;
  neopixelWrite(RGB_LED_PIN,
              (uint8_t)(r * scale / 255),
              (uint8_t)(g * scale / 255),
              (uint8_t)(b * scale / 255));
}

void rgbLedBegin() {
  neopixelWrite(RGB_LED_PIN, 0, 0, 0);  // 先灭，等任务接管
}

void rgbLedOffNow() {
  neopixelWrite(RGB_LED_PIN, 0, 0, 0);
}

void rgbLedTask() {
  static uint32_t lastMs = 0;
  uint32_t now = millis();
  // P2-32 真同步：21ms 采样是 42ms 人物相位的约数（42/21=2），每个 42ms 相位窗口
  // 至少采到一次，不会漏相；此前 50ms 采样与 42ms 相位混叠（50>42），个别相位窗口
  // 会被整段跳过，后灯快闪与屏上人物不同步。人物相位源见 ui.cpp:1572,1577。
  if ((int32_t)(now - lastMs) < 21) return;
  lastMs = now;

  // 自检时彩虹循环（6 色，每 200ms 换一色）
  if (g_selfTest) {
    static const uint8_t rainbow[6][3] = {
      {248, 113, 113}, {251, 146, 60}, {250, 204, 21},
      {74, 222, 128}, {56, 189, 248}, {59, 130, 246},
    };
    uint8_t i = (uint8_t)((now / 200) % 6);
    setLed(rainbow[i][0], rainbow[i][1], rainbow[i][2]);
    return;
  }

  // 发动机未启动 → 熄灭（engineOn = 转速 > 0，见 data.h:44，与“只跟转速”一致）
  if (!g_vd.engineOn) {
    neopixelWrite(RGB_LED_PIN, 0, 0, 0);
    return;
  }

  // 只跟转速分档（与 King 人物分档一致，B15；2026-12-08 起水温/故障码红闪与
  // 转向灯绿闪已取消，不再抢占）
  float rpm = g_vd.rpm;
  if (rpm >= 4500) {
    // 红温：与屏上人物同相位快闪（人物 RED<->ANGRY 用 (millis()/42)%2，见 ui.cpp:1572,1577；
    // 状态每 42ms 翻转，完整亮灭周期约 84ms、约 12Hz）。
    // 本任务 21ms 采样一次，是 42ms 相位的约数，每相位窗口至少采到一次，无混叠漏相。
    if ((now / 42) % 2 == 0) setLed(248, 113, 113);
    else neopixelWrite(RGB_LED_PIN, 0, 0, 0);
    return;
  }
  if (rpm >= 4000) { setLed(251, 146, 60); return; }   // 橙（生气）
  if (rpm >= 3000) { setLed(251, 191, 36); return; }   // 琥珀（不耐烦）
  setLed(59, 130, 246);                                  // 蓝（平静）
}

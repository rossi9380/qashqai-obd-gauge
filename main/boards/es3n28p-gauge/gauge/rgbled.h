// ============================================================
// 板子背面 WS2812B RGB 灯联动（2026-12-02 用户定）
// 硬件：LCDWiki ES3N28P 板载 WS2812B，数据脚 GPIO42（已核对厂商规格书与三份独立资料，
//       不是 DevKitC 的 GPIO48），本 core 用 neopixelWrite(42, r, g, b)（esp32-hal-rgb-led.h）
// ============================================================
#pragma once

void rgbLedBegin();  // setup() 里调一次
void rgbLedTask();   // loop() 里调，约 21ms 一次 (P2-32)

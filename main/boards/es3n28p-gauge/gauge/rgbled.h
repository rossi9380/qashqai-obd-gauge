// Copyright (c) 2026 抖音搜索啊赛 (Douyin search Asai) / rossi9380 - Qashqai OBD Gauge (see NOTICE / LICENSE)
// ============================================================
// 板子背面 WS2812B RGB 灯联动（2026-12-02 用户定）
// 硬件：LCDWiki ES3N28P 板载 WS2812B，数据脚 GPIO42（已核对厂商规格书与三份独立资料，
//       不是 DevKitC 的 GPIO48），本 core 用 neopixelWrite(42, r, g, b)（esp32-hal-rgb-led.h）
// ============================================================
#pragma once

void rgbLedBegin();  // setup() 里调一次
void rgbLedTask();   // loop() 里调，约 21ms 一次 (P2-32)
void rgbLedOffNow(); // 睡前/静默核查立即灭灯 (WS2812 黑色静态电流切不断, VCC 无门控)

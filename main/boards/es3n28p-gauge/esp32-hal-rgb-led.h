// Copyright (c) 2026 抖音搜索啊赛 (Douyin search Asai) / rossi9380 - Qashqai OBD Gauge (see NOTICE / LICENSE)
// ============================================================
// esp32-hal-rgb-led.h —— Arduino core 的 neopixelWrite 垫片
// 底层走 IDF led_strip（RMT），只供 es3n28p-gauge 板的仪表 RGB 灯使用。
// 注意：WS2812B（GPIO42）只由仪表 rgbled.cpp 持有；小智 Board 不另设 LED，
// 避免两路驱动打架。
// ============================================================
#pragma once

#include <cstdint>
#include <led_strip.h>

static inline void neopixelWrite(uint8_t pin, uint8_t r, uint8_t g, uint8_t b) {
  static led_strip_handle_t s_strip = nullptr;
  static uint8_t s_pin = 255;
  if (s_strip == nullptr || s_pin != pin) {
    if (s_strip != nullptr) {
      led_strip_del(s_strip);
      s_strip = nullptr;
    }
    led_strip_config_t strip_config = {};
    strip_config.strip_gpio_num = pin;
    strip_config.max_leds = 1;
    strip_config.led_model = LED_MODEL_WS2812;
    strip_config.color_component_format = LED_STRIP_COLOR_COMPONENT_FMT_GRB;
    strip_config.flags.invert_out = false;
    led_strip_rmt_config_t rmt_config = {};
    rmt_config.clk_src = RMT_CLK_SRC_DEFAULT;
    rmt_config.resolution_hz = 10 * 1000 * 1000;
    rmt_config.mem_block_symbols = 64;
    rmt_config.flags.with_dma = false;
    if (led_strip_new_rmt_device(&strip_config, &rmt_config, &s_strip) != ESP_OK) {
      s_strip = nullptr;
      return;
    }
    s_pin = pin;
  }
  led_strip_set_pixel(s_strip, 0, r, g, b);
  led_strip_refresh(s_strip);
}

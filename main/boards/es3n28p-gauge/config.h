// Copyright (c) 2026 抖音搜索啊赛 (Douyin search Asai) / rossi9380 - Qashqai OBD Gauge (see NOTICE / LICENSE)
#ifndef _BOARD_CONFIG_H_
#define _BOARD_CONFIG_H_

// ============================================================
// 二期合一板：es3n28p-gauge
// 硬件：LCDWiki ES3N28P（ESP32-S3 N16R8，ILI9341 320x240，ES8311）
// 与同款触屏同款硬件，引脚与阶段 5 仪表一致；本板不改任何现有板引脚。
// ============================================================

#include <driver/gpio.h>

#define AUDIO_INPUT_SAMPLE_RATE  24000
#define AUDIO_OUTPUT_SAMPLE_RATE 24000

#define AUDIO_I2S_GPIO_MCLK GPIO_NUM_4
#define AUDIO_I2S_GPIO_WS   GPIO_NUM_7
#define AUDIO_I2S_GPIO_BCLK GPIO_NUM_5
#define AUDIO_I2S_GPIO_DIN  GPIO_NUM_6
#define AUDIO_I2S_GPIO_DOUT GPIO_NUM_8

#define AUDIO_CODEC_I2C_SCL_PIN  GPIO_NUM_15
#define AUDIO_CODEC_I2C_SDA_PIN  GPIO_NUM_16
#define AUDIO_CODEC_ES8311_ADDR  ES8311_CODEC_DEFAULT_ADDR
// 编解码器 PA 引脚：本板功放使能由板子 InitializeAudioPaEnable() 单独拉 GPIO1，
// 编解码器侧不另控（与 quandong 板一致，传 NC）。
#define AUDIO_CODEC_PA_PIN         GPIO_NUM_NC

// GPIO1 拉低用于使能板载音频功放
#define AUDIO_PA_ENABLE_PIN      GPIO_NUM_1

// 背面 WS2812B（仪表 RGB 灯联动用，见 gauge/rgbled.cpp）
#define BUILTIN_LED_GPIO        GPIO_NUM_42
#define BOOT_BUTTON_GPIO        GPIO_NUM_0

// 仪表换页按钮（IO3，INPUT_PULLUP；短按切页 / 长按 1 秒唤醒小智 / 长按 3 秒确认）
#define GAUGE_PAGE_BUTTON_GPIO  GPIO_NUM_3

// 显示 ILI9341（SPI2，40MHz，横屏 320x240）
// 注意：屏幕只由仪表 UI（TFT_eSPI 兼容垫片）持有，小智核心不碰 SPI。
#define DISPLAY_SPI_SCK_PIN     GPIO_NUM_12
#define DISPLAY_SPI_MOSI_PIN    GPIO_NUM_11
#define DISPLAY_SPI_MISO_PIN    GPIO_NUM_13
#define DISPLAY_DC_PIN          GPIO_NUM_46
#define DISPLAY_SPI_CS_PIN      GPIO_NUM_10

#define DISPLAY_WIDTH   320
#define DISPLAY_HEIGHT  240
// 方向定值（2026-12-07 实屏核定）：必须与 TFT_eSPI rotation 1 等效，
// 即 MADCTL 0x28（MV=1、BGR=1、MX=0、MY=0）。
// DISPLAY_MIRROR_Y=true 会置 MY（0x80），MADCTL 变 0xA8，画面上下颠倒；
//  vendor 序列的 0xB6 第 2 字节 0xA2（SS=1）又等效一次水平翻转，
// 两者叠加成 180° 旋转。切勿改回 true。
#define DISPLAY_MIRROR_X false
#define DISPLAY_MIRROR_Y false
#define DISPLAY_SWAP_XY true

#define DISPLAY_OFFSET_X  0
#define DISPLAY_OFFSET_Y  0

#define DISPLAY_BACKLIGHT_PIN          GPIO_NUM_45
#define DISPLAY_BACKLIGHT_OUTPUT_INVERT false

// CAN（TWAI，500kbps，见 gauge/canbus.cpp / obd.cpp）
#define CAN_TX_PIN GPIO_NUM_14
#define CAN_RX_PIN GPIO_NUM_21

// GPS（UART0，9600，RX44/TX43，见 gauge/sensors.cpp）
#define GPS_UART_TX_PIN GPIO_NUM_43
#define GPS_UART_RX_PIN GPIO_NUM_44

// DS18B20 车内温度（DQ，见 gauge/sensors.cpp）
#define DS18B20_PIN GPIO_NUM_2

#endif // _BOARD_CONFIG_H_

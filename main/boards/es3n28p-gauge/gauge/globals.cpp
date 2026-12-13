// Copyright (c) 2026 抖音搜索啊赛 (Douyin search Asai) / rossi9380 - Qashqai OBD Gauge (see NOTICE / LICENSE)
// 全局变量定义 (data.h 里是 extern 声明)
// 正式固件 v1.0 与探测固件 v0.2 共用
#include "data.h"

VehicleData g_vd;
CanBroadcast g_bc;  // 注: canbus.cpp 里也有一份? 不, 只在这里定义
uint8_t g_page = 0;
bool g_selfTest = false;
uint32_t g_selfTestStart = 0;
bool g_night = false;
uint8_t g_brightness = 255;
RunMode g_mode = MODE_NORMAL;
PersistData g_persist;

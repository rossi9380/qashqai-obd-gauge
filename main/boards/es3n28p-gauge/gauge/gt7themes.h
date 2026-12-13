// Copyright (c) 2026 抖音搜索啊赛 (Douyin search Asai) / rossi9380 - Qashqai OBD Gauge (see NOTICE / LICENSE)
// ============================================================
// GT7 3 套主题移植 (TFT_eSPI 直画重写, 不用 LovyanGFX/GT7 原源码)
// 源项目 caa1211/esp32-gt7-dashboard (MIT), 主题: GT3/Retro/
// Radar。数据源换成 OBD/CAN (g_vd/g_bc)。
// 游戏专属字段 (圈速/Delta/胎温/ABS/TCS/名次/剩余圈数) OBD 没有,
// 一律显示 -- 或隐藏, 不编假数据。
// ============================================================
#pragma once
#include "data.h"

// 画 GT7 主题 (themeIdx 0-2 = GT3/Retro/Radar)
// force=true: 全量重画静态帧; 平时只重画变了的值 (内部缓存)
void gt7Draw(uint8_t themeIdx, bool force);
// 换挡灯状态 (转速 >= 4500, 供 rgbled 参考)
bool gt7ShiftActive();

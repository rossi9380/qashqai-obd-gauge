// Copyright (c) 2026 抖音搜索啊赛 (Douyin search Asai) / rossi9380 - Qashqai OBD Gauge (see NOTICE / LICENSE)
// ============================================================
// 仪表任务入口（二期，main.cpp 实现）
// 板子启动时调 gaugeStartTask() 一次，仪表在独立 FreeRTOS 任务里跑，
// 与小智主任务并行；不改小智的 main.cc。
// ============================================================
#pragma once

void gaugeStartTask();

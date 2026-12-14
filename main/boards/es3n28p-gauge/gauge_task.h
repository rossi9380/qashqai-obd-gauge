// Copyright (c) 2026 抖音搜索啊赛 (Douyin search Asai) / rossi9380 - Qashqai OBD Gauge (see NOTICE / LICENSE)
// ============================================================
// 仪表任务入口（二期，main.cpp 实现）
// 板子启动时调 gaugeStartTask() 一次，仪表在独立 FreeRTOS 任务里跑，
// 与小智主任务并行；不改小智的 main.cc。
// ============================================================
#pragma once

#include <cstdint>

void gaugeStartTask();

// 仪表任务/WDT 故障态 (main.cpp 定义, 只写不读也无妨, 供诊断/日志核对):
// - g_gaugeTaskCreateFailed: xTaskCreate(gauge) 失败。此时仪表任务根本
//   没跑, Serial.begin() 也在该任务里, 诊断页同样由该任务绘制, 三者
//   都指望不上; 唯一通道是 ESP_LOGE 日志 + 本标志 (小智侧/串口日志
//   可读), 故创建失败必须置位, 不能只打一行可能丢的 Serial。
// - g_gaugeWdtSubscribed: esp_task_wdt_add() 成功才 true; false 时
//   不喂狗 (未订阅喂狗只会刷错误), 仪表无 WDT 保护这一事实可查。
// - g_gaugeWdtLastErr: 最近一次 WDT add/reset 的 esp_err_t (0=ESP_OK)。
// - g_gaugeWdtResetFailures: 喂狗失败累计 (只记数, 日志只打首例防刷屏)。
extern volatile bool g_gaugeTaskCreateFailed;
extern volatile bool g_gaugeWdtSubscribed;
extern volatile int32_t g_gaugeWdtLastErr;
extern volatile uint32_t g_gaugeWdtResetFailures;

// Copyright (c) 2026 抖音搜索啊赛 (Douyin search Asai) / rossi9380 - Qashqai OBD Gauge (see NOTICE / LICENSE)
// ============================================================
// 驾驶扩展功能 (二期 B 组, 2026-12-10)
//   电瓶健康 / 驾驶评分 / 0-100 加速计时 / 油耗账本 / 行车日志口
//   只改代码, 不烧录; 由 A 组在 gauge_bridge.cc 里调:
//     桥 Tick() (200ms) 内调 DriveExt_Tick();
//     板子启动注册 MCP 时调 DriveExt_RegisterMcpTools()。
//   数据源: 只读 g_vd / g_persist (data.h), 不碰 R-03 修复代码与自检代码。
//   真实数据铁律: 读不到返回 -- / -1, 绝不编数。
// ============================================================
#pragma once

// A 组约定的共享读数 (一字不差, 见二期准备任务书)
struct DriveExtReadout {
  float batteryRestV = 0; float batteryCrankMinV = 0;
  int batteryHealth = -1; bool batteryWarn = false;
  int driveScore = -1; int harshAccel = 0; int harshBrake = 0;
  int accelBestMs = -1; int accelLastMs = -1;
  float fuelLastTank = -1;
};
DriveExtReadout DriveExt_Readout();
void DriveExt_Tick();               // 由 A 组的桥 Tick() 每 200ms 调一次; 内部再分频 (1 秒级逻辑够用)
void DriveExt_RegisterMcpTools();   // 注册各功能的 MCP 工具 (McpServer::GetInstance().AddTool, 照 gauge_bridge.cc 写法)

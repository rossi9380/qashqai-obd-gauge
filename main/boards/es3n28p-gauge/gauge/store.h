// Copyright (c) 2026 抖音搜索啊赛 (Douyin search Asai) / rossi9380 - Qashqai OBD Gauge (see NOTICE / LICENSE)
// ============================================================
// NVS 持久化 + LittleFS 行车日志
// ============================================================
#pragma once
#include "data.h"

void storeBegin();              // 读 NVS 到 g_persist
bool storeNvsOk();              // N2: 本次开机 NVS 初始化是否成功 (false=begin 失败, 已跳过迁移与读取)
void storeSavePage(uint8_t page);  // 换页/熄火时写 (不频繁擦写)
void storeSaveTotals();         // 保存累计里程/油耗/电瓶
void storeSaveGpsTime(uint32_t epochSec);
// 二期 B 组驾驶扩展 (drive_ext.cpp 用): 保存 0-100 成绩/
// 电瓶趋势/上一箱油耗 (新键, 缺键即默认, 无迁移)。与 storeSaveTotals 分开,
// 避免每次行车中保存累计时顺带擦写扩展字段。
void storeSaveDriveExt();
// W3: 生日保存返回状态 (取代 bool, 区分两种失败; 见 storeSaveBirthday)。
//   OK: 保存/清除成功 (已读回校验); INVALID_INPUT: (m,d) 非法, 不动 NVS/RAM;
//   SAVE_FAILED: 写失败或读回不一致, 但恢复写成功且读回确认旧值在位 (旧值确认保留);
//   RESTORE_FAILED: 恢复旧值写本身失败或恢复后读回旧值不在位, NVS 状态可能异常
//     (可能留错误新值), RAM 仍为旧值。
enum class BirthdaySaveStatus : uint8_t {
  OK = 0,
  INVALID_INPUT,
  SAVE_FAILED,
  RESTORE_FAILED,
};
BirthdaySaveStatus storeSaveBirthday(uint8_t month, uint8_t day);  // S4/W3: 单键 "birth" 写生日并读回校验, 返回状态区分两种失败 (main 侧调此版)
// S4 修订版: 过渡无参版已删除 (全仓 grep 无调用方, 仅剩定义/声明; 见 R3 汇报任务 5)
// P2-47: storeSaveCorner 已删除 (CarCYD 页已删, cornerSig/gaugeSig 无调用方)
void tripLogSample();           // 每分钟一个采样点 -> /triplog.txt
void tripLogSummary();          // 熄火时写本趟汇总
void tripLogDtc();              // 清码前逐条存故障码（审查 P2-1）
void tripLogDtcCodes(const char codes[][6], int count);  // P2-39: 清码成功后写清前快照的码
void storageCleanupIfNeeded();  // 用量 ≥15/16 时自动清理 (开机/录制前/每分钟采样时检查)
void storageCleanupForce();     // 串口 CLEANUP 手动强制清理

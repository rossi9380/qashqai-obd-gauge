// Copyright (c) 2026 抖音搜索啊赛 (Douyin search Asai) / rossi9380 - Qashqai OBD Gauge (see NOTICE / LICENSE)
// ============================================================
// 单按钮导航 (IO3 外接 12mm 换页按钮, INPUT_PULLUP, LOW=按下)
// BOOT (GPIO0) 只保留桌面调试短按切页, 不作为正式导航依赖。
// 中断单通路 + 50ms 沿消抖 + 300ms 切换守卫 (P1-30)。
// 去抖 50ms; 长按阈值 1000ms / 3000ms 可调。
// 动作按松开时的总按住时长判定 (短按 <1s / 长按 1 秒 1-3s / 长按 3 秒 >=3s),
// 避免 3 秒长按在 1 秒处先触发长按 1 秒的冲突。
// 映射 (用户 2026-12-03 定版):
//  短按: 下一页 (12 页循环: 10 张仪表页 + 小智页 + 诊断页; 2026-12-08 起小智页进短按循环)
//  长按 1 秒: 小智唤醒 (二期功能, 切小智页)
//  长按 3 秒: 两分支 (监听模式 = CAN 录制开关 / 正常模式且有故障码 = 清码,
//            过 doClearDtc 三重保险 + 60 秒数据新鲜度; 自检期间只退出自检)。
//            按模式分, 无页号门控。无故障码时不做任何事。
//  告警横幅: 短按确认消除
// ============================================================
#pragma once
#include <Arduino.h>

// 导航状态 (CarCYD 列表/详情/改值/确认)
struct NavState {
  uint8_t liveSel = 0;    // 实时数据选中行 (0-17)
  uint8_t liveTop = 0;    // 实时数据滚动顶 (可见 4 行)
  uint8_t chartSig = 0;   // 曲线页信号 (0-17, 对应实时列表)
  uint8_t dtcSel = 0;     // 故障码选中行
  bool dtcDetail = false; // 故障码详情页
  uint8_t editMode = 0;   // 保留字段 (CarCYD 页已删, 恒为 0)
  uint8_t editSlot = 0;   // 保留字段
  uint8_t editSig = 0;    // 保留字段
  // 2026-12-10 fix1: tripConfirm 已删。行车电脑重置确认入口 V-B 已删,
  // 该字段此后从未被置 true (只在 actShort/actLong1 被读并清 false),
  // 随 tripResetAll() 一并删除; 本趟数据仍在发动机启动边沿自动清零
  // (main.cpp 发动机启动分支)。
};
extern NavState g_nav;

// 长按阈值 (ms, 可调)
extern uint16_t inputLong1Ms;  // 默认 1000
extern uint16_t inputLong3Ms;  // 默认 3000

void inputBegin();       // pinMode + 中断 (setup 里调)
uint32_t inputLastActivityMs();  // fix23: 最近按钮按下时刻 (0=无, 深度休眠推迟判定)
void inputTask();        // IO3 状态机 (loop 里每轮调)
void inputBootTask();    // BOOT 键调试切页 (loop 里每轮调)
void inputNextPage();    // BOOT 短按切页 (调试用)
void doClearDtc();       // main.cpp 的三重保险清码

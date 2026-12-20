// Copyright (c) 2026 抖音搜索啊赛 (Douyin search Asai) / rossi9380 - Qashqai OBD Gauge (see NOTICE / LICENSE)
// ============================================================
// CAN 广播帧解码 (opendbc X-Trail 2017 DBC, MIT)
// 逍客 J11 与 X-Trail T32 / 美版 Rogue 同平台, 同一套 DBC
// 来源: research/nissan-qashqai-pids-verified.md
// 注意: openpilot 线束接前视摄像头处, 不是 OBD 口; OBD 口后有无
// 网关过滤上车实测才知道. 本模块只负责解码 + 记"听到没有",
// 监听不到的信号一律按未听到处理 (UI 打叉), 不编数据.
// ============================================================
#pragma once
#include "data.h"
#include <driver/twai.h>

// 对收到的每一帧调用 (正常模式 OBD 轮询里也会收到广播帧, 同样解码,
// 这样第 2 页挡位/转向灯、第 4 页车身状态不用进监听模式也有 live 数据)
void canbusDecode(const twai_message_t& msg);

// 监听模式串口输出: 变化才打印一行解码结果 (避免 100+fps 刷屏)
void canbusPrintDecoded(const twai_message_t& msg);
// 监听模式 1 秒汇总行
void canbusPrintSummary();

// 原始帧 / 解码 两种串口输出模式切换 (默认 RAW)
void canbusSetRawMode(bool raw);
bool canbusRawMode();

bool canbusHeard(uint32_t id);   // 该 ID 最近 2 秒内听到过
uint32_t canbusLastFrameMs();    // fix23: 最近任意 CAN 帧时刻 (0=本次开机未见, 深度休眠活动判定)
uint32_t canbusLastBroadcastMs();  // 最近广播帧时刻 (排除 OBD/UDS 应答 ID, 静默核查用)
// 每 loop 调一次: 任一帧超 2 秒未收到则清对应的 heard*/t* (P1-11)。
// 建议调用点: main.cpp loop() 中 obdTask()/canListenTask() 分支之后、
// gpsTask() 之前 (两种模式都覆盖, 且无帧到达时也能清超时)。
// 不要只在 canbusDecode 内调用——总线静默时 decode 不跑。
void canbusTick();
// CAN-10: 监听退出时清零 g_bc (heard*/t* 与全部值字段复位到构造初态)。
// 调用点: obd.cpp canListenEnd() 回正常模式时 (与 resetPidValidity() 对称)。
// 只清 g_bc, 不碰 g_vd、不发 CAN 帧。
void canbusReset();
const char* canbusGearStr(int8_t g);  // 1=P 2=R 3=N 4=D 6=L, -1=--

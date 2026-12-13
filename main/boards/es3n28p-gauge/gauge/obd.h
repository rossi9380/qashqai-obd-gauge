// Copyright (c) 2026 抖音搜索啊赛 (Douyin search Asai) / rossi9380 - Qashqai OBD Gauge (see NOTICE / LICENSE)
// ============================================================
// OBD (TWAI) + DTC + CAN 监听模式
// ============================================================
#pragma once
#include "data.h"

// 正常模式: 初始化 TWAI (500k/250k 自动切换) + PID 位图探测
void obdBegin();
void obdPrepareDeepSleep();  // fix23: 停 TWAI + CAN TX 拉高隐性 (睡前, 防钳总线)
void obdTask();                 // 轮询一个到期 PID (每 loop 调用)
bool obdReadDtc();              // Mode 03 读故障码 (节流调用); 返回是否收到完整有效的 0x43 帧
                                // (R2: 窗口内收到多帧首帧即 dtcIncomplete=true, 返回 false)
bool obdClearDtc();             // Mode 04 清码, 返回是否成功
bool obdIsSupported(uint8_t pid);
bool obdSupportKnown(void);  // 支持探测是否已完成 (三段均已探或已放弃); 未完成时 SUP 不得按 22/22 显示
bool obdIsFailed(uint8_t pid);  // 探测失败 (连续 3 次无响应)
float obdPidValue(PidIdx idx);
bool  obdPidValid(PidIdx idx);
// 2026-12-11 fix3: MIL 灯是否亮 (故障报警唯一门控)。
// 只按 Mode 01 PID 0x01 byte A bit7 (P_MIL): 有效且=1 才算亮。
// 有存码≠亮灯 (如 P0461 油位传感器不一定点亮 MIL); MIL 位 0 时不报
// 故障横幅、不亮故障红字, 只在诊断页显示存码数 (Mode 03 计数不动)。
// P_MIL 无效 (未读到/链路断开) 时返回 false, 不报警 (不猜)。
bool obdMilOn();
bool obdPidHeld(PidIdx idx);  // 该 PID 值是否为容忍窗口内的保持值 (失败 1-2 次, 仍显旧值); idx 越界返回 false
uint32_t obdPidLastOkMs(PidIdx idx);  // 该 PID 最近一次成功读取时刻 (ms); idx 越界返回 0
uint32_t obdLastRpmOkMs(void);        // 转速 PID 最近一次成功读取时刻 (ms, 熄火状态机用)
uint32_t obdLastSpeedOkMs(void);      // 车速 PID 最近一次成功读取时刻 (ms, 熄火状态机用)
// 2026-12-10 fix1 (GPT 27 段第二轮): 真实扭矩 (22 1214) 新鲜度。
// 超时按该 DID 实际轮询周期定: intervalMs=1000ms, 健康时两次成功更新间隔
// ≤约 1.5 秒 (间隔 + 轮询轮转/调度余量 + 发送失败退避); 5000ms ≈ 5 个
// 正常周期 (3 个以上健康更新周期 + 余量), 健康运行时永不误判过期,
// 轮询循环停转时把过期 bound 到 5 秒。不是随便照搬 2 秒 (链路门控另有
// g_vd.linked 的 2 秒新鲜度, 两者互补, 见 T_POWER_HP)。
// 注意: 3 次连续失败进 TEMP_DISABLED 时 udsMarkFailed 已清 valid,
// 该门控是第二层防线, 覆盖"循环停转、失败从未被记"的情形。
#define REAL_TORQUE_TIMEOUT_MS 5000
bool realTorqueFresh(uint32_t now);  // realTorqueValid && (now - realTorqueMs) < 超时
const char* obdDtcDesc(const char* code);  // 常见码中文含义

// ---------------- 探测固件 v0.2 公开接口 ----------------
// 单次 UDS 查询 (svc 0x22/0x21), 返回原始数据字节; 探测固件用
bool obdProbeUds(uint8_t svc, uint16_t did, uint16_t txId, uint16_t rxId,
                 uint8_t out[4], uint8_t& outLen);
// 单次 Mode 01 查询, 返回原始数据字节 (raw4[0..3] = data[3..6])
bool obdProbePid(uint8_t pid, uint8_t raw4[4]);
// 切换 TWAI 波特率并重建 (0=500k, 1=250k), 返回是否成功
bool obdProbeSetBaud(int baudIdx);
int  obdProbeBaudIdx();

// ---------------- CAN 监听模式 (被动, 只收不发) ----------------
// 进入/退出监听模式 (切换时重建 TWAI 驱动)
void canListenBegin();          // 进监听: 停 OBD, TWAI listen-only
void canListenEnd();            // 回正常: 重建 TWAI normal, 恢复 OBD
bool obdTakeListenExitPending();  // B30: 取走监听退出待处理标志 (取走即清, 只消费一次)
void canListenTask();           // 监听模式下收帧 + 串口打印 + 可选录制
bool canIsRecording();
void canToggleRecord();         // 开始/停止录制 (换页键长按 3s 或串口 CANLOG)
uint32_t canFrameCount();
uint32_t canLastId();
uint32_t canRateFps();
const char* canLogName();
void canExportLog(const char* name);  // 串口导出指定录制文件 (空=最新)
void canListLogs();
void canStatus();

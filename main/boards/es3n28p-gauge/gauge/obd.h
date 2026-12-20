// Copyright (c) 2026 抖音搜索啊赛 (Douyin search Asai) / rossi9380 - Qashqai OBD Gauge (see NOTICE / LICENSE)
// ============================================================
// OBD (TWAI) + DTC + CAN 监听模式
// ============================================================
#pragma once
#include <cstdint>

// ---------------- fix29 B 组纯判定逻辑 (主机可测) ----------------
// 本段不依赖 Arduino/data.h, test_fix29b.cc 以 OBD_PURE_ONLY 真编译
// 本段 (不镜像); 生产构建不定义该宏, 行为与普通头文件一致。
namespace obdlogic {

// ---- Mode 01 应答模块锁定 ----
// 广播请求 0x7DF 下 0x7E8-0x7EF 任一模块都可应答同一 PID (如 TCM
// 0x7E9 也回车速类 PID), 旧实现先到先得, 数值来源在 ECM/TCM 间
// 随机跳。UDS 已按目标地址 (txId/rxId) 区分, Mode 01 改为:
//   1) 0x7E8 (ECM) 一出现即锁定并采纳, 此后只认 0x7E8;
//   2) 未锁定且只有非 7E8 应答时不采纳该样本, 只记为候选证据,
//      并在本次 150ms 窗口内继续等 7E8 (ECM 只是慢一拍时不误锁);
//   3) 同一候选 ID 在相邻查询 (间隔 <=10s) 中累计 3 次"有候选、
//      无 7E8"才锁定为回退模块 (防实车 ECM 非 7E8 时全无数据),
//      锁定那次仍不采纳样本, 下一查起按锁定 ID 正常采纳;
//   4) 回退锁定后每 30s 有一查做"全窗口复核": 回退帧先暂存、等满
//      窗口, 7E8 出现即改锁 ECM 并采纳 7E8, 否则采纳暂存帧
//      (不丢数据, 只是该查多等至窗口末)。防开机时 ECM 未醒、
//      先锁了 TCM, ECM 醒后永远用错模块。
// 7E8 的短帧/否定帧同样证明 ECM 在 7E8 (见 mode01NoteEcmPresent),
// 不得因某个 PID 被 ECM 拒绝就转锁其他模块。
// fix30: ms->tick 向上取整。CONFIG_FREERTOS_HZ=100 时
// pdMS_TO_TICKS(5)=0, 读码 5ms 切片变 0 tick 纯轮询忙等 300ms,
// 窗口尾段剩余 <10ms 也截断成 0。向上取整且至少 1 tick:
// 切片真阻塞让出 CPU, 窗口不提前结束 (最多多等 <1 tick)。
inline uint32_t msToTicksCeil(uint32_t ms, uint32_t tickHz) {
  if (ms == 0 || tickHz == 0) return 0;
  uint32_t ticks = (uint32_t)(((uint64_t)ms * tickHz + 999) / 1000);
  return ticks == 0 ? 1 : ticks;
}

static constexpr uint16_t kEcmRxId = 0x7E8;
static constexpr uint8_t kMode01FallbackHits = 3;
static constexpr uint32_t kMode01CandidateGapMs = 10000;
static constexpr uint32_t kMode01EcmRecheckMs = 30000;

struct Mode01Responder {
  uint16_t lockedId = 0;         // 0=未锁定; 0x7E8=ECM; 其他=回退模块
  uint16_t candidateId = 0;      // 未锁定时的回退候选 ID
  uint8_t candidateHits = 0;     // 候选累计"无 7E8"次数
  uint32_t candidateLastMs = 0;  // 候选最近一次证据时刻
  uint32_t lastEcmRecheckMs = 0; // 回退锁定/上次全窗口复核时刻
};

struct Mode01QueryCtx {
  bool waitFullWindow = false;  // 本查须等满窗口 (未锁定/复核查)
  uint16_t stashId = 0;         // 已暂存的非 7E8 应答 ID (0=无)
};

enum class Mode01FrameAction : uint8_t { IGNORE, ACCEPT, STASH };

inline void mode01Reset(Mode01Responder& s) { s = Mode01Responder{}; }

// 本查是否须等满窗口才可采纳非 7E8 帧。锁定 ECM 时恒 false
// (7E8 帧到即采纳, 其他模块直接忽略, 不加延迟)。
inline bool mode01WaitFullWindow(const Mode01Responder& s, uint32_t now) {
  if (s.lockedId == 0) return true;
  if (s.lockedId == kEcmRxId) return false;
  return (uint32_t)(now - s.lastEcmRecheckMs) >= kMode01EcmRecheckMs;
}

inline Mode01QueryCtx mode01BeginQuery(const Mode01Responder& s, uint32_t now) {
  Mode01QueryCtx ctx;
  ctx.waitFullWindow = mode01WaitFullWindow(s, now);
  return ctx;
}

// 7E8 出现即锁 ECM (含短帧/否定帧等"ECM 在场"证据, 调用方对
// 数据不可采纳的 7E8 帧调本函数, 对可采纳帧走 mode01OnFrame)。
inline void mode01NoteEcmPresent(Mode01Responder& s) {
  s.lockedId = kEcmRxId;
  s.candidateId = 0;
  s.candidateHits = 0;
}

// 一帧"合法可采纳"的 Mode 01 应答 (调用方已验 0x41/PID/长度)。
inline Mode01FrameAction mode01OnFrame(Mode01Responder& s, Mode01QueryCtx& ctx,
                                       uint16_t id) {
  if (id < 0x7E8 || id > 0x7EF) return Mode01FrameAction::IGNORE;
  if (id == kEcmRxId) {
    mode01NoteEcmPresent(s);
    return Mode01FrameAction::ACCEPT;
  }
  if (s.lockedId == kEcmRxId) return Mode01FrameAction::IGNORE;
  if (s.lockedId != 0 && s.lockedId != id) return Mode01FrameAction::IGNORE;
  // 未锁定, 或回退锁定且正是锁定模块:
  if (!ctx.waitFullWindow) return Mode01FrameAction::ACCEPT;  // 回退常规查
  if (ctx.stashId != 0) return Mode01FrameAction::IGNORE;    // 本查只暂存首帧
  ctx.stashId = id;
  return Mode01FrameAction::STASH;
}

// 窗口到期: 返回 true 表示暂存帧现在可采纳 (回退复核查无 7E8)。
// 未锁定时只累计候选证据并返回 false (样本不采纳); 累计满 3 次
// 在此锁定回退模块, 下一查起采纳。
inline bool mode01OnTimeout(Mode01Responder& s, Mode01QueryCtx& ctx,
                            uint32_t now) {
  if (ctx.stashId == 0) return false;
  uint16_t id = ctx.stashId;
  ctx.stashId = 0;
  if (s.lockedId == kEcmRxId) return false;  // 窗口内 ECM 已现身, 暂存作废
  if (s.lockedId == id) {                    // 回退复核查: 无 7E8, 采纳暂存
    s.lastEcmRecheckMs = now;
    return true;
  }
  if (s.lockedId != 0) return false;  // 锁的是别的模块 (防御, 正常不可达)
  if (s.candidateId == id &&
      (uint32_t)(now - s.candidateLastMs) <= kMode01CandidateGapMs) {
    if (s.candidateHits < 255) s.candidateHits++;
  } else {
    s.candidateId = id;
    s.candidateHits = 1;
  }
  s.candidateLastMs = now;
  if (s.candidateHits >= kMode01FallbackHits) {
    s.lockedId = id;
    s.candidateId = 0;
    s.candidateHits = 0;
    s.lastEcmRecheckMs = now;  // 30s 后首查全窗口复核 7E8
  }
  return false;
}

// ---- DTC 快照提交 ----
// 读码先落暂存快照, 完整成功 (收到有效 0x43 且不 incomplete) 才
// 整体提交为已发布快照; 超时/发送失败/不完整时保留上次成功快照
// 的 count/codes/readOk/readMs 不动 (存码不再因一次超时暂消失,
// 新鲜度仍由 readMs 的 60s 门控把关), 只更新 incomplete/negNrc
// 这两个"最近一次尝试"状态, 使不完整/否定仍可被上层感知并拒绝
// 清码。readOk 语义由此变为"已发布快照来自一次完整成功读取"。
struct DtcSnapshot {
  uint8_t count = 0;
  char codes[6][6] = {};
  bool readOk = false;
  bool incomplete = false;
  uint8_t negNrc = 0;
  uint32_t readMs = 0;
};

enum class DtcReadResult : uint8_t { OK, INCOMPLETE, FAIL, BUSY };
enum class DtcClearResult : uint8_t { OK, FAIL, BUSY };

inline DtcReadResult dtcCommitAttempt(DtcSnapshot& published,
                                      const DtcSnapshot& staging,
                                      uint32_t now) {
  if (staging.readOk && !staging.incomplete) {
    published = staging;
    published.readMs = now;
    return DtcReadResult::OK;
  }
  published.incomplete = staging.incomplete;
  published.negNrc = staging.negNrc;
  return staging.incomplete ? DtcReadResult::INCOMPLETE : DtcReadResult::FAIL;
}

// ---- DTC 操作互斥 (读/清重入) ----
// 读码窗口切片轮询按键, 窗内长按清码会重入: 旧实现清码先发
// Mode 04、复读时因读码重入保护返回 false, 上层误报"清码失败"
// (其实可能已清)。改为操作级互斥: 读/清任一进行中, 另一操作
// 在发送任何帧之前即返回 BUSY (可区分状态), 不发 Mode 04、
// 不动快照, 上层应提示稍后重试而非失败。清码内部的复读是
// CLEARING 操作的一部分, 不经本互斥 (见 obd.cpp)。
enum class DtcOp : uint8_t { IDLE, READING, CLEARING };

struct DtcOpState {
  DtcOp op = DtcOp::IDLE;
};

inline bool dtcOpTryBegin(DtcOpState& s, DtcOp op) {
  if (s.op != DtcOp::IDLE) return false;
  s.op = op;
  return true;
}
inline void dtcOpEnd(DtcOpState& s, DtcOp op) {
  if (s.op == op) s.op = DtcOp::IDLE;
}

}  // namespace obdlogic

#ifndef OBD_PURE_ONLY
#include "data.h"

// 正常模式: 初始化 TWAI (500k/250k 自动切换) + PID 位图探测
void obdBegin();
void obdPrepareDeepSleep();  // fix23: 停 TWAI + CAN TX 拉高隐性 (睡前, 防钳总线)
void obdTask();                 // 轮询一个到期 PID (每 loop 调用)
// fix29 B: 读码结果可区分 (OK 完整成功并已提交新快照 / INCOMPLETE
// 本次不完整, 保留上次成功快照 / FAIL 超时或发送失败, 同样保留 /
// BUSY 已有读/清操作进行中, 未发送)。bool 版为兼容旧调用方:
// 仅 OK 返回 true。
using ObdDtcReadResult = obdlogic::DtcReadResult;
using ObdDtcClearResult = obdlogic::DtcClearResult;
ObdDtcReadResult obdReadDtcEx();    // Mode 03 读故障码 (节流调用)
bool obdReadDtc();                  // 兼容版: obdReadDtcEx() == OK
// fix29 B: 清码结果可区分 (OK 已清且复读 0 码 / FAIL 未确认清净 /
// BUSY 读码或清码进行中, 未发送 Mode 04, 应稍后重试而非报失败)。
// bool 版为兼容旧调用方: 仅 OK 返回 true; 上层文案区分 BUSY 须
// 改调本函数 (main.cpp doClearDtc, 不在本组文件范围内)。
ObdDtcClearResult obdClearDtcEx();  // Mode 04 清码 + 复读验证
bool obdClearDtc();                 // 兼容版: obdClearDtcEx() == OK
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
#endif  // OBD_PURE_ONLY

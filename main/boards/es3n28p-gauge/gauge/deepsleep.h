// Copyright (c) 2026 抖音搜索啊赛 (Douyin search Asai) / rossi9380 - Qashqai OBD Gauge (see NOTICE / LICENSE)
// ============================================================
// fix23 深度休眠 (用户 2026-12-13 选深度休眠): OBD 常电拔钥匙屏常亮
// 耗电约 120-200mA (12V 侧), 熄火后进 deep sleep, 按钮/CAN/定时唤醒。
// 本头文件是纯判定逻辑 (主机可测, test_fix23.cc /
// test_p1_01_deepsleep.cc 真编译); esp_sleep 与外设关断在
// deepsleep.cpp。
//
// 唤醒源: IO3 换页按钮 (INPUT_PULLUP, 按下低) + IO21 CAN RX
// (SN65HVD230 空闲隐性高, 帧显性位低) 均为 RTC 脚 (S3 RTC GPIO
// 0-21), ext1 ANY_LOW 一并覆盖: 按按钮、开门/通电 CAN 广播帧都醒。
// 定时 30 分钟醒查: 静默核查 (见下), 无活动快速再睡。
//
// P1-01 (2026-12-14 GPT 指控核实属实后修): 旧熄火候选
// candCond=rpmGone&&spdGone&&!linked, 其中 rpmGone/spdGone 含
// "样本超时 >=5 秒" —— 运行中拔 OBD / CAN 中断 / TWAI 停, 10 秒后
// 即误判熄火: 结束页结算拆趟 + 开启 5 分钟休眠倒计时, 行车中灭屏。
// 修法: 发动机状态置信度四态 (EngineConfidence), 数据超时只进
// UNKNOWN, 永不作熄火证据。熄火确认 (STOP_CONFIRMED) 必须三项
// 新鲜证据同时齐: 新鲜零转速累计 >=3 秒 + 新鲜零车速 + 新鲜低压
// (<13.0V) 累计 >=2 秒。仅通信丢失: 禁结束页结算、禁自动休眠
// (三条休眠路径全查 ranSinceStopConfirmed, 等任意久都不睡);
// 通信恢复后按新鲜证据回 RUNNING (同趟继续) 或确认熄火再结算。
// 真熄火: ECU 熄火后仍应答期间证据累满, 约 3 秒出结束页 (fix21
// 电压辅助路径的时序保留, 只是车速一项由"超时也算"收紧为必须
// 新鲜零车速); 证据在确认时刻锁存 (stopEvidenceLatched), 之后
// ECU 休眠、样本变陈旧不撤销资格, 5 分钟静默后睡。
// park/定时路径的资格: 本次开机从未运转过 (ranSinceStopConfirmed
// =false) 且无运转/充电证据 —— 这是"从已确认的休眠中被唤醒后
// 无人打火"或"通电未启动", 与"运转中通信丢失"严格区分: 后者
// ranSinceStopConfirmed=true 且无锁存熄火证据, 三路径全禁。
//
// 静默核查 (Claude 审计追加): 定时唤醒不再完整开机亮屏自检出声。
// 板级构造在启动小智核心 (音频/WiFi) 前阻塞等待核查结论; 仪表
// 任务背光关+LCD 面板睡眠+不自检+功放静音+GPS 保持待机, 只跑
// OBD/CAN 监听。45 秒内见 CAN 帧/链路/新鲜电压/按钮/串口活动
// -> 退出静默正常开机 (面板唤醒+自检+GPS 唤醒+功放使能);
// 全静默 -> 快速再睡。台架 carSeen=false 时静默到期不睡、转正常
// 开机 (防台架黑屏失联, 也给串口留活动入口)。
//
// 防误睡/防台架失联:
// - carSeen 门控: 本次上电周期内见过 CAN 帧/ECU 才允许自动睡。
//   台架 USB 供电从未见车 -> 永不自动睡, 烧录/串口不失联。
//   carSeen 存 RTC 内存跨 deep sleep 保留, 断电 (拔下上台架) 清除。
// - 行驶/转速>0/车速>0/充电电压>13.0V/监听模式/自检/结束页
//   显示中一律不睡; 按钮或串口命令活动推迟。
// - 串口 SLEEP [秒] 强制睡 (台架验证用), NOSLEEP 本次开机禁用,
//   SLEEPSTAT 看计数/唤醒原因。
//
// 睡后电流估算 (未实测, 实测待用户串万用表; 2026-12-14 更新):
// 睡前关断软件能关的: GPS $PCAS12 待机 (ATGM336H-6N 手册待机
// <10uA, 运行约 25-42mA; 本机模块待机是否生效未实测)、LCD
// DISPOFF+SLPIN (控制器 uA 级, 背光本已关)、RGB 灭 (WS2812
// 黑色仍有约 0.5-1mA 静态, VCC 无门控脚切不断)、功放 GPIO1
// 拉高禁用、TWAI 停。切不断/不能关的: CAN 收发器 SN65HVD230
// RS 脚未接 GPIO, 软件进不了待机 (370uA), 且接收器必须保持
// 活跃做 CAN 唤醒, 活跃电流约 10mA typ @3.3V, 是睡后大头;
// ES8311 编解码器、稳压器静态电流亦在。估算 12V 侧约
// 5-12mA、一周约 0.8-2.0Ah (修前估算 15-35mA / 2.5-6Ah,
// GPS 20-30mA 是当时大头)。若日后把 RS 脚接 GPIO 拉高进
// 待机 (接收器仍活跃、CAN 唤醒不受影响), 还可再降约 10mA
// @3.3V —— 硬件改动, 本轮不做。静默核查 45 秒/30 分钟占空:
// 核查期背光关/GPS 待机/小智核心未启动, 估算 12V 侧
// 40-80mA, 平均再加约 1-2mA; 修前完整开机亮屏约
// 120-200mA, 平均加约 3-5mA 且每半小时亮屏自检出声。
// ============================================================
#pragma once
#include <cstdint>

namespace deepsleep {

// 熄火确认后延时 5 分钟才睡 (用户担心行车灭屏: 多条件同时成立
// 且持续 5 分钟, 任何一条件恢复即取消/推迟)。
static constexpr uint32_t kSleepAfterOffMs = 5UL * 60 * 1000;
// 睡前 CAN 静默要求: 模块熄火后还会广播一阵, 静默 60 秒再睡,
// 避免刚睡就被残余广播帧唤醒 (唤醒后走 park 路径 5 分钟再睡, 不丢)。
static constexpr uint32_t kCanQuietMs = 60000;  // CAN 静默 60 秒优先睡
// fix28 (实车 2026-12-14): 结束页已出=熄火证据齐, 人坐车里开门等
// CAN 帧一直刷静默计时, 屏永不息。CAN 活跃只推迟到上限: 熄火
// 确认满 10 分钟且无转速/车速/充电 (硬门控在上) 强制睡, CAN 帧
// 不无限刷新。行驶证据任一成立仍绝不睡 (硬门控先于本上限)。
// park 路径 (CAN/按钮唤醒后无人打火, 或通电未启动): 活动静默
// 5 分钟再睡。给开门拿东西/看仪表留足窗口, 也给台架烧录留窗口。
static constexpr uint32_t kParkQuietMs = 5UL * 60 * 1000;
static constexpr uint32_t kCanForceOffMs = 10UL * 60 * 1000;  // fix28 CAN 上限
// 定时唤醒静默核查窗: 醒后 45 秒无 CAN 帧/链路/新鲜电压/活动
// 即再睡 (不跑满 park 5 分钟, 压低周期唤醒平均电流; 45 秒足够
// OBD 轮询/CAN 广播露头, 与 fix23 原核查窗一致)。
static constexpr uint32_t kTimerWakeCheckMs = 45000;
// 定时唤醒周期 30 分钟。
static constexpr uint32_t kTimerWakeSec = 30UL * 60;
// 充电电压门槛: >13.0V 绝不睡 (用户硬门禁; 运行约14.2V/熄火约12.6V)。
// 同时是熄火低压证据门槛: 新鲜电压 <13.0V 才算发电机停转。
static constexpr float kChargeVoltMinV = 13.0f;
// fix30 P1: GPS 车速硬门控阈值。OBD 通信丢失/熄火证据锁存后车辆
// 被拖行/溜车时 OBD 车速无新鲜样本, 旧判定三路径都可能睡。GPS
// 新鲜车速 >3km/h (静止漂移速度噪声通常 <2km/h, 与 stopped 口径
// 一致) 绝不睡, 含 park/定时唤醒路径; 陈旧 GPS 不作证据。
static constexpr float kGpsMovingKmh = 3.0f;
// 熄火确认证据时长 (fix21 时序保留): 新鲜 rpm=0 累计 >=3 秒
// (结束页约熄火后 3 秒出) + 新鲜低压累计 >=2 秒。
static constexpr uint32_t kStopRpmZeroMs = 3000;
static constexpr uint32_t kStopVoltLowMs = 2000;

// ---- P1-01 发动机状态置信度 ----
// UNKNOWN: 无新鲜转速证据 (通信丢失/从未见/转速在 0.5-50 的
//   过渡区)。超时只进这里, 不结算、不睡。
// RUNNING: 新鲜转速 >50。
// STOP_CANDIDATE: 新鲜转速为 0, 但熄火证据未齐 (时长/车速/
//   电压任一未满足)。不结算、不睡, 等证据齐或转速恢复。
// STOP_CONFIRMED: 三项新鲜证据同时齐 (见 freshStopEvidence)。
enum class EngineConfidence : uint8_t {
  UNKNOWN = 0,
  RUNNING,
  STOP_CANDIDATE,
  STOP_CONFIRMED,
};

// 一拍的发动机证据 (main.cpp 按样本时间戳填新鲜度与累计时长;
// 累计时长只按时间戳推进过的新鲜样本累计, 见 main.cpp B24/fix21
// 去抖, 冻结样本不推进)。
struct EngineEvidence {
  bool rpmFresh = false;
  float rpm = 0;
  bool speedFresh = false;
  float speed = 0;
  bool voltFresh = false;
  float voltage = 0;
  bool linked = false;             // ECU 链路 (最近 2 秒有响应)
  uint32_t rpmZeroAccMs = 0;       // 新鲜 rpm=0 样本累计确认时长
  uint32_t voltLowAccMs = 0;       // 新鲜低压样本累计确认时长
};

// 熄火确认的全部证据: 三项都必须新鲜。linked 不单独要求:
// 三个 PID 都有新鲜样本本身即通信证据; 反过来 linked=true 而
// 样本不新鲜/数值不对, 什么都不证明。
inline bool freshStopEvidence(const EngineEvidence& ev) {
  return ev.rpmFresh && ev.rpm <= 0.5f &&
         ev.rpmZeroAccMs >= kStopRpmZeroMs &&
         ev.speedFresh && ev.speed < 1.0f &&
         ev.voltFresh && ev.voltage < kChargeVoltMinV &&
         ev.voltLowAccMs >= kStopVoltLowMs;
}

inline bool freshRunningEvidence(const EngineEvidence& ev) {
  return ev.rpmFresh && ev.rpm > 50.0f;
}

// 瞬时置信度分类。状态锁存 (确认后 ECU 休眠样本变陈旧、运转中
// 通信丢失) 由 main.cpp 的状态机负责, 本函数只看这一拍证据。
inline EngineConfidence classifyEngine(const EngineEvidence& ev) {
  if (freshRunningEvidence(ev)) return EngineConfidence::RUNNING;
  if (freshStopEvidence(ev)) return EngineConfidence::STOP_CONFIRMED;
  if (ev.rpmFresh && ev.rpm <= 0.5f) return EngineConfidence::STOP_CANDIDATE;
  return EngineConfidence::UNKNOWN;  // 超时/无样本/过渡转速: 不猜
}

enum class SleepReason : uint8_t {
  NONE = 0,
  OFF_EDGE,    // 熄火确认后延时到
  TIMER_WAKE,  // 定时唤醒静默核查无活动再睡
  PARK,        // 唤醒/通电后静默 5 分钟
};

struct SleepInputs {
  uint32_t nowMs = 0;
  uint32_t bootMs = 0;          // 本次开机时刻 (millis 基准)
  bool carSeen = false;         // 本上电周期见过 CAN 帧/ECU (RTC 保留)
  bool inhibited = false;       // NOSLEEP 串口禁用 (本次开机)
  bool engineOn = false;
  bool rpmValid = false;        // 转速新鲜有效 (main 填, 含时间戳新鲜度)
  float rpm = 0;
  bool speedValid = false;      // 车速新鲜有效
  float speed = 0;
  bool voltValid = false;       // 电压 PID 新鲜有效
  float voltage = 0;
  bool gpsSpeedValid = false;   // fix30: GPS 定位新鲜 (main 填, <2s)
  float gpsSpeedKmh = 0;        // fix30: GPS 真速度 km/h
  bool voiceActive = false;     // fix30: 小智聆听/说话/思考/连接中
  bool listening = false;       // CAN 监听模式
  bool selfTest = false;
  bool farewellActive = false;  // 结束页显示中
  uint32_t engOffEdgeMs = 0;    // 本次开机熄火确认边沿时刻, 0=未确认熄火
  uint32_t lastCanMs = 0;       // 最近 CAN 帧时刻, 0=本次开机未见
  uint32_t lastActivityMs = 0;  // 最近按钮/串口命令活动, 0=无
  bool timerWake = false;       // 本次开机由定时器唤醒
  // P1-01 置信度与资格锁存:
  EngineConfidence confidence = EngineConfidence::UNKNOWN;
  // 新鲜熄火证据曾完整成立并锁存 (确认边沿时, 或通电未启动时
  // 证据齐)。锁存后 ECU 休眠样本陈旧不撤销。
  bool stopEvidenceLatched = false;
  // 自上次确认熄火后发动机运转过 (含运转中通信丢失进 UNKNOWN)。
  // true 且无锁存证据 = 仅通信丢失, 三条路径全禁睡。
  bool ranSinceStopConfirmed = false;
};

// 纯判定: 返回是否进 deep sleep 及路径。所有时刻同为 millis 基准,
// 用无符号差抗回绕。
inline SleepReason decideSleep(const SleepInputs& in) {
  // 硬门控: 台架未见车 / 人工禁用 / 运转证据 / 特殊模式, 一律不睡。
  if (!in.carSeen || in.inhibited) return SleepReason::NONE;
  if (in.engineOn || in.listening || in.selfTest || in.farewellActive)
    return SleepReason::NONE;
  if (in.rpmValid && in.rpm > 0.0f) return SleepReason::NONE;  // 硬门禁: 转速>0 绝不睡
  if (in.speedValid && in.speed > 0.0f) return SleepReason::NONE;  // 硬门禁: 车速>0 绝不睡
  if (in.voltValid && in.voltage > kChargeVoltMinV) return SleepReason::NONE;
  // fix30 P1 硬门禁: GPS 新鲜车速 >阈值绝不睡 (拖行/溜车/OBD 断链
  // 行车), 先于三条路径; 语音活动中绝不睡 (聊天中途灭屏)。
  if (in.gpsSpeedValid && in.gpsSpeedKmh > kGpsMovingKmh)
    return SleepReason::NONE;
  if (in.voiceActive) return SleepReason::NONE;
  // P1-01: 运转中/候选中绝不睡; 运转后仅通信丢失 (UNKNOWN 且
  // 跑过且无锁存熄火证据) 绝不睡, 等任意久都不睡。
  if (in.confidence == EngineConfidence::RUNNING ||
      in.confidence == EngineConfidence::STOP_CANDIDATE)
    return SleepReason::NONE;
  if (in.ranSinceStopConfirmed && !in.stopEvidenceLatched)
    return SleepReason::NONE;

  const uint32_t bootAge = in.nowMs - in.bootMs;
  // CAN 静默时长: 本次开机未见帧时以开机时刻起算 (静默=bootAge)。
  const uint32_t canQuiet =
      in.lastCanMs ? (in.nowMs - in.lastCanMs) : bootAge;
  const uint32_t actQuiet =
      in.lastActivityMs ? (in.nowMs - in.lastActivityMs) : bootAge;

  // 路径 A: 熄火确认边沿后持续 5 分钟 + CAN 静默 60 秒 + 按钮/
  // 串口静默 5 分钟, 多条件同时成立才睡; 任一恢复 (转速/车速/
  // 电压/CAN/活动) 即被硬门控或静默计时挡住, 无强制上限。
  // P1-01: 边沿必须有锁存的新鲜熄火证据背书 (无背书的边沿
  // 不存在于新状态机, 此处防御性拒绝且不回落 park)。
  if (in.engOffEdgeMs != 0) {
    if (!in.stopEvidenceLatched) return SleepReason::NONE;
    const uint32_t offAge = in.nowMs - in.engOffEdgeMs;
    if (offAge >= kSleepAfterOffMs && actQuiet >= kSleepAfterOffMs &&
        (canQuiet >= kCanQuietMs || offAge >= kCanForceOffMs))
      return SleepReason::OFF_EDGE;
    return SleepReason::NONE;  // 熄火路径未到点不走 park (避免提前)
  }

  // 路径 B: 定时唤醒静默核查。核查窗内见过 CAN 帧/活动 -> 不走
  // 快速再睡 (main 已退出静默转正常开机, 交 park 路径); 全静默
  // -> 再睡。本次开机运转过的情况已在上方 ranSinceStopConfirmed
  // 门控挡住 (核查中打着车又通信丢失也不睡)。
  if (in.timerWake && bootAge >= kTimerWakeCheckMs &&
      in.lastCanMs == 0 && in.lastActivityMs == 0)
    return SleepReason::TIMER_WAKE;

  // 路径 C: park。CAN/按钮唤醒后或通电未启动, 静默 5 分钟再睡。
  // bootAge 下限同 5 分钟: 刚开机 (含 CAN 唤醒) 不立即睡。
  // 资格同上: 从未运转过, 或已有锁存熄火证据。
  if (bootAge >= kParkQuietMs && canQuiet >= kParkQuietMs &&
      actQuiet >= kParkQuietMs)
    return SleepReason::PARK;

  return SleepReason::NONE;
}

// ---- 静默核查裁决 (纯判定, main.cpp 每 200ms 调) ----
enum class SilentOutcome : uint8_t {
  CONTINUE = 0,     // 继续静默核查
  EXIT_ACTIVITY,    // 有活动: 退出静默, 正常开机
  RESLEEP,          // 核查窗到且全静默: 快速再睡
  EXIT_FAILSAFE,    // 核查窗到但不许睡 (台架未见车): 转正常开机
};

struct SilentInputs {
  uint32_t nowMs = 0;
  uint32_t bootMs = 0;
  bool carSeen = false;
  bool canSeen = false;       // 本次开机见过 CAN 帧 (含 OBD 应答)
  bool linked = false;        // ECU 链路在线
  bool voltFresh = false;     // 新鲜电压样本 (ECU 在应答 = 车醒着)
  bool activity = false;      // 按钮/串口命令活动
  bool gpsMoving = false;     // fix30: GPS 新鲜车速 >阈值 (车在动)
  EngineConfidence confidence = EngineConfidence::UNKNOWN;
};

inline SilentOutcome decideSilentCheck(const SilentInputs& in) {
  // 任何活动都转正常开机: CAN 广播/应答、ECU 链路、新鲜电压
  // (钥匙 ON 未启动也算车醒着, 正常开机后走 park 路径)、
  // 按钮/串口、转速证据 (运转/候选)。
  if (in.canSeen || in.linked || in.voltFresh || in.activity ||
      in.gpsMoving ||
      in.confidence == EngineConfidence::RUNNING ||
      in.confidence == EngineConfidence::STOP_CANDIDATE ||
      in.confidence == EngineConfidence::STOP_CONFIRMED)
    return SilentOutcome::EXIT_ACTIVITY;
  if (in.nowMs - in.bootMs >= kTimerWakeCheckMs)
    return in.carSeen ? SilentOutcome::RESLEEP
                      : SilentOutcome::EXIT_FAILSAFE;
  return SilentOutcome::CONTINUE;
}

}  // namespace deepsleep

// ---- deepsleep.cpp (ESP 侧, 主机测试不链接) ----
void deepSleepInit();           // 读唤醒原因/RTC 计数, 打印; setup 调一次
void deepSleepMarkCarSeen();    // 见 CAN 帧/ECU 时调 (幂等)
bool deepSleepCarSeen();
bool deepSleepTimerWake();      // 本次开机是否定时唤醒
void deepSleepSetInhibited(bool v);
bool deepSleepInhibited();
// 静默核查: 定时唤醒开机即 true (deepSleepInit 前亦然, 防小智
// 核心抢先出声); 活动退出/正常开机由 deepSleepExitSilent 清。
bool deepSleepSilentActive();
// 退出静默转正常开机: 释放背光 hold、功放使能、唤醒板级等待者。
// 面板/GPS/自检的恢复由 main.cpp 调各自接口。
void deepSleepExitSilent();
// 板级构造调用 (启动小智核心前): 定时唤醒时阻塞等静默核查结论
// (活动 -> 返回继续正常开机; 全静默 -> 仪表任务已再睡, 不返回;
// 超时兜底 -> 转正常开机防黑屏失联)。非定时唤醒立即返回。
void deepSleepWaitSilentCheck();
// 进 deep sleep (不返回): 关外设 (GPS 待机/LCD 睡眠/RGB 灭/
// 功放禁用/背光关/停 TWAI), 配 ext1+定时唤醒。
// timerSec=0 用默认 30 分钟。调用前由 main 存 NVS (页/累计)。
void deepSleepEnter(uint32_t timerSec);
void deepSleepPrintStat();      // SLEEPSTAT

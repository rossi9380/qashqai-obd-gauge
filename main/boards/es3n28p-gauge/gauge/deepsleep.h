// Copyright (c) 2026 抖音搜索啊赛 (Douyin search Asai) / rossi9380 - Qashqai OBD Gauge (see NOTICE / LICENSE)
// ============================================================
// fix23 深度休眠 (用户 2026-12-13 选深度休眠): OBD 常电拔钥匙屏常亮
// 耗电约 120-200mA (12V 侧), 熄火后进 deep sleep, 按钮/CAN/定时唤醒,
// 醒后整机重启走正常启动自检。本头文件是纯判定逻辑 (主机可测,
// test_fix23.cc 真编译); esp_sleep 调用在 deepsleep.cpp。
//
// 唤醒源: IO3 换页按钮 (INPUT_PULLUP, 按下低) + IO21 CAN RX
// (SN65HVD230 空闲隐性高, 帧显性位低) 均为 RTC 脚 (S3 RTC GPIO
// 0-21), ext1 ANY_LOW 一并覆盖: 按按钮、开门/通电 CAN 广播帧都醒。
// 定时 30 分钟醒查: 无 CAN/转速活动 45 秒内再睡 (防 CAN 唤醒失效
// 时永久睡死, 也周期核电压/活动)。
//
// 防误睡/防台架失联:
// - carSeen 门控: 本次上电周期内见过 CAN 帧/ECU 才允许自动睡。
//   台架 USB 供电从未见车 -> 永不自动睡, 烧录/串口不失联。
//   carSeen 存 RTC 内存跨 deep sleep 保留, 断电 (拔下上台架) 清除。
// - 行驶/转速>50/车速>1/充电电压>13.5V/监听模式/自检/结束页
//   显示中一律不睡; 按钮或串口命令活动推迟。
// - 串口 SLEEP [秒] 强制睡 (台架验证用), NOSLEEP 本次开机禁用,
//   SLEEPSTAT 看计数/唤醒原因。
// ============================================================
#pragma once
#include <cstdint>

namespace deepsleep {

// 熄火边沿 (fix21 结束页触发) 后延时 5 分钟才睡 (用户担心行车灭屏:
// 多条件同时成立且持续 5 分钟, 任何一条件恢复即取消/推迟)。
static constexpr uint32_t kSleepAfterOffMs = 5UL * 60 * 1000;
// 睡前 CAN 静默要求: 模块熄火后还会广播一阵, 静默 20 秒再睡,
// 避免刚睡就被残余广播帧唤醒 (唤醒后走 park 路径 5 分钟再睡, 不丢)。
static constexpr uint32_t kCanQuietMs = 60000;  // CAN 活跃 (60秒内有帧) 绝不睡
// 注: 无强制上限。CAN 一直活跃就一直不睡 (宁可耗电不误睡);
// 车上模块正常会休眠静默, 异常常发时靠用户拔电/串口 NOSLEEP。
// park 路径 (CAN/按钮唤醒后无人打火, 或通电未启动): 活动静默
// 5 分钟再睡。给开门拿东西/看仪表留足窗口, 也给台架烧录留窗口。
static constexpr uint32_t kParkQuietMs = 5UL * 60 * 1000;
// 定时唤醒核查窗: 醒后 45 秒无 CAN 帧/转速即再睡 (不跑满 park 5 分钟,
// 压低周期唤醒的平均电流; 45 秒足够 OBD 轮询/CAN 广播露头)。
static constexpr uint32_t kTimerWakeCheckMs = 45000;
// 定时唤醒周期 30 分钟。
static constexpr uint32_t kTimerWakeSec = 30UL * 60;
// 充电电压门槛: >13.0V 绝不睡 (用户硬门禁; 运行约14.2V/熄火约12.6V,
// 电压无效/陈旧不作门控证据, 但转速/车速/CAN 三门仍在)。
static constexpr float kChargeVoltMinV = 13.0f;

enum class SleepReason : uint8_t {
  NONE = 0,
  OFF_EDGE,    // 熄火边沿后延时到
  TIMER_WAKE,  // 定时唤醒核查无活动再睡
  PARK,        // 唤醒/通电后静默 5 分钟
};

struct SleepInputs {
  uint32_t nowMs = 0;
  uint32_t bootMs = 0;          // 本次开机时刻 (millis 基准)
  bool carSeen = false;         // 本上电周期见过 CAN 帧/ECU (RTC 保留)
  bool inhibited = false;       // NOSLEEP 串口禁用 (本次开机)
  bool engineOn = false;
  bool rpmValid = false;
  float rpm = 0;
  bool speedValid = false;
  float speed = 0;
  bool voltValid = false;       // 电压 PID 新鲜有效
  float voltage = 0;
  bool listening = false;       // CAN 监听模式
  bool selfTest = false;
  bool farewellActive = false;  // 结束页显示中
  uint32_t engOffEdgeMs = 0;    // 本次开机熄火边沿时刻, 0=未熄火
  uint32_t lastCanMs = 0;       // 最近 CAN 帧时刻, 0=本次开机未见
  uint32_t lastActivityMs = 0;  // 最近按钮/串口命令活动, 0=无
  bool timerWake = false;       // 本次开机由定时器唤醒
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

  const uint32_t bootAge = in.nowMs - in.bootMs;
  // CAN 静默时长: 本次开机未见帧时以开机时刻起算 (静默=bootAge)。
  const uint32_t canQuiet =
      in.lastCanMs ? (in.nowMs - in.lastCanMs) : bootAge;
  const uint32_t actQuiet =
      in.lastActivityMs ? (in.nowMs - in.lastActivityMs) : bootAge;

  // 路径 A: 熄火边沿后持续 5 分钟 + CAN 静默 60 秒 + 按钮/串口
  // 静默 5 分钟, 多条件同时成立才睡; 任一恢复 (转速/车速/电压/
  // CAN/活动) 即被硬门控或静默计时挡住, 无强制上限。
  if (in.engOffEdgeMs != 0) {
    const uint32_t offAge = in.nowMs - in.engOffEdgeMs;
    if (offAge >= kSleepAfterOffMs && actQuiet >= kSleepAfterOffMs &&
        canQuiet >= kCanQuietMs)
      return SleepReason::OFF_EDGE;
    return SleepReason::NONE;  // 熄火路径未到点不走 park (避免提前)
  }

  // 路径 B: 定时唤醒核查。醒后 45 秒内见过 CAN 帧 (lastCanMs 在
  // 开机后) 或有活动 -> 不走快速再睡, 交 park 路径; 全静默 -> 再睡。
  if (in.timerWake && bootAge >= kTimerWakeCheckMs &&
      in.lastCanMs == 0 && in.lastActivityMs == 0)
    return SleepReason::TIMER_WAKE;

  // 路径 C: park。CAN/按钮唤醒后或通电未启动, 静默 5 分钟再睡。
  // bootAge 下限同 5 分钟: 刚开机 (含 CAN 唤醒) 不立即睡。
  if (bootAge >= kParkQuietMs && canQuiet >= kParkQuietMs &&
      actQuiet >= kParkQuietMs)
    return SleepReason::PARK;

  return SleepReason::NONE;
}

}  // namespace deepsleep

// ---- deepsleep.cpp (ESP 侧, 主机测试不链接) ----
void deepSleepInit();           // 读唤醒原因/RTC 计数, 打印; setup 调一次
void deepSleepMarkCarSeen();    // 见 CAN 帧/ECU 时调 (幂等)
bool deepSleepCarSeen();
bool deepSleepTimerWake();      // 本次开机是否定时唤醒
void deepSleepSetInhibited(bool v);
bool deepSleepInhibited();
// 进 deep sleep (不返回): 关背光、停 TWAI、配 ext1+定时唤醒。
// timerSec=0 用默认 30 分钟。调用前由 main 存 NVS (页/累计)。
void deepSleepEnter(uint32_t timerSec);
void deepSleepPrintStat();      // SLEEPSTAT

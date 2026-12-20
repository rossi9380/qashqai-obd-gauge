// Copyright (c) 2026 抖音搜索啊赛 (Douyin search Asai) / rossi9380 - Qashqai OBD Gauge (see NOTICE / LICENSE)
// ============================================================
// 仪表 ↔ 小智 桥实现（二期）
// 线程归属：Tick/WakeXiaozhi 由仪表任务调；MCP 工具由小智主任务调。
// 语音播报（Speak）经 Application::Schedule 走主任务，不直接碰音频。
// ============================================================
#include "gauge_bridge.h"

#include <cmath>
#include <cstdio>
#include <cstring>

#include <LittleFS.h>

#include "application.h"
#include "audio.h"
#include "board.h"
#include "data.h"
#include "drive_ext.h"  // B 组新建：驾驶扩展（DriveExt_Readout/Tick/RegisterMcpTools）
#include "dtc_table.h"
#include "gauge_wallpaper.h"
#include "mcp_server.h"
#include "obd.h"  // fix17: obdLastRpmOkMs/obdLastSpeedOkMs (OTA 门禁新鲜度)
#include "ota_gauge.h"  // C 组新建：OTA 工具（OtaGauge_RegisterMcpTools）
#include "ui.h"
#include "wifi_board.h"

#include <esp_log.h>

static const char* TAG = "gauge_bridge";

// 报警阈值（草案 v1.0）
static const float kAlarmCoolantC = 110.0f;   // 水温 ≥110℃
static const float kAlarmVoltLow = 12.2f;     // 电压 <12.2V
static const float kAlarmVoltHigh = 15.5f;    // 电压 >15.5V
static const uint32_t kAlarmCooldownMs = 5 * 60 * 1000;  // 同一报警 5 分钟内不重复念
static const uint32_t kIdleReturnMs = 20 * 1000;         // 小智页空闲 20 秒自动回落
static const int kMemoMaxLines = 20;                     // 备忘上限 20 条
static const char* kMemoPath = "/memos.txt";

GaugeBridge& GaugeBridge::GetInstance() {
  static GaugeBridge instance;
  return instance;
}

// ---------------- 仪表任务侧 ----------------

void GaugeBridge::Tick() {
  UpdateSnapshot();
  CheckAlarms();
  CheckEngineOff();
  CheckIdleReturn();
  ProcessSpeakQueue();  // fix17: 排队播报回 Idle 后逐条发
  DriveExt_Tick();  // B 组接线口：驾驶扩展每 200ms 更新（电瓶/评分/0-100 计时）
}

void GaugeBridge::UpdateSnapshot() {
  GaugeSnapshot s;
  s.linked = g_vd.linked;
  s.engineOn = g_vd.engineOn;
  // fix17: 样本年龄 (OTA 门禁新鲜度)。从未读到记 0xFFFFFFFF。
  {
    uint32_t now = millis();
    auto age = [now](uint32_t t) -> uint32_t {
      return t == 0 ? 0xFFFFFFFFu : (uint32_t)(now - t);
    };
    s.everLinked = g_vd.everLinked;
    s.rpmAgeMs = age(obdLastRpmOkMs());
    s.speedAgeMs = age(obdLastSpeedOkMs());
    s.gpsAgeMs = age(g_vd.gpsLastMs);
  }
  s.speedKmh = g_vd.speed;
  s.rpm = g_vd.rpm;
  s.coolantC = g_vd.coolant;
  s.batteryV = g_vd.voltage;
  s.instFuel = g_vd.instFuel;
  s.avgFuel = g_vd.avgFuel;
  s.tripKm = g_vd.tripKm;
  s.tripSec = g_vd.tripSec;
  s.odoKm = g_persist.odoKm;  // 累计里程在 g_persist（PersistData），不在 g_vd
  s.maxCoolantC = g_vd.tripMaxCoolant;
  s.maxRpm = g_vd.tripMaxRpm;
  s.maxSpeedKmh = g_vd.tripMaxSpeed;
  s.dtcCount = g_vd.dtcCount;
  s.dtcReadOk = g_vd.dtcReadOk && !g_vd.dtcIncomplete;
  s.milState = !obdPidValid(P_MIL) ? -1 : (obdMilOn() ? 1 : 0);  // fix22
  for (int i = 0; i < 6; i++) {
    memcpy(s.dtcCodes[i], g_vd.dtcCodes[i], 6);
  }
  s.hasGps = g_vd.gpsFix;
  s.gpsSpeedKmh = g_vd.gpsSpeed;
  s.cabinTempC = g_vd.cabinTemp;
  s.hasCabinTemp = g_vd.cabinValid;
  s.page = g_page;
  { // fix24 全量屏幕数据
    uint32_t now = millis();
    for (int i=0;i<PID_N;i++)
      if (obdPidValid((PidIdx)i) && obdPidLastOkMs((PidIdx)i)!=0 &&
          (uint32_t)(now-obdPidLastOkMs((PidIdx)i))<10000) s.pidValidMask |= (1u<<i);
    s.loadPct=g_vd.load; s.throttlePct=g_vd.throttle; s.intakeTempC=g_vd.intakeTemp;
    s.mafGs=g_vd.maf; s.runtimeS=g_vd.runtimeS; s.timingDeg=g_vd.timing;
    s.pedalPct=g_vd.pedal; s.stftPct=g_vd.stft; s.ltftPct=g_vd.ltft;
    s.o2b2V=g_vd.o2b2; s.thrCmdPct=g_vd.thrCmd;
    s.gearFresh = g_bc.heard41F && (uint32_t)(now-g_bc.t41F)<2000;
    s.gear = s.gearFresh ? g_bc.gear : -1;
    s.doorsFresh = g_bc.heard454 && (uint32_t)(now-g_bc.t454)<2000;
    for(int i=0;i<4;i++) s.doorOpen[i]=g_bc.doorOpen[i];
    s.bootOpen=g_bc.bootOpen; s.brakePedal=g_bc.brakePedal;
    s.lightsFresh = g_bc.heard453 && (uint32_t)(now-g_bc.t453)<2000;
    s.blinkerL=g_bc.blinkerL; s.blinkerR=g_bc.blinkerR; s.headlight=g_bc.headlight;
    s.gpsSatsView=g_vd.gpsSatsInView; s.gpsSatsUsed=g_vd.gpsSats; s.gpsSnrMax=g_vd.gpsSnrMax;
    s.gpsLat=g_vd.gpsLat; s.gpsLon=g_vd.gpsLon; s.gpsAltM=g_vd.gpsAlt;
    s.gpsCourseDeg=g_vd.gpsCourse; s.gpsCourseValid=g_vd.gpsCourseValid && g_vd.gpsFix;
    s.clockSource=g_vd.clkSource; s.clockValid=g_vd.clkValid; s.clockCalibrated=g_vd.clkCalibrated;
    if (g_vd.clkValid) snprintf(s.clockText,sizeof s.clockText,"%04u-%02u-%02u %02u:%02u:%02u",
      g_vd.clkYear,g_vd.clkMon,g_vd.clkDay,g_vd.clkHour,g_vd.clkMin,g_vd.clkSec);
  }
  // B 组接线口：驾驶扩展读数填快照（DriveExt_Readout 按值返回，B 组保证
  // 跨任务可调；-1/false = 无数据，下游一律按无数据处理，不编数）
  DriveExtReadout drive = DriveExt_Readout();
  s.batteryHealth = drive.batteryHealth;
  s.batteryWarn = drive.batteryWarn;
  s.driveScore = drive.driveScore;
  s.accelBestMs = drive.accelBestMs;
  s.fuelLastTank = drive.fuelLastTank;

  std::lock_guard<std::mutex> lock(mutex_);
  snapshot_ = s;
}

void GaugeBridge::CheckAlarms() {
  if (!g_vd.linked) return;  // 未连 ECU：数据不可信，不报警
  uint32_t now = millis();
  // H5: 原判断 now - lastAlarmMs_ >= 5 分钟, 初值 0 使开机头 5 分钟所有报警被吞
  auto due = [&](int k) { return !alarmFired_[k] || now - lastAlarmMs_[k] >= kAlarmCooldownMs; };

  // 水温报警: PID 有效门控 (无数据/旧值不报, 2026-12-19 审计修)。
  bool coolantBad = g_vd.engineOn && obdPidValid(P_COOLANT) &&
                    g_vd.coolant >= kAlarmCoolantC;
  if (coolantBad && due(0)) {
    char buf[64];
    snprintf(buf, sizeof buf, "水温过高，%.0f 度，请注意", g_vd.coolant);
    FireAlarm(0, buf);
  }
  // 电压 <12.2V 或 >15.5V: H5 连续 3 秒越界才报 (起动瞬间电压会掉到约 10V);
  // PID 有效门控: 电压 PID 无应答时 g_vd.voltage=0/旧值, 不得误报低压。
  bool voltBad = obdPidValid(P_VOLT) &&
                 (g_vd.voltage < kAlarmVoltLow || g_vd.voltage > kAlarmVoltHigh);
  if (!voltBad) voltBadSinceMs_ = 0;
  else if (voltBadSinceMs_ == 0) voltBadSinceMs_ = now;
  if (voltBad && now - voltBadSinceMs_ >= 3000 && due(1)) {
    char buf[64];
    if (g_vd.voltage < kAlarmVoltLow)
      snprintf(buf, sizeof buf, "电压过低，%.1f 伏，请检查电瓶", g_vd.voltage);
    else
      snprintf(buf, sizeof buf, "电压过高，%.1f 伏，请检查发电机", g_vd.voltage);
    FireAlarm(1, buf);
  }
  // 新增故障码: H5 首次读成功只建基线, 开机前已有的码不算"新增"
  if (g_vd.dtcReadOk) {
    if (!dtcBaselineSet_) {
      dtcBaselineSet_ = true;
    } else if (g_vd.dtcCount > lastDtcCount_ && g_vd.dtcCount > 0 && due(2)) {
      char buf[96];
      const char* code = g_vd.dtcCodes[g_vd.dtcCount - 1];
      const DtcInfo* info = dtcLookup(code);
      if (info)
        snprintf(buf, sizeof buf, "新增故障码 %s，%s", code, info->desc);
      else
        snprintf(buf, sizeof buf, "新增故障码 %s，建议到店读取", code);
      FireAlarm(2, buf);
    }
    lastDtcCount_ = g_vd.dtcCount;
  }
}

void GaugeBridge::FireAlarm(int kind, const std::string& text) {
  lastAlarmMs_[kind] = millis();
  alarmFired_[kind] = true;  // H5
  ESP_LOGW(TAG, "Alarm %d: %s", kind, text.c_str());
  PostSubtitle(text.c_str(), 8000);
  // fix31: 自动事件不主动语音 (横幅/字幕/本地滴滴保留)
  // 安全类报警（0 水温 / 1 电压）另加本地提示音：云端 TTS 须联网，随身 WiFi
  // 没开时只剩字幕条；本地 2 声组经音频状态机播，不抢占小智语音通道。
  // kind 2（新增故障码）只是提示，不加本地音。
  // fix21: 横幅文案带真实数值随 2 声一起触发 (uiDrawBanners 顶部横幅,
  // 解除后保持 2 秒消失); 数值取触发当刻 g_vd 实测, 不编数。
  if (kind == 0 || kind == 1) {
    char banner[48];
    if (kind == 0)
      snprintf(banner, sizeof banner, "水温过高 %.0f°C", g_vd.coolant);
    else if (g_vd.voltage < kAlarmVoltLow)
      snprintf(banner, sizeof banner, "电压过低 %.1fV", g_vd.voltage);
    else
      snprintf(banner, sizeof banner, "电压过高 %.1fV", g_vd.voltage);
    audioSafetyBeep(banner);
  }
}

void GaugeBridge::CheckEngineOff() {
  bool on = g_vd.engineOn;
  if (wasEngineOn_ && !on) {
    // 熄火：行程总结（只对有意义的行程说）
    if (g_vd.tripKm >= 0.5f || g_vd.tripSec >= 120) {
      std::string summary = GetTripSummary();
      PostSubtitle(summary.c_str(), 10000);
      // fix31: 熄火不主动播报行程总结 (结束页照常)
    }
  }
  wasEngineOn_ = on;
}

void GaugeBridge::CheckIdleReturn() {
  // v17: 小智页现为短按循环内的正常仪表页 (第 11 页), 20 秒空闲回落只在
  // 长按唤醒进入时生效。短按/串口/语音切进本页不自动踢回。
  if (g_page != PAGE_XIAOZHI) { wakeEntry_ = false; return; }
  if (!wakeEntry_) return;
  // chatState_ 写侧在 mutex_ 下（SetChatState，小智主任务，GaugeDisplay 调）；
  // 此处必须经 GetChatState() 持锁读，直接读是跨任务数据竞争。Tick() 调用链
  // 上不持 mutex_（mutex_ 为私有，外部无法持有；UpdateSnapshot 的锁在返回
  // 前已释放），故此处取锁不会自死锁。
  if (GetChatState() != GaugeChatState::Idle) return;
  uint32_t now = millis();
  // 原子 CAS 置初值：避免 load-then-store 窗口内被 OnChatActivity 的新时间戳覆盖。
  uint32_t expected = 0;
  if (lastChatActivityMs_.compare_exchange_strong(expected, now)) return;
  if (now - lastChatActivityMs_.load() >= kIdleReturnMs) {
    // fix17 时序收紧: 退出前复核活动时间戳与聊天状态。判定与退出之间
    // 若有新活动 (OnChatActivity 写新时间戳) 或状态离开 Idle, 本轮不退,
    // 防刚开口就被踢回仪表页 (check-then-act 残余)。
    if (millis() - lastChatActivityMs_.load() < kIdleReturnMs) return;
    if (GetChatState() != GaugeChatState::Idle) return;
    ESP_LOGI(TAG, "Xiaozhi page idle 20s, return to gauge page");
    lastChatActivityMs_ = 0;
    uiExitXiaozhiPage();
  }
}

void GaugeBridge::WakeXiaozhi() {
  // 仪表任务调：切小智页（UI 归属仪表任务）+ 开始聆听（事件位，线程安全）
  // fix23 长按唤醒同反馈: 立即聆听覆盖层 + 滴一声 (pending 由
  // 仪表任务 loop 消费, 与唤醒词路径同口径, 不等状态机进 Listening)。
  wakeHeardUser_ = false;
  wakeFeedback_ = (uint8_t)WakeFeedback::Listening;
  wakeFeedbackSinceMs_ = millis();
  wakeFeedbackPending_ = true;
  wakeEntry_ = false;  // fix31: 按钮后台对话, 不切小智页, 当前仪表页保持
  userPageOverride_ = true;  // fix31: 对话期间不拉页 (语音切页命令仍可切)
  lastChatActivityMs_ = millis();
  Application::GetInstance().StartListening();
  ESP_LOGI(TAG, "WakeXiaozhi: background listening, page unchanged");
}

void GaugeBridge::EnterWifiConfigMode() {
  // 仪表任务调（串口 WIFICFG 命令）：用户主动要求配网。
  // WifiBoard::EnterWifiConfigMode 线程安全（内部建任务延迟 1 秒进配网）；
  // 配网语音提示受 P2 一次性锁约束（同一次运行只播报一次）。
  auto& board = Board::GetInstance();
  static_cast<WifiBoard*>(&board)->EnterWifiConfigMode();
  ESP_LOGI(TAG, "EnterWifiConfigMode requested via serial command");
}

void GaugeBridge::OnChatActivity() {
  lastChatActivityMs_ = millis();
}

// ---------------- 小智侧 ----------------

GaugeSnapshot GaugeBridge::GetSnapshot() {
  std::lock_guard<std::mutex> lock(mutex_);
  return snapshot_;
}

// 家里快照缓存（功能 7a）：netfetch 取到 hub 数据后回填；fix21 取不到
// 不回填、保留上次值（与 xiaozhiPageSetHome 同步），从未取到时
// homeSnapshotValid_=false。写侧 netfetch 任务，读侧 MCP 工具（主任务），
// mutex_ 保护。
void GaugeBridge::SetHomeSnapshot(const HomeSnapshot& h) {
  std::lock_guard<std::mutex> lock(mutex_);
  homeSnapshot_ = h;
  homeSnapshotValid_ = true;
}

bool GaugeBridge::GetHomeSnapshot(HomeSnapshot* out) {
  if (!out) return false;
  std::lock_guard<std::mutex> lock(mutex_);
  if (!homeSnapshotValid_) return false;
  *out = homeSnapshot_;
  return true;
}

GaugeChatState GaugeBridge::GetChatState() {
  std::lock_guard<std::mutex> lock(mutex_);
  return chatState_;
}

// v17 小智页：设备状态已连上服务器即在线。GetDeviceState() 读原子状态，
// 仪表任务调安全。Idle=已连上待命；Connecting/WifiConfiguring 等均为离线。
bool GaugeBridge::IsOnline() {
  auto s = Application::GetInstance().GetDeviceState();
  return s == kDeviceStateIdle || s == kDeviceStateListening ||
         s == kDeviceStateSpeaking || s == kDeviceStateNotifying ||
         s == kDeviceStateUpgrading || s == kDeviceStateAudioTesting;
}

std::string GaugeBridge::GetChatMessage() {
  std::lock_guard<std::mutex> lock(mutex_);
  return chatMessage_;
}

bool GaugeBridge::TakeWakeFeedbackPending() {
  return wakeFeedbackPending_.exchange(false);
}
WakeFeedback GaugeBridge::GetWakeFeedback(uint32_t* sinceMs) {
  if (sinceMs) *sinceMs = wakeFeedbackSinceMs_.load();
  WakeFeedback f = (WakeFeedback)wakeFeedback_.load();
  // 没听清显示 2.5 秒自动恢复 (读侧判定, 不依赖状态机再来事件)
  if (f == WakeFeedback::NoHear &&
      (uint32_t)(millis() - wakeFeedbackSinceMs_.load()) >= 2500) {
    wakeFeedback_ = (uint8_t)WakeFeedback::None;
    return WakeFeedback::None;
  }
  return f;
}
void GaugeBridge::NoteUserMessage() {
  wakeHeardUser_ = true;
  if ((WakeFeedback)wakeFeedback_.load() == WakeFeedback::Listening) {
    wakeFeedback_ = (uint8_t)WakeFeedback::Thinking;
    wakeFeedbackSinceMs_ = millis();
  }
  OnChatActivity();
}

void GaugeBridge::SetChatState(GaugeChatState s, const char* msg) {
  GaugeChatState prev;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    prev = chatState_;
  }
  // fix23 唤醒反馈状态迁移 (锁外 atomic, 不与 mutex_ 嵌套):
  if (s == GaugeChatState::Listening && prev != GaugeChatState::Listening) {
    // 唤醒词命中进聆听 (长按已提前置位时只刷新 pending 滴一声/切页,
    // heardUser 不清: 长按后状态机随后进 Listening 是同一次唤醒)
    if ((WakeFeedback)wakeFeedback_.load() != WakeFeedback::Listening) {
      wakeHeardUser_ = false;
      wakeFeedbackSinceMs_ = millis();
    }
    wakeFeedback_ = (uint8_t)WakeFeedback::Listening;
    // fix24: 只有真唤醒 (Idle->Listening) 才滴+切小智页; 回答后自动
    // 续轮聆听 (Speaking->Listening) 不拉页, 否则语音切页后又被拉回。
    if (prev == GaugeChatState::Idle) wakeFeedbackPending_ = true;
  } else if (s == GaugeChatState::Speaking) {
    wakeFeedback_ = (uint8_t)WakeFeedback::None;  // 开始回答, 覆盖层撤
  } else if (s == GaugeChatState::Idle) {
    userPageOverride_ = false;  // fix24: 对话结束, 下次唤醒恢复切小智页
    if (prev == GaugeChatState::Listening) {
    if (!wakeHeardUser_.load()) {
      wakeFeedback_ = (uint8_t)WakeFeedback::NoHear;  // 没说话/没识别
      wakeFeedbackSinceMs_ = millis();
    } else {
      wakeFeedback_ = (uint8_t)WakeFeedback::None;
    }
    }
  }
  std::lock_guard<std::mutex> lock(mutex_);
  chatState_ = s;
  if (msg) { chatMessage_ = msg; chatMessageMs_ = millis(); }
  // fix17 消息清除时序: 状态回 Idle (无 msg) 只清 2 秒前的旧消息。
  // 新消息刚写入就被上一轮的 Idle 状态清除, 会把刚到的回复抹掉;
  // 显式清除走 msg="" (ClearChatMessages), 不受此保护影响。
  if (s == GaugeChatState::Idle && !msg &&
      (int32_t)(millis() - chatMessageMs_) >= 2000) {
    chatMessage_.clear();
  }
  OnChatActivity();
}

void GaugeBridge::SwitchPage(uint8_t page) {
  if (page >= PAGE_COUNT) return;  // 12 页 (0-11), 简表 9 / 小智 10 / 诊断 11
  // 单槽最新请求优先（策略与理由见 gauge_bridge.h pendingPage_ 处注释）：
  // 覆盖即丢弃未取走的旧请求，不排队。
  // fix24: 语音切仪表页 = 用户要停留该页; 切小智页则解除。
  userPageOverride_ = (page != PAGE_XIAOZHI);
  pendingPage_.store(page);
}

// 语音换仪表（功能 1）：0-9 仪表页内循环，10 小智 / 11 诊断回 0（不进小智/诊断页）。
// 当前页读快照（Tick 每 200ms 刷新；pending 未取走时最多差一次切页，以最新
// 快照为准）。切页成功响一声：audioPageBeep() 经 Application::Schedule 走
// 主任务播 OGG_POPUP（gauge/audio.cpp:62-67），MCP 工具在主任务调、
// input.cpp 短按也在仪表任务调，两侧都安全，不用再包一层 Schedule。
// 不改 SwitchPage 的 pending 单槽语义。
uint8_t GaugeBridge::NextPage() {
  GaugeSnapshot s = GetSnapshot();
  uint8_t next =
      (s.page <= PAGE_SIMPLE) ? (uint8_t)((s.page + 1) % (PAGE_SIMPLE + 1)) : (uint8_t)PAGE_KING;
  SwitchPage(next);
  audioPageBeep();
  return next;
}

uint8_t GaugeBridge::TakePendingPage() {
  return pendingPage_.exchange(0xFF);
}

void GaugeBridge::SetChatMessageOnly(const char* msg) {
  std::lock_guard<std::mutex> lock(mutex_);
  if (msg) { chatMessage_ = msg; chatMessageMs_ = millis(); }
}

bool GaugeBridge::CanUpgradeFirmware() {
  GaugeSnapshot s = GetSnapshot();
  // OTA 门禁：仅熄火且车速 0 时允许。M3: 未连上 ECU 时 engineOn/speed 是默认值,
  // 不能当"已熄火静止", 改用 GPS 车速确认, 两者都没有就拒绝。
  // fix17 收紧: engineOn 在熄火候选期 (链路丢失后 10 秒确认窗) 提前变 false,
  // 单看它会在发动机可能仍运转时误判熄火。故:
  //  - 已连 ECU: 还须转速/车速样本新鲜 (<=5 秒) 且转速<=50、车速 0;
  //  - 未连 ECU: 须 GPS 定位新鲜 (NMEA <=5 秒) 且 GPS 车速 <1,
  //    且曾连过 ECU 时转速样本须已陈旧 >15 秒 (越过熄火确认窗)。
  if (s.linked) {
    return !s.engineOn && s.rpm <= 50 && s.speedKmh == 0 &&
           s.rpmAgeMs <= 5000 && s.speedAgeMs <= 5000;
  }
  if (!s.hasGps || s.gpsAgeMs > 5000 || s.gpsSpeedKmh >= 1.0f) return false;
  if (s.everLinked && s.rpmAgeMs <= 15000) return false;
  return true;
}

std::string GaugeBridge::GetTripSummary() {
  GaugeSnapshot s = GetSnapshot();
  char buf[256];
  uint32_t min = s.tripSec / 60;
  uint32_t sec = s.tripSec % 60;
  char fuelBuf[32];
  if (s.avgFuel > 0.01f)
    snprintf(fuelBuf, sizeof fuelBuf, "平均油耗 %.1f 升", s.avgFuel);
  else
    snprintf(fuelBuf, sizeof fuelBuf, "平均油耗 --");
  char coolantBuf[32];
  if (s.maxCoolantC > 0.01f)
    snprintf(coolantBuf, sizeof coolantBuf, "最高水温 %.0f 度", s.maxCoolantC);
  else
    snprintf(coolantBuf, sizeof coolantBuf, "最高水温 --");
  snprintf(buf, sizeof buf,
           "这趟开了 %.1f 公里，用时 %u 分 %u 秒，%s，%s，最高转速 %.0f，最高速度 %.0f",
           s.tripKm, (unsigned)min, (unsigned)sec, fuelBuf, coolantBuf, s.maxRpm,
           s.maxSpeedKmh);
  // B 组驾驶数据（快照字段，UpdateSnapshot 每 200ms 填）：有数据才拼，无数据
  // 不写那半句、不编数字。driveScore -1 = 无数据；accelBestMs <= 0 = 无数据。
  std::string out(buf);
  if (s.driveScore >= 0) {
    char tmp[32];
    snprintf(tmp, sizeof tmp, "，驾驶评分 %d 分", s.driveScore);
    out += tmp;
  }
  if (s.accelBestMs > 0) {
    char tmp[32];
    snprintf(tmp, sizeof tmp, "，最快 0-100 %.1f 秒", s.accelBestMs / 1000.0f);
    out += tmp;
  }
  return out;
}

bool GaugeBridge::AddMemo(const std::string& text) {
  if (text.empty() || text.size() > 200) return false;
  std::string clean = text;  // 换行会把一条备忘拆成多条
  for (auto& ch : clean) if (ch == '\n' || ch == '\r') ch = ' ';
  // 读出现有备忘（最多 20 条），追加后写回（超 20 条丢最旧）
  std::string lines[20];
  int count = 0;
  File f = LittleFS.open(kMemoPath, "r");
  if (f) {
    while (f.available() && count < kMemoMaxLines) {
      String line = f.readStringUntil('\n');
      line.trim();
      if (line.length() > 0) lines[count++] = line.c_str();
    }
    f.close();
  }
  // 时间戳（GPS 时间有效时加 "MM-DD HH:MM " 前缀）
  char entry[256];
  if (g_vd.clkValid) {
    snprintf(entry, sizeof entry, "%02u-%02u %02u:%02u %s", g_vd.clkMon, g_vd.clkDay,
             g_vd.clkHour, g_vd.clkMin, clean.c_str());
  } else {
    snprintf(entry, sizeof entry, "%s", clean.c_str());
  }
  if (count >= kMemoMaxLines) {
    // FIFO：丢最旧一条
    for (int i = 1; i < count; i++) lines[i - 1] = lines[i];
    count--;
  }
  lines[count++] = entry;

  File w = LittleFS.open(kMemoPath, "w");
  if (!w) return false;
  for (int i = 0; i < count; i++) {
    w.println(lines[i].c_str());
  }
  w.close();
  ESP_LOGI(TAG, "Memo added (%d total): %s", count, entry);
  return true;
}

std::string GaugeBridge::ListMemos() {
  std::string out;
  File f = LittleFS.open(kMemoPath, "r");
  if (!f) return out;
  int n = 0;
  while (f.available() && n < kMemoMaxLines) {
    String line = f.readStringUntil('\n');
    line.trim();
    if (line.length() == 0) continue;
    if (n > 0) out += "\n";
    out += std::to_string(n + 1);
    out += ". ";
    out += line.c_str();
    n++;
  }
  f.close();
  return out;
}

void GaugeBridge::PostSubtitle(const char* text, uint32_t ms) {
  if (!text) return;
  std::lock_guard<std::mutex> lock(mutex_);
  snprintf(subtitle_, sizeof subtitle_, "%s", text);
  subtitleUntilMs_ = millis() + ms;
}

bool GaugeBridge::GetSubtitle(char* out, size_t outLen) {
  if (!out || outLen == 0) return false;
  std::lock_guard<std::mutex> lock(mutex_);
  if (subtitle_[0] == '\0') return false;
  if (millis() >= subtitleUntilMs_) {
    subtitle_[0] = '\0';
    return false;
  }
  snprintf(out, outLen, "%s", subtitle_);
  return true;
}

void GaugeBridge::Speak(const char* text) {
  if (!text || !text[0]) return;
  // H4: WakeWordInvoke 在 Speaking 会 AbortSpeaking、在 Listening 会关音频通道 (application.cc:1284),
  // 会掐掉正在进行的对话且报警文本并未被念出。故仅在 Idle 时请求云端播报。
  // fix17: 非 Idle 不再丢弃, 入队等回 Idle 后由 ProcessSpeakQueue 逐条发
  // (不抢占对话); 字幕条由调用方 PostSubtitle 保证即时上屏。
  // 安全类报警 (水温/电压) 仍须另加本地提示音 (FireAlarm 已加 audioSafetyBeep)。
  {
    std::lock_guard<std::mutex> lock(mutex_);
    if (speakQueue_.size() >= 4) speakQueue_.pop_front();
    speakQueue_.emplace_back(text);
  }
  ProcessSpeakQueue();
}

void GaugeBridge::ProcessSpeakQueue() {
  // Tick (200ms) 与 Speak 调用时各跑一次。仅 Idle 派发, 一次一条;
  // 派发后 3 秒内不派下一条, 等设备状态离开 Idle 再回来, 防连发掐话。
  std::string msg;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    if (speakQueue_.empty()) return;
    uint32_t now = millis();
    if (speakDispatchMs_ != 0 && now - speakDispatchMs_ < 3000) return;
    msg = speakQueue_.front();
  }
  if (Application::GetInstance().GetDeviceState() != kDeviceStateIdle) return;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    if (speakQueue_.empty() || speakQueue_.front() != msg) return;
    speakQueue_.pop_front();
    speakDispatchMs_ = millis();
  }
  Application::GetInstance().Schedule([msg]() {
    auto& app = Application::GetInstance();
    app.Alert("提醒", msg.c_str(), "neutral");
    if (app.GetDeviceState() == kDeviceStateIdle) {
      app.WakeWordInvoke(msg);
    }
  });
}

// ---------------- MCP 工具 ----------------

void GaugeBridge::RegisterMcpTools() {
  auto& mcp = McpServer::GetInstance();

  // 车辆状态（JSON）
  mcp.AddTool("gauge.get_status", "读取逍客仪表全部屏幕数据：车速/转速/水温/电压/负荷/节气门/进气温度/MAF/运行时间/点火提前/油门踏板/燃油修正/氧传感器/档位/车门/转向灯/大灯/GPS卫星数信号定位经纬度航向海拔/车内温度/油耗/里程/故障码/当前页/时间及时间源。null=无数据或已过期, 不要编造",
              PropertyList(), [this](const PropertyList& props) -> ReturnValue {
                GaugeSnapshot s = GetSnapshot();
                cJSON* json = cJSON_CreateObject();
                cJSON_AddBoolToObject(json, "linked", s.linked);
                cJSON_AddBoolToObject(json, "engine_on", s.engineOn);
                // 单 PID 有效门控 (2026-12-19 审计修): linked 只证明有 PID 在
                // 应答, 单个 PID 无数据时其值是 0/旧值, 必须 null 不念。
                // pidValidMask = valid 且样本 <10 秒 (UpdateSnapshot 填)。
                auto addLive = [&](const char* k, int idx, float v) {
                  if (s.linked && (s.pidValidMask & (1u << idx)))
                    cJSON_AddNumberToObject(json, k, v);
                  else cJSON_AddNullToObject(json, k);
                };
                addLive("speed_kmh", P_SPEED, s.speedKmh);
                addLive("rpm", P_RPM, s.rpm);
                addLive("coolant_c", P_COOLANT, s.coolantC);
                addLive("battery_v", P_VOLT, s.batteryV);
                addLive("inst_fuel_l100km", P_MAF, s.instFuel);
                if (s.avgFuel > 0.01f) cJSON_AddNumberToObject(json, "avg_fuel_l100km", s.avgFuel);
                else cJSON_AddNullToObject(json, "avg_fuel_l100km");
                cJSON_AddNumberToObject(json, "trip_km", s.tripKm);
                cJSON_AddNumberToObject(json, "trip_sec", (double)s.tripSec);
                cJSON_AddNumberToObject(json, "odo_km", s.odoKm);
                // 本趟最高值无样本 (0) 与存码未读到: null, 不念 0 冒充实测。
                if (s.maxCoolantC > 0.01f) cJSON_AddNumberToObject(json, "max_coolant_c", s.maxCoolantC);
                else cJSON_AddNullToObject(json, "max_coolant_c");
                if (s.maxRpm > 0.01f) cJSON_AddNumberToObject(json, "max_rpm", s.maxRpm);
                else cJSON_AddNullToObject(json, "max_rpm");
                if (s.maxSpeedKmh > 0.01f) cJSON_AddNumberToObject(json, "max_speed_kmh", s.maxSpeedKmh);
                else cJSON_AddNullToObject(json, "max_speed_kmh");
                if (s.dtcReadOk) cJSON_AddNumberToObject(json, "dtc_count", s.dtcCount);
                else cJSON_AddNullToObject(json, "dtc_count");
                cJSON_AddBoolToObject(json, "dtc_read_ok", s.dtcReadOk);
                // fix22: 存码口径。mil_on null=未知; 存码+灯未亮=历史残留, 非当前故障。
                if (s.milState < 0) cJSON_AddNullToObject(json, "mil_on");
                else cJSON_AddBoolToObject(json, "mil_on", s.milState == 1);
                cJSON_AddStringToObject(json, "dtc_note",
                    !s.dtcReadOk ? "存码未读到" :
                    s.dtcCount == 0 ? "无存码" :
                    s.milState == 1 ? "故障灯已亮, 当前故障" :
                    s.milState == 0 ? "存码, 故障灯未亮, 多为历史残留" :
                                      "存码, 故障灯状态未知");
                cJSON* codes = cJSON_AddArrayToObject(json, "dtc_codes");
                for (int i = 0; i < s.dtcCount && i < 6; i++) {
                  cJSON_AddItemToArray(codes, cJSON_CreateString(s.dtcCodes[i]));
                }
                cJSON_AddBoolToObject(json, "has_gps", s.hasGps);
                if (s.hasGps) cJSON_AddNumberToObject(json, "gps_speed_kmh", s.gpsSpeedKmh);
                else cJSON_AddNullToObject(json, "gps_speed_kmh");
                if (s.hasCabinTemp) cJSON_AddNumberToObject(json, "cabin_temp_c", s.cabinTempC);
                else cJSON_AddNullToObject(json, "cabin_temp_c");
                cJSON_AddBoolToObject(json, "has_cabin_temp", s.hasCabinTemp);
                cJSON_AddNumberToObject(json, "page", s.page);
                // B 组驾驶扩展（-1 = 无数据，调用方按无数据处理，不编数）
                cJSON_AddNumberToObject(json, "battery_health", s.batteryHealth);
                cJSON_AddBoolToObject(json, "battery_warn", s.batteryWarn);
                cJSON_AddNumberToObject(json, "drive_score", s.driveScore);
                cJSON_AddNumberToObject(json, "accel_best_ms", s.accelBestMs);
                cJSON_AddNumberToObject(json, "fuel_last_tank_l100km", s.fuelLastTank);
                // fix24 全量字段: PID 有效+新鲜才给数, 否则 null
                auto addPid=[&](const char*k,int idx,float v){
                  if (s.linked && (s.pidValidMask&(1u<<idx))) cJSON_AddNumberToObject(json,k,v);
                  else cJSON_AddNullToObject(json,k); };
                addPid("load_pct",P_LOAD,s.loadPct);
                addPid("throttle_pct",P_THROTTLE,s.throttlePct);
                addPid("intake_temp_c",P_INTAKE_T,s.intakeTempC);
                addPid("maf_g_s",P_MAF,s.mafGs);
                addPid("runtime_s",P_RUNTIME,s.runtimeS);
                addPid("timing_deg",P_TIMING,s.timingDeg);
                addPid("pedal_pct",P_PEDAL,s.pedalPct);
                addPid("stft_pct",P_STFT,s.stftPct);
                addPid("ltft_pct",P_LTFT,s.ltftPct);
                addPid("o2_b2_v",P_O2B2,s.o2b2V);
                addPid("throttle_cmd_pct",P_THR_CMD,s.thrCmdPct);
                if (s.gearFresh && s.gear>0) {
                  const char* g = s.gear==1?"P":s.gear==2?"R":s.gear==3?"N":s.gear==4?"D":"L";
                  cJSON_AddStringToObject(json,"gear",g);
                } else cJSON_AddNullToObject(json,"gear");
                auto addBoolFresh=[&](const char*k,bool fresh,bool v){
                  if(fresh) cJSON_AddBoolToObject(json,k,v); else cJSON_AddNullToObject(json,k); };
                addBoolFresh("door_fl_open",s.doorsFresh,s.doorOpen[0]);
                addBoolFresh("door_fr_open",s.doorsFresh,s.doorOpen[1]);
                addBoolFresh("door_rl_open",s.doorsFresh,s.doorOpen[2]);
                addBoolFresh("door_rr_open",s.doorsFresh,s.doorOpen[3]);
                addBoolFresh("boot_open",s.doorsFresh,s.bootOpen);
                addBoolFresh("brake_pedal",s.doorsFresh,s.brakePedal);
                addBoolFresh("blinker_left",s.lightsFresh,s.blinkerL);
                addBoolFresh("blinker_right",s.lightsFresh,s.blinkerR);
                addBoolFresh("headlight",s.lightsFresh,s.headlight);
                // GPS 无新鲜 NMEA (gpsAgeMs>10s/从未) 时卫星数是 0/旧值, 给 null。
                if (s.gpsAgeMs <= 10000) {
                  cJSON_AddNumberToObject(json,"gps_sats_in_view",s.gpsSatsView);
                  cJSON_AddNumberToObject(json,"gps_sats_used",s.gpsSatsUsed);
                  cJSON_AddNumberToObject(json,"gps_snr_max",s.gpsSnrMax);
                } else {
                  cJSON_AddNullToObject(json,"gps_sats_in_view");
                  cJSON_AddNullToObject(json,"gps_sats_used");
                  cJSON_AddNullToObject(json,"gps_snr_max");
                }
                if (s.hasGps) {
                  cJSON_AddNumberToObject(json,"gps_lat",s.gpsLat);
                  cJSON_AddNumberToObject(json,"gps_lon",s.gpsLon);
                  cJSON_AddNumberToObject(json,"gps_alt_m",s.gpsAltM);
                } else {
                  cJSON_AddNullToObject(json,"gps_lat");
                  cJSON_AddNullToObject(json,"gps_lon");
                  cJSON_AddNullToObject(json,"gps_alt_m");
                }
                if (s.gpsCourseValid) cJSON_AddNumberToObject(json,"gps_course_deg",s.gpsCourseDeg);
                else cJSON_AddNullToObject(json,"gps_course_deg");
                static const char* kPageNames[]={"公路之王","机车风","弧形","弧形新页","转速页","健康","GPS","GT3","Retro","简表","小智","系统诊断"};
                cJSON_AddStringToObject(json,"page_name", s.page<12?kPageNames[s.page]:"未知");
                if (s.clockValid) cJSON_AddStringToObject(json,"clock_beijing",s.clockText);
                else cJSON_AddNullToObject(json,"clock_beijing");
                cJSON_AddStringToObject(json,"clock_source",
                  s.clockSource==1?"GPS":s.clockSource==2?"网络":"无");
                cJSON_AddBoolToObject(json,"clock_calibrated",s.clockCalibrated);
                return json;
              });

  // 语音查数据：读一个字段，返回格式化字符串（读不到返回 "--"）
  mcp.AddTool("gauge.read_data", "读取一个车辆数据字段并返回中文读数；field 可选 speed/rpm/coolant/voltage/load/throttle/intake_temp/maf/runtime/timing/pedal/stft/ltft/gear/gps_sats/gps_snr/cabin_temp/inst_fuel/avg_fuel/trip_km/trip_time/odo/dtc_count；读不到返回 --",
              PropertyList({
                  Property("field", kPropertyTypeString),
              }),
              [this](const PropertyList& props) -> ReturnValue {
                std::string field = props["field"].value<std::string>();
                GaugeSnapshot s = GetSnapshot();
                char buf[64];
                // 单 PID 有效门控: 该 PID 无数据/过期回 --, 不念 0/旧值。
                auto pidOk = [&](int idx) {
                  return s.linked && (s.pidValidMask & (1u << idx)) != 0;
                };
                if (field == "speed") {
                  if (!pidOk(P_SPEED)) return std::string("--");
                  snprintf(buf, sizeof buf, "车速 %.0f 公里每小时", s.speedKmh);
                } else if (field == "rpm") {
                  if (!pidOk(P_RPM)) return std::string("--");
                  snprintf(buf, sizeof buf, "转速 %.0f 转", s.rpm);
                } else if (field == "coolant") {
                  if (!pidOk(P_COOLANT)) return std::string("--");
                  snprintf(buf, sizeof buf, "水温 %.0f 度", s.coolantC);
                } else if (field == "voltage") {
                  if (!pidOk(P_VOLT)) return std::string("--");
                  snprintf(buf, sizeof buf, "电压 %.1f 伏", s.batteryV);
                } else if (field == "inst_fuel") {
                  if (!s.linked || s.instFuel <= 0.01f) return std::string("--");
                  snprintf(buf, sizeof buf, "瞬时油耗约 %.1f 升每百公里，估算值", s.instFuel);
                } else if (field == "avg_fuel") {
                  if (!s.linked || s.avgFuel <= 0.01f) return std::string("--");
                  snprintf(buf, sizeof buf, "平均油耗约 %.1f 升每百公里，估算值", s.avgFuel);
                } else if (field == "trip_km") {
                  snprintf(buf, sizeof buf, "本趟 %.1f 公里", s.tripKm);
                } else if (field == "trip_time") {
                  snprintf(buf, sizeof buf, "本趟 %u 分 %u 秒", (unsigned)(s.tripSec / 60),
                           (unsigned)(s.tripSec % 60));
                } else if (field == "odo") {
                  snprintf(buf, sizeof buf, "累计里程 %.1f 公里", s.odoKm);
                } else if (field == "max_coolant") {
                  if (s.maxCoolantC <= 0.01f) return std::string("--");
                  snprintf(buf, sizeof buf, "本趟最高水温 %.0f 度", s.maxCoolantC);
                } else if (field == "max_rpm") {
                  if (s.maxRpm <= 0.01f) return std::string("--");
                  snprintf(buf, sizeof buf, "本趟最高转速 %.0f 转", s.maxRpm);
                } else if (field == "max_speed") {
                  if (s.maxSpeedKmh <= 0.01f) return std::string("--");
                  snprintf(buf, sizeof buf, "本趟最高速度 %.0f 公里每小时", s.maxSpeedKmh);
                } else if (field == "dtc_count") {
                  // fix22 存码措辞: 灯未亮不报成当前故障
                  if (!s.dtcReadOk) return std::string("存码未读到");
                  if (s.dtcCount == 0) return std::string("无存码，故障灯未亮");
                  if (s.milState == 1)
                    snprintf(buf, sizeof buf, "故障灯已亮，存码 %d 个", (int)s.dtcCount);
                  else if (s.milState == 0)
                    snprintf(buf, sizeof buf, "存码 %d 个，故障灯未亮，多为历史残留", (int)s.dtcCount);
                  else
                    snprintf(buf, sizeof buf, "存码 %d 个，故障灯状态未知", (int)s.dtcCount);
                } else if (field=="load"||field=="throttle"||field=="intake_temp"||field=="maf"||
                           field=="runtime"||field=="timing"||field=="pedal"||field=="stft"||field=="ltft") {
                  int idx = field=="load"?P_LOAD:field=="throttle"?P_THROTTLE:field=="intake_temp"?P_INTAKE_T:
                    field=="maf"?P_MAF:field=="runtime"?P_RUNTIME:field=="timing"?P_TIMING:
                    field=="pedal"?P_PEDAL:field=="stft"?P_STFT:P_LTFT;
                  if (!s.linked || !(s.pidValidMask&(1u<<idx))) return std::string("--");
                  float v = field=="load"?s.loadPct:field=="throttle"?s.throttlePct:field=="intake_temp"?s.intakeTempC:
                    field=="maf"?s.mafGs:field=="runtime"?s.runtimeS:field=="timing"?s.timingDeg:
                    field=="pedal"?s.pedalPct:field=="stft"?s.stftPct:s.ltftPct;
                  const char* nm = field=="load"?"负荷":field=="throttle"?"节气门":field=="intake_temp"?"进气温度":
                    field=="maf"?"进气流量":field=="runtime"?"运行时间":field=="timing"?"点火提前角":
                    field=="pedal"?"油门踏板":field=="stft"?"短期燃油修正":"长期燃油修正";
                  const char* un = field=="intake_temp"?"度":field=="maf"?"克每秒":field=="runtime"?"秒":field=="timing"?"度":"%";
                  snprintf(buf,sizeof buf,"%s %.1f %s",nm,v,un);
                } else if (field=="gear") {
                  if (!s.gearFresh||s.gear<=0) return std::string("--");
                  snprintf(buf,sizeof buf,"档位 %s",s.gear==1?"P":s.gear==2?"R":s.gear==3?"N":"D");
                } else if (field=="gps_sats") {
                  if (s.gpsAgeMs > 10000) return std::string("--");
                  snprintf(buf,sizeof buf,"GPS可见卫星 %d 颗, 定位用星 %d 颗, %s",
                    s.gpsSatsView,s.gpsSatsUsed,s.hasGps?"已定位":"未定位");
                } else if (field=="gps_snr") {
                  if (s.gpsAgeMs > 10000) return std::string("--");
                  snprintf(buf,sizeof buf,"GPS最强信号 %d",s.gpsSnrMax);
                } else if (field == "cabin_temp") {
                  if (!s.hasCabinTemp) return std::string("--");
                  snprintf(buf, sizeof buf, "车内温度 %.1f 度", s.cabinTempC);
                } else {
                  return std::string("未知字段");
                }
                return std::string(buf);
              });

  // 语音换仪表：切页（12 页：0-8 仪表页；9=简表页；10=小智页，等于唤醒；11=系统诊断页；fix10 删 HUD 主页）
  mcp.AddTool("gauge.switch_page", "切换仪表页：0 公路之王/1 机车风/2 弧形/3 弧形新页/4 转速页/5 健康/6 GPS/7 GT3/8 Retro/9 简表/10 小智/11 系统诊断",
              PropertyList({
                  Property("page", kPropertyTypeInteger, 0, 11),
              }),
              [this](const PropertyList& props) -> ToolResult {
                int page = props["page"].value<int>();
                if (page < 0 || page >= (int)PAGE_COUNT) {
                  return std::unexpected(std::string("页码超出范围 0-11"));
                }
                SwitchPage((uint8_t)page);
                audioPageBeep();  // 语音切页都响一声（与短按切页同款单声）
                return true;
              });

  // 语音换仪表（功能 1）：换下一个仪表页，0-9 循环；当前在小智页/诊断页时回 0。
  // 不进小智页（10）和诊断页（11）。返回切到的目标页码。
  mcp.AddTool("gauge.next_page", "换下一个仪表页：0-9 循环，小智页/诊断页回 0；成功响一声；返回目标页码",
              PropertyList(), [this](const PropertyList& props) -> ToolResult {
                return (int)NextPage();
              });

  // 家里状态（功能 7a，只读）：灯光开/关数、客厅温度、服务器/服务状态。
  // 数据源是 netfetch 已取到的服务公开只读接口（自家服务接口，
  // 免鉴权、无令牌）经 SetHomeSnapshot 回填的缓存；未同步到返回 available=false。
  mcp.AddTool("gauge.home_status", "读家里状态（只读）：灯光开/关数、客厅温度、服务器/服务状态；未同步到返回未就绪",
              PropertyList(), [this](const PropertyList& props) -> ReturnValue {
                HomeSnapshot h;
                cJSON* json = cJSON_CreateObject();
                if (!GetHomeSnapshot(&h)) {
                  cJSON_AddBoolToObject(json, "available", false);
                  cJSON_AddItemToObject(json, "message",
                                        cJSON_CreateString("家里状态尚未同步到，等联网取数后重试"));
                  return json;
                }
                cJSON_AddBoolToObject(json, "available", true);
                cJSON_AddBoolToObject(json, "online", h.online);
                cJSON_AddNumberToObject(json, "lights_on", h.lightsOn);
                cJSON_AddNumberToObject(json, "lights_off", h.lightsOff);
                if (h.hasLivingTemp)
                  cJSON_AddNumberToObject(json, "living_temp_c", h.livingTempC);
                else
                  cJSON_AddItemToObject(json, "living_temp_c", cJSON_CreateString("--"));
                cJSON_AddBoolToObject(json, "server_ok", h.serverOk);
                cJSON_AddBoolToObject(json, "has_server", h.hasServer);
                cJSON_AddNumberToObject(json, "hub_ok", h.hubOk);
                cJSON_AddNumberToObject(json, "hub_total", h.hubTotal);
                cJSON_AddBoolToObject(json, "has_hub", h.hasHub);
                return json;
              });

  // 故障码讲解：查中文对照表（含义 + 严重程度 + 能否继续行驶）
  mcp.AddTool("gauge.explain_dtc", "讲解故障码：含义、严重程度、能否继续行驶；不给码则讲当前全部故障码",
              PropertyList({
                  Property("code", kPropertyTypeString, std::string("")),
              }),
              [this](const PropertyList& props) -> ReturnValue {
                std::string code = props["code"].value<std::string>();
                GaugeSnapshot s = GetSnapshot();
                std::string out;
                auto explainOne = [](const char* c) -> std::string {
                  const DtcInfo* info = dtcLookup(c);
                  if (!info) {
                    char buf[96];
                    snprintf(buf, sizeof buf, "%s：未知故障码，建议到店读取", c);
                    return std::string(buf);
                  }
                  char buf[256];
                  snprintf(buf, sizeof buf, "%s：%s，严重程度%s，%s", info->code, info->desc,
                           dtcSeverityName(info->severity), info->advice);
                  return std::string(buf);
                };
                if (!code.empty()) {
                  out = explainOne(code.c_str());
                } else {
                  if (!s.dtcReadOk) {
                    out = "存码未读到，无法确认";
                  } else if (s.dtcCount == 0) {
                    out = "无存码，故障灯未亮";
                  } else {
                    // fix22: 先报灯态, 再逐个讲码
                    out = s.milState == 1 ? "故障灯已亮，存码如下：" :
                          s.milState == 0 ? "存码，故障灯未亮，多为历史残留：" :
                                            "存码，故障灯状态未知：";
                    for (int i = 0; i < s.dtcCount && i < 6; i++) {
                      if (i > 0) out += "；";
                      out += explainOne(s.dtcCodes[i]);
                    }
                  }
                }
                return out;
              });

  // 行程总结
  mcp.AddTool("gauge.trip_summary", "行程总结：里程/时长/平均油耗/最高水温/最高转速/最高速度",
              PropertyList(), [this](const PropertyList& props) -> ReturnValue {
                return GetTripSummary();
              });

  // 语音记事
  mcp.AddTool("gauge.add_memo", "记一条备忘（停车位置/加油里程/待办），存车上，最多 20 条",
              PropertyList({
                  Property("text", kPropertyTypeString),
              }),
              [this](const PropertyList& props) -> ReturnValue {
                std::string text = props["text"].value<std::string>();
                return AddMemo(text);
              });

  mcp.AddTool("gauge.list_memos", "列出车上的备忘",
              PropertyList(), [this](const PropertyList& props) -> ReturnValue {
                return ListMemos();
              });

  // 自定义壁纸：联网后从 URL 拉图，缩放到 320×240 存板子，用作自检画面背景
  mcp.AddTool("gauge.set_wallpaper", "从 URL 下载一张图片作自检画面壁纸（后台下载，完成后生效）",
              PropertyList({
                  Property("url", kPropertyTypeString),
              }),
              [this](const PropertyList& props) -> ToolResult {
                std::string url = props["url"].value<std::string>();
                if (url.empty()) {
                  return std::unexpected(std::string("URL 为空"));
                }
                if (!gaugeStartWallpaperDownload(url)) {
                  return std::unexpected(std::string("壁纸下载已在进行中，稍后再试"));
                }
                return true;
              });

  // B/C 组接线口（头文件由 B、C 组新建；函数体是他们的，这里只管注册调用）：
  // 驾驶扩展工具（电瓶/驾驶评分/0-100/油耗账本）与 OTA 工具。
  DriveExt_RegisterMcpTools();
  OtaGauge_RegisterMcpTools();
}

int gaugeWakeFeedbackState() {
  return (int)GaugeBridge::GetInstance().GetWakeFeedback(nullptr);
}

// Copyright (c) 2026 抖音搜索啊赛 (Douyin search Asai) / rossi9380 - Qashqai OBD Gauge (see NOTICE / LICENSE)
// ============================================================
// 仪表 ↔ 小智 桥（二期核心）
// 职责：
//  1. 车辆数据快照（GaugeSnapshot，互斥保护；MCP 工具与语音读它，不直接碰 g_vd）
//  2. 报警检测（水温≥110 / 电压<12.2 或 >15.5 / 新增故障码；5 分钟冷却；
//     触发时：字幕条 + 语音播报；同一报警冷却期内不重复念）
//  3. 熄火行程总结（熄火时说一遍：里程/时长/平均油耗/最高水温/最高转速/最高速度）
//  4. 小智页 20 秒空闲自动回落（仅当聊天空闲时）
//  5. 语音/MCP 切页（跨任务经 pending 页，仪表任务每 loop 取走）
//  6. 语音记事（LittleFS /memos.txt，上限 20 条 FIFO）
//  7. OTA 门禁（仅熄火且车速 0 时允许升级）
//  8. 壁纸下载触发（gauge.set_wallpaper → 后台任务下载并解码，见 gauge_wallpaper）
//  9. 语音换仪表（gauge.next_page：0-9 循环，小智/诊断回 0，成功响切页音）
//  10. 家里状态只读（gauge.home_status：读 netfetch 回填的家里快照缓存；
//      未同步到返回 available=false，不编数）
//  11. B/C 组接线口（Tick 末 DriveExt_Tick()；RegisterMcpTools 末
//      DriveExt_RegisterMcpTools() + OtaGauge_RegisterMcpTools()；
//      UpdateSnapshot 调 DriveExt_Readout() 填驾驶扩展字段）
// 线程归属：Tick/WakeXiaozhi 由仪表任务调；MCP 工具由小智主任务调；
// Speak/Alert 经 Application::Schedule 走主任务；快照与字幕用互斥保护。
// ============================================================
#pragma once

#include <atomic>
#include <cstdint>
#include <deque>
#include <mutex>
#include <string>

#include "gauge_page_xiaozhi.h"  // HomeSnapshot（家里快照；仅结构体，无循环依赖）

// ---- 小智聊天状态（供小智页绘制；GaugeDisplay 写，仪表任务读） ----
// fix23 唤醒反馈状态层 (用户: 叫小智不知道听见没有): 唤醒词/长按
// 命中立即滴一声+切小智页+大号状态覆盖层。Listening=我在听(声波
// 动画), Thinking=识别到用户说话等回复(转圈), NoHear=聆听结束没
// 识别到说话(没听清, 显示 2.5 秒恢复)。不改小智页布局, 只加覆盖层。
enum class WakeFeedback : uint8_t { None = 0, Listening, Thinking, NoHear };

enum class GaugeChatState : uint8_t {
  Idle = 0,      // 待机
  Listening,     // 聆听中
  Speaking,      // 说话中
  Thinking,      // 思考中
  Connecting,    // 连接中
  Upgrading,     // 升级中
};

// ---- 车辆数据快照（MCP 工具与语音读它；只含安全字段，不含原始 CAN 帧） ----
struct GaugeSnapshot {
  bool linked = false;       // ECU 已连上
  bool engineOn = false;     // 发动机运转
  // fix17: OTA 门禁新鲜度 (年龄 ms, 0xFFFFFFFF=从未读到)。engineOn 在熄火
  // 候选期提前变 false, 单看它会误判已熄火; 门禁须同时看转速/车速样本年龄。
  bool everLinked = false;   // 本次运行曾连上 ECU
  uint32_t rpmAgeMs = 0xFFFFFFFFu;
  uint32_t speedAgeMs = 0xFFFFFFFFu;
  uint32_t gpsAgeMs = 0xFFFFFFFFu;  // 距最近有效 NMEA 句
  float speedKmh = 0;        // 车速 km/h
  float rpm = 0;             // 转速 rpm
  float coolantC = 0;        // 水温 ℃
  float batteryV = 0;        // 电压 V
  float instFuel = 0;        // 瞬时油耗 L/100km
  float avgFuel = 0;         // 平均油耗 L/100km（本趟）
  float tripKm = 0;          // 本趟里程 km
  uint32_t tripSec = 0;      // 本趟时长 s
  float odoKm = 0;           // 累计里程 km
  float maxCoolantC = 0;     // 本趟最高水温
  float maxRpm = 0;          // 本趟最高转速
  float maxSpeedKmh = 0;     // 本趟最高速度
  uint8_t dtcCount = 0;      // 存码数 (Mode 03)
  char dtcCodes[6][6] = {};  // 存码（"P0301"）
  bool dtcReadOk = false;    // fix22: 存码是否成功读到 (未读到 dtcCount 无意义)
  int milState = -1;         // fix22: 故障灯 -1未知/0未亮/1亮 (PID 0x01 bit7)
  bool hasGps = false;       // GPS 已定位
  float gpsSpeedKmh = 0;     // GPS 车速
  float cabinTempC = 0;      // 车内温度（DS18B20）
  bool hasCabinTemp = false;
  uint8_t page = 0;          // 当前仪表页（0-10）
  // ---- B 组驾驶扩展（DriveExt_Readout() 填；-1/false = 无数据，不编数） ----
  int batteryHealth = -1;    // 电瓶健康度 0-100
  bool batteryWarn = false;  // 电瓶告警
  int driveScore = -1;       // 驾驶评分 0-100
  int accelBestMs = -1;      // 最快 0-100 毫秒
  float fuelLastTank = -1;   // 上箱油油耗 L/100km
  // fix24: 屏幕全部数据给语音工具 (用户: 卫星/车速/转速一系列全部给他)
  float loadPct=0, throttlePct=0, intakeTempC=0, mafGs=0, runtimeS=0;
  float timingDeg=0, pedalPct=0, stftPct=0, ltftPct=0, o2b2V=0, thrCmdPct=0;
  uint32_t pidValidMask=0;  // bit=PidIdx, valid 且样本<10s
  int gear=-1; bool gearFresh=false;
  bool doorOpen[4]={}; bool bootOpen=false; bool doorsFresh=false;
  bool blinkerL=false, blinkerR=false, headlight=false, brakePedal=false;
  bool lightsFresh=false;
  int gpsSatsView=0, gpsSatsUsed=0, gpsSnrMax=0;
  double gpsLat=0, gpsLon=0; float gpsAltM=0, gpsCourseDeg=0; bool gpsCourseValid=false;
  int clockSource=0; bool clockValid=false; bool clockCalibrated=false;
  char clockText[32]={};  // "2026-12-14 04:05:06" 北京时间, 无源空
};

class GaugeBridge {
 public:
  static GaugeBridge& GetInstance();

  // --- 仪表任务侧 ---
  void Tick();           // 每 200ms（derivedTask 后调）：快照更新、报警、熄火、20s 回落
  void WakeXiaozhi();    // 长按 1 秒（input.cpp actLong1）：切小智页 + 开始聆听
  void EnterWifiConfigMode();  // P2：串口 WIFICFG 命令：用户主动进配网模式（本板无配网按钮，这是唯一用户主动入口）
  void OnChatActivity(); // 聊天有活动（状态变/消息到，GaugeDisplay 调）：刷新 20s 空闲计时
  // fix23 唤醒反馈: 仪表任务每 loop 取走待处理标志 (滴一声+切小智页)
  bool TakeWakeFeedbackPending();
  WakeFeedback GetWakeFeedback(uint32_t* sinceMs = nullptr);
  void NoteUserMessage();  // GaugeDisplay role=user 时调: 转思考态

  // --- 小智侧（主任务 / MCP 工具） ---
  GaugeSnapshot GetSnapshot();
  GaugeChatState GetChatState();
  // v17 小智页：小智是否在线（设备状态已连上服务器：Idle/Listening/Speaking/
  // Notifying/Upgrading/AudioTesting；Unknown/Starting/WifiConfiguring/
  // Connecting/Activating/FatalError 均为离线）。供小智页四态判定。
  bool IsOnline();
  std::string GetChatMessage();                       // 当前对话文本（上屏用）
  void SetChatState(GaugeChatState s, const char* msg = nullptr);  // GaugeDisplay 调
  void SetChatMessageOnly(const char* msg);  // L: 只改消息不碰状态 (单次加锁, 避免读-写两次加锁间状态被改)
  void SwitchPage(uint8_t page);                      // 语音/MCP 切页（0-10；跨任务经 pending）
  uint8_t NextPage();  // 语音换仪表：0-9 循环，10/11 回 0；成功响切页音；返回目标页
  void SetHomeSnapshot(const HomeSnapshot& h);  // netfetch 回填家里快照（供 gauge.home_status 读）
  bool GetHomeSnapshot(HomeSnapshot* out);      // 有缓存返回 true，否则 false（未同步到）
  uint8_t TakePendingPage();                          // 仪表任务每 loop 取走（0xFF=无）
  bool CanUpgradeFirmware();                          // OTA 门禁：仅熄火且车速 0
  std::string GetTripSummary();                       // 行程总结文本
  bool AddMemo(const std::string& text);              // 语音记事（上限 20 条 FIFO）
  std::string ListMemos();                            // 列出备忘
  void PostSubtitle(const char* text, uint32_t ms);  // 字幕条（报警/提示）
  bool GetSubtitle(char* out, size_t outLen);         // 读字幕条（未过期返回 true）
  void Speak(const char* text);                       // 语音播报（字幕 + 服务器 TTS）

  // --- MCP 工具注册（板子启动时调一次） ---
  void RegisterMcpTools();

 private:
  GaugeBridge() = default;
  GaugeBridge(const GaugeBridge&) = delete;
  GaugeBridge& operator=(const GaugeBridge&) = delete;

  void UpdateSnapshot();   // 从 g_vd 复制到快照（Tick 内，持锁）
  void CheckAlarms();      // 报警检测（Tick 内）
  void CheckEngineOff();   // 熄火检测（Tick 内）
  void CheckIdleReturn();  // 20s 空闲回落（Tick 内）
  void FireAlarm(int kind, const std::string& text);  // kind: 0 水温 1 电压 2 故障码
  void ProcessSpeakQueue();  // fix17: 非 Idle 时排队的播报, 回 Idle 后逐条发

  std::mutex mutex_;
  GaugeSnapshot snapshot_;
  HomeSnapshot homeSnapshot_;       // 家里快照（netfetch 回填；未同步到时 homeSnapshotValid_=false）
  bool homeSnapshotValid_ = false;
  GaugeChatState chatState_ = GaugeChatState::Idle;
  std::string chatMessage_;
  uint32_t chatMessageMs_ = 0;  // fix17: 消息写入时刻, Idle 清除时序保护用
  // fix17: 语音播报队列 (mutex_ 保护)。非 Idle 时 Speak 入队不丢失,
  // Tick 回 Idle 后逐条发; 上限 4 条, 满时丢最旧 (报警字幕+本地音仍在)。
  std::deque<std::string> speakQueue_;
  uint32_t speakDispatchMs_ = 0;  // 上次派发时刻 (防状态未变前连发)
  // 跨任务切页槽（单槽，最新请求优先）：写侧仅 MCP gauge.switch_page（小智主
  // 任务），读侧仅 gaugeTaskLoop 每 loop 一次 TakePendingPage()（gauge/main.cpp
  // :843，循环末 vTaskDelay 2ms，取走间隔毫秒级）。第二次 SwitchPage 会覆盖
  // 未取走的第一次请求，中间请求直接丢弃，不排队。理由：两次 MCP 切页落在同
  // 一个取走窗口内的概率极低（LLM 每轮通常只发一次 switch_page，且须在毫秒
  // 级窗口内连发两次才触发）；即便发生，丢的也是中间态，最终页即用户最新意
  // 图；排队反而会让中间页只闪一帧，体验更差。
  std::atomic<uint8_t> pendingPage_{0xFF};

  // 字幕条
  char subtitle_[128] = {0};
  uint32_t subtitleUntilMs_ = 0;

  // 报警冷却（每种报警 5 分钟内不重复念）
  uint32_t lastAlarmMs_[3] = {0, 0, 0};
  bool alarmFired_[3] = {false, false, false};  // H5: 区分"从未报过"与"5 分钟内报过"
  bool dtcBaselineSet_ = false;                 // H5: 首次读成功只建基线
  uint32_t voltBadSinceMs_ = 0;                 // H5: 电压越界去抖起点
  uint8_t lastDtcCount_ = 0;
  bool wasEngineOn_ = false;

  // 小智页空闲计时（atomic：GaugeDisplay 在主任务写，Tick 在仪表任务读）
  std::atomic<uint32_t> lastChatActivityMs_{0};
  // v17: 20 秒空闲回落只在长按唤醒进入时生效。短按循环进小智页是正常仪表页，
  // 不自动踢回。WakeXiaozhi() 置 true；离开小智页时 CheckIdleReturn() 清掉。
  std::atomic<bool> wakeEntry_{false};
  // fix23 唤醒反馈 (atomic: 主任务写状态, 仪表任务读/消费)
  std::atomic<uint8_t> wakeFeedback_{0};
  std::atomic<uint32_t> wakeFeedbackSinceMs_{0};
  std::atomic<bool> wakeFeedbackPending_{false};
  // fix24: 语音切到仪表页后停留, 对话续轮聆听不拉回小智页;
  // 对话结束(Idle)或再次唤醒才清。
  std::atomic<bool> userPageOverride_{false};
 public:
  bool UserPageOverride() { return userPageOverride_.load(); }
 private:
  std::atomic<bool> wakeHeardUser_{false};
};

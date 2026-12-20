// Copyright (c) 2026 抖音搜索啊赛 (Douyin search Asai) / rossi9380 - Qashqai OBD Gauge (see NOTICE / LICENSE)
// ============================================================
// 驾驶扩展功能 (二期 B 组, 2026-12-10)
//   电瓶健康 / 驾驶评分 / 0-100 加速计时 / 油耗账本 / 行车日志口
// 线程归属: DriveExt_Tick() 由仪表任务调 (经 A 组桥 Tick(), 200ms 一次,
//   内部 5 分频 = 1 秒级逻辑); MCP 工具由小智主任务调, 只读快照/持久量,
//   不直接碰 g_vd 以外的运行时状态。语音一律走 GaugeBridge::Speak()
//   (经 Application::Schedule 到主任务, 不直接碰音频)。
// 数据来源 (只读, 见 gauge/data.h):
//   g_vd.speed/rpm/coolant/voltage/engineOn/tripKm/tripSec/odoKm 经 g_persist,
//   g_vd.harshAccel/harshBrake (main.cpp 已按 ±3.0 m/s² 计数, 见下注),
//   g_vd.accelResult/accelBest/accelDone (main.cpp 已按 OBD 车速计时),
//   g_vd.battRestV/battCrankMinV/battSampledToday (main.cpp 采样, RAM),
//   g_vd.warmActive (main.cpp 冷启动判定), g_vd.gps* (GPS 时间/定位)。
// 注 [急加速阈值差异, 未擅自改]: 任务书示例 "1 秒内车速变化 ≥20km/h"
//   (5.6 m/s²) 与 main.cpp 现行计数阈值 ±3.0 m/s² (≈10.8 km/h/s,
//   main.cpp:1585-1600, 2026-12-02 审计算法) 不一致; main.cpp 是禁区,
//   本文件直接复用 g_vd.harshAccel/harshBrake 的现行计数, 不另起一套
//   计数器 (两套计数器会打架)。如要改阈值, 须由协调人定夺后改 main.cpp
//   一处, 本文件与告别屏自动跟随。
// 持久化 (NVS, 新键, 缺键即默认值, 无需迁移; 见 store.cpp):
//   accBest/accLast (ms, 0=无成绩),
//   batMean/batCnt/batRest/batCrank (电瓶趋势), fuelLast (上一箱油耗, -1=无)。
// 文件 (LittleFS): /fuelbook.txt 加油账本; 行车日志复用一期 /triplog.txt。
// ============================================================
#include "drive_ext.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

#include <LittleFS.h>

#include "data.h"
#include "gauge_bridge.h"
#include "mcp_server.h"
#include "obd.h"  // obdPidValid(P_COOLANT) (暖车完成语音门控)
#include "store.h"

static const char* TAG = "DRVEXT";

// ---------------- 阈值与规则 (写清, 勿悄悄改) ----------------
// 电瓶: 静置电压 <12.0V 预警; 或样本 ≥3 个且本次静置比历史均值低 0.5V 以上预警;
//   打火最低 <9.5V 预警 (起动无力)。健康分只看静置电压分段, 打火最低只做上限压制。
static const float kBattWarnRestV = 12.0f;
static const float kBattWarnDropV = 0.5f;
static const float kBattWarnCrankV = 9.5f;
// 驾驶评分: 100 分起, 每次急加速/急刹扣 2 分, 下限 0; 本趟里程 <1km 返回 -1。
static const int kScoreStart = 100;
static const int kScorePerHarsh = 2;
// 熄火语音门控: 与桥行程总结同口径 (tripKm>=0.5 或 tripSec>=120), 短行程不念。
static const char* kFuelBookPath = "/fuelbook.txt";
static const char* kTripLogPath = "/triplog.txt";

// ---------------- 内部状态 (RAM, 仅本文件用) ----------------
static uint8_t s_tickDiv = 0;           // 200ms Tick 5 分频 -> 1 秒
static bool s_prevEngineOn = false;     // 发动机边沿检测
static bool s_prevBattSampled = false;  // main.cpp battSampledToday 边沿
static bool s_prevAccelDone = false;    // 0-100 完成边沿
static bool s_prevWarmActive = false;   // 暖车完成边沿
static bool s_warmSpokenTrip = false;   // 本趟已说过"暖车完成"

// 2026-12-10 fix2 (GPT 28 段): 完整日期/时间合法性校验 (epoch 计算点的
// 第二层防线; 第一层在 sensors.cpp parseRmc 的 P1-23, 入库时已按月/闰年
// 与时分秒范围验过, 非法句不更新日期时间。但 gpsEpochFromVd 是加油记录
// 与 NVS 写的入口, 不能只信上游: 一旦上游改动或字段损坏, 2 月 31 日、
// 4 月 31 日、非闰年 2 月 29 日、25:61:61 都会算出一个合法的正 epoch,
// 再经单调守卫推高 s_lastAcceptedEpoch, 之后正确的 GPS 时间反而持续被拒。
// 校验顺序: 年份范围 -> 月 -> 按月/闰年算当月天数 -> 日 -> 时/分/秒。
// 闰年规则 (格里历): 能被 4 整除且不能被 100 整除, 或能被 400 整除
// (2000 年是闰年, 2100 年不是)。秒 60 (闰秒) 按无效处理: NMEA 接收机
// 不输出 60 秒, 拒掉比接受损坏时间安全 (最多丢一秒的加油时间戳)。
static bool gpsDateTimeValid(unsigned y, unsigned m, unsigned d,
                             unsigned hh, unsigned mm, unsigned ss) {
  if (y < 2020 || y > 2100) return false;
  if (m < 1 || m > 12) return false;
  static const uint8_t kDaysInMonth[12] =
      {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
  unsigned dim = kDaysInMonth[m - 1];
  if (m == 2) {
    bool leap = (y % 4 == 0 && y % 100 != 0) || (y % 400 == 0);
    if (leap) dim = 29;
  }
  if (d < 1 || d > dim) return false;
  if (hh > 23 || mm > 59 || ss > 59) return false;
  return true;
}

// GPS 北京时间字段 -> UTC epoch 秒 (与 main.cpp gpsEpochNow() 同口径: 存的是
// 北京时间, 故减 8 小时; 无 GPS 时间或年份非法返回 0)。自含 days_from_civil,
// 不依赖 main.cpp 的 static 函数 (main.cpp 是禁区, 不能调它的 static)。
static uint32_t gpsEpochFromVd() {
  if (!g_vd.gpsTimeValid) return 0;
  if (!gpsDateTimeValid(g_vd.gpsYear, g_vd.gpsMon, g_vd.gpsDay,
                        g_vd.gpsHour, g_vd.gpsMin, g_vd.gpsSec)) return 0;
  int y = (int)g_vd.gpsYear;
  unsigned m = g_vd.gpsMon, d = g_vd.gpsDay;
  int yy = (m <= 2) ? y - 1 : y;
  int era = (yy >= 0 ? yy : yy - 399) / 400;
  unsigned yoe = (unsigned)(yy - era * 400);
  unsigned doy = (153 * (m + (m > 2 ? (unsigned)-3 : 9)) + 2) / 5 + d - 1;
  unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
  int64_t days = (int64_t)era * 146097 + (int64_t)doe - 719468;
  int64_t ep = days * 86400 + (int64_t)g_vd.gpsHour * 3600 +
               (int64_t)g_vd.gpsMin * 60 + g_vd.gpsSec - 28800;
  if (ep <= 0) return 0;
  // 2026-12-10 fix1 (GPT 27 段第二轮另核): 单调守卫。GPS 时间在冷启动/
  // 信号丢失后可能回退到旧值, 回退即返回 0, 不更新最后接受值, 不触发
  // 加油记录/NVS 写。只增不减; 板子重启后归零, 首个有效时间即接受。
  // 等值 (同一秒重复调用) 接受, 不是回退。
  static uint32_t s_lastAcceptedEpoch = 0;
  uint32_t epU = (uint32_t)ep;
  if (epU < s_lastAcceptedEpoch) return 0;
  s_lastAcceptedEpoch = epU;
  return epU;
}

// ---------------- 电瓶健康分 ----------------
// 分段 (静置电压): >=12.6V 100; >=12.4V 85; >=12.2V 70; >=12.0V 55;
//   >=11.8V 40; 否则 25。打火最低 <9.5V 时压到 ≤60, <9.0V 时压到 ≤40。
static int batteryHealthScore(float restV, float crankV) {
  if (restV <= 5.0f) return -1;  // 无有效样本
  int s;
  if (restV >= 12.6f) s = 100;
  else if (restV >= 12.4f) s = 85;
  else if (restV >= 12.2f) s = 70;
  else if (restV >= 12.0f) s = 55;
  else if (restV >= 11.8f) s = 40;
  else s = 25;
  if (crankV > 5.0f) {
    if (crankV < 9.0f && s > 40) s = 40;
    else if (crankV < 9.5f && s > 60) s = 60;
  }
  return s;
}

static bool batteryWarnNow(float restV, float crankV, float meanV, uint32_t cnt) {
  if (restV <= 5.0f) return false;
  if (restV < kBattWarnRestV) return true;
  if (cnt >= 3 && restV < meanV - kBattWarnDropV) return true;
  if (crankV > 5.0f && crankV < kBattWarnCrankV) return true;
  return false;
}

// ---------------- 共享读数 ----------------
DriveExtReadout DriveExt_Readout() {
  DriveExtReadout r;
  r.batteryRestV = g_persist.battLastRestV;
  r.batteryCrankMinV = g_persist.battLastCrankV;
  r.batteryHealth = batteryHealthScore(g_persist.battLastRestV,
                                       g_persist.battLastCrankV);
  r.batteryWarn = batteryWarnNow(g_persist.battLastRestV,
                                 g_persist.battLastCrankV,
                                 g_persist.battRestMean,
                                 g_persist.battRestCount);
  r.harshAccel = (int)g_vd.harshAccel;
  r.harshBrake = (int)g_vd.harshBrake;
  if (g_vd.tripKm < 1.0f) {
    r.driveScore = -1;  // 本趟无数据 (里程 <1km)
  } else {
    int s = kScoreStart - kScorePerHarsh * (r.harshAccel + r.harshBrake);
    r.driveScore = s < 0 ? 0 : s;
  }
  r.accelBestMs = g_persist.accelBestMs > 0 ? (int)g_persist.accelBestMs : -1;
  r.accelLastMs = g_persist.accelLastMs > 0 ? (int)g_persist.accelLastMs : -1;
  r.fuelLastTank = g_persist.fuelLastTank;  // -1 = 无上一箱可算
  return r;
}

// ---------------- 1 秒级逻辑 ----------------
static void driveExtTick1s() {
  bool engOn = g_vd.engineOn;

  // --- 发动机启动边沿: 新一趟, 清本趟语音标志 ---
  if (engOn && !s_prevEngineOn) {
    s_warmSpokenTrip = false;
  }

  // --- 电瓶采样 (main.cpp  latch 边沿 battSampledToday false->true) ---
  // main.cpp 规则: 通电未启动时 battRestV 持续跟电压 (打火前最后一次即静置值);
  // 启动后跟踪打火最低, 转速 >500 锁存 battSampledToday。注意 battSampledToday
  // 在 main.cpp 里只置 true 不复位 (每通电一次只采一回, 与"每日首次启动"同义:
  // 板子随车断电, 通电即新一天)。此处只在边沿读一次, 之后不再重复记。
  if (g_vd.battSampledToday && !s_prevBattSampled) {
    if (g_vd.battRestV > 5.0f) {
      float rest = g_vd.battRestV;
      float crank = g_vd.battCrankMinV > 5.0f ? g_vd.battCrankMinV : 0;
      uint32_t cnt = g_persist.battRestCount;
      float mean = g_persist.battRestMean;
      if (cnt == 0) mean = rest;
      else mean = (mean * (float)cnt + rest) / (float)(cnt + 1);
      if (cnt < 1000) cnt++;
      g_persist.battRestMean = mean;
      g_persist.battRestCount = cnt;
      g_persist.battLastRestV = rest;
      g_persist.battLastCrankV = crank;
      storeSaveDriveExt();
      Serial.printf("[%s] 电瓶采样: 静置 %.2fV 打火最低 %.2fV 均值 %.2fV 样本 %u\n",
                    TAG, rest, crank, mean, (unsigned)cnt);
    } else {
      Serial.printf("[%s] 电瓶采样跳过: 无静置电压 (上电时发动机已运转)\n", TAG);
    }
  }
  s_prevBattSampled = g_vd.battSampledToday;

  // --- 0-100 完成边沿: 记成绩 + 语音报一次 ---
  // main.cpp 已做: 边沿起步 (<1->>=1km/h)、≥100 完成、<0.5 取消、每趟一次
  // (accelDone)。未完成 (中途停车取消) 时 accelDone 不置位, 自然不记成绩。
  if (g_vd.accelDone && !s_prevAccelDone && g_vd.accelResult > 0) {
    int ms = (int)(g_vd.accelResult * 1000.0f + 0.5f);
    g_persist.accelLastMs = (uint32_t)ms;
    bool isBest = (g_persist.accelBestMs == 0 || (uint32_t)ms < g_persist.accelBestMs);
    if (isBest) g_persist.accelBestMs = (uint32_t)ms;
    storeSaveDriveExt();
    char buf[48];
    snprintf(buf, sizeof buf, "零百加速 %.1f 秒", g_vd.accelResult);
    // fix31: 0-100 完成不主动播报
    Serial.printf("[%s] 0-100: %.1f 秒%s\n", TAG, g_vd.accelResult,
                  isBest ? " (最好成绩)" : "");
  }
  s_prevAccelDone = g_vd.accelDone;

  // --- 暖车完成边沿: warmActive true->false 且水温 ≥60 且发动机仍在转 ---
  // main.cpp 在水温到 60 时置 warmActive=false (并由 ui 闪 3 秒"暖车完成"横幅);
  // 熄火时 warmActive 也变 false, 故须 engineOn 门控, 否则熄火会误报一句。
  // 热启动: 启动边沿水温已 ≥60 时 warmActive 本就 false, 无边沿, 不触发。
  if (s_prevWarmActive && !g_vd.warmActive && engOn && !s_warmSpokenTrip) {
    s_warmSpokenTrip = true;
    // fix31: 暖车完了不语音播报、不切小智页, 只留横幅
    Serial.printf("[%s] 暖车完成 (水温 %.0f℃, 静默)\n", TAG, g_vd.coolant);
  }
  s_prevWarmActive = g_vd.warmActive;

  // --- 熄火边沿: 清暖车边沿, 防下趟误触发 ---
  if (!engOn && s_prevEngineOn) {
    s_prevWarmActive = false;
  }
  s_prevEngineOn = engOn;
}

void DriveExt_Tick() {
  // 200ms 调一次, 5 分频到 1 秒: 边沿量在 g_vd 里是锁存态 (battSampledToday /
  // accelDone / warmActive / engineOn 均保持到下次状态变), 1 秒采样不会漏。
  if (++s_tickDiv < 5) return;
  s_tickDiv = 0;
  driveExtTick1s();
}

// ---------------- 油耗账本 (LittleFS /fuelbook.txt) ----------------
// 行格式: epoch,升数,金额,累计里程 (金额 -1=未填, epoch 0=无 GPS 时间)。
// 上一箱油耗 = 本次加的升数 ÷ 自上次加油后里程 ×100 (L/100km)。
static bool fuelBookLast(float* prevOdo, float* prevLiters) {
  File f = LittleFS.open(kFuelBookPath, "r");
  if (!f) return false;
  char last[96] = {0};
  while (f.available()) {
    String line = f.readStringUntil('\n');
    line.trim();
    if (line.length() > 0 && line.length() < (int)sizeof(last))
      snprintf(last, sizeof last, "%s", line.c_str());
  }
  f.close();
  if (!last[0]) return false;
  float liters = 0, odo = 0;
  long ep = 0;
  float amt = 0;
  if (sscanf(last, "%ld,%f,%f,%f", &ep, &liters, &amt, &odo) != 4) return false;
  if (prevOdo) *prevOdo = odo;
  if (prevLiters) *prevLiters = liters;
  return true;
}

// ---------------- MCP 工具 ----------------
void DriveExt_RegisterMcpTools() {
  auto& mcp = McpServer::GetInstance();

  // 电瓶健康: 静置/打火最低/健康分/预警; 无样本返回 has_data=false, 数值 -1。
  mcp.AddTool("gauge.battery_health", "电瓶健康：静置电压/打火最低电压/健康分/预警；无数据返回 has_data=false",
              PropertyList(), [](const PropertyList& props) -> ReturnValue {
                (void)props;
                DriveExtReadout r = DriveExt_Readout();
                cJSON* json = cJSON_CreateObject();
                cJSON_AddBoolToObject(json, "has_data", r.batteryHealth >= 0);
                cJSON_AddNumberToObject(json, "rest_v",
                                        r.batteryHealth >= 0 ? r.batteryRestV : -1);
                cJSON_AddNumberToObject(json, "crank_min_v",
                                        r.batteryHealth >= 0 ? r.batteryCrankMinV : -1);
                cJSON_AddNumberToObject(json, "health", r.batteryHealth);
                cJSON_AddBoolToObject(json, "warn", r.batteryWarn);
                cJSON_AddNumberToObject(json, "samples", (double)g_persist.battRestCount);
                return json;
              });

  // 加油: 升数必填 (字符串, 因 MCP Property 无浮点型, 须在此解析校验);
  // 金额可选 (空=未填)。写 /fuelbook.txt, 并算出上一箱油耗。
  mcp.AddTool("gauge.add_fuel", "记一次加油：升数必填，金额可选；返回上一箱油耗（无上次记录返回 --）",
              PropertyList({
                  Property("liters", kPropertyTypeString),
                  Property("amount", kPropertyTypeString, std::string("")),
              }),
              [](const PropertyList& props) -> ToolResult {
                std::string litersS = props["liters"].value<std::string>();
                std::string amountS = props["amount"].value<std::string>();
                char* end = nullptr;
                float liters = strtof(litersS.c_str(), &end);
                if (end == litersS.c_str() || *end != '\0' || liters <= 0 ||
                    liters > 200) {
                  return std::unexpected(
                      std::string("升数无效，应为 0-200 之间的数字"));
                }
                float amount = -1;  // -1 = 未填
                if (!amountS.empty()) {
                  end = nullptr;
                  amount = strtof(amountS.c_str(), &end);
                  if (end == amountS.c_str() || *end != '\0' || amount < 0 ||
                      amount > 100000) {
                    return std::unexpected(
                        std::string("金额无效，应为 0-100000 之间的数字或不填"));
                  }
                }
                float prevOdo = 0;
                bool hasPrev = fuelBookLast(&prevOdo, nullptr);
                File f = LittleFS.open(kFuelBookPath, "a");
                if (!f) {
                  return std::unexpected(std::string("加油记录写不进去了（存储打不开）"));
                }
                f.printf("%u,%.2f,%.2f,%.2f\n", (unsigned)gpsEpochFromVd(), liters,
                         amount, g_persist.odoKm);
                f.close();
                // 上一箱油耗 = 本次升数 ÷ 自上次加油后里程 ×100
                char buf[192];
                float km = g_persist.odoKm - prevOdo;
                if (hasPrev && km > 0) {
                  float per100 = liters / km * 100.0f;
                  g_persist.fuelLastTank = per100;
                  storeSaveDriveExt();
                  snprintf(buf, sizeof buf,
                           "已记加油 %.1f 升，累计里程 %.0f 公里，上一箱油耗 %.1f 升每百公里",
                           liters, g_persist.odoKm, per100);
                } else {
                  snprintf(buf, sizeof buf,
                           "已记加油 %.1f 升，累计里程 %.0f 公里，上一箱油耗 --（无上次加油记录）",
                           liters, g_persist.odoKm);
                }
                Serial.printf("[%s] %s\n", TAG, buf);
                return std::string(buf);
              });

  // 油耗账本: 最近一次加油 + 上一箱油耗; 无记录返回 --, 不编数。
  mcp.AddTool("gauge.fuel_book", "油耗账本：最近一次加油与上一箱油耗；无记录返回 --",
              PropertyList(), [](const PropertyList& props) -> ReturnValue {
                (void)props;
                float prevOdo = 0, prevLiters = 0;
                if (!fuelBookLast(&prevOdo, &prevLiters))
                  return std::string("暂无加油记录");
                char buf[192];
                if (g_persist.fuelLastTank > 0)
                  snprintf(buf, sizeof buf,
                           "最近加油 %.1f 升（累计里程 %.0f 公里），上一箱油耗 %.1f 升每百公里",
                           prevLiters, prevOdo, g_persist.fuelLastTank);
                else
                  snprintf(buf, sizeof buf,
                           "最近加油 %.1f 升（累计里程 %.0f 公里），上一箱油耗 --（只有一次记录）",
                           prevLiters, prevOdo);
                return std::string(buf);
              });

  // 行车日志: 一期 /triplog.txt 分钟采样 (时间,车速,转速,水温,电压,负荷,里程)
  // + "# TRIP END" 汇总 + "# DTC" 故障码行。本工具只做展示/总结口: 返回
  // 最近 N 条采样摘要 + 故障码出现时刻 + 最近一次行程汇总; 文件不存在返回提示。
  mcp.AddTool("gauge.trip_log", "行车日志：最近 N 条分钟采样摘要 + 故障码出现时刻 + 最近一次行程汇总",
              PropertyList({
                  Property("count", kPropertyTypeInteger, 20, 1, 60),
              }),
              [](const PropertyList& props) -> ReturnValue {
                int count = props["count"].value<int>();
                File f = LittleFS.open(kTripLogPath, "r");
                if (!f) return std::string("暂无行车日志");
                std::string dataLines[60];
                int nData = 0;
                std::string dtcArr[20];  // 故障码行只留最近 20 条 (日志会越攒越多, 返回体须有界)
                int nDtc = 0;
                std::string lastTripEnd;
                while (f.available()) {
                  String line = f.readStringUntil('\n');
                  line.trim();
                  if (line.length() == 0) continue;
                  // 本工程 String 是最小包装（无 startsWith），用 strncmp 做前缀判断。
                  if (strncmp(line.c_str(), "# DTC", 5) == 0) {
                    if (nDtc >= 20) {
                      for (int i = 1; i < 20; i++) dtcArr[i - 1] = dtcArr[i];
                      nDtc--;
                    }
                    dtcArr[nDtc++] = line.c_str();
                  } else if (strncmp(line.c_str(), "# TRIP END", 10) == 0) {
                    lastTripEnd = line.c_str();
                  } else if (line[0] != '#') {
                    // 最近 60 行 (2026-12-19 审计修: 旧逻辑只留最早 60 行,
                    // 日志越攒越旧); 满时左移丢最旧, 与故障码行同口径。
                    if (nData >= 60) {
                      for (int i = 1; i < 60; i++) dataLines[i - 1] = dataLines[i];
                      nData--;
                    }
                    dataLines[nData++] = line.c_str();
                  }
                }
                f.close();
                std::string dtcLines;
                for (int i = 0; i < nDtc; i++) {
                  if (i > 0) dtcLines += "\n";
                  dtcLines += dtcArr[i];
                }
                if (nData == 0 && dtcLines.empty() && lastTripEnd.empty())
                  return std::string("行车日志为空");
                std::string out = "最近采样（时间,车速,转速,水温,电压,负荷,里程）：\n";
                int start = nData > count ? nData - count : 0;
                for (int i = start; i < nData; i++) {
                  out += dataLines[i];
                  out += "\n";
                }
                if (!dtcLines.empty()) {
                  out += "故障码记录：\n";
                  out += dtcLines;
                  out += "\n";
                }
                if (!lastTripEnd.empty()) {
                  out += "最近行程汇总：\n";
                  out += lastTripEnd;
                }
                return out;
              });
}

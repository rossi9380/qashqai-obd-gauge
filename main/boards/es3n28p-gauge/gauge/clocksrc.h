// Copyright (c) 2026 抖音搜索啊赛 (Douyin search Asai) / rossi9380 - Qashqai OBD Gauge (see NOTICE / LICENSE)
// ============================================================
// fix21b (2026-12-13): 统一时钟源 GPS / 网络互为兜底。
// 用户令: "那个时间改成网络时间和gps时间吧, 那个有源就先用那个,
// 没GPS就用网络, 没网络就gps。"
// 规则:
//  - GPS 时间 (RMC 有效 + 日期合法; 有定位质量最高) 与网络时间
//    (SNTP / HTTP Date) 谁新鲜用谁; 两者都新鲜时 GPS 定位优先,
//    无定位的 GPS 时间让位于新鲜网络时间 (模块时钟未必已校准)。
//  - 没 GPS 用网络, 没网络用 GPS; 两者都断: 时钟按单调计时继续走,
//    标记未校准 (clkCalibrated=false), 不冻结、不编造。
//  - 从未校准过: 无效, 显示层显 --:--, 不显假时间。
//  - 源切换不倒退: 样本比当前时钟慢 >1 秒默认拒绝步进; GPS 定位
//    样本连续两笔一致才允许回拨校正 (防单笔坏样本把表拨回去)。
// 纯逻辑 (单调毫秒由调用方传入), 主机测试 test_fix21b 直接编译本文件。
// ============================================================
#pragma once
#include <cstdint>

enum ClkSource : uint8_t {
  CLK_NONE = 0,
  CLK_GPS = 1,
  CLK_NET = 2,
};

struct ClockState {
  bool valid = false;        // 至少校准过一次 (之后自由运行也 valid)
  uint8_t source = CLK_NONE; // 当前采用的源
  int64_t baseEpochUtc = 0;  // baseMonoMs 时刻的 UTC epoch 秒
  uint32_t baseMonoMs = 0;
  // 各源最近样本 (新鲜度判定)
  int64_t gpsEpoch = 0;
  uint32_t gpsMonoMs = 0;
  bool gpsHasFix = false;
  bool gpsSeen = false;
  int64_t netEpoch = 0;
  uint32_t netMonoMs = 0;
  bool netSeen = false;
  // GPS 回拨确认: 连续一致的慢样本计数
  int64_t pendingBackEpoch = 0;
  uint8_t pendingBackCnt = 0;
};

// 新鲜窗口: GPS 每秒一笔, 10 秒无样本算断; 网络 SNTP/HTTP 至少
// 分钟级一笔, 15 分钟无样本算断 (之后标记未校准, 时钟继续走)。
static const uint32_t kClkGpsFreshMs = 10000;
static const uint32_t kClkNetFreshMs = 15UL * 60 * 1000;
// epoch 合理范围 2020-01-01 .. 2100-01-01 (UTC), 外的样本一律拒。
static const int64_t kClkEpochMin = 1577836800LL;
static const int64_t kClkEpochMax = 4102444800LL;

void clockReset(ClockState& s);
// 喂一笔 GPS 时间 (UTC epoch 秒)。hasFix=当前有定位。返回是否被采用为当前源。
bool clockOfferGps(ClockState& s, int64_t epochUtc, uint32_t monoMs, bool hasFix);
// 喂一笔网络时间 (UTC epoch 秒, SNTP 或 HTTP Date)。返回是否被采用。
bool clockOfferNet(ClockState& s, int64_t epochUtc, uint32_t monoMs);
// 当前 UTC epoch 秒; 从未校准返回 0。
int64_t clockNowUtc(const ClockState& s, uint32_t monoMs);
// 当前源是否仍在新鲜窗口内 (校准状态)。
bool clockCalibrated(const ClockState& s, uint32_t monoMs);
// 日期时间合法性 (含闰年; 秒=60 闰秒按无效, 与 drive_ext 同口径)。
bool clockDateTimeValid(unsigned y, unsigned m, unsigned d,
                        unsigned hh, unsigned mm, unsigned ss);
// 北京时间字段 -> UTC epoch (非法返回 0)。
int64_t clockBeijingToUtc(unsigned y, unsigned m, unsigned d,
                          unsigned hh, unsigned mm, unsigned ss);
// UTC epoch -> 北京时间字段。
void clockUtcToBeijing(int64_t epochUtc, unsigned& y, unsigned& m, unsigned& d,
                       unsigned& hh, unsigned& mm, unsigned& ss);
// 解析 HTTP Date 头 (IMF-fixdate: "Sun, 06 Nov 1994 08:49:37 GMT"),
// 成功返回 UTC epoch, 失败返回 0。
int64_t clockParseHttpDate(const char* s);

// 全局时钟 (netfetch 任务喂网络样本, derivedTask 喂 GPS 并发布到 g_vd)。
// 包装函数内部加锁, 跨任务安全。
void clockGlobalOfferGps(int64_t epochUtc, uint32_t monoMs, bool hasFix);
void clockGlobalOfferNet(int64_t epochUtc, uint32_t monoMs);
// 读全局时钟快照: 返回 epoch (0=未校准), source/calibrated 可空。
int64_t clockGlobalNow(uint32_t monoMs, uint8_t* source, bool* calibrated);

// Copyright (c) 2026 抖音搜索啊赛 (Douyin search Asai) / rossi9380 - Qashqai OBD Gauge (see NOTICE / LICENSE)
// fix21b 统一时钟源实现 (见 clocksrc.h)。纯逻辑, 无 Arduino 依赖。
#include "clocksrc.h"

#include <cstring>

void clockReset(ClockState& s) { s = ClockState(); }

static bool epochSane(int64_t e) { return e >= kClkEpochMin && e <= kClkEpochMax; }

int64_t clockNowUtc(const ClockState& s, uint32_t monoMs) {
  if (!s.valid) return 0;
  int64_t el = (int64_t)(int32_t)(monoMs - s.baseMonoMs) / 1000;
  if (el < 0) el = 0;
  return s.baseEpochUtc + el;
}

bool clockCalibrated(const ClockState& s, uint32_t monoMs) {
  if (!s.valid) return false;
  if (s.source == CLK_GPS)
    return s.gpsSeen && (uint32_t)(monoMs - s.gpsMonoMs) <= kClkGpsFreshMs;
  if (s.source == CLK_NET)
    return s.netSeen && (uint32_t)(monoMs - s.netMonoMs) <= kClkNetFreshMs;
  return false;
}

// 采用一笔样本为当前时钟。防倒退: 慢 >1 秒的样本默认不步进,
// 除非 allowBack (GPS 定位连续两笔一致确认) 或当前时钟已未校准
// 且慢得离谱 (>1 小时, 说明自由运行的旧时钟本身不可信)。
static bool adopt(ClockState& s, uint8_t src, int64_t epoch, uint32_t monoMs,
                  bool allowBack) {
  if (!epochSane(epoch)) return false;
  if (s.valid) {
    int64_t diff = epoch - clockNowUtc(s, monoMs);
    if (diff < -1 && !allowBack) {
      bool stale = !clockCalibrated(s, monoMs);
      if (!(stale && diff < -3600)) return false;
    }
  }
  s.valid = true;
  s.source = src;
  s.baseEpochUtc = epoch;
  s.baseMonoMs = monoMs;
  return true;
}

bool clockOfferGps(ClockState& s, int64_t epochUtc, uint32_t monoMs, bool hasFix) {
  if (!epochSane(epochUtc)) return false;
  s.gpsEpoch = epochUtc;
  s.gpsMonoMs = monoMs;
  s.gpsHasFix = hasFix;
  s.gpsSeen = true;
  // 两者都新鲜且 GPS 无定位: 网络优先 (模块时钟可能未校准), 本笔不抢。
  bool netFresh = s.netSeen && (uint32_t)(monoMs - s.netMonoMs) <= kClkNetFreshMs;
  if (!hasFix && netFresh && s.valid && s.source == CLK_NET) return false;
  // 回拨确认: GPS 定位样本比当前慢 >1 秒时, 连续两笔互相一致
  // (第二笔 >= 第一笔且差 <=3 秒) 才允许回拨。
  bool allowBack = false;
  if (hasFix && s.valid && epochUtc - clockNowUtc(s, monoMs) < -1) {
    if (s.pendingBackCnt > 0 && epochUtc >= s.pendingBackEpoch &&
        epochUtc - s.pendingBackEpoch <= 3) {
      allowBack = true;
      s.pendingBackCnt = 0;
    } else {
      s.pendingBackEpoch = epochUtc;
      s.pendingBackCnt = 1;
      return false;  // 等下一笔确认, 本笔不步进
    }
  } else {
    s.pendingBackCnt = 0;
  }
  return adopt(s, CLK_GPS, epochUtc, monoMs, allowBack);
}

bool clockOfferNet(ClockState& s, int64_t epochUtc, uint32_t monoMs) {
  if (!epochSane(epochUtc)) return false;
  s.netEpoch = epochUtc;
  s.netMonoMs = monoMs;
  s.netSeen = true;
  // GPS 定位新鲜时网络不抢 (GPS 更准); GPS 断了/无定位才接管。
  bool gpsFixFresh = s.gpsSeen && s.gpsHasFix &&
                     (uint32_t)(monoMs - s.gpsMonoMs) <= kClkGpsFreshMs;
  if (gpsFixFresh && s.valid && s.source == CLK_GPS) return false;
  return adopt(s, CLK_NET, epochUtc, monoMs, false);
}

bool clockDateTimeValid(unsigned y, unsigned m, unsigned d,
                        unsigned hh, unsigned mm, unsigned ss) {
  if (y < 2020 || y > 2100) return false;
  if (m < 1 || m > 12) return false;
  static const uint8_t dim[12] = {31,28,31,30,31,30,31,31,30,31,30,31};
  unsigned md = dim[m - 1];
  if (m == 2 && ((y % 4 == 0 && y % 100 != 0) || y % 400 == 0)) md = 29;
  if (d < 1 || d > md) return false;
  if (hh > 23 || mm > 59 || ss > 59) return false;  // 闰秒 60 拒
  return true;
}

// days-from-civil (Howard Hinnant 算法, 与 main.cpp gpsEpochNow 同口径)
static int64_t daysFromCivil(int y, unsigned m, unsigned d) {
  int yy = m <= 2 ? y - 1 : y;
  int era = (yy >= 0 ? yy : yy - 399) / 400;
  unsigned yoe = (unsigned)(yy - era * 400);
  unsigned mp = m > 2 ? m - 3 : m + 9;
  unsigned doy = (153 * mp + 2) / 5 + d - 1;
  unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
  return (int64_t)era * 146097 + (int64_t)doe - 719468;
}

int64_t clockBeijingToUtc(unsigned y, unsigned m, unsigned d,
                          unsigned hh, unsigned mm, unsigned ss) {
  if (!clockDateTimeValid(y, m, d, hh, mm, ss)) return 0;
  int64_t ep = daysFromCivil((int)y, m, d) * 86400 + (int64_t)hh * 3600 +
               (int64_t)mm * 60 + ss - 28800;  // 北京时间 -> UTC
  return epochSane(ep) ? ep : 0;
}

void clockUtcToBeijing(int64_t epochUtc, unsigned& y, unsigned& m, unsigned& d,
                       unsigned& hh, unsigned& mm, unsigned& ss) {
  int64_t bj = epochUtc + 28800;  // UTC -> 北京时间
  int64_t days = bj / 86400;
  int64_t tod = bj % 86400;
  if (tod < 0) { tod += 86400; days--; }
  hh = (unsigned)(tod / 3600);
  mm = (unsigned)((tod / 60) % 60);
  ss = (unsigned)(tod % 60);
  // civil-from-days
  int64_t z = days + 719468;
  int64_t era = (z >= 0 ? z : z - 146096) / 146097;
  unsigned doe = (unsigned)(z - era * 146097);
  unsigned yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
  int64_t yy = (int64_t)yoe + era * 400;
  unsigned doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
  unsigned mp = (5 * doy + 2) / 153;
  d = doy - (153 * mp + 2) / 5 + 1;
  m = mp < 10 ? mp + 3 : mp - 9;
  y = (unsigned)(yy + (m <= 2 ? 1 : 0));
}

int64_t clockParseHttpDate(const char* s) {
  if (!s) return 0;
  // IMF-fixdate: "Sun, 06 Nov 1994 08:49:37 GMT" (固定 29 字符)
  if (strlen(s) < 29) return 0;
  static const char* kMon[12] = {"Jan","Feb","Mar","Apr","May","Jun",
                                 "Jul","Aug","Sep","Oct","Nov","Dec"};
  auto dig2 = [&](int i) -> int {
    if (s[i] < '0' || s[i] > '9' || s[i + 1] < '0' || s[i + 1] > '9') return -1;
    return (s[i] - '0') * 10 + (s[i + 1] - '0');
  };
  if (s[3] != ',' || s[4] != ' ' || s[7] != ' ' || s[11] != ' ' ||
      s[16] != ' ' || s[19] != ':' || s[22] != ':')
    return 0;
  int day = dig2(5);
  int mon = 0;
  for (int i = 0; i < 12; i++)
    if (strncmp(s + 8, kMon[i], 3) == 0) mon = i + 1;
  int yHi = dig2(12), yLo = dig2(14);
  int hh = dig2(17), mm = dig2(20), ss = dig2(23);
  if (day < 0 || mon == 0 || yHi < 0 || yLo < 0 || hh < 0 || mm < 0 || ss < 0)
    return 0;
  if (strncmp(s + 26, "GMT", 3) != 0) return 0;
  unsigned y = (unsigned)(yHi * 100 + yLo);
  if (!clockDateTimeValid(y, (unsigned)mon, (unsigned)day,
                          (unsigned)hh, (unsigned)mm, (unsigned)ss))
    return 0;
  int64_t ep = daysFromCivil((int)y, (unsigned)mon, (unsigned)day) * 86400 +
               (int64_t)hh * 3600 + (int64_t)mm * 60 + ss;  // GMT = UTC
  return epochSane(ep) ? ep : 0;
}

#include <mutex>
static ClockState s_global;
static std::mutex s_globalMu;
void clockGlobalOfferGps(int64_t epochUtc, uint32_t monoMs, bool hasFix) {
  std::lock_guard<std::mutex> lk(s_globalMu);
  clockOfferGps(s_global, epochUtc, monoMs, hasFix);
}
void clockGlobalOfferNet(int64_t epochUtc, uint32_t monoMs) {
  std::lock_guard<std::mutex> lk(s_globalMu);
  clockOfferNet(s_global, epochUtc, monoMs);
}
int64_t clockGlobalNow(uint32_t monoMs, uint8_t* source, bool* calibrated) {
  std::lock_guard<std::mutex> lk(s_globalMu);
  if (source) *source = s_global.source;
  if (calibrated) *calibrated = clockCalibrated(s_global, monoMs);
  return clockNowUtc(s_global, monoMs);
}

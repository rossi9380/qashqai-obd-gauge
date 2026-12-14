// fix21b 主机测试: GPS/网络统一时钟源选择 (真实 clocksrc.cpp) + 源码检查。
// 用法: ./test_fix21b <gauge目录> <board目录>
#include <cstdio>
#include <cstring>
#include <string>
#include "clocksrc.h"  // P1-03: 靠 -I<gauge> 解析, 两种布局通用 (run_tests.sh 已带 -I)

static int g_pass = 0, g_fail = 0;
#define CHECK(cond, name) do { \
  if (cond) { g_pass++; } else { g_fail++; printf("FAIL: %s (line %d)\n", name, __LINE__); } \
} while (0)

static std::string readFile(const std::string& p) {
  FILE* f = fopen(p.c_str(), "rb");
  if (!f) return "";
  std::string s; char buf[4096]; size_t n;
  while ((n = fread(buf, 1, sizeof buf, f)) > 0) s.append(buf, n);
  fclose(f); return s;
}
static bool contains(const std::string& s, const char* sub) {
  return s.find(sub) != std::string::npos;
}

// 2026-12-13 16:54:37 北京时间 = UTC 08:54:37
static const int64_t kT0 = 1797152077LL;  // 由下方换算断言校验

int main(int argc, char** argv) {
  // ---- 换算 ----
  int64_t ep = clockBeijingToUtc(2026, 12, 13, 16, 54, 37);
  CHECK(ep == kT0, "beijing->utc epoch");
  unsigned y, mo, d, hh, mm, ss;
  clockUtcToBeijing(ep, y, mo, d, hh, mm, ss);
  CHECK(y == 2026 && mo == 12 && d == 13 && hh == 16 && mm == 54 && ss == 37,
        "utc->beijing roundtrip");
  // 跨日: 北京时间 2026-01-01 00:30 = UTC 2025-12-31 16:30
  int64_t ep2 = clockBeijingToUtc(2026, 1, 1, 0, 30, 0);
  clockUtcToBeijing(ep2, y, mo, d, hh, mm, ss);
  CHECK(y == 2026 && mo == 1 && d == 1 && hh == 0 && mm == 30, "cross-day roundtrip");
  // 闰年/非法日期/闰秒
  CHECK(clockBeijingToUtc(2024, 2, 29, 12, 0, 0) > 0, "leap day ok");
  CHECK(clockBeijingToUtc(2026, 2, 29, 12, 0, 0) == 0, "non-leap feb29 rejected");
  CHECK(clockBeijingToUtc(2026, 4, 31, 12, 0, 0) == 0, "apr31 rejected");
  CHECK(clockBeijingToUtc(2026, 12, 13, 23, 59, 60) == 0, "leap second rejected");
  CHECK(clockBeijingToUtc(2019, 12, 31, 23, 59, 59) == 0, "pre-2020 rejected");

  // ---- HTTP Date ----
  CHECK(clockParseHttpDate("Sun, 13 Dec 2026 08:54:37 GMT") == kT0, "http date parse");
  CHECK(clockParseHttpDate("Sun, 13 Dec 2026 08:54:37 UTC") == 0, "http date non-GMT rejected");
  CHECK(clockParseHttpDate("garbage") == 0, "http date garbage rejected");
  CHECK(clockParseHttpDate(nullptr) == 0, "http date null rejected");
  CHECK(clockParseHttpDate("Sun, 32 Dec 2026 08:54:37 GMT") == 0, "http date bad day rejected");

  // ---- 无源: 未校准显无效 ----
  ClockState s; clockReset(s);
  CHECK(clockNowUtc(s, 1000) == 0, "no source invalid");
  CHECK(!clockCalibrated(s, 1000), "no source uncalibrated");

  // ---- 先有网络 (没 GPS 用网络) ----
  CHECK(clockOfferNet(s, kT0, 1000), "net adopted first");
  CHECK(s.source == CLK_NET, "source net");
  CHECK(clockNowUtc(s, 61000) == kT0 + 60, "net clock advances");
  CHECK(clockCalibrated(s, 61000), "net calibrated fresh");

  // ---- GPS 无定位不抢新鲜网络 ----
  CHECK(!clockOfferGps(s, kT0 + 61, 62000, false), "gps nofix does not steal from net");
  CHECK(s.source == CLK_NET, "still net");

  // ---- GPS 有定位接管 (更准) ----
  CHECK(clockOfferGps(s, kT0 + 62, 63000, true), "gps fix takes over");
  CHECK(s.source == CLK_GPS, "source gps");

  // ---- GPS 新鲜时网络不抢 ----
  CHECK(!clockOfferNet(s, kT0 + 64, 65000), "net does not steal from fresh gps fix");
  CHECK(s.source == CLK_GPS, "still gps");

  // ---- GPS 断 >10 秒, 网络接管 (没 GPS 用网络) ----
  CHECK(clockOfferNet(s, kT0 + 80, 80000), "net takes over after gps stale");
  CHECK(s.source == CLK_NET, "source net again");

  // ---- 网络断, GPS 回来接管 (没网络用 GPS) ----
  CHECK(clockOfferGps(s, kT0 + 100, 100000, true), "gps takes over after net gap");
  CHECK(s.source == CLK_GPS, "source gps again");

  // ---- 两者都断: 自由运行 + 未校准标记, 不冻结 ----
  uint32_t later = 100000 + 3600000;  // 1 小时后
  CHECK(clockNowUtc(s, later) == kT0 + 100 + 3600, "free-run keeps advancing");
  CHECK(!clockCalibrated(s, later), "stale marked uncalibrated");

  // ---- 防倒退: 单笔慢样本不拨表 ----
  ClockState s2; clockReset(s2);
  clockOfferNet(s2, kT0, 0);
  CHECK(!clockOfferNet(s2, kT0 - 100, 1000), "net backward sample rejected");
  CHECK(clockNowUtc(s2, 1000) == kT0 + 1, "clock not moved back");
  // GPS 定位慢样本: 第一笔等确认, 第二笔一致才回拨
  CHECK(!clockOfferGps(s2, kT0 - 100, 2000, true), "gps backward first held");
  CHECK(clockNowUtc(s2, 2000) == kT0 + 2, "still not back");
  CHECK(clockOfferGps(s2, kT0 - 99, 3000, true), "gps backward confirmed adopted");
  CHECK(clockNowUtc(s2, 3000) == kT0 - 99, "clock corrected back by gps fix");
  // GPS 单笔坏样本后正常样本: pending 清除
  ClockState s3; clockReset(s3);
  clockOfferGps(s3, kT0, 0, true);
  CHECK(!clockOfferGps(s3, kT0 - 5000, 1000, true), "bad gps sample held");
  CHECK(clockOfferGps(s3, kT0 + 2, 2000, true), "normal gps resumes");
  CHECK(clockNowUtc(s3, 2000) == kT0 + 2, "bad sample did not poison");

  // ---- 坏 epoch 拒绝 ----
  ClockState s4; clockReset(s4);
  CHECK(!clockOfferNet(s4, 0, 0), "epoch 0 rejected");
  CHECK(!clockOfferGps(s4, 9999999999LL, 0, true), "far future rejected");
  CHECK(clockNowUtc(s4, 0) == 0, "still invalid after bad samples");

  // ---- 无定位 GPS 单独可用 (没网络时模块时钟也比 -- 强) ----
  ClockState s5; clockReset(s5);
  CHECK(clockOfferGps(s5, kT0, 0, false), "gps nofix alone adopted");
  CHECK(s5.source == CLK_GPS && clockCalibrated(s5, 5000), "gps nofix calibrated");
  // 之后网络来了接管无定位 GPS
  CHECK(clockOfferNet(s5, kT0 + 10, 10000), "net takes over nofix gps");
  CHECK(s5.source == CLK_NET, "net over nofix");

  // ---- 全局包装 ----
  clockGlobalOfferNet(kT0, 5000);
  uint8_t src = 0; bool calib = false;
  CHECK(clockGlobalNow(6000, &src, &calib) == kT0 + 1 && src == CLK_NET && calib,
        "global wrapper");

  // ---- 源码检查: 接线齐全 ----
  if (argc >= 3) {
    std::string gauge = argv[1], board = argv[2];
    std::string main = readFile(gauge + "/main.cpp");
    std::string net = readFile(gauge + "/netfetch.cpp");
    std::string ui = readFile(gauge + "/ui.cpp");
    std::string vb = readFile(gauge + "/vbpages.cpp");
    std::string xz = readFile(board + "/gauge_page_xiaozhi.cc");
    std::string data = readFile(gauge + "/data.h");
    CHECK(contains(main, "clockGlobalOfferGps"), "main feeds gps");
    CHECK(contains(main, "settimeofday"), "main calibrates system clock");
    CHECK(contains(main, "g_vd.clkHour >= 18"), "night follows unified clock");
    CHECK(contains(net, "esp_netif_sntp_init"), "netfetch SNTP");
    CHECK(contains(net, "clockParseHttpDate"), "netfetch HTTP Date");
    CHECK(contains(net, "clockGlobalOfferNet"), "netfetch feeds net");
    CHECK(contains(ui, "g_vd.clkValid"), "ui reads clk");
    CHECK(contains(vb, "g_vd.clkValid"), "vbpages reads clk");
    CHECK(contains(xz, "lunarStr(g_vd.clkYear"), "xiaozhi lunar follows clk");
    CHECK(contains(data, "clkCalibrated"), "data clk fields");
    // GPS 页/诊断保留原始 GPS (不被统一时钟覆盖)
    std::string diag = readFile(gauge + "/diagpage.cpp");
    CHECK(contains(diag, "g_vd.gpsTimeValid"), "diag keeps raw gps");
  }

  printf("test_fix21b: %d pass, %d fail\n", g_pass, g_fail);
  return g_fail ? 1 : 0;
}

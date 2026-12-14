// fix26 主机测试 (Claude fix25b 审计 P1-3/P1-4/P1-5, 2026-12-14)
//  P1-3 OBD 轮询提速: 按真实 obd.cpp 间隔表仿真新旧调度 (全支持最坏情形,
//       loop 15/25/48ms), 转速/车速刷新前后对比 + CAN 查询率上限。
//  P1-4 字库拉丁裁切: 真实 font_cjk.h/font_cjk_gray4.h, 窄字形右列无墨,
//       关键串宽 (km/h/RPM/DTC/MIL/°C) 不再半宽格。
//  P1-5 清码取消: 镜像确认状态机 (短按/长按1秒/切页取消, 横幅不在屏
//       不执行) + input.cpp 源码防漂移断言。
// 用法: g++ -std=c++17 -I<gauge> test_fix26.cc -o test_fix26
//       ./test_fix26 [gauge 源码目录]
#include <cstdio>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <cmath>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#ifndef PROGMEM
#define PROGMEM
#endif
#include "font_cjk.h"
#include "font_cjk_gray4.h"

static int g_pass = 0, g_fail = 0;
#define CHECK(cond, msg) do { \
  if (cond) { g_pass++; } \
  else { g_fail++; printf("FAIL: %s (line %d)\n", msg, __LINE__); } \
} while (0)

static std::string readFile(const std::string& path) {
  std::ifstream f(path);
  if (!f) return std::string();
  std::ostringstream ss;
  ss << f.rdbuf();
  return ss.str();
}
static bool contains(const std::string& hay, const std::string& needle) {
  return hay.find(needle) != std::string::npos;
}

// ---------- P1-3: 间隔表解析 (防硬编码漂移) ----------
// Mode01: s_defs 行 {0xXX, cvXxx, interval, ...}; UDS: {0xXXXX, 0x22/0x21,
// tx, rx, interval, kind, expLen}。
static std::vector<int> parsePidIntervals(const std::string& obd) {
  std::vector<int> iv;
  size_t s = obd.find("static PidDef2 s_defs[PID_N] = {");
  if (s == std::string::npos) return iv;
  size_t e = obd.find("};", s);
  std::string table = obd.substr(s, e - s);
  size_t pos = 0;
  while ((pos = table.find("{0x", pos)) != std::string::npos) {
    size_t end = table.find("}", pos);
    std::string entry = table.substr(pos, end - pos);
    // 字段: pid, conv, interval, ...
    size_t c1 = entry.find(",");
    size_t c2 = entry.find(",", c1 + 1);
    size_t c3 = entry.find(",", c2 + 1);
    iv.push_back(atoi(entry.substr(c2 + 1, c3 - c2 - 1).c_str()));
    pos = end + 1;
  }
  return iv;
}
static std::vector<int> parseUdsIntervals(const std::string& obd) {
  std::vector<int> iv;
  size_t s = obd.find("static const UdsDef s_uds[] = {");
  if (s == std::string::npos) return iv;
  size_t e = obd.find("};", s);
  std::string table = obd.substr(s, e - s);
  size_t pos = 0;
  while ((pos = table.find("{0x", pos)) != std::string::npos) {
    size_t end = table.find("}", pos);
    std::string entry = table.substr(pos, end - pos);
    std::vector<std::string> fields;
    size_t fpos = 0;
    while (true) {
      size_t comma = entry.find(",", fpos);
      if (comma == std::string::npos) { fields.push_back(entry.substr(fpos)); break; }
      fields.push_back(entry.substr(fpos, comma - fpos));
      fpos = comma + 1;
    }
    if (fields.size() >= 5) iv.push_back(atoi(fields[4].c_str()));
    pos = end + 1;
  }
  return iv;
}

// 修前间隔表 (fix25b 审计时点, 旧调度仿真基线; 与 git 历史/审计报告一致)
static const std::vector<int> kOldPidIv = {
  150,150,1000,500,300,1000,300,300,500,300,300,1000,
  1000,1000,1000,500,1000,1000,1000,5000,5000,1000,5000};
static const std::vector<int> kOldUdsIv = {
  1000,1000,1000,2000,2000,5000,5000,5000,5000,5000,2000,
  1000,2000,500,2000,2000,2000,5000,5000,5000,1000,5000};

struct SimResult {
  double rpmAvg = 0, spdAvg = 0, thrAvg = 0, queriesPerSec = 0;
  uint32_t rpmMax = 0, torqueMax = 0;
};

// 旧调度镜像: Mode01/UDS 严格交替, UDS 无到期整轮空转, Mode01 轮转首个到期。
static SimResult simOld(int loopMs, int durMs = 120000) {
  std::vector<uint32_t> plast(kOldPidIv.size(), 0), ulast(kOldUdsIv.size(), 0);
  std::vector<uint32_t> hits[24];
  std::vector<uint32_t> torqueHits;
  int pidx = 0, uidx = 0;
  bool altUds = false;
  long queries = 0;
  uint32_t t = 10000;
  while ((int)t < 10000 + durMs) {
    t += (uint32_t)loopMs;
    altUds = !altUds;
    if (altUds) {
      for (size_t n = 0; n < kOldUdsIv.size(); n++) {
        uidx = (uidx + 1) % (int)kOldUdsIv.size();
        if (t - ulast[uidx] < (uint32_t)kOldUdsIv[uidx]) continue;
        ulast[uidx] = t;
        queries++;
        if (uidx == 0) torqueHits.push_back(t);
        break;
      }
      continue;
    }
    for (size_t n = 0; n < kOldPidIv.size(); n++) {
      pidx = (pidx + 1) % (int)kOldPidIv.size();
      if (t - plast[pidx] < (uint32_t)kOldPidIv[pidx]) continue;
      plast[pidx] = t;
      queries++;
      hits[pidx].push_back(t);
      break;
    }
  }
  SimResult r;
  auto stats = [&](const std::vector<uint32_t>& h, double& avg, uint32_t& mx) {
    double sum = 0; int n = 0; mx = 0;
    for (size_t i = 1; i < h.size(); i++) {
      if (h[i - 1] < 20000) continue;  // 丢弃预热段
      uint32_t g = h[i] - h[i - 1];
      sum += g; n++;
      if (g > mx) mx = g;
    }
    avg = n ? sum / n : 0;
  };
  double dummy;
  stats(hits[0], r.rpmAvg, r.rpmMax);
  stats(hits[1], r.spdAvg, r.rpmMax);
  stats(hits[7], r.thrAvg, r.rpmMax);  // 节气门 P_THROTTLE idx7
  stats(hits[0], dummy, r.rpmMax);
  stats(torqueHits, dummy, r.torqueMax);
  r.queriesPerSec = queries / (durMs / 1000.0);
  return r;
}

// 新调度镜像 (与 obdTask fix26 逐行对应): 转速/车速到期优先 (逾期久者,
// 同逾期轮换), 其余慢 Mode01+UDS 按逾期比例选最逾期者, 每轮至多一查。
static SimResult simNew(const std::vector<int>& pidIv,
                        const std::vector<int>& udsIv, int loopMs,
                        int durMs = 120000) {
  std::vector<uint32_t> plast(pidIv.size(), 0), ulast(udsIv.size(), 0);
  std::vector<uint32_t> hits[24];
  std::vector<uint32_t> torqueHits;
  int lastFast = -1;
  long queries = 0;
  uint32_t t = 10000;
  while ((int)t < 10000 + durMs) {
    t += (uint32_t)loopMs;
    int fastIdx = -1;
    uint32_t fastOverdue = 0;
    const int kFast[2] = {0, 1};  // P_RPM, P_SPEED
    for (int i = 0; i < 2; i++) {
      int idx = kFast[i];
      if (t - plast[idx] < (uint32_t)pidIv[idx]) continue;
      uint32_t overdue = (t - plast[idx]) - (uint32_t)pidIv[idx];
      if (fastIdx < 0 || overdue > fastOverdue ||
          (overdue == fastOverdue && idx != lastFast)) {
        fastIdx = idx;
        fastOverdue = overdue;
      }
    }
    if (fastIdx >= 0) {
      lastFast = fastIdx;
      plast[fastIdx] = t;
      queries++;
      hits[fastIdx].push_back(t);
      continue;
    }
    int bestPid = -1, bestUds = -1;
    float bestRatio = 1.0f;
    for (size_t i = 2; i < pidIv.size(); i++) {
      if (t - plast[i] < (uint32_t)pidIv[i]) continue;
      float ratio = (float)(t - plast[i]) / (float)pidIv[i];
      if (ratio > bestRatio ||
          (ratio == bestRatio && bestPid < 0 && bestUds < 0)) {
        bestRatio = ratio; bestPid = (int)i; bestUds = -1;
      }
    }
    for (size_t i = 0; i < udsIv.size(); i++) {
      if (t - ulast[i] < (uint32_t)udsIv[i]) continue;
      float ratio = (float)(t - ulast[i]) / (float)udsIv[i];
      if (ratio > bestRatio) {
        bestRatio = ratio; bestUds = (int)i; bestPid = -1;
      }
    }
    if (bestPid >= 0) {
      plast[bestPid] = t;
      queries++;
      hits[bestPid].push_back(t);
    } else if (bestUds >= 0) {
      ulast[bestUds] = t;
      queries++;
      if (bestUds == 0) torqueHits.push_back(t);
    }
  }
  SimResult r;
  auto stats = [&](const std::vector<uint32_t>& h, double& avg, uint32_t& mx) {
    double sum = 0; int n = 0; mx = 0;
    for (size_t i = 1; i < h.size(); i++) {
      if (h[i - 1] < 20000) continue;
      uint32_t g = h[i] - h[i - 1];
      sum += g; n++;
      if (g > mx) mx = g;
    }
    avg = n ? sum / n : 0;
  };
  double dummy;
  uint32_t mx = 0;
  stats(hits[0], r.rpmAvg, r.rpmMax);
  stats(hits[1], r.spdAvg, mx);
  if (mx > r.rpmMax) r.rpmMax = mx;
  stats(hits[7], r.thrAvg, mx);
  stats(torqueHits, dummy, r.torqueMax);
  r.queriesPerSec = queries / (durMs / 1000.0);
  return r;
}

// ---------- P1-5: 清码确认镜像 (与 input.cpp fix26 对应) ----------
struct ClearArmSim {
  uint32_t armMs = 0;
  uint8_t armPage = 0;
  bool banner = false;       // 确认横幅在屏
  bool bannerSuppressed = false;  // 60 秒确认抑制期
  int clears = 0;
  void cancel() { armMs = 0; }
  void shortPress() { cancel(); banner = false; }
  void long1() { cancel(); banner = false; }
  void pageChange(uint8_t p) { page = p; }  // 串口/语音切页不走按钮
  uint8_t page = 0;
  void long3(uint32_t now) {
    if (armMs == 0 || now - armMs > 10000 || !banner || page != armPage) {
      banner = !bannerSuppressed;
      if (!banner) { cancel(); return; }
      armMs = now;
      armPage = page;
      return;
    }
    armMs = 0;
    clears++;
  }
};

// ---------- P1-4: 字库检查 ----------
static const CjkGlyph* findGlyph(const CjkFont& f, uint32_t cp) {
  for (int i = 0; i < f.count; i++)
    if (f.glyphs[i].cp == cp) return &f.glyphs[i];
  return nullptr;
}
static int strWidth(const CjkFont& f, const char* s) {
  int w = 0;
  const unsigned char* p = (const unsigned char*)s;
  while (*p) {
    uint32_t cp;
    if (*p < 0x80) { cp = *p++; }
    else if ((*p & 0xE0) == 0xC0) { cp = ((*p & 0x1F) << 6) | (p[1] & 0x3F); p += 2; }
    else { cp = ((*p & 0x0F) << 12) | ((p[1] & 0x3F) << 6) | (p[2] & 0x3F); p += 3; }
    const CjkGlyph* g = findGlyph(f, cp);
    w += g ? g->w : f.size / 2;
  }
  return w;
}

int main(int argc, char** argv) {
  std::string gauge = argc > 1 ? argv[1]
                               : "../main/boards/es3n28p-gauge/gauge";
  std::string obd = readFile(gauge + "/obd.cpp");
  std::string input = readFile(gauge + "/input.cpp");
  CHECK(!obd.empty(), "read obd.cpp");
  CHECK(!input.empty(), "read input.cpp");

  // ===== P1-3 调度仿真 =====
  std::vector<int> pidIv = parsePidIntervals(obd);
  std::vector<int> udsIv = parseUdsIntervals(obd);
  CHECK(pidIv.size() == 23, "p13: parsed 23 Mode01 intervals");
  CHECK(udsIv.size() == 22, "p13: parsed 22 UDS intervals");
  if (pidIv.size() == 23 && udsIv.size() == 22) {
    CHECK(pidIv[0] == 150 && pidIv[1] == 150, "p13: rpm/speed interval 150ms");
    double demand = 0;
    for (int v : pidIv) demand += 1000.0 / v;
    for (int v : udsIv) demand += 1000.0 / v;
    printf("  [p13] total demand %.1f q/s (all-supported worst case)\n", demand);
    CHECK(demand < 52.0, "p13: total demand reduced from 58.9 to <52 q/s");
    const int loops[3] = {15, 25, 48};
    for (int li = 0; li < 3; li++) {
      int loop = loops[li];
      SimResult o = simOld(loop);
      SimResult n = simNew(pidIv, udsIv, loop);
      printf("  [p13] loop %dms: rpm avg %.0f->%.0f max %u, spd avg %.0f->%.0f, "
             "thr %.0f->%.0f, torqueMax %u->%u, q/s %.1f->%.1f\n",
             loop, o.rpmAvg, n.rpmAvg, n.rpmMax, o.spdAvg, n.spdAvg,
             o.thrAvg, n.thrAvg, o.torqueMax, n.torqueMax,
             o.queriesPerSec, n.queriesPerSec);
      // 转速/车速: 设定 150ms, 实际平均不超 150+一轮 loop, 最大不超 150+2轮
      CHECK(n.rpmAvg <= 150 + loop, "p13: rpm avg refresh within 150+loop");
      CHECK(n.spdAvg <= 150 + loop, "p13: speed avg refresh within 150+loop");
      CHECK(n.rpmMax <= (uint32_t)(150 + 2 * loop),
            "p13: rpm/speed max gap within 150+2*loop");
      CHECK(n.rpmAvg < o.rpmAvg, "p13: rpm faster than old scheduler");
      // CAN 负载: 每轮至多一查, 查询率不超 loop 供给 (500kbps 下
      // 40 q/s * 2 帧 * ~130bit = 2.1% 总线, 不超负载)
      CHECK(n.queriesPerSec <= 1000.0 / loop + 0.5,
            "p13: query rate capped by loop rate (1 query/loop)");
      // 真扭矩新鲜门限 5000ms
      CHECK(n.torqueMax < 5000, "p13: real torque max gap < 5000ms fresh gate");
    }
    // 25ms loop 下节气门 (300ms 设定) 不被慢项拖垮
    SimResult n25 = simNew(pidIv, udsIv, 25);
    CHECK(n25.thrAvg < 600, "p13: throttle avg <600ms at 25ms loop");
  }
  CHECK(contains(obd, "const int kFast[2] = {P_RPM, P_SPEED};"),
        "p13 source: fast priority present");
  CHECK(!contains(obd, "altUds"), "p13 source: strict alternation removed");
  CHECK(contains(obd, "static bool udsEligible(int idx, uint32_t now)"),
        "p13 source: uds eligibility split");

  // ===== P1-5 清码取消 =====
  {
    ClearArmSim s;
    s.long3(1000);            // 第一次长按: 武装+横幅
    CHECK(s.clears == 0 && s.armMs == 1000, "p15: first long3 arms only");
    s.shortPress();           // 短按关横幅 = 取消
    s.long3(3000);            // 10 秒内再长按: 只能重新武装, 不清
    CHECK(s.clears == 0, "p15: short-press cancel, re-long3 does not clear");
    s.long3(6000);            // 横幅在屏 + 窗口内: 真清
    CHECK(s.clears == 1, "p15: second long3 with banner clears");
  }
  {
    ClearArmSim s;
    s.long3(1000);
    s.long1();                // 长按 1 秒取消
    s.long3(3000);
    CHECK(s.clears == 0, "p15: long1 cancel, re-long3 does not clear");
  }
  {
    ClearArmSim s;
    s.page = 2;
    s.long3(1000);
    s.pageChange(3);          // 串口/语音切页
    s.long3(3000);
    CHECK(s.clears == 0, "p15: page change cancel, re-long3 does not clear");
  }
  {
    ClearArmSim s;
    s.long3(1000);
    s.banner = false;         // 横幅被其他告警顶掉/过期
    s.long3(3000);
    CHECK(s.clears == 0, "p15: banner gone, long3 re-arms instead of clearing");
  }
  {
    ClearArmSim s;
    s.bannerSuppressed = true;  // 60 秒确认抑制期
    s.long3(1000);
    CHECK(s.armMs == 0, "p15: suppressed banner does not arm");
    s.bannerSuppressed = false;
    s.long3(3000);
    CHECK(s.clears == 0 && s.armMs == 3000,
          "p15: after suppression, first long3 only arms");
  }
  {
    ClearArmSim s;
    s.long3(1000);
    s.long3(12000);           // 超 10 秒窗口
    CHECK(s.clears == 0, "p15: expired window re-arms, does not clear");
  }
  CHECK(contains(input, "static void clearArmCancel()"),
        "p15 source: clearArmCancel exists");
  CHECK(contains(input, "g_page != s_clearArmPage"),
        "p15 source: page-change guard in actLong3");
  CHECK(contains(input, "!uiAlertActive()"),
        "p15 source: banner-on-screen guard in actLong3");
  // actShort/actLong1/actNextPage 三处都清零
  int cancels = 0;
  size_t pos = 0;
  while ((pos = input.find("clearArmCancel();", pos)) != std::string::npos) {
    cancels++;
    pos += 16;
  }
  CHECK(cancels >= 5, "p15 source: cancel called from short/long1/page/listen/nodtc");

  // ===== P1-4 字库 =====
  const CjkFont* fonts[4] = {&FONT_CJK_9, &FONT_CJK_12, &FONT_CJK_16,
                             &FONT_CJK_24};
  for (int fi = 0; fi < 4; fi++) {
    const CjkFont& f = *fonts[fi];
    CHECK(f.count == 1463, "p14: glyph count unchanged 1463");
    // 窄字形 (cp<0x2E80) 右列无墨 = 未被裁切
    bool rightClear = true;
    int narrow = 0;
    for (int i = 0; i < f.count; i++) {
      const CjkGlyph& g = f.glyphs[i];
      if (g.cp >= 0x2E80) continue;
      narrow++;
      for (int y = 0; y < f.size; y++) {
        int bit = y * g.w + (g.w - 1);
        if (f.data[g.off + bit / 8] & (0x80 >> (bit % 8))) rightClear = false;
      }
    }
    CHECK(narrow == 131, "p14: 131 narrow glyphs");
    CHECK(rightClear, "p14: narrow glyphs right column ink-free (no clipping)");
    // 关键宽字形不再半宽格
    const CjkGlyph* gm = findGlyph(f, 'm');
    const CjkGlyph* gM = findGlyph(f, 'M');
    const CjkGlyph* gD = findGlyph(f, 'D');
    CHECK(gm && gm->w > (f.size + 1) / 2, "p14: 'm' wider than half cell");
    CHECK(gM && gM->w > (f.size + 1) / 2, "p14: 'M' wider than half cell");
    CHECK(gD && gD->w > (f.size + 1) / 2, "p14: 'D' wider than half cell");
  }
  // 12px 关键串宽: 旧半宽格 km/h=24 RPM=18 DTC=18 MIL=18
  printf("  [p14] 12px widths km/h=%d RPM=%d DTC=%d MIL=%d degC=%d L/100km=%d\n",
         strWidth(FONT_CJK_12, "km/h"), strWidth(FONT_CJK_12, "RPM"),
         strWidth(FONT_CJK_12, "DTC"), strWidth(FONT_CJK_12, "MIL"),
         strWidth(FONT_CJK_12, "\xC2\xB0" "C"),
         strWidth(FONT_CJK_9, "L/100km"));
  CHECK(strWidth(FONT_CJK_12, "km/h") > 24, "p14: km/h wider than old 24px cell sum");
  CHECK(strWidth(FONT_CJK_12, "RPM") > 18, "p14: RPM wider than old 18px");
  CHECK(strWidth(FONT_CJK_12, "DTC") > 18, "p14: DTC wider than old 18px");
  // 灰度库窄字形右列 alpha=0
  {
    bool rightClear = true;
    for (int i = 0; i < FONT_GRAY4_16.count; i++) {
      const CjkGlyph4& g = FONT_GRAY4_16.glyphs[i];
      if (g.cp >= 0x2E80 || g.cp == 0x2103) continue;  // ℃ 全宽顶格非裁切
      for (int y = 0; y < 16; y++) {
        int bit = y * g.w + (g.w - 1);
        uint8_t b = FONT_GRAY4_16.data[g.off + bit / 2];
        uint8_t a = (bit % 2 == 0) ? (b >> 4) : (b & 0x0F);
        if (a != 0) rightClear = false;
      }
    }
    CHECK(FONT_GRAY4_16.count == 279, "p14: gray4 count 279 (277+fix26 ren/que)");
    CHECK(rightClear, "p14: gray4 narrow right column alpha=0");
  }

  printf("test_fix26: %d pass, %d fail\n", g_pass, g_fail);
  return g_fail ? 1 : 0;
}

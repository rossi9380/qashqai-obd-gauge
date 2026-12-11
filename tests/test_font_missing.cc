// 48 号报告：灰度缺字计数器分支主机测试（动态缺字发现能力）
// 用法：g++ -std=c++17 test_font_missing.cc -o test_font_missing && ./test_font_missing
// 目的：确认 43 号缺字机制（占位框 + 计数器 + 首次出现打一行）在调试构建中能发现
//   动态缺字（运行时拼接、网络天气、城市名等），且不关闭动态缺字检测。
// 方法：把 ui.cpp drawCjkSprGray4 的缺字分支与正常分支逐行复刻（同款 mix565、
//   同款占位框几何、同款 16 槽已报告码点集合去重逻辑），用模拟 320x240 帧缓冲
//   与内存日志驱动，字库用真实 font_cjk_gray4.h。固件内同款代码的存在性由
//   test_font_exp §6/§14 源码断言验证；本测试验证分支逻辑本身。
// 注意：本测试复刻分支逻辑，不编译 ui.cpp（其余固件依赖过重）；报告中如实说明。
#include <cstdio>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

#ifndef PROGMEM
#define PROGMEM
#endif
#include "font_cjk_gray4.h"

static int g_pass = 0, g_fail = 0;
#define CHECK(cond, msg) \
  do { if (cond) { g_pass++; } \
       else { g_fail++; printf("FAIL: %s (line %d)\n", msg, __LINE__); } } while (0)

// ---- 与 ui.cpp 同款 ----
static uint32_t utf8Next(const char*& p) {
  uint8_t c = (uint8_t)*p;
  if (c == 0) return 0;
  if (c < 0x80) { p++; return c; }
  if ((c & 0xE0) == 0xC0) { uint32_t cp = (c & 0x1F) << 6; p++; cp |= ((uint8_t)*p & 0x3F); p++; return cp; }
  if ((c & 0xF0) == 0xE0) { uint32_t cp = (c & 0x0F) << 12; p++; cp |= ((uint8_t)*p & 0x3F) << 6; p++; cp |= ((uint8_t)*p & 0x3F); p++; return cp; }
  if ((c & 0xF0) == 0xF0) { uint32_t cp = (c & 0x07) << 18; p++; cp |= ((uint8_t)*p & 0x3F) << 12; p++; cp |= ((uint8_t)*p & 0x3F) << 6; p++; cp |= ((uint8_t)*p & 0x3F); p++; return cp; }
  p++; return 0xFFFD;
}
static const CjkGlyph4* cjkFind4(const CjkFont4& f, uint32_t cp) {
  int lo = 0, hi = (int)f.count - 1;
  while (lo <= hi) {
    int mid = (lo + hi) / 2;
    if (f.glyphs[mid].cp == cp) return &f.glyphs[mid];
    if (f.glyphs[mid].cp < cp) lo = mid + 1; else hi = mid - 1;
  }
  return nullptr;
}
static uint16_t mix565(uint16_t a, uint16_t b, uint8_t t) {
  uint8_t ar = (a >> 11) & 0x1F, ag = (a >> 5) & 0x3F, ab = a & 0x1F;
  uint8_t br = (b >> 11) & 0x1F, bg = (b >> 5) & 0x3F, bb = b & 0x1F;
  uint8_t r = (uint8_t)((ar * t + br * (255 - t)) / 255);
  uint8_t g = (uint8_t)((ag * t + bg * (255 - t)) / 255);
  uint8_t bl = (uint8_t)((ab * t + bb * (255 - t)) / 255);
  return (uint16_t)((r << 11) | (g << 5) | bl);
}

// ---- 模拟目标与日志 ----
struct MockTarget {
  std::vector<uint16_t> fb;
  MockTarget() : fb(320 * 240, 0) {}
  void fill(uint16_t c) { for (auto& p : fb) p = c; }
  uint16_t readDst(int x, int y) const {
    if (x < 0 || x >= 320 || y < 0 || y >= 240) return 0;
    return fb[y * 320 + x];
  }
  void drawPixel(int x, int y, uint16_t color) {
    if (x < 0 || x >= 320 || y < 0 || y >= 240) return;
    fb[y * 320 + x] = color;
  }
  uint16_t at(int x, int y) const { return fb[y * 320 + x]; }
};
static std::vector<std::string> g_log;
static uint32_t g_gray4MissingCount = 0;
static uint32_t g_gray4MissingDistinct = 0;  // 49 号 C：不同缺字码点数

// ui.cpp drawCjkSprGray4 的逐行复刻（含缺字分支；正常分支同款解码/混色）
static void drawCjkSprGray4(MockTarget& t, int x, int y, const char* str,
                            const CjkFont4& f, uint16_t color) {
  const char* p = str;
  int cx = x;
  while (*p) {
    uint32_t cp = utf8Next(p);
    const CjkGlyph4* g = cjkFind4(f, cp);
    if (!g) {
      int w = f.size / 2;
      for (int xx = 0; xx < w; xx++) {
        t.drawPixel(cx + xx, y, color);
        t.drawPixel(cx + xx, y + (int)f.size - 1, color);
      }
      for (int yy = 0; yy < (int)f.size; yy++) {
        t.drawPixel(cx, y + yy, color);
        t.drawPixel(cx + w - 1, y + yy, color);
      }
      ++g_gray4MissingCount;
      // 49 号 C：16 槽已报告码点集合（与 ui.cpp 同款）
      static uint32_t s_gray4MissingSeen[16] = {0};
      static uint8_t s_gray4MissingSeenN = 0;
      static bool s_gray4MissingSetFullLogged = false;
      bool seen = false;
      for (uint8_t i = 0; i < s_gray4MissingSeenN; i++) {
        if (s_gray4MissingSeen[i] == cp) { seen = true; break; }
      }
      if (!seen) {
        if (s_gray4MissingSeenN < 16) {
          s_gray4MissingSeen[s_gray4MissingSeenN++] = cp;
          ++g_gray4MissingDistinct;
          char buf[128];
          snprintf(buf, sizeof buf, "[FONT4] missing U+%04X at (%d,%d) count=%lu",
                   (unsigned)cp, cx, y, (unsigned long)g_gray4MissingCount);
          g_log.emplace_back(buf);
        } else if (!s_gray4MissingSetFullLogged) {
          s_gray4MissingSetFullLogged = true;
          char buf[128];
          snprintf(buf, sizeof buf, "[FONT4] missing set full (16 distinct), count=%lu",
                   (unsigned long)g_gray4MissingCount);
          g_log.emplace_back(buf);
        }
      }
      cx += w;
      continue;
    }
    for (int yy = 0; yy < (int)f.size; yy++) {
      for (int xx = 0; xx < g->w; xx++) {
        int bit = yy * g->w + xx;
        uint8_t byte = f.data[g->off + bit / 2];
        uint8_t a = (bit % 2 == 0) ? (byte >> 4) : (byte & 0x0F);
        if (a == 0) continue;
        if (a == 15) { t.drawPixel(cx + xx, y + yy, color); continue; }
        uint16_t dst = t.readDst(cx + xx, y + yy);
        t.drawPixel(cx + xx, y + yy, mix565(color, dst, (uint8_t)(a * 17)));
      }
    }
    cx += g->w;
  }
}

int main() {
  MockTarget t;
  const uint16_t FG = 0xFFFF, BG = 0x0000;
  // 0. 前提：测试用缺字确实不在库（龍/龜/龘皆不在 268 字库）
  CHECK(cjkFind4(FONT_GRAY4_16, 0x9F8D) == nullptr, "pre: U+9F8D not in library");
  CHECK(cjkFind4(FONT_GRAY4_16, 0x9F9C) == nullptr, "pre: U+9F9C not in library");
  CHECK(cjkFind4(FONT_GRAY4_16, 0x9F98) == nullptr, "pre: U+9F98 not in library");
  CHECK(g_gray4MissingCount == 0, "pre: missing counter starts at 0");

  // 1. 单个缺字：占位框 + 计数 + 首次日志
  t.fill(BG);
  drawCjkSprGray4(t, 10, 20, "龍", FONT_GRAY4_16, FG);
  CHECK(g_gray4MissingCount == 1, "missing char increments counter to 1");
  CHECK(g_log.size() == 1, "missing char logs once");
  CHECK(g_log.size() == 1 && g_log[0].find("U+9F8D") != std::string::npos &&
        g_log[0].find("(10,20)") != std::string::npos,
        "log reports codepoint and position");
  // 占位框：8x16 空心矩形（上/下边满行，左/右列满列，内部空白）
  {
    bool top = true, bot = true, left = true, right = true, innerEmpty = true;
    for (int xx = 0; xx < 8; xx++) {
      if (t.at(10 + xx, 20) != FG) top = false;
      if (t.at(10 + xx, 35) != FG) bot = false;
    }
    for (int yy = 0; yy < 16; yy++) {
      if (t.at(10, 20 + yy) != FG) left = false;
      if (t.at(17, 20 + yy) != FG) right = false;
    }
    for (int yy = 1; yy < 15; yy++)
      for (int xx = 1; xx < 7; xx++)
        if (t.at(10 + xx, 20 + yy) != BG) innerEmpty = false;
    CHECK(top && bot && left && right, "placeholder box outline drawn");
    CHECK(innerEmpty, "placeholder box interior empty");
  }

  // 2. 同一缺字再画：计数 +1，日志不重复
  drawCjkSprGray4(t, 30, 20, "龍", FONT_GRAY4_16, FG);
  CHECK(g_gray4MissingCount == 2, "same missing char increments counter again");
  CHECK(g_log.size() == 1, "same missing char does not log again");

  // 3. 不同缺字：计数 +1，日志新增一行
  drawCjkSprGray4(t, 50, 20, "龜", FONT_GRAY4_16, FG);
  CHECK(g_gray4MissingCount == 3, "different missing char increments counter");
  CHECK(g_log.size() == 2, "different missing char logs a new line");
  CHECK(g_log.size() == 2 && g_log[1].find("U+9F9C") != std::string::npos,
        "second log reports new codepoint");

  // 4. 在库字正常绘制，计数不动
  t.fill(BG);
  uint32_t before = g_gray4MissingCount;
  drawCjkSprGray4(t, 10, 20, "水温", FONT_GRAY4_16, FG);
  CHECK(g_gray4MissingCount == before, "present chars do not touch counter");
  int ink = 0;
  for (int yy = 0; yy < 16; yy++)
    for (int xx = 0; xx < 32; xx++)
      if (t.at(10 + xx, 20 + yy) != BG) ink++;
  CHECK(ink > 100, "present chars draw real ink");

  // 5. 空格是合法字形：只占位不落墨、不计数、不打日志
  t.fill(BG);
  before = g_gray4MissingCount;
  size_t logBefore = g_log.size();
  drawCjkSprGray4(t, 10, 20, "水 温", FONT_GRAY4_16, FG);
  CHECK(g_gray4MissingCount == before, "space does not increment counter");
  CHECK(g_log.size() == logBefore, "space does not log");
  {
    bool gapEmpty = true;
    for (int yy = 0; yy < 16; yy++)
      for (int xx = 0; xx < 8; xx++)
        if (t.at(26 + xx, 20 + yy) != BG) gapEmpty = false;
    CHECK(gapEmpty, "space advances 8px without ink");
  }

  // 6. 动态串场景：混排串含缺字时计数器能发现
  //   (a) 天气状况若某天返回库外字（如“霾” U+973E 不在库）；
  //   (b) 城市名若返回库外字（如“龍野市”三字皆不在库）。
  CHECK(cjkFind4(FONT_GRAY4_16, 0x973E) == nullptr, "pre: U+973E not in library");
  CHECK(cjkFind4(FONT_GRAY4_16, 0x91CE) == nullptr, "pre: U+91CE not in library");
  CHECK(cjkFind4(FONT_GRAY4_16, 0x5E02) == nullptr, "pre: U+5E02 not in library");
  t.fill(BG);
  before = g_gray4MissingCount;
  drawCjkSprGray4(t, 10, 20, "霾", FONT_GRAY4_16, FG);
  CHECK(g_gray4MissingCount == before + 1, "dynamic weather char discovered by counter");
  drawCjkSprGray4(t, 10, 40, "龍野市", FONT_GRAY4_16, FG);
  // 龍/野/市皆不在库，各 +1，共 +3；累计 +4
  CHECK(g_gray4MissingCount == before + 4, "dynamic city name missing chars discovered");

  // 7. 交替缺字 A/B/A：49 号 C 改为 16 槽已报告集合——同一码点只在首次出现打
  //   一行，交替出现不再各打一行（43 号单槽机制已替换，见 §8 前后对照）。
  {
    size_t n0 = g_log.size();
    uint32_t c0 = g_gray4MissingCount;
    drawCjkSprGray4(t, 10, 60, "龍", FONT_GRAY4_16, FG);
    drawCjkSprGray4(t, 10, 80, "龜", FONT_GRAY4_16, FG);
    drawCjkSprGray4(t, 10, 100, "龍", FONT_GRAY4_16, FG);
    CHECK(g_gray4MissingCount == c0 + 3, "alternating missing chars still counted each time");
    CHECK(g_log.size() == n0, "alternating missing chars do not log again (already reported)");
    CHECK(g_gray4MissingDistinct == 5, "distinct count unchanged by repeats (5 so far)");
  }

  // 8. 集合容量：再引入 11 个不同缺字填满 16 槽，第 17 个不同缺字只计数、
  //   不再逐个打日志，并一次性提示集合已满；重复画第 17 个也不再打日志。
  {
    // 从 U+9F80 起扫描库外码点，取 12 个（11 个填满 + 1 个溢出）
    std::vector<uint32_t> extra;
    for (uint32_t cp = 0x9F80; cp < 0xA000 && extra.size() < 12; cp++) {
      if (cjkFind4(FONT_GRAY4_16, cp) == nullptr) extra.push_back(cp);
    }
    CHECK(extra.size() == 12, "pre: found 12 distinct missing codepoints for set-full test");
    auto utf8Encode = [](uint32_t cp, char* out) {
      if (cp < 0x80) { out[0] = (char)cp; out[1] = 0; }
      else if (cp < 0x800) {
        out[0] = (char)(0xC0 | (cp >> 6)); out[1] = (char)(0x80 | (cp & 0x3F)); out[2] = 0;
      } else {
        out[0] = (char)(0xE0 | (cp >> 12)); out[1] = (char)(0x80 | ((cp >> 6) & 0x3F));
        out[2] = (char)(0x80 | (cp & 0x3F)); out[3] = 0;
      }
    };
    size_t n0 = g_log.size();
    uint32_t c0 = g_gray4MissingCount;
    char buf[8];
    for (size_t i = 0; i < 11; i++) {
      utf8Encode(extra[i], buf);
      drawCjkSprGray4(t, 10, 120, buf, FONT_GRAY4_16, FG);
    }
    CHECK(g_gray4MissingCount == c0 + 11, "11 new distinct missing chars counted");
    CHECK(g_gray4MissingDistinct == 16, "distinct count reaches 16 (set full)");
    CHECK(g_log.size() == n0 + 11, "each of the 11 new distinct chars logs once");
    // 第 17 个不同缺字：计数 +1，不同数不动，只多一行集合已满提示，不报该码点
    utf8Encode(extra[11], buf);
    drawCjkSprGray4(t, 10, 140, buf, FONT_GRAY4_16, FG);
    CHECK(g_gray4MissingCount == c0 + 12, "17th distinct missing char still counted");
    CHECK(g_gray4MissingDistinct == 16, "distinct count stays 16 when set is full");
    CHECK(g_log.size() == n0 + 12, "17th distinct char adds only the set-full notice");
    CHECK(g_log.back().find("set full") != std::string::npos,
          "set-full notice logged once");
    char cpHex[16];
    snprintf(cpHex, sizeof cpHex, "U+%04X", (unsigned)extra[11]);
    CHECK(g_log.back().find(cpHex) == std::string::npos,
          "set-full notice does not report the overflow codepoint");
    // 再画第 17 个：计数 +1，日志一行不增
    drawCjkSprGray4(t, 10, 160, buf, FONT_GRAY4_16, FG);
    CHECK(g_gray4MissingCount == c0 + 13, "overflow char repeat still counted");
    CHECK(g_log.size() == n0 + 12, "overflow char repeat does not log again");
    size_t fullNotices = 0;
    for (const auto& l : g_log)
      if (l.find("set full") != std::string::npos) fullNotices++;
    CHECK(fullNotices == 1, "set-full notice appears exactly once");
  }

  printf("font_missing: %d passed, %d failed (final count=%lu, distinct=%lu, log lines=%zu)\n",
         g_pass, g_fail, (unsigned long)g_gray4MissingCount,
         (unsigned long)g_gray4MissingDistinct, g_log.size());
  return g_fail ? 1 : 0;
}

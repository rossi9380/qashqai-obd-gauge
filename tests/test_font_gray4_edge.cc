// 49 号报告：灰度字库边界验证 A（奇数宽度/nibble 边界）+ B（极限字符串宽度与裁剪）
// 用法：g++ -std=c++17 -I<gauge> test_font_gray4_edge.cc -o test_font_gray4_edge && ./test_font_gray4_edge
// 方法：ui.cpp drawCjkSprGray4 解码循环的逐行复刻（同款 bit/2 取字节、bit%2 选
//   nibble、同款占位框、同款 16 槽缺字集合），模拟 320x240 帧缓冲驱动；
//   字库用真实 font_cjk_gray4.h。固件内同款代码的存在性由 test_font_exp
//   §6/§14 源码断言验证；本测试验证解码与绘制逻辑本身。
// A：生产字库格式约束（宽只 8/16，全偶数）+ 解码器字节/nibble 访问边界 +
//    奇数宽度合成字形（生产字库无奇数宽，不为测试引入生产字形，只验解码器）。
// B：底栏真实几何下的极限串——最长标签、ASCII 与中文混排、数值短↔长恢复、
//    缺字占位框在串中间、末字贴近右边缘；查实际 ink 包围盒，不只看 advance。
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
#define VB_RGB(r, g, b) (uint16_t)(((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3))
static const uint16_t VB_FOOTBG = VB_RGB(22, 25, 30);  // 底栏底（vbpages.cpp 同款）

struct MockTarget {
  std::vector<uint16_t> fb;
  MockTarget() : fb(320 * 240, 0) {}
  void fill(uint16_t c) { for (auto& p : fb) p = c; }
  uint16_t readDst(int x, int y) const {
    if (x < 0 || x >= 320 || y < 0 || y >= 240) return 0;
    return fb[y * 320 + x];
  }
  void drawPixel(int x, int y, uint16_t color) {  // 同款裁剪：屏外丢弃
    if (x < 0 || x >= 320 || y < 0 || y >= 240) return;
    fb[y * 320 + x] = color;
  }
  uint16_t at(int x, int y) const { return fb[y * 320 + x]; }
};
static std::vector<std::string> g_log;
static uint32_t g_gray4MissingCount = 0;
static uint32_t g_gray4MissingDistinct = 0;

// ---- 访问仪表：解码循环每次读字节时记录字节下标（验越界） ----
static std::vector<int> g_accessed;  // 本次解码访问过的 data 下标（可重复）
static bool g_instrument = false;

// ui.cpp drawCjkSprGray4 的逐行复刻（49 号 C 缺字集合版）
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
        if (g_instrument) g_accessed.push_back((int)(g->off + bit / 2));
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

// 统计某矩形内非底色像素数与 ink 包围盒
static int inkCount(const MockTarget& t, int x0, int y0, int x1, int y1, uint16_t bg) {
  int n = 0;
  for (int y = y0; y <= y1; y++)
    for (int x = x0; x <= x1; x++)
      if (t.at(x, y) != bg) n++;
  return n;
}
static bool inkBBox(const MockTarget& t, int x0, int y0, int x1, int y1, uint16_t bg,
                    int& bx0, int& by0, int& bx1, int& by1) {
  bx0 = 9999; by0 = 9999; bx1 = -1; by1 = -1;
  for (int y = y0; y <= y1; y++)
    for (int x = x0; x <= x1; x++)
      if (t.at(x, y) != bg) {
        if (x < bx0) bx0 = x; if (x > bx1) bx1 = x;
        if (y < by0) by0 = y; if (y > by1) by1 = y;
      }
  return bx1 >= 0;
}

int main() {
  MockTarget t;
  const uint16_t FG = 0xFFFF, BG = VB_FOOTBG;

  // ================= A. 奇数宽度 / nibble 边界 =================
  // A1. 生产字库格式约束 (fix26 P1-4 更新): 宽字形 16, 窄字形按真实
  // advance (奇偶均可, 如 m=16/M=14/k=10/°=7); 窄字形右列 alpha 必须
  // 为 0 (旧半宽格 w=8 把右半笔画裁掉, 右缘 alpha=15 即裁切证据)。
  {
    bool widthsOk = true, rightClear = true;
    for (int i = 0; i < (int)FONT_GRAY4_16.count; i++) {
      const CjkGlyph4& g = FONT_GRAY4_16.glyphs[i];
      if (g.w < 1 || g.w > 16) widthsOk = false;
      if (g.cp < 0x2E80 && g.cp != 0x2103) {  // ℃ 全宽符号墨迹顶格, 非裁切
        for (int y = 0; y < 16; y++) {
          int bit = y * g.w + (g.w - 1);
          uint8_t b = FONT_GRAY4_16.data[g.off + bit / 2];
          uint8_t a = (bit % 2 == 0) ? (b >> 4) : (b & 0x0F);
          if (a != 0) rightClear = false;
        }
      }
    }
    CHECK(widthsOk, "A1: all production glyph widths within 1..16");
    CHECK(rightClear, "A1: narrow glyphs right column alpha=0 (no right clipping, fix26)");
    printf("A1: narrow widths are true advances, right column clear (fix26 P1-4)\n");
  }
  // A2. 逐字形解码访问边界：每次读字节下标都在 [off, off+nbytes) 内；
  //     末像素 bit=w*16-1（奇数位）取末字节低 nibble，不越界读下一字节。
  {
    bool rangeOk = true;
    int worstLo = 1 << 30, worstHi = -1;
    uint32_t worstCp = 0;
    for (int i = 0; i < (int)FONT_GRAY4_16.count; i++) {
      const CjkGlyph4& g = FONT_GRAY4_16.glyphs[i];
      int nbytes = (g.w * 16 + 1) / 2;
      // 解码该字形全部像素，记录访问下标
      g_accessed.clear();
      g_instrument = true;
      char one[8] = {0};
      const char* p = nullptr;
      // 用单字串驱动复刻绘制（目标填底色，位置 0,0）
      t.fill(BG);
      // 手工拼该码点的 UTF-8
      uint32_t cp = g.cp;
      if (cp < 0x80) { one[0] = (char)cp; one[1] = 0; }
      else if (cp < 0x800) {
        one[0] = (char)(0xC0 | (cp >> 6)); one[1] = (char)(0x80 | (cp & 0x3F)); one[2] = 0;
      } else {
        one[0] = (char)(0xE0 | (cp >> 12)); one[1] = (char)(0x80 | ((cp >> 6) & 0x3F));
        one[2] = (char)(0x80 | (cp & 0x3F)); one[3] = 0;
      }
      p = one;
      (void)p;
      drawCjkSprGray4(t, 0, 0, one, FONT_GRAY4_16, FG);
      g_instrument = false;
      int lo = 1 << 30, hi = -1;
      for (int idx : g_accessed) { if (idx < lo) lo = idx; if (idx > hi) hi = idx; }
      if (lo != (int)g.off || hi != (int)g.off + nbytes - 1) rangeOk = false;
      if (lo < worstLo) { worstLo = lo; worstCp = cp; }
      if (hi > worstHi) worstHi = hi;
      // 末像素 alpha == 末字节低 nibble（独立于解码循环的直接读）
      uint8_t lastByte = FONT_GRAY4_16.data[g.off + nbytes - 1];
      uint8_t expectLast = lastByte & 0x0F;
      int lastBit = g.w * 16 - 1;
      CHECK(lastBit % 2 == 1, "A2: last pixel bit is odd (low nibble)");
      // 末像素实际落色：a==0 则底色、a==15 则前景、否则混色
      uint16_t px = t.at(g.w - 1, 15);
      uint16_t expectPx = expectLast == 0 ? BG
          : expectLast == 15 ? FG : mix565(FG, BG, (uint8_t)(expectLast * 17));
      if (px != expectPx) rangeOk = false;
    }
    CHECK(rangeOk, "A2: every glyph decode stays inside its own byte slice, last pixel == low nibble of last byte");
    printf("A2: 268 glyphs decoded, accessed byte range within own slice; worst lo=%d hi=%d (cp U+%04X)\n",
           worstLo, worstHi, (unsigned)worstCp);
  }
  // A3. 相邻字形不互污染：两字紧贴画，与各字单独画的对应列逐像素一致
  {
    bool clean = true;
    for (int i = 0; i + 1 < (int)FONT_GRAY4_16.count; i += 7) {  // 抽样每 7 对 + 首末对
      const CjkGlyph4& g0 = FONT_GRAY4_16.glyphs[i];
      const CjkGlyph4& g1 = FONT_GRAY4_16.glyphs[i + 1];
      char s0[8] = {0}, s1[8] = {0}, s01[16] = {0};
      auto enc = [](uint32_t cp, char* out) {
        if (cp < 0x80) { out[0] = (char)cp; out[1] = 0; }
        else if (cp < 0x800) {
          out[0] = (char)(0xC0 | (cp >> 6)); out[1] = (char)(0x80 | (cp & 0x3F)); out[2] = 0;
        } else {
          out[0] = (char)(0xE0 | (cp >> 12)); out[1] = (char)(0x80 | ((cp >> 6) & 0x3F));
          out[2] = (char)(0x80 | (cp & 0x3F)); out[3] = 0;
        }
      };
      enc(g0.cp, s0); enc(g1.cp, s1);
      strcpy(s01, s0); strcat(s01, s1);
      MockTarget a, b, c;
      a.fill(BG); b.fill(BG); c.fill(BG);
      drawCjkSprGray4(a, 0, 0, s01, FONT_GRAY4_16, FG);       // 紧贴
      drawCjkSprGray4(b, 0, 0, s0, FONT_GRAY4_16, FG);        // 单独左字
      drawCjkSprGray4(c, 0, 0, s1, FONT_GRAY4_16, FG);        // 单独右字
      for (int y = 0; y < 16 && clean; y++)
        for (int x = 0; x < (int)g0.w; x++)
          if (a.at(x, y) != b.at(x, y)) clean = false;
      for (int y = 0; y < 16 && clean; y++)
        for (int x = 0; x < (int)g1.w; x++)
          if (a.at(g0.w + x, y) != c.at(x, y)) clean = false;
    }
    // 首末字形对（空格 + %）也验
    {
      MockTarget a, b, c;
      a.fill(BG); b.fill(BG); c.fill(BG);
      drawCjkSprGray4(a, 0, 0, " %", FONT_GRAY4_16, FG);
      drawCjkSprGray4(b, 0, 0, " ", FONT_GRAY4_16, FG);
      drawCjkSprGray4(c, 0, 0, "%", FONT_GRAY4_16, FG);
      for (int y = 0; y < 16 && clean; y++)
        for (int x = 0; x < 8; x++)
          if (a.at(x, y) != b.at(x, y)) clean = false;
      for (int y = 0; y < 16 && clean; y++)
        for (int x = 0; x < 8; x++)
          if (a.at(8 + x, y) != c.at(x, y)) clean = false;
    }
    CHECK(clean, "A3: adjacent glyphs do not contaminate each other (sampled pairs + first pair)");
  }
  // A4. 奇数宽度合成字形：w=9,h=16,nbytes=72。解码器须正确处理
  //     行起始 nibble 奇偶交替（行0 bit0 高位、行1 bit9 低位、行2 bit18 高位）
  //     与末像素（bit143 低位），且访问不超 byte71。
  {
    static uint8_t oddData[72] = {0};
    // 行0（bits 0..8）全 a=15：bytes 0..3=0xFF，byte4 高 nibble=0xF
    oddData[0] = 0xFF; oddData[1] = 0xFF; oddData[2] = 0xFF; oddData[3] = 0xFF;
    oddData[4] = 0xF5;  // 高 nibble 行0 col8 a=15；低 nibble 行1 col0 a=5（bit9 奇数位）
    oddData[8] = 0x09;  // 低 nibble 行1 col8 a=9（bit17 奇数位）
    oddData[9] = 0xB0;  // 高 nibble 行2 col0 a=11（bit18 偶数位）
    oddData[71] = 0x07;  // 低 nibble 末像素 a=7（bit143 奇数位）
    static const CjkGlyph4 oddGlyphs[] = {{0x4E2Du, 9, 0}};  // 码点仅作查找键
    static const CjkFont4 oddFont = {16, 1, oddGlyphs, oddData};
    CHECK(cjkFind4(FONT_GRAY4_16, 0x4E2D) != nullptr, "A4 pre: U+4E2D is a production char (sanity)");
    g_accessed.clear();
    g_instrument = true;
    t.fill(BG);
    drawCjkSprGray4(t, 0, 0, "中", oddFont, FG);
    g_instrument = false;
    int hi = -1;
    for (int idx : g_accessed) if (idx > hi) hi = idx;
    CHECK(hi == 71, "A4: odd-width decode max byte index is 71 (no over-read past nbytes)");
    bool row0full = true;
    for (int x = 0; x < 9; x++) if (t.at(x, 0) != FG) row0full = false;
    CHECK(row0full, "A4: row 0 (bits 0..8) all full alpha");
    CHECK(t.at(0, 1) == mix565(FG, BG, (uint8_t)(5 * 17)), "A4: row 1 col 0 (bit 9, low nibble of byte 4) a=5");
    CHECK(t.at(8, 1) == mix565(FG, BG, (uint8_t)(9 * 17)), "A4: row 1 col 8 (bit 17, low nibble of byte 8) a=9");
    CHECK(t.at(0, 2) == mix565(FG, BG, (uint8_t)(11 * 17)), "A4: row 2 col 0 (bit 18, high nibble of byte 9) a=11");
    CHECK(t.at(8, 15) == mix565(FG, BG, (uint8_t)(7 * 17)), "A4: last pixel (bit 143, low nibble of byte 71) a=7");
    bool midEmpty = true;
    for (int x = 1; x < 8; x++) if (t.at(x, 1) != BG) midEmpty = false;
    CHECK(midEmpty, "A4: row 1 middle pixels stay background (a=0 skipped)");
    printf("A4: odd-width w=9 synthetic glyph decoded correctly, max byte idx=%d\n", hi);
  }

  // ================= B. 极限字符串宽度与裁剪（底栏真实几何） =================
  // B1. 三标签真实坐标：ink 在各自 32x16 盒内，盒外无墨
  {
    t.fill(BG);
    drawCjkSprGray4(t, 8, 211, "电压", FONT_GRAY4_16, FG);
    drawCjkSprGray4(t, 128, 211, "油量", FONT_GRAY4_16, FG);
    drawCjkSprGray4(t, 248, 211, "油耗", FONT_GRAY4_16, FG);
    int bx0, by0, bx1, by1;
    bool ok = true;
    const int xs[3] = {8, 128, 248};
    for (int k = 0; k < 3; k++) {
      int n = inkCount(t, xs[k], 211, xs[k] + 31, 226, BG);
      if (n < 50) ok = false;
      if (!inkBBox(t, xs[k], 211, xs[k] + 31, 226, BG, bx0, by0, bx1, by1)) ok = false;
      else if (by0 < 211 || by1 > 226 || bx0 < xs[k] || bx1 > xs[k] + 31) ok = false;
    }
    // 三盒之外（整个底栏带 y202..239）无墨
    for (int y = 202; y <= 239 && ok; y++)
      for (int x = 0; x < 320; x++) {
        bool inBox = (y >= 211 && y <= 226) &&
                     ((x >= 8 && x <= 39) || (x >= 128 && x <= 159) || (x >= 248 && x <= 279));
        if (!inBox && t.at(x, y) != BG) { ok = false; break; }
      }
    CHECK(ok, "B1: footer labels ink inside their 32x16 boxes, nothing outside");
    printf("B1: label ink counts: %d/%d/%d\n",
           inkCount(t, 8, 211, 39, 226, BG), inkCount(t, 128, 211, 159, 226, BG),
           inkCount(t, 248, 211, 279, 226, BG));
  }
  // B2. ASCII 与中文混排 + 空格：宽度按 advance，空格 8px 无墨
  {
    t.fill(BG);
    // fix26 P1-4 真宽: 转速 RPM=16+16+8+11+11+14=76, CAN 监听=11+11+12+8+16+16=74,
    // 水温 °C=16+16+8+7+11=58 (旧半宽格 64/56/56 是裁切宽, 不再作准)
    drawCjkSprGray4(t, 8, 211, "转速 RPM", FONT_GRAY4_16, FG);
    drawCjkSprGray4(t, 128, 211, "CAN 监听", FONT_GRAY4_16, FG);
    drawCjkSprGray4(t, 248, 211, "水温 °C", FONT_GRAY4_16, FG);
    int bx0, by0, bx1, by1;
    bool ok = true;
    if (!inkBBox(t, 8, 211, 83, 226, BG, bx0, by0, bx1, by1) || bx1 > 83) ok = false;
    if (inkCount(t, 40, 211, 47, 226, BG) != 0) ok = false;  // "转速 RPM" 的空格
    if (!inkBBox(t, 128, 211, 201, 226, BG, bx0, by0, bx1, by1) || bx1 > 201) ok = false;
    if (inkCount(t, 162, 211, 169, 226, BG) != 0) ok = false;  // "CAN 监听" 的空格
    if (!inkBBox(t, 248, 211, 305, 226, BG, bx0, by0, bx1, by1) || bx1 > 305) ok = false;
    CHECK(ok, "B2: mixed ASCII+CJK strings fit, space gaps empty");
  }
  // B3. 数值由短变长、由长变短：先恢复底色再画则无残留；不恢复直接画则有残留
  {
    // 恢复 discipline：每次先把字段矩形填回底色（pdVal 同款），再画新值
    t.fill(BG);
    auto drawField = [&](const char* s) {
      for (int y = 210; y < 230; y++)
        for (int x = 44; x < 116; x++) t.drawPixel(x, y, BG);
      drawCjkSprGray4(t, 44, 210, s, FONT_GRAY4_16, FG);
    };
    drawField("99");
    MockTarget solo;
    solo.fill(BG);
    drawCjkSprGray4(solo, 44, 210, "99", FONT_GRAY4_16, FG);
    bool ok = true;
    for (int y = 210; y < 230 && ok; y++)
      for (int x = 44; x < 116; x++)
        if (t.at(x, y) != solo.at(x, y)) ok = false;
    drawField("8");  // 由长变短
    solo.fill(BG);
    drawCjkSprGray4(solo, 44, 210, "8", FONT_GRAY4_16, FG);
    for (int y = 210; y < 230 && ok; y++)
      for (int x = 44; x < 116; x++)
        if (t.at(x, y) != solo.at(x, y)) ok = false;
    drawField("99");  // 由短变长
    solo.fill(BG);
    drawCjkSprGray4(solo, 44, 210, "99", FONT_GRAY4_16, FG);
    for (int y = 210; y < 230 && ok; y++)
      for (int x = 44; x < 116; x++)
        if (t.at(x, y) != solo.at(x, y)) ok = false;
    CHECK(ok, "B3: restore-then-draw leaves no stale ink on short<->long changes");
    // 反例：不恢复直接画，"99" 上画 "8" 会残留第二个 9 的墨（48 号双画漂移同款教训）
    t.fill(BG);
    drawCjkSprGray4(t, 44, 210, "99", FONT_GRAY4_16, FG);
    drawCjkSprGray4(t, 44, 210, "8", FONT_GRAY4_16, FG);  // 无恢复
    int leftover = inkCount(t, 52, 210, 59, 225, BG);
    CHECK(leftover > 0, "B3: drawing without restore leaves stale ink (documents why restore is required)");
    printf("B3: no-restore leftover ink pixels in old second-char columns: %d\n", leftover);
  }
  // B4. 缺字占位框出现在字符串中间：前后字正常，框在正确位置
  {
    t.fill(BG);
    uint32_t c0 = g_gray4MissingCount;
    size_t l0 = g_log.size();
    drawCjkSprGray4(t, 8, 211, "电龍压", FONT_GRAY4_16, FG);
    CHECK(g_gray4MissingCount == c0 + 1, "B4: mid-string missing char counted once");
    CHECK(g_log.size() == l0 + 1 && g_log.back().find("U+9F8D") != std::string::npos &&
          g_log.back().find("(24,211)") != std::string::npos,
          "B4: mid-string missing char logs codepoint and position (24,211)");
    bool boxOk = true;
    for (int xx = 0; xx < 8; xx++) {
      if (t.at(24 + xx, 211) != FG) boxOk = false;
      if (t.at(24 + xx, 226) != FG) boxOk = false;
    }
    for (int yy = 0; yy < 16; yy++) {
      if (t.at(24, 211 + yy) != FG) boxOk = false;
      if (t.at(31, 211 + yy) != FG) boxOk = false;
    }
    CHECK(boxOk, "B4: placeholder box outline at correct mid-string position");
    int bx0, by0, bx1, by1;
    bool thirdOk = inkBBox(t, 32, 211, 47, 226, BG, bx0, by0, bx1, by1) && bx0 >= 32;
    CHECK(thirdOk, "B4: char after placeholder starts at correct advance (x=32)");
    bool firstOk = inkCount(t, 8, 211, 23, 226, BG) > 50;
    CHECK(firstOk, "B4: char before placeholder draws normally");
  }
  // B5. 最后一字贴近绘制区域右边缘：x=288 恰好贴边；x=312 第二字全出屏
  {
    t.fill(BG);
    drawCjkSprGray4(t, 288, 211, "油耗", FONT_GRAY4_16, FG);
    MockTarget solo;
    solo.fill(BG);
    drawCjkSprGray4(solo, 0, 211, "油耗", FONT_GRAY4_16, FG);
    bool ok = true;
    for (int y = 211; y <= 226 && ok; y++)
      for (int x = 0; x < 32; x++)
        if (t.at(288 + x, y) != solo.at(x, y)) ok = false;
    CHECK(ok, "B5: string ending exactly at x=320 draws fully, no clipping loss");
    // x=312：第一字 8px 可见，第二字全出屏；可见部分与单独画第一字左半一致
    t.fill(BG);
    drawCjkSprGray4(t, 312, 211, "油耗", FONT_GRAY4_16, FG);
    solo.fill(BG);
    drawCjkSprGray4(solo, 0, 211, "油", FONT_GRAY4_16, FG);
    bool ok2 = true;
    for (int y = 211; y <= 226 && ok2; y++)
      for (int x = 0; x < 8; x++)
        if (t.at(312 + x, y) != solo.at(x, y)) ok2 = false;
    // 其余区域无墨
    for (int y = 0; y < 240 && ok2; y++)
      for (int x = 0; x < 320; x++) {
        if (y >= 211 && y <= 226 && x >= 312) continue;
        if (t.at(x, y) != BG) { ok2 = false; break; }
      }
    CHECK(ok2, "B5: string at x=312 clips safely, visible half matches first char");
  }
  // B6. 最长标签刚好达到可用宽度：第三段标签 ink 止于 x=279，值区前留 4px 间隙
  {
    t.fill(BG);
    drawCjkSprGray4(t, 248, 211, "油耗", FONT_GRAY4_16, FG);
    int bx0, by0, bx1, by1;
    bool has = inkBBox(t, 248, 211, 279, 226, BG, bx0, by0, bx1, by1);
    CHECK(has && bx1 <= 279, "B6: third label ink ends at or before x=279");
    CHECK(inkCount(t, 280, 211, 283, 226, BG) == 0, "B6: 4px gap before value area stays empty");
    printf("B6: third label ink bbox x=%d..%d y=%d..%d\n", bx0, bx1, by0, by1);
  }

  printf("font_gray4_edge: %d passed, %d failed\n", g_pass, g_fail);
  return g_fail ? 1 : 0;
}

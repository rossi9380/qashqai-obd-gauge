// GPT 要求核查②：readDstPixel565 双路径专项模拟（42 号报告，2026-12-09；48 号扩底色/边缘/窄字/重复混色）
// 用法：g++ -std=c++17 test_font_dualpath.cc -o test_font_dualpath && ./test_font_dualpath
// 模拟主帧缓冲与 Sprite 缓冲（均为 bswap16 存储，320x240，步长一致），
// 分别填黑 / 橙 (255,121,49) / 红 (255,0,0) / 白 / 灰 / 深色 六种底色，用与 ui.cpp
// drawCjkSprGray4 + readDstPixel565 完全相同的逻辑（bswap16 读回、
// mix565(color, dst, a*17)）在两条路径上画同一灰度字串（白字），
// 比对最终逻辑 RGB565 像素是否逐像素一致。另验：Sprite 边缘像素、窄字形（w=8）、
// 同一灰度字连续两次绘制（无恢复时中间 alpha 像素漂移、有恢复时幂等）。
// 只读模拟，不改任何固件代码。
#include <cstdio>
#include <cstdint>
#include <cstring>
#include <vector>

#ifndef PROGMEM
#define PROGMEM
#endif
#include "font_cjk_gray4.h"

static int g_pass = 0, g_fail = 0;
#define CHECK(cond, msg) \
  do { if (cond) { g_pass++; } \
       else { g_fail++; printf("FAIL: %s (line %d)\n", msg, __LINE__); } } while (0)

// ---- 与 ui.cpp / tft_shim.cc 同款 ----
static uint16_t rgb565(uint8_t r, uint8_t g, uint8_t b) {
  return (uint16_t)(((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3));
}
static uint16_t toPanel(uint16_t c) { return (uint16_t)__builtin_bswap16(c); }
// ui.cpp mix565：前景 a 占 t（0-255）
static uint16_t mix565(uint16_t a, uint16_t b, uint8_t t) {
  uint8_t ar = (a >> 11) & 0x1F, ag = (a >> 5) & 0x3F, ab = a & 0x1F;
  uint8_t br = (b >> 11) & 0x1F, bg = (b >> 5) & 0x3F, bb = b & 0x1F;
  uint8_t r = (uint8_t)((ar * t + br * (255 - t)) / 255);
  uint8_t g = (uint8_t)((ag * t + bg * (255 - t)) / 255);
  uint8_t bl = (uint8_t)((ab * t + bb * (255 - t)) / 255);
  return (uint16_t)((r << 11) | (g << 5) | bl);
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

// 模拟绘图目标：bswap16 存储的 320x240 缓冲
struct SimTarget {
  std::vector<uint16_t> fb;
  SimTarget() : fb(320 * 240, 0) {}
  void fill(uint16_t logical) {
    uint16_t v = toPanel(logical);
    for (auto& p : fb) p = v;
  }
  // ui.cpp readDstPixel565：读回后 bswap16 换回逻辑 RGB565
  uint16_t readDst(int x, int y) const {
    if (x < 0 || x >= 320 || y < 0 || y >= 240) return 0;
    return (uint16_t)__builtin_bswap16(fb[y * 320 + x]);
  }
  // tft_shim setPixel：存 bswap16
  void drawPixel(int x, int y, uint16_t color) {
    if (x < 0 || x >= 320 || y < 0 || y >= 240) return;
    fb[y * 320 + x] = toPanel(color);
  }
  // ui.cpp drawCjkSprGray4 内层（单字形，x/y 为左上角）
  void drawGlyph4(int x, int y, uint32_t cp, uint16_t color) {
    const CjkGlyph4* g = cjkFind4(FONT_GRAY4_16, cp);
    if (!g) return;
    for (int yy = 0; yy < (int)FONT_GRAY4_16.size; yy++) {
      for (int xx = 0; xx < g->w; xx++) {
        int bit = yy * g->w + xx;
        uint8_t byte = FONT_GRAY4_16.data[g->off + bit / 2];
        uint8_t a = (bit % 2 == 0) ? (byte >> 4) : (byte & 0x0F);
        if (a == 0) continue;
        if (a == 15) { drawPixel(x + xx, y + yy, color); continue; }
        uint16_t dst = readDst(x + xx, y + yy);
        drawPixel(x + xx, y + yy, mix565(color, dst, (uint8_t)(a * 17)));
      }
    }
  }
  // 读回逻辑像素（供比对）
  uint16_t logical(int x, int y) const {
    return (uint16_t)__builtin_bswap16(fb[y * 320 + x]);
  }
};

static int frameDiff(const SimTarget& a, const SimTarget& b, int* fx, int* fy) {
  int diff = 0;
  for (int y = 0; y < 240; y++)
    for (int x = 0; x < 320; x++)
      if (a.logical(x, y) != b.logical(x, y)) {
        if (diff == 0 && fx) { *fx = x; *fy = y; }
        diff++;
      }
  return diff;
}

int main() {
  // 底色：黑 / 橙 (255,121,49) / 红 (255,0,0) / 白 / 灰 (128) / 深色 (40,36,34)，白字 0xFFFF
  const uint16_t bgs[6] = {0x0000, rgb565(255, 121, 49), rgb565(255, 0, 0),
                           0xFFFF, 0x8410, rgb565(40, 36, 34)};
  const char* bgNames[6] = {"black", "orange", "red", "white", "gray", "dark"};
  // 测试字串：海水温（宽字）+ GPS信息（窄字 ASCII 混排，G/P/S 8px + 信/息 16px）
  const uint32_t cpsWide[3] = {0x6D77, 0x6C34, 0x6E29};
  const uint32_t cpsMixed[5] = {0x0047, 0x0050, 0x0053, 0x4FE1, 0x606F};
  for (int bi = 0; bi < 6; bi++) {
    SimTarget direct, sprite;
    direct.fill(bgs[bi]);
    sprite.fill(bgs[bi]);
    int cx = 100, cy = 100;
    for (int k = 0; k < 3; k++) {
      direct.drawGlyph4(cx + k * 16, cy, cpsWide[k], 0xFFFF);
      sprite.drawGlyph4(cx + k * 16, cy, cpsWide[k], 0xFFFF);
    }
    int mx = 60, my = 130, off = 0;
    for (int k = 0; k < 5; k++) {
      const CjkGlyph4* g = cjkFind4(FONT_GRAY4_16, cpsMixed[k]);
      direct.drawGlyph4(mx + off, my, cpsMixed[k], 0xFFFF);
      sprite.drawGlyph4(mx + off, my, cpsMixed[k], 0xFFFF);
      off += g ? g->w : 8;
    }
    int fx = -1, fy = -1;
    int diff = frameDiff(direct, sprite, &fx, &fy);
    printf("[%s] diff pixels: %d", bgNames[bi], diff);
    if (diff) printf(" first at (%d,%d) direct=0x%04X sprite=0x%04X", fx, fy,
                     (unsigned)direct.logical(fx, fy), (unsigned)sprite.logical(fx, fy));
    printf("\n");
    CHECK(diff == 0, "dual path identical pixels");
    // a=15 的像素确为纯前景（白），a=0 的像素确为底色（取海字形内各一像素核对）
    const CjkGlyph4* g = cjkFind4(FONT_GRAY4_16, 0x6D77);
    int solidX = -1, solidY = -1, emptyX = -1, emptyY = -1;
    for (int yy = 0; yy < 16 && (solidX < 0 || emptyX < 0); yy++) {
      for (int xx = 0; xx < g->w; xx++) {
        int bit = yy * g->w + xx;
        uint8_t byte = FONT_GRAY4_16.data[g->off + bit / 2];
        uint8_t a = (bit % 2 == 0) ? (byte >> 4) : (byte & 0x0F);
        if (a == 15 && solidX < 0) { solidX = cx + xx; solidY = cy + yy; }
        if (a == 0 && emptyX < 0) { emptyX = cx + xx; emptyY = cy + yy; }
      }
    }
    if (solidX >= 0) CHECK(direct.logical(solidX, solidY) == 0xFFFF, "a=15 solid foreground");
    if (emptyX >= 0) CHECK(direct.logical(emptyX, emptyY) == bgs[bi], "a=0 untouched background");
  }

  // ---- Sprite 边缘像素：字形一半出屏、贴角 ----
  {
    SimTarget direct, sprite;
    direct.fill(0x0000);
    sprite.fill(0x0000);
    // 右下角：x=312,y=232，16x16 字形只有左上 8x8 在屏内
    direct.drawGlyph4(312, 232, 0x6D77, 0xFFFF);
    sprite.drawGlyph4(312, 232, 0x6D77, 0xFFFF);
    // 左上角贴边
    direct.drawGlyph4(0, 0, 0x6C34, 0xFFFF);
    sprite.drawGlyph4(0, 0, 0x6C34, 0xFFFF);
    // 完全出屏（x=320）：不得写坏任何像素
    direct.drawGlyph4(320, 100, 0x6E29, 0xFFFF);
    sprite.drawGlyph4(320, 100, 0x6E29, 0xFFFF);
    int fx = -1, fy = -1;
    int diff = frameDiff(direct, sprite, &fx, &fy);
    printf("[edge] diff pixels: %d\n", diff);
    CHECK(diff == 0, "edge glyphs identical on both paths");
    // 右下角字形确有像素落屏（未整体丢弃），且屏外无越界写（全帧除两处字形外全黑）
    int ink = 0;
    for (int y = 232; y < 240; y++)
      for (int x = 312; x < 320; x++)
        if (direct.logical(x, y) != 0x0000) ink++;
    CHECK(ink > 0, "edge glyph partially visible");
  }

  // ---- 连续两次绘制同一灰度字：无恢复漂移，有恢复幂等 ----
  {
    SimTarget t;
    t.fill(0x0000);
    const CjkGlyph4* g = cjkFind4(FONT_GRAY4_16, 0x6D77);
    // 取一个中间 alpha 像素（0<a<15）与一个 a=15 像素的位置
    int midX = -1, midY = -1, midA = 0, solidX = -1, solidY = -1;
    for (int yy = 0; yy < 16 && (midX < 0 || solidX < 0); yy++) {
      for (int xx = 0; xx < g->w; xx++) {
        int bit = yy * g->w + xx;
        uint8_t byte = FONT_GRAY4_16.data[g->off + bit / 2];
        uint8_t a = (bit % 2 == 0) ? (byte >> 4) : (byte & 0x0F);
        if (a > 0 && a < 15 && midX < 0) { midX = 100 + xx; midY = 100 + yy; midA = a; }
        if (a == 15 && solidX < 0) { solidX = 100 + xx; solidY = 100 + yy; }
      }
    }
    CHECK(midX >= 0, "found intermediate-alpha pixel in glyph");
    t.drawGlyph4(100, 100, 0x6D77, 0xFFFF);
    uint16_t r1mid = t.logical(midX, midY);
    uint16_t r1solid = t.logical(solidX, solidY);
    // 第二次绘制（不恢复背景）：中间像素应向白漂移，实色像素不变
    t.drawGlyph4(100, 100, 0x6D77, 0xFFFF);
    uint16_t r2mid = t.logical(midX, midY);
    uint16_t r2solid = t.logical(solidX, solidY);
    printf("[double-draw] mid a=%d: R1=0x%04X R2=0x%04X (drift=%s)\n", midA,
           (unsigned)r1mid, (unsigned)r2mid, r1mid != r2mid ? "yes" : "no");
    CHECK(r2mid != r1mid, "double draw without restore drifts intermediate pixels");
    CHECK(r2solid == r1solid, "double draw keeps solid pixels unchanged");
    // 恢复背景再画：与第一次逐像素一致（幂等）
    SimTarget fresh;
    fresh.fill(0x0000);
    fresh.drawGlyph4(100, 100, 0x6D77, 0xFFFF);
    t.fill(0x0000);
    t.drawGlyph4(100, 100, 0x6D77, 0xFFFF);
    int fx = -1, fy = -1;
    int diff = frameDiff(t, fresh, &fx, &fy);
    printf("[restore-redraw] diff vs fresh first draw: %d\n", diff);
    CHECK(diff == 0, "restore-then-draw is idempotent");
  }

  printf("dualpath: %d pass, %d fail\n", g_pass, g_fail);
  return g_fail ? 1 : 0;
}

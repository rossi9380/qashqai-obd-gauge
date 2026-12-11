// 帧缓冲型 TFT_eSPI 桩: 把生产代码画到 320x240 RGB565 帧缓冲, 供宿主渲染验证用。
// 与记录型桩 (regression/vbpages-stubs/TFT_eSPI.h) 不同: 本桩逐像素实现,
// 且文字用真实字库数据 (Font16/Font32rle/Font64rle/glcdfont/CJK), drawWideLine
// 用 TFT_eSPI 原版 drawWedgeLine 算法 (含 AA 混合与圆角端), datum 换算与实库一致。
// 目的: 渲染结果与实屏在像素级可比 (圆/线光栅化 ±1px 内)。
// 字体表由 fb_render.cpp 在包含本文件前 #include 进来 (PROGMEM 已置空)。
#pragma once
#include <cstdint>
#include <cstring>
#include <cmath>
#include <algorithm>

#ifndef PROGMEM
#define PROGMEM
#endif
#ifndef pgm_read_byte
#define pgm_read_byte(a) (*(const uint8_t*)(a))
#endif

#include "gfxfont.h"  // 二期版: 真实 GFXfont/GFXglyph 定义 (FreeSans 头文件定义字模实体)
extern const GFXfont FreeSans9pt7b;
extern const GFXfont FreeSans12pt7b;
extern const GFXfont FreeSans18pt7b;
extern const GFXfont FreeSansBold9pt7b;
extern const GFXfont FreeSansBold12pt7b;
extern const GFXfont FreeSansBold18pt7b;
extern const GFXfont FreeSansBold24pt7b;

#define MC_DATUM 0
#define ML_DATUM 1
#define MR_DATUM 2
#define TL_DATUM 3
#define TC_DATUM 4
#define TR_DATUM 5
#define BL_DATUM 6
#define BC_DATUM 7
#define BR_DATUM 8
#define L_BASELINE 9
#define C_BASELINE 10
#define R_BASELINE 11

#define TFT_BLACK 0x0000
#define TFT_WHITE 0xFFFF
#define TFT_RED 0xF800
#define TFT_GREEN 0x07E0
#define TFT_BLUE 0x001F
#define TFT_YELLOW 0xFFE0
#define TFT_CYAN 0x07FF
#define TFT_MAGENTA 0xF81F
#define TFT_ORANGE 0xFD20

// 真实字库表 (fb_render.cpp 包含 .c/.h 后提供)
extern const unsigned char widtbl_f16[96];
extern const unsigned char* const chrtbl_f16[96];
extern const unsigned char widtbl_f32[96];
extern const unsigned char* const chrtbl_f32[96];
extern const unsigned char widtbl_f64[96];
extern const unsigned char* const chrtbl_f64[96];
// GLCD 5x7 字表由 harness 在包含本文件前置入 (glcdfont.c 为 static, 用指针交接)
static const unsigned char* fbGlcdFont = nullptr;

static uint16_t fbBuf[240][320];

static inline uint16_t fbFastBlend(uint8_t alpha, uint16_t fgc, uint16_t bgc) {
  uint32_t rxb = bgc & 0xF81F;
  rxb += ((fgc & 0xF81F) - rxb) * (alpha >> 2) >> 6;
  uint32_t xgx = bgc & 0x07E0;
  xgx += ((fgc & 0x07E0) - xgx) * alpha >> 8;
  return (uint16_t)((rxb & 0xF81F) | (xgx & 0x07E0));
}

class TFT_eSPI {
 public:
  void setTextFont(uint8_t f) { curFont = f; gfxFont = nullptr; }
  void setFreeFont(const GFXfont* f) {
    if (f == &FreeSans9pt7b) curFont = 9;
    else if (f == &FreeSans12pt7b) curFont = 12;
    else if (f == &FreeSans18pt7b) curFont = 18;
    else if (f == &FreeSansBold9pt7b) curFont = 19;
    else if (f == &FreeSansBold12pt7b) curFont = 22;
    else if (f == &FreeSansBold18pt7b) curFont = 28;
    else if (f == &FreeSansBold24pt7b) curFont = 24;
    else curFont = 1;
    gfxFont = f;
  }
  void setTextColor(uint16_t c) { curColor = c; curBg = c; }
  void setTextColor(uint16_t c, uint16_t b) { curColor = c; curBg = b; }
  void setTextDatum(uint8_t d) { curDatum = d; }
  void setRotation(uint8_t) {}
  void setTextSize(uint8_t s) { textSize = s; }

  int16_t fontHeight(uint8_t f) {
    switch (f) {
      case 1: return 8;
      case 2: return 16;
      case 4: return 26;
      case 6: return 48;
      case 7: return 48;
      case 8: return 75;
      default: return 8;
    }
  }
  int16_t fontHeight() { return fontHeight(curFont); }

  int16_t textWidth(const char* s) { return textWidth(s, curFont); }
  int16_t textWidth(const char* s, uint8_t f) {
    if (!s) return 0;
    int w = 0;
    if (f == 1) return (int16_t)(strlen(s) * 6);
    if (f == 2) {
      for (const char* p = s; *p; p++) {
        uint8_t c = (uint8_t)*p;
        if (c < 32 || c > 127) continue;
        int cw = widtbl_f16[c - 32];
        cw = (cw + 6) / 8 * 8;  // 实库 textWidth: 整字节宽
        w += cw;
      }
      return (int16_t)w;
    }
    if (f == 4 || f == 6) {
      const unsigned char* tbl = (f == 4) ? widtbl_f32 : widtbl_f64;
      for (const char* p = s; *p; p++) {
        uint8_t c = (uint8_t)*p;
        if (c < 32 || c > 127) continue;
        w += tbl[c - 32];
      }
      return (int16_t)w;
    }
    // FreeSans 未在 vbpages 使用; 粗略按字号估算, 仅防 0 宽
    return (int16_t)(strlen(s) * (f >= 24 ? 24 : f >= 18 ? 18 : f >= 12 ? 12 : 9));
  }

  void drawString(const char* s, int16_t x, int16_t y) {
    if (!s) return;
    uint8_t f = curFont;
    if (gfxFont) { /* FreeSans 不渲染: vbpages 未用 */ return; }
    int16_t cwidth = textWidth(s, f);
    int16_t cheight = fontHeight(f);
    int16_t baseline = 0;
    if (f == 2) baseline = 13;
    else if (f == 4) baseline = 19;
    else if (f == 6) baseline = 36;
    else if (f == 1) baseline = 7;
    int32_t poX = x, poY = y;
    switch (curDatum) {
      case TC_DATUM: poX -= cwidth / 2; break;
      case TR_DATUM: poX -= cwidth; break;
      case ML_DATUM: poY -= cheight / 2; break;
      case MC_DATUM: poX -= cwidth / 2; poY -= cheight / 2; break;
      case MR_DATUM: poX -= cwidth; poY -= cheight / 2; break;
      case BL_DATUM: poY -= cheight; break;
      case BC_DATUM: poX -= cwidth / 2; poY -= cheight; break;
      case BR_DATUM: poX -= cwidth; poY -= cheight; break;
      case L_BASELINE: poY -= baseline; break;
      case C_BASELINE: poX -= cwidth / 2; poY -= baseline; break;
      case R_BASELINE: poX -= cwidth; poY -= baseline; break;
      default: break;
    }
    int32_t sumX = 0;
    for (const char* p = s; *p; p++) {
      sumX += drawChar((uint8_t)*p, (int32_t)(poX + sumX), poY, f);
    }
  }
  void drawString(const char* s, int16_t x, int16_t y, uint8_t f) {
    uint8_t old = curFont; curFont = f;
    drawString(s, x, y);
    curFont = old;
  }

  void fillScreen(uint16_t c) { fillRect(0, 0, 320, 240, c); }
  void fillRect(int16_t x, int16_t y, int16_t w, int16_t h, uint16_t c) {
    if (w <= 0 || h <= 0) return;
    int x0 = std::max<int>(x, 0), y0 = std::max<int>(y, 0);
    int x1 = std::min<int>(x + w, 320), y1 = std::min<int>(y + h, 240);
    for (int yy = y0; yy < y1; yy++)
      for (int xx = x0; xx < x1; xx++) fbBuf[yy][xx] = c;
  }
  void drawRect(int16_t x, int16_t y, int16_t w, int16_t h, uint16_t c) {
    drawFastHLine(x, y, w, c);
    drawFastHLine(x, y + h - 1, w, c);
    drawFastVLine(x, y, h, c);
    drawFastVLine(x + w - 1, y, h, c);
  }
  void drawFastHLine(int16_t x, int16_t y, int16_t w, uint16_t c) {
    if (y < 0 || y >= 240 || w <= 0) return;
    int x0 = std::max<int>(x, 0), x1 = std::min<int>(x + w, 320);
    for (int xx = x0; xx < x1; xx++) fbBuf[y][xx] = c;
  }
  void drawFastVLine(int16_t x, int16_t y, int16_t h, uint16_t c) {
    if (x < 0 || x >= 320 || h <= 0) return;
    int y0 = std::max<int>(y, 0), y1 = std::min<int>(y + h, 240);
    for (int yy = y0; yy < y1; yy++) fbBuf[yy][x] = c;
  }
  void fillRoundRect(int16_t x, int16_t y, int16_t w, int16_t h, int16_t r, uint16_t c) {
    fillRect(x + r, y, w - 2 * r, h, c);
    fillRect(x, y + r, w, h - 2 * r, c);
    fillCircle(x + r, y + r, r, c);
    fillCircle(x + w - r - 1, y + r, r, c);
    fillCircle(x + r, y + h - r - 1, r, c);
    fillCircle(x + w - r - 1, y + h - r - 1, r, c);
  }
  void drawRoundRect(int16_t x, int16_t y, int16_t w, int16_t h, int16_t r, uint16_t c) {
    drawRect(x, y, w, h, c);
  }

  void drawPixel(int16_t x, int16_t y, uint16_t c) {
    if (x >= 0 && x < 320 && y >= 0 && y < 240) fbBuf[y][x] = c;
  }
  uint16_t readPixel(int16_t x, int16_t y) {
    if (x >= 0 && x < 320 && y >= 0 && y < 240) return fbBuf[y][x];
    return 0;
  }

  void drawLine(int16_t x0, int16_t y0, int16_t x1, int16_t y1, uint16_t c) {
    // Bresenham (与实库 drawLine 同像素集, ±1px 内)
    bool steep = abs(y1 - y0) > abs(x1 - x0);
    if (steep) { std::swap(x0, y0); std::swap(x1, y1); }
    if (x0 > x1) { std::swap(x0, x1); std::swap(y0, y1); }
    int dx = x1 - x0, dy = abs(y1 - y0);
    int err = dx / 2, ystep = (y0 < y1) ? 1 : -1, y = y0;
    for (int x = x0; x <= x1; x++) {
      if (steep) drawPixel(y, x, c); else drawPixel(x, y, c);
      err -= dy;
      if (err < 0) { y += ystep; err += dx; }
    }
  }

  void drawWideLine(float x0, float y0, float x1, float y1, float w, uint16_t c) {
    drawWedgeLine(x0, y0, x1, y1, w / 2.0f, w / 2.0f, c, 0x00FFFFFF);
  }
  void drawWedgeLine(float ax, float ay, float bx, float by, float ar, float br,
                      uint32_t fg_color, uint32_t bg_color) {
    // TFT_eSPI drawWedgeLine 原算法逐行移植 (AA + 圆角端), 仅把 SPI 写换成帧缓冲写
    if ((ar < 0.0f) || (br < 0.0f)) return;
    if ((fabsf(ax - bx) < 0.01f) && (fabsf(ay - by) < 0.01f)) bx += 0.01f;
    int32_t x0 = (int32_t)floorf(fminf(ax - ar, bx - br));
    int32_t x1 = (int32_t)ceilf(fmaxf(ax + ar, bx + br));
    int32_t y0 = (int32_t)floorf(fminf(ay - ar, by - br));
    int32_t y1 = (int32_t)ceilf(fmaxf(ay + ar, by + br));
    // clipWindow
    if (x0 < 0) x0 = 0; if (y0 < 0) y0 = 0;
    if (x1 >= 320) x1 = 319; if (y1 >= 240) y1 = 239;
    if (x0 > x1 || y0 > y1) return;
    int32_t ys = (int32_t)ay;
    if ((ax - ar) > (bx - br)) ys = (int32_t)by;
    float rdt = ar - br;
    float alpha = 1.0f;
    ar += 0.5f;
    float bax = bx - ax, bay = by - ay;
    int32_t xs = x0;
    for (int32_t yp = ys; yp <= y1; yp++) {
      bool endX = false;
      float ypay = (float)yp - ay;
      for (int32_t xp = xs; xp <= x1; xp++) {
        if (endX && alpha <= 1.0f / 32.0f) break;
        float xpax = (float)xp - ax;
        alpha = ar - wedgeLineDistance(xpax, ypay, bax, bay, rdt);
        if (alpha <= 1.0f / 32.0f) continue;
        if (!endX) { endX = true; xs = xp; }
        if (alpha > 1.0f - 1.0f / 32.0f) { drawPixel(xp, yp, (uint16_t)fg_color); continue; }
        uint16_t bg = (bg_color == 0x00FFFFFF) ? readPixel(xp, yp) : (uint16_t)bg_color;
        drawPixel(xp, yp, fbFastBlend((uint8_t)(alpha * 255.0f), (uint16_t)fg_color, bg));
      }
    }
    xs = x0;
    for (int32_t yp = ys - 1; yp >= y0; yp--) {
      bool endX = false;
      float ypay = (float)yp - ay;
      for (int32_t xp = xs; xp <= x1; xp++) {
        if (endX && alpha <= 1.0f / 32.0f) break;
        float xpax = (float)xp - ax;
        alpha = ar - wedgeLineDistance(xpax, ypay, bax, bay, rdt);
        if (alpha <= 1.0f / 32.0f) continue;
        if (!endX) { endX = true; xs = xp; }
        if (alpha > 1.0f - 1.0f / 32.0f) { drawPixel(xp, yp, (uint16_t)fg_color); continue; }
        uint16_t bg = (bg_color == 0x00FFFFFF) ? readPixel(xp, yp) : (uint16_t)bg_color;
        drawPixel(xp, yp, fbFastBlend((uint8_t)(alpha * 255.0f), (uint16_t)fg_color, bg));
      }
    }
  }

  void drawCircle(int16_t x0, int16_t y0, int16_t r, uint16_t c) {
    if (r <= 0) { drawPixel(x0, y0, c); return; }
    int x = 0, y = r, d = 3 - 2 * r;
    auto plot8 = [&](int px, int py) {
      drawPixel(x0 + px, y0 + py, c); drawPixel(x0 - px, y0 + py, c);
      drawPixel(x0 + px, y0 - py, c); drawPixel(x0 - px, y0 - py, c);
      drawPixel(x0 + py, y0 + px, c); drawPixel(x0 - py, y0 + px, c);
      drawPixel(x0 + py, y0 - px, c); drawPixel(x0 - py, y0 - px, c);
    };
    while (x <= y) {
      plot8(x, y);
      if (d < 0) d += 4 * x + 6;
      else { d += 4 * (x - y) + 10; y--; }
      x++;
    }
  }
  void fillCircle(int16_t x0, int16_t y0, int16_t r, uint16_t c) {
    if (r <= 0) { drawPixel(x0, y0, c); return; }
    for (int dy = -r; dy <= r; dy++) {
      int dx = (int)sqrtf((float)(r * r - dy * dy));
      drawFastHLine(x0 - dx, y0 + dy, 2 * dx + 1, c);
    }
  }
  void fillSmoothCircle(int16_t x, int16_t y, int16_t r, uint16_t c, uint16_t) {
    fillCircle(x, y, r, c);
  }
  void drawEllipse(int16_t x0, int16_t y0, int16_t rx, int16_t ry, uint16_t c) {
    if (rx <= 0 || ry <= 0) return;
    for (int deg = 0; deg < 360; deg++) {
      float a = deg * 3.14159265f / 180.0f;
      drawPixel(x0 + (int)(rx * cosf(a)), y0 + (int)(ry * sinf(a)), c);
    }
  }
  void fillEllipse(int16_t x0, int16_t y0, int16_t rx, int16_t ry, uint16_t c) {
    if (rx <= 0 || ry <= 0) return;
    for (int dy = -ry; dy <= ry; dy++) {
      float t = 1.0f - (float)(dy * dy) / (float)(ry * ry);
      int dx = (int)(rx * sqrtf(t < 0 ? 0 : t));
      drawFastHLine(x0 - dx, y0 + dy, 2 * dx + 1, c);
    }
  }
  void fillTriangle(int16_t x0, int16_t y0, int16_t x1, int16_t y1, int16_t x2, int16_t y2, uint16_t c) {
    // 扫描线填充 (与实库 fillTriangle 同像素集, ±1px 内)
    if (y0 > y1) { std::swap(y0, y1); std::swap(x0, x1); }
    if (y1 > y2) { std::swap(y1, y2); std::swap(x1, x2); }
    if (y0 > y1) { std::swap(y0, y1); std::swap(x0, x1); }
    auto edgeX = [](int x0, int y0, int x1, int y1, int y) -> float {
      if (y1 == y0) return (float)x0;
      return x0 + (float)(x1 - x0) * (float)(y - y0) / (float)(y1 - y0);
    };
    for (int y = y0; y <= y2; y++) {
      float xa, xb;
      if (y < y1) { xa = edgeX(x0, y0, x1, y1, y); xb = edgeX(x0, y0, x2, y2, y); }
      else { xa = edgeX(x1, y1, x2, y2, y); xb = edgeX(x0, y0, x2, y2, y); }
      if (xa > xb) std::swap(xa, xb);
      drawFastHLine((int)ceilf(xa), y, (int)floorf(xb) - (int)ceilf(xa) + 1, c);
    }
  }

 private:
  uint8_t curFont = 1;
  const GFXfont* gfxFont = nullptr;
  uint16_t curColor = 0xFFFF, curBg = 0xFFFF;
  uint8_t curDatum = TL_DATUM;
  uint8_t textSize = 1;

  static float wedgeLineDistance(float xpax, float ypay, float bax, float bay, float dr) {
    float h = fmaxf(fminf((xpax * bax + ypay * bay) / (bax * bax + bay * bay), 1.0f), 0.0f);
    float dx = xpax - bax * h, dy = ypay - bay * h;
    return sqrtf(dx * dx + dy * dy) + h * dr;
  }

  // 单字符绘制 (实库 drawChar 经典字体分支的逐像素等价实现)
  // 返回 advance (与实库 drawChar 返回值一致: 原始字宽, 非整字节宽)
  int drawChar(uint8_t c, int32_t x, int32_t y, uint8_t f) {
    if (c > 255) return 0;
    if (f == 1) {
      if (c > 175) c++;  // _cp437=false 时的实库行为
      if (c < 32 || c > 255) return 6;
      bool fillbg = (curBg != curColor);
      if (fillbg) fillRect(x, y, 6, 8, curBg);
      for (int i = 0; i < 5; i++) {
        uint8_t line = fbGlcdFont[c * 5 + i];
        for (int j = 0; j < 8; j++) {
          if (line & 0x1) drawPixel(x + i, y + j, curColor);
          line >>= 1;
        }
      }
      return 6;
    }
    if (f == 2) {
      if (c < 32 || c > 127) return 1;
      int idx = c - 32;
      int width = widtbl_f16[idx];
      int wbytes = (width + 6) / 8;
      const unsigned char* bmp = chrtbl_f16[idx];
      bool fillbg = (curBg != curColor);
      if (fillbg) fillRect(x, y, width, 16, curBg);
      for (int row = 0; row < 16; row++) {
        for (int k = 0; k < wbytes; k++) {
          uint8_t line = bmp[wbytes * row + k];
          for (int b = 0; b < 8; b++) {
            if (line & 0x80) drawPixel(x + k * 8 + b, y + row, curColor);
            line <<= 1;
          }
        }
      }
      return width;
    }
    if (f == 4 || f == 6) {
      if (c < 32 || c > 127) return 0;
      int idx = c - 32;
      const unsigned char* tbl = (f == 4) ? widtbl_f32 : widtbl_f64;
      const unsigned char* const* ctbl = (f == 4) ? chrtbl_f32 : chrtbl_f64;
      int width = tbl[idx];
      int height = (f == 4) ? 26 : 48;
      const unsigned char* p = ctbl[idx];
      int total = width * height, pc = 0;
      bool fillbg = (curBg != curColor);
      while (pc < total) {
        uint8_t line = *p++;
        uint16_t pcol;
        bool pf;
        if (line & 0x80) { pcol = curColor; line &= 0x7F; pf = true; }
        else { pcol = curBg; pf = fillbg; }
        line++;
        int px = pc % width, py = pc / width;
        int pl = 0;
        pc += line;
        while (line--) {
          pl++;
          if ((px + pl) >= width) {
            if (pf) fillRect(x + px, y + py, pl, 1, pcol);
            pl = 0; px = 0; py++;
          }
        }
        if (pl && pf) fillRect(x + px, y + py, pl, 1, pcol);
      }
      return width;
    }
    return 0;
  }
};

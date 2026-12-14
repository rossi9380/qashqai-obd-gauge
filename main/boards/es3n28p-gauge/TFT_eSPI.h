// Copyright (c) 2026 抖音搜索啊赛 (Douyin search Asai) / rossi9380 - Qashqai OBD Gauge (see NOTICE / LICENSE)
// ============================================================
// TFT_eSPI.h —— TFT_eSPI 兼容垫片（二期合一固件）
// 底层：esp_lcd（ILI9341，SPI2 40MHz）+ PSRAM 帧缓冲（320x240 RGB565）
//      + 脏矩形回刷（每帧末 flush() 一次性 DMA 推出）。
// 只实现仪表实际调用的 API；TFT_eSprite 仅声明未用，给空壳。
// 字节序：面板按 [高字节,低字节] 收 16 位像素；帧缓冲内存中每个像素
// 存 bswap16 后的 uint16_t（小端机上 raw bytes 即 [高,低]）。
// ============================================================
#pragma once

#include <cstdint>
#include <cstddef>
#include "Arduino.h"  // String
#include "gfxfont.h"  // GFXfont / GFXglyph（FreeSans 字模用）

// ---------------- datum（与 TFT_eSPI 一致） ----------------
#define TL_DATUM 0  // Top left (default)
#define TC_DATUM 1  // Top centre
#define TR_DATUM 2  // Top right
#define ML_DATUM 3  // Middle left
#define MC_DATUM 4  // Middle centre
#define MR_DATUM 5  // Middle right
#define BL_DATUM 6  // Bottom left
#define BC_DATUM 7  // Bottom centre
#define BR_DATUM 8  // Bottom right

// ---------------- RGB565 颜色宏（与 TFT_eSPI 一致） ----------------
#define TFT_BLACK       0x0000
#define TFT_NAVY        0x000F
#define TFT_DARKGREEN   0x03E0
#define TFT_DARKCYAN    0x03EF
#define TFT_MAROON      0x7800
#define TFT_PURPLE      0x780F
#define TFT_OLIVE       0x7BE0
#define TFT_LIGHTGREY   0xC618
#define TFT_DARKGREY    0x7BEF
#define TFT_BLUE        0x001F
#define TFT_GREEN       0x07E0
#define TFT_CYAN        0x07FF
#define TFT_RED         0xF800
#define TFT_MAGENTA     0xF81F
#define TFT_YELLOW      0xFFE0
#define TFT_WHITE       0xFFFF
#define TFT_ORANGE      0xFD20
#define TFT_GREENYELLOW 0xAFE5
#define TFT_PINK        0xF81F
#define TFT_BROWN       0x8200
#define TFT_GOLD        0xFEA0
#define TFT_SILVER      0xC618
#define TFT_SKYBLUE     0x867D
#define TFT_VIOLET      0x915C

#define GAUGE_LCD_WIDTH 320
#define GAUGE_LCD_HEIGHT 240

class TFT_eSPI {
 public:
  TFT_eSPI();
  ~TFT_eSPI();

  // 初始化（SPI2 + ILI9341 + 帧缓冲分配）。只在仪表任务里调一次。
  void init();
  void setRotation(uint8_t r);
  void invertDisplay(bool i);
  // P1-01: ILI9341 面板睡眠/唤醒。sleep=true 发 DISPOFF(0x28)+
  // SLPIN(0x10) (控制器进 uA 级, 背光另行关); false 发
  // SLPOUT(0x11)+等 120ms+DISPON(0x29)。未 init 时无操作。
  void panelSleep(bool sleep);

  // ---- 图元（画进帧缓冲，累计脏矩形；不直接碰 SPI） ----
  void fillScreen(uint32_t color);
  void fillRect(int32_t x, int32_t y, int32_t w, int32_t h, uint32_t color);
  void drawRect(int32_t x, int32_t y, int32_t w, int32_t h, uint32_t color);
  void fillRoundRect(int32_t x, int32_t y, int32_t w, int32_t h, int32_t r, uint32_t color);
  void drawRoundRect(int32_t x, int32_t y, int32_t w, int32_t h, int32_t r, uint32_t color);
  void drawFastHLine(int32_t x, int32_t y, int32_t w, uint32_t color);
  void drawFastVLine(int32_t x, int32_t y, int32_t h, uint32_t color);
  void drawLine(int32_t x0, int32_t y0, int32_t x1, int32_t y1, uint32_t color);
  void drawWideLine(float x0, float y0, float x1, float y1, float width, uint32_t color);
  void drawCircle(int32_t x, int32_t y, int32_t r, uint32_t color);
  void fillCircle(int32_t x, int32_t y, int32_t r, uint32_t color);
  void drawEllipse(int32_t x, int32_t y, int32_t rx, int32_t ry, uint32_t color);
  void fillTriangle(int32_t x0, int32_t y0, int32_t x1, int32_t y1,
                    int32_t x2, int32_t y2, uint32_t color);
  void drawPixel(int32_t x, int32_t y, uint32_t color);

  // ---- 文字 ----
  void setCursor(int32_t x, int32_t y);
  void setTextFont(uint8_t font);
  void setTextSize(uint8_t size);
  void setTextDatum(uint8_t datum);
  void setTextColor(uint32_t fg, uint32_t bg = 0xFFFFFFFF);
  void setFreeFont(const GFXfont* font);
  int16_t drawString(const char* str, int32_t x, int32_t y);
  int16_t drawString(const String& str, int32_t x, int32_t y) {
    return drawString(str.c_str(), x, y);
  }
  size_t print(const char* s);
  size_t print(int v);
  size_t print(const String& s) { return print(s.c_str()); }
  int16_t textWidth(const char* str);
  int16_t textWidth(const String& str) { return textWidth(str.c_str()); }
  int16_t fontHeight();

  // ---- 块写（drawRle 用） ----
  // 注意：TFT_eSPI 的 setAddrWindow(x, y, w, h) 是“起点 + 宽高”，不是两角坐标。
  void setAddrWindow(int32_t x, int32_t y, int32_t w, int32_t h);
  void pushColors(uint16_t* colors, uint32_t len, bool swap = false);

  // ---- 帧回刷（仪表主循环每帧末调一次；无脏区时不发 SPI） ----
  void flush();

  // GPT 诊断：强制整屏刷新。不改帧缓冲内容，只把脏区标全屏并推整帧到 LCD，
  // 用于判断混页/黑块是脏区覆盖问题还是帧缓冲内容问题。
  void debugForceFullFlush();

  int16_t width() const { return GAUGE_LCD_WIDTH; }
  int16_t height() const { return GAUGE_LCD_HEIGHT; }

  // 供 GaugeDisplay/桥读取当前帧缓冲（只读快照，不常用）
  const uint16_t* framebuffer() const { return fb_; }

 protected:
  // 供 TFT_eSprite 用：把绘图目标换成 Sprite 自有缓冲（离屏绘制）。
  // Sprite 的全部绘图方法（继承自本类）都经 fb_ 操作，换指针即换目标。
  void setBufferTarget(uint16_t* buf) { fb_ = buf; }
  uint16_t* buffer() { return fb_; }

 private:
  void setPixel(int32_t x, int32_t y, uint16_t color);
  void markDirty(int32_t x, int32_t y, int32_t w, int32_t h);
  void drawCharGLCD(int32_t x, int32_t y, uint16_t c);
  void drawCharFont2(int32_t x, int32_t y, uint16_t c);
  void drawCharRLE(int32_t x, int32_t y, uint16_t c, uint8_t font);
  void drawCharGFX(int32_t x, int32_t y, uint16_t c);
  int16_t charAdvance(uint16_t c);
  int16_t drawChar(int32_t x, int32_t y, uint16_t c);
  void fillRectClipped(int32_t x, int32_t y, int32_t w, int32_t h, uint16_t color);

  void* panel_ = nullptr;      // esp_lcd_panel_handle_t
  void* panelIo_ = nullptr;    // esp_lcd_panel_io_handle_t
  uint16_t* fb_ = nullptr;     // 帧缓冲（PSRAM），存 bswap16 后的像素
  uint16_t* blitBuf_ = nullptr;  // 回刷临时缓冲（PSRAM，32KB）
  bool ready_ = false;

  // 脏矩形（闭区间），dirty_ 为 false 时无脏区
  bool dirty_ = false;
  int32_t dx0_ = 0, dy0_ = 0, dx1_ = 0, dy1_ = 0;

  // 文字状态
  int32_t cursorX_ = 0, cursorY_ = 0;
  uint8_t textfont_ = 1;
  uint8_t textsize_ = 1;
  uint8_t textdatum_ = TL_DATUM;
  uint32_t textcolor_ = TFT_WHITE;
  uint32_t textbgcolor_ = TFT_BLACK;
  const GFXfont* gfxFont_ = nullptr;
  int16_t glyph_ab_ = 0;  // GFX 字模基线以上最大高度
  int16_t glyph_bb_ = 0;  // GFX 字模基线以下最大高度

  // 块写窗口
  int32_t awX0_ = 0, awY0_ = 0, awX1_ = 0, awY1_ = 0;
  int32_t awX_ = 0, awY_ = 0;
  bool awSet_ = false;

  uint8_t rotation_ = 1;
};

// TFT_eSprite：真实现（V-B 7-B 离屏过渡用）。
// 继承 TFT_eSPI：全部绘图方法经 fb_ 操作，createSprite 后 fb_ 指向自有
// PSRAM 缓冲（bswap16 格式，与帧缓冲一致），g_draw 指过来即离屏绘制；
// pushSprite() 把缓冲一次性推到主屏（经主屏 setAddrWindow + pushColors）。
// 创建失败（PSRAM 不足）时 createSprite 返回 nullptr，调用方回退直画
// （ui.cpp 的 s_spriteOk 标志，见 sprInit）。
// 注意：Sprite 只在仪表任务里用；flush() 不重写——Sprite 从不 init，
// ready_ 恒 false，基类 flush() 直接返回，不会误推面板。
class TFT_eSprite : public TFT_eSPI {
 public:
  explicit TFT_eSprite(TFT_eSPI* tft) : tft_(tft) {}
  ~TFT_eSprite() { deleteSprite(); }
  // 创建 Sprite 缓冲；成功返回缓冲指针，失败返回 nullptr（旧缓冲先释放）。
  void* createSprite(int32_t w, int32_t h);
  void deleteSprite();
  void pushSprite(int32_t x, int32_t y);
  void fillSprite(uint32_t color) { fillScreen(color); }
  void setColorDepth(uint8_t bits) { colorDepth_ = bits; }  // 本垫片只实现 16bpp
  void* getPointer() { return buffer(); }
  int32_t spriteWidth() const { return sw_; }
  int32_t spriteHeight() const { return sh_; }

 private:
  TFT_eSPI* tft_;
  uint16_t* spriteFb_ = nullptr;
  int32_t sw_ = 0, sh_ = 0;
  uint8_t colorDepth_ = 16;
};

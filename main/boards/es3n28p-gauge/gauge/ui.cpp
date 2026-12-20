// Copyright (c) 2026 抖音搜索啊赛 (Douyin search Asai) / rossi9380 - Qashqai OBD Gauge (see NOTICE / LICENSE)
// ============================================================
// ui.cpp (1/4): 颜色、CJK 位图字、RLE 图片、绘图基础
// 注意: 颜色宏 C_GOLD/C_AMBER/C_DIM/C_PANEL/C_GREEN/C_RED/C_ORANGE
//       已在 data.h 定义, 这里不再重定义, 只补 C_PANEL2/C_CYAN/C_ACCENT
// ============================================================
#include "ui.h"
#include "obd.h"
#include "canbus.h"
#include "sensors.h"
#include "assets.h"
#include "font_cjk.h"
#include "font_cjk_gray4.h"  // 43 号定版：问候语 16px 4-bit 灰度字库（Regular，44 字含 7 句问候语全部用字）
#include "gt7themes.h"
#include "pagedraw.h"
#include "gauge_page_xiaozhi.h"  // 二期：切到小智页时强制全量重画
#include "gauge_wallpaper.h"  // 二期：自检画面壁纸
#include "diagpage.h"  // V-A.3 F4: SYSTEM DIAGNOSTICS 第 12 页 (drawPage 分发用)
#include "store.h"     // F3: uiExitXiaozhiPage 退出时持久化回落页 (storeSavePage)
#include "vbpages.h"   // V-B: 弧形/弧形新页/健康/GPS 四页 (drawPage 分发用)
#include "audio.h"    // fix21: 滴滴横幅读 audioAlarmKind (与滴滴同触发同优先级)
#include "netfetch.h" // fix21: 进小智页立即拉家里数据 (netfetchKick)
int gaugeWakeFeedbackState();  // fix31: 桥侧实现, 0无1聆听2思考3没听清
#include <TFT_eSPI.h>
#include <cmath>  // 二期：fabsf（IDF 6.1 下 Arduino.h 不再间接带入）
#include <driver/ledc.h>
#include <esp_heap_caps.h>  // 7-B: heap_caps_get_largest_free_block (PSRAM 最大连续块)

#include "config.h"  // 引脚唯一出处 (板级 config.h)
// 本地名保留, 数值只认 config.h (DISPLAY_BACKLIGHT_PIN=IO45)。
#define BL_PIN DISPLAY_BACKLIGHT_PIN
#define C_PANEL2 rgb565(42, 38, 34)
#define C_CYAN   rgb565(45, 212, 191)
#define C_ACCENT rgb565(255, 120, 50)  // 石墨橙 accent

static TFT_eSPI tft;
TFT_eSPI& uiTft() { return tft; }
static TFT_eSprite spr(&tft);

// ---------------- Stage 7-B: Sprite 离屏原型 (King + CAN 监听, 仅 ui.cpp) ----------------
// 绘图目标指针: 正常帧指向 tft (直画, 行为与阶段 6 一致); 监听进出过渡期间指向 spr,
// 画完一次 pushSprite 推送, 再切回 tft。过渡函数保证任何返回前都恢复指针。
static TFT_eSPI* g_draw = &tft;
static bool s_spriteOk = false;  // Sprite 已创建且可用 (否则过渡回退直画)

// 行推送: setAddrWindow + pushColors 是非 virtual, 透过 TFT_eSPI* 指针调会写到物理屏
// (见 7-B 兼容性审计); 目标是 sprite 时只写 sprite 缓冲, 绝不回退到真屏
// (GPT 7-B 审查意见: 缓冲区为空时记录错误并终止本次写入, 不能误写真屏)。
static void pushRowColors(int x, int y, const uint16_t* buf, int w) {
  if (g_draw == (TFT_eSPI*)&spr) {
    if (!s_spriteOk) {
      Serial.println("[SPR7] ERROR pushRowColors: sprite target but s_spriteOk=false, write dropped");
      return;
    }
    if (!buf) {
      Serial.println("[SPR7] ERROR pushRowColors: buf null, write dropped");
      return;
    }
    if (x < 0 || y < 0 || w <= 0 || x + w > 320 || y >= 240) {
      Serial.printf("[SPR7] ERROR pushRowColors: out of bounds x=%d y=%d w=%d, write dropped\n", x, y, w);
      return;
    }
    uint16_t* dst = (uint16_t*)spr.getPointer();
    if (!dst) {
      Serial.println("[SPR7] ERROR pushRowColors: sprite buffer null, write dropped");
      return;
    }
    // Sprite 缓冲按库内约定存字节交换后的像素 (TFT_eSprite::drawPixel /
    // fillRect 写缓冲时都先 swap, pushSprite 推送时不再 swap)。直接 memcpy
    // 原生值会把颜色字节序写反 (背景深蓝灰变红、人脸变粉紫)。逐像素交换后写入。
    uint16_t* p = dst + y * 320 + x;
    for (int i = 0; i < w; i++) {
      uint16_t c = buf[i];
      p[i] = (uint16_t)((c >> 8) | (c << 8));
    }
    return;
  }
  tft.setAddrWindow(x, y, w, 1);
  tft.pushColors((uint16_t*)buf, w, true);
}

static void logSprMem(const char* tag) {
  Serial.printf("[SPR7] mem %s freeHeap=%u freePsram=%u largestSPIRAM=%u\n", tag,
    (unsigned)ESP.getFreeHeap(), (unsigned)ESP.getFreePsram(),
    (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM));
}
static bool s_uiReady = false;
static uint32_t s_lastDrawMs = 0;
static bool s_uiDirty = true;  // 直画防闪: 置位时下一帧强制重画
// ---- 帧率/耗时统计 (PERF, 1 秒一行, 供局部重绘前后对比; 只统计 uiTask 绘制段) ----
static uint32_t s_perfWinMs = 0;
static uint32_t s_perfFrames = 0;
static uint32_t s_perfDrawSumUs = 0;
static uint32_t s_perfDrawMaxUs = 0;
static uint8_t s_targetBrightness = 255;
static uint8_t s_curBrightness = 255;
static uint32_t s_dipUntil = 0;
static uint32_t s_farewellUntil = 0;
static bool s_farewell = false;
static bool s_farewellDrawn = false;  // 告别只画一次（逐帧重画+fillScreen 会闪屏）
static uint32_t s_pageChangeMs = 0;  // 上次切页时间 (页码指示 2 秒)
static bool s_carForce = false;      // CarCYD 页静态帧强制重画
static bool s_pillShown = false;     // 页码指示当前显示中

// ---------------- 阶段 6: 覆盖层局部恢复请求 ----------------
// 调用点只置标志+矩形, 绝不直接画屏; 真正的绘制在 uiTask() 绘制段内由当前页分支消费。
// 横幅矩形 (x,4,w,16) 与药丸矩形 (x,221,w,16) 由绘制函数记录; 请求可并集合并 (恢复幂等)。
static bool s_restoreBanner = false;   // 横幅消失/换种/变窄: 恢复旧横幅矩形
static int s_restoreBannerX = 0, s_restoreBannerW = 0;
static bool s_restorePill = false;     // 药丸过期: 恢复药丸矩形
static int s_restorePillX = 0, s_restorePillW = 0;
// 当前屏上横幅/药丸矩形 (绘制函数每次画完更新; 横幅消失后清零)
// 药丸 y/h 亦记录 (drawPagePill 常量 221/16), 供诊断页缝隙恢复取药丸实际矩形。
static int s_bannerX = 0, s_bannerW = 0;
static int s_pillX = 0, s_pillW = 0, s_pillY = 0, s_pillH = 0;

// 阶段 6: 待处理恢复请求 (矩形并集合并)。置位时同时清 s_lastDrawMs,
// 与 uiForceRedraw 同: 下一轮 uiTask() 立即执行恢复, 不等 33ms 帧限。
static void requestRestoreBanner(int x, int w) {
  if (s_restoreBanner) {
    int x0 = s_restoreBannerX < x ? s_restoreBannerX : x;
    int x1 = s_restoreBannerX + s_restoreBannerW > x + w
               ? s_restoreBannerX + s_restoreBannerW : x + w;
    s_restoreBannerX = x0; s_restoreBannerW = x1 - x0;
  } else { s_restoreBanner = true; s_restoreBannerX = x; s_restoreBannerW = w; }
  s_lastDrawMs = 0;
}
static void requestRestorePill(int x, int w) {
  if (s_restorePill) {
    int x0 = s_restorePillX < x ? s_restorePillX : x;
    int x1 = s_restorePillX + s_restorePillW > x + w
               ? s_restorePillX + s_restorePillW : x + w;
    s_restorePillX = x0; s_restorePillW = x1 - x0;
  } else { s_restorePill = true; s_restorePillX = x; s_restorePillW = w; }
  s_lastDrawMs = 0;
}

// ---------------- 颜色函数 (data.h 声明, 这里定义) ----------------
uint16_t rgb565(uint8_t r, uint8_t g, uint8_t b) {
  return (uint16_t)(((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3));
}
uint16_t mix565(uint16_t a, uint16_t b, uint8_t t) {  // t: 0-255, a 占 t
  uint8_t ar = (a >> 11) & 0x1F, ag = (a >> 5) & 0x3F, ab = a & 0x1F;
  uint8_t br = (b >> 11) & 0x1F, bg = (b >> 5) & 0x3F, bb = b & 0x1F;
  uint8_t r = (ar * t + br * (255 - t)) / 255;
  uint8_t g = (ag * t + bg * (255 - t)) / 255;
  uint8_t bl = (ab * t + bb * (255 - t)) / 255;
  return (uint16_t)((r << 11) | (g << 5) | bl);
}
uint16_t speedColor5(float kmh) {
  if (kmh <= 40) return rgb565(59, 130, 246);
  if (kmh <= 80) return rgb565(56, 189, 248);
  if (kmh <= 120) return rgb565(250, 204, 21);
  if (kmh <= 130) return rgb565(251, 146, 60);
  return rgb565(248, 113, 113);  // 审查 P3-20：规格红值 (248,113,113)，不用 TFT_RED 纯红
}
uint16_t speedColorMoto(float kmh) {  // 审查 P2-4：机车页 121–124 橙、≥125 红（第 1 页是 121–130 橙、>130 红）
  if (kmh <= 40) return rgb565(59, 130, 246);
  if (kmh <= 80) return rgb565(56, 189, 248);
  if (kmh <= 120) return rgb565(250, 204, 21);
  if (kmh < 125) return rgb565(251, 146, 60);
  return rgb565(248, 113, 113);
}
uint16_t coolantColor(float c) {
  if (c < 60) return rgb565(59, 130, 246);
  if (c <= 100) return TFT_WHITE;
  if (c <= 110) return rgb565(251, 191, 36);  // 审查 P3-21：规格黄值 (251,191,36)，不用 (250,204,21)
  return rgb565(248, 113, 113);  // 审查 P3-21：规格红值 (248,113,113)，不用 TFT_RED 纯红
}
uint16_t voltColor(float v) {
  if (v < 12.2f) return TFT_RED;
  if (v < 12.6f) return rgb565(250, 204, 21);
  if (v <= 14.8f) return rgb565(74, 222, 128);
  if (v <= 15.5f) return rgb565(250, 204, 21);
  return TFT_RED;
}
// ---- King 变体页数字变色 (2026-12-11 10:31 用户定; 只变数字颜色, 标签不动) ----
// 水温: <60 蓝 (冷车), 60-105 白 (正常), >105 红 (过热);
// 电压: <12.2 或 >15.5 红 (沿用安全报警阈值), 12.2-15.5 白;
// 转速数字 (表盘底部): <4000 白, 4000-7000 琥珀 (255,166,0), >=7000 红;
// 读不到显示 "--" 灰色 (C_DIM, 调用方处理)。与 King 页 coolantColor/voltColor
// 阈值不同 (King 水温 100-110 琥珀/110+ 红、电压分档绿/琥珀), 变体页专用。
uint16_t cyberCoolantColor(float c) {
  if (c < 60.0f) return rgb565(59, 130, 246);
  if (c <= 105.0f) return TFT_WHITE;
  return TFT_RED;
}
uint16_t cyberVoltColor(float v) {
  if (v < 12.2f || v > 15.5f) return TFT_RED;
  return TFT_WHITE;
}
uint16_t cyberRpmNumColor(float rpm) {
  if (rpm < 4000.0f) return TFT_WHITE;
  if (rpm < 7000.0f) return rgb565(255, 166, 0);  // 琥珀
  return TFT_RED;
}
// 变体页表盘面: 深色 rgb(16,18,22) (红字版效果图定版; 浅色面上白字 0-6 看不见)。
// King 页沿用浅色 (250,238,238)。
static uint16_t kingDialFaceColor() {
  return (g_page == PAGE_KING_CYBER) ? 0x1082 : rgb565(250, 238, 238);
}
uint16_t intakeColor(float kpa) {  // 表压 (MAP-101)
  if (kpa <= -30) return TFT_WHITE;
  if (kpa <= -10) return rgb565(250, 204, 21);
  return rgb565(251, 146, 60);
}
uint16_t rpmColor(float rpm) {
  if (rpm < 2500) return rgb565(74, 222, 128);
  if (rpm < 4000) return rgb565(251, 191, 36);
  return TFT_RED;
}
// 遥测页石墨橙五段色（审查 P2-6，规格定版，与 mockup v16 一致）
uint16_t graphiteSpeedColor(float kmh) {
  if (kmh <= 40) return rgb565(215, 95, 30);
  if (kmh <= 80) return rgb565(245, 125, 45);
  if (kmh <= 120) return rgb565(255, 160, 70);
  if (kmh <= 130) return rgb565(255, 195, 110);
  return rgb565(255, 230, 180);
}
// 遥测页最高转速四档（审查 P2-7）：<3000 浅金 / 3000–4000 橙 / 4000–4500 深橙 / ≥4500 红
static uint16_t rpmColorTelemetry(float rpm) {
  if (rpm < 3000) return rgb565(255, 230, 180);
  if (rpm < 4000) return rgb565(245, 125, 45);
  if (rpm < 4500) return rgb565(215, 95, 30);
  return rgb565(248, 113, 113);
}

// ---------------- CJK 位图字 (精灵上绘制) ----------------
static const CjkGlyph* cjkFind(const CjkFont& f, uint32_t cp) {
  int lo = 0, hi = f.count - 1;
  while (lo <= hi) {
    int mid = (lo + hi) / 2;
    if (f.glyphs[mid].cp == cp) return &f.glyphs[mid];
    if (f.glyphs[mid].cp < cp) lo = mid + 1; else hi = mid - 1;
  }
  return nullptr;
}
static uint32_t utf8Next(const char*& p) {
  // P2-19 (第三轮 A9): 除后续字节 10xxxxxx 与截断检查外, 再验过长编码、
  // 代理区 (U+D800..U+DFFF)、最大码点 (U+10FFFF) 与非法起始字节 (0xF5..0xF7);
  // 非法序列统一返回 0xFFFD。完整序列 (含过长/代理区/超大码点) 整段消费后返回
  // 一次 0xFFFD; 截断/后续字节非法时只消费 1 字节且不越过 '\0' (原有行为)。
  uint8_t c = (uint8_t)*p;
  if (c == 0) return 0;
  if (c < 0x80) { p++; return c; }
  if ((c & 0xE0) == 0xC0) {
    if (p[1] == '\0' || ((uint8_t)p[1] & 0xC0) != 0x80) { p++; return 0xFFFD; }
    uint32_t cp = (c & 0x1F) << 6; p++;
    cp |= ((uint8_t)*p & 0x3F); p++;
    if (cp < 0x80) return 0xFFFD;  // 过长编码 (0xC0/0xC1 起始, 如 0xC0 0xAF)
    return cp;
  }
  if ((c & 0xF0) == 0xE0) {
    if (p[1] == '\0' || ((uint8_t)p[1] & 0xC0) != 0x80 ||
        p[2] == '\0' || ((uint8_t)p[2] & 0xC0) != 0x80) { p++; return 0xFFFD; }
    uint32_t cp = (c & 0x0F) << 12; p++;
    cp |= ((uint8_t)*p & 0x3F) << 6; p++;
    cp |= ((uint8_t)*p & 0x3F); p++;
    if (cp < 0x800) return 0xFFFD;  // 过长编码 (如 0xE0 0x80 0xAF)
    if (cp >= 0xD800 && cp <= 0xDFFF) return 0xFFFD;  // 代理区, UTF-8 中非法
    return cp;
  }
  if ((c & 0xF8) == 0xF0) {
    if (c > 0xF4) { p++; return 0xFFFD; }  // 0xF5..0xF7 为非法起始字节
    if (p[1] == '\0' || ((uint8_t)p[1] & 0xC0) != 0x80 ||
        p[2] == '\0' || ((uint8_t)p[2] & 0xC0) != 0x80 ||
        p[3] == '\0' || ((uint8_t)p[3] & 0xC0) != 0x80) { p++; return 0xFFFD; }
    uint32_t cp = (c & 0x07) << 18; p++;
    cp |= ((uint8_t)*p & 0x3F) << 12; p++;
    cp |= ((uint8_t)*p & 0x3F) << 6; p++;
    cp |= ((uint8_t)*p & 0x3F); p++;
    if (cp < 0x10000) return 0xFFFD;  // 过长编码 (如 0xF0 0x80 0x80 0xAF)
    if (cp > 0x10FFFF) return 0xFFFD;  // 超过最大码点 (如 0xF4 0x90 0x80 0x80)
    return cp;
  }
  p++;
  return 0xFFFD;
}
int cjkStrWidth(const char* str, const CjkFont& f) {
  const char* p = str;
  int w = 0;
  while (*p) {
    uint32_t cp = utf8Next(p);
    const CjkGlyph* g = cjkFind(f, cp);
    w += g ? g->w : f.size / 2;
  }
  return w;
}
void drawCjkSpr(int x, int y, const char* str, const CjkFont& f, uint16_t color) {
  const char* p = str;
  int cx = x;
  while (*p) {
    uint32_t cp = utf8Next(p);
    const CjkGlyph* g = cjkFind(f, cp);
    if (!g) {
      // DSP-5: 缺字形画可见空心占位框 (半宽 x 字高), 不静默丢字; 首次出现打一行
      // [FONT] 日志 (连续重复不重复打, 防刷屏)。宽度口径不变 (仍计半宽),
      // cjkStrWidth 与绘制一致, 不错位。
      int w = f.size / 2;
      for (int xx = 0; xx < w; xx++) {
        g_draw->drawPixel(cx + xx, y, color);
        g_draw->drawPixel(cx + xx, y + (int)f.size - 1, color);
      }
      for (int yy = 0; yy < (int)f.size; yy++) {
        g_draw->drawPixel(cx, y + yy, color);
        g_draw->drawPixel(cx + w - 1, y + yy, color);
      }
      static uint32_t s_fontMissingLast = 0xFFFFFFFFu;
      if (cp != s_fontMissingLast) {
        s_fontMissingLast = cp;
        Serial.printf("[FONT] missing U+%04X in %upx\n", (unsigned)cp, (unsigned)f.size);
      }
      cx += w;
      continue;
    }
    for (int yy = 0; yy < f.size; yy++) {
      for (int xx = 0; xx < g->w; xx++) {
        int bit = yy * g->w + xx;
        uint8_t b = pgm_read_byte(&f.data[g->off + bit / 8]);
        if (b & (0x80 >> (bit % 8))) g_draw->drawPixel(cx + xx, y + yy, color);
      }
    }
    cx += g->w;
  }
}
// ---------------- 4-bit 灰度 CJK 绘制（King 页问候语，43 号定版 2026-12-09） ----------------
// 与 1-bit drawCjkSpr 同接口风格，字库为 font_cjk_gray4.h（16px Regular，44 字，
// 含 7 句问候语全部用字）。混色：a=0 跳过（透明），a=15 实色，中间按 a/15 与当前
// 绘图目标帧缓冲底色混色（mix565 前景占 a*17/255）。底色从帧缓冲读回：直画读主帧
// 缓冲，Sprite 离屏读 Sprite 缓冲；帧缓冲存 bswap16，读回后换回逻辑 RGB565 再混色。
// 1-bit 路径（drawCjkSpr）原样不动。
// 缺字计数器（43 号）：灰度字库缺字累计次数；问候语用字已全在库，正常为 0。
uint32_t g_gray4MissingCount = 0;
uint32_t g_gray4MissingDistinct = 0;  // 49 号 C：灰度缺字不同码点数（集合见下）
static const CjkGlyph4* cjkFind4(const CjkFont4& f, uint32_t cp) {
  int lo = 0, hi = (int)f.count - 1;
  while (lo <= hi) {
    int mid = (lo + hi) / 2;
    if (f.glyphs[mid].cp == cp) return &f.glyphs[mid];
    if (f.glyphs[mid].cp < cp) lo = mid + 1; else hi = mid - 1;
  }
  return nullptr;
}
static uint16_t readDstPixel565(int x, int y) {
  if (x < 0 || x >= 320 || y < 0 || y >= 240) return 0;
  const uint16_t* fb = nullptr;
  if (g_draw == (TFT_eSPI*)&spr) fb = (const uint16_t*)spr.getPointer();
  else fb = tft.framebuffer();
  if (!fb) return 0;
  return __builtin_bswap16(fb[y * 320 + x]);
}
int cjkStrWidth4(const char* str, const CjkFont4& f) {
  const char* p = str;
  int w = 0;
  while (*p) {
    uint32_t cp = utf8Next(p);
    const CjkGlyph4* g = cjkFind4(f, cp);
    w += g ? g->w : f.size / 2;
  }
  return w;
}
// 49 号：灰度字库唯一实例访问口（ui.h 声明）。font_cjk_gray4.h 的表是 static，
// 只有本文件 include 它，字库只进一份；其余文件经此函数取引用。
// 50 号（GPT 07:18 要求）：本函数是灰度字库唯一访问入口。新增灰度调用点一律
// 经 uiGray4Font16() 取引用，不得在公共头文件里重定义 static 字库实例
// （否则每 include 一次就多拷一份 32KB 字库，49 号首版已实测多出 35,632 B）。
const CjkFont4& uiGray4Font16() { return FONT_GRAY4_16; }
void drawCjkSprGray4(int x, int y, const char* str, const CjkFont4& f, uint16_t color) {
  const char* p = str;
  int cx = x;
  while (*p) {
    uint32_t cp = utf8Next(p);
    const CjkGlyph4* g = cjkFind4(f, cp);
    if (!g) {
      // 43 号：缺字不再静默跳过。画 DSP-5 空心占位框（半宽 x 字高），计数器 +1，
      // 首次出现打一行 [FONT4] 日志（码点 + 绘制位置），与 1-bit drawCjkSpr 同口径。
      int w = f.size / 2;
      for (int xx = 0; xx < w; xx++) {
        g_draw->drawPixel(cx + xx, y, color);
        g_draw->drawPixel(cx + xx, y + (int)f.size - 1, color);
      }
      for (int yy = 0; yy < (int)f.size; yy++) {
        g_draw->drawPixel(cx, y + yy, color);
        g_draw->drawPixel(cx + w - 1, y + yy, color);
      }
      ++g_gray4MissingCount;
      // 49 号 C：去重由单槽 s_gray4MissingLast 改为 16 槽已报告码点集合——同一码点
      // 只在首次出现打一行，不逐帧重复；不同码点数另计 g_gray4MissingDistinct；
      // 集合满后新码点只计数、不再逐个打日志，并一次性提示集合已满。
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
          Serial.printf("[FONT4] missing U+%04X at (%d,%d) count=%lu\n",
                        (unsigned)cp, cx, y, (unsigned long)g_gray4MissingCount);
        } else if (!s_gray4MissingSetFullLogged) {
          s_gray4MissingSetFullLogged = true;
          Serial.printf("[FONT4] missing set full (16 distinct), count=%lu\n",
                        (unsigned long)g_gray4MissingCount);
        }
      }
      cx += w;
      continue;
    }
    for (int yy = 0; yy < f.size; yy++) {
      for (int xx = 0; xx < g->w; xx++) {
        int bit = yy * g->w + xx;
        uint8_t byte = pgm_read_byte(&f.data[g->off + bit / 2]);
        uint8_t a = (bit % 2 == 0) ? (byte >> 4) : (byte & 0x0F);
        if (a == 0) continue;
        if (a == 15) { g_draw->drawPixel(cx + xx, y + yy, color); continue; }
        uint16_t dst = readDstPixel565(cx + xx, y + yy);
        g_draw->drawPixel(cx + xx, y + yy, mix565(color, dst, (uint8_t)(a * 17)));
      }
    }
    cx += g->w;
  }
}
// ---------------- RLE 图片绘制 (精灵上, RleImg 结构) ----------------
// 批量推送版 (阶段 2): 原逐点 drawPixel 约 17us/px, 人物 125x125 约 146ms;
// 按不透明 run 用 setAddrWindow+pushColors 批量推送后约 10ms。
// 输出像素与逐点版完全一致 (同像素、同颜色、同行优先顺序); 编码器保证 run 不跨行 (已验 38 张图 0 跨行)。
static uint16_t s_rleRunBuf[256];
void drawRle(int x, int y, const RleImg* img) {
  const uint8_t* p = img->data;
  int w = img->w, h = img->h;
  for (int yy = 0; yy < h; yy++) {
    int xx = 0;
    while (xx < w) {
      uint8_t flags = *p++;
      uint16_t cnt = (uint16_t)(p[0] | (p[1] << 8)); p += 2;
      if (flags == 0) { xx += cnt; continue; }
      // 不透明 run: 分块拷入对齐缓冲再推送 (RLE 数据未必 2 字节对齐, 不能直接 cast 后 pushColors)
      int done = 0;
      while (done < cnt) {
        int chunk = cnt - done;
        if (chunk > 256) chunk = 256;
        memcpy(s_rleRunBuf, p + done * 2, chunk * 2);
        pushRowColors(x + xx + done, y + yy, s_rleRunBuf, chunk);
        done += chunk;
      }
      p += cnt * 2;
      xx += cnt;
    }
  }
}

// ---------------- 绘图基础 ----------------
static void drawDotGrid(uint16_t dotColor) {
  for (int y = 4; y < 240; y += 8)
    for (int x = 4; x < 320; x += 8)
      g_draw->drawPixel(x, y, dotColor);
}
// 角度转坐标: a 度 (0=12点钟, 顺时针), 返回点
void polar(int cx, int cy, int r, float deg, int& x, int& y) {
  float rad = deg * PI / 180.0f;
  x = cx + (int)(r * sinf(rad));
  y = cy - (int)(r * cosf(rad));
}
// 画一段弧带 (r0..r1, a0..a1 度, 0=12点钟顺时针)
void drawArcBand(int cx, int cy, int r0, int r1, float a0, float a1, uint16_t color) {
  if (a1 < a0) return;
  // 回到 1px 细线 + 0.25° 密步进: drawWideLine 疑似写坏 sprite 右半 (重叠/不显示自它而起), 细线密步进一样能咬合无白缝
  for (float a = a0; a <= a1; a += 0.25f) {
    int x0, y0, x1, y1;
    polar(cx, cy, r0, a, x0, y0);
    polar(cx, cy, r1, a, x1, y1);
    g_draw->drawLine(x0, y0, x1, y1, color);
  }
}
// Bayer 4x4 抖动渐变竖条 (x,y,w,h, 顶色->底色)
static void drawGradDither(int x, int y, int w, int h, uint16_t c0, uint16_t c1) {
  static const uint8_t bayer[4][4] = {
    {0, 8, 2, 10}, {12, 4, 14, 6}, {3, 11, 1, 9}, {15, 7, 13, 5}};
  int denom = h - 1 > 0 ? h - 1 : 1;
  for (int yy = 0; yy < h; yy++) {
    for (int xx = 0; xx < w; xx++) {
      int t = (yy * 255 + bayer[yy % 4][xx % 4] * 16) / denom;
      if (t > 255) t = 255;
      g_draw->drawPixel(x + xx, y + yy, mix565(c0, c1, 255 - t));
    }
  }
}

// King 背景快速填充 (绝对坐标, 与 drawGradDither 同色同 Bayer 相位; 行缓冲 + pushColors 整行推送)
// 全屏 (0,0,320,240) 输出与 drawGradDither(0,0,320,240)+drawDotGrid() 逐像素一致, 但约快 260 倍
// (drawPixel 逐点约 1.58s/全屏; 本函数约 6ms/全屏)。点阵点 (x%8==4 && y%8==4), 与 drawDotGrid 一致。
static void restoreKingBackgroundRect(int x, int y, int w, int h) {
  if (x < 0) { w += x; x = 0; }  // 补3①: 恢复矩形裁剪到屏幕内
  if (y < 0) { h += y; y = 0; }
  if (x + w > 320) w = 320 - x;
  if (y + h > 240) h = 240 - y;
  if (w <= 0 || h <= 0) return;
  static const uint8_t bayer[4][4] = {
    {0, 8, 2, 10}, {12, 4, 14, 6}, {3, 11, 1, 9}, {15, 7, 13, 5}};
  static uint16_t rowBuf[320];
  // fix20c: King 页背景统一纯黑 (用户: 有些黑有些格子; 原右侧渐变抖动+点阵
  // 与左列纯色底不一致)。变体页已删页不可达, 保持原渐变+点阵不动。
  if (g_page == PAGE_KING) {
    for (int xx = 0; xx < w; xx++) rowBuf[xx] = TFT_BLACK;
    for (int yy = 0; yy < h; yy++) pushRowColors(x, y + yy, rowBuf, w);
    return;
  }
  // fix9: 底图已删 (King 变体页已删页不可达), 矩形恢复走代码渐变+点阵。
  const uint16_t c0 = rgb565(16, 20, 28), c1 = rgb565(5, 7, 10);
  const uint16_t dotC = rgb565(20, 24, 30);
  for (int yy = 0; yy < h; yy++) {
    int ay = y + yy;
    for (int xx = 0; xx < w; xx++) {
      int ax = x + xx;
      int t = (ay * 255 + bayer[ay % 4][ax % 4] * 16) / 239;
      if (t > 255) t = 255;
      uint16_t c = mix565(c0, c1, 255 - t);
      if ((ax % 8 == 4) && (ay % 8 == 4)) c = dotC;
      rowBuf[xx] = c;
    }
    pushRowColors(x, ay, rowBuf, w);
  }
}

// ---------------- 插值显示值 (30fps 平滑) ----------------
struct Disp {
  float rpm = 0, speed = 0, coolant = 0, volt = 0, mapKpa = 0, throttle = 0;
  float load = 0, pedal = 0, gpsSpeed = 0, torque = 0, steerBc = 0;
};
static Disp s_disp;
// P1-37: 自检演示影子值。演示只写这里, 绝不写 g_vd (真实数据通路不受影响);
// 自检画面 (经 updateDisp 的 s_disp, 以及 formatTile/Moto 中直接读数的几处)
// 在 g_selfTest 为真时读影子值, 否则读 g_vd。
struct DemoVals {
  float rpm = 0, speed = 0, gpsSpeed = 0, coolant = 0, voltage = 0, load = 0;
  float throttle = 0, mapKpa = 0, torque = 0, runtimeS = 0, tripKm = 0, avgFuel = 0;
  // 2026-12-10 全页自检: 进气温度 (七页共用) + 机油温度/CVT 油温 (Retro 用)。
  float intakeTemp = 0, oilTemp = 0, cvtTemp = 0;
};
static DemoVals s_demo;
static void updateDisp() {
  const float k = 0.35f;  // 一阶低通, 每帧向真实值靠 35%
  auto lp = [&](float& d, float t) { d += (t - d) * k; };
  // P1-37: 自检时向影子演示值靠拢, 不向 g_vd 靠拢 (g_vd 此时是真实值, 不应被演示带偏)
  // DSP-6 (B8 口径统一): 非自检时失效 PID 的平滑值不再冻结旧值, 向 0 靠拢
  // (指针/扫弧/柱状归零位); 数字一律走 formatBigNum/有效性门控显示 "--", 不显示 0。
  // pedal 无演示字段, 自检时仍跟 g_vd.pedal (demo-5 组覆盖); 扭矩门控 = 真扭矩有效或 P_LOAD 有效。
  lp(s_disp.rpm, g_selfTest ? s_demo.rpm : (obdPidValid(P_RPM) ? g_vd.rpm : 0.0f));
  lp(s_disp.speed, g_selfTest ? s_demo.speed : (obdPidValid(P_SPEED) ? g_vd.speed : 0.0f));
  lp(s_disp.coolant, g_selfTest ? s_demo.coolant : (obdPidValid(P_COOLANT) ? g_vd.coolant : 0.0f));
  lp(s_disp.volt, g_selfTest ? s_demo.voltage : (obdPidValid(P_VOLT) ? g_vd.voltage : 0.0f));
  lp(s_disp.mapKpa, g_selfTest ? s_demo.mapKpa : (obdPidValid(P_MAP) ? g_vd.mapKpa : 0.0f));
  lp(s_disp.throttle, g_selfTest ? s_demo.throttle : (obdPidValid(P_THROTTLE) ? g_vd.throttle : 0.0f));
  lp(s_disp.load, g_selfTest ? s_demo.load : (obdPidValid(P_LOAD) ? g_vd.load : 0.0f));
  lp(s_disp.pedal, g_selfTest ? g_vd.pedal : (obdPidValid(P_PEDAL) ? g_vd.pedal : 0.0f));
  lp(s_disp.gpsSpeed, g_selfTest ? s_demo.gpsSpeed : (g_vd.gpsFix ? g_vd.gpsSpeed : 0.0f));
  // 2026-12-10 fix1: 扭矩源门控同步改用 realTorqueFresh (GPT 27 段第二轮)。
  // 原先只看 realTorqueValid, 真扭矩过期且负荷无效时仍放行负荷估算的
  // 冻结旧值 (g_vd.torque = 冻结负荷 x 2); 两源都无效即归 0。
  lp(s_disp.torque, g_selfTest ? s_demo.torque
                               : ((realTorqueFresh(millis()) || obdPidValid(P_LOAD)) ? g_vd.torque : 0.0f));
  lp(s_disp.steerBc, canbusHeard(0x002) ? g_bc.steerAngleBc : 0.0f);
  // BUG 1 补充: RPM 显示值限幅 0-8000 (5 处使用点共用; g_vd.rpm 不动, 只钳显示值)
  if (s_disp.rpm > 8000.0f) s_disp.rpm = 8000.0f;
  if (s_disp.rpm < 0.0f) s_disp.rpm = 0.0f;
}

// B8 (第三轮, 用户批准的冻结 UI 唯一例外): 大数字失效显示 "--"。
// 自检演示不受 OBD 门控 (显示演示值); 只改显示层文本, s_disp 低通滤波本身不动。
static void formatBigNum(char* buf, size_t n, float v, PidIdx pid) {
  if (!g_selfTest && !obdPidValid(pid)) snprintf(buf, n, "--");
  else snprintf(buf, n, "%.0f", v);
}
// B8: 显示用转速。失效时归零 (转速条/扫弧/指针随之归零/归位, 图形不是数字,
// 不画 "--"); 自检演示不受门控。只影响显示层, s_disp 低通滤波本身不动。
static float dispRpmEff() {
  return (g_selfTest || obdPidValid(P_RPM)) ? s_disp.rpm : 0.0f;
}

// ---------------- 曲线/轨迹历史 ----------------
#define HIST_N 100
static float s_tqHist[HIST_N], s_spdHist[HIST_N];
static uint8_t s_histN = 0;
// 阶段 4: 新采样序列计数 (uint32_t)。uiSampleHistory() 每追加一次新采样递增一次,
// 在全部新采样数据写入完成后递增 (GPT 审查要求: 写入后递增, 非写入前)。
// updateMotoCurve() 用 s_histSeq != lastCurveSeq 判断有无新采样; uint32_t 回绕时 != 判断仍有效
// (除非恰好跨越 2^32 次采样未检查, 不可能)。
// 单线程: loop() 顺序执行 uiSampleHistory() (每 100ms) 与 uiTask() (每 33ms), 同一线程,
// 无并发、无 FreeRTOS 任务 (main.cpp loop(); 报告 Q10), 沿用现有数据访问方式, 无需同步机制。
static uint32_t s_histSeq = 0;
// 遥测三曲线 (1 秒采样, 240 点 = 4 分钟滚动)
#define TEL_N 240
static float s_telSpd[TEL_N], s_telRpm[TEL_N], s_telAlt[TEL_N];
static uint16_t s_telN = 0;
// A7 (第三轮, 方案 a): 自检演示历史缓冲, 与正式历史完全隔离。
// 自检期间 uiSampleHistory() 只写这里, 正式数组 s_tqHist/s_spdHist/s_telSpd/
// s_telRpm/s_telAlt 与 s_histN/s_telN/s_histSeq 一律不动; 演示遥测无海拔数据源,
// 海拔记 0, 绝不把真实 g_vd.gpsAlt 写进演示记录 (不出现"演示速度 + 真实海拔"
// 的混合记录)。自检进出时 uiSetSelfTest() 清空本组缓冲 (见 uiSetSelfTest)。
static float s_demoTqHist[HIST_N], s_demoSpdHist[HIST_N];
static uint8_t s_demoHistN = 0;
static uint32_t s_demoHistSeq = 0;
static float s_demoTelSpd[TEL_N], s_demoTelRpm[TEL_N], s_demoTelAlt[TEL_N];
static uint16_t s_demoTelN = 0;
void uiSampleHistory() {
  // A7: 自检时只采样影子演示值并写入 demo 缓冲, 不碰正式历史数组与序列计数;
  // 非自检时照常采样真实值写入正式历史。
  if (g_selfTest) {
    float dTorque = s_demo.torque;
    float dSpeed = s_demo.speed;
    float dGpsSpeed = s_demo.gpsSpeed;
    float dRpm = s_demo.rpm;
    if (s_demoHistN < HIST_N) {
      s_demoTqHist[s_demoHistN] = dTorque;
      s_demoSpdHist[s_demoHistN] = dSpeed;
      s_demoHistN++;
    } else {
      memmove(s_demoTqHist, s_demoTqHist + 1, (HIST_N - 1) * sizeof(float));
      memmove(s_demoSpdHist, s_demoSpdHist + 1, (HIST_N - 1) * sizeof(float));
      s_demoTqHist[HIST_N - 1] = dTorque;
      s_demoSpdHist[HIST_N - 1] = dSpeed;
    }
    if (s_demoTelN < TEL_N) {
      s_demoTelSpd[s_demoTelN] = dGpsSpeed;
      s_demoTelRpm[s_demoTelN] = dRpm;
      s_demoTelAlt[s_demoTelN] = 0.0f;  // 演示无海拔: 记 0, 不混读真实 gpsAlt
      s_demoTelN++;
    } else {
      memmove(s_demoTelSpd, s_demoTelSpd + 1, (TEL_N - 1) * sizeof(float));
      memmove(s_demoTelRpm, s_demoTelRpm + 1, (TEL_N - 1) * sizeof(float));
      memmove(s_demoTelAlt, s_demoTelAlt + 1, (TEL_N - 1) * sizeof(float));
      s_demoTelSpd[TEL_N - 1] = dGpsSpeed;
      s_demoTelRpm[TEL_N - 1] = dRpm;
      s_demoTelAlt[TEL_N - 1] = 0.0f;
    }
    s_demoHistSeq++;
    return;
  }
  // 2026-12-10 fix1: 逐 PID 门控 (GPT 27 段第二轮)。原先车速/转速双双无效
  // 才跳过, 一有效一无效时仍把无效 PID 的旧值采入曲线 (如 ECU 断开后转速
  // 冻结、车速失效, 仍采冻结转速)。主历史 (扭矩+车速) 与遥测三元组
  // (GPS 车速+转速+海拔) 都是同索引成对采样, 要求组内成员同时有效,
  // 否则整组跳过、不写缓冲、不递增 s_histSeq; 曲线停在最后有效点,
  // 不延伸、不画假数据; 重连首帧恢复后自动续采。
  // 扭矩源有效 = 真扭矩新鲜 (realTorqueFresh) 或负荷 PID 有效 (估算口径,
  // 与 s_disp.torque 门控一致; 值本身已由 main.cpp 源头把关)。
  // 遥测三元组目前无读方 (仅写缓冲), 三元组门控为防御性正确。
  // 进监听时 canListenBegin 已调 resetPidValidity 清 linked/valid, 同样跳过。
  const uint32_t nowMs = millis();
  bool pairOk = (realTorqueFresh(nowMs) || obdPidValid(P_LOAD)) && obdPidValid(P_SPEED);
  bool telOk = g_vd.gpsFix && obdPidValid(P_RPM);
  if (!pairOk && !telOk) return;
  if (pairOk) {
    float smpTorque = g_vd.torque;
    float smpSpeed = g_vd.speed;
    if (s_histN < HIST_N) {
      s_tqHist[s_histN] = smpTorque;
      s_spdHist[s_histN] = smpSpeed;
      s_histN++;
    } else {
      memmove(s_tqHist, s_tqHist + 1, (HIST_N - 1) * sizeof(float));
      memmove(s_spdHist, s_spdHist + 1, (HIST_N - 1) * sizeof(float));
      s_tqHist[HIST_N - 1] = smpTorque;
      s_spdHist[HIST_N - 1] = smpSpeed;
    }
    // 阶段 4: 只在主历史有新采样时递增 (曲线刷新的新采样信号)。
    s_histSeq++;
  }
  if (telOk) {
    float smpGpsSpeed = g_vd.gpsSpeed;
    float smpRpm = g_vd.rpm;
    if (s_telN < TEL_N) {
      s_telSpd[s_telN] = smpGpsSpeed;
      s_telRpm[s_telN] = smpRpm;
      s_telAlt[s_telN] = g_vd.gpsAlt;
      s_telN++;
    } else {
      memmove(s_telSpd, s_telSpd + 1, (TEL_N - 1) * sizeof(float));
      memmove(s_telRpm, s_telRpm + 1, (TEL_N - 1) * sizeof(float));
      memmove(s_telAlt, s_telAlt + 1, (TEL_N - 1) * sizeof(float));
      s_telSpd[TEL_N - 1] = smpGpsSpeed;
      s_telRpm[TEL_N - 1] = smpRpm;
      s_telAlt[TEL_N - 1] = g_vd.gpsAlt;
    }
  }
}

// ---------------- 瓦片系统 ----------------
enum TileKind : uint8_t {
  T_COOLANT, T_VOLT, T_MAP_GAUGE, T_INTAKE_T, T_TIMING, T_THROTTLE, T_LOAD, T_MAF,
  T_PEDAL, T_GEAR, T_BLINKER, T_STFT, T_LTFT, T_O2B1, T_O2B2, T_TORQUE_REAL,
  T_STEER_UDS, T_BRAKE_UDS,
  T_THR_CMD, T_TIRE_FL, T_TIRE_FR, T_LAMBDA, T_TIRE_RL, T_FUEL_RATE, T_RAIL,
  T_TIRE_RR, T_VVT_OIL, T_FUEL_LEVEL, T_AMB_T, T_INST_FUEL, T_AVG_FUEL,
  T_TRIP_KM, T_ACCEL0100, T_CVT_TEMP, T_GEAR_RATIO, T_FUEL_REMAIN,
  T_DOOR_FL, T_DOOR_FR, T_DOOR_RL, T_DOOR_RR, T_BOOT, T_SEATBELT,
  T_WHEEL_FL, T_WHEEL_FR, T_WHEEL_RL, T_WHEEL_RR, T_HEADLIGHT, T_BRAKE_LIGHT,
  T_HANDBRAKE, T_CRUISE_SET, T_BRAKE_PEDAL, T_REVERSE, T_BRAKE_PRESS, T_DOOR_COUNT,
  T_LOCKUP, T_SLIP, T_SEC_PRESS, T_PRI_PRESS, T_LINE_PRESS, T_LU_PRESS,
  T_CVT_DETER, T_VIRT_GEAR, T_TARGET_RATIO, T_POWER_HP, T_SPORTS, T_ACCEL_Y,
  T_STEER_TORQUE, T_STEER_RATE, T_ESP, T_OIL_TEMP, T_AC_COMP, T_COOL_FAN, T_RUNTIME,
};
struct TileDef { TileKind kind; const char* label; };

// 格式化一个瓦片: 值/单位/颜色/是否有效
static void formatTile(TileKind k, char* val, size_t valN, char* unit, size_t unitN,
                       uint16_t& color, bool& valid) {
  val[0] = 0; unit[0] = 0; color = TFT_WHITE; valid = true;
  auto num = [&](float v, const char* fmt, const char* u) {
    snprintf(val, valN, fmt, v); snprintf(unit, unitN, "%s", u);
  };
  switch (k) {
    case T_COOLANT:
      valid = obdPidValid(P_COOLANT); if (!valid) return;
      num(s_disp.coolant, "%.0f", "°C"); color = coolantColor(s_disp.coolant); break;
    case T_VOLT:
      valid = obdPidValid(P_VOLT); if (!valid) return;
      num(s_disp.volt, "%.1f", "V"); color = voltColor(s_disp.volt); break;
    case T_MAP_GAUGE: {
      valid = obdPidValid(P_MAP); if (!valid) return;
      float g = s_disp.mapKpa - 101.0f;
      num(g, "%.0f", "kPa"); color = intakeColor(g); break;
    }
    case T_INTAKE_T:
      valid = obdPidValid(P_INTAKE_T); if (!valid) return;
      num(g_vd.intakeTemp, "%.0f", "°C"); break;
    case T_TIMING:
      valid = obdPidValid(P_TIMING); if (!valid) return;
      num(g_vd.timing, "%.1f", "°"); break;
    case T_THROTTLE:
      valid = obdPidValid(P_THROTTLE); if (!valid) return;
      num(s_disp.throttle, "%.0f", "%"); break;
    case T_LOAD:
      valid = obdPidValid(P_LOAD); if (!valid) return;
      num(s_disp.load, "%.0f", "%"); break;
    case T_MAF:
      valid = obdPidValid(P_MAF); if (!valid) return;
      num(g_vd.maf, "%.1f", "g/s"); break;
    case T_PEDAL:
      valid = obdPidValid(P_PEDAL); if (!valid) return;
      num(s_disp.pedal, "%.0f", "%"); break;
    case T_GEAR:
      valid = canbusHeard(0x41F); if (!valid || g_bc.gear < 0) { valid = false; return; }
      snprintf(val, valN, "%s", canbusGearStr(g_bc.gear));
      color = g_bc.gear == 2 ? TFT_RED : (g_bc.gear == 4 ? C_GREEN : TFT_WHITE);
      break;
    case T_BLINKER:
      valid = canbusHeard(0x453); if (!valid) return;
      if (g_bc.blinkerL && g_bc.blinkerR) { snprintf(val, valN, "双闪"); color = C_AMBER; }
      else if (g_bc.blinkerL) { snprintf(val, valN, "左转"); color = C_AMBER; }
      else if (g_bc.blinkerR) { snprintf(val, valN, "右转"); color = C_AMBER; }
      else { snprintf(val, valN, "灭"); color = TFT_WHITE; }
      break;
    case T_STFT:
      valid = obdPidValid(P_STFT); if (!valid) return;
      num(g_vd.stft, "%+.1f", "%"); break;
    case T_LTFT:
      valid = obdPidValid(P_LTFT); if (!valid) return;
      num(g_vd.ltft, "%+.1f", "%"); break;
    case T_O2B1:
      valid = obdPidValid(P_O2B1); if (!valid) return;
      num(g_vd.o2b1, "%.2f", "V"); break;
    case T_O2B2:
      valid = obdPidValid(P_O2B2); if (!valid) return;
      num(g_vd.o2b2, "%.2f", "V"); break;
    case T_TORQUE_REAL:
      // 2026-12-10 fix1: 真扭矩改用统一新鲜度 realTorqueFresh (GPT 27 段第二轮)。
      // 原先只看 realTorqueValid, ECU 断开后在 UDS 3 次失败前一直显冻结旧值;
      // 过期即回落到负荷估算 (灰字), 负荷也无效才 "--"。
      if (realTorqueFresh(millis())) { num(g_vd.realTorque, "%.0f", "N·m"); break; }
      if (obdPidValid(P_LOAD)) { num(s_disp.load * 2.0f, "%.0f", "N·m"); color = C_DIM; break; }
      valid = false; break;
    case T_STEER_UDS:
      if (g_vd.steerValid) { num(g_vd.steerAngle, "%+.1f", "°"); break; }
      // B6 2026-12-05 数据审计修: 原 OR 门会让只听到 0x185 时显示 0x002 的 stale 0。
      // 0x002 侧用平滑值 steerBc, 0x185 侧用 steerAngle2 (0x185 的 18 位转向角), 各认各的帧。
      if (canbusHeard(0x002)) {
        num(s_disp.steerBc, "%+.1f", "°"); color = C_DIM; break;
      }
      if (canbusHeard(0x185)) {
        num(g_bc.steerAngle2, "%+.1f", "°"); color = C_DIM; break;
      }
      valid = false; break;
    case T_BRAKE_UDS:
      // CAN-3 (P1-11 B/B2/B3, 与 GT7 buildState 同口径): 先 CAN 后 UDS。
      // CAN 活取 CAN 踏板值; CAN 过期 + UDS 有效取 UDS 刹车开关; 双路皆断无效 ("--")。
      if (canbusHeard(0x454)) {
        snprintf(val, valN, "%s", g_bc.brakePedal ? "踩下" : "松开");
        color = g_bc.brakePedal ? TFT_RED : C_GREEN; break;
      }
      if (g_vd.brakeValid) {
        snprintf(val, valN, "%s", g_vd.brakeOn ? "踩下" : "松开");
        color = g_vd.brakeOn ? TFT_RED : C_GREEN; break;
      }
      valid = false; break;
    case T_THR_CMD:
      valid = obdPidValid(P_THR_CMD); if (!valid) return;
      num(g_vd.thrCmd, "%.0f", "%"); break;
    case T_TIRE_FL: case T_TIRE_FR: case T_TIRE_RL: case T_TIRE_RR: {
      // P1-14: 显式映射, 不用减法。枚举中 T_TIRE_FL/FR/RL/RR 并不连续
      // (中间夹着 T_LAMBDA/T_FUEL_RATE/T_RAIL), 旧 (k - T_TIRE_FL) 会让
      // RL 算成 3、RR 算成 6 (越界读 tireValid/tireBar)。
      int idx = (k == T_TIRE_FL) ? 0 : (k == T_TIRE_FR) ? 1
              : (k == T_TIRE_RL) ? 2 : 3;
      valid = g_vd.tireValid[idx]; if (!valid) return;
      num(g_vd.tireBar[idx], "%.2f", "bar");
      if (g_vd.tireBar[idx] < 1.8f) color = TFT_RED;
      break;
    }
    case T_LAMBDA:
      valid = obdPidValid(P_LAMBDA); if (!valid) return;
      num(g_vd.lambda_, "%.2f", "λ"); break;
    case T_FUEL_RATE:
      valid = obdPidValid(P_FUEL_RATE); if (!valid) return;
      num(g_vd.fuelRate, "%.1f", "L/h"); break;
    case T_RAIL:
      valid = obdPidValid(P_RAIL_PRESS); if (!valid) return;
      num(g_vd.railPress, "%.0f", "kPa"); break;
    case T_VVT_OIL:
      valid = g_vd.vvtOilValid; if (!valid) return;
      num(g_vd.vvtOilTemp, "%.0f", "°C"); break;
    case T_FUEL_LEVEL:
      valid = obdPidValid(P_FUEL_LEVEL); if (!valid) return;
      num(g_vd.fuelLevel, "%.0f", "%"); break;
    case T_AMB_T:
      valid = obdPidValid(P_AMB_TEMP); if (!valid) return;
      num(g_vd.ambTemp, "%.0f", "°C"); break;
    case T_INST_FUEL:
      // B7 2026-12-05 数据审计修: 与 GT7 同口径, 用 main.cpp 派生的 g_vd.instFuel (MAF 估算,
      // 车速>5 且 MAF 有效; 燃油消耗率 0x5E 只用于平均油耗积分, 不再直接算瞬时油耗)
      // 2026-12-10 残留修: main.cpp P1-36 已在 P_MAF 无效时把 instFuel 清零, 但瓦片仍直读
      // 冻结的 g_vd.speed/g_vd.maf; 补 obdPidValid 门控 (P_SPEED 失效时旧车速不再当除数)。
      if (obdPidValid(P_SPEED) && obdPidValid(P_MAF) &&
          g_vd.speed > 5 && g_vd.maf > 0.1f && g_vd.instFuel > 0) {
        num(g_vd.instFuel, "%.1f", "L/100km");
      } else valid = false;
      break;
    case T_AVG_FUEL:
      // B8 2026-12-05 数据审计修: 与 GT7 同门控 (tripKm>0.1 且 avgFuel>0.1), 否则显 "--" 而不是 0.0
      // P1-37: 自检时读影子演示值。
      valid = ((g_selfTest ? s_demo.tripKm : g_vd.tripKm) > 0.1f &&
               (g_selfTest ? s_demo.avgFuel : g_vd.avgFuel) > 0.1f);
      if (!valid) return;
      num(g_selfTest ? s_demo.avgFuel : g_vd.avgFuel, "%.1f", "L/100km"); break;
    case T_TRIP_KM:
      // P1-37: 自检时读影子演示值。
      num(g_selfTest ? s_demo.tripKm : g_vd.tripKm, "%.1f", "km"); break;
    case T_ACCEL0100:
      if (g_vd.accelResult > 0.01f) num(g_vd.accelResult, "%.1f", "s");
      else valid = false;
      break;
    case T_CVT_TEMP:
      valid = g_vd.cvtTempValid; if (!valid) return;
      num(g_vd.cvtTemp, "%.0f", "°C");
      if (g_vd.cvtTemp > 120) color = TFT_RED;
      else if (g_vd.cvtTemp > 110) color = C_AMBER;
      break;
    case T_GEAR_RATIO:
      valid = g_vd.gearValid; if (!valid) return;
      num(g_vd.gearRatio, "%.2f", ""); break;
    case T_FUEL_REMAIN:
      valid = g_vd.fuelRemainValid; if (!valid) return;
      num(g_vd.fuelRemainL, "%.0f", "L"); break;
    case T_DOOR_FL: case T_DOOR_FR: case T_DOOR_RL: case T_DOOR_RR: {
      valid = canbusHeard(0x454); if (!valid) return;
      int d = g_bc.doorOpen[k - T_DOOR_FL] ? 1 : 0;
      snprintf(val, valN, "%s", d ? "开" : "关");
      color = d ? TFT_RED : C_GREEN; break;
    }
    case T_BOOT:
      valid = canbusHeard(0x454); if (!valid) return;
      snprintf(val, valN, "%s", g_bc.bootOpen ? "开" : "关");
      color = g_bc.bootOpen ? TFT_RED : C_GREEN; break;
    case T_SEATBELT:
      valid = canbusHeard(0x4F9) && g_bc.seatbeltKnown;
      if (!valid) return;
      snprintf(val, valN, "%s", g_bc.seatbeltLatched ? "系好" : "未系");
      color = g_bc.seatbeltLatched ? C_GREEN : TFT_RED; break;
    case T_WHEEL_FL: case T_WHEEL_FR: case T_WHEEL_RL: case T_WHEEL_RR: {
      // B6 2026-12-05 数据审计修: 前轮只认 0x29A, 后轮只认 0x285。原 OR 门会让只听到前轮帧时
      // 后轮也判有效, 显示初始值 0 (假 0 km/h)。
      bool isFront = (k == T_WHEEL_FL || k == T_WHEEL_FR);
      valid = isFront ? canbusHeard(0x29A) : canbusHeard(0x285);
      if (!valid) return;
      float w = k == T_WHEEL_FL ? g_bc.wheelFL : k == T_WHEEL_FR ? g_bc.wheelFR
              : k == T_WHEEL_RL ? g_bc.wheelRL : g_bc.wheelRR;
      num(w, "%.0f", "km/h"); break;
    }
    case T_HEADLIGHT:
      valid = canbusHeard(0x453); if (!valid) return;
      snprintf(val, valN, "%s", g_bc.headlight ? "开" : "关");
      color = g_bc.headlight ? C_AMBER : TFT_WHITE; break;
    case T_BRAKE_LIGHT:
      valid = canbusHeard(0x454); if (!valid) return;
      snprintf(val, valN, "%s", g_bc.brakeLight ? "亮" : "灭");
      color = g_bc.brakeLight ? TFT_RED : TFT_WHITE; break;
    case T_HANDBRAKE:
      valid = g_vd.handbrakeValid; if (!valid) return;
      snprintf(val, valN, "%s", g_vd.handbrake ? "拉起" : "松开");
      color = g_vd.handbrake ? TFT_RED : C_GREEN; break;
    case T_CRUISE_SET:
      valid = g_vd.cruiseSetValid && g_vd.cruiseSet > 0.5f;
      if (!valid) return;
      num(g_vd.cruiseSet, "%.0f", "km/h"); break;
    case T_BRAKE_PEDAL:
      valid = canbusHeard(0x454);
      if (!valid) return;
      snprintf(val, valN, "%s", g_bc.brakePedal ? "踩下" : "松开");
      color = g_bc.brakePedal ? TFT_RED : C_GREEN; break;
    case T_REVERSE:
      if (g_vd.reverseValid) {
        snprintf(val, valN, "%s", g_vd.reverseGear ? "是" : "否");
        color = g_vd.reverseGear ? TFT_RED : TFT_WHITE; break;
      }
      if (canbusHeard(0x41F) && g_bc.gear == 2) {
        snprintf(val, valN, "是"); color = TFT_RED; break;
      }
      if (canbusHeard(0x41F)) { snprintf(val, valN, "否"); break; }
      valid = false; break;
    case T_BRAKE_PRESS:
      // B5 2026-12-05 数据审计修: DID 0x1209 只给了原始计数值, 换算未给出, 不再配 "bar" 单位
      // (错单位比无单位更有害)。上车核对出换算系数后再补单位。
      valid = g_vd.brakePressValid; if (!valid) return;
      num((float)g_vd.brakePressRaw, "%.0f", ""); break;
    case T_DOOR_COUNT: {
      valid = canbusHeard(0x454); if (!valid) return;
      int n = 0;
      for (int i = 0; i < 4; i++) if (g_bc.doorOpen[i]) n++;
      if (g_bc.bootOpen) n++;
      num((float)n, "%.0f", "扇");
      color = n > 0 ? TFT_RED : C_GREEN; break;
    }
    case T_LOCKUP:
      valid = g_vd.slipValid; if (!valid) return;
      snprintf(val, valN, "%s", g_vd.slipRpm < 10 ? "锁止" : "未锁");
      color = g_vd.slipRpm < 10 ? C_GREEN : C_AMBER; break;
    case T_SLIP:
      valid = g_vd.slipValid; if (!valid) return;
      num((float)g_vd.slipRpm, "%.0f", "rpm"); break;
    case T_SEC_PRESS:
      valid = g_vd.secPressValid; if (!valid) return;
      num(g_vd.secPressMPa, "%.2f", "MPa"); break;
    case T_PRI_PRESS:
      valid = g_vd.priPressValid; if (!valid) return;
      num(g_vd.priPressMPa, "%.2f", "MPa"); break;
    case T_LINE_PRESS:
      valid = g_vd.linePressValid; if (!valid) return;
      num(g_vd.linePressMPa, "%.2f", "MPa"); break;
    case T_LU_PRESS:
      valid = false; break;  // 无公开 DID, 显示 --
    case T_CVT_DETER:
      valid = g_vd.cvtDeterValid; if (!valid) return;
      num((float)g_vd.cvtDeter, "%.0f", "");
      if (g_vd.cvtDeter > 210000) color = TFT_RED;
      break;
    case T_VIRT_GEAR:
      valid = false; break;  // 速比->挡位映射待标定
    case T_TARGET_RATIO:
      valid = false; break;  // 22 1210 是实际速比, 不是目标速比
    case T_POWER_HP: {
      // 2026-12-10 残留修: realTorqueValid 只在 UDS 轮询 3 次失败/进监听时才清, ECU 断开后
      // 在扭矩 DID 下次失败前一直滞留旧值; 须叠加链路在线 (g_vd.linked, 2 秒新鲜度) 才认。
      // 转速不再直读冻结的 g_vd.rpm, 须 P_RPM 有效 (负荷估算分支本来就有 P_LOAD 门控)。
      // 2026-12-10 fix1: 真扭矩改用统一新鲜度 realTorqueFresh (GPT 27 段第二轮),
      // linked 门控保留——它是更紧的 2 秒 bound (DID 超时 5 秒), 两门取 min,
      // 去掉 linked 会把断连后过期放宽到 5 秒, 是回归。负荷估算分支不动。
      float tq = (realTorqueFresh(millis()) && g_vd.linked) ? g_vd.realTorque
                 : (obdPidValid(P_LOAD) ? s_disp.load * 2.0f : 0.0f);
      if (obdPidValid(P_RPM) && g_vd.rpm > 50 && tq > 0) num(tq * g_vd.rpm / 9550.0f * 1.3596f, "%.0f", "马力");  // 审查 P3-12：单位 hp → 马力
      else valid = false;
      break;
    }
    case T_SPORTS:
      valid = canbusHeard(0x41F); if (!valid) return;
      snprintf(val, valN, "%s", g_bc.sports ? "运动" : "普通");
      color = g_bc.sports ? C_AMBER : TFT_WHITE; break;
    case T_ACCEL_Y:
      valid = canbusHeard(0x292); if (!valid) return;
      num(g_bc.roughAccel, "%+.2f", "m/s²"); break;
    case T_STEER_TORQUE:
      valid = canbusHeard(0x185); if (!valid) return;
      num(g_bc.steerTorque, "%+.1f", "N·m"); break;
    case T_STEER_RATE:
      valid = canbusHeard(0x002); if (!valid) return;
      num(g_bc.steerRate, "%.0f", "°/s"); break;
    case T_ESP:
      valid = canbusHeard(0x299); if (!valid) return;
      snprintf(val, valN, "%s", g_bc.espDisabled ? "关闭" : "开启");
      color = g_bc.espDisabled ? TFT_RED : C_GREEN; break;
    case T_OIL_TEMP:
      valid = g_vd.oilTemp2095Valid; if (!valid) return;
      num(g_vd.oilTemp2095, "%.0f", "°C"); break;
    case T_AC_COMP:
      valid = g_vd.acCompValid; if (!valid) return;
      snprintf(val, valN, "%s", g_vd.acComp ? "开" : "关");
      color = g_vd.acComp ? C_AMBER : TFT_WHITE; break;
    case T_COOL_FAN:
      valid = g_vd.coolFanValid; if (!valid) return;
      snprintf(val, valN, "%s", g_vd.coolFan ? "开" : "关");
      color = g_vd.coolFan ? C_AMBER : TFT_WHITE; break;
    case T_RUNTIME: {
      // B8 2026-12-05 数据审计修: 与 GT7 同门控, 无 OBD 时显 "--" 而不是 0:00:00
      // P1-37: 自检时读影子演示值 (不走 OBD 门控, 演示本来就是要扫给用户看的)。
      float rtS = g_selfTest ? s_demo.runtimeS : g_vd.runtimeS;
      valid = g_selfTest || obdPidValid(P_RUNTIME); if (!valid) return;
      snprintf(val, valN, "%u:%02u:%02u",
               (unsigned)(rtS / 3600),
               (unsigned)(((uint32_t)rtS / 60) % 60),
               (unsigned)((uint32_t)rtS % 60));
      color = C_CYAN; break;
    }
  }
}

// ---- King 变体页六瓦片: 大字版 (2026-12-11 10:21/10:31 用户定; 仅变体页, King 页不动) ----
// fix2 2026-12-11: 瓦片放大到 68x62 (按红字版效果图, 占满左半边), 标签恢复 4 字全称
// (点火提前/运行时间/平均油耗, CJK_12 48px 放得下), 数值 maxW 放宽到 60px (w-8),
// 选档 font4->font2->CJK_16->CJK_12->CJK_9 (见 drawCyberValueRet)。
// 逐格实测上限 (值宽主机实测, 见报告): 点火角 12.5° font4、水温 81°C font4、
// 电压 14.2V font4、运行时 01:42:13 font2、负荷 28% font4、油耗 7.8L/100km font2。
// 颜色: 水温/电压按 cyberCoolantColor/cyberVoltColor (调用方已覆写 color); 无效
// "--" 用 font4 灰色 (C_DIM), 红叉在右下角 (不压字)。
// 变体页瓦片值自适应绘制 (返回实际宽, 回填所用字高): font4 -> font2 -> CJK_16 ->
// CJK_12 -> CJK_9, 取值 + 单位 (CJK_9, 间隔 0px) 能放进 maxW 的最大一档。
// fix5: 数值改 FreeSans 无衬线 + 横向错 1px 双画加粗 (原图粗黑体式样;
// font4 是旧式数字, 与原图样式完全不同)。档位: FS18(短值) -> FS12 -> font2。
// 返回值宽; fontH 回填基线高 (供单位同基线对齐, 单位不再下标)。
static int drawCyberValueRet(int x, int y, const char* txt, const char* unit, uint16_t color, int maxW, int& fontH) {
  // 长单位 (L/100km) 按原图小一号, 其余单位 CJK_12。
  int uw = unit[0] ? (strlen(unit) > 3 ? cjkStrWidth(unit, FONT_CJK_9) : (strcmp(unit, "°C") == 0 ? 20 : strcmp(unit, "%") == 0 ? 18 : strcmp(unit, "V") == 0 ? 11 : 8)) + 1 : 0;
  const PdFont tiers[3] = {PF_FS18, PF_FS12, PF_FS9};
  for (int i = 0; i < 3; i++) {
    g_draw->setFreeFont(pdFreeFont(tiers[i]));
    g_draw->setTextColor(color, color);
    g_draw->setTextDatum(TL_DATUM);
    int w = g_draw->textWidth(txt) + 1;  // 双画加粗多 1px
    if (w + uw <= maxW) {
      int dy = (i == 0) ? 0 : (i == 1 ? 5 : 3);
      g_draw->setCursor(x, y + dy); g_draw->print(txt);
      g_draw->setCursor(x + 1, y + dy); g_draw->print(txt);
      g_draw->setFreeFont(nullptr);
      fontH = (i == 0) ? 26 : (i == 1 ? 21 : 18);
      return w;
    }
  }
  g_draw->setFreeFont(nullptr);
  g_draw->setTextFont(2);
  g_draw->setTextColor(color, color);
  int w = g_draw->textWidth(txt) + 1;
  g_draw->setCursor(x, y + 6); g_draw->print(txt);
  g_draw->setCursor(x + 1, y + 6); g_draw->print(txt);
  fontH = 22;
  return w;
}
static void drawTileCyber(int x, int y, int w, int h, const TileDef& t) {
  (void)w; (void)h;
  char val[24], unit[16];
  uint16_t color; bool valid;
  formatTile(t.kind, val, sizeof val, unit, sizeof unit, color, valid);
  // fix9: 底图已删, 数值矩形填卡片底色再写动态值 (变体页不可达)。
  // 数值颜色按用户定版阈值 (水温/电压), 其余白色; 无效 "--" 灰色。
  if (valid) {
    if (t.kind == T_COOLANT) color = cyberCoolantColor(s_disp.coolant);
    else if (t.kind == T_VOLT) color = cyberVoltColor(s_disp.volt);
    else if (t.kind == T_RUNTIME) {
      color = TFT_WHITE;
      if (strlen(val) == 7) { memmove(val + 1, val, 8); val[0] = '0'; }
    } else color = TFT_WHITE;
  }
  // 原图数值矩形与左缘 (逐格实测): 左列 x21/21/25, 右列 x95/87/86。
  const int col = (x > 50) ? 1 : 0;
  const int row = (y > 150) ? 2 : (y > 80 ? 1 : 0);
  static const int kRectX[2] = {15, 84};
  static const int kRectY[3] = {62, 130, 194};
  static const int kValX[6] = {21, 95, 21, 87, 25, 86};
  static const int kValY[3] = {64, 132, 196};
  const int idx = row * 2 + col;
  g_draw->fillRect(kRectX[col], kRectY[row], 63, 26, rgb565(24, 27, 34));
  if (!valid) {
    g_draw->setFreeFont(pdFreeFont(PF_FS18));
    g_draw->setTextColor(C_DIM, C_DIM);
    g_draw->setTextDatum(TL_DATUM);
    g_draw->setCursor(kValX[idx], kValY[row]);
    g_draw->print("--");
    g_draw->setFreeFont(nullptr);
    return;
  }
  int fontH = 21;
  int vw = drawCyberValueRet(kValX[idx], kValY[row], val, unit, color,
                             (col == 0 ? 78 : 150) - kValX[idx], fontH);
  if (unit[0]) {
    const uint16_t unitCol = rgb565(225, 225, 228);
    if (strlen(unit) > 3) {
      drawCjkSpr(kValX[idx] + vw + 1, kValY[row] + fontH - 9, unit,
                 FONT_CJK_9, unitCol);
    } else {
      g_draw->setFreeFont(pdFreeFont(PF_FS9));
      g_draw->setTextColor(unitCol, unitCol);
      g_draw->setTextDatum(TL_DATUM);
      int ux = kValX[idx] + vw + 1;
      if (unit[0] == (char)0xC2) {  // ° 在 FreeSans 里是空字形, 手绘小圆
        g_draw->drawCircle(ux + 4, kValY[row] + 8, 3, unitCol);
        if (unit[2]) { g_draw->setCursor(ux + 9, kValY[row] + 7); g_draw->print(unit + 2); }
      } else {
        g_draw->setCursor(ux, kValY[row] + 7);
        g_draw->print(unit);
      }
      g_draw->setFreeFont(nullptr);
    }
  }
}

// ---------------- 数据页头部 ----------------
// ---------------- 顶栏中部状态图标 (第 1/2 页): mockup/icons-dash/ 最终版 ----------------
// 转向灯/大灯自绘实心图标 (ISO 造型)、车门 Gentleface line-round、安全带 ApexECU ISO 7000-0249
// (Icon Monks 版 icons-status/ 已作废, 不用)
// 第 1 页: 9px, 中心 x=160, y=4; 第 2 页: 10px, 中心 x=125, y=4
// 间距 22 样图 = 5.5 实屏 (与渲染脚本 render_king9.py / render_page3_v2.py 同公式)
// 转向灯跟实车同步闪 (~1.5Hz, DBC 位本身随灯闪, 图标直接跟位走)
// 各自来源帧 2 秒内没听到就不显示该图标 (OBD 口收不到广播帧时五个全不显示,
// 不留灰色占位); 安全带位未标定 (seatbeltKnown=false) 时安全带图标也不显示
// 自检时顶栏中部是问候行、暖车横幅时占顶栏中部, 均不画图标
static void drawStatusIcons(int page) {
  if (g_selfTest) return;
  // V-A 2026-12-05: 暖车不再屏蔽驾驶状态图标 (转向灯/大灯), 只屏蔽车辆状态图标
  // (车门/安全带)。转向灯是驾驶安全提示, 暖车时也必须可见。
  bool warm = g_vd.rpm > 100 && g_vd.coolant > -20 && g_vd.coolant < 60;
  int size = page == 0 ? 9 : 10;
  int cx = page == 0 ? 160 : 125;
  const float gap = 5.5f;
  bool h453 = canbusHeard(0x453);
  bool h454 = canbusHeard(0x454);
  bool h4F9 = canbusHeard(0x4F9);
  // kind: 0 左箭头 1 右箭头 2 车门 3 安全带 4 大灯; on=亮色版
  struct Icon { uint8_t kind; bool on; };
  Icon icons[5];
  int n = 0;
  if (h453) {
    icons[n++] = {0, g_bc.blinkerL};
    icons[n++] = {1, g_bc.blinkerR};
  }
  if (!warm && h454) {
    bool anyOpen = g_bc.bootOpen;
    for (int i = 0; i < 4; i++) if (g_bc.doorOpen[i]) anyOpen = true;
    icons[n++] = {2, anyOpen};
  }
  if (!warm && h4F9 && g_bc.seatbeltKnown) {
    icons[n++] = {3, !g_bc.seatbeltLatched};  // 未系 = 亮红
  }
  if (h453) {
    icons[n++] = {4, g_bc.headlight};
  }
  if (n == 0) return;
  static const RleImg* kTab[2][5][2] = {
    {  // 9px (第 1 页)
      {&IMG_ICON_TURN_L_DIM_9, &IMG_ICON_TURN_L_GREEN_9},
      {&IMG_ICON_TURN_R_DIM_9, &IMG_ICON_TURN_R_GREEN_9},
      {&IMG_ICON_DOOR_DIM_9, &IMG_ICON_DOOR_RED_9},
      {&IMG_ICON_BELT_DIM_9, &IMG_ICON_BELT_RED_9},
      {&IMG_ICON_LIGHT_DIM_9, &IMG_ICON_LIGHT_AMBER_9},
    },
    {  // 10px (第 2 页)
      {&IMG_ICON_TURN_L_DIM_10, &IMG_ICON_TURN_L_GREEN_10},
      {&IMG_ICON_TURN_R_DIM_10, &IMG_ICON_TURN_R_GREEN_10},
      {&IMG_ICON_DOOR_DIM_10, &IMG_ICON_DOOR_RED_10},
      {&IMG_ICON_BELT_DIM_10, &IMG_ICON_BELT_RED_10},
      {&IMG_ICON_LIGHT_DIM_10, &IMG_ICON_LIGHT_AMBER_10},
    },
  };
  int si = size == 9 ? 0 : 1;
  float total = size * n + gap * (n - 1);
  float x = cx - total / 2.0f;
  for (int i = 0; i < n; i++) {
    const RleImg* img = kTab[si][icons[i].kind][icons[i].on ? 1 : 0];
    drawRle((int)(x + 0.5f), 4, img);
    x += size + gap;
  }
}

// ---------------- 第 1 页 · 公路之王 ----------------
static const char* greetingText() {
  // 时段问候 (GPS 时间, 无时间用默认); 生日当天换生日问候
  if (g_persist.birthMonth > 0 && g_vd.clkValid &&
      g_vd.clkMon == g_persist.birthMonth && g_vd.clkDay == g_persist.birthDay)
    return "生日快乐，车主";
  if (!g_vd.clkValid) return "欢迎回来，车主";
  int h = g_vd.clkHour;
  if (h >= 5 && h < 11) return "早上好，车主";
  if (h >= 11 && h < 14) return "中午好，车主";
  if (h >= 14 && h < 18) return "下午好，车主";
  if (h >= 18 && h < 23) return "晚上好，车主";
  return "这么晚了，慢点开";
}

static void drawWarmBanner() {
  // 顶部小横幅: 暖车中 · 水温 XX°C (琥珀底黑字)
  // 二期 B 组 (2026-12-10): 启动 60 秒内转速 >3000 时横幅闪烁 (琥珀/红底
  // 每 500ms 交替, 矩形尺寸不变, 不动阶段 6 横幅恢复逻辑; 喇叭 3 声一组
  // 已在 audio.cpp, 60 秒后只闪不响)。engineStartMs==0 (从未启动) 不闪。
  char txt[32];
  snprintf(txt, sizeof txt, "暖车中 · 水温 %.0f°C", g_vd.coolant);
  int w = cjkStrWidth(txt, FONT_CJK_9) + 16;
  int x = (320 - w) / 2;
  // fix15: Arc 新页右上是座舱温度 (标签起 x227), 居中横幅会压住它;
  // 该页横幅左移, 右缘止于 x220 (距温度标签 7px), 左不碰时间 (止 x84)。
  // 其它页居中不变。恢复矩形走 s_bannerX/s_bannerW 记录, 左移后同样正确。
  if (g_page == PAGE_VB_ARC2 && x + w > 220) x = 220 - w;
  uint16_t bg = C_AMBER;
  if (g_vd.engineOn && g_vd.engineStartMs != 0 && g_vd.rpm > 3000 &&
      (millis() - g_vd.engineStartMs) < 60000 &&
      ((millis() / 500) % 2 == 1))
    bg = C_RED;
  g_draw->fillRoundRect(x, 4, w, 16, 8, bg);
  drawCjkSpr(x + 8, 7, txt, FONT_CJK_9, TFT_BLACK);
  s_bannerX = x; s_bannerW = w;  // 阶段 6: 记录屏上横幅矩形
}

static void drawGpsTime(char* buf, size_t n) {
  // fix21b: 统一时钟 (GPS/网络互兜底), 函数名保留防调用点大改。
  if (g_vd.clkValid) {
    // 审查 P1-3：24 小时制，不带 AM/PM（用户 2026-12-02 16:43 定）
    snprintf(buf, n, "%02d:%02d", g_vd.clkHour, g_vd.clkMin);
  } else {
    snprintf(buf, n, "--:--");
  }
}

// ---------------- 第 1 页 · 公路之王 (局部重绘, 阶段 1) ----------------
// King 页瓦片定义 (BUG 3: 标签 "发动机负荷" 改为 "负荷")
static const TileDef kingTiles[6] = {
  // 2026-12-11 页数据: "进气压力" 格是死格 (MAP 0x0B ECU 不回), 换点火提前角。
  // 标签 "点火提前" (4 字 36px, 瓦片 40px 宽放得下, 与 "进气压力" 同宽);
  // 数据 T_TIMING (点火提前角, 1 位小数 °, formatTile 已有 case, obdPidValid 门控)。
  {T_COOLANT, "水温"}, {T_VOLT, "电压"}, {T_TIMING, "点火提前"},
  {T_RUNTIME, "运行时间"}, {T_LOAD, "负荷"}, {T_AVG_FUEL, "平均油耗"},
};
// 变体页专用瓦片顺序 (fix4 2026-12-11, 按用户原图行主序):
// [点火提前, 水温, 电压, 运行时间, 负荷, 平均油耗]。
// King 原页 (第 1 页) 继续用 kingTiles, 不动。
static const TileDef kingCyberTiles[6] = {
  {T_TIMING, "点火提前"}, {T_COOLANT, "水温"}, {T_VOLT, "电压"},
  {T_RUNTIME, "运行时间"}, {T_LOAD, "负荷"}, {T_AVG_FUEL, "平均油耗"},
};
static const int kKingTileX[2] = {12, 52};
static const int kKingTileY[3] = {110, 152, 194};
// 变体页大瓦片 (fix2 2026-12-11: 按红字版效果图, 6 格占满左半边 x8..148、y30..224):
// 68x62, 两列 x={8,80}、三行 y={30,96,162}; 表盘左缘 x=152, 留 4px 间隙。
static const int kCyberTileX[2] = {11, 83};
static const int kCyberTileY[3] = {35, 102, 169};
static const int kCyberTileW = 67, kCyberTileH = 58;

// King 页动态缓存 (比较格式化字符串+颜色, 不比较原始浮点, 防插值噪声无意义刷新)
struct KingTileCache { char valStr[24]; char unitStr[16]; uint16_t color; bool valid; };
struct KingCache {
  bool valid = false;
  char timeStr[16];   // "HH:MM" / 变体页 "HH:MM 星期五" (15 字节 + NUL) / "--:-- --"
  char cabinStr[8];   // "25°C" / "--°C"
  uint32_t iconKey;   // 状态图标键 (见 kingIconKey)
  char speedStr[8]; uint16_t speedColor;
  char rpmStr[8];
  int barWidth; uint16_t barColor;
  KingTileCache tiles[6];
  float sweepEnd; uint16_t sweepColor;   // 扫弧终点 (=-125+250*rpm/8000, 即指针角) / 颜色
  const RleImg* face; bool sleepy;       // 人物 (指针比较; 红闪相位已体现在 face 指针里)
  bool zzzShown;                          // Zzz 跟 sleepy 走
  char dialRpmStr[8]; uint16_t dialRpmColor;  // 变体页表盘底部实时转速数字 (3200/-- + 颜色)
};
static KingCache s_kingCache;
static bool s_kmRebuild = false;  // King 完整重建请求 (另设, 不复用 s_carForce)

// 状态图标缓存键: 覆盖 drawStatusIcons() 的全部输入 (自检/暖车/各帧听到与否/各灯态)。
// V-A 2026-12-05: 暖车时驾驶图标 (转向灯/大灯) 仍画, 故暖车键也要含驾驶位
// (基值 0x200, 与非暖车 0x100 区分, 暖车开始/结束时触发重画); 车门/安全带位
// 暖车时不计入 (暖车时不画, 变化时无需重画)。
static uint32_t kingIconKey() {
  if (g_selfTest) return 1;
  bool warm = g_vd.rpm > 100 && g_vd.coolant > -20 && g_vd.coolant < 60;
  uint32_t k = warm ? 0x200 : 0x100;
  if (canbusHeard(0x453)) {
    k |= 1u << 0;
    if (g_bc.blinkerL) k |= 1u << 1;
    if (g_bc.blinkerR) k |= 1u << 2;
    if (g_bc.headlight) k |= 1u << 3;
  }
  if (!warm) {
    if (canbusHeard(0x454)) {
      k |= 1u << 4;
      bool anyOpen = g_bc.bootOpen;
      for (int i = 0; i < 4; i++) if (g_bc.doorOpen[i]) anyOpen = true;
      if (anyOpen) k |= 1u << 5;
    }
    if (canbusHeard(0x4F9) && g_bc.seatbeltKnown) {
      k |= 1u << 6;
      if (!g_bc.seatbeltLatched) k |= 1u << 7;
    }
  }
  return k;
}
static void resetKingCache() { s_kingCache = KingCache(); }

// ---- King 变体页顶栏 (2026-12-11 10:18/10:19/10:27 用户定) ----
// 左: GPS 时间 + 星期 ("18:47 星期五"; GPS 无效时 "--:-- --"), 与 King 页同位置 (10,4)
// 中: 空 (2026-12-11 10:27 令: WiFi 图标与左右转向灯都不要了, 中间空着)
// 右: 车内温度 (与 King 页相同)。无 "King of the Road" 文字 (固件从未画过该标题,
// 仅用户参考照片里有)、无蓝牙/车/油/电量旧图标。
static const char* kCyberWeekday[7] = {"星期日", "星期一", "星期二", "星期三",
                                       "星期四", "星期五", "星期六"};

// ---- King 顶栏: 时间 / 车内温度 / 状态图标 ----
static void updateKingTopBar(bool force) {
  const bool cyber = (g_page == PAGE_KING_CYBER);
  if (cyber) {
    // 变体页左: 时间 + 星期; 恢复区 (10,4,84,12) ("18:47 星期五" 约 72px)
    char timeBuf[16];
    drawGpsTime(timeBuf, sizeof timeBuf);  // "HH:MM" / "--:--"
    char weekBuf[16] = "--";  // 日期无效 (GPS 无定位/年份超 1900-2049) 时星期显 "--" (与小智页同门控)
    if (g_vd.clkValid && g_vd.clkYear >= 1900 && g_vd.clkYear <= 2049) {
      int w = weekdayOf(g_vd.clkYear, g_vd.clkMon, g_vd.clkDay);
      snprintf(weekBuf, sizeof weekBuf, "%s", kCyberWeekday[w >= 0 && w < 7 ? w : 0]);
    }
    char full[32];  // 32B: 编译器按 timeBuf/weekBuf 各至多 15 字节算 (15+1+15+1=32), 24B 会报 -Werror=format-truncation; 实际最长 "HH:MM 星期六" 仅 15 字节 + NUL, timeStr[16] 够装
    snprintf(full, sizeof full, "%s %s", timeBuf, weekBuf);
    if (force || strcmp(full, s_kingCache.timeStr) != 0) {
      // fix9 代码绘制顶栏; 时间/星期按原图位置 (x11/y10) 叠加。
      restoreKingBackgroundRect(8, 7, 88, 18);
      g_draw->setFreeFont(pdFreeFont(PF_FS9));
      g_draw->setTextColor(TFT_WHITE, TFT_WHITE);
      g_draw->setTextDatum(TL_DATUM);
      g_draw->setCursor(11, 12); g_draw->print(timeBuf);
      g_draw->setCursor(12, 12); g_draw->print(timeBuf);
      int tw2 = g_draw->textWidth(timeBuf) + 1;
      g_draw->setFreeFont(nullptr);
      drawCjkSpr(15 + tw2, 12, weekBuf, FONT_CJK_12, TFT_WHITE);
      strncpy(s_kingCache.timeStr, full, sizeof s_kingCache.timeStr - 1);
      s_kingCache.timeStr[sizeof s_kingCache.timeStr - 1] = 0;
    }
  } else {
  // GPS 时间 (fix20 外部版左上 x6, PF_2); 恢复区左列纯黑底 (0,0,94,20)
  char timeBuf[16];
  drawGpsTime(timeBuf, sizeof timeBuf);
  if (force || strcmp(timeBuf, s_kingCache.timeStr) != 0) {
    g_draw->fillRect(0, 0, 94, 20, TFT_BLACK);
    g_draw->setTextFont(2);
    g_draw->setTextColor(TFT_WHITE, TFT_WHITE);
    g_draw->setTextDatum(TL_DATUM);
    g_draw->setCursor(6, 3);
    g_draw->print(timeBuf);
    strncpy(s_kingCache.timeStr, timeBuf, sizeof s_kingCache.timeStr - 1);
    s_kingCache.timeStr[sizeof s_kingCache.timeStr - 1] = 0;
  }
  }
  // 车内温度, 右对齐止 x=312; 恢复区 (264,4,48,12) (两页相同)
  // 颜色: 变体页按红字版效果图用白色 (无数据 "--°C" 用灰色 C_DIM);
  // King 页有效值金色, 无数据整串 "--°C" 同灰 (fix27 美化03: 单位不留黄)。
  char tmp[16];
  if (g_vd.cabinValid) snprintf(tmp, sizeof tmp, "%.0f°C", g_vd.cabinTemp);
  else snprintf(tmp, sizeof tmp, "--°C");
  uint16_t cabinCol = g_vd.cabinValid ? (cyber ? TFT_WHITE : C_GOLD) : C_DIM;
  if (force || strcmp(tmp, s_kingCache.cabinStr) != 0) {
    if (cyber) {
      // fix7: 车内温度按原图右对齐止 x308, 擦除走背景矩形恢复。
      restoreKingBackgroundRect(278, 7, 34, 18);
      char num[8];
      if (g_vd.cabinValid) snprintf(num, sizeof num, "%.0f", g_vd.cabinTemp);
      else snprintf(num, sizeof num, "--");
      g_draw->setFreeFont(pdFreeFont(PF_FS9));
      g_draw->setTextColor(cabinCol, cabinCol);
      g_draw->setTextDatum(TL_DATUM);
      int nw = g_draw->textWidth(num) + 1;
      int uw = cjkStrWidth("°C", FONT_CJK_12);
      int x0 = 308 - nw - uw;
      g_draw->setCursor(x0, 12); g_draw->print(num);
      g_draw->setCursor(x0 + 1, 12); g_draw->print(num);
      g_draw->setFreeFont(nullptr);
      g_draw->drawCircle(x0 + nw + 4, 16, 2, cabinCol);  // ° 空字形手绘
      drawCjkSpr(x0 + nw + 8, 12, "C", FONT_CJK_12, cabinCol);
    } else {
    restoreKingBackgroundRect(264, 4, 48, 12);
    int tw = cjkStrWidth(tmp, FONT_CJK_12);
    drawCjkSpr(312 - tw, 4, tmp, FONT_CJK_12, cabinCol);
    }
    strncpy(s_kingCache.cabinStr, tmp, sizeof s_kingCache.cabinStr - 1);
    s_kingCache.cabinStr[sizeof s_kingCache.cabinStr - 1] = 0;
  }
  // 变体页顶栏中部空着 (2026-12-11 10:27 令 WiFi/转向灯都不要), 不画 King 页状态图标组。
  if (cyber) return;
  // 顶栏中部 (fix20b 状态文字行已删, 只恢复背景; 恢复区 (100,2,118,18))
  uint32_t key = kingIconKey();
  if (key == 1) {
    // 自检时图标不画; 跳过恢复 (自检问候行占该区域, 恢复会擦掉它; 自检起止触发全页重建, 旧图标已被清掉)
    s_kingCache.iconKey = key;
  } else if (force || key != s_kingCache.iconKey) {
    // 暖车键 (0x200 起) 变化时也先恢复: 暖车可在正常运行中自然开始, 不触发全页重建;
    // 若原先已画出车门/安全带等图标, 不恢复就会残留。V-A 后暖车时驾驶图标仍画,
    // 暖车横幅由 uiDrawBanners() 在无驾驶图标亮起时画 (有转向灯/大灯亮起时横幅让位)。
    // fix20b: 用户 verdict 顶栏状态文字行 (左转/右转/车门/故障) 整行不要,
    // 中间只恢复背景不画任何文字/图标; 时间/车内温度保留, 暖车横幅逻辑不动
    // (横幅由 uiDrawBanners 后画, 让位规则不变)。
    restoreKingBackgroundRect(100, 2, 118, 18);
    s_kingCache.iconKey = key;
  }
}

// ---- King 左列 (fix20 外部改版 page01 左列): 大车速 + 转速条 + 六行长条 ----
// 右侧表盘+人物原版不动 (左列只画 x<94; fix20b 顶栏中部状态文字行已删)。
// 车速变色同外部规则 (0-50白/51-80绿/81-110橙/111+红/无数据灰)。
#define KING_EXT_BG TFT_BLACK  // fix20c 左列底与全页统一纯黑
#define KING_EXT_CARD rgb565(16, 24, 33)
#define KING_EXT_LABEL rgb565(143, 163, 184)
#define KING_EXT_DIM rgb565(107, 119, 133)
#define KING_EXT_LINE rgb565(36, 50, 64)
#define KING_EXT_GREEN rgb565(53, 224, 122)
#define KING_EXT_AMBER rgb565(255, 176, 32)
#define KING_EXT_RED rgb565(255, 64, 64)
#define KING_EXT_ORANGE rgb565(255, 140, 26)
#define KING_EXT_CYAN rgb565(53, 195, 255)

static void updateKingSpeed(bool force) {
  char spd[8];
  formatBigNum(spd, sizeof spd, s_disp.speed, P_SPEED);
  bool ok = g_selfTest || obdPidValid(P_SPEED);
  uint16_t col = KING_EXT_DIM;
  if (ok) {
    int s = (int)(s_disp.speed + 0.5f);
    col = s <= 50 ? TFT_WHITE : s <= 80 ? KING_EXT_GREEN
          : s <= 110 ? KING_EXT_ORANGE : KING_EXT_RED;
  }
  if (force || strcmp(spd, s_kingCache.speedStr) != 0 || col != s_kingCache.speedColor) {
    g_draw->fillRect(0, 20, 94, 58, KING_EXT_BG);
    g_draw->setTextFont(6);
    int vw = g_draw->textWidth(spd);
    g_draw->setTextColor(col, col);
    g_draw->setCursor(46 - vw / 2, 20);
    g_draw->print(spd);
    drawCjkSpr(46 - cjkStrWidth("km/h", FONT_CJK_12) / 2, 64, "km/h",
               FONT_CJK_12, KING_EXT_LABEL);
    strncpy(s_kingCache.speedStr, spd, sizeof s_kingCache.speedStr - 1);
    s_kingCache.speedStr[sizeof s_kingCache.speedStr - 1] = 0;
    s_kingCache.speedColor = col;
  }
}

// ---- King 左列: 转速数字 + 横条 (外部版: 标签左/数字右/86px 条) ----
static void updateKingRpm(bool force) {
  char rpm[8];
  float rpmEff = dispRpmEff();
  formatBigNum(rpm, sizeof rpm, s_disp.rpm, P_RPM);
  int fw = (int)(86.0f * rpmEff / 8000.0f + 0.5f);
  if (fw < 0) fw = 0;
  if (fw > 86) fw = 86;
  uint16_t bc = rpmEff >= 7000 ? KING_EXT_RED : KING_EXT_AMBER;
  if (force || strcmp(rpm, s_kingCache.rpmStr) != 0 ||
      fw != s_kingCache.barWidth || bc != s_kingCache.barColor) {
    g_draw->fillRect(0, 78, 94, 24, KING_EXT_BG);
    drawCjkSpr(4, 79, "转速", FONT_CJK_12, KING_EXT_LABEL);
    g_draw->setTextFont(2);
    g_draw->setTextColor(KING_EXT_AMBER, KING_EXT_AMBER);
    int rw = g_draw->textWidth(rpm);
    g_draw->setCursor(90 - rw, 77);
    g_draw->print(rpm);
    g_draw->fillRoundRect(4, 94, 86, 5, 2, KING_EXT_LINE);
    if (fw > 0) g_draw->fillRoundRect(4, 94, fw, 5, 2, bc);
    strncpy(s_kingCache.rpmStr, rpm, sizeof s_kingCache.rpmStr - 1);
    s_kingCache.rpmStr[sizeof s_kingCache.rpmStr - 1] = 0;
    s_kingCache.barWidth = fw;
    s_kingCache.barColor = bc;
  }
}

// ---- King 六行长条 (外部版顺序: 水温/电压/负荷/油耗/点火/运行) ----
// 油耗单位写清 L/100km (值+单位 CJK_12 整组右对齐); 运行 H:MM/MM:SS。
static const TileKind kKingRowKind[6] = {T_COOLANT, T_VOLT, T_LOAD,
                                         T_AVG_FUEL, T_TIMING, T_RUNTIME};
static const char* kKingRowLabel[6] = {"水温", "电压", "负荷",
                                       "油耗", "点火", "运行"};  // fix22: 估算标注在语音/小智页, King行宽不够不加字
static void updateKingTiles(bool force) {
  if (g_page == PAGE_KING_CYBER) {
    for (int i = 0; i < 6; i++) {
      const TileDef& td = kingCyberTiles[i];
      char val[24], unit[16];
      uint16_t color; bool valid;
      formatTile(td.kind, val, sizeof val, unit, sizeof unit, color, valid);
      if (valid) {
        if (td.kind == T_COOLANT) color = cyberCoolantColor(s_disp.coolant);
        else if (td.kind == T_VOLT) color = cyberVoltColor(s_disp.volt);
      }
      KingTileCache& c = s_kingCache.tiles[i];
      if (force || strcmp(val, c.valStr) != 0 || strcmp(unit, c.unitStr) != 0 ||
          color != c.color || valid != c.valid) {
        drawTileCyber(kCyberTileX[i % 2], kCyberTileY[i / 2], kCyberTileW, kCyberTileH, td);
        strncpy(c.valStr, val, sizeof c.valStr - 1); c.valStr[sizeof c.valStr - 1] = 0;
        strncpy(c.unitStr, unit, sizeof c.unitStr - 1); c.unitStr[sizeof c.unitStr - 1] = 0;
        c.color = color; c.valid = valid;
      }
    }
    return;
  }
  for (int i = 0; i < 6; i++) {
    char val[24], unit[16];
    uint16_t color; bool valid;
    if (kKingRowKind[i] == T_RUNTIME) {
      float rtS = g_selfTest ? s_demo.runtimeS : g_vd.runtimeS;
      valid = g_selfTest || obdPidValid(P_RUNTIME);
      if (valid && rtS >= 3600)
        snprintf(val, sizeof val, "%u:%02u", (unsigned)(rtS / 3600),
                 (unsigned)(((uint32_t)rtS / 60) % 60));
      else if (valid)
        snprintf(val, sizeof val, "%02u:%02u", (unsigned)((uint32_t)rtS / 60),
                 (unsigned)((uint32_t)rtS % 60));
      else snprintf(val, sizeof val, "--");
      unit[0] = 0;
      color = TFT_WHITE;  // fix27 美化04: 运行青->白 (数值白)
    } else {
      formatTile(kKingRowKind[i], val, sizeof val, unit, sizeof unit, color, valid);
      if (!valid) snprintf(val, sizeof val, "--");
      // fix27 美化04 颜色语义: 数值白/故障红 (电压绿->白, 异常仍红),
      // 水温>=105 红, 其余白; 绿只给状态正常, 不兼作普通数值色。
      if (kKingRowKind[i] == T_VOLT)
        color = (s_disp.volt >= 12.2f && s_disp.volt <= 15.5f)
                    ? TFT_WHITE : KING_EXT_RED;
      else if (kKingRowKind[i] == T_COOLANT)
        color = s_disp.coolant >= 105.0f ? KING_EXT_RED : TFT_WHITE;
      else color = TFT_WHITE;
    }
    if (!valid) color = KING_EXT_DIM;
    KingTileCache& c = s_kingCache.tiles[i];
    if (!force && strcmp(val, c.valStr) == 0 && strcmp(unit, c.unitStr) == 0 &&
        color == c.color && valid == c.valid) continue;
    int y = 104 + i * 22;
    g_draw->fillRoundRect(2, y, 90, 20, 4, KING_EXT_CARD);
    drawCjkSpr(6, y + 4, kKingRowLabel[i], FONT_CJK_12, KING_EXT_LABEL);
    if (kKingRowKind[i] == T_AVG_FUEL) {
      // fix22: 油耗组缩小一档 (CJK_9); fix27: fix26 拉丁真宽后
      // "7.8 L/100km" 63px 左缘 x25 压标签, 去空格 (58px) + 右缘
      // 延至 x90 (卡内缘), 左缘 x32 与标签 (止 x30) 脱开。
      // 无数据整组灰 (color已dim)。
      char grp[32];
      snprintf(grp, sizeof grp, "%sL/100km", val);
      drawCjkSpr(90 - cjkStrWidth(grp, FONT_CJK_9), y + 6, grp,
                 FONT_CJK_9, color);
    } else if (unit[0]) {
      int vw = cjkStrWidth(val, FONT_CJK_16);
      drawCjkSpr(75 - vw, y + 2, val, FONT_CJK_16, color);
      // fix22: 无数据单位同灰, 不留彩色单位
      drawCjkSpr(77, y + 5, unit, FONT_CJK_12, valid ? KING_EXT_LABEL : KING_EXT_DIM);
    } else {
      int vw = cjkStrWidth(val, FONT_CJK_16);
      drawCjkSpr(88 - vw, y + 2, val, FONT_CJK_16, color);
    }
    strncpy(c.valStr, val, sizeof c.valStr - 1); c.valStr[sizeof c.valStr - 1] = 0;
    strncpy(c.unitStr, unit, sizeof c.unitStr - 1); c.unitStr[sizeof c.unitStr - 1] = 0;
    c.color = color; c.valid = valid;
  }
}

// ---- King 表盘块 (阶段 2: 静态/动态分离 + 增量重绘) ----
// 表盘几何 (见 KingDialGeo, 按页取; King 页圆心 200,139 (fix20c 下移 8px)、变体页 230,118):
//   King: 黑圈 r106 / 盘面 r90 (浅色面) / wash r55-90 (53.1-100 橙, 100-125 红)
//         / 暗底弧 r98-104 (-125..125) / 固定圈带 r90-104 (53.1-100 橙, 100-125 红)
//         / 双白圈线 r90-91 / r104-105 (-125..125) / 刻度 / 数字 r66 / 指针 / 人物 (138,94)
//         / Zzz (248,81) / "1000R/M" (260,161) / 底部梯形遮罩 y209-245
//   变体: 黑圈 r78 / 盘面 r66 (深色面 rgb(16,18,22)) / 无 wash、无固定圈带
//         / 暗底弧 r72-77 (-125..125) / 双白圈线 r66-67 / r77-78 / 刻度 / 数字 r56
//         / 指针 (针尖 r74) / 人物 (168,73, 盘 r40) / Zzz (265,75)
//         / 底部转速数字 (230,171,font4) / 无梯形遮罩
// 图层顺序 (BUG 1 定版, 扫弧在上): 背景渐变 -> 黑圈 -> 盘面 -> wash -> 暗底弧 -> 固定圈带
//   -> 亮扫弧 -> 双白圈线 -> 刻度 -> 数字 -> 指针 -> 人物 -> Zzz -> "1000R/M"/底部转速数字 -> 梯形遮罩
//   (底部转速数字画在人物之后, 见 updateKingGauge; 刻度/数字颜色变体页与 King 页不同,
//   见 drawKingDialNumber/drawKingCyberTick)
// 增量策略:
//   扫弧: 只画新旧端点差集 (rSweepIn-rSweepOut, 外缘留给静态白圈线不碰); 颜色变整段重画; 下降按角度分段恢复底层。
//   指针: 逐像素擦旧画新 (三角约 400px); 跳过人物不透明区与 "1000R/M"/Zzz 文字区 (它们在指针上层)。
//   人物: RED<->ANGRY 与 SLEEPY<->CALM 两组掩码相同 (RLE 实测差 0px), 直接重画;
//         其余切换只恢复掩码差集像素, 再重画指针+人物+梯形遮罩。
static const int KING_CX = 200, KING_CY = 139;  // fix20c 表盘整体下移 8px (131->139)

// ---- 表盘几何 (fix2 2026-12-11: 变体页与 King 页不同几何) ----
// King 页 (第 1 页) 数值与原来完全一致, 变体页 (第 2 页) 按红字版效果图:
// 表盘右移缩小 (中心 230,118、外径 78), 6 格放大后左半边 x8..148 不再与表盘
// (左缘 152) 碰撞; 人物盘半径 55->40 (assets.h 豆包脸已重编码); 内扇与底部
// 梯形变体页不要 (效果图里没有, 表盘面干净深色); 底部转速数字改放盘内底部。
// g_page 在 drawKing()/updateKingGauge() 等调用点已是当前页, kingGeo() 按页取几何。
struct KingDialGeo {
  int cx, cy;              // 表盘中心
  int rBlack;              // 黑圈半径
  int rFace;               // 盘面半径
  int rNum;                // 刻度数字半径
  int rTickIn, rTickOut;   // 长刻度内外径 (空心框)
  int rTickSIn, rTickSOut; // 短刻度内外径 (径向线)
  int rSweepIn, rSweepOut; // 扫弧带内外径
  int rFanIn;              // 内扇内径 (变体页 0 = 无内扇)
  int rNeedle;             // 针尖半径
  int faceX, faceY;        // 人物 RLE 左上角 (盘心 - (62,45))
  int rpmNumX, rpmNumY;    // 变体页底部转速数字中心 (King 页不用)
  int zzzDx, zzzDy;        // Zzz 相对盘心偏移
  bool hasFan;             // 是否画内扇
  bool hasTrap;            // 是否画底部梯形
};
static const KingDialGeo& kingGeo() {
  static const KingDialGeo kKing = {200, 139, 106, 90, 66, 91, 105, 98, 104,
                                    98, 102, 55, 100, 138, 94, 0, 0,
                                    48, -58, true, true};
  static const KingDialGeo kCyber = {236, 132, 76, 65, 55, 66, 75, 70, 74,
                                     70, 73, 0, 72, 174, 87, 236, 191,
                                     35, -43, false, false};
  return (g_page == PAGE_KING_CYBER) ? kCyber : kKing;
}

// 页面背景渐变+点阵在 (x,y) 的颜色 (与 restoreKingBackgroundRect 同公式, 供逐像素恢复用)
static uint16_t kingBackgroundColor(int x, int y) {
  if (g_page == PAGE_KING) return TFT_BLACK;  // fix20c 纯黑背景 (与 restore 同口径)
  static const uint8_t bayer[4][4] = {
    {0, 8, 2, 10}, {12, 4, 14, 6}, {3, 11, 1, 9}, {15, 7, 13, 5}};
  int t = (y * 255 + bayer[y % 4][x % 4] * 16) / 239;
  if (t > 255) t = 255;
  uint16_t c = mix565(rgb565(16, 20, 28), rgb565(5, 7, 10), 255 - t);
  if ((x % 8 == 4) && (y % 8 == 4)) c = rgb565(20, 24, 30);
  return c;
}

// 行填充式弧带 (阶段 2): 与 drawArcBand 同几何 (r0..r1, a0..a1 度, 0=12点顺时针),
// 但按行算 x 区间后 drawFastHLine 批量推送。像素集与 drawArcBand 在边界 1px 内一致
// (主机仿真验证: 与几何理想集相比, 多画 0px、少画仅中心行 dy==0 的少数边界像素)。
// 用于扫弧增量更新 (drawArcBand 全段约 50ms, 行填充约 5ms；红闪状态每 42ms 翻转一次，须跟得上)。
// 注意: 须 a0<=a1, 角度在 -180..180 内。
// 非 static: 圆形页 (vbpages.cpp) 的金/红/棕带也用行填充画 (drawArcBand 径向细线
// 会在带内留 1px 针孔、透出黑底; 见 32 号报告第 3 项), 与 King 扫弧同款、像素实。
void fillArcBandFast(int cx, int cy, int r0, int r1, float a0, float a1, uint16_t color) {
  if (a1 < a0) return;
  const float DEG = 57.29577951308232f;
  for (int y = cy - r1; y <= cy + r1; y++) {
    if (y < 0 || y >= 240) continue;
    int dy = y - cy;
    int ady = dy < 0 ? -dy : dy;
    if (ady > r1) continue;
    int xo = (int)sqrtf((float)(r1 * r1 - dy * dy));
    int xi = 0;
    if (ady < r0) {
      int n = r0 * r0 - dy * dy;
      int s = (int)sqrtf((float)n);
      xi = (s * s == n) ? s : s + 1;  // ceil
    }
    int segs[2][2]; int nseg = 0;
    if (xi > 0) { segs[0][0] = cx - xo; segs[0][1] = cx - xi; segs[1][0] = cx + xi; segs[1][1] = cx + xo; nseg = 2; }
    else { segs[0][0] = cx - xo; segs[0][1] = cx + xo; nseg = 1; }
    for (int s = 0; s < nseg; s++) {
      int L = segs[s][0], R = segs[s][1];
      // 在 cx 处切分 (dy>0 时角度在 cx 处从 -180 跳到 +180, 分段保证单调)
      int subs[3][2]; int nsub = 0;
      if (L < cx && cx < R) {
        subs[0][0] = L; subs[0][1] = cx - 1;
        subs[1][0] = cx; subs[1][1] = cx;
        subs[2][0] = cx + 1; subs[2][1] = R;
        nsub = 3;
      } else { subs[0][0] = L; subs[0][1] = R; nsub = 1; }
      for (int k = 0; k < nsub; k++) {
        int l = subs[k][0], r = subs[k][1];
        if (l > r) continue;
        // 中心单像素 (dy>0, 正下方, 角 180°): 不在任何扫弧范围 (-125..125) 内, 显式跳过;
        // 原先靠 [180,180] 退化区间经 tanf/ceil/floor 形成空区间, 依赖 tanf(π) 的浮点舍入
        // (GPT 阶段 2 审查, 2026-12-03)。dy<0 的中心像素 (顶部, 角 0°) 不跳过, 走下面 0° 逻辑。
        if (dy > 0 && l == cx && r == cx) continue;
        if (dy == 0) {
          // 中心行: 左段 theta=-90, 右段 theta=+90 (整段同角)
          float ta = (r < cx) ? -90.0f : 90.0f;
          if (ta >= a0 && ta <= a1) {
            int xs = l < 0 ? 0 : l, xe = r > 319 ? 319 : r;
            if (xe >= xs) g_draw->drawFastHLine(xs, y, xe - xs + 1, color);
          }
          continue;
        }
        // 段端点角度 (连续取值: cx 点 dy>0 时取 180 (正下方像素角为 180°, 不在 -125..125 扫弧内);
        // dy<0 时取 0)。原左侧取 -180 会与右侧 +180 拼成 [-180,180] 全角度区间, 误画圆心正下方
        // 中心像素 (200,229..233, 在底部黑色梯形内) 到扫弧/恢复颜色上 (GPT 阶段 2 审查, 2026-12-03)。
        float t_l, t_r;
        if (l == cx) t_l = (dy < 0) ? 0.0f : 180.0f;
        else t_l = atan2f((float)(l - cx), (float)(-dy)) * DEG;
        if (r == cx) t_r = (dy < 0) ? 0.0f : 180.0f;
        else t_r = atan2f((float)(r - cx), (float)(-dy)) * DEG;
        float lo = t_l < t_r ? t_l : t_r, hi = t_l < t_r ? t_r : t_l;
        float i0 = lo > a0 ? lo : a0, i1 = hi < a1 ? hi : a1;
        if (i0 > i1) continue;
        // x = cx - dy*tan(t); 在该段内单调
        float xa = cx - dy * tanf(i0 / DEG), xb = cx - dy * tanf(i1 / DEG);
        if (xa > 10000.0f) xa = 10000.0f;
        if (xa < -10000.0f) xa = -10000.0f;
        if (xb > 10000.0f) xb = 10000.0f;
        if (xb < -10000.0f) xb = -10000.0f;
        int xs = (int)ceilf(xa < xb ? xa : xb), xe = (int)floorf(xa < xb ? xb : xa);
        if (xs < l) xs = l;
        if (xe > r) xe = r;
        if (xs < 0) xs = 0;
        if (xe > 319) xe = 319;
        if (xe >= xs) g_draw->drawFastHLine(xs, y, xe - xs + 1, color);
      }
    }
  }
}

// 表盘静态层在 (x,y) 的颜色 (解析式, 与 drawKingDialStatic 的矢量绘制一致, 边界 1px 内)
// 刻度/数字不在此函数内 (离散元素, 擦除后另行补画)。
static uint16_t kingDialStaticColor(int x, int y) {
  const KingDialGeo& g = kingGeo();
  int dx = x - g.cx, dy = y - g.cy;
  int r2 = dx * dx + dy * dy;
  if (r2 > g.rBlack * g.rBlack) return kingBackgroundColor(x, y);
  // fix5 变体页表盘面解析色 (与 drawKingDialStatic 变体分支一致):
  // 外细环灰白、刻度带深灰、盘面近黑。
  if (g_page == PAGE_KING_CYBER) {
    if (r2 >= 75 * 75) return rgb565(205, 205, 210);
    if (r2 >= 66 * 66) return rgb565(30, 31, 36);
    return 0x1082;
  }
  uint16_t face = kingDialFaceColor();  // 变体页深色面 / King 页浅色面
  float th = atan2f((float)dx, (float)(-dy)) * 57.29577951308232f;
  // 内白圈 rFace..rFace+1 先判 (含 r==rFace 边界): 原代码 r2<=8100 先返回盘面色, r2==8100 的像素
  // (如 (200,41)) 永远到不了白圈判断, 指针擦除会把白圈恢复成盘面色 (GPT 阶段 2 审查, 2026-12-03)。
  if (r2 >= g.rFace * g.rFace && r2 <= (g.rFace + 1) * (g.rFace + 1)) {
    if (th >= -125.0f && th <= 125.0f) return TFT_WHITE;
  }
  if (r2 <= g.rFace * g.rFace) {
    if (g.hasFan && r2 >= g.rFanIn * g.rFanIn) {
      // 内扇饱和色: 混合系数 40 (原 110 偏淡, 实屏看像白色; 用户 2026-12-09 00:52 再报)。
      if (th >= 53.1f && th < 100.0f) return mix565(face, C_ACCENT, 40);
      if (th >= 100.0f && th <= 125.0f) return mix565(face, TFT_RED, 40);
    }
    return face;
  }
  uint16_t c = TFT_BLACK;
  if (r2 >= g.rTickSIn * g.rTickSIn && r2 <= g.rTickSOut * g.rTickSOut) c = rgb565(45, 45, 45);  // 暗底弧
  if (g.hasFan && r2 >= g.rFace * g.rFace && r2 <= g.rTickSOut * g.rTickSOut) {  // 固定圈带 (仅 King 页)
    if (th >= 53.1f && th < 100.0f) c = C_ACCENT;
    else if (th >= 100.0f && th <= 125.0f) c = TFT_RED;
  }
  if (r2 >= g.rTickSOut * g.rTickSOut && r2 <= g.rTickOut * g.rTickOut) {  // 外白圈线
    if (th >= -125.0f && th <= 125.0f) c = TFT_WHITE;
  }
  return c;
}

// 表盘在 (x,y) 的当前颜色: 静态层 + 当前扫弧 (扫弧在静态层之上, 白圈线/刻度/数字之下)
static uint16_t kingDialPixelColor(int x, int y, float sweepEnd, uint16_t sweepColor) {
  if (sweepColor != 0 && sweepEnd > -125.0f) {
    const KingDialGeo& g = kingGeo();
    int dx = x - g.cx, dy = y - g.cy;
    int r2 = dx * dx + dy * dy;
    if (r2 >= g.rSweepIn * g.rSweepIn && r2 <= g.rSweepOut * g.rSweepOut) {
      float th = atan2f((float)dx, (float)(-dy)) * 57.29577951308232f;
      if (th >= -125.0f && th <= sweepEnd) return sweepColor;
    }
  }
  return kingDialStaticColor(x, y);
}

// 人物掩码 (125x125, 1=不透明): 指针擦除/绘制时跳过人物不透明区 (指针在人物下层)
// fix22 (Abort A): 三块掩码原为 static 数组, 合计 3*15625=46875 B 常驻内部
// RAM (BSS), 直接挤占内部堆。改为首次进 King/变体页时从 PSRAM 懒分配
// (PSRAM 空闲约 4.7 MB), 内部堆净增约 46.9 KB。访问模式: 指针擦除/绘制
// 每帧只查指针三角内落入人物框的数百像素, 人物切换时顺序比对/差集
// 15625 B, 均为 cache 友好或量小, PSRAM 延迟可忽略 (fps 待实测复核)。
// 分配失败时指针保持 nullptr, 各调用点判空降级为无掩码绘制, 不崩溃。
static constexpr int kKingFaceMaskBytes = 125 * 125;
static uint8_t* s_kingFaceMask = nullptr;
static uint8_t* s_kingFaceMaskNew = nullptr;
static uint8_t* s_kingFaceMaskRaw = nullptr;
static const RleImg* s_kingFaceMaskFor = nullptr;
static bool kingFaceMasksEnsure() {
  if (!s_kingFaceMask)
    s_kingFaceMask = (uint8_t*)heap_caps_malloc(kKingFaceMaskBytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  if (!s_kingFaceMaskNew)
    s_kingFaceMaskNew = (uint8_t*)heap_caps_malloc(kKingFaceMaskBytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  if (!s_kingFaceMaskRaw)
    s_kingFaceMaskRaw = (uint8_t*)heap_caps_malloc(kKingFaceMaskBytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  if (!s_kingFaceMask || !s_kingFaceMaskNew || !s_kingFaceMaskRaw) {
    Serial.println("[KING] face mask PSRAM alloc failed, drawing without mask");
    return false;
  }
  return true;
}
static void decodeKingFaceMaskRaw(const RleImg* img, uint8_t* mask) {
  const uint8_t* p = img->data;
  int w = img->w, h = img->h;
  int idx = 0;
  for (int yy = 0; yy < h; yy++) {
    int xx = 0;
    while (xx < w) {
      uint8_t flags = *p++;
      uint16_t cnt = (uint16_t)(p[0] | (p[1] << 8)); p += 2;
      if (flags == 0) { for (int i = 0; i < cnt; i++) mask[idx++] = 0; xx += cnt; }
      else { for (int i = 0; i < cnt; i++) mask[idx++] = 1; p += cnt * 2; xx += cnt; }
    }
  }
}

// fix5: 变体页人物按原图缩小 (0.75 倍, 94x94, 在 125 框内偏移 (15,20)):
// 原图人物头宽约 57px, 旧 125 原图不透明区约 80px 宽, 盖住刻度数字。
// 掩码同步缩放进同一 125 框, 指针擦除/人物差集逻辑不变。
static const int kCyberFaceScale = 125, kCyberFaceOffX = 0, kCyberFaceOffY = 0;  // fix7 人物原尺寸, 内容 x196/y92 贴原图
static void decodeKingFaceMask(const RleImg* img, uint8_t* mask) {
  if (!mask) return;  // fix22: PSRAM 分配失败降级, 调用点已判空
  if (g_page != PAGE_KING_CYBER) { decodeKingFaceMaskRaw(img, mask); return; }
  // fix22: raw 中间缓冲同挪 PSRAM (s_kingFaceMaskRaw, kingFaceMasksEnsure
  // 分配); 分配失败时直解进 mask (当前 scale=125/偏移 0 为恒等映射,
  // 结果不变; 若将来改缩放, 该降级路径掩码位置会有偏差, 仅保不崩)。
  if (!s_kingFaceMaskRaw) { decodeKingFaceMaskRaw(img, mask); return; }
  uint8_t* raw = s_kingFaceMaskRaw;
  decodeKingFaceMaskRaw(img, raw);
  memset(mask, 0, 125 * 125);
  for (int dy = 0; dy < kCyberFaceScale; dy++) {
    int sy = dy * 125 / kCyberFaceScale;
    for (int dx = 0; dx < kCyberFaceScale; dx++) {
      int sx = dx * 125 / kCyberFaceScale;
      mask[(kCyberFaceOffY + dy) * 125 + (kCyberFaceOffX + dx)] = raw[sy * 125 + sx];
    }
  }
}
static void drawKingFaceImg(int x, int y, const RleImg* img) {
  if (g_page != PAGE_KING_CYBER) { drawRle(x, y, img); return; }
  // 逐行解 RLE 到行缓冲, 按最近邻采样缩放后整行推送不透明段。
  static uint16_t rowPix[125];
  static uint8_t rowOp[125];
  static uint16_t outBuf[125];
  const uint8_t* p = img->data;
  int curRow = -1;
  for (int dy = 0; dy < kCyberFaceScale; dy++) {
    int sy = dy * 125 / kCyberFaceScale;
    while (curRow < sy) {
      curRow++;
      memset(rowOp, 0, sizeof rowOp);
      int xx = 0;
      while (xx < img->w) {
        uint8_t flags = *p++;
        uint16_t cnt = (uint16_t)(p[0] | (p[1] << 8)); p += 2;
        if (flags == 0) { xx += cnt; continue; }
        for (int i = 0; i < cnt; i++) {
          rowOp[xx + i] = 1;
          memcpy(&rowPix[xx + i], p + i * 2, 2);
        }
        p += cnt * 2;
        xx += cnt;
      }
    }
    int segStart = -1;
    for (int dx = 0; dx <= kCyberFaceScale; dx++) {
      bool op = false;
      uint16_t c = 0;
      if (dx < kCyberFaceScale) {
        int sx = dx * 125 / kCyberFaceScale;
        op = rowOp[sx] != 0;
        c = rowPix[sx];
      }
      if (op && segStart < 0) segStart = dx;
      if (op) outBuf[dx] = c;
      if (!op && segStart >= 0) {
        pushRowColors(x + kCyberFaceOffX + segStart, y + kCyberFaceOffY + dy,
                      outBuf + segStart, dx - segStart);
        segStart = -1;
      }
    }
  }
}

// 表盘刻度 v (0..16) 与数字 v (0..8) 的单独绘制 (静态层共用; 增量恢复时补画)
//
// 大刻度 (v 偶数) 是空心白框 (v9 定版「白框凹口大刻度」: 白框描边、框内透彩色带),
// 不是实心白条。旧版 drawWideLine 3px 实心白条会把橙/红带切成一段段 (漏白)。
// 框几何 (与 mockup/render_king9.py 同值, 4x 缩放): 中心 r98、径向 r91..105、
// 切向半宽 2px、1px 白描边, 框内不画、彩色带直接透出。
// 2026-12-08 用户定夺 (选项 a): 带区内不画白刻度, v=12..16 在函数内跳过。
static void drawKingDialTick(int v) {
  const int cx = KING_CX, cy = KING_CY;
  float deg = -125.0f + v * 15.625f;
  // 2026-12-08 用户定夺 (选项 a): 带区 (橙 53.1..100° / 红 100..125°, 径向
  // r90..104) 内不画白色刻度。v=12..16 (62.5..125°) 落在带区内, 整根跳过:
  // 小刻度 (r98..104) 全在带区内; 大刻度白框 (r91..105) 仅 r104..105 一段
  // 在带外, 但该处已被外白圈线 (r104..105) 覆盖, 跳过整框无可见损失。
  // 带区外的刻度 (v=0..11) 保持原样。
  if (deg >= 53.1f && deg <= 125.0f) return;
  int x0, y0, x1, y1;
  if (v % 2 == 0) {
    // 空心白框: 4 个角 (径向 r91/r105 × 切向 ±2px), 只描边。
    float rad = deg * PI / 180.0f;
    float sr = sinf(rad), cr = cosf(rad);
    int ax = cx + (int)(91 * sr - 2 * cr), ay = cy - (int)(91 * cr + 2 * sr);
    int bx = cx + (int)(105 * sr - 2 * cr), by = cy - (int)(105 * cr + 2 * sr);
    int cxx = cx + (int)(105 * sr + 2 * cr), cy2 = cy - (int)(105 * cr - 2 * sr);
    int dx = cx + (int)(91 * sr + 2 * cr), dy = cy - (int)(91 * cr - 2 * sr);
    g_draw->drawLine(ax, ay, bx, by, TFT_WHITE);
    g_draw->drawLine(bx, by, cxx, cy2, TFT_WHITE);
    g_draw->drawLine(cxx, cy2, dx, dy, TFT_WHITE);
    g_draw->drawLine(dx, dy, ax, ay, TFT_WHITE);
  } else {
    polar(cx, cy, 98, deg, x0, y0);
    polar(cx, cy, 104, deg, x1, y1);
    g_draw->drawLine(x0, y0, x1, y1, TFT_WHITE);
  }
}
static void drawKingDialNumber(int v) {
  const KingDialGeo& g = kingGeo();
  const int cx = g.cx, cy = g.cy;
  float deg = -125.0f + v * 31.25f;
  int x, y;
  polar(cx, cy, g.rNum, deg, x, y);
  // fix5: 变体页数字按原图全白 (含 7/8, 红只在刻度段), FreeSans12 双画加粗;
  // King 页保持 font2 黑字/7-8 红 (v9 定版) 不动。
  if (g_page == PAGE_KING_CYBER) {
    g_draw->setFreeFont(pdFreeFont(PF_FS9));
    g_draw->setTextDatum(MC_DATUM);
    g_draw->setTextColor(TFT_WHITE, TFT_WHITE);
    g_draw->drawString(String(v), x, y);
    g_draw->drawString(String(v), x + 1, y);
    g_draw->setFreeFont(nullptr);
    g_draw->setTextDatum(TL_DATUM);
    return;
  }
  g_draw->setTextFont(2);
  g_draw->setTextDatum(MC_DATUM);
  uint16_t nc = (v >= 7) ? TFT_RED : TFT_BLACK;
  g_draw->setTextColor(nc, nc);
  g_draw->drawString(String(v), x, y);
  g_draw->setTextDatum(TL_DATUM);
}
// 变体页刻度 (2026-12-11 10:33/10:37 用户定): 9 长刻度 (整数 0-8) + 每两整数间
// 3 短刻度, 共 33 根, 沿 250° 均匀排布 (7.8125° 间隔); 7-8 段 (角 >=93.75°) 红,
// 其余白; 不跳带区 (与 King 页 2026-12-08 带区不画刻度不同, 变体页带区刻度照画)。
// 长刻度: 空心框 (与 King 大刻度同几何 r91..105, 切向 ±2px, 框内透彩色带);
// 短刻度: 径向线 r98..104 (与 King 小刻度同几何)。idx 0..32, 角 = -125 + idx*7.8125。
static void drawKingCyberTick(int idx) {
  const KingDialGeo& g = kingGeo();
  const int cx = g.cx, cy = g.cy;
  float deg = -125.0f + idx * 7.8125f;
  // fix5: 按原图细刻度: 长刻度 r68-76 双线、短刻度 r72-76 单线灰白;
  // 7-8 段刻度红 (数字仍全白)。旧空心框+粗白圈像齿轮, 与原图不符。
  uint16_t col = (deg >= 93.75f) ? rgb565(225, 45, 40) : rgb565(235, 235, 238);
  int x0, y0, x1, y1;
  if (idx % 4 == 0) {
    polar(cx, cy, 66, deg, x0, y0);
    polar(cx, cy, 74, deg, x1, y1);
    g_draw->drawLine(x0, y0, x1, y1, col);
    float rad = deg * PI / 180.0f;
    int ox = (int)(cosf(rad) + (cosf(rad) >= 0 ? 0.5f : -0.5f));
    int oy = (int)(sinf(rad) + (sinf(rad) >= 0 ? 0.5f : -0.5f));
    g_draw->drawLine(x0 + ox, y0 + oy, x1 + ox, y1 + oy, col);
  } else {
    polar(cx, cy, 70, deg, x0, y0);
    polar(cx, cy, 74, deg, x1, y1);
    g_draw->drawLine(x0, y0, x1, y1, (deg >= 93.75f) ? col : rgb565(175, 175, 180));
  }
}
static void redrawKingTicksInRange(float a0, float a1) {
  if (g_page == PAGE_KING_CYBER) {
    for (int i = 0; i <= 32; i++) {
      float deg = -125.0f + i * 7.8125f;
      if (deg >= a0 - 0.5f && deg <= a1 + 0.5f) drawKingCyberTick(i);
    }
    return;
  }
  for (int v = 0; v <= 16; v++) {
    float deg = -125.0f + v * 15.625f;
    if (deg >= a0 - 0.5f && deg <= a1 + 0.5f) drawKingDialTick(v);
  }
}
static void redrawKingNumbersInBox(int x, int y, int w, int h) {
  const KingDialGeo& g = kingGeo();
  const int cx = g.cx, cy = g.cy;
  for (int v = 0; v <= 8; v++) {
    float deg = -125.0f + v * 31.25f;
    int nx, ny;
    polar(cx, cy, g.rNum, deg, nx, ny);
    if (nx + 9 >= x && nx - 9 < x + w && ny + 9 >= y && ny - 9 < y + h)
      drawKingDialNumber(v);
  }
}

// 底部黑梯形遮罩 (人物上层, y209-245; 人物切换后补画; 仅 King 页, 变体页没有)
static void drawKingTrapezoid() {
  if (!kingGeo().hasTrap) return;
  // fix20c 随表盘下移 8px: 顶边 201->209, 底边 237->245 (屏外裁剪, 底缘不裁切可见盘面)
  g_draw->fillTriangle(117, 209, 283, 209, 300, 245, TFT_BLACK);
  g_draw->fillTriangle(117, 209, 300, 245, 100, 245, TFT_BLACK);
}

// 表盘静态层 (阶段 2: 从块重绘中分离, 重建时由 drawKingStatic() 一次画好)
// 矢量绘制与阶段 1 完全一致 (drawArcBand, 像素与阶段 1 相同); 扫弧/指针/人物/Zzz/梯形遮罩是动态层, 不在这里。
static void drawKingDialStatic() {
  const KingDialGeo& g = kingGeo();
  const int cx = g.cx, cy = g.cy;
  // fix9: 底图已删, 变体页 (不可达) 表盘走下方矢量绘制。
  uint16_t face = kingDialFaceColor();  // 变体页深色面 / King 页浅色面
  g_draw->fillCircle(cx, cy, g.rBlack, TFT_BLACK);
  g_draw->fillCircle(cx, cy, g.rFace, face);
  // 内扇 (仅 King 页; 变体页效果图里没有, 表盘面干净深色):
  // 行填充画内扇: 内部无针孔, 仅 r55/r90 边界留 1px (内缘贴盘面、外缘贴白圈线, 不可见)。
  // 外带 (r90..104) 与双白圈线不动 (扫弧/白圈另有覆盖)。
  if (g.hasFan) {
    fillArcBandFast(cx, cy, g.rFanIn, g.rFace, 53.1f, 100.0f, mix565(face, C_ACCENT, 40));
    fillArcBandFast(cx, cy, g.rFanIn, g.rFace, 100.0f, 125.0f, mix565(face, TFT_RED, 40));
    drawArcBand(cx, cy, g.rTickSIn, g.rTickSOut, -125, 125, rgb565(45, 45, 45));
    drawArcBand(cx, cy, g.rFace, g.rTickSOut, 53.1f, 100.0f, C_ACCENT);
    drawArcBand(cx, cy, g.rFace, g.rTickSOut, 100.0f, 125.0f, TFT_RED);
  } else {
    // 变体页: 刻度带底统一暗底, 无固定橙/红带 (效果图干净深色面)。
    drawArcBand(cx, cy, g.rTickSIn, g.rTickSOut, -125, 125, rgb565(45, 45, 45));
  }
  drawArcBand(cx, cy, g.rFace, g.rFace + 1, -125, 125, TFT_WHITE);
  drawArcBand(cx, cy, g.rTickSOut, g.rTickOut, -125, 125, TFT_WHITE);
  // 变体页: 33 根刻度 (9 长 + 24 短); King 页: 17 根 (9 长 + 8 短, 带区跳过)
  if (g_page == PAGE_KING_CYBER) {
    for (int i = 0; i <= 32; i++) drawKingCyberTick(i);
  } else {
    for (int v = 0; v <= 16; v++) drawKingDialTick(v);
  }
  for (int v = 0; v <= 8; v++) drawKingDialNumber(v);
  // "1000R/M" 仅 King 页 (变体页改画表盘底部实时转速数字, 见 updateKingGauge)
  if (g_page != PAGE_KING_CYBER) {
    // "1000R/M" 在指针上层, 位置固定: 放静态层, 指针绘制/擦除时跳过该矩形
    g_draw->setTextFont(1);
    g_draw->setTextColor(rgb565(120, 120, 120), rgb565(120, 120, 120));  // 透明底
    g_draw->drawString("1000R/M", 260, 161);  // fix20c 随表盘下移 8px
  }
}

// 恢复扫弧区间底层 (rSweepIn-rSweepOut): <53.1 暗底弧, 53.1-100 固定橙带, 100-125 固定红带
// (变体页无固定带, 恢复即暗底)。
static void kingRestoreSweepRange(float a0, float a1) {
  const KingDialGeo& g = kingGeo();
  const int cx = g.cx, cy = g.cy;
  if (a0 < 53.1f) {
    float e = a1 < 53.1f ? a1 : 53.1f;
    if (e > a0) fillArcBandFast(cx, cy, g.rSweepIn, g.rSweepOut, a0, e, rgb565(45, 45, 45));
  }
  if (!g.hasFan) return;
  if (a1 > 53.1f && a0 < 100.0f) {
    float s = a0 > 53.1f ? a0 : 53.1f, e = a1 < 100.0f ? a1 : 100.0f;
    if (e > s) fillArcBandFast(cx, cy, g.rSweepIn, g.rSweepOut, s, e, C_ACCENT);
  }
  if (a1 > 100.0f) {
    float s = a0 > 100.0f ? a0 : 100.0f;
    if (a1 > s) fillArcBandFast(cx, cy, g.rSweepIn, g.rSweepOut, s, a1, TFT_RED);
  }
}

// 扫弧增量更新 (rSweepIn-rSweepOut; 外缘留给静态白圈线, 不碰)
static void drawKingNeedle(float na, const uint8_t* faceMask, bool sleepy);  // 前向声明 (P2-21: updateKingSweep 颜色变化后补画指针)
static void updateKingSweep(float newEnd, uint16_t newColor) {
  // 变体页无扫弧, 增量路径不重描 (fix9 底图已删)。
  if (g_page == PAGE_KING_CYBER) {
    s_kingCache.sweepEnd = newEnd;
    s_kingCache.sweepColor = 0;
    return;
  }
  const KingDialGeo& g = kingGeo();
  const int cx = g.cx, cy = g.cy;
  float oldEnd = s_kingCache.sweepEnd;
  uint16_t oldColor = s_kingCache.sweepColor;
  float lo = 0, hi = 0;
  bool colorChanged = (newColor != oldColor);
  if (colorChanged) {
    if (newColor == 0) {
      // 扫弧关闭 (rpm<=10): 恢复整个旧扫弧范围 (-125, oldEnd), 不画新的。
      // 原逻辑只恢复 (newEnd, oldEnd) 尾部, 会在起点附近留一小段旧扫弧 (GPT 阶段 2 审查, 2026-12-03)。
      if (oldEnd > -125.0f) kingRestoreSweepRange(-125.0f, oldEnd);
    } else {
      if (newEnd < oldEnd) kingRestoreSweepRange(newEnd, oldEnd);
      if (newEnd > -125.0f)
        fillArcBandFast(cx, cy, g.rSweepIn, g.rSweepOut, -125.0f, newEnd, newColor);
    }
    lo = -125.0f; hi = newEnd > oldEnd ? newEnd : oldEnd;
  } else if (newEnd > oldEnd) {
    // 同色上升: 无扫弧 (newColor==0, rpm<=10) 时不画; 原逻辑用颜色 0 (RGB565 黑)
    // 画扫弧, 会把暗底 (45,45,45) 盖成黑色 (GPT 阶段 2 审查, 2026-12-03)。
    if (newColor != 0)
      fillArcBandFast(cx, cy, g.rSweepIn, g.rSweepOut, oldEnd - 0.5f, newEnd, newColor);
    lo = oldEnd - 0.5f; hi = newEnd;
  } else if (newEnd < oldEnd) {
    kingRestoreSweepRange(newEnd, oldEnd);
    lo = newEnd; hi = oldEnd;
  } else {
    return;
  }
  redrawKingTicksInRange(lo - 0.5f, hi + 0.5f);
  // P2-21 (方案 A: 颜色变化后补画一次指针): 指针尖在 r100, 落在扫弧带 r98-102 内。
  // 转速 >=4500 红闪时颜色每 42ms 翻一次、角度不动, 扫弧重画会盖住指针尖,
  // 而 updateKingGauge 只在角度变化时才重画指针, 尖会被红闪吃掉。
  // 角度变化时随后 erase/draw 指针还会再画一次新指针, 本次补画幂等, 无害。
  if (colorChanged && newColor != 0 && newEnd > -125.0f)
    drawKingNeedle(newEnd, s_kingFaceMask, s_kingCache.sleepy);
  s_kingCache.sweepEnd = newEnd;
  s_kingCache.sweepColor = newColor;
}

// 指针几何: 尖端 polar(rNeedle, na), 底边为过圆心、垂直于指针方向的 8px 线段
static void kingNeedleVerts(float na, int& ax, int& ay, int& bx, int& by, int& px2, int& py2) {
  const KingDialGeo& g = kingGeo();
  const int cx = g.cx, cy = g.cy;
  polar(cx, cy, g.rNeedle, na, ax, ay);
  float rad = na * PI / 180.0f;
  if (g_page == PAGE_KING_CYBER) {
    // fix5: 原图指针是粗橙楔 (底边在 r14 处半宽 5, 针尖到刻度带),
    // 旧细三角被人物头发盖住几乎看不见。
    int bcx, bcy;
    polar(cx, cy, 14, na, bcx, bcy);
    bx = bcx + (int)(3 * cosf(rad));
    by = bcy + (int)(3 * sinf(rad));
    px2 = bcx - (int)(3 * cosf(rad));
    py2 = bcy - (int)(3 * sinf(rad));
    return;
  }
  bx = cx + (int)(4 * cosf(rad));
  by = cy + (int)(4 * sinf(rad));
  px2 = cx - (int)(4 * cosf(rad));
  py2 = cy - (int)(4 * sinf(rad));
}
// 点在三角形内 (边函数, 含边界; 擦除与绘制用同一判定, 保证一致)
static bool kingPointInTri(int px, int py, int ax, int ay, int bx, int by, int cx2, int cy2) {
  int d1 = (px - bx) * (ay - by) - (ax - bx) * (py - by);
  int d2 = (px - cx2) * (by - cy2) - (bx - cx2) * (py - cy2);
  int d3 = (px - ax) * (cy2 - ay) - (cx2 - ax) * (py - ay);
  bool hasNeg = (d1 < 0) || (d2 < 0) || (d3 < 0);
  bool hasPos = (d1 > 0) || (d2 > 0) || (d3 > 0);
  return !(hasNeg && hasPos);
}
// 指针是否与上层文字区重叠 (绘制/擦除时跳过: 文字在指针上层, 不能盖也不能擦)
static bool kingNeedleSkipText(int x, int y, bool sleepy) {
  // "1000R/M" 仅 King 页有 (变体页改画底部转速数字, 该区无文字, 指针不留缺口)
  if (g_page != PAGE_KING_CYBER &&
      x >= 259 && x < 259 + 44 && y >= 160 && y < 160 + 10) return true;
  if (sleepy) {
    const KingDialGeo& g = kingGeo();
    if (x >= g.cx + g.zzzDx - 1 && x < g.cx + g.zzzDx + 21 &&
        y >= g.cy + g.zzzDy - 1 && y < g.cy + g.zzzDy + 17) return true;  // Zzz
  }
  return false;
}
// 指针擦除: 把旧三角逐像素恢复为表盘当前色 (静态+当前扫弧)
static void eraseKingNeedle(float oldAngle) {
  int ax, ay, bx, by, px2, py2;
  kingNeedleVerts(oldAngle, ax, ay, bx, by, px2, py2);
  int x0 = ax < bx ? (ax < px2 ? ax : px2) : (bx < px2 ? bx : px2);
  int x1 = ax > bx ? (ax > px2 ? ax : px2) : (bx > px2 ? bx : px2);
  int y0 = ay < by ? (ay < py2 ? ay : py2) : (by < py2 ? by : py2);
  int y1 = ay > by ? (ay > py2 ? ay : py2) : (by > py2 ? by : py2);
  x0 -= 1; y0 -= 1; x1 += 1; y1 += 1;
  if (x0 < 0) x0 = 0;
  if (y0 < 0) y0 = 0;
  if (x1 > 319) x1 = 319;
  if (y1 > 239) y1 = 239;
  for (int y = y0; y <= y1; y++) {
    for (int x = x0; x <= x1; x++) {
      if (!kingPointInTri(x, y, ax, ay, bx, by, px2, py2)) continue;
      if (kingNeedleSkipText(x, y, s_kingCache.sleepy)) continue;
      const KingDialGeo& g = kingGeo();
      if (x >= g.faceX && x < g.faceX + 125 && y >= g.faceY && y < g.faceY + 125 && s_kingFaceMaskFor != nullptr && s_kingFaceMask != nullptr) {
        if (s_kingFaceMask[(y - g.faceY) * 125 + (x - g.faceX)]) continue;  // 人物不透明区, 指针被盖住, 不动
      }
      g_draw->drawPixel(x, y, kingDialPixelColor(x, y, s_kingCache.sweepEnd, s_kingCache.sweepColor));
    }
  }
  // 指针擦除可能擦到刻度 (指针尖在 r100, 与 r93-104 的刻度线重叠): 补画该角度附近的刻度
  // 变体页擦除走解析色恢复, 不再矢量补画。
  if (g_page != PAGE_KING_CYBER) {
    redrawKingTicksInRange(oldAngle - 3.0f, oldAngle + 3.0f);
    redrawKingNumbersInBox(x0, y0, x1 - x0 + 1, y1 - y0 + 1);
  }
}
// 指针绘制: 逐像素画新三角 (与擦除同一判定); 跳过人物不透明区与上层文字区
static void drawKingNeedle(float na, const uint8_t* faceMask, bool sleepy) {
  int ax, ay, bx, by, px2, py2;
  kingNeedleVerts(na, ax, ay, bx, by, px2, py2);
  int x0 = ax < bx ? (ax < px2 ? ax : px2) : (bx < px2 ? bx : px2);
  int x1 = ax > bx ? (ax > px2 ? ax : px2) : (bx > px2 ? bx : px2);
  int y0 = ay < by ? (ay < py2 ? ay : py2) : (by < py2 ? by : py2);
  int y1 = ay > by ? (ay > py2 ? ay : py2) : (by > py2 ? by : py2);
  x0 -= 1; y0 -= 1; x1 += 1; y1 += 1;
  if (x0 < 0) x0 = 0;
  if (y0 < 0) y0 = 0;
  if (x1 > 319) x1 = 319;
  if (y1 > 239) y1 = 239;
  for (int y = y0; y <= y1; y++) {
    for (int x = x0; x <= x1; x++) {
      if (!kingPointInTri(x, y, ax, ay, bx, by, px2, py2)) continue;
      if (kingNeedleSkipText(x, y, sleepy)) continue;
      const KingDialGeo& g = kingGeo();
      if (faceMask != nullptr && x >= g.faceX && x < g.faceX + 125 && y >= g.faceY && y < g.faceY + 125) {
        if (faceMask[(y - g.faceY) * 125 + (x - g.faceX)]) continue;
      }
      g_draw->drawPixel(x, y, (g_page == PAGE_KING_CYBER) ? rgb565(242, 115, 32) : C_ACCENT);  // fix6 豆包指针橙意图色 (0xF260 偏红, 按原图校正)
    }
  }
}

// 人物切换 (阶段 2): 掩码相同直接重画; 掩码不同只恢复差集像素, 再重画指针+人物+梯形遮罩
// angleChanged: 本帧指针角度是否变了 (变了则须在人物前重画指针, 因差集恢复/Zzz擦除可能擦到指针)
static void updateKingFace(const RleImg* newFace, bool newSleepy, bool angleChanged) {
  const RleImg* oldFace = s_kingCache.face;
  bool oldSleepy = s_kingCache.sleepy;
  if (newFace == oldFace && newSleepy == oldSleepy && !angleChanged) return;
  kingFaceMasksEnsure();  // fix22: PSRAM 懒分配 (失败则下方判空降级)
  decodeKingFaceMask(newFace, s_kingFaceMaskNew);
  bool sameMask = (s_kingFaceMaskFor != nullptr && s_kingFaceMask != nullptr && s_kingFaceMaskNew != nullptr);
  if (sameMask) {
    for (int i = 0; i < 125 * 125; i++) {
      if (s_kingFaceMask[i] != s_kingFaceMaskNew[i]) { sameMask = false; break; }
    }
  }
  if (!sameMask) {
    // 只恢复差集像素 (旧不透明 -> 新透明): 恢复为静态表盘色 (扫弧不进人物矩形, 不用带扫弧)
    // P2-18: 记下差集包围盒, 恢复后补画盒内表盘数字 (数字在人物下层, 差集恢复会擦掉
    // 落在旧人物不透明区内的数字像素; 须在人物重画前补画, 顺序与 eraseKingNeedle 一致)。
    int dx0 = 320, dy0 = 240, dx1 = -1, dy1 = -1;
    const KingDialGeo& g = kingGeo();
    for (int i = 0; s_kingFaceMask != nullptr && s_kingFaceMaskNew != nullptr && i < 125 * 125; i++) {
      if (s_kingFaceMask[i] && !s_kingFaceMaskNew[i]) {
        int x = g.faceX + (i % 125), y = g.faceY + (i / 125);
        g_draw->drawPixel(x, y, kingDialStaticColor(x, y));
        if (x < dx0) dx0 = x;
        if (x > dx1) dx1 = x;
        if (y < dy0) dy0 = y;
        if (y > dy1) dy1 = y;
      }
    }
    if (dx1 >= 0 && g_page != PAGE_KING_CYBER) redrawKingNumbersInBox(dx0, dy0, dx1 - dx0 + 1, dy1 - dy0 + 1);
  }
  // 擦旧 Zzz (之前显示、现在不显示): 恢复静态色
  {
    const KingDialGeo& g = kingGeo();
    if (oldSleepy && !newSleepy) {
      for (int y = g.cy + g.zzzDy - 1; y < g.cy + g.zzzDy + 17; y++)
        for (int x = g.cx + g.zzzDx - 1; x < g.cx + g.zzzDx + 21; x++)
          g_draw->drawPixel(x, y, kingDialStaticColor(x, y));
    }
  }
  // 重画指针 (差集恢复或 Zzz 擦除可能擦到指针; 掩码相同且角度未变且 Zzz 未擦时跳过)
  if (!sameMask || angleChanged || (oldSleepy && !newSleepy))
    drawKingNeedle(s_kingCache.sweepEnd, s_kingFaceMaskNew, newSleepy);
  // 画新人物
  drawKingFaceImg(kingGeo().faceX, kingGeo().faceY, newFace);
  // 画新 Zzz (在指针与人物上层)
  if (newSleepy) {
    g_draw->setTextFont(2);
    g_draw->setTextColor(rgb565(80, 140, 255), rgb565(80, 140, 255));  // 透明底
    g_draw->drawString("Zzz", kingGeo().cx + kingGeo().zzzDx, kingGeo().cy + kingGeo().zzzDy);
  }
  // 补梯形遮罩 (差集恢复可能擦到 y209-216 的遮罩顶部)
  drawKingTrapezoid();
  // 更新掩码与缓存
  if (s_kingFaceMask != nullptr && s_kingFaceMaskNew != nullptr) {
    memcpy(s_kingFaceMask, s_kingFaceMaskNew, kKingFaceMaskBytes);
    s_kingFaceMaskFor = newFace;
  } else {
    s_kingFaceMaskFor = nullptr;
  }
  s_kingCache.face = newFace;
  s_kingCache.sleepy = newSleepy;
  s_kingCache.zzzShown = newSleepy;
}

// ---- 变体页表盘底部实时转速数字 (2026-12-11 10:28/10:31 用户定; fix2 2026-12-11
// 按红字版效果图移到盘内底部 (230,171), 字体 font4) ----
// 位置: 表盘底部中央, font4 大号字; 颜色随转速: <4000 白、
// 4000-7000 琥珀 (255,166,0)、>=7000 红; 读不到显示 "--" 灰色 (C_DIM)。
// 动态层元素, 画在人物之后。指针 (针尖 r74, 到 y<=192)、扫弧 (角 -125..125)、
// 人物 (盘 r40, 底 y158) 均不与数字矩形 (y157..185) 重叠, 除底部刻度外不互相
// 擦除。恢复: 逐像素填静态+扫弧色, 再补画矩形内的底部刻度与数字 (0/8 不在矩形内,
// 补画是幂等兜底)。
static void drawKingCyberRpmNum(const char* s, uint16_t col) {
  const KingDialGeo& g = kingGeo();
  // fix7: 原图 3200 高约 14px, FreeSans9 双画加粗贴原图字高。
  // pdText 走 g_draw? pdText 用 uiTft, 离屏时不可用; 这里手动同口径。
  g_draw->setFreeFont(pdFreeFont(PF_FS9));
  g_draw->setTextDatum(MC_DATUM);
  g_draw->setTextColor(col, col);  // 透明底
  g_draw->drawString(s, g.rpmNumX, g.rpmNumY);
  g_draw->drawString(s, g.rpmNumX + 1, g.rpmNumY);
  g_draw->setFreeFont(nullptr);
  g_draw->setTextDatum(TL_DATUM);
}
static void restoreKingCyberRpmNumRect() {
  // fix9: 底图已删, 按表盘解析色逐像素恢复底部转速矩形。
  for (int yy = 180; yy < 202; yy++)
    for (int xx = 200; xx < 258; xx++)
      g_draw->drawPixel(xx, yy, kingDialStaticColor(xx, yy));
}

// ---- King 表盘动态更新 (阶段 2 增量版) ----
static void updateKingGauge(bool force) {
  const KingDialGeo& g = kingGeo();
  const int cx = g.cx, cy = g.cy;
  // B8: 扫弧/指针/人物按失效归零的显示转速算 (失效时扫弧归零、人物回 0 转态);
  // 自检演示不受门控。
  float rpmEff = dispRpmEff();
  float sweepEnd = -125.0f + 250.0f * (rpmEff / 8000.0f);
  // King 变体页 (PAGE_KING_CYBER): 豆包 4 表情, 新四档 (2000/3000/4000, 左闭右开),
  // 红温门槛 4000 (King 页仍为 4500); 其余 (King 页) 沿用宝马小人面孔集。
  const bool cyber = (g_page == PAGE_KING_CYBER);
  uint16_t sc = 0;
  // fix4: 变体页原图无彩色扫弧 (白刻度 + 7-8 红区 + 橙指针), 青/橙/红扫弧
  // 是 King 页设计, 变体页关掉 (sc=0); 转速由指针/底部数字/表情指示。
  if (!cyber && rpmEff > 10) {
    if (rpmEff < 3500) sc = C_CYAN;
    else if (rpmEff < 4500) sc = C_ACCENT;
    else sc = ((millis() / 42) % 2 == 0) ? TFT_RED : rgb565(200, 40, 40);
  }
  bool sleepy = g_vd.rpm < 50 && g_vd.voltage > 11.0f && !g_selfTest;
  const RleImg* faceImg =
      cyber ? FACE_BY_RPM(rpmEff, sleepy) : FACE_BY_RPM(rpmEff, sleepy);
  // 红温闪烁: 约 12Hz 全红/半红交替 (42ms); 变体页半红态为图 4 原图 (已红脸),
  // 全红态为图 4 + 红罩; King 页半红态为 ANGRY、全红态为 RED。
  const float redHotRpm = cyber ? 4000.0f : 4500.0f;
  if (rpmEff >= redHotRpm && !sleepy) {
    faceImg = ((millis() / 42) % 2 == 0)
                  ? (cyber ? &IMG_FACE_RED : &IMG_FACE_RED)
                  : (cyber ? &IMG_FACE_ANGRY : &IMG_FACE_ANGRY);
  }
  // 变体页表盘底部实时转速数字 (2026-12-11 10:28/10:31): 变化检测供增量路径早退判断;
  // 绘制在末尾 (梯形遮罩之后), 见 force/增量两分支。
  char dialRpm[8] = "--";
  uint16_t dialRpmCol = C_DIM;
  bool dialRpmChanged = false;
  if (cyber) {
    formatBigNum(dialRpm, sizeof dialRpm, s_disp.rpm, P_RPM);
    dialRpmCol = (g_selfTest || obdPidValid(P_RPM)) ? cyberRpmNumColor(rpmEff) : C_DIM;
    dialRpmChanged = force || strcmp(dialRpm, s_kingCache.dialRpmStr) != 0 ||
                     dialRpmCol != s_kingCache.dialRpmColor;
  }
  if (force) {
    // 全量: 静态层已由 drawKingStatic() 画好; 动态层直接画 (不擦除)
    s_kingCache.sweepEnd = -125.0f; s_kingCache.sweepColor = 0;
    s_kingCache.face = nullptr; s_kingCache.sleepy = false; s_kingCache.zzzShown = false;
    s_kingFaceMaskFor = nullptr;
    if (sc != 0) fillArcBandFast(cx, cy, g.rSweepIn, g.rSweepOut, -125.0f, sweepEnd, sc);
    redrawKingTicksInRange(-125.0f, sweepEnd);
    kingFaceMasksEnsure();  // fix22: PSRAM 懒分配 (失败则无掩码降级)
    decodeKingFaceMask(faceImg, s_kingFaceMask);
    s_kingFaceMaskFor = s_kingFaceMask != nullptr ? faceImg : nullptr;
    drawKingNeedle(sweepEnd, s_kingFaceMask, sleepy);
    drawKingFaceImg(g.faceX, g.faceY, faceImg);
    if (sleepy) {
      g_draw->setTextFont(2);
      g_draw->setTextColor(rgb565(80, 140, 255), rgb565(80, 140, 255));  // 透明底
      g_draw->drawString("Zzz", cx + g.zzzDx, cy + g.zzzDy);
    }
    drawKingTrapezoid();
    s_kingCache.sweepEnd = sweepEnd; s_kingCache.sweepColor = sc;
    s_kingCache.face = faceImg; s_kingCache.sleepy = sleepy; s_kingCache.zzzShown = sleepy;
    if (cyber) {
      drawKingCyberRpmNum(dialRpm, dialRpmCol);
      strncpy(s_kingCache.dialRpmStr, dialRpm, sizeof s_kingCache.dialRpmStr - 1);
      s_kingCache.dialRpmStr[sizeof s_kingCache.dialRpmStr - 1] = 0;
      s_kingCache.dialRpmColor = dialRpmCol;
    }
    return;
  }
  // 增量: 扫弧 -> 指针 -> 人物 (顺序即图层顺序)
  float oldEnd = s_kingCache.sweepEnd;
  uint16_t oldColor = s_kingCache.sweepColor;
  bool sweepChanged = (fabsf(sweepEnd - oldEnd) >= 0.05f) || (sc != oldColor);
  bool angleChanged = (fabsf(sweepEnd - oldEnd) >= 0.05f);
  bool faceChanged = (faceImg != s_kingCache.face) || (sleepy != s_kingCache.sleepy);
  if (!sweepChanged && !faceChanged && !dialRpmChanged) return;
  if (sweepChanged) updateKingSweep(sweepEnd, sc);
  if (angleChanged) eraseKingNeedle(oldEnd);
  if (angleChanged && !faceChanged) drawKingNeedle(sweepEnd, s_kingFaceMask, sleepy);
  if (faceChanged) updateKingFace(faceImg, sleepy, angleChanged);
  if (dialRpmChanged) {
    restoreKingCyberRpmNumRect();
    drawKingCyberRpmNum(dialRpm, dialRpmCol);
    strncpy(s_kingCache.dialRpmStr, dialRpm, sizeof s_kingCache.dialRpmStr - 1);
    s_kingCache.dialRpmStr[sizeof s_kingCache.dialRpmStr - 1] = 0;
    s_kingCache.dialRpmColor = dialRpmCol;
  }
}

// ---- King 静态层 (一次性): 背景 + 自检问候行 + 左列标签 ----
// 表盘静态层不在此处 (由 updateKingGauge 的块重绘统一画, 避免重建时画两遍)
// 恢复问候语行 (y=4..24 全宽): 自检状态变化时, 问候语出现/消失是静态层唯一变化
// (顶栏时间/温度/图标属动态层, 表盘静态层不变)。用解析式背景恢复 (与
// restoreKingBackgroundRect 同源, 渐变+点阵逐像素一致, 非纯色覆盖), 再按当前
// 自检状态重画问候语; 顶栏由随后动态全量重画。用于自检起止的局部恢复, 替代
// 整块静态重建 (否则人物约 0.3 秒不在屏上, 2026-12-03 实屏验收; GPT 批准方案)。
static void restoreKingGreetingRow() {
  restoreKingBackgroundRect(0, 4, 320, 20);
  if (g_selfTest) {
    const char* g = greetingText();
    int gw = cjkStrWidth4(g, FONT_GRAY4_16);
    drawCjkSprGray4((320 - gw) / 2, 8, g, FONT_GRAY4_16, C_GOLD);
  }
}

// 7-B: 背景+标签段从 drawKingStatic 拆出, 供离屏重建分段计时 (调用顺序与原 drawKingStatic 一致)
static void drawKingStaticBg() {
  // fix9: 底图已删, King/变体页静态层 = 代码渐变+点阵。
  restoreKingBackgroundRect(0, 0, 320, 240);
  if (g_selfTest) {
    const char* g = greetingText();
    int gw = cjkStrWidth4(g, FONT_GRAY4_16);
    drawCjkSprGray4((320 - gw) / 2, 8, g, FONT_GRAY4_16, C_GOLD);
  }
  // fix20c: King 全页纯黑底 (左列 x<94 与右侧表盘区一致, 无点阵); 六行长条静态卡+标签
  // 在此画, 数值动态 (updateKingTiles 整行重画含卡+标签, 缓存失效靠 force)。
  if (g_page == PAGE_KING) {
    g_draw->fillRect(0, 0, 94, 240, TFT_BLACK);
    for (int i = 0; i < 6; i++) {
      int y = 104 + i * 22;
      g_draw->fillRoundRect(2, y, 90, 20, 4, rgb565(16, 24, 33));
      drawCjkSpr(6, y + 4, kKingRowLabel[i], FONT_CJK_12, rgb565(143, 163, 184));
    }
  }
}

static void drawKingStatic() {
  drawKingStaticBg();
  // 静态表盘 (黑圈/盘面/wash/暗底弧/固定圈带/白圈线/刻度/数字/"1000R/M");
  // 动态层 (扫弧/指针/人物/Zzz/梯形遮罩) 由 updateKingGauge(force) 画
  drawKingDialStatic();
}

// 7-B: 动态段 (除表针/人物) 从 updateKingDynamic 拆出, 供离屏重建分段计时
static void updateKingDynamicNoGauge(bool force) {
  updateKingTopBar(force);
  // 变体页无左列车速/转速行 (fix2: 按红字版效果图删掉, 表盘底部改画实时转速数字),
  // 跳过 updateKingSpeed/updateKingRpm; King 页不动。
  if (g_page != PAGE_KING_CYBER) {
    updateKingSpeed(force);
    updateKingRpm(force);
  }
  updateKingTiles(force);
}

static void updateKingDynamic(bool force) {
  updateKingDynamicNoGauge(force);
  updateKingGauge(force);
  s_kingCache.valid = true;
}

static void drawKing() {
  // 全量绘制入口 (drawPage 兜底): 静态层 + 动态全量
  drawKingStatic();
  resetKingCache();
  updateKingDynamic(true);
}

// ---------------- 第 2 页 · 机车风 (局部重绘, 阶段 3) ----------------
// 背景恢复: 平底色 rgb(17,20,25) + 点阵 rgb(28,32,38), 绝对坐标
// (报告 Q3: Moto 页背景是平底色, 局部恢复直接填该色再补点阵即可, 无 King 页渐变相位问题)
// 点阵点 (x%8==4 && y%8==4), 与 drawDotGrid() 一致。
static void restoreMotoBackgroundRect(int x, int y, int w, int h) {
  if (x < 0) { w += x; x = 0; }
  if (y < 0) { h += y; y = 0; }
  if (x + w > 320) w = 320 - x;
  if (y + h > 240) h = 240 - y;
  if (w <= 0 || h <= 0) return;
  const uint16_t bg = rgb565(17, 20, 25);
  const uint16_t dotC = rgb565(28, 32, 38);
  static uint16_t rowBuf[320];
  for (int yy = 0; yy < h; yy++) {
    int ay = y + yy;
    for (int xx = 0; xx < w; xx++) {
      int ax = x + xx;
      uint16_t c = bg;
      if ((ax % 8 == 4) && (ay % 8 == 4)) c = dotC;
      rowBuf[xx] = c;
    }
    // DSP-4: 走 pushRowColors (与 restoreKingBackgroundRect 同口径): 离屏时写 Sprite,
    // 直画时回落到同一推行分支, 行为不变; 不再 tft 直调。
    pushRowColors(x, ay, rowBuf, w);
  }
}

// Moto 页动态缓存 (比较格式化字符串+颜色, 不比较原始浮点, 防插值噪声无意义刷新; 与 KingCache 同模式)
struct MotoCache {
  bool valid = false;
  char timeStr[8];    // "HH:MM" / "--:--"
  char cabinStr[8];   // "25°C" / "--°C"
  bool cabinValid = false;
  uint32_t iconKey = 0;  // 状态图标键 (与 kingIconKey() 同逻辑)
  char speedStr[8]; uint16_t speedColor = 0;
  float lastRpm = -999;  // 转速表区域触发阈值与旧整页重画一致: |Δrpm|>10
  char voltStr[16]; uint16_t voltColor = 0;  // 盘心三行
  bool voltValid = false, loadValid = false, throttleValid = false;  // P1-16: 盘心三行有效位 (纳入缓存比较)
  char loadStr[16];
  char throttleStr[16];
  // 曲线区触发 (阶段 4: 新采样序列触发; 旧 6 值阈值已退役)
  uint32_t lastCurveSeq = 0;  // 上次曲线刷新时看到的 s_histSeq
  // 上次实际绘制的历史数组 (完整比对用): 停车跳过重画须比完整数组, 不能只比最新点
  // (移位数组停车后仍在移位, 最新点相同不等于整条曲线不变, 见 updateMotoCurve 注释)。
  float lastDrawnTq[HIST_N];
  float lastDrawnSpd[HIST_N];
  uint8_t lastDrawnHistN = 0;  // 上次绘制时的有效元素数 (s_histN)
  bool curveHistValid = false;  // 上次绘制的缓存是否有效 (resetMotoCache 后 false, 首次强制绘制后 true)
  char coolantStr[8]; uint16_t coolantColor = 0;  // 水温值
  bool coolantValid = false;  // P1-17: 水温有效位 (纳入缓存比较)
  char runtimeStr[16];
  char avgFuelStr[20];
};
static MotoCache s_motoCache;
static bool s_motoRebuild = false;  // Moto 完整重建请求 (另设, 不复用 s_carForce)
static bool s_listenShown = false;  // CAN 监听页曾全屏显示 (drawListen 全屏覆盖); 回正常模式后 Moto 页须整页重建一次 (uiTask 监听分支置位, Moto 分支消费)
static void resetMotoCache() { s_motoCache = MotoCache(); }

// ---- Moto 顶栏: GPS 时间 (右对齐止 x=245, BUG 2 定版) ----
static void updateMotoTime(bool force) {
  // "HH:MM"/"--:--" 均 30px (FONT_CJK_12 数字与冒号各 6px); 恢复区 (209,8,36,12)。
  // 该处底层是平底色 (时间右缘 245, 转速表盘在 y=8..20 处左缘 x>=247.7, 不重叠), 可用平底恢复
  // (报告 3.2 的 (252,8,60,12) 是 BUG 2 修复前、右缘 312 时的位置, 已随位置移动)。
  char timeBuf[16];
  drawGpsTime(timeBuf, sizeof timeBuf);
  if (force || strcmp(timeBuf, s_motoCache.timeStr) != 0) {
    restoreMotoBackgroundRect(209, 8, 36, 12);
    int tw = cjkStrWidth(timeBuf, FONT_CJK_12);
    drawCjkSpr(245 - tw, 8, timeBuf, FONT_CJK_12, TFT_WHITE);
    strncpy(s_motoCache.timeStr, timeBuf, sizeof s_motoCache.timeStr - 1);
    s_motoCache.timeStr[sizeof s_motoCache.timeStr - 1] = 0;
  }
}

// ---- Moto 顶栏: 车内温度 / 时间 / 状态图标 ----
static void updateMotoTopBar(bool force) {
  // 车内温度 (10,8), 最长 "--°C"/"-55°C" 约 30px; 恢复区 (10,8,48,12) (报告 3.2)
  char tmp[16];
  bool valid = g_vd.cabinValid;
  if (valid) snprintf(tmp, sizeof tmp, "%.0f°C", g_vd.cabinTemp);
  else snprintf(tmp, sizeof tmp, "--°C");
  if (force || strcmp(tmp, s_motoCache.cabinStr) != 0 || valid != s_motoCache.cabinValid) {
    restoreMotoBackgroundRect(10, 8, 48, 12);
    drawCjkSpr(10, 8, tmp, FONT_CJK_12, C_GOLD);
    strncpy(s_motoCache.cabinStr, tmp, sizeof s_motoCache.cabinStr - 1);
    s_motoCache.cabinStr[sizeof s_motoCache.cabinStr - 1] = 0;
    s_motoCache.cabinValid = valid;
  }
  updateMotoTime(force);
  // 状态图标组 (中心 x=125, 恢复区 (89,4,72,10); 与 kingIconKey() 同逻辑)
  // 与 King 不同: 自检 (key==1) 时也要恢复 (Moto 顶栏中部无问候行, 恢复不会擦掉问候语;
  // King 跳过恢复是因为问候行占该区域)。V-A 后暖车键为 0x200 起, 驾驶图标暖车时仍画,
  // 暖车横幅由 uiDrawBanners() 在无驾驶图标亮起时画。
  uint32_t key = kingIconKey();
  if (force || key != s_motoCache.iconKey) {
    restoreMotoBackgroundRect(89, 4, 72, 10);
    if (key != 1) drawStatusIcons(1);
    s_motoCache.iconKey = key;
  }
}

// ---- Moto 大车速 ----
static void updateMotoSpeed(bool force) {
  // 大车速 font6, 中心 x=104, 顶 y=16; 数字 27px/个 (TFT_eSPI font6 字宽表实测),
  // 3 位最宽 81px → 恢复区 (60,16,88,48)。报告 3.2 的 (68,16,72,48) 按 24px/字算,
  // 3 位数时左右各漏 5px ("100"→"99" 会残留 1 的左缘与 0 的右缘), 故加宽 8px/边。
  char spd[8];
  // P2-22: 与 King 同口径用 %.0f, 不用 (int) 截断 (负值/小数截断方向与 King 不一致)。
  // B8: 车速失效 (且非自检演示) 显示 "--", 不再画 s_disp 冻结旧值; 颜色随之置灰。
  formatBigNum(spd, sizeof spd, s_disp.speed, P_SPEED);
  uint16_t col = (g_selfTest || obdPidValid(P_SPEED)) ? speedColorMoto(s_disp.speed) : C_DIM;
  if (force || strcmp(spd, s_motoCache.speedStr) != 0 || col != s_motoCache.speedColor) {
    restoreMotoBackgroundRect(60, 16, 88, 48);
    tft.setTextFont(6);
    tft.setTextColor(col, col);  // 透明底 (原单参 setTextColor 留粘性黑 bg, -- 时显黑框)
    tft.setTextDatum(TC_DATUM);
    tft.drawString(spd, 104, 16);
    tft.setTextDatum(TL_DATUM);
    tft.setTextFont(1);
    strncpy(s_motoCache.speedStr, spd, sizeof s_motoCache.speedStr - 1);
    s_motoCache.speedStr[sizeof s_motoCache.speedStr - 1] = 0;
    s_motoCache.speedColor = col;
  }
}

// ---- Moto 右侧半圆转速表: 圆心 (314,120) R=120 ----
// 阶段 5: 固定底图静态化 + 扫弧/指针差分 (取代阶段 3 的整区重画)。
// 静态层 (渐变底/细环/红区/刻度/数字) 只在 drawMotoStatic() 里由 drawMotoTachStatic() 画一次;
// 动态层 (外圈状态弧、指针) 由 updateMotoArc()/drawMotoNeedle() 局部更新;
// 盘心三行与平均油耗由 updateMotoCenter()/updateMotoAvgFuel() 独立更新。
// 角度约定: polar/drawArcBand 的 deg, 0=顶、顺时针; 0 转在 180° (正下方)、8 转在 360° (正上方)。

// 转速表静态底图在 (x,y) 的颜色 (阶段 5, 与 drawMotoTachStatic 的矢量绘制一致, 边界 1px 内)。
// 渐变是 8 层离散同心圆环 (每层 15px, 色按 i×255/8 混合); r=75 细环、刻度、数字、红区、扫弧
// 不在此函数内 (离散元素, 擦除后另行补画)。圆外 (r>120) 返回平底色 + 点阵 (与 restoreMotoBackgroundRect 同公式)。
static uint16_t motoGaugeBaseColor(int x, int y) {
  int dx = x - 314, dy = y - 120;
  int r2 = dx * dx + dy * dy;
  if (r2 > 120 * 120) {
    uint16_t c = rgb565(17, 20, 25);
    if ((x % 8 == 4) && (y % 8 == 4)) c = rgb565(28, 32, 38);
    return c;
  }
  int i;
  if (r2 <= 15 * 15) i = 1;
  else if (r2 <= 30 * 30) i = 2;
  else if (r2 <= 45 * 45) i = 3;
  else if (r2 <= 60 * 60) i = 4;
  else if (r2 <= 75 * 75) i = 5;
  else if (r2 <= 90 * 90) i = 6;
  else if (r2 <= 105 * 105) i = 7;
  else i = 8;
  return mix565(rgb565(50, 50, 50), rgb565(26, 26, 26), i * 255 / 8);
}

// 转速表底图矩形恢复 (阶段 5): 按环算色逐像素恢复, 与静态底图一致。
// 只恢复渐变底 + 圆外平底色/点阵; r=75 环、刻度、数字、红区、扫弧须由调用方另行补画。
static void restoreMotoGaugeRect(int x, int y, int w, int h) {
  if (x < 0) { w += x; x = 0; }
  if (y < 0) { h += y; y = 0; }
  if (x + w > 320) w = 320 - x;
  if (y + h > 240) h = 240 - y;
  if (w <= 0 || h <= 0) return;
  static uint16_t rowBuf[320];
  for (int yy = 0; yy < h; yy++) {
    int ay = y + yy;
    for (int xx = 0; xx < w; xx++) rowBuf[xx] = motoGaugeBaseColor(x + xx, ay);
    // DSP-4: 与 restoreMotoBackgroundRect 同理, 走 pushRowColors 统一离屏口径。
    pushRowColors(x, ay, rowBuf, w);
  }
}

// 扫弧颜色 (0=不画, rpm<=10 时无弧); 终点角 = 180 + rpm/8000×180 (180=底、360=顶)。
static uint16_t motoArcColor(float rpm) {
  if (rpm <= 10) return 0;
  if (rpm < 2500) return rgb565(34, 197, 94);
  if (rpm < 4000) return rgb565(245, 158, 11);
  return TFT_RED;
}
static float motoArcEnd(float rpm) { return 180.0f + rpm / 8000.0f * 180.0f; }

// 补画落入角度范围的刻度线 (只画线, 不画数字; 数字在 r=96, 扫弧带 r=115..118 之外, 不受影响)。
// 刻度角 = 180 + v×22.5 (v=0..8)。
static void redrawMotoTicksInRange(float a0, float a1) {
  const int tx = 314, ty = 120;
  for (int v = 0; v <= 8; v++) {
    float deg = 180.0f + v * 22.5f;
    if (deg >= a0 - 0.5f && deg <= a1 + 0.5f) {
      int x0, y0, x1, y1;
      polar(tx, ty, 112, deg, x0, y0);
      polar(tx, ty, 120, deg, x1, y1);
      tft.drawWideLine(x0, y0, x1, y1, 2, TFT_WHITE);
    }
  }
}
// 补画落入矩形的刻度线 (只画线, 不画数字; 与矩形相交的静态刻度, 不受当前 RPM/扫弧范围限制)。
// 供 updateMotoAvgFuel 用: 油耗矩形 (212,214,76,16) 与 202.5° 刻度重叠, 低转速/无弧时
// 按扫弧范围重画刻度补不回它 (GPT 第二轮审出: 0/500 RPM 改油耗会留刻度缺口)。
static void redrawMotoTicksInBox(int x, int y, int w, int h) {
  const int tx = 314, ty = 120;
  for (int v = 0; v <= 8; v++) {
    float deg = 180.0f + v * 22.5f;
    int x0, y0, x1, y1;
    polar(tx, ty, 112, deg, x0, y0);
    polar(tx, ty, 120, deg, x1, y1);
    int sx0 = x0 < x1 ? x0 : x1, sx1 = x0 > x1 ? x0 : x1;
    int sy0 = y0 < y1 ? y0 : y1, sy1 = y0 > y1 ? y0 : y1;
    if (sx1 + 1 >= x && sx0 - 1 < x + w && sy1 + 1 >= y && sy0 - 1 < y + h)
      tft.drawWideLine(x0, y0, x1, y1, 2, TFT_WHITE);
  }
}
// 补画落入矩形的转速表数字 (r=96, font2, MC_DATUM; ≥7 红字)。
static void redrawMotoNumbersInBox(int x, int y, int w, int h) {
  const int tx = 314, ty = 120;
  tft.setTextFont(2);
  tft.setTextDatum(MC_DATUM);
  for (int v = 0; v <= 8; v++) {
    float deg = 180.0f + v * 22.5f;
    int nx, ny;
    polar(tx, ty, 96, deg, nx, ny);
    if (nx + 6 >= x && nx - 6 < x + w && ny + 7 >= y && ny - 7 < y + h) {
      tft.setTextColor(v >= 7 ? TFT_RED : TFT_WHITE, v >= 7 ? TFT_RED : TFT_WHITE);  // 透明底
      tft.drawString(String(v), nx, ny);
    }
  }
  tft.setTextDatum(TL_DATUM);
}

// 恢复扫弧带 (r=115..118) 在角度范围 [a0,a1] 内的静态内容: 底色 + 红区 + 刻度。
// drawArcBand 按 0.25° 步进画线; 全量弧从 180° 起步, 步进点在 180°+k×0.25° 网格上。
// 差集弧若从 oldEnd-0.5° (不落在网格上) 起步, 步进相位与全量弧错开, 弧端会差 1px (回归 T3/T9)。
// 故差集起止角须先向下对齐到该网格, 使步进点与全量弧完全重合。
static float motoArcGridDown(float a) {
  return 180.0f + floorf((a - 180.0f) / 0.25f) * 0.25f;
}
static void motoRestoreArcRange(float a0, float a1) {
  const int tx = 314, ty = 120;
  const uint16_t base = rgb565(50, 50, 50);
  if (a1 <= a0) return;
  drawArcBand(tx, ty, 115, 118, motoArcGridDown(a0), a1, base);
  float rs = a0 > 337.5f ? a0 : 337.5f, re = a1 < 360.0f ? a1 : 360.0f;
  if (re > rs) drawArcBand(tx, ty, 112, 120, motoArcGridDown(rs), re, TFT_RED);
  redrawMotoTicksInRange(a0, a1);
}

// 扫弧增量更新 (阶段 5, 参照阶段 2 updateKingSweep 模式)。
// 上升同色: 只画新增段, 起点向旧端回扩 0.5° (与已画弧同色重叠, 防 1px 缝);
// 下降同色: 只恢复缩短段, 不向保留区内侧扩展 (GPT 补充 1: 扩展会擦掉仍有效的扫弧)。
// 颜色变化: 整弧按新色重画 (无余量, 不留旧色); 弧关闭 (rpm<=10): 恢复整个旧弧范围。
static void updateMotoArc() {
  MotoCache& c = s_motoCache;
  const int tx = 314, ty = 120;
  float oldRpm = c.lastRpm;
  // B8: 扫弧按失效归零的显示转速算 (失效时弧归零/空); 自检演示不受门控。
  float newRpm = dispRpmEff();
  uint16_t oldColor = motoArcColor(oldRpm);
  uint16_t newColor = motoArcColor(newRpm);
  float oldEnd = motoArcEnd(oldRpm);
  float newEnd = motoArcEnd(newRpm);
  if (newColor != oldColor) {
    if (newColor == 0) {
      if (oldColor != 0) motoRestoreArcRange(180.0f, oldEnd);
    } else {
      if (newEnd < oldEnd && oldColor != 0) motoRestoreArcRange(newEnd, oldEnd);
      drawArcBand(tx, ty, 115, 118, 180.0f, newEnd, newColor);
      redrawMotoTicksInRange(180.0f, newEnd);
    }
  } else if (newColor != 0 && newEnd > oldEnd) {
    // 上升同色: 起点向旧端回扩 0.5° 防缝, 但须先对齐到 0.25° 网格 (见 motoArcGridDown),
    // 否则步进相位与全量弧错开、弧端差 1px。
    drawArcBand(tx, ty, 115, 118, motoArcGridDown(oldEnd - 0.5f), newEnd, newColor);
    redrawMotoTicksInRange(oldEnd - 0.5f, newEnd);
  } else if (newColor != 0 && newEnd < oldEnd) {
    motoRestoreArcRange(newEnd, oldEnd);
    // 恢复从 newEnd 起画, 其首线会盖掉弧端帽像素 (如 (204,155), 弧端 252° 的线盖到 252.3°):
    // 恢复后须把弧端一小段 (newEnd-0.25°..newEnd) 按弧色画回, 否则弧端缺 1-2px。
    drawArcBand(tx, ty, 115, 118, motoArcGridDown(newEnd - 0.25f), newEnd, newColor);
    redrawMotoTicksInRange(newEnd - 0.25f, newEnd);
  }
}

// 指针几何: 尖端 polar(105, deg); 2px 宽线 (擦除半宽 3.0px, 见 motoPointOnNeedle)。
static void motoNeedleTip(float deg, int& ax, int& ay) { polar(314, 120, 105, deg, ax, ay); }
static bool motoPointOnNeedle(int x, int y, float deg) {
  float rad = deg * 3.141592653589793f / 180.0f;  // 不用 PI (主机回归桩无 PI 定义, 与桩内 polar 同写法)
  float sx = sinf(rad), cx2 = cosf(rad);  // 指针方向单位向量 (sin, -cos)
  float vx = (float)(x - 314), vy = (float)(y - 120);
  float t = vx * sx - vy * cx2;           // 沿指针距离 (0=圆心, 105=尖端)
  // drawWideLine 的线帽会超出端点约半个线宽: t 上限放宽到 106.5, 覆盖尖端帽, 否则尖端留 1px 残影。
  if (t < -1.5f || t > 106.5f) return false;
  float p = vx * cx2 + vy * sx;           // 垂直距离 (绝对值)
  if (p < 0) p = -p;
  // 2px 宽线: drawWideLine 的栅格化覆盖可达中心线外约 2.5px (斜线像素取整),
  // 2.5px 阈值在个别角度 (如 259.2° 时 (248,130) 距 2.52px) 会漏擦留红残影; 用 3.0px,
  // 多擦的底图按正确底色恢复, 无害。
  return p <= 3.0f;
}
static void motoNeedleBBox(float deg, int& x0, int& y0, int& x1, int& y1) {
  int ax, ay;
  motoNeedleTip(deg, ax, ay);
  x0 = ax < 314 ? ax : 314; x1 = ax > 314 ? ax : 314;
  y0 = ay < 120 ? ay : 120; y1 = ay > 120 ? ay : 120;
  x0 -= 3; y0 -= 3; x1 += 3; y1 += 3;  // 余量 3px (擦除半宽 2.5px + 尖端帽)
  if (x0 < 0) x0 = 0;
  if (y0 < 0) y0 = 0;
  if (x1 > 319) x1 = 319;
  if (y1 > 239) y1 = 239;
}
// 指针绘制 (与原 drawMotoTach 指针段逐像素一致: 2px 红宽线 + 浅粉高光 + 中心红点 r=4)。
static void drawMotoNeedle(float deg) {
  const int tx = 314, ty = 120;
  int ax, ay;
  motoNeedleTip(deg, ax, ay);
  tft.drawWideLine(tx, ty, ax, ay, 2, TFT_RED);
  tft.drawLine(tx, ty, ax, ay, rgb565(255, 180, 180));
  tft.fillCircle(tx, ty, 4, TFT_RED);
}

// 指针擦除: 旧指针逐像素恢复为表盘底色 (motoGaugeBaseColor), 再补画被擦的静态元素。
// 指针到不了刻度/红区 (r=105 < 112), 但会压数字 (r=96) 与 r=75 细环, 故补画数字与整圈细环。
// 盘心文字与平均油耗由调用方在指针重画后按需补画 (见 updateMotoTach)。
static void eraseMotoNeedle(float oldDeg) {
  int x0, y0, x1, y1;
  motoNeedleBBox(oldDeg, x0, y0, x1, y1);
  for (int y = y0; y <= y1; y++)
    for (int x = x0; x <= x1; x++)
      if (motoPointOnNeedle(x, y, oldDeg)) tft.drawPixel(x, y, motoGaugeBaseColor(x, y));
  tft.drawCircle(314, 120, 75, rgb565(90, 90, 90));  // 补画 r=75 细环 (整圈, 指针必过环)
  redrawMotoNumbersInBox(x0, y0, x1 - x0 + 1, y1 - y0 + 1);
}

// 盘心三行与平均油耗的矩形 (供指针相交判断与重画用; 以实际文字位置为准)。
// 电压行 y≈100..114, 负荷行 y≈116..130, 节气门行 y≈132..146, 平均油耗 y≈214..229, x164..235（值）/162..237（盒）。
static bool motoRectsOverlap(int ax, int ay, int aw, int ah, int bx, int by, int bw, int bh) {
  return ax < bx + bw && bx < ax + aw && ay < by + bh && by < ay + ah;
}

// 转速表固定底图 (阶段 5 静态化, 只在 drawMotoStatic() 里调用一次)。
// 与原 drawMotoTach 的静态部分逐像素一致: 8 层同心圆渐变底、r=75 细环、红区、9 根刻度+数字。
// 动态部分 (外圈状态弧、指针) 不在这里, 由 updateMotoArc()/drawMotoNeedle() 画。
static void drawMotoTachStatic() {
  const int tx = 314, ty = 120;
  for (int i = 8; i >= 1; i--) {
    int r = i * 15;
    uint16_t c = mix565(rgb565(50, 50, 50), rgb565(26, 26, 26), i * 255 / 8);
    tft.fillCircle(tx, ty, r, c);
  }
  tft.drawCircle(tx, ty, 75, rgb565(90, 90, 90));
  drawArcBand(tx, ty, 112, 120, 337.5f, 360.0f, TFT_RED);
  tft.setTextFont(2);
  tft.setTextDatum(MC_DATUM);
  for (int v = 0; v <= 8; v++) {
    float deg = 180.0f + v * 22.5f;
    int x0, y0, x1, y1;
    polar(tx, ty, 112, deg, x0, y0);
    polar(tx, ty, 120, deg, x1, y1);
    tft.drawWideLine(x0, y0, x1, y1, 2, TFT_WHITE);
    int nx, ny;
    polar(tx, ty, 96, deg, nx, ny);
    tft.setTextColor(v >= 7 ? TFT_RED : TFT_WHITE, v >= 7 ? TFT_RED : TFT_WHITE);  // 透明底
    tft.drawString(String(v), nx, ny);
  }
  tft.setTextDatum(TL_DATUM);
}

// ---- Moto 盘心三行 (定版图: 标签左 + 值右; 全部放在内圈 r=75 以内, 不压圈线) ----
// 阶段 5 独立更新: 各行只在自己的值变化时更新, 用 restoreMotoGaugeRect() 恢复该行矩形的渐变底色,
// 再重画该行文字 (背景是转速表同心圆渐变, 不能单色恢复)。指针相交时按“恢复行矩形 →
// 重画指针（若相交）→ 重画该行文字” (三行在指针上层)。
// 行矩形: 电压 (244,99,76,16)、负荷 (244,115,76,16)、节气门 (244,131,76,16)。
static void drawMotoCenterRowText(int row) {
  char v1[16], v2[16], v3[16];
  // B8 2026-12-05 数据审计修: 每行补有效性门控, 无效时显 "--" 而不是 0.0/0 (原直接读数, 台架显假零值)
  bool ok0 = obdPidValid(P_VOLT), ok1 = obdPidValid(P_LOAD), ok2 = obdPidValid(P_THROTTLE);
  if (ok0) snprintf(v1, sizeof v1, "%.1f", s_disp.volt); else snprintf(v1, sizeof v1, "--");
  if (ok1) snprintf(v2, sizeof v2, "%.0f", s_disp.load); else snprintf(v2, sizeof v2, "--");
  if (ok2) snprintf(v3, sizeof v3, "%.0f", s_disp.throttle); else snprintf(v3, sizeof v3, "--");
  uint16_t c1 = ok0 ? voltColor(s_disp.volt) : C_DIM;
  if (row == 0) {
    // 47 号第一批 (GPT 04:23 有条件通过): 中行标签 电压 9→12px (24px, x245..269, 距值列 x275 有 6px 间隙)。
    drawCjkSpr(245, 102, "电压", FONT_CJK_12, C_DIM);
    drawCjkSpr(275, 100, v1, FONT_CJK_12, c1);
    if (ok0) drawCjkSpr(275 + cjkStrWidth(v1, FONT_CJK_12) + 2, 104, "V", FONT_CJK_9, C_DIM);
  } else if (row == 1) {
    // 47 号第一批: 中行标签 负荷 9→12px (同上)。节气门保持 9px (12px 会顶入值列 6px)。
    drawCjkSpr(245, 118, "负荷", FONT_CJK_12, C_DIM);
    drawCjkSpr(275, 116, v2, FONT_CJK_12, ok1 ? TFT_WHITE : C_DIM);
    if (ok1) drawCjkSpr(275 + cjkStrWidth(v2, FONT_CJK_12) + 2, 120, "%", FONT_CJK_9, C_DIM);
  } else {
    drawCjkSpr(245, 134, "节气门", FONT_CJK_9, C_DIM);
    drawCjkSpr(275, 132, v3, FONT_CJK_12, ok2 ? TFT_WHITE : C_DIM);
    if (ok2) drawCjkSpr(275 + cjkStrWidth(v3, FONT_CJK_12) + 2, 136, "%", FONT_CJK_9, C_DIM);
  }
}
// 重画与指针包围盒相交的盘心三行与平均油耗文字 (指针在文字下层; 画完指针后,
// 凡被指针盖住的文字须画回, 否则指针会压住文字。凡画指针处皆须调本函数。)
static void drawMotoAvgFuelText();  // 前向声明 (定义在 updateMotoAvgFuel 一节)
static void redrawMotoTextsOverNeedle(float pDeg) {
  int px0, py0, px1, py1;
  motoNeedleBBox(pDeg, px0, py0, px1, py1);
  static const int rowY[3] = {99, 115, 131};
  for (int row = 0; row < 3; row++) {
    if (motoRectsOverlap(244, rowY[row], 76, 16, px0, py0, px1 - px0 + 1, py1 - py0 + 1))
      drawMotoCenterRowText(row);
  }
  if (motoRectsOverlap(162, 214, 76, 16, px0, py0, px1 - px0 + 1, py1 - py0 + 1))
    drawMotoAvgFuelText();
}

static void updateMotoCenter(bool force) {
  MotoCache& c = s_motoCache;
  char v1[16], v2[16], v3[16];
  // P1-16: 与 drawMotoCenterRowText 同口径格式化 (无效时 "--"), 三路有效位纳入缓存比较。
  // 旧代码无门控: OBD 断开后 s_disp 残留旧值仍被当有效值比较/缓存, 有效位翻转时不触发重画。
  bool ok0 = obdPidValid(P_VOLT), ok1 = obdPidValid(P_LOAD), ok2 = obdPidValid(P_THROTTLE);
  if (ok0) snprintf(v1, sizeof v1, "%.1f", s_disp.volt); else snprintf(v1, sizeof v1, "--");
  if (ok1) snprintf(v2, sizeof v2, "%.0f", s_disp.load); else snprintf(v2, sizeof v2, "--");
  if (ok2) snprintf(v3, sizeof v3, "%.0f", s_disp.throttle); else snprintf(v3, sizeof v3, "--");
  uint16_t c1 = ok0 ? voltColor(s_disp.volt) : C_DIM;
  bool ch0 = force || strcmp(v1, c.voltStr) != 0 || c1 != c.voltColor || ok0 != c.voltValid;
  bool ch1 = force || strcmp(v2, c.loadStr) != 0 || ok1 != c.loadValid;
  bool ch2 = force || strcmp(v3, c.throttleStr) != 0 || ok2 != c.throttleValid;
  if (!ch0 && !ch1 && !ch2) return;
  // 指针在屏上的角度由 c.lastRpm 决定 (上次绘制的转速); 环重画后须按此角把指针画回。
  float pDeg = 180.0f + c.lastRpm / 8000.0f * 180.0f;
  static const int rowY[3] = {99, 115, 131};
  bool ch[3] = {ch0, ch1, ch2};
  // 1. 先恢复所有变化行的矩形 (擦掉旧文字与指针段)。
  for (int row = 0; row < 3; row++) {
    if (!ch[row]) continue;
    if (!force) {
      restoreMotoGaugeRect(244, rowY[row], 76, 16);
    }
  }
  // 行矩形左缘 x=244 擦到 r=75 细环 (环在该 y 段 x≈242..244): 恢复后须把整圈细环画回,
  // 否则环在行左缘断 1px (回归 T2-load (244,144))。环在指针与文字之下, 先画。
  // 整圈重画会盖住指针与环的交点 (指针穿过环处, 如 (243,141)/(243,143)): 环画完须把指针画回,
  // 否则指针在环交点处断 1px (回归 T2 volt (243,141) 旧红新灰)。指针重画后文字须画回其上层。
  // (环必过指针交点, 故 !force 时恒重画指针; needPointer 的行矩形相交判断不再单独触发。)
  if (!force) {
    tft.drawCircle(314, 120, 75, rgb565(90, 90, 90));
    drawMotoNeedle(pDeg);
    redrawMotoTextsOverNeedle(pDeg);
  }
  // 3. 再画所有变化行的文字 (在指针上层; 与第 2 步重复画同一行无害, 同像素)。
  for (int row = 0; row < 3; row++) {
    if (!ch[row]) continue;
    drawMotoCenterRowText(row);
  }
  if (ch0) { strncpy(c.voltStr, v1, sizeof c.voltStr - 1); c.voltStr[sizeof c.voltStr - 1] = 0; c.voltColor = c1; c.voltValid = ok0; }
  if (ch1) { strncpy(c.loadStr, v2, sizeof c.loadStr - 1); c.loadStr[sizeof c.loadStr - 1] = 0; c.loadValid = ok1; }
  if (ch2) { strncpy(c.throttleStr, v3, sizeof c.throttleStr - 1); c.throttleStr[sizeof c.throttleStr - 1] = 0; c.throttleValid = ok2; }
}

// ---- Moto 平均油耗值 (阶段 5 独立更新, 与盘心三行同逻辑; GPT 补充 4: 也做指针相交检查) ----
// 值在表盘左外平底区 (y=216, 居中于 x=200), 背景是平底色+点阵; `restoreMotoGaugeRect`
// 按 `motoGaugeBaseColor` 逐像素恢复（圆外即平底色+点阵），矩形 (162,214,76,16)
// 覆盖最宽 "99.9 L/100km"。
// P2-17: 平均油耗统一门控/格式化 (与 GT7 同口径 tripKm>0.1 且 avgFuel>0.1, 否则 "--")。
// drawMotoAvgFuelText / updateMotoAvgFuel / motoTachNeedsUpdate 三处共用同一函数,
// 不再各写一套 (旧 motoTachNeedsUpdate 无门控, 直接按 g_vd.avgFuel 格式化)。
// P1-37: 自检时读影子演示值。
static void motoAvgFuelStr(char* af, size_t n) {
  float trip = g_selfTest ? s_demo.tripKm : g_vd.tripKm;
  float avg = g_selfTest ? s_demo.avgFuel : g_vd.avgFuel;
  if (trip > 0.1f && avg > 0.1f) snprintf(af, n, "%.1f L/100km", avg);
  else snprintf(af, n, "--");
}
static void drawMotoAvgFuelText() {
  char af[20];
  motoAvgFuelStr(af, sizeof af);
  drawCjkSpr(200 - cjkStrWidth(af, FONT_CJK_12) / 2, 216, af, FONT_CJK_12, TFT_WHITE);
}
static void updateMotoAvgFuel(bool force) {
  MotoCache& c = s_motoCache;
  char af[20];
  // B8: 与 drawMotoAvgFuelText 同门控, 缓存字符串比较据此刷新 (共用 motoAvgFuelStr, 见 P2-17)
  motoAvgFuelStr(af, sizeof af);
  if (!force && strcmp(af, c.avgFuelStr) != 0) {
    // 48 号小补丁 (GPT 05:41 点名): 恢复矩形由 (212,214,76,16) 缩为 (212,216,76,14)。
    // 旧矩形盖住 12px 标签底 2 行 (y214-215), 须靠 updateMotoTach 末尾 drawMotoBottomStatic()
    // 同周期补画; 新矩形自 y216 起, 标签不再被擦, 顺序依赖解除 (updateMotoBottom 兜底
    // 调用不再有“擦了标签却没补画”的潜风险)。值 ink 实测 y217..227 (48 号 avgfuel_ink.cc:
    // '/' 与 'k' 顶行 1, 其余顶行 2, 底行 11; 最宽实值 "99.9 L/100km" x164..235)，
    // 新矩形 x162..237/y216..229 全盖住, 各留 1-2px 裕量。56b 修订：恢复矩形随值左移为
    // (162,216,76,14)；y214-215 行内除标签外无扫弧带像素
    // （弧带最近 3.5px），恢复后下行 drawArcBand 按同一 c.lastRpm 原样画回 (起点 180.0°
    // 恒在 0.25° 网格上，与静态绘制逐像素一致); 202.5° 刻度 (y223..231) 与数字、指针
    // 相交检查仍用 (162,214,76,16) 盒（新位置是 no-op，盒内无刻度/数字）。详见 48 号报告 §7。
    restoreMotoGaugeRect(162, 216, 76, 14);
    // 新位置矩形 (162,214,76,16) 与扫弧带（最近 3.5px）及 202.5° 刻度均不重叠；下行重画调用保留（no-op，防御性）。
    // 顺序说明 (与 GPT 建议的“先刻度后弧”不同, 有意为之): 原 drawMotoTach 先画弧后画刻度,
    // 刻度在弧上层; 若先画刻度再画弧, 弧终点 ≥202.5° 时 (如 1500 RPM) 弧带会盖住 202.5° 刻度中段。
    // 故先恢复扫弧, 再重画刻度; 回归 T12h 在 1500 RPM 逐像素验证此顺序。
    // B8: 平均油耗矩形恢复擦掉的扫弧, 按上次实际绘制的转速 (c.lastRpm, 已是失效
    // 归零后的显示转速) 画回, 不按 s_disp 旧值画回一条失效前残留弧。
    if (motoArcColor(c.lastRpm) != 0) {
      drawArcBand(314, 120, 115, 118, 180.0f, motoArcEnd(c.lastRpm), motoArcColor(c.lastRpm));
    }
    // 刻度按矩形相交重画, 不受当前 RPM 限制 (GPT 第二轮审出): 低转速 (弧终点 < 202.5°,
    // 如 0/500 RPM) 或无弧 (<=10 RPM) 时, 只按扫弧范围重画刻度补不回 202.5° 刻度, 会留缺口。
    redrawMotoTicksInBox(162, 214, 76, 16);
    if (motoArcColor(c.lastRpm) != 0) {
      redrawMotoTicksInRange(180.0f, motoArcEnd(c.lastRpm));
    }
    redrawMotoNumbersInBox(162, 214, 76, 16);
    float pDeg = 180.0f + c.lastRpm / 8000.0f * 180.0f;
    int px0, py0, px1, py1;
    motoNeedleBBox(pDeg, px0, py0, px1, py1);
    if (motoRectsOverlap(162, 214, 76, 16, px0, py0, px1 - px0 + 1, py1 - py0 + 1)) {
      drawMotoNeedle(pDeg);
      redrawMotoTextsOverNeedle(pDeg);  // 指针整线重画会盖住盘心行文字, 须画回
    }
    drawMotoAvgFuelText();
    strncpy(c.avgFuelStr, af, sizeof c.avgFuelStr - 1); c.avgFuelStr[sizeof c.avgFuelStr - 1] = 0;
  } else if (force) {
    drawMotoAvgFuelText();
    strncpy(c.avgFuelStr, af, sizeof c.avgFuelStr - 1); c.avgFuelStr[sizeof c.avgFuelStr - 1] = 0;
  }
}

// ---- Moto 底部静态元素: 分隔线 + 三栏标签 (drawMotoStatic 与转速表重画后共用) ----
// 转速表恢复矩形 (194,0,126,240) 会盖掉分隔线 x194-310 段与平均油耗标签 x194..223 段
// （标签 x176-223, y204-215），转速表重画后须补画；水温/运行时间标签在矩形外，重画无害（同像素）。
static void drawMotoBottomStatic() {
  tft.drawLine(10, 200, 310, 200, rgb565(45, 48, 55));
  // 47 号第一批 step 4 (GPT 04:23 顺序最后, 垂直零间隙风险最大): 底栏三标签 9→12px。
  // 几何: 标签 y204 顶对齐, 12px ink y204..215; 值行 y216 (12px) 实值数字顶 y218 → 间隙 2 行,
  // "--" 值顶 y223 → 间隙 7 行; 分隔线 y200 → 间隙 3 行。居中列 x 由 cjkStrWidth 同字号算出。
  // 56b 修订：运行时间中心 x111（水温标签中心 22 与平均油耗标签中心 200 的中点）、平均油耗
  // 中心 x200，水温标签左对齐 x10 不动；两标签+值成对左移，平均油耗标签彻底脱离表盘。
  // 注意: 56b 修订：平均油耗值恢复矩形随值左移为 (162,216,76,14)，仍自值行 y216 起，不擦标签底 2 行。
  // 标签完整不再依赖 updateMotoTach 末尾同周期补画。
  // 旧矩形 (212,214,76,16) 与标签底重叠的问题已修 (见 updateMotoAvgFuel 注释与 48 号报告 §7)。
  drawCjkSpr(10, 204, "水温", FONT_CJK_12, C_DIM);
  drawCjkSpr(111 - cjkStrWidth("运行时间", FONT_CJK_12) / 2, 204, "运行时间", FONT_CJK_12, C_DIM);
  drawCjkSpr(200 - cjkStrWidth("平均油耗", FONT_CJK_12) / 2, 204, "平均油耗", FONT_CJK_12, C_DIM);
}

// 转速表区域是否需要更新 (阶段 5): 转速变化 / 扫弧状态变化 / 盘心三行值变化 / 平均油耗值变化。
// 扫弧状态变化必须单独触发 (GPT 补充 2, 不能只靠 |Δrpm|>10):
//   颜色类别 (绿/琥珀/红, 2500/4000)、弧显示/隐藏 (10 RPM)、红区边界 (7000 RPM, 弧进出红区角度)。
// 只做变化检测, 不更新缓存 (缓存由实际绘制函数更新)。
static bool motoTachNeedsUpdate() {
  MotoCache& c = s_motoCache;
  // B8: 变化检测按失效归零的显示转速算, 与实际绘制 (updateMotoArc/updateMotoTach)
  // 同口径, 否则失效翻转时检测与绘制各用一套值、弧/指针不跟失效走。
  float rpmEff = dispRpmEff();
  if (fabsf(rpmEff - c.lastRpm) > 10.0f) return true;
  if (motoArcColor(rpmEff) != motoArcColor(c.lastRpm)) return true;
  if ((rpmEff > 7000.0f) != (c.lastRpm > 7000.0f)) return true;
  char v1[16], v2[16], v3[16], af[20];
  // P1-16/P2-17: 盘心三行与 drawMotoCenterRowText 同口径 (无效 "--", 有效位纳入比较);
  // 平均油耗与 updateMotoAvgFuel 共用 motoAvgFuelStr (同门控/同格式化)。
  bool ok0 = obdPidValid(P_VOLT), ok1 = obdPidValid(P_LOAD), ok2 = obdPidValid(P_THROTTLE);
  if (ok0) snprintf(v1, sizeof v1, "%.1f", s_disp.volt); else snprintf(v1, sizeof v1, "--");
  if (ok1) snprintf(v2, sizeof v2, "%.0f", s_disp.load); else snprintf(v2, sizeof v2, "--");
  if (ok2) snprintf(v3, sizeof v3, "%.0f", s_disp.throttle); else snprintf(v3, sizeof v3, "--");
  motoAvgFuelStr(af, sizeof af);
  if (strcmp(v1, c.voltStr) != 0 || (ok0 ? voltColor(s_disp.volt) : C_DIM) != c.voltColor || ok0 != c.voltValid) return true;
  if (strcmp(v2, c.loadStr) != 0 || ok1 != c.loadValid) return true;
  if (strcmp(v3, c.throttleStr) != 0 || ok2 != c.throttleValid) return true;
  if (strcmp(af, c.avgFuelStr) != 0) return true;
  return false;
}

// ---- Moto 转速表区域更新 (阶段 5: 局部差分, 取代阶段 3 的整区重画) ----
// force (重建): 静态层已由 drawMotoStatic() 画好 (含 drawMotoTachStatic()); 这里只画动态层全量
//   (扫弧全画 + 指针 + 盘心三行 + 平均油耗)。GPS 时间与底部静态不再由本函数补画
//   (整区恢复已取消, 它们不被擦掉, 各自由 updateMotoTopBar/drawMotoStatic 画)。
// 差分: 扫弧差集 (updateMotoArc) + 指针差分 (擦旧画新), 再补画被旧指针擦到或被新指针盖住的
//   盘心文字与平均油耗 (GPT 补充 4); 盘心三行与平均油耗再各自独立触发 (值变化时内部恢复+指针相交处理)。
static void updateMotoTach(bool force) {
  MotoCache& c = s_motoCache;
  // B8: 扫弧/指针按失效归零的显示转速算 (失效时弧归零/空、指针回 0 位); 自检演示不受门控。
  float rpmEff = dispRpmEff();
  if (force) {
    if (motoArcColor(rpmEff) != 0) {
      drawArcBand(314, 120, 115, 118, 180.0f, motoArcEnd(rpmEff), motoArcColor(rpmEff));
      // 刻度在扫弧上层 (原 drawMotoTach 先画弧后画刻度): 弧画完须把落入弧段的刻度线重画回来。
      redrawMotoTicksInRange(180.0f, motoArcEnd(rpmEff));
    }
    drawMotoNeedle(180.0f + rpmEff / 8000.0f * 180.0f);
    updateMotoCenter(true);
    updateMotoAvgFuel(true);
    drawMotoBottomStatic();  // 扫弧/刻度会盖住分隔线, 补画回 (与旧版逐像素一致)
    c.lastRpm = rpmEff;
    return;
  }
  if (!motoTachNeedsUpdate()) return;
  float oldRpm = c.lastRpm;
  float newRpm = rpmEff;
  bool rpmChanged = fabsf(newRpm - oldRpm) > 10.0f ||
                    motoArcColor(newRpm) != motoArcColor(oldRpm) ||
                    (newRpm > 7000.0f) != (oldRpm > 7000.0f);
  if (rpmChanged) {
    float oldDeg = 180.0f + oldRpm / 8000.0f * 180.0f;
    float newDeg = 180.0f + newRpm / 8000.0f * 180.0f;
    updateMotoArc();
    eraseMotoNeedle(oldDeg);
    drawMotoNeedle(newDeg);
    // 指针整线重画会盖住盘心行/平均油耗文字: 把被盖住的文字画回 (GPT 补充 4)。
    // 旧指针擦掉的文字也要画回, 即使新指针不与该文字相交 (旧指针包围盒与新指针包围盒各调一次)。
    redrawMotoTextsOverNeedle(oldDeg);
    redrawMotoTextsOverNeedle(newDeg);
    // 扫弧恢复/重画会擦掉与弧带重叠的平均油耗文字（新位置油耗矩形 (162,214,76,16)
    // 与弧带（y=216 处 x≈245..251）不相交；`drawMotoAvgFuelText()` 无条件画回保留（幂等））:
    // 指针相交检查只覆盖指针包围盒, 弧带擦除不在其中, 须在此无条件把油耗文字画回弧带上层。
    drawMotoAvgFuelText();
    c.lastRpm = newRpm;
  }
  updateMotoCenter(false);
  updateMotoAvgFuel(false);
  // 底部分隔线与三栏标签在转速表上层 (原 drawMotoTach 后补画): 扫弧/刻度重画会盖住分隔线,
  // 须补画回 (只影响 y=200 分隔线与 y=204 标签, 与旧版逐像素一致)。
  drawMotoBottomStatic();
}

// ---- Moto 曲线区网格与图例 (静态层内容, 阶段 4 静态化) ----
// 网格与图例属于静态层: drawMotoStatic() 调用一次 (首次进页/重建后即有, 不等首次曲线刷新);
// updateMotoCurve() 恢复区域后也调用 (恢复会擦掉区内网格图例, 须随区域一起恢复)。
// “静态化”指属于静态层、重建时绘制, 不是只画一次永不重写。绘制顺序/坐标/颜色/文字与阶段 3 原样。
static void drawMotoCurveGridLegend() {
  // 实时曲线: 绘图区 x 22..188, y 93..190
  const int cx0 = 22, cx1 = 188, cy0 = 93, cy1 = 190;
  for (int i = 0; i <= 3; i++) {
    int y = cy0 + i * (cy1 - cy0) / 3;
    tft.drawLine(cx0, y, cx1, y, rgb565(45, 48, 55));
  }
  // 图例 (定版图: 放曲线区顶部, 不压底部)
  drawCjkSpr(cx0, cy0 - 16, "扭矩 0-200 N·m", FONT_CJK_9, C_DIM);
  drawCjkSpr(cx1 - cjkStrWidth("0-240 km/h 车速", FONT_CJK_9), cy0 - 16, "0-240 km/h 车速", FONT_CJK_9, TFT_RED);
}

// ---- Moto 实时曲线区 (阶段 4: 独立刷新, 只在 uiSampleHistory() 新采样时刷新) ----
// 触发: force 或 s_histSeq != c.lastCurveSeq (有新采样到达)。旧 6 值阈值
// (车速/转速/水温/电压/GPS 车速/故障码, 每帧 33ms 检查) 已退役。
// 停车跳过重画: 新采样到达后, 先将当前完整历史数组与上次实际绘制的数组逐字节比对
// (memcmp, 与曲线绘制用同一数据、同一精度: 位相同则绘制像素相同, 无浮点噪声问题)。
//   刚停车过渡期注意: 历史是移位数组 (memmove 左移一位再写末尾)。停车后新采样点虽恒定,
//   但数组仍在移位——旧行车数据逐格左移出队、恒定值从右端补入, 整条曲线形状仍在变化。
//   只比最新点会在刚停车约 10 秒内冻住一条过期曲线 (甚至一直不更新)。因此必须比完整数组,
//   只有与上次绘制的数组完全一致 (且有效元素数相同) 才跳过重画; 否则恢复区域并完整重画。
//   停车约 10 秒后数组全为恒定值, 比对一致, 才真正跳过。
// 无论是否重画, 都更新 lastCurveSeq (已消费本次采样); 只有真正完成绘制时才更新
// lastDrawnTq/Spd/lastDrawnHistN 并置 curveHistValid。
// 首次绘制由 force 保证 (drawMoto/重建路径用 force=true), 且 curveHistValid=false 时不跳过。
// 恢复矩形 (22,77,167,113): 上缘 y=77, 不越界擦到 "km/h" (y68-76, 报告 R11); 宽 167 盖到 x=188 (cx1)。
static void updateMotoCurve(bool force) {
  MotoCache& c = s_motoCache;
  // 2026-12-10 全页自检: 读侧选缓冲——自检时读演示缓冲 (uiSampleHistory 自检时
  // 只写演示缓冲, 正式缓冲不动); 否则读正式缓冲。只改读侧, 不动写侧。
  const float* tqHist = g_selfTest ? s_demoTqHist : s_tqHist;
  const float* spdHist = g_selfTest ? s_demoSpdHist : s_spdHist;
  const uint8_t histN = g_selfTest ? s_demoHistN : s_histN;
  const uint32_t histSeq = g_selfTest ? s_demoHistSeq : s_histSeq;
  if (!force && histSeq == c.lastCurveSeq) return;  // 无新采样: 不刷新
  c.lastCurveSeq = histSeq;  // 消费本次采样 (无论是否重画)
  // 完整数组比对: 与上次实际绘制的数组完全一致且元素数相同 → 跳过重画。
  // force 时不跳过 (保证重建后绘制); curveHistValid=false 时不跳过 (保证首次绘制)。
  if (!force && c.curveHistValid && histN == c.lastDrawnHistN &&
      memcmp(c.lastDrawnTq, tqHist, histN * sizeof(float)) == 0 &&
      memcmp(c.lastDrawnSpd, spdHist, histN * sizeof(float)) == 0) {
    return;
  }
  restoreMotoBackgroundRect(22, 77, 167, 113);  // 宽 167: 曲线绘到 x=188 (cx1), 恢复须盖到该列, 否则旧曲线像素在 x=188 残留
  drawMotoCurveGridLegend();  // 网格+图例 (静态层内容, 恢复后重画)
  // 扭矩灰线 (0-200) + 车速红线 (0-240)
  const int cx0 = 22, cx1 = 188, cy0 = 93, cy1 = 190;
  for (int i = 1; i < histN; i++) {
    int x0 = cx0 + (i - 1) * (cx1 - cx0) / (HIST_N - 1);
    int x1 = cx0 + i * (cx1 - cx0) / (HIST_N - 1);
    int yt0 = cy1 - (int)(tqHist[i - 1] / 200.0f * (cy1 - cy0));
    int yt1 = cy1 - (int)(tqHist[i] / 200.0f * (cy1 - cy0));
    int ys0 = cy1 - (int)(spdHist[i - 1] / 240.0f * (cy1 - cy0));
    int ys1 = cy1 - (int)(spdHist[i] / 240.0f * (cy1 - cy0));
    // V-A 2026-12-05: 曲线 Y 坐标钳制到曲线区 [cy0,cy1] (条纹块根因)。
    // 扭矩 >206 时未钳制的 yt 会画进大车速区 (y<90), 而恢复区只到 y=77,
    // 越界像素永不被擦除, 随采样累积成竖条纹。drawLine 在两端点间线性插值,
    // 端点钳制后整段线必在 [cy0,cy1] 内 (TFT_eSPI 2.5.43 drawLine 本身只按屏界裁剪,
    // 不按曲线区裁剪, 但端点钳制已足够, 无需另加区域裁剪)。
    yt0 = constrain(yt0, cy0, cy1);
    yt1 = constrain(yt1, cy0, cy1);
    ys0 = constrain(ys0, cy0, cy1);
    ys1 = constrain(ys1, cy0, cy1);
    tft.drawLine(x0, yt0, x1, yt1, rgb565(160, 160, 160));
    tft.drawLine(x0, ys0, x1, ys1, TFT_RED);
  }
  // 只有真正完成绘制才更新缓存
  memcpy(c.lastDrawnTq, tqHist, histN * sizeof(float));
  memcpy(c.lastDrawnSpd, spdHist, histN * sizeof(float));
  c.lastDrawnHistN = histN;
  c.curveHistValid = true;
}

// ---- Moto 底部: 水温值 ----
static void updateMotoWaterTemp(bool force) {
  MotoCache& c = s_motoCache;
  // P1-17: 与 updateMotoRuntime 同口径, 补 obdPidValid(P_COOLANT) 门控。
  // 无效时值画 "--" (颜色 C_DIM)、格条全暗; 缓存比较同时比较有效位。
  bool ok = obdPidValid(P_COOLANT);
  char wt[16];
  if (ok) snprintf(wt, sizeof wt, "%.0f°C", s_disp.coolant);
  else snprintf(wt, sizeof wt, "--");
  uint16_t col = ok ? coolantColor(s_disp.coolant) : C_DIM;
  if (force || strcmp(wt, c.coolantStr) != 0 || col != c.coolantColor || ok != c.coolantValid) {
    restoreMotoBackgroundRect(10, 216, 60, 12);
    drawCjkSpr(10, 216, wt, FONT_CJK_12, col);
    strncpy(c.coolantStr, wt, sizeof c.coolantStr - 1); c.coolantStr[sizeof c.coolantStr - 1] = 0;
    c.coolantColor = col;
    c.coolantValid = ok;
  }
}

// ---- Moto 底部: 运行时间 (居中 x=111；x111 = 水温标签中心 22 与平均油耗标签中心 200 的中点) ----
static void updateMotoRuntime(bool force) {
  MotoCache& c = s_motoCache;
  char rt[16];
  // B8 2026-12-05 数据审计修: 与 GT7 同门控 (obdPidValid(P_RUNTIME)), 无效时显 "--"
  // P1-37: 自检时读影子演示值 (不走 OBD 门控)。
  float rtS = g_selfTest ? s_demo.runtimeS : g_vd.runtimeS;
  if (g_selfTest || obdPidValid(P_RUNTIME)) {
    snprintf(rt, sizeof rt, "%u:%02u:%02u",
             (unsigned)(rtS / 3600),
             (unsigned)(((uint32_t)rtS / 60) % 60),
             (unsigned)((uint32_t)rtS % 60));
  } else {
    snprintf(rt, sizeof rt, "--");
  }
  if (force || strcmp(rt, c.runtimeStr) != 0) {
    restoreMotoBackgroundRect(75, 216, 72, 12);  // 报告 3.2
    drawCjkSpr(111 - cjkStrWidth(rt, FONT_CJK_12) / 2, 216, rt, FONT_CJK_12, TFT_WHITE);
    strncpy(c.runtimeStr, rt, sizeof c.runtimeStr - 1); c.runtimeStr[sizeof c.runtimeStr - 1] = 0;
  }
}

// ---- Moto 底部动态 ----
static void updateMotoBottom(bool force) {
  updateMotoWaterTemp(force);
  updateMotoRuntime(force);
  // 平均油耗值不由这里强制刷新: 其背景是表盘渐变, 由转速表区域更新驱动
  // (值变化时 motoTachNeedsUpdate() 触发转速表重画, 随后 updateMotoAvgFuel(true) 刷新并更新缓存);
  // 这里只复核缓存 (转速表重画后已是最新, 正常为 no-op, 作兜底)。
  updateMotoAvgFuel(false);
}

// ---- Moto 静态层 (一次性): 平底色+点阵 + 非转速表静态元素 + 转速表固定底图 ----
// 转速表固定底图 (渐变底/细环/红区/刻度/数字) 在阶段 5 静态化, 由 drawMotoTachStatic() 画,
// 放在 drawMotoBottomStatic() 之前 (底部分隔线与三栏标签在转速表上层, 须后画)。
// 曲线网格与图例在这里 (阶段 4 静态化: 属于静态层, 重建时绘制; 每次曲线刷新恢复区域后
// updateMotoCurve() 也重画它们, 不是只画一次永不重写)。
// "km/h" 标签、底部分隔线与三栏标签是静态, 只画一次。
static void drawMotoStatic() {
  restoreMotoBackgroundRect(0, 0, 320, 240);  // 平底色 + 点阵 (与原 fillScreen+drawDotGrid 逐像素一致)
  // "km/h" (大车速下方, 静态标签)
  tft.setTextFont(1);
  tft.setTextColor(C_DIM, C_DIM);  // 透明底
  tft.setTextDatum(TC_DATUM);
  tft.drawString("km/h", 104, 68);
  tft.setTextDatum(TL_DATUM);
  // 曲线网格与图例 (阶段 4 静态化: 首次进页/重建后即有, 不等首次曲线刷新)
  drawMotoCurveGridLegend();
  // 转速表固定底图 (阶段 5 静态化)
  drawMotoTachStatic();
  // 底部静态元素 (分隔线 + 三栏标签)
  drawMotoBottomStatic();
}

static void updateMotoDynamic(bool force) {
  updateMotoTopBar(force);
  updateMotoSpeed(force);
  updateMotoTach(force);
  updateMotoCurve(force);
  updateMotoBottom(force);
  s_motoCache.valid = true;
}

static void drawMoto() {
  // 全量绘制入口 (drawPage 兜底): 静态层 + 动态全量
  drawMotoStatic();
  resetMotoCache();
  updateMotoDynamic(true);
}

// ---------------- 农历 (Debian lunar / Java 版 lunarInfo, 1900-2049, 已验 6 锚点) ----------------
static const uint32_t kLunarInfo[150] = {
  0x04bd8, 0x04ae0, 0x0a570, 0x054d5, 0x0d260, 0x0d950, 0x16554, 0x056a0, 0x09ad0, 0x055d2,
  0x04ae0, 0x0a5b6, 0x0a4d0, 0x0d250, 0x1d255, 0x0b540, 0x0d6a0, 0x0ada2, 0x095b0, 0x14977,
  0x04970, 0x0a4b0, 0x0b4b5, 0x06a50, 0x06d40, 0x1ab54, 0x02b60, 0x09570, 0x052f2, 0x04970,
  0x06566, 0x0d4a0, 0x0ea50, 0x06e95, 0x05ad0, 0x02b60, 0x186e3, 0x092e0, 0x1c8d7, 0x0c950,
  0x0d4a0, 0x1d8a6, 0x0b550, 0x056a0, 0x1a5b4, 0x025d0, 0x092d0, 0x0d2b2, 0x0a950, 0x0b557,
  0x06ca0, 0x0b550, 0x15355, 0x04da0, 0x0a5d0, 0x14573, 0x052d0, 0x0a9a8, 0x0e950, 0x06aa0,
  0x0aea6, 0x0ab50, 0x04b60, 0x0aae4, 0x0a570, 0x05260, 0x0f263, 0x0d950, 0x05b57, 0x056a0,
  0x096d0, 0x04dd5, 0x04ad0, 0x0a4d0, 0x0d4d4, 0x0d250, 0x0d558, 0x0b540, 0x0b5a0, 0x195a6,
  0x095b0, 0x049b0, 0x0a974, 0x0a4b0, 0x0b27a, 0x06a50, 0x06d40, 0x0af46, 0x0ab60, 0x09570,
  0x04af5, 0x04970, 0x064b0, 0x074a3, 0x0ea50, 0x06b58, 0x055c0, 0x0ab60, 0x096d5, 0x092e0,
  0x0c960, 0x0d954, 0x0d4a0, 0x0da50, 0x07552, 0x056a0, 0x0abb7, 0x025d0, 0x092d0, 0x0cab5,
  0x0a950, 0x0b4a0, 0x0baa4, 0x0ad50, 0x055d9, 0x04ba0, 0x0a5b0, 0x15176, 0x052b0, 0x0a930,
  0x07954, 0x06aa0, 0x0ad50, 0x05b52, 0x04b60, 0x0a6e6, 0x0a4e0, 0x0d260, 0x0ea65, 0x0d530,
  0x05aa0, 0x076a3, 0x096d0, 0x04bd7, 0x04ad0, 0x0a4d0, 0x1d0b6, 0x0d250, 0x0d520, 0x0dd45,
  0x0b5a0, 0x056d0, 0x055b2, 0x049b0, 0x0a577, 0x0a4b0, 0x0aa50, 0x1b255, 0x06d20, 0x0ada0,
};
static int lunarLeapMonth(int y) { return kLunarInfo[y - 1900] & 0xF; }
static int lunarLeapDays(int y) { return (kLunarInfo[y - 1900] & 0x10000) ? 30 : 29; }
static int lunarMonthDays(int y, int m) { return (kLunarInfo[y - 1900] & (0x10000 >> m)) ? 30 : 29; }
static int lunarYearDays(int y) {
  int s = 0;
  for (int m = 1; m <= 12; m++) s += lunarMonthDays(y, m);
  if (lunarLeapMonth(y)) s += lunarLeapDays(y);
  return s;
}
// days-from-civil (Howard Hinnant): 1970-01-01 = 0
static int daysFromCivil(int y, unsigned m, unsigned d) {
  y -= m <= 2;
  int era = (y >= 0 ? y : y - 399) / 400;
  unsigned yoe = (unsigned)(y - era * 400);
  unsigned doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
  unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
  return era * 146097 + (int)doe - 719468;
}
int weekdayOf(int y, int m, int d) {  // v17 小智页用 (ui.h 声明); 0=日 1=一 ... 6=六
  int w = (daysFromCivil(y, m, d) + 4) % 7;  // 1970-01-01 是星期四
  if (w < 0) w += 7;
  return w;  // 0=日 1=一 ... 6=六
}
static bool solarToLunar(int y, int m, int d, int& ly, int& lm, int& ld, bool& leap) {
  if (y < 1900 || y > 2049) return false;
  int offset = daysFromCivil(y, m, d) - daysFromCivil(1900, 1, 31);  // 基准: 1900 正月初一
  if (offset < 0) return false;
  ly = 1900;
  while (offset >= lunarYearDays(ly)) { offset -= lunarYearDays(ly); ly++; }
  int lmo = lunarLeapMonth(ly);
  int mth = 1; leap = false;
  while (true) {
    int dm = (leap && mth == lmo) ? lunarLeapDays(ly) : lunarMonthDays(ly, mth);
    if (offset < dm) { lm = mth; ld = offset + 1; return true; }
    offset -= dm;
    if (lmo && mth == lmo && !leap) leap = true;
    else { leap = false; mth++; }
  }
}
void lunarStr(int y, int m, int d, char* out, size_t n) {  // v17 小智页用 (ui.h 声明)
  int ly, lm, ld; bool leap;
  if (!solarToLunar(y, m, d, ly, lm, ld, leap)) { snprintf(out, n, "农历 --"); return; }
  static const char* kMonths[] = {"正月", "二月", "三月", "四月", "五月", "六月",
                                  "七月", "八月", "九月", "十月", "冬月", "腊月"};
  static const char* kDays[] = {"初一", "初二", "初三", "初四", "初五", "初六", "初七", "初八", "初九", "初十",
                                "十一", "十二", "十三", "十四", "十五", "十六", "十七", "十八", "十九", "二十",
                                "廿一", "廿二", "廿三", "廿四", "廿五", "廿六", "廿七", "廿八", "廿九", "三十"};
  if (leap) snprintf(out, n, "农历闰%s%s", kMonths[lm - 1], kDays[ld - 1]);
  else snprintf(out, n, "农历%s%s", kMonths[lm - 1], kDays[ld - 1]);
}

// ---------------- 日落 (NOAA 近似公式, 需 GPS 经纬度; 已验: 北京 2026-12-02 18:02) ----------------
float sunsetHour(float lat, float lon, int y, int m, int d, float tz) {  // v17 小智页用 (ui.h 声明)
  double Jday = daysFromCivil(y, m, d) + 2440587.5;
  double Jcent = (Jday - 2451545.0) / 36525.0;
  double L0 = fmod(280.46646 + Jcent * (36000.76983 + Jcent * 0.0003032), 360.0);
  double M = 357.52911 + Jcent * (35999.05029 - 0.0001537 * Jcent);
  double e = 0.016708634 - Jcent * (0.000042037 + 0.0000001267 * Jcent);
  double sunEq = sin(M * PI / 180.0) * (1.914602 - Jcent * (0.004817 + 0.000014 * Jcent))
               + sin(2 * M * PI / 180.0) * (0.019993 - 0.000101 * Jcent)
               + sin(3 * M * PI / 180.0) * 0.000289;
  double sunTrueLong = L0 + sunEq;
  double sunAppLong = sunTrueLong - 0.00569 - 0.00478 * sin((125.04 - 1934.136 * Jcent) * PI / 180.0);
  double meanObliq = 23 + (26 + ((21.448 - Jcent * (46.815 + Jcent * (0.00059 - Jcent * 0.001813)))) / 60) / 60;
  double obliqCorr = meanObliq + 0.00256 * cos((125.04 - 1934.136 * Jcent) * PI / 180.0);
  double sunDeclin = asin(sin(obliqCorr * PI / 180.0) * sin(sunAppLong * PI / 180.0)) * 180.0 / PI;
  double varY = tan(obliqCorr / 2 * PI / 180.0);
  varY *= varY;
  double bracket = varY * sin(2 * L0 * PI / 180.0)
                 - 2 * e * sin(M * PI / 180.0)
                 + 4 * e * varY * sin(M * PI / 180.0) * cos(2 * L0 * PI / 180.0)
                 - 0.5 * varY * varY * sin(4 * L0 * PI / 180.0)
                 - 1.25 * e * e * sin(2 * M * PI / 180.0);
  double eqTime = bracket * 180.0 / PI * 4.0;  // 分钟 (NOAA: radToDeg(bracket)*4)
  double zenith = 90.833;
  double cosHA = (cos(zenith * PI / 180.0) - sin(lat * PI / 180.0) * sin(sunDeclin * PI / 180.0))
               / (cos(lat * PI / 180.0) * cos(sunDeclin * PI / 180.0));
  if (cosHA > 1 || cosHA < -1) return -1;
  double ha = acos(cosHA) * 180.0 / PI;
  double solarNoon = 720 - 4 * lon - eqTime + tz * 60.0;  // 分钟
  return (float)((solarNoon + 4 * ha) / 60.0);  // 小时
}

// ---------------- 第 3 页 · GPS 遥测 ----------------
// P2-24 前向声明: 原始帧缓冲 + RAW 行绘制 (定义在后文 P1-37 段, 随 va2-ui.inc B 段抽取进主机测试)。
struct UiRawFrame;
bool uiLastRawFrame(uint8_t idx, UiRawFrame& out);
uint8_t uiRawFrameCount();
void uiListenModeLabel(char* buf, size_t n);
static void drawListenRawRows();
static void drawListen() {
  g_draw->fillScreen(rgb565(10, 10, 12));
  drawDotGrid(rgb565(22, 22, 24));
  // 53 号第三步：监听标题改灰度 16px，同坐标 (10,10)。同几何替换：宽 64px
  // (C/A/N/空格 各 8px + 监/听各 16px) → x10..73，与模式标签 (120,12) 无重叠；
  // drawListen 每 500ms 先 fillScreen 重置背景（入页首帧走 Sprite 离屏，
  // readDstPixel565 双路径 42 号已验 9/9），灰度不二次混合的前提成立。
  // 网格标签仍 9px（47 号已定死）、其余行不动。
  drawCjkSprGray4(10, 10, "CAN 监听", FONT_GRAY4_16, TFT_WHITE);
  // P2-24: 标签跟随串口模式 (分支 b 保留 "DEC 解码值"; 分支 a: RAW 模式画真实原始帧)。
  // 旧注释 ("标签改为 RAW(串口)") 已过期删除: 屏上标签不再恒为 DEC, 也不再是
  // "RAW(串口)"——RAW 模式屏上画的就是原始帧, DEC 模式屏上画解码值, 标签与网格一致。
  char modeLabel[16];
  uiListenModeLabel(modeLabel, sizeof modeLabel);
  drawCjkSpr(120, 12, modeLabel, FONT_CJK_12, C_AMBER);
  if (canIsRecording()) {
    g_draw->fillCircle(190, 16, 5, TFT_RED);
    drawCjkSpr(200, 12, "录制中", FONT_CJK_12, TFT_RED);
  }
  char st[64];
  snprintf(st, sizeof st, "帧数 %lu  速率 %lu fps",
           (unsigned long)canFrameCount(), (unsigned long)canRateFps());
  drawCjkSpr(10, 36, st, FONT_CJK_12, TFT_WHITE);
  snprintf(st, sizeof st, "录制文件: %s", canLogName());
  drawCjkSpr(10, 54, st, FONT_CJK_9, C_DIM);
  // P2-24 (分支 a): RAW 模式画最近 4 帧原始帧, 不画解码网格; DEC 模式走原解码网格 (下)。
  if (canbusRawMode()) {
    drawListenRawRows();
    drawCjkSpr(10, 226, "长按 3 秒录制开关 · CANNORMAL 返回", FONT_CJK_12, C_DIM);  // 2026-12-07: 9px->12px (宽约 198px, 底 238<240)
    return;
  }
  // 解码网格 2x4
  struct Cell { const char* label; char val[20]; uint16_t color; };
  char v1[20], v2[20], v3[20], v4[20], v5[20], v6[20], v7[20], v8[20];
  if (canbusHeard(0x41F)) snprintf(v1, sizeof v1, "%s", canbusGearStr(g_bc.gear));
  else snprintf(v1, sizeof v1, "--");
  if (canbusHeard(0x453)) {
    if (g_bc.blinkerL && g_bc.blinkerR) snprintf(v2, sizeof v2, "双闪");
    else if (g_bc.blinkerL) snprintf(v2, sizeof v2, "左转");
    else if (g_bc.blinkerR) snprintf(v2, sizeof v2, "右转");
    else snprintf(v2, sizeof v2, "灭");
  } else snprintf(v2, sizeof v2, "--");
  if (canbusHeard(0x454)) {
    int n = 0;
    for (int i = 0; i < 4; i++) if (g_bc.doorOpen[i]) n++;
    if (g_bc.bootOpen) n++;
    snprintf(v3, sizeof v3, n > 0 ? "开 %d 扇" : "全关", n);
  } else snprintf(v3, sizeof v3, "--");
  // B6 2026-12-05 数据审计修: 轮速前/后轮各认各的帧 (0x29A 前轮 / 0x285 后轮), 只听到一侧时
  // 显示该侧均值, 另一侧无数据不显示假 0; 转向角 0x002 用 steerBc, 0x185 用 steerAngle2。
  if (canbusHeard(0x29A))
    snprintf(v4, sizeof v4, "%.0f km/h", (g_bc.wheelFL + g_bc.wheelFR) / 2);
  else if (canbusHeard(0x285))
    snprintf(v4, sizeof v4, "%.0f km/h", (g_bc.wheelRL + g_bc.wheelRR) / 2);
  else snprintf(v4, sizeof v4, "--");
  if (canbusHeard(0x002))
    snprintf(v5, sizeof v5, "%+.1f°", g_bc.steerAngleBc);
  else if (canbusHeard(0x185))
    snprintf(v5, sizeof v5, "%+.1f°", g_bc.steerAngle2);
  else snprintf(v5, sizeof v5, "--");
  if (canbusHeard(0x15C)) snprintf(v6, sizeof v6, "%.0f%%", g_bc.gasPct);
  else snprintf(v6, sizeof v6, "--");
  if (canbusHeard(0x4F9) && g_bc.seatbeltKnown)
    snprintf(v7, sizeof v7, "%s", g_bc.seatbeltLatched ? "系好" : "未系");
  else snprintf(v7, sizeof v7, "--");
  if (canbusHeard(0x454)) snprintf(v8, sizeof v8, "%s", g_bc.brakePedal ? "踩下" : "松开");
  else snprintf(v8, sizeof v8, "--");
  Cell cells[8] = {
    {"挡位", "", TFT_WHITE}, {"转向灯", "", TFT_WHITE}, {"车门", "", TFT_WHITE}, {"轮速", "", TFT_WHITE},
    {"转向角", "", TFT_WHITE}, {"油门", "", TFT_WHITE}, {"安全带", "", TFT_WHITE}, {"刹车踏板", "", TFT_WHITE},
  };
  strcpy(cells[0].val, v1); strcpy(cells[1].val, v2); strcpy(cells[2].val, v3); strcpy(cells[3].val, v4);
  strcpy(cells[4].val, v5); strcpy(cells[5].val, v6); strcpy(cells[6].val, v7); strcpy(cells[7].val, v8);
  int cxs[2] = {10, 165};
  int cys[4] = {80, 116, 152, 188};
  for (int i = 0; i < 8; i++) {
    int x = cxs[i % 2], y = cys[i / 2];
    g_draw->fillRoundRect(x, y, 145, 32, 3, C_PANEL2);
    // 47 号第一批 step 3 结论 (2026-12-09 05:15): 网格标签不放大, 全部留 9px。
    // 试验 (7 号格 刹车踏板 12px) 板上 "--" 值显 7 行间隙、重画稳定, 但字库逐像素分析
    // 证明: 12px 中文标签 ink 占满 y+4..y+15, 12px 中文值 ink 从 y+16 起, 实值 (踩下/松开、
    // 左转、系好等) 为 0 行背景像素, 且 3 格有 2-3 列 ink 相邻接触 (合成图见 47 号报告 §5),
    // 按 GPT 04:23 规则 (0 行不放大, 除非实屏证明清楚分离; 台架无 CAN 实值无法实屏证明)
    // 不放大, 试验格回退 9px。
    drawCjkSpr(x + 6, y + 4, cells[i].label, FONT_CJK_9, C_DIM);
    drawCjkSpr(x + 6, y + 16, cells[i].val, FONT_CJK_12, cells[i].color);
  }
  drawCjkSpr(10, 226, "长按 3 秒录制开关 · CANNORMAL 返回", FONT_CJK_12, C_DIM);  // 2026-12-07: 9px->12px (宽约 198px, 底 238<240)
}

// ---------------- 自检演示值 ----------------
// P1-37: 只写影子变量 s_demo, 绝不写 g_vd (旧代码每帧写 g_vd.rpm/speed/coolant/
// tripKm/avgFuel/dtcCount 等, 污染真实数据与本趟统计)。自检画面经 updateDisp
// (s_disp)、formatTile (T_RUNTIME/T_AVG_FUEL/T_TRIP_KM)、updateMotoRuntime、
// updateMotoAvgFuel/drawMotoAvgFuelText、uiSampleHistory 在 g_selfTest 时读影子值。
static void applySelfTestDemo() {
  if (!g_selfTest) return;
  uint32_t el = millis() - g_selfTestStart;
  float t = el / 6000.0f; if (t > 1) t = 1;
  float rpm;
  if (t < 0.4f) rpm = t / 0.4f * 8000;
  else if (t < 0.7f) rpm = 8000 - (t - 0.4f) / 0.3f * 8000;
  else rpm = 0;
  s_demo.rpm = rpm;
  s_demo.speed = rpm / 8000 * 120;
  s_demo.gpsSpeed = s_demo.speed;
  s_demo.coolant = 20 + 70 * (t < 0.67f ? t / 0.67f : 1.0f);
  s_demo.voltage = 12.0f + 2.2f * (t < 0.5f ? t / 0.5f : 1.0f);
  if (s_demo.voltage > 14.2f) s_demo.voltage = 14.2f;
  s_demo.load = rpm / 8000 * 80;
  s_demo.throttle = rpm / 8000 * 60;
  s_demo.mapKpa = 30 + rpm / 8000 * 50;
  s_demo.torque = s_demo.load * 2;
  s_demo.runtimeS = t * 1400;
  s_demo.tripKm = t * 5;
  s_demo.avgFuel = 8.1f;
  // 2026-12-10 全页自检: 进气温度 25→40℃、机油温度 25→60℃、CVT 油温 25→50℃，
  // 跟水温同一爬升曲线 (t/0.67)。
  float tc = (t < 0.67f ? t / 0.67f : 1.0f);
  s_demo.intakeTemp = 25 + 15 * tc;
  s_demo.oilTemp = 25 + 35 * tc;
  s_demo.cvtTemp = 25 + 25 * tc;
}

// DSP-1 (P1-37): GT7 三页自检读影子值只读出口。只读 s_demo, 绝不写 (写权限仍只在
// applySelfTestDemo); 非自检返回 false 且不碰输出参数; 空指针参数跳过。
// (原型不进 ui.h——本组文件范围只含 ui.cpp/gt7themes.cpp/pagedraw.cpp;
// gt7themes.cpp 内另行前向声明, 与此处定义一致。)
// 2026-12-10 全页自检: 扩展 4 个输出 (进气压力 MAP 供 VB 页; 进气温度/机油温度/
// CVT 油温供 GT7 三页), vbpages.cpp 与 gauge_page_xiaozhi.cc 内另行前向声明。
bool uiSelfTestDemo(float* rpm, float* speed, float* coolant, float* voltage,
                    float* load, float* throttle, float* tripKm, float* avgFuel,
                    float* runtimeS, float* mapKpa, float* intakeTemp,
                    float* oilTemp, float* cvtTemp) {
  if (!g_selfTest) return false;
  if (rpm) *rpm = s_demo.rpm;
  if (speed) *speed = s_demo.speed;
  if (coolant) *coolant = s_demo.coolant;
  if (voltage) *voltage = s_demo.voltage;
  if (load) *load = s_demo.load;
  if (throttle) *throttle = s_demo.throttle;
  if (tripKm) *tripKm = s_demo.tripKm;
  if (avgFuel) *avgFuel = s_demo.avgFuel;
  if (runtimeS) *runtimeS = s_demo.runtimeS;
  if (mapKpa) *mapKpa = s_demo.mapKpa;
  if (intakeTemp) *intakeTemp = s_demo.intakeTemp;
  if (oilTemp) *oilTemp = s_demo.oilTemp;
  if (cvtTemp) *cvtTemp = s_demo.cvtTemp;
  return true;
}

// P2-24 (分支 a): 监听页原始帧环形缓冲。只存已收到的帧, 不新增车辆通信。
// 喂入钩子 (合并时接线, 本文件外一行): canbus.cpp canbusDecode() 或 obd.cpp
// canListenTask() 在收到帧后调 uiNoteRawFrame(msg.identifier,
// msg.data_length_code, msg.data)。本组 diff 不碰 canbus.cpp/obd.cpp (他组文件),
// 故喂入行以文本形式写在修复报告, 由协调员合 patch 时接上; 未接线前环为空,
// 监听页 RAW 模式显示"暂无原始帧", 不编帧。进监听时 uiTask 调 uiClearRawFrames()
// 清环 (旧帧不得冒充本次监听收到的帧)。
// 置于此处 (P1-37 段内): 须在 drawListen 之前定义 (该函数在前文调用, 见前向声明),
// 且随 va2-ui.inc B 段抽取进主机测试。
struct UiRawFrame {
  uint32_t id = 0;      // CAN ID
  uint8_t dlc = 0;      // 数据长度 (已钳制 0-8)
  uint8_t data[8] = {0};
  uint32_t ms = 0;      // 收到时刻 (millis)
};
#define UI_RAW_N 4
static UiRawFrame s_rawFrames[UI_RAW_N];
static uint8_t s_rawFrameN = 0;     // 环内有效帧数 (<= UI_RAW_N)
static uint8_t s_rawFrameHead = 0;  // 下一写入槽
void uiNoteRawFrame(uint32_t id, uint8_t dlc, const uint8_t* data) {
  UiRawFrame& f = s_rawFrames[s_rawFrameHead];
  f.id = id;
  f.dlc = dlc > 8 ? 8 : dlc;
  f.ms = millis();
  for (int i = 0; i < 8; i++) f.data[i] = (data && i < f.dlc) ? data[i] : 0;
  s_rawFrameHead = (s_rawFrameHead + 1) % UI_RAW_N;
  if (s_rawFrameN < UI_RAW_N) s_rawFrameN++;
}
void uiClearRawFrames() { s_rawFrameN = 0; s_rawFrameHead = 0; }
uint8_t uiRawFrameCount() { return s_rawFrameN; }
// 取第 idx 新的帧 (0=最新); 越界返回 false。
bool uiLastRawFrame(uint8_t idx, UiRawFrame& out) {
  if (idx >= s_rawFrameN) return false;
  uint8_t slot = (s_rawFrameHead + UI_RAW_N - 1 - idx) % UI_RAW_N;
  out = s_rawFrames[slot];
  return true;
}

// P2-24 (分支 b): 监听页标签跟随串口模式。RAW 模式 "RAW 原始帧",
// DEC 模式 "DEC 解码值" (rev4 标签保留)。
void uiListenModeLabel(char* buf, size_t n) {
  snprintf(buf, n, "%s", canbusRawMode() ? "RAW 原始帧" : "DEC 解码值");
}

// P2-24 (分支 a): RAW 模式画最近 4 帧原始帧 (ID + DLC + 数据字节, 0=最新在上)。
// 只显示已收到的帧; 未收到帧时显示"暂无原始帧", 不编帧。由 drawListen 在 RAW 模式调。
// (纯文本行, 不画底板: drawListen 已铺深色底; 只用 data.h 颜色与 drawCjkSpr,
//  使本函数能随 va2-ui.inc B 段进主机测试——主机桩只有 drawPixel, 无 fillRoundRect。)
void drawCjkSpr(int x, int y, const char* str, const CjkFont& f,
                uint16_t color);  // 前向声明 (定义在 ui.cpp 前文; 拆两行写, 避开 extract 唯一性整行匹配)
static void drawListenRawRows() {
  int n = uiRawFrameCount();
  if (n == 0) {
    drawCjkSpr(16, 88, "暂无原始帧", FONT_CJK_12, C_DIM);
    return;
  }
  for (int i = 0; i < n && i < UI_RAW_N; i++) {
    UiRawFrame f;
    if (!uiLastRawFrame((uint8_t)i, f)) break;
    int y = 80 + i * 32;
    char line[64];
    int m = snprintf(line, sizeof line, "0x%03X [%u]", (unsigned)f.id, (unsigned)f.dlc);
    for (int j = 0; j < f.dlc && m < (int)sizeof line - 4; j++)
      m += snprintf(line + m, sizeof line - m, " %02X", f.data[j]);
    drawCjkSpr(16, y + 8, line, FONT_CJK_12, C_TEXT);
  }
}

// ---------------- 自检壁纸（二期） ----------------
// 自检期间若有壁纸（gauge.set_wallpaper 下载的 320×240 图）：
// 首帧全屏推壁纸，之后每帧只重画底部状态条（先恢复壁纸像素再画进度条+数值），
// 脏区只有状态条，SPI 推送量小。无壁纸时走阶段 5 原路径（整页演示扫表）。
static uint16_t* s_wpBuf = nullptr;   // 壁纸像素缓冲（PSRAM，153600 字节，懒加载常驻）
static bool s_wpDrawn = false;

static void drawSelfTestWallpaper() {
  if (!s_wpBuf) {
    s_wpBuf = (uint16_t*)ps_malloc(320 * 240 * 2);
    if (!s_wpBuf) return;  // 分配失败：回退到阶段 5 原路径（调用方已判断有壁纸文件才进这里）
  }
  if (!s_wpDrawn) {
    if (!gaugeReadWallpaper(s_wpBuf)) { s_wpDrawn = false; return; }
    tft.setAddrWindow(0, 0, 320, 240);
    tft.pushColors(s_wpBuf, 320 * 240, true);
    s_wpDrawn = true;
  }
  // 底部状态条（y 200-240）：先恢复壁纸像素，再画进度条 + 自检数值
  tft.setAddrWindow(0, 200, 320, 40);
  tft.pushColors(s_wpBuf + 200 * 320, 320 * 40, true);
  uint32_t el = millis() - g_selfTestStart;
  float t = el / 6000.0f; if (t > 1) t = 1;
  // 进度条
  tft.fillRoundRect(20, 208, 280, 10, 5, rgb565(40, 44, 52));
  tft.fillRoundRect(20, 208, (int)(280 * t), 10, 5, C_GOLD);
  // 自检数值（演示扫表值，真实数据铁律：自检演示值只在自检屏显示，不进日志/快照）
  char buf[64];
  snprintf(buf, sizeof buf, "自检中  转速 %.0f  车速 %.0f  水温 %.0f", g_vd.rpm, g_vd.speed, g_vd.coolant);
  drawCjkSpr(20, 224, buf, FONT_CJK_12, TFT_WHITE);
}

// ---------------- 熄火告别 ----------------
static void drawFarewell() {
  tft.fillScreen(TFT_BLACK);
  const char* g = "辛苦了，车主";
  int gw = cjkStrWidth(g, FONT_CJK_24);
  drawCjkSpr((320 - gw) / 2, 70, g, FONT_CJK_24, C_GOLD);
  char l1[48], l2[48];
  snprintf(l1, sizeof l1, "里程 %.1f km · 时长 %u:%02u:%02u", g_vd.tripKm,
           (unsigned)(g_vd.tripSec / 3600),
           (unsigned)((g_vd.tripSec / 60) % 60),
           (unsigned)(g_vd.tripSec % 60));
  snprintf(l2, sizeof l2, "平均油耗 %.1f L/100km · 最高水温 %.0f°C",
           g_vd.avgFuel, g_vd.tripMaxCoolant);
  int w1 = cjkStrWidth(l1, FONT_CJK_12);
  int w2 = cjkStrWidth(l2, FONT_CJK_12);
  drawCjkSpr((320 - w1) / 2, 130, l1, FONT_CJK_12, TFT_WHITE);
  drawCjkSpr((320 - w2) / 2, 152, l2, FONT_CJK_12, TFT_WHITE);
  // 驾驶评分: 100 起, 每次急加速/急刹各扣 2 分, 下限 0 (二期 B 组 2026-12-10
  // 定版; 此前旧公式为扣 5 分、下限 60, 与新规矛盾, 已按任务书改齐。
  // 计数口径仍为 main.cpp 现行 ±3.0 m/s², 见 drive_ext.cpp 头注)。
  int score = 100 - 2 * (int)(g_vd.harshAccel + g_vd.harshBrake);
  if (score < 0) score = 0;
  char l3[32];
  snprintf(l3, sizeof l3, "驾驶评分 %d 分", score);
  int w3 = cjkStrWidth(l3, FONT_CJK_12);
  drawCjkSpr((320 - w3) / 2, 174, l3, FONT_CJK_12, C_GREEN);
  // 二期 B 组 (2026-12-10): 零百加速最好成绩行。只加一行 (y=196, 与上行
  // 同字号/同居中, 空白处加行, 不动已有各行坐标/字号/颜色); 无成绩显 --。
  // 读 g_persist.accelBestMs (NVS 持久最好成绩, 行车电脑重置/熄火不丢)。
  char l4[40];
  if (g_persist.accelBestMs > 0)
    snprintf(l4, sizeof l4, "零百加速最好 %.1f 秒", g_persist.accelBestMs / 1000.0f);
  else
    snprintf(l4, sizeof l4, "零百加速最好 --");
  int w4 = cjkStrWidth(l4, FONT_CJK_12);
  drawCjkSpr((320 - w4) / 2, 196, l4, FONT_CJK_12, TFT_WHITE);
}

// ---------------- 简表页 (PAGE_SIMPLE, fix20 外部改版 page10) ----------------
// 六大格 154x68 (x4/162, y28/99/170): 车速/转速/水温/电压/负荷/进气温度,
// 标签 CJK_12 左上、单位 CJK_12 右上、数值 font6 右对齐; 车速跟变色规则
// (0-50白/51-80绿/81-110橙/111+红/无数据灰), 水温>=105 红, 其余白。
// 顶栏: 时间+运行 左 / 车内温度右。无数据 "--" 灰。静态 force 画一次,
// 动态值缓存 (字符串+颜色), 静态重画时缓存失效 (fix12 教训)。
#define SIMPLE_BG rgb565(5, 8, 12)
#define SIMPLE_CARD rgb565(16, 24, 33)
#define SIMPLE_LABEL rgb565(143, 163, 184)
#define SIMPLE_DIM rgb565(107, 119, 133)
#define SIMPLE_LINE rgb565(36, 50, 64)
#define SIMPLE_CYAN rgb565(53, 195, 255)
#define SIMPLE_GREEN rgb565(53, 224, 122)
#define SIMPLE_ORANGE rgb565(255, 140, 26)
#define SIMPLE_RED rgb565(255, 64, 64)

struct SimpleCell {
  const char* label;
  const char* unit;
  PidIdx pid;
  const char* fmt;
};
static const SimpleCell SIMPLE_CELLS[6] = {
  {"车速", "km/h", P_SPEED, "%.0f"},
  {"转速", "RPM", P_RPM, "%.0f"},
  {"水温", "°C", P_COOLANT, "%.0f"},
  {"电压", "V", P_VOLT, "%.1f"},
  {"负荷", "%", P_LOAD, "%.0f"},
  {"进气温度", "°C", P_INTAKE_T, "%.0f"},
};

struct SimpleCache {
  bool valid = false;
  char valStr[6][16];
  uint16_t valCol[6] = {0};
  char timeStr[16];
  char runtimeStr[16];
  char cabinStr[16];
};
static SimpleCache s_simpleCache;

static float simpleCellValue(int i) {
  switch (i) {
    case 0: return s_disp.speed;
    case 1: return s_disp.rpm;
    case 2: return s_disp.coolant;
    case 3: return s_disp.volt;
    case 4: return s_disp.load;
    default: return g_selfTest ? s_demo.intakeTemp : g_vd.intakeTemp;
  }
}

// B8 口径: 非自检且 PID 无效显 "--", 不编数; 自检演示不受门控。
static void fmtSimpleVal(char* buf, size_t n, float v, PidIdx pid, const char* fmt) {
  if (!g_selfTest && !obdPidValid(pid)) snprintf(buf, n, "--");
  else snprintf(buf, n, fmt, v);
}

static void updateSimpleTopBar(bool force) {
  char timeBuf[16];
  drawGpsTime(timeBuf, sizeof timeBuf);
  if (force || strcmp(timeBuf, s_simpleCache.timeStr) != 0) {
    g_draw->fillRect(12, 2, 52, 20, SIMPLE_BG);
    g_draw->setTextFont(2);
    g_draw->setTextColor(TFT_WHITE, TFT_WHITE);
    g_draw->setTextDatum(TL_DATUM);
    g_draw->setCursor(14, 4);
    g_draw->print(timeBuf);
    strncpy(s_simpleCache.timeStr, timeBuf, sizeof s_simpleCache.timeStr - 1);
    s_simpleCache.timeStr[sizeof s_simpleCache.timeStr - 1] = 0;
  }
  // 运行时间: >=1 小时 H:MM, 否则 MM:SS; obdPidValid(P_RUNTIME) 门控。
  char rt[16];
  float rtS = g_selfTest ? s_demo.runtimeS : g_vd.runtimeS;
  if (g_selfTest || obdPidValid(P_RUNTIME)) {
    if (rtS >= 3600) snprintf(rt, sizeof rt, "%u:%02u",
                              (unsigned)(rtS / 3600),
                              (unsigned)(((uint32_t)rtS / 60) % 60));
    else snprintf(rt, sizeof rt, "%02u:%02u",
                  (unsigned)((uint32_t)rtS / 60),
                  (unsigned)((uint32_t)rtS % 60));
  } else {
    snprintf(rt, sizeof rt, "--");
  }
  if (force || strcmp(rt, s_simpleCache.runtimeStr) != 0) {
    g_draw->fillRect(66, 2, 110, 20, SIMPLE_BG);
    drawCjkSpr(68, 5, "运行", FONT_CJK_12, TFT_WHITE);
    g_draw->setTextFont(2);
    g_draw->setTextColor(TFT_WHITE, TFT_WHITE);
    g_draw->setTextDatum(TL_DATUM);
    g_draw->setCursor(96, 4);
    g_draw->print(rt);
    strncpy(s_simpleCache.runtimeStr, rt, sizeof s_simpleCache.runtimeStr - 1);
    s_simpleCache.runtimeStr[sizeof s_simpleCache.runtimeStr - 1] = 0;
  }
  char tmp[16];
  if (g_vd.cabinValid) snprintf(tmp, sizeof tmp, "车内 %.0f°C", g_vd.cabinTemp);
  else snprintf(tmp, sizeof tmp, "车内 --°C");
  if (force || strcmp(tmp, s_simpleCache.cabinStr) != 0) {
    int tw = cjkStrWidth(tmp, FONT_CJK_16);
    g_draw->fillRect(228, 2, 88, 20, SIMPLE_BG);
    drawCjkSpr(314 - tw, 3, tmp, FONT_CJK_16, TFT_WHITE);
    strncpy(s_simpleCache.cabinStr, tmp, sizeof s_simpleCache.cabinStr - 1);
    s_simpleCache.cabinStr[sizeof s_simpleCache.cabinStr - 1] = 0;
  }
}

static void updateSimpleValues(bool force) {
  for (int i = 0; i < 6; i++) {
    char buf[16];
    float v = simpleCellValue(i);
    fmtSimpleVal(buf, sizeof buf, v, SIMPLE_CELLS[i].pid, SIMPLE_CELLS[i].fmt);
    bool noData = (strcmp(buf, "--") == 0);
    uint16_t col = TFT_WHITE;
    if (noData) col = SIMPLE_DIM;
    else if (i == 0) {  // 车速变色 (按显示取整值分档)
      int s = (int)(v + 0.5f);
      col = s <= 50 ? TFT_WHITE : s <= 80 ? SIMPLE_GREEN
            : s <= 110 ? SIMPLE_ORANGE : SIMPLE_RED;
    } else if (i == 2 && v >= 105.0f) col = SIMPLE_RED;
    if (!force && strcmp(buf, s_simpleCache.valStr[i]) == 0 &&
        col == s_simpleCache.valCol[i]) continue;
    int cx = (i % 2 == 0) ? 4 : 162;
    int cy = 28 + (i / 2) * 71;
    g_draw->fillRect(cx + 6, cy + 20, 142, 44, SIMPLE_CARD);
    g_draw->setTextFont(6);
    int vw = g_draw->textWidth(buf);
    g_draw->setTextColor(col, col);
    g_draw->setCursor(cx + 146 - vw, cy + 19);
    g_draw->print(buf);
    strncpy(s_simpleCache.valStr[i], buf, sizeof s_simpleCache.valStr[i] - 1);
    s_simpleCache.valStr[i][sizeof s_simpleCache.valStr[i] - 1] = 0;
    s_simpleCache.valCol[i] = col;
  }
}

static void drawSimplePage(bool force) {
  if (!s_simpleCache.valid) force = true;
  if (force) {
    g_draw->fillScreen(SIMPLE_BG);
    g_draw->fillRect(6, 5, 3, 14, SIMPLE_CYAN);
    g_draw->drawFastHLine(0, 23, 320, SIMPLE_LINE);
    for (int i = 0; i < 6; i++) {
      int cx = (i % 2 == 0) ? 4 : 162;
      int cy = 28 + (i / 2) * 71;
      g_draw->fillRoundRect(cx, cy, 154, 68, 6, SIMPLE_CARD);
      // 左侧竖条: fix27 美化05 亮版A 六格同亮青 (数值超限变色逻辑保留)
      g_draw->fillRect(cx, cy + 10, 3, 48, SIMPLE_CYAN);
      drawCjkSpr(cx + 10, cy + 6, SIMPLE_CELLS[i].label, FONT_CJK_12, SIMPLE_LABEL);
      int uw = cjkStrWidth(SIMPLE_CELLS[i].unit, FONT_CJK_12);
      drawCjkSpr(cx + 146 - uw, cy + 3, SIMPLE_CELLS[i].unit, FONT_CJK_12, SIMPLE_LABEL);
      s_simpleCache.valStr[i][0] = 0;
    }
    s_simpleCache.timeStr[0] = 0;
    s_simpleCache.runtimeStr[0] = 0;
    s_simpleCache.cabinStr[0] = 0;
    s_simpleCache.valid = true;
  }
  updateSimpleTopBar(force);
  updateSimpleValues(force);
}

// ---------------- 页面分发 + 入口 (12 页, fix10 删 HUD 主页) ----------------
static void drawPage(uint8_t p) {
  bool force = s_carForce;
  s_carForce = false;
  // P1-13 (审计 X-1): GT7 强制全量重建入口。pdVal 值缓存只在这里、且仅当本次
  // 确实是全量重建 (force) 时才清; 正常增量帧 force=false, 绝不清缓存。
  // (切页时 uiSetPage 已调过一次, 这里再调是幂等的同一重建。)
  // V-B 页同款: force 时清 pdVal 缓存, vbDraw() 静态帧全量重画。
  if (force) pdValReset();
  switch (p) {
    case PAGE_GT3: case PAGE_RETRO:
      gt7Draw(p - PAGE_GT3, force);
      break;
    case PAGE_TACH:
    case PAGE_VB_ARC: case PAGE_VB_ARC2: case PAGE_VB_HEALTH: case PAGE_VB_GPS:
      vbDraw(p, force);  // V-B 页 + 转速页: 静态只在 force 时画, 动态走 pdVal 缓存
      break;
    case PAGE_KING: drawKing(); break;
    case PAGE_MOTO: drawMoto(); break;
    case PAGE_DIAG: diagDraw(); break;  // V-A.3 F4: 系统诊断页 (只读显示)
    case PAGE_SIMPLE: drawSimplePage(force); break;  // 2026-12-08 新增简表页
    default: drawKing(); break;
  }
}

// ---------------- 横幅系统 (告警 > 暖车) ----------------
// 告警条件: 水温>110 持续 5 秒 / 电压<12.2 且运转持续 5 秒 / 新增故障码;
// 确认后 60 秒内不再弹; 条件解除自动消。
static bool s_alertActive = false;
static char s_alertTxt[48] = "";
static uint16_t s_alertColor = 0;
static uint32_t s_alertAckUntil = 0;
static bool s_alertAckActive = false;  // A8 (第三轮, P2-23): 确认是否在 60 秒抑制期内。
// 只凭 s_alertAckUntil==0 无法区分"从未确认"与"确认已过期", millis() 回绕到
// >2^31 后 (int32_t)(millis()-0)<0 会把"从未确认"误判为确认未到期而抑制告警;
// 用独立标志 gate 有符号差值判断, 初始 false, 只有 uiAlertAck() 置 true。
static uint8_t s_alertCond = 0;  // 0 无 1 水温 2 电压 3 新增故障码
static uint32_t s_coolSince = 0, s_voltSince = 0;
static bool s_dtcLatched = false;
static char s_baselineDtc[6][6];    // P1-18: 告警基线故障码集合 ("P0301" 等, 与 g_vd.dtcCodes 同格式)
static uint8_t s_baselineN = 0;     // 基线码数量
static bool s_baselineInit = false;  // 基线是否已建立 (首次成功读取时建立, 不告警)

static uint32_t s_alertManualUntil = 0;  // fix22 手动横幅保持到期 (0=无)
static bool s_alertFromCheck = false;    // fix22 checkAlerts 内部调用标记
void uiShowAlertHold(const char* txt, uint16_t color, uint32_t holdMs) {
  uiShowAlert(txt, color);
  if (s_alertActive) s_alertManualUntil = millis() + holdMs;
}
void uiShowAlert(const char* txt, uint16_t color) {
  // A8: 只有确认标志有效时才做有符号差值判断; 过期后清标志, 不再抑制。
  if (s_alertAckActive) {
    if ((int32_t)(millis() - s_alertAckUntil) < 0) return;  // P2-23: 有符号差值 (millis 回绕安全); 确认后 60 秒内不再弹
    s_alertAckActive = false;
  }
  strncpy(s_alertTxt, txt, sizeof s_alertTxt - 1);
  s_alertTxt[sizeof s_alertTxt - 1] = 0;
  s_alertColor = color;
  if (!s_alertActive) { s_alertActive = true; }  // 阶段 6: 横幅出现不重建
  // fix22: 手动调用默认保持 6 秒 (checkAlerts 内部调用由 s_alertFromCheck 区分,
  // 其横幅仍随条件解除即消, 行为不变)。
  if (!s_alertFromCheck) s_alertManualUntil = millis() + 6000;
}

bool uiAlertActive() { return s_alertActive; }

void uiAlertAck() {
  if (!s_alertActive) return;
  s_alertActive = false;
  s_alertManualUntil = 0;  // fix22
  s_alertCond = 0;
  s_dtcLatched = false;
  s_alertAckUntil = millis() + 60000;
  s_alertAckActive = true;  // A8: 确认抑制期由标志 gate, 不是只靠时间戳初值
  // 阶段 6: 消失不调 uiForceRedraw, 由 uiDrawBanners 检测 kind 变化并请求恢复
}

static void drawAlertBanner() {
  int w = cjkStrWidth(s_alertTxt, FONT_CJK_9) + 16;
  int x = (320 - w) / 2;
  tft.fillRoundRect(x, 4, w, 16, 8, s_alertColor);
  drawCjkSpr(x + 8, 7, s_alertTxt, FONT_CJK_9, TFT_BLACK);
  s_bannerX = x; s_bannerW = w;  // 阶段 6: 记录屏上横幅矩形
}

// 每帧评估告警条件 (uiTask 调)
static void checkAlerts() {
  uint32_t now = millis();
  uint8_t cond = 0;
  // B9 2026-12-05 数据审计修: 水温判据补 obdPidValid(P_COOLANT) (电压那路本来就有)。
  // OBD 断开后 g_vd.coolant 残留旧高温值, 不验有效位会持续误报。
  if (obdPidValid(P_COOLANT) && g_vd.coolant > 110) {
    if (s_coolSince == 0) s_coolSince = now;
    if (now - s_coolSince >= 5000) cond = 1;
  } else s_coolSince = 0;
  if (g_vd.engineOn && obdPidValid(P_VOLT) && g_vd.voltage < 12.2f) {
    if (s_voltSince == 0) s_voltSince = now;
    if (now - s_voltSince >= 5000) cond = 2;
  } else s_voltSince = 0;
  // P1-18: 告警 DTC 基线改为集合比较。旧逻辑只比数量 (dtcCount > s_lastAlertDtc):
  // 旧码换新码数量不变时漏报, 首次读取即把车上旧码当新增误报。
  // P1-6: 读取不完整时不更新基线、不清除锁存, 横幅显示"故障码读取不完整"而不是按 0 码处理。
  //   注: ui.cpp 内没有 DTC 数量/码表显示位 (码表只在 gt7themes/input 的图标与日志里),
  //   告警横幅是 ui.cpp 唯一的 DTC 显示面, 故不完整提示落在这里。
  // P1-7: 仅当本次读取成功且 dtcCount==0 时才清锁存。
  // 2026-12-11 fix3 MIL 门控: DTC 报警只按 PID 0x01 byte A bit7 (obdMilOn())。
  // 实车: 车仪表盘无故障灯, 板子却报 MIL ON/DTC 2 个——有存码≠亮灯
  // (P0461 油位传感器等存码不一定点亮 MIL)。MIL 位 0 时不弹故障横幅;
  // 基线/锁存 bookkeeping 不动 (MIL 亮起后新码仍能报), 只把 cond=3 的
  // 触发门在 obdMilOn() 上。诊断页仍显示存码数 (Mode 03 计数不动)。
  if (g_vd.dtcIncomplete) {
    if (cond == 0 && obdMilOn()) cond = 3;  // 读不全 ≠ 0 码: 提示不完整, 不更新基线、不清锁存
  } else if (g_vd.dtcReadOk) {
    if (!s_baselineInit) {
      // 首次成功读取: 建立基线, 不告警 (车上旧码不是新增)。
      for (int i = 0; i < g_vd.dtcCount && i < 6; i++) {
        strncpy(s_baselineDtc[i], g_vd.dtcCodes[i], sizeof s_baselineDtc[i] - 1);
        s_baselineDtc[i][sizeof s_baselineDtc[i] - 1] = 0;
      }
      s_baselineN = g_vd.dtcCount < 6 ? g_vd.dtcCount : 6;
      s_baselineInit = true;
    } else {
      // 发现基线中没有的新码才锁存告警。
      for (int i = 0; i < g_vd.dtcCount && i < 6; i++) {
        bool found = false;
        for (int j = 0; j < s_baselineN; j++)
          if (strcmp(g_vd.dtcCodes[i], s_baselineDtc[j]) == 0) { found = true; break; }
        if (!found) s_dtcLatched = true;
      }
      // 原有码消失: 更新基线为当前集合 (移除, 不告警)。
      for (int i = 0; i < g_vd.dtcCount && i < 6; i++) {
        strncpy(s_baselineDtc[i], g_vd.dtcCodes[i], sizeof s_baselineDtc[i] - 1);
        s_baselineDtc[i][sizeof s_baselineDtc[i] - 1] = 0;
      }
      s_baselineN = g_vd.dtcCount < 6 ? g_vd.dtcCount : 6;
    }
    if (g_vd.dtcReadOk && g_vd.dtcCount == 0) s_dtcLatched = false;
  }
  // 读取失败 (!dtcReadOk 且非不完整): 不更新基线、不清除锁存。
  // fix3 MIL 门控: 新码锁存只在 MIL 位=1 时才弹横幅 (MIL 位 0 不报)。
  if (s_dtcLatched && cond == 0 && obdMilOn()) cond = 3;
  if (cond == 0) {
    // fix22: 手动横幅 (清码确认/结果) 保持期内不清, 到期才消
    if (s_alertManualUntil != 0 && (int32_t)(now - s_alertManualUntil) < 0) return;
    s_alertManualUntil = 0;
    if (s_alertActive) { s_alertActive = false; s_alertCond = 0; }  // 阶段 6: 消失由 uiDrawBanners 检测并请求恢复
    return;
  }
  // A8: 同 uiShowAlert, 只有确认标志有效时才做有符号差值判断; 过期后清标志。
  if (s_alertAckActive) {
    if ((int32_t)(now - s_alertAckUntil) < 0) return;  // P2-23: 有符号差值
    s_alertAckActive = false;
  }
  const char* txt = cond == 1 ? "水温过高 · 请靠边检查"
                  : cond == 2 ? "电压过低 · 检查电瓶"
                  : g_vd.dtcIncomplete ? "故障码读取不完整" : "新增故障码";
  // 文案也纳入变化检测: cond 同为 3 时, "新增故障码" 与 "故障码读取不完整" 翻转也要重弹。
  if (!s_alertActive || s_alertCond != cond || strcmp(txt, s_alertTxt) != 0) {
    s_alertCond = cond;
    s_alertFromCheck = true;
    uiShowAlert(txt, cond == 1 ? TFT_RED : C_AMBER);
    s_alertFromCheck = false;
    s_alertManualUntil = 0;  // 真告警覆盖手动横幅
  }
}

// CAN-8: 进出监听时清理 DTC 显示状态 (旧码不得在监听/复位后继续亮灯)。
// 由 uiTask 在模式翻转时调用; obd.cpp 的 canListenEnd 只清 PID 有效性, 不清 DTC 字段。
// 只清显示用的 dtcCount/dtcReadOk/dtcIncomplete; dtcReadMs 保留 (最后一次读取时刻证据)。
// checkAlerts 的基线分支要求 dtcReadOk 才更新, 故清后不会误触发"0 码清锁存";
// 出监听后 obdReadDtc 下次成功读取会重新填回。
void uiClearDtcDisplay() {
  g_vd.dtcCount = 0;
  g_vd.dtcReadOk = false;
  g_vd.dtcIncomplete = false;
  g_vd.dtcNegNrc = 0;  // U-26(c): 进出监听清 DTC 显示时, 否定证据同步清掉
}

// DTC-N10 (V-A.4 方案①, GPT 裁定): 只复位告警基线已建立标志, 下一次完整有效 DTC 读取
// 重新建立基线, 不当作新增故障码。不清当前 DTC、不清告警锁存 s_dtcLatched、
// 不改 DTC 读取状态 (dtcReadOk/dtcIncomplete/dtcCount/dtcReadMs 全不动);
// s_baselineDtc/s_baselineN 内容不清除——下次建基线分支会按 dtcCount 重写
// 并重设 s_baselineN, 旧内容不会被比较 (比较循环以 s_baselineN 为界)。
// 调用点: obd.cpp canListenEnd() / obdProbeSetBaud() / obdTask() 内联自动换波特率
// (见 ui.h 声明 + obd.cpp 前向声明)。
void uiResetDtcBaseline() {
  s_baselineInit = false;
}

// fix21 滴滴横幅 (用户: 滴滴报警时横幅显示原因 1-3 秒): 种类/优先级与
// audio 状态机同源 (audioAlarmKind: 转速 > 安全 > 暖车), 不在 ui 侧另判
// 条件。持续报警每帧刷新同一矩形 (文案/数值随实测更新, 不闪烁); 报警
// 解除后保持 2 秒再消失 (安全 2 声组约 0.6 秒 + 保持 2 秒, 总显约 2.6
// 秒), 消失走下方阶段 6 恢复机制 (kind 变化请求恢复旧矩形, 无残影)。
// 顶部横幅区 y4 h16 与现有横幅同位, 优先于告警/暖车/暖车完成横幅 (同
// 时只画一条, 不另造覆盖层); 结束页期间 uiTask 不调 uiDrawBanners,
// 抑制保留, 保持计时照常过期。换页 1 声无横幅 (不在 AudioAlarmKind 内)。
static AudioAlarmKind s_beepHoldKind = AUDIO_ALARM_NONE;
static char s_beepHoldTxt[48] = "";
static uint16_t s_beepHoldColor = 0;
static uint32_t s_beepHoldUntil = 0;
static bool beepBannerActive() {
  uint32_t now = millis();
  AudioAlarmKind ak = audioAlarmKind();
  if (ak != AUDIO_ALARM_NONE) {
    const char* txt = ak == AUDIO_ALARM_WARM ? "暖车提醒：转速过高"
                    : ak == AUDIO_ALARM_RPM  ? "转速过高"
                    : audioSafetyBannerTxt();
    if (!txt || !txt[0]) txt = "安全报警";
    strncpy(s_beepHoldTxt, txt, sizeof s_beepHoldTxt - 1);
    s_beepHoldTxt[sizeof s_beepHoldTxt - 1] = 0;
    s_beepHoldColor = (ak == AUDIO_ALARM_WARM) ? C_AMBER : TFT_RED;
    s_beepHoldKind = ak;
    s_beepHoldUntil = now + 2000;  // 持续报警每帧续期; 解除后保持 2 秒
    return true;
  }
  if (s_beepHoldKind != AUDIO_ALARM_NONE &&
      (int32_t)(now - s_beepHoldUntil) < 0)
    return true;  // 解除后保持期内继续显示最后文案
  s_beepHoldKind = AUDIO_ALARM_NONE;
  return false;
}
static void drawBeepBanner() {
  int w = cjkStrWidth(s_beepHoldTxt, FONT_CJK_9) + 16;
  int x = (320 - w) / 2;
  if (g_page == PAGE_VB_ARC2 && x + w > 220) x = 220 - w;  // fix15 同暖车横幅左移
  tft.fillRoundRect(x, 4, w, 16, 8, s_beepHoldColor);
  drawCjkSpr(x + 8, 7, s_beepHoldTxt, FONT_CJK_9, TFT_BLACK);
  s_bannerX = x; s_bannerW = w;  // 阶段 6: 记录屏上横幅矩形
}

void uiDrawBanners() {
  static bool s_wasWarm = false;
  static uint32_t s_warmDoneAt = 0;
  static uint8_t s_lastKind = 255;
  // fix31: 暖车横幅跟 warmActive (2分钟或60℃任一成功即结束)
  bool warmNow = g_mode == MODE_NORMAL && !g_selfTest &&
      g_vd.warmActive && g_vd.rpm > 100;
  if (!warmNow && s_wasWarm && g_vd.rpm > 100)
    s_warmDoneAt = millis();
  s_wasWarm = warmNow;
  bool warmDone = (s_warmDoneAt != 0 && millis() - s_warmDoneAt < 3000 &&
      g_mode == MODE_NORMAL && !g_selfTest);
  // V-A 2026-12-05: 暖车时若驾驶状态图标亮起 (转向灯/大灯), 优先显示图标,
  // 不画暖车横幅 (横幅与图标同在顶栏中部且后画, 会盖住转向灯, 修复 3 将白做)。
  // 仅亮起时让位; 0x453 听到但灯全灭 (暗色图标) 时横幅照常显示。
  // V-A 补丁 2026-12-05: “暖车完成”横幅 (kind 4, 3 秒) 同样让位, 否则这 3 秒内
  // 打转向灯会被盖住。
  bool driveIconLit = canbusHeard(0x453) &&
      (g_bc.blinkerL || g_bc.blinkerR || g_bc.headlight);
  uint8_t kind = 0;
  // fix31: 后台对话反馈横幅 (当前页保持, 不切小智页)
  int wf = gaugeWakeFeedbackState();
  if (wf != 0 && g_page != PAGE_XIAOZHI) kind = 6;
  else if (beepBannerActive()) kind = 5;  // fix21: 滴滴横幅优先于告警/暖车横幅
  else if (s_alertActive) kind = 2;
  else if (warmNow && !driveIconLit) kind = 3;
  else if (warmDone && !driveIconLit) kind = 4;
  // 阶段 6: 旧横幅矩形 (屏上实际横幅, 上次画完记录)。横幅消失/换种/变窄时请求恢复它,
  // 下一帧页面分支消费 (恢复后新横幅在 uiDrawBanners 重画); 1 帧延迟与药丸过期现有行为一致。
  int oldBX = s_bannerX, oldBW = s_bannerW;
  bool kindChanged = (kind != s_lastKind);
  s_lastKind = kind;
  if (kind == 6) {
    const char* txt = wf == 1 ? "我在听"
                    : wf == 2 ? "思考中" : "没听清";
    uint16_t col = wf == 1 ? C_GREEN
                 : wf == 2 ? C_AMBER : TFT_RED;
    int w = cjkStrWidth(txt, FONT_CJK_9) + 16;
    int x = (320 - w) / 2;
    if (g_page == PAGE_VB_ARC2 && x + w > 220) x = 220 - w;
    tft.fillRoundRect(x, 4, w, 16, 8, col);
    drawCjkSpr(x + 8, 7, txt, FONT_CJK_9, TFT_BLACK);
    s_bannerX = x; s_bannerW = w;
  }
  else if (kind == 5) drawBeepBanner();  // fix21
  else if (kind == 2) drawAlertBanner();
  else if (kind == 3) drawWarmBanner();
  else if (kind == 4) {
    const char* txt = "暖车完成";
    int w = cjkStrWidth(txt, FONT_CJK_9) + 16;
    int x = (320 - w) / 2;
    tft.fillRoundRect(x, 4, w, 16, 8, C_GREEN);
    drawCjkSpr(x + 8, 7, txt, FONT_CJK_9, TFT_BLACK);
    s_bannerX = x; s_bannerW = w;  // 阶段 6: 记录屏上横幅矩形
  }
  if (kind == 0) { s_bannerX = 0; s_bannerW = 0; }
  // 恢复触发: 横幅消失/换种 (旧矩形须恢复) 或同种变窄 (新矩形盖不住旧矩形, 旧边缘残留)
  if (oldBW > 0 && (kindChanged ||
      (kind != 0 && (s_bannerX > oldBX || s_bannerX + s_bannerW < oldBX + oldBW))))
    requestRestoreBanner(oldBX, oldBW);
}

// 页码指示药丸 (切页后 2 秒, 底部居中)
// fix10：共 12 页（10 张仪表页 + 小智页 + 诊断页），药丸显示 N/12。
static void drawPagePill() {
  char buf[10];
  snprintf(buf, sizeof buf, "%d/%d", g_page + 1, PAGE_COUNT);  // 页数走 PAGE_COUNT (12 页)
  tft.setTextFont(2);
  tft.setTextColor(TFT_WHITE, TFT_WHITE);  // 透明底: 药丸灰底上不留黑框
  int w = tft.textWidth(buf) + 18;
  int x = (320 - w) / 2;
  // fix4: Arc2 页底栏标签在 y228, 药丸放底部 y221 会压住中间格标签;
  // Arc2 时改放顶部中央 y=4 (高 16, 底缘 y20, 弧带顶缘 y20-22, 不重叠)。
  // 其余页仍放底部 y221。擦除用 s_pillY (随页走), 顶部区是纯背景、可直接填底色。
  int y = (g_page == PAGE_VB_ARC2) ? 4 : 221;
  s_pillX = x; s_pillW = w; s_pillY = y; s_pillH = 16;  // 阶段 6: 记录屏上药丸矩形
  tft.fillRoundRect(x, y, w, 16, 8, rgb565(40, 44, 52));
  tft.drawRoundRect(x, y, w, 16, 8, rgb565(90, 96, 106));
  tft.setTextDatum(MC_DATUM);
  tft.drawString(buf, x + w / 2, y + 8);
  tft.setTextDatum(TL_DATUM);
}

// 7-B: Sprite 创建 + 内存日志。失败则 s_spriteOk=false, 过渡全部回退直画。
// DSP-3: 棋盘+渐变自检图 (开机推屏停 3 秒的自检函数) 已下线删除;
// Sprite 创建与内存日志保留 (sprEnterListen/sprExitKing 仍用)。
static void sprInit() {
  Serial.printf("[SPR7] boot psramFound=%d freePsram=%u largestSPIRAM=%u freeHeap=%u\n",
    (int)psramFound(), (unsigned)ESP.getFreePsram(),
    (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM),
    (unsigned)ESP.getFreeHeap());
  spr.setColorDepth(16);  // 7-B: 明确 320x240 16bpp RGB565, 不降 8bpp
  void* p = spr.createSprite(320, 240);
  if (!p) {
    Serial.println("[SPR7] createSprite FAILED, sprite transitions disabled");
    s_spriteOk = false;
    return;
  }
  s_spriteOk = true;
  Serial.printf("[SPR7] sprite OK 320x240 16bpp bytes=%u freePsram=%u largestSPIRAM=%u freeHeap=%u\n",
    320u * 240u * 2, (unsigned)ESP.getFreePsram(),
    (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM),
    (unsigned)ESP.getFreeHeap());
  // DSP-3: 不再调已删除的自检图函数 (开机不再推 3 秒棋盘图、不阻塞 setup)。
}

void uiBegin(bool dark) {
  tft.init();
  tft.invertDisplay(true);  // ES3N28P 面板反色: 上电默认显示即反色, 需开反色翻回正常 (黑底/红区)
  tft.setRotation(1);
  // 直画模式 (02:10): 不用 sprite, 直接画到屏上, 根治 sprite 右半残影/重叠
  tft.setTextColor(TFT_WHITE, TFT_BLACK);  // 双参: 显式定背景为黑 (与默认一致), 消除最后一个单参调用
  // 背光 IO45 接管 PWM (本版 Arduino core 是旧 LEDC API: 通道 0)
  // TFT_eSPI 初始化后会拉高背光, 这里再接管
  // P1-01 dark (定时唤醒静默核查): 背光保持 0 且面板随即睡眠,
  // 全程不亮屏; 睡前 IO45 的 GPIO hold 在静默退出前不释放,
  // init 期间背光脚亦被 hold 在低, 无闪屏。正常开机照旧全亮。
  ledcSetup(0, 1000, 8);
  ledcAttachPin(BL_PIN, 0);
  ledcWrite(0, dark ? 0 : 255);
  s_curBrightness = dark ? 0 : 255;
  s_targetBrightness = dark ? 0 : 255;
  if (dark) tft.panelSleep(true);
  sprInit();  // Stage 7-B: Sprite 创建 (DSP-3: 棋盘自检图已下线, 开机不再推 3 秒自检图)
  s_pageChangeMs = millis();  // P2-25: 初值 0 会让开机首帧误判"刚切页"、无端画 2 秒药丸
  s_carForce = true;  // 7-B v3: 启动后 GT7 页首帧全量重画。
  // 根因: 开机页从 NVS 直接恢复 (main.cpp), 不走 uiSetPage, s_carForce 初值 false,
  // GT7 首帧 force=false 只画增量值、不清屏; King/Moto 重建全屏覆盖, 不受影响;
  // 切页时 uiSetPage 已置 s_carForce, 此行只补开机首帧。
  s_uiReady = true;
}

void uiSetPage(uint8_t p) {
  if (p >= PAGE_COUNT) p = 0;
  if (p == g_page) return;
  g_page = p;
  // 阶段 1/3: 切到 King/Moto 不再 fillScreen(BLACK); 由下帧 drawKingStatic/drawMotoStatic 全屏覆盖
  // (渐变/平底色+点阵, 等效清屏, 无黑闪); GT7 仍保留 fillScreen (行为不动)
  if (p == PAGE_KING || p == PAGE_KING_CYBER) s_kmRebuild = true;
  else if (p == PAGE_MOTO) s_motoRebuild = true;
  else if (p == PAGE_XIAOZHI) {
    xiaozhiPageInvalidate();  // 二期：小智页下一帧全量重画
    netfetchKick();           // fix21: 首次进页立即拉家里数据, 不等 60 秒周期
  }
  // DSP-2: 告别期间不 fillScreen 擦屏 (告别只画一次, 擦掉后黑屏到告别结束)。
  // 只记页码与重建标志, 告别结束由 farewellEnded / s_carForce 统一重建 (见 uiTask)。
  else if (!s_farewell) tft.fillScreen(TFT_BLACK);  // 切页先清屏: 避免旧页残影与新页叠在一起卡住
  s_dipUntil = millis() + 150;  // 换页 150ms 背光 dip (淡入淡出近似)
  s_pageChangeMs = millis();  // 页码指示 2 秒计时
  s_pillShown = false;
  pdValReset();       // 值缓存清零 (新页重新画)
  s_carForce = true;  // GT7/CarCYD 静态帧强制重画
  uiForceRedraw();  // 立即重画, 不等 33ms 帧限
}

void uiNextPage() {
  // 短按全循环 (0 King → 1 Moto → 2 弧形 → 3 弧形新页 → 4 转速页 →
  // 5 健康 → 6 GPS → 7 GT3 → 8 Retro → 9 简表 → 10 小智 → 11 诊断 → 回 0,
  // 以 PAGE_COUNT 为准; fix10 共 12 页);
  // 小智页进短按循环, 诊断页进入方式不变 (仍在循环内)。
  uint8_t next = g_page + 1;
  if (next >= PAGE_COUNT) next = PAGE_KING;
  uiSetPage(next);
}

// ---------------- 小智页进出（二期） ----------------
// 进入小智页时记下当前仪表页，退出时回到它；2026-12-08 起短按不再退出小智页
// （短按在 0..10 全循环，小智页上短按切到下一页；退出只走 20 秒空闲回落）。
static uint8_t s_prevGaugePage = PAGE_KING;

void uiEnterXiaozhiPage() {
  if (g_page != PAGE_XIAOZHI) s_prevGaugePage = g_page;
  uiSetPage(PAGE_XIAOZHI);
}

void uiExitXiaozhiPage() {
  // F3: 先恢复进入小智页前的仪表页, 再持久化回落页 (下次启动恢复到该页,
  // 不再落回小智页前未保存的旧页)。唯一退出路径: gauge_bridge.cc
  // CheckIdleReturn 20s 空闲回落 (2026-12-08 起短按不再退出小智页)。
  // 在仪表任务 (gaugeTask) 内调, 与既有 storeSavePage
  // 调用方 (main.cpp/input.cpp) 同任务上下文, NVS 访问上下文一致。
  // 不加重复退出守卫: 调用方以 g_page==PAGE_XIAOZHI 为前置条件,
  // 退出后 g_page 已变, 再次进入本函数的前提已不存在, 无重复写入证据。
  uiSetPage(s_prevGaugePage);
  storeSavePage(s_prevGaugePage);
}

bool uiIsXiaozhiPage() { return g_page == PAGE_XIAOZHI; }

// ---------------- 阶段 6: 覆盖层局部恢复 (King/Moto) ----------------
// 恢复顺序 = 原页面图层顺序: 先恢复背景矩形, 再 force=true 重画相交的动态元素 (最新值)。
// 横幅矩形 y=4..20; 药丸矩形 y=221..237。GT7 页不走这里 (消费时置 s_carForce, 见 uiTask)。
static void restoreKingBanner() {
  restoreKingBackgroundRect(s_restoreBannerX, 4, s_restoreBannerW, 16);
  if (g_selfTest) {
    restoreKingGreetingRow();  // 自检问候行占 (0,4,320,20), 含背景恢复
    updateKingTopBar(true);    // 问候行恢复擦掉左右顶栏值, 强制补画
  } else updateKingTopBar(true);  // GPS 时间 / 车内温度 / 状态图标组 (force 绕过缓存)
}
static void restoreKingPill() {
  // 药丸矩形内只有黑圈下缘 + 背景, 无动态元素: 逐像素静态恢复 (含当前扫弧态)
  for (int y = 221; y < 237; y++)
    for (int x = s_restorePillX; x < s_restorePillX + s_restorePillW; x++)
      g_draw->drawPixel(x, y, kingDialPixelColor(x, y, s_kingCache.sweepEnd, s_kingCache.sweepColor));
  // 阶段 6 修正 (T13 发现, v1.1 分析遗漏): 药丸矩形 (y221..237) 完全落在底部黑梯形遮罩
  // (drawKingTrapezoid, y209..245, 最上层) 内; kingDialPixelColor 不含梯形, 只画它会留下背景/
  // 表盘色而非黑梯形。补画梯形 (固定黑, 幂等, 只覆盖梯形区, 不碰其他像素)。
  drawKingTrapezoid();
}
static void restoreMotoBanner() {
  restoreMotoBackgroundRect(s_restoreBannerX, 4, s_restoreBannerW, 16);
  updateMotoTopBar(true);   // 车内温度 / GPS 时间 / 状态图标组
  updateMotoSpeed(true);    // 大车速 (60,16,88,48): 横幅可能盖住其顶部 4 行
}
static void restoreMotoPill() {
  restoreMotoBackgroundRect(s_restorePillX, 221, s_restorePillW, 16);
  updateMotoRuntime(true);  // 运行时间值 (75,216,72,12): 唯一与药丸相交的动态元素
}

void uiForceRedraw() { s_lastDrawMs = 0; s_uiDirty = true; s_carForce = true; }

void uiSetSelfTest(bool on) {
  // P1-37: 演示值已改写影子变量 s_demo, 不再写 g_vd, 故取消旧的快照/恢复。
  // 旧逻辑 (审查 P1-2) 在结束时用 g_vd = s_vdSnapshot 恢复, 会把自检 6 秒内
  // 收到的真实 OBD 更新一并抹掉 (无条件清空真实统计); 现在 g_vd 自始至终
  // 是真实值, 结束时什么都不用恢复。
  if (on && !g_selfTest) {
    g_selfTest = true;
    g_selfTestStart = millis();
    // A7: 进入自检前清空 demo 历史缓冲, 本次自检动画从空缓冲起采。
    s_demoHistN = 0; s_demoHistSeq = 0; s_demoTelN = 0;
  } else if (!on && g_selfTest) {
    g_selfTest = false;
    // A7: 退出自检时清空 demo 历史缓冲, 演示采样不留给下次自检;
    // 正式历史数组本就未被自检触碰, 显示缓存由 uiTask 的自检变化分支
    // (resetKingCache/resetMotoCache + 动态全量 / uiForceRedraw 重建) 刷新。
    s_demoHistN = 0; s_demoHistSeq = 0; s_demoTelN = 0;
  }
}

bool uiSelfTestActive() { return g_selfTest; }

void uiShowFarewell() {
  s_farewell = true;
  // P1-19: 再次熄火进告别时重置已画标志, 否则 s_farewellDrawn 仍为真、告别屏不再画。
  s_farewellDrawn = false;
  s_farewellUntil = millis() + 8000;  // fix21: 5 秒易错过, 改 8 秒
}

// P1-21 (ui.cpp 侧): 供 main.cpp 在告别 8 秒内重启时调用, 取消告别覆盖层。
// 只清标志位, 不画屏 (下一帧页面分支重建底层)。
// R2: 取消时若告别正在显示, 置 s_carForce 请求 GT7 静态帧强制重建。King/Moto
// 分支有 farewellEnded 重建 (s_lastFarewellK/M), GT7 分支没有, 且告别结束时
// 的 s_carForce 只在到期分支置位 (uiTask 告别块), 取消路径此前漏了 ——
// GT7 页上熄火中启动会残留告别画面。King/Moto 不走 drawPage, 置位无害。
void uiCancelFarewell(void) {
  if (s_farewell) s_carForce = true;  // R2: GT7 页取消告别后强制重建静态框
  s_farewell = false;
  s_farewellDrawn = false;
}

bool uiFarewellActive() { return s_farewell; }

void uiSetBrightness(uint8_t v) { s_targetBrightness = v; }

// fix23 深度休眠睡前立即关背光 (渐变每帧 -4 太慢, 睡前须确定熄灭)。
void uiBacklightOffNow() {
  s_targetBrightness = 0;
  s_curBrightness = 0;
  ledcWrite(0, 0);
}

// P1-01: LCD 控制器睡眠 (DISPOFF+SLPIN)。背光关后控制器本身
// 仍耗 mA 级, 睡前/静默核查一并关; 帧缓冲内容保留。
void uiPanelSleepNow() { tft.panelSleep(true); }

// P1-01: 静默退出正常开机时唤醒面板并整屏重推; 背光目标由
// main 按昼夜设定后 uiTask 渐变拉起 (不跳变闪屏)。
void uiPanelWakeNow() {
  tft.panelSleep(false);
  uiForceRedraw();
}

// 7-B: 监听进入离屏过渡: 监听页画进 Sprite -> 一次推送 -> 切回直画。
// 监听期间 500ms 刷新保持原直画 (行为不动)。日志含进入时转速/车速, 供动态数据验证对照。
static void sprEnterListen() {
  uint32_t t0 = micros();
  g_draw = (TFT_eSPI*)&spr;
  drawListen();
  uint32_t tDraw = micros() - t0;
  t0 = micros();
  spr.pushSprite(0, 0);
  uint32_t tPush = micros() - t0;
  g_draw = &tft;
  logSprMem("enter-listen");
  Serial.printf("[SPR7] enter listen draw=%luus push=%luus total=%luus rpm=%.0f speed=%.0f\n",
    (unsigned long)tDraw, (unsigned long)tPush, (unsigned long)(tDraw + tPush),
    s_disp.rpm, s_disp.speed);
}

// 7-B: King 监听返回离屏重建: 与直画重建完全相同的调用顺序, 只改绘图目标;
// 全部读实时数据 (g_vd/g_bc), 无陈旧问题。分段计时供 7-B 验收。
static void sprExitKing() {
  uint32_t t0 = micros();
  g_draw = (TFT_eSPI*)&spr;
  drawKingStaticBg();
  uint32_t tBg = micros() - t0; t0 = micros();
  drawKingDialStatic();
  uint32_t tDial = micros() - t0; t0 = micros();
  resetKingCache();
  updateKingDynamicNoGauge(true);
  uint32_t tDyn = micros() - t0; t0 = micros();
  updateKingGauge(true);
  s_kingCache.valid = true;
  uint32_t tGauge = micros() - t0; t0 = micros();
  spr.pushSprite(0, 0);
  uint32_t tPush = micros() - t0;
  g_draw = &tft;
  logSprMem("exit-king");
  Serial.printf("[SPR7] exit king bg=%luus dial=%luus dyn=%luus gauge=%luus draw=%luus push=%luus total=%luus rpm=%.0f speed=%.0f\n",
    (unsigned long)tBg, (unsigned long)tDial, (unsigned long)tDyn, (unsigned long)tGauge,
    (unsigned long)(tBg + tDial + tDyn + tGauge), (unsigned long)tPush,
    (unsigned long)(tBg + tDial + tDyn + tGauge + tPush),
    s_disp.rpm, s_disp.speed);
}

void uiTask() {
  static bool s_wasListen = false;  // 7-B: 上一完整帧是否在监听模式 (用于判断"进入监听"首帧)
  if (!s_uiReady) return;
  applySelfTestDemo();
  if (g_selfTest && millis() - g_selfTestStart > 6000) {
    uiSetSelfTest(false);  // 审查 P1-2: 走统一出口, 恢复自检前快照
    uiForceRedraw();
  }
  updateDisp();
  checkAlerts();
  uint32_t now = millis();
  if (now - s_lastDrawMs < 33) return;  // 30fps 目标
  s_lastDrawMs = now;
  uint32_t tDraw0 = micros();  // PERF: 绘制段计时起点
  // 背光 (换页 dip 期间降到 40%); 审查 P2-13: 每帧向目标步进 ±4, 渐变过渡不跳变
  uint8_t target = s_targetBrightness;
  if ((int32_t)(now - s_dipUntil) < 0) target = target * 2 / 5;  // P2-23: 有符号差值
  uint8_t next = s_curBrightness;
  if (target > s_curBrightness) {
    uint16_t v = (uint16_t)s_curBrightness + 4;
    next = v > target ? target : (uint8_t)v;
  } else if (target < s_curBrightness) {
    int16_t v = (int16_t)s_curBrightness - 4;
    next = v < (int16_t)target ? target : (uint8_t)v;
  }
  if (next != s_curBrightness) {
    s_curBrightness = next;
    ledcWrite(0, s_curBrightness);
  }

  bool isGt7 = g_page >= PAGE_GT3 && g_page <= PAGE_RETRO;
  bool isVb = g_page >= PAGE_VB_ARC && g_page <= PAGE_VB_GPS;
  if (g_selfTest && gaugeHasWallpaper()) {
    // 二期：自检期间有壁纸，显示壁纸 + 自检进度条（跳过正常页面绘制）
    drawSelfTestWallpaper();
  } else if (g_mode == MODE_CAN_LISTEN) {
    // 监听页全屏重画, 500ms 一刷 (帧数/速率更新)
    // 置位: 监听页已覆盖全屏, 回正常模式后当前页重建一次 (King/Moto 分支消费该标志, GT7 分支置 s_carForce)。
    s_listenShown = true;
    // 阶段 6: 监听返回必整页重建/全量重画, 监听期间的待处理恢复作废
    s_restoreBanner = false; s_restorePill = false;
    static uint32_t s_lastListenMs = 0;
    static uint8_t s_lastListenMode = 255;
    // 7-B: 进入监听的首帧走离屏过渡 (s_lastListenMode 在退出后仍是 LISTEN,
    // 重进时不算模式变化, 故用 s_wasListen 另行判断进入)。
    bool enteringListen = !s_wasListen;
    // CAN-8 + P2-24: 进入监听时清理 DTC 显示状态 (旧码不得继续亮灯) 与原始帧环
    // (旧帧是上次监听的, 不得冒充本次监听收到的帧)。uiClearDtcDisplay 定义在 D 段。
    if (enteringListen) { uiClearDtcDisplay(); uiClearRawFrames(); }
    if (s_uiDirty || enteringListen || g_mode != s_lastListenMode || now - s_lastListenMs >= 500) {
      s_uiDirty = false;
      s_lastListenMode = g_mode;
      s_lastListenMs = now;
      // P1-20: 告别期间跳过监听绘制 (与 GT7 分支同策略: 告别层只画一次,
      // 监听全屏重画会盖掉它); 只跳过绘制, 计时/模式记录照常, 告别结束后再画。
      if (!s_farewell) {
        if (enteringListen && s_spriteOk) sprEnterListen();
        else drawListen();
      }
    }
  } else if (isGt7) {
    // GT7 主题 / CarCYD 页: 每帧调渲染, 内部值缓存, 不清屏
    // 阶段 6: GT7 页不做矩形恢复 (非 force 帧不重画静态框); 覆盖层消失/监听返回 → s_carForce 全量重画
    // 告别期间跳过渲染 (与 King/Moto 同策略): 否则 GT7 每帧重画会盖掉只画一次的告别层;
    // 告别结束时已置 s_carForce, 全量重画。
    if (s_farewell) {
      s_restoreBanner = false; s_restorePill = false;
      s_listenShown = false;
    } else {
      if (s_restoreBanner || s_restorePill) {
        s_restoreBanner = false; s_restorePill = false;
        s_carForce = true;
      }
      if (s_listenShown) {  // 监听返回 (实施中发现, 与已批准的 GT7 告别修复同类): 监听页全屏覆盖过, 须重建静态框
        s_listenShown = false;
        s_carForce = true;
      }
      drawPage(g_page);
    }
  } else if (isVb) {
    // V-B 四页: 每帧调渲染, 内部 pdVal 值缓存 + 手动缓存, 不清屏、不全页重画
    // (与 GT7 分支同策略: 覆盖层消失/监听返回 -> s_carForce 全量重画;
    // 告别期间跳过渲染, 告别结束时 s_carForce 全量重画)。
    if (s_farewell) {
      s_restoreBanner = false; s_restorePill = false;
      s_listenShown = false;
    } else {
      if (s_restoreBanner || s_restorePill) {
        s_restoreBanner = false; s_restorePill = false;
        s_carForce = true;
      }
      if (s_listenShown) {  // 监听页全屏覆盖过, 须重建静态帧
        s_listenShown = false;
        s_carForce = true;
      }
      drawPage(g_page);
    }
  } else if (g_page == PAGE_KING || g_page == PAGE_KING_CYBER) {
    // 公路之王 (含 King 变体页, 同画法只换面孔集): 静态/动态局部重绘 (阶段 1); 机车风见下面 PAGE_MOTO 分支 (阶段 3)
    // 重建触发: 切页(s_kmRebuild)/首次进页(cache 无效)/自检开始或结束/告别结束/uiForceRedraw/监听返回(listenReturn)
    // (阶段 6: 覆盖层消失不再走 uiForceRedraw, 改走待处理恢复请求, 见 restoreKingBanner/restoreKingPill)
    static bool s_lastSelfTestK = false;
    static bool s_lastFarewellK = false;
    bool selfTestChanged = (g_selfTest != s_lastSelfTestK);
    bool farewellEnded = (!s_farewell && s_lastFarewellK);
    // 阶段 6: 监听返回 (与 Moto 同机制, 共享 s_listenShown; 本帧消费; 告别期间由 farewellEnded 兜底)
    bool listenReturn = s_listenShown;
    s_listenShown = false;
    bool rebuild = s_kmRebuild || !s_kingCache.valid ||
                   selfTestChanged || farewellEnded || s_uiDirty || listenReturn;
    s_lastSelfTestK = g_selfTest;
    s_lastFarewellK = s_farewell;
    bool didFullRebuild = false, didTopRefresh = false;  // 阶段 6: 恢复跳过判断
    if (s_farewell) {
      // 告别层显示期间跳过底层动态更新 (补5 6.5); 退出时由 s_lastFarewellK 变化触发重建
      s_kmRebuild = false;
      s_uiDirty = false;
      s_restoreBanner = false; s_restorePill = false;  // 告别全屏覆盖, 结束时 farewellEnded 重建
    } else if (selfTestChanged && s_kingCache.valid && !s_kmRebuild && !farewellEnded && !listenReturn) {
      // 自检状态变化且静态层有效: 只局部恢复问候语行 + 动态全量, 不重建静态表盘
      // (静态层除问候语外不变; 整块重建约 300ms, 期间人物不在屏上, 2026-12-03 实屏验收;
      // GPT 批准的局部恢复方案。uiForceRedraw 仍保留调用, 其 s_uiDirty 在此分支消费,
      // 刷新生命周期不变; 首次进页 cache 无效时仍走下面整块重建)。
      s_kmRebuild = false;
      s_uiDirty = false;
      restoreKingGreetingRow();
      resetKingCache();
      updateKingDynamic(true);
      didTopRefresh = true;  // 问候行 (0,4,320,20) + 顶栏已全量刷新, 横幅恢复可跳过
    } else if (rebuild) {
      s_kmRebuild = false;
      s_uiDirty = false;
      // 7-B: 监听返回且 Sprite 可用时走离屏重建 + 一次推送 (King 原型);
      // 其余重建 (切页/自检/告别) 保持原直画路径。
      if (listenReturn && s_spriteOk) sprExitKing();
      else {
        drawKingStatic();
        resetKingCache();
        updateKingDynamic(true);
      }
      didFullRebuild = true;  // 全屏已重画, 横幅/药丸恢复可跳过
    } else {
      updateKingDynamic(false);
    }
    // 阶段 6: 覆盖层局部恢复。重建/自检路径已刷新的区域跳过; 药丸矩形不在自检刷新内, 仍须恢复
    if (!s_farewell) {
      if (s_restoreBanner && !didFullRebuild && !didTopRefresh) restoreKingBanner();
      if (s_restorePill && !didFullRebuild) restoreKingPill();
      s_restoreBanner = false; s_restorePill = false;
    }
  } else if (g_page == PAGE_MOTO) {
    // 机车风: 静态/动态局部重绘 (阶段 3, 曲线区阶段 4 独立刷新); 转速表区域重画, 曲线区按新采样触发刷新
    // 重建触发: 切页(s_motoRebuild)/首次进页(cache 无效)/自检开始或结束/告别结束/uiForceRedraw/监听返回(listenReturn)
    // (阶段 6: 覆盖层消失不再走 uiForceRedraw, 改走待处理恢复请求, 见 restoreMotoBanner/restoreMotoPill)
    static bool s_lastSelfTestM = false;
    static bool s_lastFarewellM = false;
    bool selfTestChanged = (g_selfTest != s_lastSelfTestM);
    bool farewellEnded = (!s_farewell && s_lastFarewellM);
    // 监听返回: 监听页全屏覆盖过屏幕, 回正常模式后须整页重建。旧版 g_mode!=s_lastMode 触发从未起作用:
    // Moto 分支在监听模式下不执行 (监听分支在 if 链最前), s_lastMode 恒为 MODE_NORMAL, 往返后条件恒为假;
    // 且 canListenBegin/End 与串口 CANLISTEN/CANNORMAL 处理均不调 uiForceRedraw、不清缓存。
    // 本标志由监听分支置位、本帧消费; 告别显示期间跳过重建时由 farewellEnded 兜底 (告别结束必重建)。
    bool listenReturn = s_listenShown;
    s_listenShown = false;
    bool rebuild = s_motoRebuild || !s_motoCache.valid ||
                   selfTestChanged || farewellEnded || s_uiDirty || listenReturn;
    s_lastSelfTestM = g_selfTest;
    s_lastFarewellM = s_farewell;
    bool didFullRebuild = false;  // 阶段 6: 恢复跳过判断
    if (s_farewell) {
      // 告别层显示期间跳过底层动态更新 (与 King 分支同策略); 退出时由 s_lastFarewellM 变化触发重建
      s_motoRebuild = false;
      s_uiDirty = false;
      s_restoreBanner = false; s_restorePill = false;  // 告别全屏覆盖, 结束时 farewellEnded 重建
    } else if (rebuild) {
      s_motoRebuild = false;
      s_uiDirty = false;
      drawMotoStatic();
      resetMotoCache();
      updateMotoDynamic(true);
      didFullRebuild = true;  // 全屏已重画, 横幅/药丸恢复可跳过
    } else {
      updateMotoDynamic(false);
    }
    // 阶段 6: 覆盖层局部恢复 (整页重建后跳过)
    if (!s_farewell) {
      if (s_restoreBanner && !didFullRebuild) restoreMotoBanner();
      if (s_restorePill && !didFullRebuild) restoreMotoPill();
      s_restoreBanner = false; s_restorePill = false;
    }
  } else if (g_page == PAGE_XIAOZHI) {
    // 二期小智页：每帧重画（猫图 + 对话气泡 + 状态行 + 字幕条），内部值缓存
    drawXiaozhiPage();
  } else if (g_page == PAGE_DIAG) {
    // V-B N-1 (方案 A 脏行重画): 诊断页 500ms 一刷, 例行 tick 只重画变了的行;
    // 告别期间跳过绘制 (与 GT7 分支同策略: 告别层只画一次),
    // 告别结束由下一刷恢复 (diagInvalidate 在告别结束处调用, 见下)。
    // 缓存失效接线 (本分支消费, 不整页重画):
    //   监听返回 -> 全量; 药丸过期 -> 标脏 F 区第 5、6 行 (行号 35、36) +
    //   E 区第 5、6 行 (行号 29、30, 药丸左半压住, 报告 29 补) +
    //   直接恢复行擦覆盖不到的列间缝与药丸底边 (diagRestorePillSeam);
    //   横幅出现/消失 -> 全量 (横幅盖住标题, 须重画标题)。
    static uint32_t s_lastDiagMs = 0;
    if (s_listenShown) { s_listenShown = false; diagInvalidate(); }
    if (s_restorePill) {
      s_restorePill = false;
      diagInvalidateRows(35, 2);  // F 区第 5、6 行 (原有)
      diagInvalidateRows(29, 2);  // E 区第 5、6 行: 药丸左半压住, 报告 29 补
      // 列间缝 + 底边: 行擦覆盖不到, 直接恢复; 告别期间不画 (结束走全量重画)。
      if (!s_farewell) diagRestorePillSeam(s_restorePillX, s_pillY, s_restorePillW, s_pillH);
    }
    if (s_restoreBanner) { s_restoreBanner = false; diagInvalidate(); }
    if (s_uiDirty || now - s_lastDiagMs >= 500) {
      if (s_uiDirty) diagInvalidate();  // 切页/uiForceRedraw 走首次绘制
      s_uiDirty = false;
      s_lastDiagMs = now;
      if (!s_farewell) drawPage(g_page);
    }
  } else if (g_page == PAGE_SIMPLE) {
    // 简表页: 500ms 一刷数值 (与诊断页同节奏); 切页/覆盖层消失/监听返回/
    // 告别结束走全量重画 (缓存失效即全量, 见 drawSimplePage)。
    // 静态边框+标签只在全量时画; 数值变了才重画, 不闪屏。
    static uint32_t s_lastSimpleMs = 0;
    static bool s_lastFarewellS = false;
    bool farewellEnded = (!s_farewell && s_lastFarewellS);
    s_lastFarewellS = s_farewell;
    if (s_listenShown) { s_listenShown = false; s_uiDirty = true; s_simpleCache.valid = false; }
    if (s_restorePill) { s_restorePill = false; s_uiDirty = true; s_simpleCache.valid = false; }
    if (s_restoreBanner) { s_restoreBanner = false; s_uiDirty = true; s_simpleCache.valid = false; }
    if (farewellEnded) { s_uiDirty = true; s_simpleCache.valid = false; }
    if (s_uiDirty || now - s_lastSimpleMs >= 500) {
      if (!s_farewell) {
        s_uiDirty = false;
        s_lastSimpleMs = now;
        drawPage(g_page);
      }
    }
  } else {
    // 兜底: 未知页 (页表共 11 页, 正常走不到这里); 按 drawPage 默认处理
    if (s_uiDirty) { s_uiDirty = false; drawPage(g_page); }
  }
  // 横幅 (告警 > 暖车)
  // R2: 告别期间不画横幅。告别屏只画一次 (drawFarewell 全屏 fillScreen),
  // 而 uiDrawBanners 每帧都画 —— 冷机熄火时 warmNow 仍为真 (转速冻结值 >100
  // 且水温 <60)、告警横幅也不随熄火清除, 横幅药丸会每帧画在告别屏之上。
  // 告别结束时页面整页重建, 横幅下一帧照常重画, 不丢失。
  if (!s_farewell) uiDrawBanners();
  // 熄火告别覆盖层 (8 秒, fix21)：只画一次。drawFarewell() 以 fillScreen 开头，
  // 若每帧都调，8 秒内清屏+重画约 240 次，屏幕反复黑闪（用户 2026-12-05 报闪屏）。
  // 熄火后本趟数据已冻结，一次绘制足够；结束时清标志位。
  if (s_farewell) {
    if ((int32_t)(now - s_farewellUntil) < 0) {  // P2-23: 有符号差值
      if (!s_farewellDrawn) { drawFarewell(); s_farewellDrawn = true; }
    } else {
      s_farewell = false;
      s_farewellDrawn = false;
      // 阶段 6 (GPT 批准纳入): GT7 页无 farewellEnded 重建, 告别结束时置 s_carForce 重建静态框
      // V-B: 同款, V-B 页告别结束时置 s_carForce; 诊断页告别结束时失效渲染缓存
      // (告别层盖过整屏, 缓存内容已不在屏上, 下一刷走首次绘制)。
      if (isGt7 || isVb) s_carForce = true;
      diagInvalidate();
    }
  }
  // 页码指示: 切页后 2 秒显示 "N/11", 过期强制重画擦掉
  // P2-26: 告别期间不画药丸 (药丸会画在告别屏之上)。
  if (g_mode == MODE_NORMAL && !s_farewell && now - s_pageChangeMs < 2000) {
    drawPagePill();
    s_pillShown = true;
  } else if (s_pillShown) {
    s_pillShown = false;
    requestRestorePill(s_pillX, s_pillW);  // 阶段 6: 只恢复药丸矩形, 不整页重建
  }
  // PERF: 1 秒统计一次绘制帧率与耗时 (整数, 不含串口打印本身)
  {
    uint32_t dt = micros() - tDraw0;
    s_perfFrames++;
    s_perfDrawSumUs += dt;
    if (dt > s_perfDrawMaxUs) s_perfDrawMaxUs = dt;
    if (now - s_perfWinMs >= 1000) {
      uint32_t avg = s_perfFrames ? s_perfDrawSumUs / s_perfFrames : 0;
      Serial.printf("[PERF] page=%d fps=%lu drawAvgUs=%lu drawMaxUs=%lu\n",
                    (int)g_page, (unsigned long)s_perfFrames,
                    (unsigned long)avg, (unsigned long)s_perfDrawMaxUs);
      s_perfWinMs = now; s_perfFrames = 0; s_perfDrawSumUs = 0; s_perfDrawMaxUs = 0;
    }
  }
  // 二期：帧末把脏矩形一次性 DMA 推出到面板（帧缓冲垫片的 flush）。
  // 自检结束时清壁纸重画标志，下次自检重新推壁纸。
  if (!g_selfTest) s_wpDrawn = false;
  uiTft().flush();
  // CAN-8: 退出监听时同样清理 DTC 显示状态 (监听期间未读码, 旧码已过期;
  // 出监听后 obdReadDtc 下次成功读取前图标保持灭, 不亮旧码)。
  if (s_wasListen && g_mode != MODE_CAN_LISTEN) uiClearDtcDisplay();
  s_wasListen = (g_mode == MODE_CAN_LISTEN);  // 7-B: 记录本完整帧的模式, 供下帧判断"进入监听"
}

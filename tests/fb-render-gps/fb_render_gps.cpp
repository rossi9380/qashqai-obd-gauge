// V-B 弧形/圆形页宿主帧缓冲渲染器: 在真实生产代码 (vbpages.cpp + pagedraw.cpp)
// 上跑, 把画面画进 320x240 RGB565 帧缓冲并导出 PPM, 供修复前后对照。
// 桩与 regression/va2-vbpages-test.cpp 同模式, 仅把记录型 TFT 换成像素型 fb_tft.h,
// drawCjkSpr 换成像素版 (真实 CJK 字库), drawArcBand 用生产版 0.25° 步进。
// 用法:
//   g++ -O2 -std=c++17 -Iregression/fb-render -Iregression/audio-stubs \
//     -Iregression/stubs-twai -Iregression -Isrc \
//     -I<...>/TFT_eSPI regression/fb-render/fb_render.cpp -o /tmp/fb_render
//   /tmp/fb_render arc|round nodata|live out.ppm [--checks]
#include <cstdio>
#include <cstdint>
#include <cstring>
#include <cstdlib>
#include <cmath>
#include <string>
#include <vector>
#include <algorithm>

#ifndef PROGMEM
#define PROGMEM
#endif
#ifndef pgm_read_byte
#define pgm_read_byte(a) (*(const uint8_t*)(a))
#endif

// ---- 真实字库数据 (TFT_eSPI 库内文件, 仅作宿主渲染用) ----
#include <Fonts/Font16.h>
#include <Fonts/Font32rle.h>
#include <Fonts/Font64rle.h>
#include <Fonts/glcdfont.c>

#include <Arduino.h>
#include <TFT_eSPI.h>  // fb_tft.h (像素型)
#include "data.h"
#include "sensors.h"
#include "obd.h"
#include "font_cjk.h"
#include "pagedraw.h"
#include "ui.h"

// ---------------- 桩: 全局量与 TFT ----------------
SerialStub Serial;
int g_ampPinState = -1;  // Arduino.h 桩声明, 本渲染器未用
uint32_t g_testMillis = 0;
CanBroadcast g_bc;
VehicleData g_vd;
uint8_t g_page = PAGE_KING;
bool g_selfTest = false;
uint32_t g_selfTestStart = 0;
bool g_night = false;
uint8_t g_brightness = 255;
RunMode g_mode = MODE_NORMAL;
PersistData g_persist;
TrackPt* g_track = nullptr;
uint16_t g_trackN = 0;
uint16_t g_trackCap = 0;

const GFXfont FreeSans9pt7b, FreeSans12pt7b, FreeSans18pt7b;
const GFXfont FreeSansBold9pt7b, FreeSansBold12pt7b, FreeSansBold18pt7b,
    FreeSansBold24pt7b;
static TFT_eSPI s_tft;
TFT_eSPI& uiTft() { return s_tft; }

// ---------------- 桩: CJK 像素版 (ui.cpp drawCjkSpr 移植) ----------------
static uint32_t fbUtf8Next(const char*& p) {
  uint8_t c = (uint8_t)*p;
  if (c == 0) return 0;
  if (c < 0x80) { p++; return c; }
  if ((c & 0xE0) == 0xC0) {
    if (p[1] == '\0' || ((uint8_t)p[1] & 0xC0) != 0x80) { p++; return 0xFFFD; }
    uint32_t cp = (c & 0x1F) << 6; p++;
    cp |= ((uint8_t)*p & 0x3F); p++;
    return cp;
  }
  if ((c & 0xF0) == 0xE0) {
    if (p[1] == '\0' || ((uint8_t)p[1] & 0xC0) != 0x80 ||
        p[2] == '\0' || ((uint8_t)p[2] & 0xC0) != 0x80) { p++; return 0xFFFD; }
    uint32_t cp = (c & 0x0F) << 12; p++;
    cp |= ((uint8_t)*p & 0x3F) << 6; p++;
    cp |= ((uint8_t)*p & 0x3F); p++;
    return cp;
  }
  if ((c & 0xF8) == 0xF0) {
    if (c > 0xF4) { p++; return 0xFFFD; }
    if (p[1] == '\0' || ((uint8_t)p[1] & 0xC0) != 0x80 ||
        p[2] == '\0' || ((uint8_t)p[2] & 0xC0) != 0x80 ||
        p[3] == '\0' || ((uint8_t)p[3] & 0xC0) != 0x80) { p++; return 0xFFFD; }
    uint32_t cp = (c & 0x07) << 18; p++;
    cp |= ((uint8_t)*p & 0x3F) << 12; p++;
    cp |= ((uint8_t)*p & 0x3F) << 6; p++;
    cp |= ((uint8_t)*p & 0x3F); p++;
    return cp;
  }
  p++;
  return 0xFFFD;
}
static const CjkGlyph* fbCjkFind(const CjkFont& f, uint32_t cp) {
  int lo = 0, hi = (int)f.count - 1;
  while (lo <= hi) {
    int mid = (lo + hi) / 2;
    if (f.glyphs[mid].cp == cp) return &f.glyphs[mid];
    if (f.glyphs[mid].cp < cp) lo = mid + 1; else hi = mid - 1;
  }
  return nullptr;
}
void drawCjkSpr(int x, int y, const char* str, const CjkFont& f, uint16_t color) {
  const char* p = str;
  int cx = x;
  while (*p) {
    uint32_t cp = fbUtf8Next(p);
    const CjkGlyph* g = fbCjkFind(f, cp);
    if (!g) {
      int w = f.size / 2;
      for (int xx = 0; xx < w; xx++) {
        s_tft.drawPixel(cx + xx, y, color);
        s_tft.drawPixel(cx + xx, y + (int)f.size - 1, color);
      }
      for (int yy = 0; yy < (int)f.size; yy++) {
        s_tft.drawPixel(cx, y + yy, color);
        s_tft.drawPixel(cx + w - 1, y + yy, color);
      }
      cx += w;
      continue;
    }
    for (int yy = 0; yy < f.size; yy++) {
      for (int xx = 0; xx < g->w; xx++) {
        int bit = yy * g->w + xx;
        uint8_t b = f.data[g->off + bit / 8];
        if (b & (0x80 >> (bit % 8))) s_tft.drawPixel(cx + xx, y + yy, color);
      }
    }
    cx += g->w;
  }
}
int cjkStrWidth(const char* str, const CjkFont& f) {
  int w = 0;
  const char* p = str;
  while (*p) {
    uint32_t cp = fbUtf8Next(p);
    const CjkGlyph* g = fbCjkFind(f, cp);
    w += g ? g->w : f.size / 2;
  }
  return w;
}

void polar(int cx, int cy, int r, float deg, int& x, int& y) {
  float a = deg * (float)M_PI / 180.0f;
  x = cx + (int)(r * sinf(a));
  y = cy - (int)(r * cosf(a));
}
void drawArcBand(int cx, int cy, int r0, int r1, float a0, float a1,
                 uint16_t color) {
  // 生产版 (src/ui.cpp:344): 1px 细线 + 0.25° 密步进
  if (a1 < a0) return;
  TFT_eSPI& tft = uiTft();
  for (float a = a0; a <= a1; a += 0.25f) {
    int x0, y0, x1, y1;
    polar(cx, cy, r0, a, x0, y0);
    polar(cx, cy, r1, a, x1, y1);
    tft.drawLine(x0, y0, x1, y1, color);
  }
}
uint16_t rgb565(uint8_t r, uint8_t g, uint8_t b) {
  return (uint16_t)(((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3));
}

// ---------------- 桩: OBD PID ----------------
static float s_pidVal[PID_N];
static bool s_pidValid[PID_N];
float obdPidValue(PidIdx idx) {
  return (idx >= 0 && idx < PID_N) ? s_pidVal[idx] : 0;
}
bool obdPidValid(PidIdx idx) {
  return (idx >= 0 && idx < PID_N) ? s_pidValid[idx] : false;
}
bool obdPidHeld(PidIdx) { return false; }
uint32_t obdPidLastOkMs(PidIdx) { return 0; }
uint32_t obdLastRpmOkMs(void) { return 0; }
uint32_t obdLastSpeedOkMs(void) { return 0; }
bool obdSupportKnown(void) { return true; }
bool obdIsSupported(uint8_t) { return false; }
bool obdIsFailed(uint8_t) { return false; }

// ---------------- 真实代码 ----------------
#include "pagedraw.cpp"
#include "vbpages.cpp"

// ---------------- 场景 ----------------
static void resetNoData() {
  memset(&g_vd, 0, sizeof g_vd);
  memset(&g_bc, 0, sizeof g_bc);
  for (int i = 0; i < PID_N; i++) { s_pidVal[i] = 0; s_pidValid[i] = false; }
  g_vd.linked = false;
  g_vd.dtcReadOk = false;
  g_vd.dtcIncomplete = false;
  g_vd.dtcCount = 0;
  g_vd.gpsFix = false;
  g_vd.gpsTimeValid = false;
  g_vd.tripKm = 0;
  g_vd.avgFuel = 0;
  g_testMillis = 100000;
}
static void setLiveData() {
  resetNoData();
  s_pidValid[P_RPM] = true; s_pidVal[P_RPM] = 4567;
  s_pidValid[P_SPEED] = true; s_pidVal[P_SPEED] = 123;
  s_pidValid[P_COOLANT] = true; s_pidVal[P_COOLANT] = 91;
  s_pidValid[P_VOLT] = true; s_pidVal[P_VOLT] = 13.1f;
  s_pidValid[P_MAP] = true; s_pidVal[P_MAP] = 77;
  s_pidValid[P_INTAKE_T] = true; s_pidVal[P_INTAKE_T] = 42;
  s_pidValid[P_MAF] = true; s_pidVal[P_MAF] = 9.9f;
  s_pidValid[P_FUEL_LEVEL] = true; s_pidVal[P_FUEL_LEVEL] = 44;
  s_pidValid[P_RAIL_PRESS] = true; s_pidVal[P_RAIL_PRESS] = 345;
  g_vd.linked = true; g_vd.dtcReadOk = true; g_vd.dtcCount = 0;
  g_vd.gpsFix = true; g_vd.gpsSats = 9; g_vd.gpsSpeed = 88;
  g_vd.gpsAlt = 123.4f; g_vd.gpsLat = 22.5; g_vd.gpsLon = 113.9;
  g_vd.gpsCourse = 45; g_vd.gpsCourseValid = true;
  g_vd.gpsHour = 12; g_vd.gpsMin = 34; g_vd.gpsTimeValid = true;
  g_vd.tripKm = 50; g_vd.avgFuel = 7.7f;
}

static uint16_t pxAt(int x, int y) {
  if (x < 0 || x >= 320 || y < 0 || y >= 240) return 0xFFFF;
  return fbBuf[y][x];
}
static void writePpm(const char* path) {
  FILE* f = fopen(path, "wb");
  fprintf(f, "P6\n320 240\n255\n");
  for (int y = 0; y < 240; y++) {
    for (int x = 0; x < 320; x++) {
      uint16_t c = fbBuf[y][x];
      uint8_t rgb[3] = {(uint8_t)(((c >> 11) & 0x1F) * 255 / 31),
                        (uint8_t)(((c >> 5) & 0x3F) * 255 / 63),
                        (uint8_t)((c & 0x1F) * 255 / 31)};
      fwrite(rgb, 1, 3, f);
    }
  }
  fclose(f);
}

// ---------------- 像素断言 ----------------
static const uint16_t kVbBrown = 0x3922;    // VB_RGB(58,36,21)
static const uint16_t kVbDarkBrwn = 0x2880;  // VB_RGB(40,18,5)
static const uint16_t kVbRed = 0xE8A3;      // VB_RGB(235,20,30)
static const uint16_t kVbGoldRing = 0xFE6A;  // VB_RGB(255,205,80)

static int g_checks = 0, g_fails = 0;
#define CHECK(cond, ...) do { \
  g_checks++; \
  if (!(cond)) { g_fails++; std::printf("FAIL "); std::printf(__VA_ARGS__); std::printf("\n"); } \
  else { std::printf("ok "); std::printf(__VA_ARGS__); std::printf("\n"); } \
} while (0)

static void checksRound() {
  // 1) 车速框内不得有纯黑像素 (旧: 整框 C_BG 黑; 新: 框内全棕底, 字白)
  int blackInSpd = 0;
  for (int y = 118; y < 150; y++)
    for (int x = 113; x < 187; x++)
      if (pxAt(x, y) == 0x0000) blackInSpd++;
  CHECK(blackInSpd == 0, "round-spd-box: 车速框 (113,118,74,32) 内黑像素 %d (应 0)", blackInSpd);
  // 2) 档位旧方框四角不得是深棕 (旧: 方框 [142,178)x[52,80) 填深棕; 新: 四角是内盘黑底)
  int darkAtCorners = 0;
  const int cx4[4][2] = {{142, 52}, {177, 52}, {142, 79}, {177, 79}};
  for (auto& p : cx4) if (pxAt(p[0], p[1]) == kVbDarkBrwn) darkAtCorners++;
  CHECK(darkAtCorners == 0, "round-gear-corners: 档位旧方框四角深棕 %d 处 (应 0)", darkAtCorners);
  // 3) 金环圆本身仍在: 圆章上沿 (160,48) 应为金环色 (r=18 上沿 y=66-18=48)
  CHECK(pxAt(160, 48) == kVbGoldRing, "round-gear-ring: 金环上沿 (160,48)=0x%04X (应金环 0x%04X)",
        pxAt(160, 48), kVbGoldRing);
  // 4) 档位字在圆内: 以 (160,66) 为中心 r=15 内应有白字像素, 且圆外无白字
  int whiteIn = 0, whiteOut = 0;
  for (int y = 51; y <= 81; y++)
    for (int x = 145; x <= 175; x++) {
      if (pxAt(x, y) != TFT_WHITE) continue;
      float d = hypotf(x - 160, y - 66);
      if (d <= 15) whiteIn++; else whiteOut++;
    }
  CHECK(whiteIn > 0, "round-gear-text: 金环圆内白字像素 %d (应 >0)", whiteIn);
  CHECK(whiteOut == 0, "round-gear-text2: 金环圆外白字像素 %d (应 0)", whiteOut);
}

static void checksArc() {
  // 数字 7 中心与左邻区域: 7 在 frac 0.8575, 其左半格内不得有红像素
  // (旧: 0.848 粗条盖住左半; 新: 只有 7.0 细刻度穿过数字中心, 左半干净)
  float x7, y7, nx, ny;
  arcAt(0.8575f, x7, y7, nx, ny);
  int redLeft = 0;
  for (int y = (int)y7 - 8; y <= (int)y7 + 8; y++)
    for (int x = (int)x7 - 4; x <= (int)x7 - 2; x++)
      if (pxAt(x, y) == kVbRed) redLeft++;
  CHECK(redLeft == 0, "arc-7-left: 数字 7 左半格红像素 %d (应 0)", redLeft);
  // 数字 8 左半格同样检查 (8 在 frac 0.975, 左邻 0.908 白条已删);
  // 须排除 7.9 细刻度 (frac 0.968, 1px 红线, 设计上就穿过数字左半, 白字压在其上)
  float x8, y8, tx79, ty79;
  arcAt(0.975f, x8, y8, nx, ny);
  arcAt(0.968f, tx79, ty79, nx, ny);
  int redLeft8 = 0;
  for (int y = (int)y8 - 8; y <= (int)y8 + 8; y++)
    for (int x = (int)x8 - 4; x <= (int)x8 - 2; x++) {
      if (abs(x - (int)tx79) <= 1) continue;  // 7.9 细刻度列
      if (pxAt(x, y) == kVbRed) redLeft8++;
    }
  CHECK(redLeft8 == 0, "arc-8-left: 数字 8 左半格红像素 %d (应 0)", redLeft8);
  // 弧带外不得有红/白粗条像素: 只查红区 (x>200, y<50, 避开大数字/顶栏),
  // 对每个红或白像素算到 spine 最近点距离
  int outside = 0, outsideRed = 0;
  for (int y = 0; y < 50; y++) {
    for (int x = 200; x < 320; x++) {
      uint16_t c = pxAt(x, y);
      if (c != kVbRed && c != TFT_WHITE) continue;
      float best = 1e9f;
      for (int k = 0; k <= 120; k++) {
        float d = hypotf(x - s_arcTab[k].x, y - s_arcTab[k].y);
        if (d < best) best = d;
      }
      if (best > 16.0f) {
        outside++;
        if (c == kVbRed) outsideRed++;
      }
    }
  }
  CHECK(outside == 0, "arc-band: 弧带外 (>16px) 红/白像素 %d (其中红 %d, 应 0)", outside, outsideRed);
  // 红区细刻度仍在: 7.0-8.0 间应有红色细刻度像素 (红区语义保留)
  int redTicks = 0;
  for (int y = 0; y < 120; y++)
    for (int x = 200; x < 320; x++)
      if (pxAt(x, y) == kVbRed) redTicks++;
  CHECK(redTicks > 0, "arc-redticks: 红区 (x>200) 红刻度像素 %d (应 >0)", redTicks);
}

int main(int argc, char** argv) {
  fbGlcdFont = font;
  if (argc < 4) {
    std::fprintf(stderr, "usage: %s arc|round|gps|health nodata|live out.ppm [--checks]\n", argv[0]);
    return 2;
  }
  uint8_t page = !strcmp(argv[1], "round") ? PAGE_VB_ROUND : !strcmp(argv[1], "gps") ? PAGE_VB_GPS : !strcmp(argv[1], "health") ? PAGE_VB_HEALTH : PAGE_VB_ARC;
  bool live = !strcmp(argv[2], "live");
  bool checks = argc > 4 && !strcmp(argv[4], "--checks");
  if (live) setLiveData(); else resetNoData();
  pdValReset();
  memset(fbBuf, 0, sizeof fbBuf);
  vbDraw(page, true);
  vbDraw(page, false);
  vbDraw(page, false);
  writePpm(argv[3]);
  std::printf("rendered %s %s -> %s\n", argv[1], argv[2], argv[3]);
  if (page == PAGE_VB_GPS) {
    // 残线探针: 经纬度带 y=144..176, 逐行列出非 C_BG(0x0000) 的 x 区间
    for (int y = 144; y <= 176; y++) {
      int x0 = -1;
      for (int x = 0; x <= 320; x++) {
        bool on = (x < 320 && pxAt(x, y) != 0x0000);
        if (on && x0 < 0) x0 = x;
        if (!on && x0 >= 0) { std::printf("ROW y=%d nonbg x=%d..%d\n", y, x0, x - 1); x0 = -1; }
      }
    }
  }
  if (checks) {
    if (page == PAGE_VB_ROUND) checksRound(); else checksArc();
    std::printf("checks: %d, failures: %d\n", g_checks, g_fails);
    return g_fails ? 1 : 0;
  }
  return 0;
}

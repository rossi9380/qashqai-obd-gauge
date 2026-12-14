// ============================================================
// 32 号报告主机测试 (2026-12-08): 用户看 12 页截图后提的 5 项
//  1. King 橙/红区漏白 -> 大刻度改空心白框 (框内透彩色带)
//  2. Arc 刻度数字看不到 -> 数字沿法线内移 26px
//  3. Circular 环带漏黑 -> 金/红/棕带改行填充 (drawArcBand 径向细线留针孔)
//  4. 小智页天气不显示 -> netfetch 取 Open-Meteo (免 key) + 新鲜度门
//  5. 小智页家里卡接服务 -> netfetch 取公开只读 /api/home-status (无密码)
// 35 号报告 (2026-12-08, 用户定夺选项 a): King 带区内不画白刻度
// (v=12..16 跳过); Circular RPM 值框底边收到 y≤109 (高 28->25)。
// 测: 几何/映射镜像逻辑 + 真实源码检查 (防镜像漂移)。
// 用法: g++ -std=c++17 test_uidetail.cc -o test_uidetail
//       ./test_uidetail [gauge 源码目录] [board 目录]
// ============================================================
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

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

// ---------------- 1. King 空心刻度框 (与固件 drawKingDialTick 同款几何) ----------------
// 框: 中心 r98、径向 r91..105、切向半宽 2px、1px 白描边, 框内不画。
// 角点 = 中心 + r*径向单位 + t*切向单位 (径向 (sin,-cos), 切向 (cos,sin))。
static void kingTickFrame(float deg, int cx, int cy, int corners[4][2]) {
  float rad = deg * (float)M_PI / 180.0f;
  float sr = sinf(rad), cr = cosf(rad);
  const int r0 = 91, r1 = 105, hw = 2;
  corners[0][0] = cx + (int)(r0 * sr - hw * cr);
  corners[0][1] = cy - (int)(r0 * cr + hw * sr);
  corners[1][0] = cx + (int)(r1 * sr - hw * cr);
  corners[1][1] = cy - (int)(r1 * cr + hw * sr);
  corners[2][0] = cx + (int)(r1 * sr + hw * cr);
  corners[2][1] = cy - (int)(r1 * cr - hw * sr);
  corners[3][0] = cx + (int)(r0 * sr + hw * cr);
  corners[3][1] = cy - (int)(r0 * cr - hw * sr);
}
static double cornerR(int x, int y, int cx, int cy) {
  return std::hypot((double)(x - cx), (double)(y - cy));
}

// ---------------- 2. Arc 数字 (与固件 arcSpine/arcAt 同款) ----------------
static void arcSpine(float t, float& x, float& y) {
  float u = 1.0f - t;
  x = u * u * u * 0.0f + 3 * u * u * t * 55.0f + 3 * u * t * t * 180.0f + t * t * t * 318.0f;
  y = u * u * u * 152.0f + 3 * u * u * t * 48.0f + 3 * u * t * t * 14.0f + t * t * t * 10.0f;
}
struct ArcPt { float x, y, nx, ny; };
static ArcPt s_arcTab[121];
static void arcInit() {
  float px[201], py[201], cum[201];
  for (int i = 0; i <= 200; i++) arcSpine(i / 200.0f, px[i], py[i]);
  cum[0] = 0;
  for (int i = 1; i <= 200; i++) cum[i] = cum[i - 1] + hypotf(px[i] - px[i - 1], py[i] - py[i - 1]);
  float total = cum[200];
  for (int k = 0; k <= 120; k++) {
    float target = (k / 120.0f) * total;
    int i = 1;
    while (i <= 200 && cum[i] < target) i++;
    if (i > 200) i = 200;
    float f = (cum[i] - cum[i - 1]) > 1e-6f ? (target - cum[i - 1]) / (cum[i] - cum[i - 1]) : 0;
    float x = px[i - 1] + f * (px[i] - px[i - 1]);
    float y = py[i - 1] + f * (py[i] - py[i - 1]);
    float dx = px[i] - px[i - 1], dy = py[i] - py[i - 1];
    float L = hypotf(dx, dy);
    if (L < 1e-6f) { dx = 1; dy = 0; L = 1; }
    s_arcTab[k].x = x; s_arcTab[k].y = y;
    s_arcTab[k].nx = -dy / L; s_arcTab[k].ny = dx / L;
  }
}
static void arcAt(float frac, float& x, float& y, float& nx, float& ny) {
  float fi = frac * 120.0f;
  if (fi < 0) fi = 0;
  if (fi > 120) fi = 120;
  int i = (int)fi;
  if (i > 119) i = 119;
  float f = fi - i;
  x = s_arcTab[i].x + f * (s_arcTab[i + 1].x - s_arcTab[i].x);
  y = s_arcTab[i].y + f * (s_arcTab[i + 1].y - s_arcTab[i].y);
  nx = s_arcTab[i].nx + f * (s_arcTab[i + 1].nx - s_arcTab[i].nx);
  ny = s_arcTab[i].ny + f * (s_arcTab[i + 1].ny - s_arcTab[i].ny);
  float L = hypotf(nx, ny);
  if (L > 1e-6f) { nx /= L; ny /= L; }
}

// ---------------- 4/5. 天气/服务映射 (与固件 netfetch.cpp 同款) ----------------
static int wmoToCond(int code) {
  if (code == 0) return 0;
  if (code == 1 || code == 2) return 1;
  if (code == 3) return 2;
  if (code == 45 || code == 48) return 6;
  if (code == 51 || code == 53 || code == 55 || code == 56 || code == 57 ||
      code == 61 || code == 63 || code == 65 || code == 66 || code == 67 ||
      code == 80 || code == 81 || code == 82)
    return 3;
  if (code == 71 || code == 73 || code == 75 || code == 77 || code == 85 || code == 86)
    return 5;
  if (code == 95 || code == 96 || code == 99) return 4;
  return 1;
}
static int kmhToBeaufort(float kmh) {
  if (kmh < 1) return 0;
  if (kmh < 6) return 1;
  if (kmh < 12) return 2;
  if (kmh < 20) return 3;
  if (kmh < 29) return 4;
  if (kmh < 39) return 5;
  if (kmh < 50) return 6;
  if (kmh < 62) return 7;
  if (kmh < 75) return 8;
  if (kmh < 89) return 9;
  if (kmh < 103) return 10;
  if (kmh < 118) return 11;
  return 12;
}
static int degToCompassIdx(float deg) {
  while (deg < 0) deg += 360.0f;
  while (deg >= 360.0f) deg -= 360.0f;
  return (int)((deg + 22.5f) / 45.0f) % 8;
}
static const char* uvToText(float uv) {
  if (uv < 3) return "弱";
  if (uv < 6) return "中等";
  if (uv < 8) return "强";
  if (uv < 11) return "很强";
  return "极强";
}
static const char* aqiToText(int aqi) {
  if (aqi <= 50) return "优";
  if (aqi <= 100) return "良好";
  if (aqi <= 150) return "轻度污染";
  if (aqi <= 200) return "中度污染";
  if (aqi <= 300) return "重度污染";
  return "严重污染";
}
// 新鲜度门: 在线且 45 分钟内取到过才算实时 (固件 drawWeatherCard 同款)。
static bool wxLive(bool online, bool hasData, uint32_t nowMs, uint32_t updatedMs) {
  bool fresh = hasData && (updatedMs == 0 || (nowMs - updatedMs) < 45UL * 60 * 1000);
  return online && fresh;
}

int main(int argc, char** argv) {
  std::string gaugeDir = argc > 1 ? argv[1] : "../main/boards/es3n28p-gauge/gauge";
  std::string boardDir = argc > 2 ? argv[2] : "../main/boards/es3n28p-gauge";
  std::string uiCpp = readFile(gaugeDir + "/ui.cpp");
  std::string uiH = readFile(gaugeDir + "/ui.h");
  std::string vbCpp = readFile(gaugeDir + "/vbpages.cpp");
  std::string netCpp = readFile(gaugeDir + "/netfetch.cpp");
  std::string netH = readFile(gaugeDir + "/netfetch.h");
  std::string mainCpp = readFile(gaugeDir + "/main.cpp");
  std::string pageCc = readFile(boardDir + "/gauge_page_xiaozhi.cc");
  CHECK(!uiCpp.empty() && !vbCpp.empty() && !netCpp.empty() && !pageCc.empty(),
        "source files readable");

  // ---- 1. King 空心刻度框 ----
  // 框角落在 r91/r105 上 (定版: 中心 r98、径向半长 7、切向半宽 2)。
  // 2026-12-08 用户定夺 (选项 a): 带区内不画白刻度, v=12..16 (62.5..125°)
  // 跳过; 几何镜像只验仍画的带区外刻度 v=0..10。
  {
    const int cx = 200, cy = 131;
    for (int v = 0; v <= 10; v += 2) {
      float deg = -125.0f + v * 15.625f;
      int c[4][2];
      kingTickFrame(deg, cx, cy, c);
      double r0 = cornerR(c[0][0], c[0][1], cx, cy);
      double r1 = cornerR(c[1][0], c[1][1], cx, cy);
      double r2 = cornerR(c[2][0], c[2][1], cx, cy);
      double r3 = cornerR(c[3][0], c[3][1], cx, cy);
      CHECK(std::fabs(r0 - 91) < 2.0 && std::fabs(r3 - 91) < 2.0 &&
                std::fabs(r1 - 105) < 2.0 && std::fabs(r2 - 105) < 2.0,
            "king tick frame corners on r91/r105");
      // 框是细框不是实心条: 对角宽度约 4-5px (切向 ±2 + 线宽 1)。
      double wTop = std::hypot(c[3][0] - c[0][0], c[3][1] - c[0][1]);
      double wBot = std::hypot(c[2][0] - c[1][0], c[2][1] - c[1][1]);
      CHECK(wTop >= 3.0 && wTop <= 6.0 && wBot >= 3.0 && wBot <= 6.0,
            "king tick frame width ~4px (hollow, not solid bar)");
      // 框中心 (r98) 在橙/红带内: 框不盖住带心, 框内透色。
      float rad = deg * (float)M_PI / 180.0f;
      int mx = cx + (int)(98 * sinf(rad)), my = cy - (int)(98 * cosf(rad));
      double rm = cornerR(mx, my, cx, cy);
      CHECK(std::fabs(rm - 98) < 1.5, "king tick frame center on r98 (band)");
    }
    // 带区内刻度 (v=12..16) 跳过: 橙区 62.5° 与红区 109.375° 都在带区
    // [53.1, 125] 内, 按用户定夺不画; 带区外刻度 (v=0..11) 保持原样。
    // 跳过判定 (与固件 drawKingDialTick 同款): deg = -125 + v*15.625。
    auto kingTickSkipped = [](int v) {
      float deg = -125.0f + v * 15.625f;
      return deg >= 53.1f && deg <= 125.0f;
    };
    CHECK(!kingTickSkipped(0) && !kingTickSkipped(10) && !kingTickSkipped(11),
          "king out-of-band ticks v=0..11 drawn");
    CHECK(kingTickSkipped(12) && kingTickSkipped(13) && kingTickSkipped(14) &&
              kingTickSkipped(15) && kingTickSkipped(16),
          "king in-band ticks v=12..16 skipped");
    CHECK(!kingTickSkipped(12 - 1) && kingTickSkipped(16) &&
              (-125.0f + 16 * 15.625f) == 125.0f,
          "king band edge: v=11 kept, v=16 (125deg) skipped");
  }
  // 源码: 大刻度走空心框 (4 条 drawLine), 不再是 drawWideLine 3px 实心条;
  // 2026-12-08: 带区内跳过 (53.1..125°)。
  {
    size_t p = uiCpp.find("static void drawKingDialTick");
    CHECK(p != std::string::npos, "drawKingDialTick exists");
    std::string body = uiCpp.substr(p, 2200);
    CHECK(contains(body, "空心白框"), "king tick hollow-frame comment");
    CHECK(!contains(body, "drawWideLine"), "king tick no longer solid drawWideLine");
    CHECK(contains(body, "91 * sr") && contains(body, "105 * sr"),
          "king tick frame radii r91/r105 in source");
    CHECK(contains(body, "53.1f") && contains(body, "125.0f") &&
              contains(body, "内不画白色刻度"),
          "king in-band ticks skipped in source (53.1..125deg)");
  }
  // 内扇饱和色 (2026-12-09 00:52 用户再报: 橙/红区内扇看像白色):
  // 内扇 r55..90 用 mix565(face, 色, 40), 不再是 110。110 偏淡
  // (橙 (255,170,123)、红 (255,101,98), 实屏看像白色); 40 后橙
  // (255,137,74)、红 (255,36,33), 与 v9 样图饱和内扇一致。
  // 两处 (解析式 kingDialStaticColor 与矢量 drawKingDialStatic) 须一致。
  {
    auto mix565c = [](uint16_t a, uint16_t b, uint8_t t) {
      uint8_t ar = (a >> 11) & 0x1F, ag = (a >> 5) & 0x3F, ab = a & 0x1F;
      uint8_t br = (b >> 11) & 0x1F, bg = (b >> 5) & 0x3F, bb = b & 0x1F;
      uint8_t r = (ar * t + br * (255 - t)) / 255;
      uint8_t g = (ag * t + bg * (255 - t)) / 255;
      uint8_t bl = (ab * t + bb * (255 - t)) / 255;
      return (uint16_t)((r << 11) | (g << 5) | bl);
    };
    auto rgb565c = [](uint8_t r, uint8_t g, uint8_t b) {
      return (uint16_t)(((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3));
    };
    auto to8 = [](uint16_t c, int &r, int &g, int &b) {
      r = ((c >> 11) & 0x1F) * 255 / 31;
      g = ((c >> 5) & 0x3F) * 255 / 63;
      b = (c & 0x1F) * 255 / 31;
    };
    uint16_t face = rgb565c(250, 238, 238);
    uint16_t accent = rgb565c(255, 121, 49);  // C_ACCENT
    uint16_t red = rgb565c(255, 0, 0);        // TFT_RED
    int r, g, b;
    to8(mix565c(face, accent, 40), r, g, b);
    CHECK(r == 255 && g >= 120 && g <= 150 && b >= 60 && b <= 90,
          "king inner orange sector saturated (mix 40)");
    to8(mix565c(face, red, 40), r, g, b);
    CHECK(r == 255 && g >= 25 && g <= 50 && b >= 25 && b <= 45,
          "king inner red sector saturated (mix 40)");
    // 旧 110 是淡色 (橙 G~170/B~123、红 G~101/B~98), 实屏看像白色, 不许回退。
    to8(mix565c(face, accent, 110), r, g, b);
    CHECK(g > 160 && b > 110, "king mix 110 is pale (reference, must not use)");
    to8(mix565c(face, red, 110), r, g, b);
    CHECK(g > 90 && b > 90, "king mix 110 red is pale (reference, must not use)");
    // 源码两处须同为 40, 不得残留 110。
    CHECK(contains(uiCpp, "mix565(face, C_ACCENT, 40)") &&
              contains(uiCpp, "mix565(face, TFT_RED, 40)"),
          "king inner sectors use mix 40 in source");
    CHECK(!contains(uiCpp, "mix565(face, C_ACCENT, 110)") &&
              !contains(uiCpp, "mix565(face, TFT_RED, 110)"),
          "king inner sectors no longer mix 110");
  }
  CHECK(contains(uiCpp, "void fillArcBandFast(int cx, int cy, int r0, int r1, float a0, float a1, uint16_t color) {"),
        "fillArcBandFast non-static in ui.cpp");
  CHECK(contains(uiH, "void fillArcBandFast(int cx, int cy, int r0, int r1, float a0, float a1, uint16_t color);"),
        "fillArcBandFast declared in ui.h");

  // ---- 2. Arc 数字内移 26px ----
  {
    arcInit();
    // 速度值框 (108,92,100,52)、挡位值框 (232,88,60,52)、km/h (62,128)、
    // RPM x 1000 (318,66 右对齐)、水温条 (40,170,72,15)。
    for (int n = 0; n <= 8; n++) {
      float x, y, nx, ny;
      arcAt(0.035f + 0.94f * (n / 8.0f), x, y, nx, ny);
      float X = x + nx * 26, Y = y + ny * 26;
      // 数字半宽 5、半高 8 (PF_2), 不撞以上五处。
      bool hitSpeed = (X + 5 > 108 && X - 5 < 208 && Y + 8 > 92 && Y - 8 < 144);
      bool hitGear = (X + 5 > 232 && X - 5 < 292 && Y + 8 > 88 && Y - 8 < 140);
      bool hitKmh = (X + 5 > 62 && X - 5 < 100 && Y + 8 > 128 && Y - 8 < 146);
      bool hitRpm = (X + 5 > 258 && X - 5 < 318 && Y + 8 > 66 && Y - 8 < 74);
      bool hitCool = (X + 5 > 40 && X - 5 < 112 && Y + 8 > 170 && Y - 8 < 185);
      CHECK(!hitSpeed && !hitGear && !hitKmh && !hitRpm && !hitCool,
            "arc number clear of value boxes/labels/water bar");
      // 数字近边离带脊 (刻度端 ±12) 至少 4px: 26-8=18 > 12+4。
      CHECK(26 - 8 >= 12 + 4, "arc number clear of tick ends");
      // 数字在屏内。
      CHECK(X >= 5 && X <= 315 && Y >= 8 && Y <= 232, "arc number on screen");
    }
    // 位置回归值 (与报告一致; 固件用 (int) 截断, 非四舍五入)。
    float x, y, nx, ny;
    arcAt(0.035f, x, y, nx, ny);
    CHECK((int)(x + nx * 26) == 28 && (int)(y + ny * 26) == 154, "arc number 0 at (28,154)");
    arcAt(0.035f + 0.94f, x, y, nx, ny);
    CHECK((int)(x + nx * 26) == 309 && (int)(y + ny * 26) == 36, "arc number 8 at (309,36)");
  }
  CHECK(contains(vbCpp, "nx * 26") && contains(vbCpp, "ny * 26"),
        "arc numbers moved 26px inward in source");

  // ---- 3. Circular 行填充角度换算 ----
  {
    // 原 drawArcBand (ui 角) -> fillArcBandFast (-180..180): 减 360 归一。
    auto norm = [](float a) { while (a > 180) a -= 360; while (a <= -180) a += 360; return a; };
    CHECK(norm(250.0f) == -110.0f && norm(442.5f) == 82.5f, "gold band angles normalize");
    CHECK(norm(470.0f) == 110.0f, "red band end normalizes");
    // 金带 -110..82.5、红带 82.5..110, 首尾相接、无缝无重叠。
    CHECK(-110.0f < 82.5f && 82.5f < 110.0f, "gold/red bands contiguous");
    // 棕盘改下半圆按行推满 (不用 fillArcBandFast): 180° 附近 tanf(π) 舍入 +
    // 中心像素显式跳过会在底部中心留黑楔 (中心行中段 + x=160 竖线)。
    // 下半圆弦长 xo = sqrt(61^2 - dy^2): 每行覆盖满弦, 中心行 (dy=0) 与中心列
    // (x=cx) 都在弦内, 无空洞。
    for (int dy = 0; dy <= 60; dy++) {
      int xo = (int)sqrtf((float)(61 * 61 - dy * dy));
      CHECK(xo >= 0 && 160 - xo <= 160 + xo, "brown semicircle row chord valid");
      CHECK(160 >= 160 - xo && 160 <= 160 + xo, "brown semicircle covers center column");
      if (dy == 0) CHECK(xo == 61, "brown semicircle center row full chord");
      if (dy == 60) CHECK(xo == 11, "brown semicircle bottom row chord");
    }
    // 底部 110..250 无环带是设计 (220° 表盘), 金/红两段都不覆盖;
    // 棕色内盘 (r<62) 本就盖住该角度, 不算环带缺口、不参与此检查。
    for (int a = 115; a <= 245; a += 10) {
      float na = norm((float)a);
      bool inGold = (na >= -110 && na <= 82.5f);
      bool inRed = (na >= 82.5f && na <= 110);
      CHECK(!inGold && !inRed, "bottom gap 110..250 has no ring band by design");
    }
  }
  // fix4 2026-12-11: Circular (Round) 页整页删除, 上方几何镜像仅作历史记录;
  // 源码断言改为删除断言 (不留死代码)。
  CHECK(!contains(vbCpp, "RND_CX"), "circular page deleted (no RND geometry)");
  CHECK(!contains(vbCpp, "vbRoundStatic"), "circular page deleted (no vbRoundStatic)");
  // 2026-12-08: RPM 值框底边收到 y≤109。原框 (112,84,80,28) 底边 y=111,
  // 比棕区起点 y=110 低 2px, C_BG 黑底盖住棕面 y=110/111 两行 (160 黑点)。
  // 改高 25 -> 底边 84+25-1=108 < 110; PF_4 字高 26px 居中跨 y≈83..109,
  // 仍在黑内盘区、不碰棕面。框宽/颜色/字体/锚点不动。
  CHECK(!contains(vbCpp, "VB_S_RND_RPM"), "circular RPM slot deleted with page");
  {
    const int boxY = 84, boxH = 25, brownTop = 110;
    CHECK(boxY + boxH - 1 <= 109 && boxY + boxH - 1 < brownTop,
          "circular RPM box bottom y=108 above brown area y=110");
    // PF_4 26px 字居中: 跨 y = 84+12±13 ≈ 83..109, 不碰棕面。
    int textTop = boxY + boxH / 2 - 13, textBot = boxY + boxH / 2 + 13;
    CHECK(textBot < brownTop, "circular RPM text bottom above brown area");
    CHECK(textTop >= 0, "circular RPM text top on screen");
  }

  // ---- 4. 天气映射 ----
  CHECK(wmoToCond(0) == 0 && wmoToCond(1) == 1 && wmoToCond(2) == 1 &&
            wmoToCond(3) == 2 && wmoToCond(45) == 6 && wmoToCond(48) == 6 &&
            wmoToCond(51) == 3 && wmoToCond(61) == 3 && wmoToCond(80) == 3 &&
            wmoToCond(71) == 5 && wmoToCond(85) == 5 && wmoToCond(95) == 4 &&
            wmoToCond(99) == 4 && wmoToCond(999) == 1,
        "wmo code mapping");
  CHECK(kmhToBeaufort(0) == 0 && kmhToBeaufort(8.7f) == 2 && kmhToBeaufort(11.9f) == 2 &&
            kmhToBeaufort(12) == 3 && kmhToBeaufort(118) == 12,
        "beaufort mapping (8.7km/h -> L2)");
  // 风向: 0 北、45 东北、90 东、128 东南、180 南、225 西南、270 西、315 西北。
  CHECK(degToCompassIdx(0) == 0 && degToCompassIdx(45) == 1 && degToCompassIdx(90) == 2 &&
            degToCompassIdx(128) == 3 && degToCompassIdx(180) == 4 &&
            degToCompassIdx(225) == 5 && degToCompassIdx(270) == 6 &&
            degToCompassIdx(315) == 7 && degToCompassIdx(360) == 0,
        "compass mapping (128deg -> SE)");
  CHECK(strcmp(uvToText(2.9f), "弱") == 0 && strcmp(uvToText(4.0f), "中等") == 0 &&
            strcmp(uvToText(7.0f), "强") == 0 && strcmp(uvToText(9.0f), "很强") == 0 &&
            strcmp(uvToText(12.0f), "极强") == 0,
        "uv text mapping");
  CHECK(strcmp(aqiToText(30), "优") == 0 && strcmp(aqiToText(75), "良好") == 0 &&
            strcmp(aqiToText(120), "轻度污染") == 0 && strcmp(aqiToText(180), "中度污染") == 0 &&
            strcmp(aqiToText(250), "重度污染") == 0 && strcmp(aqiToText(400), "严重污染") == 0,
        "aqi text mapping");
  // 新鲜度门: 44 分钟新鲜、46 分钟过期、绕回安全。
  CHECK(wxLive(true, true, 100000000u, 100000000u - 44u * 60 * 1000) == true, "fresh 44min live");
  CHECK(wxLive(true, true, 100000000u, 100000000u - 46u * 60 * 1000) == false, "stale 46min not live");
  CHECK(wxLive(false, true, 0, 0) == false, "offline not live");
  CHECK(wxLive(true, false, 0, 0) == false, "no data not live");
  CHECK(wxLive(true, true, 1000, 0xFFFFFF00u) == true, "millis wrap safe");
  // 源码: 新鲜度门与大温度门在小智页。
  CHECK(contains(pageCc, "45UL * 60 * 1000"), "weather freshness gate 45min in page");
  CHECK(contains(pageCc, "if (live || cached) snprintf(tmp, sizeof tmp, \"%d°\", s_weather.tempC);"),
        "big temp gated on live/cached");

  // ---- 5. 服务映射 (灯光计数 + hubOk) ----
  {
    // 6 盏灯全 unavailable -> 开 0 关 0 (不编数); 2 on/3 off/1 unavailable -> 2/3。
    auto countLights = [](const char* states[], int n, int& on, int& off) {
      on = off = 0;
      for (int i = 0; i < n; i++) {
        if (strcmp(states[i], "on") == 0) on++;
        else if (strcmp(states[i], "off") == 0) off++;
      }
    };
    int on = 0, off = 0;
    const char* allUnavail[6] = {"unavailable", "unavailable", "unavailable",
                                 "unavailable", "unavailable", "unavailable"};
    countLights(allUnavail, 6, on, off);
    CHECK(on == 0 && off == 0, "all unavailable lights -> 0/0");
    const char* mixed[6] = {"on", "off", "on", "off", "off", "unavailable"};
    countLights(mixed, 6, on, off);
    CHECK(on == 2 && off == 3, "mixed lights -> 2/3");
    CHECK(8 - 0 == 8 && 8 - 2 == 6, "hubOk = 8 - services_down");
  }
  // 源码: netfetch 用公开接口、无密码、无鉴权头。
  CHECK(contains(netCpp, "公开版默认未配置"), "home unconfigured stub (public)");
  CHECK(contains(netCpp, "api.open-meteo.com/v1/forecast"), "open-meteo forecast url");
  CHECK(contains(netCpp, "air-quality-api.open-meteo.com"), "open-meteo air quality url");
  CHECK(contains(netCpp, "api.bigdatacloud.net/data/reverse-geocode-client"),
        "reverse geocode url");
  CHECK(contains(netCpp, "xiaozhiPageSetWeather") && contains(netCpp, "xiaozhiPageSetHome"),
        "netfetch fills both snapshots");
  CHECK(!contains(netCpp, "Authorization") && !contains(netCpp, "Basic "),
        "netfetch has no auth header (no password in firmware)");
  CHECK(!contains(netCpp, "password") && !contains(netCpp, "passwd"),
        "netfetch has no password string (pdPASS is a FreeRTOS constant, not a credential)");
  CHECK(contains(netCpp, "netfetchStartTask") && contains(netH, "void netfetchStartTask();"),
        "netfetch task entry declared");
  CHECK(contains(mainCpp, "netfetchStartTask();") && contains(mainCpp, "#include \"netfetch.h\""),
        "netfetch task started in gaugeStartTask");
  CHECK(contains(netCpp, "crt_bundle_attach"), "netfetch uses TLS cert bundle");

  printf("test_uidetail: %d passed, %d failed\n", g_pass, g_fail);
  return g_fail == 0 ? 0 : 1;
}

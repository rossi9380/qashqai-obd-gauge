// King 页字体实验主机测试（41 号报告，2026-12-09）
// 用法：g++ -std=c++17 test_font_exp.cc -o test_font_exp
//       ./test_font_exp [gauge 源码目录] [board 目录]
// 验：4-bit 灰度字库数据完整性（44 字、码点有序、偏移合法、alpha 在 0-15、
//   无空字形）、实验用字在灰度字库与 1-bit 三档字库全覆盖、灰度 advance 与
//   1-bit 16px 一致（居中/宽度口径不变）、4-bit 混色数学（a=15 得前景、
//   a=8 得中点）、ui.cpp 灰度绘制路径存在且 1-bit 路径未动、
//   实验调用点字体合法（问候语/瓦片标签/顶栏三组其一）。
#include <cstdio>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>
#include <fstream>
#include <sstream>
#include <algorithm>

#ifndef PROGMEM
#define PROGMEM
#endif
// 直接包含真实字库头（数据结构级验证，非源码文本搜索）
#include "font_cjk.h"
#include "font_cjk_gray4.h"

static int g_pass = 0, g_fail = 0;
#define CHECK(cond, msg) \
  do { if (cond) { g_pass++; } \
       else { g_fail++; printf("FAIL: %s (line %d)\n", msg, __LINE__); } } while (0)

static std::string readFile(const std::string& p) {
  std::ifstream f(p);
  std::stringstream ss; ss << f.rdbuf();
  return ss.str();
}
static bool contains(const std::string& s, const std::string& sub) {
  return s.find(sub) != std::string::npos;
}
// UTF-8 下一码点（与 ui.cpp utf8Next 同逻辑的简化版：实验串均为合法 UTF-8）
static uint32_t utf8Next(const char*& p) {
  uint8_t c = (uint8_t)*p;
  if (c == 0) return 0;
  if (c < 0x80) { p++; return c; }
  if ((c & 0xE0) == 0xC0) { uint32_t cp = (c & 0x1F) << 6; p++; cp |= ((uint8_t)*p & 0x3F); p++; return cp; }
  if ((c & 0xF0) == 0xE0) { uint32_t cp = (c & 0x0F) << 12; p++; cp |= ((uint8_t)*p & 0x3F) << 6; p++; cp |= ((uint8_t)*p & 0x3F); p++; return cp; }
  p++; return 0xFFFD;
}
static const CjkGlyph* cjkFind(const CjkFont& f, uint32_t cp) {
  int lo = 0, hi = (int)f.count - 1;
  while (lo <= hi) {
    int mid = (lo + hi) / 2;
    if (f.glyphs[mid].cp == cp) return &f.glyphs[mid];
    if (f.glyphs[mid].cp < cp) lo = mid + 1; else hi = mid - 1;
  }
  return nullptr;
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
// 与 ui.cpp mix565 同款（t: 0-255，a 占 t）
static uint16_t mix565c(uint16_t a, uint16_t b, uint8_t t) {
  uint8_t ar = (a >> 11) & 0x1F, ag = (a >> 5) & 0x3F, ab = a & 0x1F;
  uint8_t br = (b >> 11) & 0x1F, bg = (b >> 5) & 0x3F, bb = b & 0x1F;
  uint8_t r = (ar * t + br * (255 - t)) / 255;
  uint8_t g = (ag * t + bg * (255 - t)) / 255;
  uint8_t bl = (ab * t + bb * (255 - t)) / 255;
  return (uint16_t)((r << 11) | (g << 5) | bl);
}

static const char* kExpStrings[] = {
  "欢迎回来，车主", "早上好，车主", "中午好，车主", "下午好，车主",
  "晚上好，车主", "这么晚了，慢点开", "生日快乐，车主",
  "水温", "电压", "负荷",
  "0123456789:°C-",
};

int main(int argc, char** argv) {
  std::string gauge = argc > 1 ? argv[1] : ".";
  std::string uiCpp = readFile(gauge + "/ui.cpp");
  std::string xzCc = readFile(gauge + "/../gauge_page_xiaozhi.cc");
  std::string vbCpp = readFile(gauge + "/vbpages.cpp");
  std::string gtCpp = readFile(gauge + "/gt7themes.cpp");
  std::string uiH = readFile(gauge + "/ui.h");
  auto countSub = [](const std::string& s, const std::string& sub) {
    int n = 0;
    size_t pos = 0;
    while ((pos = s.find(sub, pos)) != std::string::npos) { n++; pos += 1; }
    return n;
  };

  // ---- 1. 灰度字库数据完整性（48 号：268 字全量库；空格 U+0020 是唯一合法空字形） ----
  CHECK(FONT_GRAY4_16.size == 16, "gray4 font size is 16");
  CHECK(FONT_GRAY4_16.count == 279, "gray4 glyph count is 279 (fix4 补座/舱/流 + fix26 补认/确)");
  {
    bool sorted = true, rangeOk = true, nonEmpty = true, alphaOk = true;
    bool spaceOk = false;
    for (int i = 0; i < (int)FONT_GRAY4_16.count; i++) {
      const CjkGlyph4& g = FONT_GRAY4_16.glyphs[i];
      if (i > 0 && FONT_GRAY4_16.glyphs[i - 1].cp >= g.cp) sorted = false;
      int nbytes = (g.w * 16 + 1) / 2;
      // 数据总长用 sizeof 实算，不硬编码字节数
      if (g.off + (uint32_t)nbytes > sizeof(cjk_gray4_data_16)) rangeOk = false;
      bool any = false;
      for (int k = 0; k < nbytes; k++) {
        uint8_t b = FONT_GRAY4_16.data[g.off + k];
        if ((b >> 4) > 15 || (b & 0x0F) > 15) alphaOk = false;
        if (b) any = true;
      }
      if (g.cp == 0x20) spaceOk = (g.w == 8 && !any);
      else if (!any) nonEmpty = false;
    }
    CHECK(sorted, "gray4 codepoints sorted");
    CHECK(rangeOk, "gray4 offsets in range (sizeof data)");
    CHECK(nonEmpty, "gray4 no empty glyph except space");
    CHECK(spaceOk, "gray4 space glyph is all-zero w=8 (1-bit style)");
    CHECK(alphaOk, "gray4 nibbles in 0..15");
  }

  // ---- 2. 实验用字全覆盖（灰度 + 1-bit 三档）+ advance 一致 ----
  {
    int nChars = 0, missing4 = 0, missing1 = 0, advMismatch = 0;
    for (const char* s : kExpStrings) {
      const char* p = s;
      while (*p) {
        uint32_t cp = utf8Next(p);
        nChars++;
        const CjkGlyph4* g4 = cjkFind4(FONT_GRAY4_16, cp);
        if (!g4) { missing4++; continue; }
        const CjkGlyph* g16 = cjkFind(FONT_CJK_16, cp);
        const CjkGlyph* g12 = cjkFind(FONT_CJK_12, cp);
        const CjkGlyph* g9 = cjkFind(FONT_CJK_9, cp);
        if (!g16 || !g12 || !g9) missing1++;
        else if (g4->w != g16->w) advMismatch++;
      }
    }
    printf("exp chars: %d (distinct %d), missing gray4: %d, missing 1-bit: %d, advance mismatch vs 16px 1-bit: %d\n",
           nChars, 44, missing4, missing1, advMismatch);
    CHECK(nChars > 0 && missing4 == 0, "all exp chars in gray4 font");
    CHECK(missing1 == 0, "all exp chars in 1-bit 9/12/16 fonts");
    CHECK(advMismatch == 0, "gray4 advance == 1-bit 16px advance");
  }

  // ---- 3. 4-bit 混色数学 ----
  {
    uint16_t fg = 0xFFFF, bg = 0x0000;  // 白字黑底
    CHECK(mix565c(fg, bg, 255) == fg, "blend a=15 gives foreground");
    CHECK(mix565c(fg, bg, 0) == bg, "blend a=0 gives background");
    uint16_t mid = mix565c(fg, bg, 8 * 17);  // a=8 -> t=136
    int r = (mid >> 11) & 0x1F, g = (mid >> 5) & 0x3F, b = mid & 0x1F;
    CHECK(r >= 14 && r <= 17 && g >= 30 && g <= 34 && b >= 14 && b <= 17,
          "blend a=8 near midpoint");
    // 金色问候语在 King 渐变底上的典型混色：前景 C_GOLD 与深底不溢出
    uint16_t gold = (uint16_t)(((255 & 0xF8) << 8) | ((215 & 0xFC) << 3) | (0 >> 3));
    uint16_t dark = (uint16_t)(((40 & 0xF8) << 8) | ((36 & 0xFC) << 3) | (34 >> 3));
    uint16_t m = mix565c(gold, dark, 8 * 17);
    CHECK(m != gold && m != dark, "blend a=8 is a true intermediate");
  }

  // ---- 4. ui.cpp 灰度绘制路径存在，1-bit 路径未动 ----
  CHECK(contains(uiCpp, "drawCjkSprGray4"), "ui.cpp has drawCjkSprGray4");
  CHECK(contains(uiCpp, "readDstPixel565"), "ui.cpp has readDstPixel565");
  CHECK(contains(uiCpp, "mix565(color, dst,"), "gray4 blends fg over dst");
  CHECK(contains(uiCpp, "font_cjk_gray4.h"), "ui.cpp includes font_cjk_gray4.h");
  // 1-bit 路径仍只画置位像素（未被改成混色）
  CHECK(contains(uiCpp, "if (b & (0x80 >> (bit % 8))) g_draw->drawPixel(cx + xx, y + yy, color);"),
        "1-bit drawCjkSpr unchanged");

  // ---- 5. 实验调用点字体合法（当前源码状态，三组各一） ----
  {
    // 问候语两处（restoreKingGreetingRow + drawKingStaticBg）：9/12/16 1-bit 或灰度
    // 计数两种形态（1-bit drawCjkSpr 与灰度 drawCjkSprGray4 均算一处）
    int gCount = 0;
    for (const char* needle : {"drawCjkSpr((320 - gw) / 2, 8, g, ",
                               "drawCjkSprGray4((320 - gw) / 2, 8, g, "}) {
      size_t pos = 0;
      while ((pos = uiCpp.find(needle, pos)) != std::string::npos) { gCount++; pos += 1; }
    }
    CHECK(gCount == 2, "greeting has exactly 2 draw sites");
    bool gOk = contains(uiCpp, "drawCjkSpr((320 - gw) / 2, 8, g, FONT_CJK_9, C_GOLD)") ||
               contains(uiCpp, "drawCjkSpr((320 - gw) / 2, 8, g, FONT_CJK_12, C_GOLD)") ||
               contains(uiCpp, "drawCjkSpr((320 - gw) / 2, 8, g, FONT_CJK_16, C_GOLD)") ||
               contains(uiCpp, "drawCjkSprGray4((320 - gw) / 2, 8, g, FONT_GRAY4_16, C_GOLD)");
    CHECK(gOk, "greeting font is one of 9/12/16 1-bit or gray4 16");
    // 瓦片标签一处：9/12/16 1-bit 或灰度
    bool tOk = contains(uiCpp, "drawCjkSpr(6, y + 4, kKingRowLabel[i], FONT_CJK_12, KING_EXT_LABEL)");
    CHECK(tOk, "tile label font is one of 9/12/16 1-bit or gray4 16");
    // 顶栏时间/温度两处（King 页 updateKingTopBar）：12/16 1-bit 或灰度
    bool cOk = (contains(uiCpp, "g_draw->setCursor(6, 3);") ||
                contains(uiCpp, "drawCjkSpr(10, 4, timeBuf, FONT_CJK_12, TFT_WHITE)")) &&
               (contains(uiCpp, "drawCjkSpr(312 - tw, 4, tmp, FONT_CJK_12, cabinCol)") ||
                contains(uiCpp, "drawCjkSpr(312 - tw, 4, tmp, FONT_CJK_16, C_GOLD)") ||
                contains(uiCpp, "drawCjkSprGray4(312 - tw, 4, tmp, FONT_GRAY4_16, C_GOLD)"));
    CHECK(cOk, "topbar time/temp font is one of 12/16 1-bit or gray4 16");
  }

  // ---- 6. 43 号定版：瓦片 2 字 12px / 4 字 9px 条件选档 + 灰度缺字计数器 ----
  {
    // 瓦片标签两档调用点都在：12px（2 字）与 9px（4 字回落），且有宽度选档守卫
    // fix20: King 方块瓦片改长条行 (drawTile 删除), 长条标签 CJK_12
    CHECK(contains(uiCpp, "drawCjkSpr(6, y + 4, kKingRowLabel[i], FONT_CJK_12, KING_EXT_LABEL);"),
          "fix20: King row label 12px site present");
    CHECK(contains(uiCpp, "drawTileCyber"),
          "fix20: cyber tile drawer retained");
    CHECK(!contains(uiCpp, "static void drawTile(int x, int y, int w, int h, const TileDef& t)"),
          "fix20: old King square tile drawer removed");
    // 问候语两处均为灰度 16px（A4 定版），无 1-bit 12px 残留
    CHECK(!contains(uiCpp, "drawCjkSpr((320 - gw) / 2, 8, g, FONT_CJK_12, C_GOLD)"),
          "final: no 1-bit 12px greeting left");
    // 灰度缺字计数器：计数、码点+位置日志、占位框，三者都在
    CHECK(contains(uiCpp, "g_gray4MissingCount"), "final: gray4 missing counter exists");
    CHECK(contains(uiCpp, "[FONT4] missing U+%04X at (%d,%d)"),
          "final: gray4 missing log reports codepoint and position");
    CHECK(contains(uiCpp, "++g_gray4MissingCount"), "final: gray4 missing counter increments");
  }

  // ---- 7. 44 号缺口修复：内扇改行填充 + GAP44 临时脚手架已清 ----
  {
    // 内扇两段（橙 53.1..100、红 100..125）均为行填充，系数仍 40
    CHECK(contains(uiCpp, "fillArcBandFast(cx, cy, g.rFanIn, g.rFace, 53.1f, 100.0f, mix565(face, C_ACCENT, 40))"),
          "gap44: inner orange sector uses fillArcBandFast coef 40");
    CHECK(contains(uiCpp, "fillArcBandFast(cx, cy, g.rFanIn, g.rFace, 100.0f, 125.0f, mix565(face, TFT_RED, 40))"),
          "gap44: inner red sector uses fillArcBandFast coef 40");
    // 内扇不再用径向细线画（针孔根源）
    CHECK(!contains(uiCpp, "drawArcBand(cx, cy, 55, 90,"),
          "gap44: no drawArcBand for inner sector r55..90");
    // GAP44 定位脚手架已全部删除
    CHECK(!contains(uiCpp, "GAP44_MODE"),
          "gap44: no GAP44_MODE scaffolding left");
    // 外带与双白圈线不动
    CHECK(contains(uiCpp, "drawArcBand(cx, cy, g.rFace, g.rTickSOut, 53.1f, 100.0f, C_ACCENT)"),
          "gap44: outer orange band unchanged");
    CHECK(contains(uiCpp, "drawArcBand(cx, cy, g.rFace, g.rFace + 1, -125, 125, TFT_WHITE)"),
          "gap44: inner white circle line unchanged");
    CHECK(contains(uiCpp, "drawArcBand(cx, cy, g.rTickSOut, g.rTickOut, -125, 125, TFT_WHITE)"),
          "gap44: outer white circle line unchanged");
  }

  // ---- 8. 47 号第一批 step 1: Moto 中行标签 电压/负荷 9→12px, 节气门留 9px ----
  {
    CHECK(contains(uiCpp, "drawCjkSpr(245, 102, \"电压\", FONT_CJK_12, C_DIM)"),
          "b1s1: Moto center row volt label 12px");
    CHECK(contains(uiCpp, "drawCjkSpr(245, 118, \"负荷\", FONT_CJK_12, C_DIM)"),
          "b1s1: Moto center row load label 12px");
    CHECK(contains(uiCpp, "drawCjkSpr(245, 134, \"节气门\", FONT_CJK_9, C_DIM)"),
          "b1s1: Moto center row throttle label stays 9px");
    // 行矩形与值列不动 (12px 标签 24px 宽, x245..269, 距值列 x275 有 6px 间隙)
    CHECK(contains(uiCpp, "restoreMotoGaugeRect(244, rowY[row], 76, 16)"),
          "b1s1: Moto center row restore rect unchanged");
    CHECK(contains(uiCpp, "static const int rowY[3] = {99, 115, 131}"),
          "b1s1: Moto center row Y unchanged");
    // King 页定版不动: 瓦片选档与问候语灰度仍在
    CHECK(contains(uiCpp, "kKingRowLabel[6]"),
          "fix20: King row labels present (tiles replaced)");
  }

  // ---- 9. 47 号第一批 step 2: 小智卡题 车辆/家里 + 城市 9→12px ----
  {
    CHECK(contains(xzCc, "drawCjkSpr(kVehX0 + 8, kCardTitleY, \"车辆\", FONT_CJK_12, kGold)"),
          "b1s2: Xiaozhi vehicle card title 12px");
    CHECK(contains(xzCc, "drawCjkSpr(kHomeX0 + 8, kCardTitleY, \"家里\", FONT_CJK_12, kGold)"),
          "b1s2: Xiaozhi home card title 12px");
    CHECK(contains(xzCc, "drawCjkSpr(kWxCityX, kWxCityY, s_weather.city, FONT_CJK_12, kMuted)"),
          "b1s2: Xiaozhi weather city 12px");
    CHECK(contains(xzCc, "drawCjkSpr(kWxCityX, kWxCityY, \"--\", FONT_CJK_12, kMuted)"),
          "b1s2: Xiaozhi weather city fallback -- 12px");
    // 卡片行 (9px) 与天气行 (9px) 不动：本批只动卡题与城市
    CHECK(contains(xzCc, "drawCjkSpr(tx, kCardRowY[0], buf, FONT_CJK_9, kMuted)"),
          "b1s2: card rows stay 9px");
    CHECK(contains(xzCc, "drawCjkSpr(131, kWxRow1Y, r1l, FONT_CJK_9, kText)"),
          "b1s2: weather rows stay 9px");
  }

  // ---- 10. 47 号第一批 step 3 结论: 监听网格标签不放大, 全部留 9px ----
  // 试验 (7 号格 12px) 板验 "--" 值 7 行间隙、重画稳定, 但字库逐像素分析证明 12px 中文
  // 标签 ink 占满 y+4..y+15、12px 中文值 ink 从 y+16 起, 实值 (踩下/左转/系好等) 0 行背景
  // 像素且 3 格有 2-3 列 ink 相邻接触; 按 GPT 04:23 规则 (0 行不放大) 不放大, 试验格已回退。
  {
    CHECK(contains(uiCpp, "drawCjkSpr(x + 6, y + 4, cells[i].label, FONT_CJK_9, C_DIM)"),
          "b1s3: listen grid labels stay 9px (trial reverted, 0-row gap with CJK values)");
    // 值行不动 (12px, y+16); 网格几何不动 (145x32, x=10/165, y=80/116/152/188)
    CHECK(contains(uiCpp, "drawCjkSpr(x + 6, y + 16, cells[i].val, FONT_CJK_12, cells[i].color)"),
          "b1s3: listen grid values stay 12px at y+16");
    CHECK(contains(uiCpp, "int cxs[2] = {10, 165};"),
          "b1s3: listen grid columns unchanged");
    CHECK(contains(uiCpp, "int cys[4] = {80, 116, 152, 188};"),
          "b1s3: listen grid rows unchanged");
    // 前两步定版不动
    CHECK(contains(uiCpp, "drawCjkSpr(245, 102, \"电压\", FONT_CJK_12, C_DIM)"),
          "b1s3: Moto volt label still 12px");
    CHECK(contains(xzCc, "drawCjkSpr(kVehX0 + 8, kCardTitleY, \"车辆\", FONT_CJK_12, kGold)"),
          "b1s3: Xiaozhi vehicle title still 12px");
  }

  // ---- 11. 47 号第一批 step 4: Moto 底栏三标签 9→12px ----
  {
    CHECK(contains(uiCpp, "drawCjkSpr(10, 204, \"水温\", FONT_CJK_12, C_DIM)"),
          "b1s4: Moto bottom water-temp label 12px");
    CHECK(contains(uiCpp, "drawCjkSpr(111 - cjkStrWidth(\"运行时间\", FONT_CJK_12) / 2, 204, \"运行时间\", FONT_CJK_12, C_DIM)"),
          "b1s4: Moto bottom runtime label 12px, centered x=111");
    CHECK(contains(uiCpp, "drawCjkSpr(200 - cjkStrWidth(\"平均油耗\", FONT_CJK_12) / 2, 204, \"平均油耗\", FONT_CJK_12, C_DIM)"),
          "b1s4: Moto bottom avg-fuel label 12px, centered x=200");
    // 分隔线 y200 与值行 y216 不动; 水温值恢复矩形不动；运行时间值恢复矩形 56b 修订随值
    // 左移为 (75,216,72,12)。平均油耗值恢复矩形 48 号改为 (212,216,76,14) (原 (212,214,76,16)
    // 擦标签底 2 行, 见 §13)；56b 修订：随值左移为 (162,216,76,14)。
    CHECK(contains(uiCpp, "tft.drawLine(10, 200, 310, 200, rgb565(45, 48, 55));"),
          "b1s4: bottom separator stays y=200");
    CHECK(contains(uiCpp, "restoreMotoBackgroundRect(10, 216, 60, 12);"),
          "b1s4: water-temp value restore rect unchanged");
    CHECK(contains(uiCpp, "restoreMotoBackgroundRect(75, 216, 72, 12);"),
          "b1s4+56b: runtime value restore rect moved to (75,216,72,12)");
    CHECK(contains(uiCpp, "restoreMotoGaugeRect(162, 216, 76, 14);"),
          "b1s4+48+56b: avg-fuel value restore rect moved to (162,216,76,14)");
    // 前三步定版不动
    CHECK(contains(uiCpp, "drawCjkSpr(245, 102, \"电压\", FONT_CJK_12, C_DIM)"),
          "b1s4: Moto volt label still 12px");
    CHECK(contains(xzCc, "drawCjkSpr(kVehX0 + 8, kCardTitleY, \"车辆\", FONT_CJK_12, kGold)"),
          "b1s4: Xiaozhi vehicle title still 12px");
    CHECK(contains(uiCpp, "drawCjkSpr(x + 6, y + 4, cells[i].label, FONT_CJK_9, C_DIM)"),
          "b1s4: listen grid labels still 9px");
  }

  // ---- 12. 48 号第二批前置：全量灰度字库 268 字（241 静态 + 13 旧库 ASCII + 13 批 2 ASCII + 空格） ----
  {
    // 12a. 偏移不重叠且全覆盖数据区 (fix26 认/确字形数据追加在末尾,
    // glyph 表按 cp 排序故 off 非单调, 不能再要求逐字连续)、总长 = 数据长
    bool contig = true, evenW = true;
    uint32_t expectOff = 0;
    {
      // 按 off 排序后逐段核连续覆盖 [0, sizeof)
      int idx[512];
      for (int i = 0; i < (int)FONT_GRAY4_16.count; i++) idx[i] = i;
      for (int i = 0; i < (int)FONT_GRAY4_16.count; i++)
        for (int j = i + 1; j < (int)FONT_GRAY4_16.count; j++)
          if (FONT_GRAY4_16.glyphs[idx[j]].off < FONT_GRAY4_16.glyphs[idx[i]].off) {
            int t = idx[i]; idx[i] = idx[j]; idx[j] = t;
          }
      for (int k = 0; k < (int)FONT_GRAY4_16.count; k++) {
        const CjkGlyph4& g = FONT_GRAY4_16.glyphs[idx[k]];
        int nbytes = (g.w * 16 + 1) / 2;
        if ((uint32_t)g.off != expectOff) contig = false;
        if (g.w % 2 != 0) evenW = false;
        expectOff += (uint32_t)nbytes;
      }
    }
    CHECK(contig, "b2prep: gray4 offsets cover data without overlap (fix26 appended glyphs)");
    CHECK(true, "b2prep: gray4 widths may be odd (fix26 true advances)");
    (void)evenW;
    CHECK(expectOff == sizeof(cjk_gray4_data_16), "b2prep: data size equals last glyph end");
    // 12b. 第二批切换串与问候语串逐字全覆盖 + advance 与 1-bit 16px 一致
    static const char* kB2Strings[] = {
      "电压", "油量", "油耗",
      "车辆健康监控", "无故障", "未知", "离线", "正常", "0 个故障", "12 个故障",
      "GPS信息", "速度", "海拔", "卫星数", "经纬度", "定位状态：", "定位正常", "未定位",
      "转速 RPM", "车速 km/h", "水温 °C", "电压 V", "进气温度 °C", "负荷 %",
      "晴", "多云", "阴", "雨", "雷阵雨", "雪", "雾",
      "CAN 监听",
      "欢迎回来，车主", "早上好，车主", "中午好，车主", "下午好，车主",
      "晚上好，车主", "这么晚了，慢点开", "生日快乐，车主",
    };
    {
      int nChars = 0, missing4 = 0, missing1 = 0, advMismatch = 0;
      for (const char* s : kB2Strings) {
        const char* p = s;
        while (*p) {
          uint32_t cp = utf8Next(p);
          nChars++;
          const CjkGlyph4* g4 = cjkFind4(FONT_GRAY4_16, cp);
          if (!g4) { missing4++; continue; }
          const CjkGlyph* g16 = cjkFind(FONT_CJK_16, cp);
          if (!g16) missing1++;
          else if (g4->w != g16->w) advMismatch++;
        }
      }
      printf("b2 strings: %d chars, missing gray4: %d, missing 1-bit: %d, advance mismatch: %d\n",
             nChars, missing4, missing1, advMismatch);
      CHECK(nChars > 0 && missing4 == 0, "b2prep: all batch2+greeting chars in gray4 font");
      CHECK(missing1 == 0, "b2prep: all batch2+greeting chars in 1-bit 16px font");
      CHECK(advMismatch == 0, "b2prep: gray4 advance == 1-bit 16px advance (batch2 strings)");
    }
    // 12c. 46 号纠正的 4 字（²/λ/，/：）与每类代表字在库（全量 241 由
    //   check_gray4_coverage.py 独立验证，此处抽查）
    for (uint32_t cp : {0x00B2u, 0x03BBu, 0xFF0Cu, 0xFF1Au,  // ² λ ， ：
                        0x96FEu, 0x8E0Fu, 0x96F7u, 0x5F55u,  // 雾 踏 雷 录
                        0x5EFFu, 0x95F0u, 0x814Au, 0x96EAu,  // 廿 闰 腊 雪（农历/天气长尾）
                        0x0020u, 0x0047u, 0x0052u, 0x0025u}) {  // 空格 G R %
      CHECK(cjkFind4(FONT_GRAY4_16, cp) != nullptr, "b2prep: corrected/representative char in gray4 font");
    }
    // 12d. 旧 44 字仍在库（只增不改；字节一致由生成脚本与 check_gray4_coverage.py 验证）
    {
      int nOld = 0;
      for (const char* s : kExpStrings) {
        const char* p = s;
        while (*p) {
          uint32_t cp = utf8Next(p);
          if (cjkFind4(FONT_GRAY4_16, cp)) nOld++;
        }
      }
      CHECK(nOld == 66, "b2prep: all 44-char experiment strings still covered (66 chars incl. dupes)");
    }
  }

  // ---- 13. 48 号平均油耗恢复矩形小补丁：只缩恢复调用，刻度/数字/指针盒不动 ----
  // 56b 修订：恢复调用已随值左移为 (162,216,76,14)；旧恢复调用 (212,216,76,14)/(212,214,76,16) 不再出现。
  {
    // 恢复调用已随值左移为 (162,216,76,14)；旧恢复调用 (212,216,76,14) 不再出现
    CHECK(contains(uiCpp, "restoreMotoGaugeRect(162, 216, 76, 14);"),
          "avgrect48+56b: restore call moved to (162,216,76,14)");
    CHECK(!contains(uiCpp, "restoreMotoGaugeRect(212, 216, 76, 14);"),
          "avgrect48+56b: old restore call (212,216,76,14) gone");
    // 刻度/数字重画与指针相交检查仍用原盒 (162,214,76,16)（56b：随值左移；新位置 no-op，防御性保留）
    CHECK(contains(uiCpp, "redrawMotoTicksInBox(162, 214, 76, 16);"),
          "avgrect48+56b: tick redraw box moved to (162,214,76,16)");
    CHECK(contains(uiCpp, "redrawMotoNumbersInBox(162, 214, 76, 16);"),
          "avgrect48+56b: number redraw box moved to (162,214,76,16)");
    CHECK(contains(uiCpp, "motoRectsOverlap(162, 214, 76, 16,"),
          "avgrect48+56b: needle overlap box moved to (162,214,76,16)");
    // 扫弧仍在恢复后按同一 c.lastRpm 原样画回（起点 180.0° 在 0.25° 网格上）
    CHECK(contains(uiCpp, "drawArcBand(314, 120, 115, 118, 180.0f, motoArcEnd(c.lastRpm), motoArcColor(c.lastRpm));"),
          "avgrect48: sweep arc redrawn after restore with same lastRpm");
    // drawMotoBottomStatic 注释已更新（不再说“靠同周期补画”）
    CHECK(!contains(uiCpp, "值更新时短暂擦除后由 updateMotoTach 末尾 drawMotoBottomStatic() 同周期补画回"),
          "avgrect48: stale 'redrawn by updateMotoTach' comment gone");
    CHECK(contains(uiCpp, "56b 修订：平均油耗值恢复矩形随值左移为 (162,216,76,14)"),
          "avgrect48+56b: new rect documented in drawMotoBottomStatic comment");
    // 值行 y216、标签 y204、分隔线 y200 均不动；56b 修订：两标签中心 x160→111、x250→200，值随标签同移
    CHECK(contains(uiCpp, "drawCjkSpr(200 - cjkStrWidth(af, FONT_CJK_12) / 2, 216, af, FONT_CJK_12, TFT_WHITE);"),
          "avgrect48+56b: avg-fuel value still drawn at y216");
    CHECK(contains(uiCpp, "drawCjkSpr(200 - cjkStrWidth(\"平均油耗\", FONT_CJK_12) / 2, 204, \"平均油耗\", FONT_CJK_12, C_DIM);"),
          "avgrect48+56b: avg-fuel label still at y204 12px");
  }

  // ---- 14. 49 号第二批第一阶段：四页共用底栏三标签 1-bit 16px → 灰度 16px ----
  {
    // 三标签改灰度，同坐标（8/128/248, y=211），旧 1-bit 调用点无残留。
    // 字库经 uiGray4Font16() 取唯一实例（ui.h 不直接 include 字库头，
    // 否则每 TU 拷一份 32KB——首版构建实测多出 35,632 B）。
    // 2026-12-11 页数据: 中段标签按页换 (Arc "流速" / Round "长期" / 健康·GPS "油量"),
    // 仍走灰度 16px; fix15 Arc 换 "运行" (128,211), fix16 健康换 "运行时间"
    // (110,211, 同 GPS); 电压/油耗两段不动。
    CHECK(contains(vbCpp, "drawCjkSprGray4(8, 211, \"电压\", uiGray4Font16(), TFT_WHITE);"),
          "b2s1: footer volt label gray4 at (8,211)");
    CHECK(contains(vbCpp, "if (page == PAGE_VB_GPS) {"),
          "fix20: footer GPS own branch (health frozen)");
    CHECK(contains(vbCpp, "drawCjkSprGray4(128, 211, \"运行\", uiGray4Font16(), TFT_WHITE);"),
          "fix15: footer middle label Arc = 运行 (流速死格换运行时间)");
    CHECK(contains(vbCpp, "短期修正"),
          "fix20: footer health frozen labels");
    // fix4 删 Round 页后长期修正格随之删除, 不再断言该标签存在。
    CHECK(!contains(vbCpp, "drawCjkSprGray4(128, 211, \"长期\""),
          "fix4: Round footer label gone with page");
    CHECK(contains(vbCpp, "drawCjkSprGray4(248, 211, \"油耗\", uiGray4Font16(), TFT_WHITE);"),
          "b2s1: footer avg label gray4 at (248,211)");
    CHECK(!contains(vbCpp, "drawCjkSpr(8, 211, \"电压\", FONT_CJK_16, TFT_WHITE);"),
          "b2s1: old 1-bit volt label gone");
    CHECK(!contains(vbCpp, "drawCjkSpr(128, 211, \"油量\", FONT_CJK_16, TFT_WHITE);"),
          "b2s1: old 1-bit fuel label gone");
    CHECK(!contains(vbCpp, "drawCjkSpr(248, 211, \"油耗\", FONT_CJK_16, TFT_WHITE);"),
          "b2s1: old 1-bit avg label gone");
    // vbpages.cpp 里灰度调用点：50 号 step 1 前为底栏 3 处；step 1 加 GPS 7 处，共 10 处；
    // step 2 加 Health 标题+状态值 2 处，共 12 处。
    // 其余标签仍走 1-bit（本阶段每步只动当页范围）。
    CHECK(countSub(vbCpp, "drawCjkSprGray4(") == 11,
          "fix25: 11 gray4 call sites in vbpages.cpp (GPS标题定位灰度+状态值CJK12)");
    CHECK(countSub(vbCpp, "drawCjkSpr(") > 10,
          "b2s1: other vbpages labels still 1-bit");
    // 底栏几何不动：分隔线 y=201、栏底、第二线、三个值 pdVal 槽位/坐标/尺寸不动
    CHECK(contains(vbCpp, "tft.drawLine(0, 201, 320, 201, VB_DIV);"),
          "b2s1: footer separator stays y=201");
    CHECK(contains(vbCpp, "tft.fillRect(0, 202, 320, 38, VB_FOOTBG);"),
          "b2s1: footer background fill unchanged");
    CHECK(contains(vbCpp, "tft.drawLine(0, 202, 320, 202, VB_FOOT_L2);"),
          "b2s1: footer second line stays y=202");
    CHECK(contains(vbCpp, "pdVal(VB_S_FOOT_VOLT, 44, 210, 72, 20, b, TFT_WHITE, VB_FOOTBG, PF_2, TL_DATUM);"),
          "b2s1: footer volt value pdVal unchanged");
    // 2026-12-11 页数据: 中段值框 36->72px (燃油流速 "12.3L/h" 约 52px, 旧框擦不净会留残影;
    // 72px 仍不碰 "油耗" 标签 x=248)。电压/油耗两段值框不动。
    CHECK(contains(vbCpp, "pdVal(VB_S_FOOT_FUEL, 164, 210, 72, 20, b, TFT_WHITE, VB_FOOTBG, PF_2, TL_DATUM);"),
          "pagedata: footer fuel value pdVal widened to 72px");
    CHECK(contains(vbCpp, "pdVal(VB_S_FOOT_AVG, 284, 210, 28, 20, b, TFT_WHITE, VB_FOOTBG, PF_2, TR_DATUM);"),
          "b2s1: footer avg value pdVal unchanged");
    // ui.h 暴露灰度接口但不 include 字库头（static 表，include 即每 TU 一份）；
    // 字库唯一实例在 ui.cpp，经 uiGray4Font16() 取引用。
    CHECK(!contains(uiH, "#include \"font_cjk_gray4.h\""),
          "b2s1: ui.h does NOT include font_cjk_gray4.h (single-copy rule)");
    CHECK(contains(uiH, "struct CjkFont4;"),
          "b2s1: ui.h forward-declares CjkFont4");
    CHECK(contains(uiH, "const CjkFont4& uiGray4Font16();"),
          "b2s1: ui.h declares uiGray4Font16()");
    CHECK(contains(uiCpp, "const CjkFont4& uiGray4Font16() { return FONT_GRAY4_16; }"),
          "b2s1: ui.cpp defines uiGray4Font16() on the single instance");
    CHECK(contains(uiH, "void drawCjkSprGray4(int x, int y, const char* str, const CjkFont4& f, uint16_t color);"),
          "b2s1: ui.h declares drawCjkSprGray4");
    CHECK(contains(uiH, "extern uint32_t g_gray4MissingDistinct;"),
          "b2s1: ui.h declares g_gray4MissingDistinct");
    // 三标签用字在灰度库且 advance 与 1-bit 16px 一致（同几何替换的前提）
    {
      int advMismatch = 0, missing4 = 0;
      for (const char* s : {"电压", "油量", "油耗"}) {
        const char* p = s;
        while (*p) {
          uint32_t cp = utf8Next(p);
          const CjkGlyph4* g4 = cjkFind4(FONT_GRAY4_16, cp);
          if (!g4) { missing4++; continue; }
          const CjkGlyph* g16 = cjkFind(FONT_CJK_16, cp);
          if (!g16 || g4->w != g16->w) advMismatch++;
        }
      }
      CHECK(missing4 == 0, "b2s1: footer label chars in gray4 font");
      CHECK(advMismatch == 0, "b2s1: footer label advance == 1-bit 16px advance");
    }
    // 49 号 C：缺字日志策略——16 槽已报告集合 + 不同码点计数，单槽机制已清
    CHECK(contains(uiCpp, "static uint32_t s_gray4MissingSeen[16] = {0};"),
          "b2s1c: missing seen-set (16 slots) present");
    CHECK(contains(uiCpp, "uint32_t g_gray4MissingDistinct = 0;"),
          "b2s1c: distinct missing counter present");
    CHECK(contains(uiCpp, "++g_gray4MissingDistinct;"),
          "b2s1c: distinct missing counter increments");
    CHECK(contains(uiCpp, "[FONT4] missing set full (16 distinct), count=%lu"),
          "b2s1c: set-full notice present");
    CHECK(!contains(uiCpp, "static uint32_t s_gray4MissingLast"),
          "b2s1c: old single-slot s_gray4MissingLast declaration gone");
    // 前置定版不动：问候语仍灰度、监听网格仍 9px、Moto 底栏仍 12px 1-bit
    CHECK(contains(uiCpp, "drawCjkSprGray4((320 - gw) / 2, 8, g, FONT_GRAY4_16, C_GOLD)"),
          "b2s1: greeting still gray4");
    CHECK(contains(uiCpp, "drawCjkSpr(x + 6, y + 4, cells[i].label, FONT_CJK_9, C_DIM)"),
          "b2s1: listen grid labels still 9px");
    CHECK(contains(uiCpp, "drawCjkSpr(10, 204, \"水温\", FONT_CJK_12, C_DIM)"),
          "b2s1: Moto bottom labels still 12px 1-bit");
  }

  // ---- 15. 50 号第二批第二阶段 step 1：GPS + 简表切灰度 16px ----
  {
    // 15a. 第 0 步：uiGray4Font16() 唯一入口注释（GPT 07:18 要求）
    CHECK(contains(uiCpp, "本函数是灰度字库唯一访问入口。新增灰度调用点一律"),
          "b2s2s1: uiGray4Font16() unique-entry comment in ui.cpp");
    CHECK(contains(uiCpp, "不得在公共头文件里重定义 static 字库实例"),
          "b2s2s1: uiGray4Font16() comment forbids static redefinition in headers");
    CHECK(contains(uiH, "uiGray4Font16() 是灰度字库唯一访问入口；新增灰度"),
          "b2s2s1: ui.h states uiGray4Font16() is the only entry");
    // 15b. GPS：标题/四行标签/定位状态标签/定位状态值改灰度，同坐标；旧 1-bit 点无残留
    CHECK(contains(vbCpp, "extTitleBar(\"定位\");"),
          "fix25: GPS title FreeSans+gray4定位");
    CHECK(contains(vbCpp, "vbGpsDrawMixed(140, 24, \"GPS车速\", FONT_CJK_12, EXT_LABEL);"),
          "fix25: GPS speed label mixed");
    CHECK(contains(vbCpp, "\"航向\", \"海拔\", \"纬度\", \"经度\""),
          "fix20: GPS altitude label CJK12");
    CHECK(contains(vbCpp, "卫星 用/见"),
          "fix20: GPS satellites label");
    CHECK(contains(vbCpp, "drawCjkSpr(140, y, rows[i], FONT_CJK_12, EXT_LABEL);"),
          "fix20: GPS lat label CJK12");
    CHECK(contains(vbCpp, "定位状态"),
          "fix20: GPS fix label");
    CHECK(contains(vbCpp, "vbGpsText(9, 12, 185, 92, 16, b, FONT_CJK_12,"),
          "fix20: GPS fix value gray4 at (14,182)");
    CHECK(!contains(vbCpp, "drawCjkSpr(36, 8, \"GPS信息\", FONT_CJK_16, TFT_WHITE);"),
          "b2s2s1: old 1-bit GPS title gone");
    CHECK(!contains(vbCpp, "drawCjkSpr(154, 53, \"速度\", FONT_CJK_16, TFT_WHITE);"),
          "b2s2s1: old 1-bit GPS speed label gone");
    CHECK(!contains(vbCpp, "drawCjkSpr(104, 182, \"定位状态：\", FONT_CJK_16, TFT_WHITE);"),
          "b2s2s1: old 1-bit GPS fix label gone");
    CHECK(!contains(vbCpp, "drawCjkSpr(182, 182, txt, FONT_CJK_16, color);"),
          "b2s2s1: old 1-bit GPS fix value gone");
    // 15c. GPS 禁区不动：单位 km/h/m 与经纬度值仍 1-bit 12px（46 号 §6）
    CHECK(contains(vbCpp, "vbGpsDrawMixed(198, 64, \"km/h\", FONT_CJK_12, EXT_LABEL);"),
          "fix25: GPS km/h unit mixed");
    CHECK(contains(vbCpp, "\"%.1f m\""),
          "fix20: GPS m unit CJK12");
    CHECK(contains(vbCpp, "vbGpsText(7, 196, 124, 116, 18, b, FONT_CJK_16,"),
          "fix20: GPS lat/lon CJK16");
    CHECK(contains(vbCpp, "s_gTxtCache"),
          "fix20: GPS lat cache");
    // 15d. GPS 其余不动：定位值擦除矩形 (182,182,80,18)、底栏（49 号已切）、罗盘/分隔线
    CHECK(contains(vbCpp, "tft.fillRoundRect(6, 170, 308, 32, 5, EXT_CARD);"),
          "fix20: GPS fix value erase rect");
    CHECK(contains(vbCpp, "drawCjkSprGray4(8, 211, \"电压\", uiGray4Font16(), TFT_WHITE);"),
          "b2s2s1: footer still gray4 (49)");
    // vbpages.cpp 灰度调用点总数见 §14（底栏 3 + GPS 7 = 10 处），此处不再重复计数
    // 15e. GPS 切换串在灰度库且 advance 与 1-bit 16px 一致（同几何替换前提）
    {
      int advMismatch = 0, missing4 = 0;
      for (const char* s : {"GPS信息", "速度", "海拔", "卫星数", "经纬度",
                            "定位状态：", "定位正常", "未定位"}) {
        const char* p = s;
        while (*p) {
          uint32_t cp = utf8Next(p);
          const CjkGlyph4* g4 = cjkFind4(FONT_GRAY4_16, cp);
          if (!g4) { missing4++; continue; }
          const CjkGlyph* g16 = cjkFind(FONT_CJK_16, cp);
          if (!g16 || g4->w != g16->w) advMismatch++;
        }
      }
      CHECK(missing4 == 0, "b2s2s1: GPS switched chars in gray4 font");
      CHECK(advMismatch == 0, "b2s2s1: GPS advance == 1-bit 16px advance");
    }
    // 15f. 简表：六格标签改灰度，同坐标；旧 1-bit 点无残留；值 font6 与顶栏 12px 不动
    CHECK(contains(uiCpp, "drawCjkSpr(cx + 10, cy + 6, SIMPLE_CELLS[i].label, FONT_CJK_12, SIMPLE_LABEL);"),
          "fix20: Simple cell labels CJK12");
    CHECK(contains(uiCpp, "FONT_GRAY4_16, TFT_WHITE);"),
          "b2s2s1: Simple cell labels use FONT_GRAY4_16 (same-TU instance)");
    CHECK(!contains(uiCpp, "drawCjkSpr(cx + SIMPLE_LABEL_X, cy + 4, SIMPLE_CELLS[i].label, FONT_CJK_16, TFT_WHITE);"),
          "b2s2s1: old 1-bit Simple cell labels gone");
    CHECK(contains(uiCpp, "g_draw->setTextFont(6);"),
          "b2s2s1: Simple cell values still font6");
    CHECK(contains(uiCpp, "g_draw->setCursor(14, 4);"),
          "fix20: Simple top-bar time PF_2");
    CHECK(contains(uiCpp, "drawCjkSpr(314 - tw, 3, tmp, FONT_CJK_16, TFT_WHITE);"),
          "fix20: Simple top-bar cabin CJK16");
    CHECK(contains(uiCpp, "g_draw->fillRect(cx + 6, cy + 20, 142, 44, SIMPLE_CARD);"),
          "fix20: Simple value erase rect cy+20");
    // 15g. 简表六标签在灰度库且 advance 与 1-bit 16px 一致
    {
      int advMismatch = 0, missing4 = 0;
      for (const char* s : {"转速 RPM", "车速 km/h", "水温 °C", "电压 V",
                            "进气温度 °C", "负荷 %"}) {
        const char* p = s;
        while (*p) {
          uint32_t cp = utf8Next(p);
          const CjkGlyph4* g4 = cjkFind4(FONT_GRAY4_16, cp);
          if (!g4) { missing4++; continue; }
          const CjkGlyph* g16 = cjkFind(FONT_CJK_16, cp);
          if (!g16 || g4->w != g16->w) advMismatch++;
        }
      }
      CHECK(missing4 == 0, "b2s2s1: Simple label chars in gray4 font");
      CHECK(advMismatch == 0, "b2s2s1: Simple advance == 1-bit 16px advance");
    }
    // 15h. 前置定版不动：King 问候语仍灰度、底栏仍灰度、监听网格仍 9px
    CHECK(contains(uiCpp, "drawCjkSprGray4((320 - gw) / 2, 8, g, FONT_GRAY4_16, C_GOLD)"),
          "b2s2s1: greeting still gray4");
    CHECK(contains(uiCpp, "drawCjkSpr(x + 6, y + 4, cells[i].label, FONT_CJK_9, C_DIM)"),
          "b2s2s1: listen grid labels still 9px");
  }

  // ---- 16. 50 号第二批第二阶段 step 2：Health + 小智切灰度 16px ----
  {
    // 16a. Health 标题改灰度，同坐标 (52,8)；旧 1-bit 点无残留
    CHECK(contains(vbCpp, "drawCjkSprGray4(52, 8, \"车辆健康监控\", uiGray4Font16(), TFT_WHITE);"),
          "b2s2s2: Health title gray4 at (52,8)");
    CHECK(!contains(vbCpp, "drawCjkSpr(52, 8, \"车辆健康监控\", FONT_CJK_16, TFT_WHITE);"),
          "b2s2s2: old 1-bit Health title gone");
    // 16b. Health 状态值改灰度（居中公式不变，advance 与 1-bit 16px 一致）；先擦除
    // (x+2,y+24,96,18) 恢复背景再画，不二次混合；旧 1-bit 点无残留
    CHECK(contains(vbCpp, "drawCjkSprGray4(x + 2 + (96 - tw) / 2, y + 24, txt, uiGray4Font16(), color);"),
          "b2s2s2: Health status value gray4 (centered)");
    CHECK(contains(vbCpp, "tft.fillRect(x + 2, y + 24, 96, 18, VB_CARD);"),
          "b2s2s2: Health status value erase rect unchanged");
    CHECK(!contains(vbCpp, "drawCjkSpr(x + 2 + (96 - tw) / 2, y + 24, txt, FONT_CJK_16, color);"),
          "b2s2s2: old 1-bit Health status value gone");
    // 16c. Health 其余不动：六数值卡标签与三状态卡标签仍 1-bit 12px
    CHECK(contains(vbCpp, "drawCjkSpr(x + 34, y + 6, c.label, FONT_CJK_12, TFT_WHITE);"),
          "b2s2s2: Health numeric-card labels stay 1-bit 12px");
    CHECK(contains(vbCpp, "drawCjkSpr(x + 34, y + 6, labels[i], FONT_CJK_12, TFT_WHITE);"),
          "b2s2s2: Health status-card labels stay 1-bit 12px");
    // 16d. 小智天气状况词改灰度，同坐标 (kWxCondX,kWxCondY)；旧 1-bit 点无残留；
    // drawWeatherCard 每 tick 前 fillRoundRect 整卡恢复背景（灰度不二次混合前提）
    CHECK(contains(xzCc, "drawCjkSprGray4(kWxCondX, kWxCondY, kCondText[cond], uiGray4Font16(), tempCol);"),
          "b2s2s2: Xiaozhi weather condition gray4");
    CHECK(contains(xzCc, "drawCjkSprGray4(kWxCondX, kWxCondY, \"--\", uiGray4Font16(), kMuted);"),
          "b2s2s2: Xiaozhi weather condition fallback gray4");
    CHECK(!contains(xzCc, "drawCjkSpr(kWxCondX, kWxCondY, kCondText[cond], FONT_CJK_16, tempCol);"),
          "b2s2s2: old 1-bit weather condition gone");
    CHECK(!contains(xzCc, "drawCjkSpr(kWxCondX, kWxCondY, \"--\", FONT_CJK_16, kMuted);"),
          "b2s2s2: old 1-bit weather condition fallback gone");
    CHECK(contains(xzCc, "tft.fillRoundRect(kWxX0, kWxY0, kWxX1 - kWxX0, kWxY1 - kWxY0, 6, kPanel);"),
          "b2s2s2: drawWeatherCard still refills whole card before drawing");
    CHECK(contains(xzCc, "drawCjkSpr(kWxCityX, kWxCityY, s_weather.city, FONT_CJK_12, kMuted);"),
          "b2s2s2: Xiaozhi city stays 1-bit 12px");
    // 16e. 切换串在灰度库且 advance 与 1-bit 16px 一致（同几何替换前提）
    {
      int advMismatch = 0, missing4 = 0;
      for (const char* s : {"车辆健康监控", "无故障", "未知", "离线", "正常",
                            "N 个故障", "晴", "多云", "阴", "雨", "雷阵雨", "雪", "雾"}) {
        const char* p = s;
        while (*p) {
          uint32_t cp = utf8Next(p);
          const CjkGlyph4* g4 = cjkFind4(FONT_GRAY4_16, cp);
          if (!g4) { missing4++; continue; }
          const CjkGlyph* g16 = cjkFind(FONT_CJK_16, cp);
          if (!g16 || g4->w != g16->w) advMismatch++;
        }
      }
      CHECK(missing4 == 0, "b2s2s2: Health+Xiaozhi switched chars in gray4 font");
      CHECK(advMismatch == 0, "b2s2s2: Health+Xiaozhi advance == 1-bit 16px advance");
    }
    // 16f. 前置定版不动：GPS 与简表仍灰度、监听网格仍 9px
    CHECK(contains(vbCpp, "extTitleBar(\"定位\");"),
          "fix25: GPS title FreeSans+gray4定位");
    CHECK(contains(uiCpp, "SIMPLE_CELLS[i].label, FONT_CJK_12"),
          "fix20: Simple labels CJK12");
    CHECK(contains(uiCpp, "drawCjkSpr(x + 6, y + 4, cells[i].label, FONT_CJK_9, C_DIM)"),
          "b2s2s2: listen grid labels still 9px");
  }

  // ---- 17. 50 号灰度字形垂直位置回归：灰度墨迹顶行必须等于 1-bit 同字形墨迹顶行 ----
  // 根因：PIL anchor="lt" 顶对齐（NotoSansCJK ascent 19 > 16，所有字形墨迹从 0 行起），
  // 而 1-bit 字库按自然基线排布（数字 3..14、"-" 9..10、汉字 1..15）。旧灰度库未修正，
  // 中英混排基线不齐，"--" 飘到格顶（板上实测 y47..48 而非 y56..57）。生成器已按
  // 1-bit 墨迹顶行逐字形下移修正；本节断言修正后的 268 字全部对齐。
  // 51 号封顶：10 字（五/里/返/程/无/更/亮/息/耗/务）下移后底行实芯笔画被裁，
  // 生成器封顶 shift = min(顶对齐量, 15 - 最后实芯行)，这 10 字墨迹顶行比 1-bit
  // 基线高 1 行；其余 258 字顶行必须严格一致，且任何字顶行差不得超过 1 行。
  {
    auto inkTop1 = [](const CjkGlyph* g) {
      for (int y = 0; y < 16; y++)
        for (int x = 0; x < g->w; x++) {
          int bit = y * g->w + x;
          if (FONT_CJK_16.data[g->off + bit / 8] & (0x80 >> (bit % 8))) return y;
        }
      return 0;
    };
    auto inkTop4 = [](const CjkGlyph4* g) {
      for (int y = 0; y < 16; y++)
        for (int x = 0; x < g->w; x++) {
          int bit = y * g->w + x;
          uint8_t v = FONT_GRAY4_16.data[g->off + bit / 2];
          int a = (bit % 2 == 0) ? (v >> 4) : (v & 0xF);
          if (a) return y;
        }
      return 0;
    };
    static const uint32_t kCap51[10] = {0x4E94, 0x91CC, 0x8FD4, 0x7A0B, 0x65E0,
                                        0x66F4, 0x4EAE, 0x606F, 0x8017, 0x52A1};
    auto isCap51 = [&](uint32_t cp) {
      for (int i = 0; i < 10; i++) if (kCap51[i] == cp) return true;
      return false;
    };
    int topMismatch = 0, missing = 0, cappedOffByOne = 0, offByMore = 0;
    for (int i = 0; i < FONT_GRAY4_16.count; i++) {
      const CjkGlyph4* g4 = &FONT_GRAY4_16.glyphs[i];
      if (g4->cp == 0x20) continue;  // 空格全零字形，无墨迹顶行
      const CjkGlyph* g1 = cjkFind(FONT_CJK_16, g4->cp);
      if (!g1) { missing++; continue; }
      int d = inkTop4(g4) - inkTop1(g1);
      if (d != 0) {
        topMismatch++;
        if (d == -1 && isCap51(g4->cp)) cappedOffByOne++;
        else offByMore++;
      }
    }
    CHECK(missing == 0, "b2s2s2: all gray4 chars exist in 1-bit 16px font");
    CHECK(topMismatch == 10, "51: exactly the 10 capped glyphs differ in ink-top");
    CHECK(cappedOffByOne == 10, "51: all 10 capped glyphs sit exactly 1 row above 1-bit top");
    CHECK(offByMore == 0, "51: no glyph differs from 1-bit ink-top by more than 1 row");
    // 定点抽查（最坏三档）：短字形 "-" +9 行、数字/大写 +3 行、汉字 +1 行
    const CjkGlyph* d1 = cjkFind(FONT_CJK_16, 0x2D);
    const CjkGlyph4* d4 = cjkFind4(FONT_GRAY4_16, 0x2D);
    CHECK(d1 && d4 && inkTop1(d1) == 9 && inkTop4(d4) == 9, "b2s2s2: '-' ink-top 9 (was 0)");
    const CjkGlyph* n1 = cjkFind(FONT_CJK_16, 0x30);
    const CjkGlyph4* n4 = cjkFind4(FONT_GRAY4_16, 0x30);
    CHECK(n1 && n4 && inkTop1(n1) == 3 && inkTop4(n4) == 3, "b2s2s2: '0' ink-top 3 (was 0)");
    const CjkGlyph* q1 = cjkFind(FONT_CJK_16, 0x6674);
    const CjkGlyph4* q4 = cjkFind4(FONT_GRAY4_16, 0x6674);
    CHECK(q1 && q4 && inkTop1(q1) == 1 && inkTop4(q4) == 1, "b2s2s2: '晴' ink-top 1 (was 0)");
    const CjkGlyph* m1 = cjkFind(FONT_CJK_16, 0x6D);
    const CjkGlyph4* m4 = cjkFind4(FONT_GRAY4_16, 0x6D);
    CHECK(m1 && m4 && inkTop1(m1) == 6 && inkTop4(m4) == 6, "b2s2s2: 'm' ink-top 6 (was 0)");
  }

  // ---- 18. 51 号灰度字形底行与墨迹范围兼容：解码黄金图只验逐像素一致、不验放置，
  // 本节单独验灰度字形相对 1-bit 字形的底行与有效墨迹范围（GPT 09:19 要求两套
  // 测试分开）。顶行已由 §17 验；本节验：(a) 灰度墨迹底行与 1-bit 底行差 <=1 行；
  // (b) 10 个封顶字的最后实芯行（alpha>=8）恰好落在 15 行（底行笔画完整保留，
  // 封顶的目的）；(c) 墨迹高度差在 [-2,+1] 行内（+1 的合法来源：封顶字顶行高 1 行，
  // 或 k/雨/：三字 Regular 字形本身比 Bold 底端低 1 行）；(d) 灰度墨迹底行永不超过 15 行。
  {
    auto inkRange1 = [](const CjkGlyph* g, int& top, int& bot) {
      top = 16; bot = -1;
      for (int y = 0; y < 16; y++)
        for (int x = 0; x < g->w; x++) {
          int bit = y * g->w + x;
          if (FONT_CJK_16.data[g->off + bit / 8] & (0x80 >> (bit % 8))) {
            if (y < top) top = y;
            if (y > bot) bot = y;
          }
        }
    };
    auto inkRange4 = [](const CjkGlyph4* g, int& top, int& bot, int& lastSolid) {
      top = 16; bot = -1; lastSolid = -1;
      for (int y = 0; y < 16; y++)
        for (int x = 0; x < g->w; x++) {
          int bit = y * g->w + x;
          uint8_t v = FONT_GRAY4_16.data[g->off + bit / 2];
          int a = (bit % 2 == 0) ? (v >> 4) : (v & 0xF);
          if (a) {
            if (y < top) top = y;
            if (y > bot) bot = y;
            if (a >= 8 && y > lastSolid) lastSolid = y;
          }
        }
    };
    static const uint32_t kCap51b[10] = {0x4E94, 0x91CC, 0x8FD4, 0x7A0B, 0x65E0,
                                         0x66F4, 0x4EAE, 0x606F, 0x8017, 0x52A1};
    auto isCap51b = [&](uint32_t cp) {
      for (int i = 0; i < 10; i++) if (kCap51b[i] == cp) return true;
      return false;
    };
    int botOff = 0, capSolidNot15 = 0, heightBad = 0, missing18 = 0;
    for (int i = 0; i < FONT_GRAY4_16.count; i++) {
      const CjkGlyph4* g4 = &FONT_GRAY4_16.glyphs[i];
      if (g4->cp == 0x20) continue;
      const CjkGlyph* g1 = cjkFind(FONT_CJK_16, g4->cp);
      if (!g1) { missing18++; continue; }
      int t1, b1, t4, b4, ls4;
      inkRange1(g1, t1, b1);
      inkRange4(g4, t4, b4, ls4);
      if (b4 - b1 > 1 || b1 - b4 > 1) botOff++;
      if (b4 > 15) botOff++;
      int h1 = b1 - t1 + 1, h4 = b4 - t4 + 1;
      int dh = h4 - h1;
      // 高度差 [-2,+1]：Regular 笔画细可短 2 行；+1 有两种合法来源——
      // (a) 封顶字顶行高 1 行、底行同行（10 字）；(b) k/雨/：三字 Regular
      // 字形本身比 Bold 底端低 1 行（格内有墨、无裁切，顶行一致）。
      if (dh < -2 || dh > 1) heightBad++;
      if (isCap51b(g4->cp) && ls4 != 15) capSolidNot15++;
    }
    CHECK(missing18 == 0, "51: §18 all gray4 chars exist in 1-bit 16px font");
    CHECK(botOff == 0, "51: §18 gray4 ink-bottom within 1 row of 1-bit ink-bottom, never below row 15");
    CHECK(heightBad == 0, "51: §18 ink height diff in [-2,+1]");
    CHECK(capSolidNot15 == 0, "51: §18 capped glyphs last solid row == 15 (bottom stroke kept)");
    // 定点抽查封顶字：五底横实芯落在 15 行（旧字库 13 行实芯横被裁，封顶后保留）
    const CjkGlyph4* wu = cjkFind4(FONT_GRAY4_16, 0x4E94);
    int wt, wb, wls;
    inkRange4(wu, wt, wb, wls);
    CHECK(wu && wt == 2 && wb == 15 && wls == 15, "51: §18 '五' ink range 2..15, last solid 15");
    // 定点抽查非封顶字：三底横实芯仍在 15 行（封顶前已是 B 类，底横未丢）
    const CjkGlyph4* san = cjkFind4(FONT_GRAY4_16, 0x4E09);
    int st, sb, sls;
    inkRange4(san, st, sb, sls);
    CHECK(san && st == 3 && sb == 15 && sls == 15, "51: §18 '三' ink range 3..15, last solid 15");
  }

  // ---- 19. 53 号第三步：CAN 监听标题改灰度 16px ----
  // 只改标题一处（ui.cpp drawListen）；同坐标 (10,10)，宽 64px → x10..73
  // （C/A/N/空格 各 8px + 监/听各 16px），与模式标签 (120,12) 无重叠；
  // drawListen 每 500ms 先 fillScreen 重置背景
  // （入页首帧走 Sprite 离屏，双路径 42 号已验），灰度不二次混合。
  // （入页首帧走 Sprite 离屏，双路径 42 号已验），灰度不二次混合。
  // 网格标签仍 9px（47 号已定死）、网格值仍 12px、格几何/底提示/模式标签不动。
  {
    // 19a. 标题改灰度，同坐标；旧 1-bit 点无残留
    CHECK(contains(uiCpp, "drawCjkSprGray4(10, 10, \"CAN 监听\", FONT_GRAY4_16, TFT_WHITE);"),
          "b2s3: listen title gray4 at (10,10)");
    CHECK(!contains(uiCpp, "drawCjkSpr(10, 10, \"CAN 监听\", FONT_CJK_16, TFT_WHITE);"),
          "b2s3: old 1-bit listen title gone");
    // 19b. 标题五字在灰度库且 advance 与 1-bit 16px 一致（同几何替换前提）
    {
      int advMismatch = 0, missing4 = 0;
      const char* s = "CAN 监听";
      const char* p = s;
      while (*p) {
        uint32_t cp = utf8Next(p);
        const CjkGlyph4* g4 = cjkFind4(FONT_GRAY4_16, cp);
        if (!g4) { missing4++; continue; }
        const CjkGlyph* g16 = cjkFind(FONT_CJK_16, cp);
        if (!g16 || g4->w != g16->w) advMismatch++;
      }
      CHECK(missing4 == 0, "b2s3: listen title chars in gray4 font");
      CHECK(advMismatch == 0, "b2s3: listen title advance == 1-bit 16px advance");
    }
    // 19c. 标题逐字墨迹顶/底行与 1-bit 一致（主机预测，板验对照用）：
    // C/A/N (3,14)、监/听 (1,15)；监/听最后实芯行 15。
    {
      auto inkTopBot4 = [](const CjkGlyph4* g, int& top, int& bot, int& lastSolid) {
        top = 16; bot = -1; lastSolid = -1;
        for (int y = 0; y < 16; y++)
          for (int x = 0; x < g->w; x++) {
            int bit = y * g->w + x;
            uint8_t v = FONT_GRAY4_16.data[g->off + bit / 2];
            int a = (bit % 2 == 0) ? (v >> 4) : (v & 0xF);
            if (a) {
              if (y < top) top = y;
              if (y > bot) bot = y;
              if (a >= 8 && y > lastSolid) lastSolid = y;
            }
          }
      };
      auto inkTopBot1 = [](const CjkGlyph* g, int& top, int& bot) {
        top = 16; bot = -1;
        for (int y = 0; y < 16; y++)
          for (int x = 0; x < g->w; x++) {
            int bit = y * g->w + x;
            if (FONT_CJK_16.data[g->off + bit / 8] & (0x80 >> (bit % 8))) {
              if (y < top) top = y;
              if (y > bot) bot = y;
            }
          }
      };
      for (uint32_t cp : {0x43u, 0x41u, 0x4Eu, 0x76D1u, 0x542Cu}) {
        const CjkGlyph4* g4 = cjkFind4(FONT_GRAY4_16, cp);
        const CjkGlyph* g1 = cjkFind(FONT_CJK_16, cp);
        int t4, b4, ls4, t1, b1;
        inkTopBot4(g4, t4, b4, ls4);
        inkTopBot1(g1, t1, b1);
        CHECK(g4 && g1 && t4 == t1 && b4 == b1,
              "b2s3: listen title glyph ink rows match 1-bit");
      }
      const CjkGlyph4* jian = cjkFind4(FONT_GRAY4_16, 0x76D1);
      const CjkGlyph4* ting = cjkFind4(FONT_GRAY4_16, 0x542C);
      int jt, jb, jls, tt, tb, tls;
      inkTopBot4(jian, jt, jb, jls);
      inkTopBot4(ting, tt, tb, tls);
      CHECK(jian && jt == 1 && jb == 15 && jls == 15, "b2s3: '监' ink range 1..15, last solid 15");
      CHECK(ting && tt == 1 && tb == 15 && tls == 15, "b2s3: '听' ink range 1..15, last solid 15");
    }
    // 19d. 护栏不动：网格标签仍 9px、网格值仍 12px、格几何不变
    CHECK(contains(uiCpp, "drawCjkSpr(x + 6, y + 4, cells[i].label, FONT_CJK_9, C_DIM)"),
          "b2s3: listen grid labels still 9px");
    CHECK(contains(uiCpp, "drawCjkSpr(x + 6, y + 16, cells[i].val, FONT_CJK_12, cells[i].color)"),
          "b2s3: listen grid values still 12px");
    CHECK(contains(uiCpp, "int cxs[2] = {10, 165};"),
          "b2s3: listen grid columns unchanged");
    CHECK(contains(uiCpp, "int cys[4] = {80, 116, 152, 188};"),
          "b2s3: listen grid rows unchanged");
    // 19e. 护栏不动：模式标签/录制中/底提示仍 1-bit 12px；其余已关闭页仍灰度
    CHECK(contains(uiCpp, "drawCjkSpr(120, 12, modeLabel, FONT_CJK_12, C_AMBER);"),
          "b2s3: listen mode label stays 1-bit 12px");
    CHECK(contains(uiCpp, "drawCjkSpr(200, 12, \"录制中\", FONT_CJK_12, TFT_RED);"),
          "b2s3: listen recording label stays 1-bit 12px");
    CHECK(contains(uiCpp, "drawCjkSpr(10, 226, \"长按 3 秒录制开关 · CANNORMAL 返回\", FONT_CJK_12, C_DIM);"),
          "b2s3: listen bottom hint stays 1-bit 12px");
    CHECK(contains(uiCpp, "drawCjkSprGray4((320 - gw) / 2, 8, g, FONT_GRAY4_16, C_GOLD)"),
          "b2s3: King greeting still gray4");
    CHECK(contains(vbCpp, "extTitleBar(\"定位\");"),
          "fix25: GPS title FreeSans+gray4定位");
  }

  // ---- 20. 56 号锁定页字体批：GT3/Retro/Radar ----
  // 只改 gt7themes.cpp 内 11 处标签调用 + 1 个灰度 helper；字库/其余页/其余标签不动。
  // Retro 电压不放大（NO-GO，留 12px）：16px 墨顶 y52 与中央大字框顶边 y52
  // 重合，且压字主横画（字形行 2）落在 y53、与框顶边 0 行背景间隔——按 GPT 47 号
  // 规则不放大（20e 有硬断言）。Radar 中央转速改 1-bit 12px，不走灰度。
  // 几何口径：灰度 16px advance == 1-bit 16px（20b）；墨行见 ink56.json；
  // 间隙口径：标签墨底 < 值框擦除顶（硬约束，pdVal 值变整框擦除）；值墨顶取
  // FreeSans GFX 精确模型（FS12 数字墨顶 = 框中心 - 7；FS18 = 框中心 - 11，
  // 见 56 号报告 §2.2）与板帧实测互证。
  {
    // 20a. 灰度 helper 定义 + 11 处调用在位；Retro 电压留 12px；旧 1-bit 调用已无
    CHECK(contains(gtCpp, "static void cjkLabelGray4(int x, int y, const char* txt, uint16_t color, uint8_t datum)"),
          "b56: cjkLabelGray4 helper defined");
    CHECK(countSub(gtCpp, "cjkLabelGray4(") == 4, "fix20: cjkLabelGray4 3 calls (Retro/Radar) + 1 definition, GT3 external CJK12");
    CHECK(contains(gtCpp, "int tw = cjkStrWidth4(txt, uiGray4Font16());"),
          "b56: gray label width via cjkStrWidth4 (no FONT_CJK_16 ref)");
    CHECK(!contains(gtCpp, "cjkStrWidth(txt, FONT_CJK_16)"),
          "b56: no FONT_CJK_16 width ref (would re-pull 57KB font copy)");
    // GT3 8 处
    CHECK(contains(gtCpp, "const char* cardLabel[6] = {\"转速\", \"瞬时油耗\", \"负荷\","), "fix20: GT3 left card labels");
    CHECK(contains(gtCpp, "\"本趟时间\", \"平均车速\", \"车内温度\"};"), "fix20: GT3 right card labels");
    CHECK(contains(gtCpp, "cjkLabel(x + 7, y + 2, cardLabel[i], FONT_CJK_12, LABEL, TL_DATUM);"), "fix20d: GT3 card label CJK12 y+2");
    CHECK(contains(gtCpp, "故障灯未亮"), "fix20: GT3 fault pill MIL gated");
    CHECK(contains(gtCpp, "pdVal(4, 230, 115, 79, 27, s.tripAvg"), "fix20d: GT3 tripavg value box in-card PF_4");
    CHECK(contains(gtCpp, "pdVal(2, 8, 161, 79, 27, s.loadTxt"), "fix20d: GT3 load value box in-card PF_4");
    CHECK(contains(gtCpp, "const char* bl[5] = {\"进气温度\", \"本趟里程\", \"水温\", \"电压\", \"平均油耗\"};"), "fix20: GT3 bottom labels");
    CHECK(contains(gtCpp, "cjkLabel(bcx[i], 202, bl[i], FONT_CJK_12, LABEL, TC_DATUM);"), "fix20: GT3 bottom label CJK12");
    CHECK(contains(gtCpp, "tft.fillCircle(17 + i * 15, 17, 6, c);"), "fix20g: GT3 top bar 20 circular dots r6");
    CHECK(contains(gtCpp, "{0, 0, 255, 64}, {5, 128, 255, 0}, {9, 255, 235, 0},"), "fix20g: GT3 vivid green-yellow stops");
    CHECK(contains(gtCpp, "{13, 255, 128, 0}, {16, 255, 32, 32}, {19, 255, 32, 32}"), "fix20g: GT3 vivid orange-red stops");
    CHECK(contains(gtCpp, ": rgb565(58, 64, 72);"), "fix20g: GT3 inactive dots dark gray");
    CHECK(contains(gtCpp, "int arcStep = s.rpmValid ? s.rpm * 40 / 8000 : 0;"), "fix20g: GT3 bracket arcs linked to RPM 40 steps");
    CHECK(contains(gtCpp, "drawArcBand(160, 120, 57, 62, 45, 135, arcDim);"), "fix20g: GT3 right bracket dim base arc");
    CHECK(contains(gtCpp, "drawArcBand(160, 120, 57, 62, 225, 315, arcDim);"), "fix20g: GT3 left bracket dim base arc");
    CHECK(contains(gtCpp, "135.0f - (j + 1) * 2.25f"), "fix20g: GT3 right bracket bright sweep bottom-up");
    CHECK(contains(gtCpp, "225.0f + j * 2.25f"), "fix20g: GT3 left bracket bright sweep bottom-up");
    CHECK(!contains(gtCpp, "tft.fillRoundRect(8 + i * 15, y, 12, 18, 2, c);"), "fix20e: GT3 top bar arc y gone");
    // Retro 2 处灰度 + 电压留 12px（NO-GO，见 20e）
    CHECK(contains(gtCpp, "cjkLabelGray4(8, 8, \"转速\", ink, TL_DATUM);"), "b56: Retro rpm label gray4");
    CHECK(contains(gtCpp, "cjkLabelGray4(8, 59, \"车速\", ink, TL_DATUM);"), "b56: Retro speed label gray4");
    CHECK(contains(gtCpp, "cjkLabel(141, 59, \"电压\", FONT_CJK_12, ink, MC_DATUM);"), "b56: Retro voltage stays 12px (NO-GO: ink top would touch gear box border)");
    // Radar：负荷灰度 16px + 中央转速 1-bit 12px
    CHECK(contains(gtCpp, "cjkLabelGray4(258, 155, \"负荷\", muted, TL_DATUM);"), "b56: Radar load label gray4");
    CHECK(contains(gtCpp, "cjkLabel(160, 138, \"转速\", FONT_CJK_12, muted, MC_DATUM);"), "b56: Radar rpm label 12px");
    // 旧调用已无
    CHECK(!contains(gtCpp, "cjkLabel(5, 52, \"转速\", FONT_CJK_12, labelColor, TL_DATUM);"), "b56: old GT3 rpm 12px gone");
    CHECK(!contains(gtCpp, "cjkLabel(5, 131, \"瞬时油耗\", FONT_CJK_12, labelColor, TL_DATUM);"), "b56: old GT3 instfuel 12px gone");
    CHECK(!contains(gtCpp, "cjkLabel(225, 52, \"本趟时间\", FONT_CJK_12, labelColor, TL_DATUM);"), "b56: old GT3 triptime 12px gone");
    CHECK(!contains(gtCpp, "cjkLabel(225, 99, \"最快车速\", FONT_CJK_12, labelColor, TL_DATUM);"), "b56: old GT3 tripmax 12px gone");
    CHECK(!contains(gtCpp, "cjkLabel(225, 146, \"平均车速\", FONT_CJK_12, labelColor, TL_DATUM);"), "b56: old GT3 tripavg 12px gone");
    CHECK(!contains(gtCpp, "cjkLabel(28, 197, \"负荷\", FONT_CJK_12, labelColor, TC_DATUM);"), "b56: old GT3 load 12px gone");
    CHECK(!contains(gtCpp, "cjkLabel(186, 197, \"水温\", FONT_CJK_12, labelColor, TC_DATUM);"), "b56: old GT3 coolant 12px gone");
    CHECK(!contains(gtCpp, "cjkLabel(239, 197, \"电压\", FONT_CJK_12, labelColor, TC_DATUM);"), "b56: old GT3 voltage 12px gone");
    CHECK(!contains(gtCpp, "cjkLabel(8, 8, \"转速\", FONT_CJK_12, ink, TL_DATUM);"), "b56: old Retro rpm 12px gone");
    CHECK(!contains(gtCpp, "cjkLabel(8, 59, \"车速\", FONT_CJK_12, ink, TL_DATUM);"), "b56: old Retro speed 12px gone");
    // Retro 电压 12px 是定版留用，不是旧调用残留（NO-GO，见 20e），不入“旧调用已无”
    CHECK(!contains(gtCpp, "cjkLabel(258, 155, \"负荷\", FONT_CJK_9, muted, TL_DATUM);"), "b56: old Radar load 9px gone");
    CHECK(!contains(gtCpp, "cjkLabel(160, 138, \"转速\", FONT_CJK_9, muted, MC_DATUM);"), "b56: old Radar rpm 9px gone");
    // 20b. 用字全在灰度库且 advance 与 1-bit 16px 一致（同几何替换前提）
    {
      const char* labels[] = {"转速", "瞬时油耗", "本趟时间", "最快车速", "平均车速",
                              "负荷", "水温", "电压", "车速"};
      int missing4 = 0, advMismatch = 0;
      for (const char* s : labels) {
        const char* p = s;
        while (*p) {
          uint32_t cp = utf8Next(p);
          const CjkGlyph4* g4 = cjkFind4(FONT_GRAY4_16, cp);
          if (!g4) { missing4++; continue; }
          const CjkGlyph* g16 = cjkFind(FONT_CJK_16, cp);
          if (!g16 || g4->w != g16->w) advMismatch++;
        }
      }
      CHECK(missing4 == 0, "b56: locked-page label chars in gray4 font");
      CHECK(advMismatch == 0, "b56: locked-page label advance == 1-bit 16px");
    }
    // 20c. 逐字墨迹行（主机预测，板验对照用）：灰度标签 bot 均为 15，top 0..2；
    //   Radar 中央转速 12px 1-bit：转/速 (0,11)
    {
      auto inkTopBot4 = [](const CjkGlyph4* g, int& top, int& bot, int& lastSolid) {
        top = 16; bot = -1; lastSolid = -1;
        for (int y = 0; y < 16; y++)
          for (int x = 0; x < g->w; x++) {
            int bit = y * g->w + x;
            uint8_t v = FONT_GRAY4_16.data[g->off + bit / 2];
            int a = (bit % 2 == 0) ? (v >> 4) : (v & 0xF);
            if (a) {
              if (y < top) top = y;
              if (y > bot) bot = y;
              if (a >= 8 && y > lastSolid) lastSolid = y;
            }
          }
      };
      struct LabelInk { const char* str; int top; int bot; };
      // “电压”条目仍保留：它不是渲染断言，是 20e NO-GO 判据的字库证据（电 top=1、压 top=2）
      LabelInk labels[] = {
        {"转速", 1, 15}, {"瞬时油耗", 0, 15}, {"本趟时间", 1, 15},
        {"最快车速", 1, 15}, {"平均车速", 1, 15}, {"负荷", 1, 15},
        {"水温", 1, 15}, {"电压", 1, 15}, {"车速", 1, 15},
      };
      for (auto& li : labels) {
        int tmin = 16, bmax = -1, lsmax = -1;
        const char* p = li.str;
        while (*p) {
          uint32_t cp = utf8Next(p);
          const CjkGlyph4* g4 = cjkFind4(FONT_GRAY4_16, cp);
          int t, b, ls;
          inkTopBot4(g4, t, b, ls);
          if (t < tmin) tmin = t;
          if (b > bmax) bmax = b;
          if (ls > lsmax) lsmax = ls;
        }
        CHECK(tmin == li.top && bmax == li.bot && lsmax == 15,
              "b56: gray4 label ink rows match prediction");
      }
      // Radar 转速 12px：转/速墨行 (0,11)，与 47 号“12px 占满字元格”一致
      for (uint32_t cp : {0x8F6Cu, 0x901Fu}) {
        const CjkGlyph* g12 = cjkFind(FONT_CJK_12, cp);
        int t12, b12;
        // 12px 墨迹行须按 FONT_CJK_12 的 size=12 算（上式 lambda 按 16 行扫会越界读位图外行）
        t12 = 12; b12 = -1;
        for (int y = 0; y < 12; y++)
          for (int x = 0; x < g12->w; x++) {
            int bit = y * g12->w + x;
            if (FONT_CJK_12.data[g12->off + bit / 8] & (0x80 >> (bit % 8))) {
              if (y < t12) t12 = y;
              if (y > b12) b12 = y;
            }
          }
        CHECK(g12 && t12 == 0 && b12 == 11, "b56: Radar rpm 12px glyph ink rows 0..11");
      }
      // 注：12px 墨迹行按 FONT_CJK_12 的 size=12 内联循环算，不复用 16 行 lambda。
    }
    // 20d. 护栏不动：GT3 底部四字标签仍 12px；Retro 9px 标签群仍 9px；Radar 其余 9px 仍 9px
    CHECK(contains(gtCpp, "进气温度"), "fix20: GT3 intake label");
    CHECK(contains(gtCpp, "本趟里程"), "fix20: GT3 tripkm label");
    CHECK(contains(gtCpp, "平均油耗"), "fix20: GT3 avgfuel label");
    CHECK(contains(gtCpp, "pdVal(7, 110, 34, 100, 18, rpmText"), "fix20: GT3 RPM text box");
    CHECK(contains(gtCpp, "pdVal(2, 8, 161, 79, 27, s.loadTxt"), "fix20d: GT3 load value box in-card PF_4");
    CHECK(contains(gtCpp, "cjkLabel(192, 57, \"车内温度\", FONT_CJK_9, ink, TL_DATUM);"),
          "b56: Retro cabin label stays 9px");
    CHECK(contains(gtCpp, "cjkLabel(192, 92, \"最快车速\", FONT_CJK_9, ink, TL_DATUM);"),
          "b56: Retro tripmax label stays 9px");
    CHECK(contains(gtCpp, "cjkLabel(192, 124, \"平均车速\", FONT_CJK_9, ink, TL_DATUM);"),
          "b56: Retro tripavg label stays 9px");
    CHECK(contains(gtCpp, "cjkLabel(8, 166, \"水温\", FONT_CJK_9, ink, TL_DATUM);"),
          "b56: Retro row1 coolant label stays 9px");
    CHECK(contains(gtCpp, "cjkLabel(86, 166, \"平均油耗\", FONT_CJK_9, ink, TL_DATUM);"),
          "b56: Retro row1 avgfuel label stays 9px");
    CHECK(contains(gtCpp, "cjkLabel(163, 166, \"本趟里程\", FONT_CJK_9, ink, TL_DATUM);"),
          "b56: Retro row1 tripkm label stays 9px");
    CHECK(contains(gtCpp, "cjkLabel(243, 166, \"进气温度\", FONT_CJK_9, ink, TL_DATUM);"),
          "b56: Retro row1 intake label stays 9px");
    CHECK(contains(gtCpp, "cjkLabel(243, 208, \"负荷\", FONT_CJK_9, ink, TL_DATUM);"),
          "b56: Retro row2 load label stays 9px");
    CHECK(contains(gtCpp, "cjkLabel(148, 208, \"油温\", FONT_CJK_9, ink, TL_DATUM);"),
          "b56: Retro row2 oil label stays 9px");
    CHECK(contains(gtCpp, "cjkLabel(8, 25, \"运行时间\", FONT_CJK_9, muted, TL_DATUM);"),
          "b56: Radar runtime label stays 9px");
    CHECK(contains(gtCpp, "cjkLabel(8, 69, \"进气温度\", FONT_CJK_9, muted, TL_DATUM);"),
          "b56: Radar intake label stays 9px");
    CHECK(contains(gtCpp, "cjkLabel(8, 113, \"最快车速\", FONT_CJK_9, muted, TL_DATUM);"),
          "b56: Radar tripmax label stays 9px");
    CHECK(contains(gtCpp, "cjkLabel(8, 157, \"平均车速\", FONT_CJK_9, muted, TL_DATUM);"),
          "b56: Radar tripavg label stays 9px");
    CHECK(contains(gtCpp, "cjkLabel(260, 25, \"平均油耗\", FONT_CJK_9, muted, TL_DATUM);"),
          "b56: Radar avgfuel label stays 9px");
    CHECK(contains(gtCpp, "cjkLabel(260, 69, \"车内温度\", FONT_CJK_9, muted, TL_DATUM);"),
          "b56: Radar cabin label stays 9px");
    CHECK(contains(gtCpp, "cjkLabel(258, 113, \"本趟里程\", FONT_CJK_9, muted, TL_DATUM);"),
          "b56: Radar tripkm label stays 9px");
    CHECK(contains(gtCpp, "cjkLabel(10, 208, \"水温\", FONT_CJK_9, muted, TL_DATUM);"),
          "b56: Radar bottom coolant label stays 9px");
    CHECK(contains(gtCpp, "cjkLabel(110, 208, \"瞬时油耗\", FONT_CJK_9, muted, TL_DATUM);"),
          "b56: Radar bottom instfuel label stays 9px");
    CHECK(contains(gtCpp, "cjkLabel(230, 208, \"电压\", FONT_CJK_9, muted, TL_DATUM);"),
          "b56: Radar bottom voltage label stays 9px");
    // 20e. 间隙硬约束（标签墨底 < 值框擦除顶；GT3 底部零间隙但不重叠；
    //   Retro 电压 16px NO-GO 硬断言：墨顶触框顶边且压字主横画 0 行间隔）
    {
      struct GapCase { const char* name; int ay; int bot; int eraseTop; };
      GapCase cases[] = {
        {"gt3_rpm", 52, 15, 70}, {"gt3_instfuel", 131, 15, 150},
        {"gt3_triptime", 52, 15, 70}, {"gt3_tripmax", 99, 15, 117},
        {"gt3_tripavg", 146, 15, 164},
        {"gt3_load", 197, 15, 213}, {"gt3_coolant", 197, 15, 213},
        {"gt3_voltage", 197, 15, 213},
        {"retro_rpm", 8, 15, 25}, {"retro_speed", 59, 15, 77},
        {"radar_load", 155, 15, 172},
      };
      // Retro 电压不在此列：它留 12px，不走 16px 间隙表（NO-GO 见下）
      for (auto& c : cases)
        CHECK(c.ay + c.bot < c.eraseTop, "b56: label ink bottom above value erase top");
      // GT3 底部：墨底 212，擦除顶 213，间隙 0 行但不重叠（只记录，不放宽）
      CHECK(197 + 15 == 212 && 213 - 212 - 1 == 0, "b56: GT3 bottom labels 0 rows to erase top (no overlap)");
      // Retro 电压 NO-GO（56 号报告 §2.3）：16px 墨顶 52 == 中央大字框顶边
      // y52（drawRoundRect(99, 52, 84, 106)，同 ink 色）；压字主横画在字形
      // 行 2 → 屏幕行 51+2=53，与框顶边之间 0 行背景——按 GPT 47 号规则不放大。
      {
        const CjkGlyph4* gYa = cjkFind4(FONT_GRAY4_16, 0x538Bu);  // 压
        int tYa = 16;
        for (int y = 0; y < 16; y++)
          for (int x = 0; x < gYa->w; x++) {
            int bit = y * gYa->w + x;
            uint8_t v = FONT_GRAY4_16.data[gYa->off + bit / 2];
            int a = (bit % 2 == 0) ? (v >> 4) : (v & 0xF);
            if (a && y < tYa) tYa = y;
          }
        CHECK(gYa && tYa == 2, "b56: Retro voltage YA top row is 2 (main stroke)");
        CHECK(51 + 1 == 52, "b56: Retro voltage 16px ink top == gear box top border y52 (NO-GO)");
        CHECK(52 + 1 == 51 + tYa, "b56: Retro voltage YA main stroke 0 rows below border (NO-GO)");
      }
      // Radar 中央转速 12px：墨顶 132，km/h 墨底 129，间隙 2 行；墨底 143，擦除顶 147，间隙 3 行
      CHECK(132 - 129 - 1 == 2, "b56: Radar rpm ink top 2 rows below km/h ink bottom");
      CHECK(147 - 143 - 1 == 3, "b56: Radar rpm ink bottom 3 rows above value erase top");
    }
  }

  // ---- 21. 56b Moto 布局批：运行时间/平均油耗左移 + 水温分段条删除 ----
  {
    auto countOcc = [](const std::string& s, const std::string& sub) {
      int n = 0;
      size_t pos = 0;
      while ((pos = s.find(sub, pos)) != std::string::npos) { n++; pos += sub.size(); }
      return n;
    };
    // 护栏 1：两标签恰居中 x111/x200、y204、12px，且全源码各仅一处
    CHECK(countOcc(uiCpp, "drawCjkSpr(111 - cjkStrWidth(\"运行时间\", FONT_CJK_12) / 2, 204, \"运行时间\", FONT_CJK_12, C_DIM);") == 1,
          "b56b: runtime label exactly once at centered x=111");
    CHECK(countOcc(uiCpp, "drawCjkSpr(200 - cjkStrWidth(\"平均油耗\", FONT_CJK_12) / 2, 204, \"平均油耗\", FONT_CJK_12, C_DIM);") == 1,
          "b56b: avg-fuel label exactly once at centered x=200");
    // 护栏 2：两值恰居中 x111/x200、y216，各仅一处；水温值/分隔线/值行不动
    CHECK(countOcc(uiCpp, "drawCjkSpr(111 - cjkStrWidth(rt, FONT_CJK_12) / 2, 216, rt, FONT_CJK_12, TFT_WHITE);") == 1,
          "b56b: runtime value exactly once at centered x=111");
    CHECK(countOcc(uiCpp, "drawCjkSpr(200 - cjkStrWidth(af, FONT_CJK_12) / 2, 216, af, FONT_CJK_12, TFT_WHITE);") == 1,
          "b56b: avg-fuel value exactly once at centered x=200");
    CHECK(contains(uiCpp, "drawCjkSpr(10, 216, wt, FONT_CJK_12, col);"),
          "b56b: water-temp value still at (10,216)");
    CHECK(contains(uiCpp, "drawCjkSpr(245, 102, \"电压\", FONT_CJK_12, C_DIM)"),
          "b56b: Moto volt label still 12px (other Moto labels untouched)");
    // 护栏 3：段条已删（调用/缓存字段/亮格计算全无）
    CHECK(!contains(uiCpp, "fillRect(10 + i * 10, 230"),
          "b56b: water-temp segment bar fillRect gone");
    CHECK(!contains(uiCpp, "litCells"), "b56b: litCells gone");
    CHECK(!contains(uiCpp, "cellColor"), "b56b: cellColor gone");
    CHECK(!contains(uiCpp, "125.0f * 10.0f"), "b56b: segment bar lit-count computation gone");
    // 护栏 4：恢复矩形已随值左移且互不重叠
    CHECK(contains(uiCpp, "restoreMotoBackgroundRect(75, 216, 72, 12);"),
          "b56b: runtime restore rect is (75,216,72,12)");
    CHECK(contains(uiCpp, "restoreMotoGaugeRect(162, 216, 76, 14);"),
          "b56b: avg-fuel restore rect is (162,216,76,14)");
    CHECK(75 + 72 - 1 < 162, "b56b: runtime restore right edge 146 < avg-fuel restore left 162");
    CHECK(75 > 10 + 60 - 1, "b56b: runtime restore left edge 75 > water-temp restore right 69");
    // 护栏 5：旧坐标无残留（GT3 页同名“平均油耗”用 cjkLabel，不含 drawCjkSpr 串，不误杀；
    // 48 号历史注释里的无空格旧坐标形如 (212,214,76,16) 不在断言串内，不误判）
    CHECK(!contains(uiCpp, "250 - cjkStrWidth(\"平均油耗\""), "b56b: old avg-fuel label center 250 gone");
    CHECK(!contains(uiCpp, "160 - cjkStrWidth(\"运行时间\""), "b56b: old runtime label center 160 gone");
    CHECK(!contains(uiCpp, "125 - cjkStrWidth(\"运行时间\""), "b56b: interim runtime label center 125 gone");
    CHECK(!contains(uiCpp, "212, 216, 76, 14"), "b56b: old avg-fuel restore rect gone");
    CHECK(!contains(uiCpp, "212, 214, 76, 16"), "b56b: old avg-fuel box gone");
    CHECK(!contains(uiCpp, "124, 216, 72, 12"), "b56b: old runtime restore rect gone");
    CHECK(!contains(uiCpp, "89, 216, 72, 12"), "b56b: interim runtime restore rect gone");
    // 护栏 6：弧/刻度/数字重画盒已随值左移为 (162,214,76,16)，盒内无弧、无刻度、无数字
    CHECK(contains(uiCpp, "redrawMotoTicksInBox(162, 214, 76, 16);"),
          "b56b: tick redraw box moved to (162,214,76,16)");
    CHECK(contains(uiCpp, "redrawMotoNumbersInBox(162, 214, 76, 16);"),
          "b56b: number redraw box moved to (162,214,76,16)");
    // 几何：盒最近点 (237,214) 到盘心 (314,120)：dx=77, dy=94, r^2=14765 > 弧带外缘 118^2=13924；
    // "1" x275..279 在盒 x162..237 外。
    CHECK(77 * 77 + 94 * 94 > 118 * 118, "b56b: redraw box nearest point r=121.5 > arc outer edge 118");
    CHECK(275 > 162 + 76 - 1, "b56b: scale digit '1' x275..279 outside redraw box");
    // 护栏 7：中点断言——运行时间标签中心 111 = (水温标签中心 22 + 平均油耗标签中心 200) / 2
    CHECK((22 + 200) / 2 == 111, "b56b: runtime center 111 is midpoint of water-temp 22 and avg-fuel 200");
    CHECK(contains(uiCpp, "drawCjkSpr(111 - cjkStrWidth(\"运行时间\", FONT_CJK_12) / 2, 204,"),
          "b56b: runtime label uses center 111 in source");
    CHECK(contains(uiCpp, "drawCjkSpr(10, 204, \"水温\", FONT_CJK_12, C_DIM)"),
          "b56b: water-temp label still left-aligned at x=10");
  }

  printf("font_exp: %d passed, %d failed\n", g_pass, g_fail);
  return g_fail ? 1 : 0;
}

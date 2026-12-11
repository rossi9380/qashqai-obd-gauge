// ============================================================
// 简表页专项主机测试 (PAGE_SIMPLE 2026-12-08 新增, 第 12 页)
// 照用户手绘草图: 深蓝黑底, 2 列 × 3 行圆角方框, 细浅色描边,
// 每格左侧粗色条 + 底部色线 (同色, 红/蓝/青/紫/绿/橙);
// 标签左边 16px 小图标 (v12 效果图: 转速表盘/小表盘/温度计/闪电/AIR/发动机故障灯),
// 中文标签左上大字 (FONT_CJK_16) + 数值下方大字 (font6 居中),
// 无背景图/动画/渐变; 顶栏时间左/运行时间中/温度右 (无 WiFi/简表/OBD);
// 无数据显 "--" (透明底, 不画色块); 排在 Radar 之后、小智页之前、短按循环内。
// 测: 布局几何镜像 (格子不越界、不重叠、图标/标签/数值放得下) +
// 数值格式化镜像 (有效->数字, 无效->"--") + 运行时间格式镜像 +
// 短按循环镜像 + 真实源码检查 (防镜像漂移)。
// 用法: g++ -std=c++17 test_simple_page.cc -o test_simple_page
//       ./test_simple_page [gauge 源码目录] [board 目录]
// ============================================================
#include <cstdio>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <sstream>
#include <string>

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

// ---- 布局镜像 (与固件 ui.cpp SIMPLE_* 常量一致) ----
static const int SW = 320, SH = 240;
static const int SX0 = 6, SY0 = 22, SCW = 150, SCH = 69, SGX = 8, SGY = 4;
static const int SBAR_W = 10, SLINE_H = 4;  // 左色条宽 / 底部色线高
static const int SICON_S = 16, SICON_GAP = 4;  // 图标边长 / 图标与标签间距
static const int SLABEL_X = SBAR_W + 6 + SICON_S + SICON_GAP;  // 标签 x (36)
// CJK16: 汉字 16px/字, ASCII 8px/字; "°" 为 2 字节 UTF-8, 按 CJK 字库 16px 计;
// font6 数字约 27px/字 (King 注释: 三位数 81px)
static int cjk16Width(const char* s) {
  int w = 0;
  for (const unsigned char* p = (const unsigned char*)s; *p;) {
    if (*p < 0x80) { w += 8; p++; }
    else if ((*p & 0xE0) == 0xC0) { w += 16; p += 2; }  // 2 字节序列 (° 等)
    else { w += 16; p += 3; }  // UTF-8 汉字 3 字节
  }
  return w;
}

int main(int argc, char** argv) {
  std::string gaugeDir = argc > 1 ? argv[1] : "../main/boards/es3n28p-gauge/gauge";
  std::string boardDir = argc > 2 ? argv[2] : "../main/boards/es3n28p-gauge";
  std::string uiCpp = readFile(gaugeDir + "/ui.cpp");
  std::string dataH = readFile(gaugeDir + "/data.h");
  std::string mainCpp = readFile(gaugeDir + "/main.cpp");
  std::string bridgeCc = readFile(boardDir + "/gauge_bridge.cc");
  CHECK(!uiCpp.empty(), "read ui.cpp");
  CHECK(!dataH.empty(), "read data.h");
  CHECK(!mainCpp.empty(), "read main.cpp");
  CHECK(!bridgeCc.empty(), "read gauge_bridge.cc");

  // ---- 1. 布局几何: 6 格不越界、不重叠 ----
  struct Rect { int x, y, w, h; };
  Rect cells[6];
  for (int i = 0; i < 6; i++) {
    cells[i] = {SX0 + (i % 2) * (SCW + SGX), SY0 + (i / 2) * (SCH + SGY), SCW, SCH};
    CHECK(cells[i].x >= 0 && cells[i].y >= 20, "cell inside screen top");
    CHECK(cells[i].x + cells[i].w <= SW && cells[i].y + cells[i].h <= SH, "cell inside screen");
  }
  for (int i = 0; i < 6; i++)
    for (int j = i + 1; j < 6; j++) {
      bool overlap = cells[i].x < cells[j].x + cells[j].w && cells[j].x < cells[i].x + cells[i].w &&
                     cells[i].y < cells[j].y + cells[j].h && cells[j].y < cells[i].y + cells[i].h;
      CHECK(!overlap, "cells do not overlap");
    }
  // 行列间距与参考图一致: 左右边距 6, 行距 4, 列距 8
  CHECK(cells[1].x - (cells[0].x + cells[0].w) == SGX, "col gap 8");
  CHECK(cells[2].y - (cells[0].y + cells[0].h) == SGY, "row gap 4");
  CHECK(cells[5].y + cells[5].h <= SH - 2, "bottom margin kept");

  // ---- 2. 图标/标签/数值放得下 ----
  // 图标 16×16 在 (x+16, y+4), 底边 y+20 恰为数值行顶 (不重叠); 标签 x=36 (图标后),
  // 右留 8px: 最长标签 "进气温度 °C" (96px) <= 150-36-8=106
  CHECK(4 + SICON_S == 20, "icon bottom meets value row top");
  CHECK(SLABEL_X == 36, "label x = 36 (bar+6+icon+gap)");
  const char* labels[6] = {"转速 RPM", "车速 km/h", "水温 °C", "电压 V", "进气温度 °C", "负荷 %"};
  for (int i = 0; i < 6; i++) {
    int w = cjk16Width(labels[i]);
    char msg[64];
    snprintf(msg, sizeof msg, "label %d fits cell after icon (%d<=106)", i, w);
    CHECK(w <= SCW - SLABEL_X - 8, msg);
  }
  // 数值 font6 居中 (v12 效果图): 最宽 "8000" 约 108px, 居中起于 (150-108)/2=21,
  // 止于 129, 左右各留 >=8px
  const char* worstVals[6] = {"8000", "180", "120", "13.8", "85", "100"};
  for (int i = 0; i < 6; i++) {
    int w = (int)strlen(worstVals[i]) * 27;
    // "13.8" 的小数点窄, 按 27px/字算是上限估计
    char msg[64];
    snprintf(msg, sizeof msg, "value %d centered fits cell (%d<=134)", i, w);
    CHECK(w <= SCW - 16, msg);
  }
  // 标签行 (y+4, 高 16) 与数值行 (y+20, 高 48) 不重叠、不出格;
  // 数值字元墨区约 y+24..y+62, 不碰底部色线 (y+65 起)
  CHECK(4 + 16 <= 20, "label row above value row");
  CHECK(20 + 48 <= SCH, "value row inside cell");
  CHECK(SCH - SLINE_H == 65, "bottom accent line at cell bottom");
  CHECK((SCW - 108) / 2 + 108 <= SCW - 8, "centered value 8000 ends before right edge");

  // ---- 3. 数值格式化镜像 (与固件 fmtSimpleVal 同款: 无效->"--") ----
  auto fmtVal = [](char* buf, size_t n, float v, bool valid, const char* fmt) {
    if (!valid) snprintf(buf, n, "--");
    else snprintf(buf, n, fmt, v);
  };
  char buf[16];
  fmtVal(buf, sizeof buf, 2450, true, "%.0f");
  CHECK(strcmp(buf, "2450") == 0, "rpm valid formats number");
  fmtVal(buf, sizeof buf, 0, false, "%.0f");
  CHECK(strcmp(buf, "--") == 0, "rpm invalid shows --");
  fmtVal(buf, sizeof buf, 13.8f, true, "%.1f");
  CHECK(strcmp(buf, "13.8") == 0, "volt valid formats 1 decimal");
  fmtVal(buf, sizeof buf, 0, false, "%.1f");
  CHECK(strcmp(buf, "--") == 0, "volt invalid shows --");
  fmtVal(buf, sizeof buf, 96, true, "%.0f");
  CHECK(strcmp(buf, "96") == 0, "coolant valid formats number");

  // ---- 3b. 运行时间格式镜像 (与固件 updateSimpleTopBar 同款:
  // >=1 小时 H:MM, 否则 MM:SS, 无效->"--"; 与草图 "23:13" 同款) ----
  auto fmtRuntime = [](char* b, size_t n, float rtS, bool valid) {
    if (!valid) { snprintf(b, n, "--"); return; }
    if (rtS >= 3600) snprintf(b, n, "%u:%02u",
                              (unsigned)(rtS / 3600),
                              (unsigned)(((uint32_t)rtS / 60) % 60));
    else snprintf(b, n, "%02u:%02u",
                  (unsigned)((uint32_t)rtS / 60),
                  (unsigned)((uint32_t)rtS % 60));
  };
  fmtRuntime(buf, sizeof buf, 1393, true);
  CHECK(strcmp(buf, "23:13") == 0, "runtime 1393s -> 23:13");
  fmtRuntime(buf, sizeof buf, 59, true);
  CHECK(strcmp(buf, "00:59") == 0, "runtime 59s -> 00:59");
  fmtRuntime(buf, sizeof buf, 3661, true);
  CHECK(strcmp(buf, "1:01") == 0, "runtime 3661s -> 1:01");
  fmtRuntime(buf, sizeof buf, 0, false);
  CHECK(strcmp(buf, "--") == 0, "runtime invalid shows --");

  // ---- 4. 短按循环镜像 (14 页: 10 Radar -> 11 简表 -> 12 小智 -> 13 诊断 -> 0) ----
  static const int PAGE_KING = 0, PAGE_COUNT = 12;
  auto uiNextPage = [](int cur) {
    int next = cur + 1;
    if (next >= PAGE_COUNT) next = PAGE_KING;
    return next;
  };
  CHECK(uiNextPage(8) == 9, "next 8->9 simple after retro");
  CHECK(uiNextPage(9) == 10, "next 9->10 xiaozhi after simple");
  CHECK(uiNextPage(10) == 11, "next 10->11 diag after xiaozhi");
  CHECK(uiNextPage(11) == 0, "next 11->0");

  // ---- 5. 真实源码检查 (防镜像漂移) ----
  CHECK(contains(dataH, "PAGE_SIMPLE,"), "data.h has PAGE_SIMPLE");
  CHECK(dataH.find("PAGE_SIMPLE,") < dataH.find("PAGE_XIAOZHI,") &&
        dataH.find("PAGE_XIAOZHI,") < dataH.find("PAGE_DIAG,"),
        "enum order: SIMPLE(9) < XIAOZHI(10) < DIAG(11)");
  CHECK(contains(dataH, "PAGE_COUNT,  // 12"), "data.h PAGE_COUNT == 12 (fix10)");
  CHECK(contains(uiCpp, "case PAGE_SIMPLE: drawSimplePage(force);"), "ui.cpp dispatch has simple page");
  CHECK(contains(uiCpp, "static void drawSimplePage(bool force)"), "ui.cpp has drawSimplePage");
  CHECK(contains(uiCpp, "else if (g_page == PAGE_SIMPLE)"), "uiTask has simple branch");
  CHECK(contains(uiCpp, "updateSimpleTopBar"), "ui.cpp has simple top bar");
  CHECK(contains(uiCpp, "drawGpsTime(timeBuf"), "simple top bar uses GPS time");
  for (int i = 0; i < 6; i++) {
    char msg[64];
    snprintf(msg, sizeof msg, "SIMPLE_CELLS has label %s", labels[i]);
    CHECK(contains(uiCpp, labels[i]), msg);
  }
  // 6 格强调色互不相同 (照用户草图: 红/蓝/青/紫/绿/橙)
  const char* colors[6] = {"TFT_RED", "TFT_BLUE", "TFT_CYAN", "TFT_PURPLE", "TFT_GREEN", "TFT_ORANGE"};
  for (int i = 0; i < 6; i++) {
    char msg[64];
    snprintf(msg, sizeof msg, "SIMPLE_CELLS has accent %s", colors[i]);
    CHECK(contains(uiCpp, colors[i]), msg);
  }
  // 数值透明底 (King 同款 setTextColor(col, col)), 不画填充色块
  {
    size_t a = uiCpp.find("// ---------------- 简表页 (第 12 页, PAGE_SIMPLE, 2026-12-08 新增)");
    size_t b = uiCpp.find("// ---------------- 页面分发", a);
    CHECK(a != std::string::npos && b != std::string::npos, "simple page section found");
    std::string sec = uiCpp.substr(a, b - a);
    CHECK(contains(sec, "setTextColor(col, col)"), "simple values use transparent bg");
    CHECK(contains(sec, "FONT_CJK_16"), "labels use CJK16");
    CHECK(contains(sec, "setTextFont(6)"), "values use font6");
    CHECK(contains(sec, "drawRoundRect"), "cells have thin light outline");
    CHECK(contains(sec, "SIMPLE_BG"), "page uses dark blue-black bg");
    CHECK(contains(sec, "SIMPLE_OUTLINE"), "outline uses light color");
    CHECK(contains(sec, "SIMPLE_BAR_W"), "left accent bar width defined");
    CHECK(contains(sec, "SIMPLE_LINE_H"), "bottom accent line height defined");
    CHECK(contains(sec, "SIMPLE_ICON_S"), "icon size defined");
    CHECK(contains(sec, "SIMPLE_LABEL_X"), "label x after icon defined");
    CHECK(contains(sec, "drawSimpleIcon"), "icons drawn");
    CHECK(contains(sec, "drawSimpleIcon(cx + SIMPLE_BAR_W + 6, cy + 4, i, ac)"), "icon at (x+16, y+4)");
    CHECK(contains(sec, "drawCjkSprGray4(cx + SIMPLE_LABEL_X, cy + 4"), "label at x+36 after icon (gray4 16px, 50号)");
    CHECK(contains(sec, "textWidth(buf)"), "value width measured for centering");
    CHECK(contains(sec, "(SIMPLE_CW - vw) / 2"), "value centered");
    CHECK(contains(sec, "drawCircle(cx, cy, 7, ac)"), "rpm icon: tachometer dial");
    CHECK(contains(sec, "drawArcBand(cx, cy, 6, 7, 225, 495, ac)"), "speed icon: 3/4 arc dial");
    CHECK(contains(sec, "drawRoundRect(ix + 5, iy + 1, 6, 11, 3, ac)"), "water temp icon: thermometer tube");
    CHECK(contains(sec, "fillTriangle(ix + 7, iy + 9"), "voltage icon: lightning bolt");
    CHECK(contains(sec, "drawRect(ix + 1, iy + 10, 14, 5, ac)"), "intake temp icon: AIR filter box");
    CHECK(contains(sec, "fillRoundRect(ix + 1, iy + 5, 2, 7, 1, ac)"), "load icon: MIL dipstick tube");
    CHECK(contains(sec, "fillRoundRect(cx, cy, SIMPLE_BAR_W + 2"), "left accent bar drawn");
    CHECK(contains(sec, "drawFastHLine(0, 20, 320, SIMPLE_DIV)"), "top bar divider drawn");
    CHECK(contains(sec, "runtimeStr"), "top bar has runtime cache");
    CHECK(contains(sec, "P_RUNTIME"), "runtime gated by P_RUNTIME");
    CHECK(contains(sec, "g_vd.runtimeS"), "runtime reads g_vd.runtimeS");
    CHECK(!contains(sec, "TFT_BLACK"), "no black fill in simple page (bg is dark navy)");
    CHECK(!contains(sec, "C_GOLD"), "top bar temp is white, not gold");
  }
  // 开机文案与 HELP、MCP 页范围同步到 13 页 (fix4 删 Round 页)
  CHECK(contains(mainCpp, "12 页:"), "boot banner says 12 pages (fix10)");
  CHECK(contains(mainCpp, "9=简表页"), "HELP mentions simple page 9 (fix10)");
  CHECK(contains(bridgeCc, "9 简表"), "MCP switch_page mentions simple page 9 (fix10)");
  CHECK(contains(bridgeCc, "kPropertyTypeInteger, 0, 11"), "MCP page range 0-11 (fix10)");

  printf("test_simple_page: %d pass, %d fail\n", g_pass, g_fail);
  return g_fail ? 1 : 0;
}

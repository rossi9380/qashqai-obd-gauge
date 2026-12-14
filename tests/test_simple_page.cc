// ============================================================
// 简表页专项主机测试 (PAGE_SIMPLE, fix20 外部改版 page10)
// 六大格 154x68 (x4/162, y28/99/170): 车速/转速/水温/电压/负荷/进气温度,
// 标签 CJK_12 左上 + 单位 CJK_12 右上 + 数值 font6 右对齐, 左侧竖条
// (fix27 亮版A 六格同亮青); 车速变色分档; 顶栏时间+运行左/车内温度右;
// 无数据 "--" 灰。测: 布局几何镜像 + 格式化镜像 + 源码检查。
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
static const int SX0 = 4, SY0 = 28, SCW = 154, SCH = 68, SGX = 4, SGY = 3;
static const int SBAR_W = 3;  // 左侧竖条宽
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
    CHECK(cells[i].x >= 0 && cells[i].y >= 24, "cell inside screen top");
    CHECK(cells[i].x + cells[i].w <= SW && cells[i].y + cells[i].h <= SH, "cell inside screen");
  }
  for (int i = 0; i < 6; i++)
    for (int j = i + 1; j < 6; j++) {
      bool overlap = cells[i].x < cells[j].x + cells[j].w && cells[j].x < cells[i].x + cells[i].w &&
                     cells[i].y < cells[j].y + cells[j].h && cells[j].y < cells[i].y + cells[i].h;
      CHECK(!overlap, "cells do not overlap");
    }
  // 外部版: 左右边距 4, 列距 4, 行距 3, 底边 y238
  CHECK(cells[1].x - (cells[0].x + cells[0].w) == SGX, "col gap 4");
  CHECK(cells[2].y - (cells[0].y + cells[0].h) == SGY, "row gap 3");
  CHECK(cells[5].y + cells[5].h == 238, "bottom edge 238");

  // ---- 2. 标签/单位/数值放得下 ----
  // 标签 CJK_12 左上 (x+10), 单位 CJK_12 右上 (右缘 x+146), 数值 font6
  // 右对齐 (右缘 x+146, 顶 y+19); 最宽数值 "8000" 约 108px <= 140
  const char* labels[6] = {"车速", "转速", "水温", "电压", "负荷", "进气温度"};
  const char* units[6] = {"km/h", "RPM", "°C", "V", "%", "°C"};
  for (int i = 0; i < 6; i++) {
    int lw = (int)strlen(labels[i]) / 3 * 12;  // CJK_12 汉字 12px/字
    char msg[64];
    snprintf(msg, sizeof msg, "label %d fits cell left (%d<=80)", i, lw);
    CHECK(lw <= 80, msg);
    snprintf(msg, sizeof msg, "unit %d present", i);
    CHECK(units[i][0] != 0, msg);
  }
  const char* worstVals[6] = {"180", "8000", "120", "13.8", "100", "85"};
  for (int i = 0; i < 6; i++) {
    int w = (int)strlen(worstVals[i]) * 27;
    char msg[64];
    snprintf(msg, sizeof msg, "value %d right-aligned fits cell (%d<=140)", i, w);
    CHECK(w <= SCW - 14, msg);
  }
  CHECK(6 + 12 <= 19, "label row above value row");
  CHECK(19 + 48 <= SCH, "value row inside cell");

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
    snprintf(msg, sizeof msg, "SIMPLE_CELLS has unit %s", units[i]);
    CHECK(contains(uiCpp, units[i]), msg);
  }
  {
    size_t a = uiCpp.find("// ---------------- 简表页 (PAGE_SIMPLE, fix20 外部改版 page10)");
    size_t b = uiCpp.find("// ---------------- 页面分发", a);
    CHECK(a != std::string::npos && b != std::string::npos, "simple page section found");
    std::string sec = (a != std::string::npos && b != std::string::npos)
                          ? uiCpp.substr(a, b - a) : std::string();
    CHECK(contains(sec, "setTextColor(col, col)"), "simple values use transparent bg");
    CHECK(contains(sec, "FONT_CJK_12"), "labels/units use CJK12");
    CHECK(contains(sec, "setTextFont(6)"), "values use font6");
    CHECK(contains(sec, "fillRoundRect(cx, cy, 154, 68, 6, SIMPLE_CARD)"), "cells 154x68 card");
    CHECK(contains(sec, "SIMPLE_BG"), "page uses external bg");
    CHECK(contains(sec, "fillRect(cx, cy + 10, 3, 48, SIMPLE_CYAN)"), "accent bars six bright cyan (fix27 A)");
    CHECK(contains(sec, "cx + 146 - vw"), "value right-aligned");
    CHECK(contains(sec, "s <= 50 ? TFT_WHITE : s <= 80 ? SIMPLE_GREEN"), "speed color bands");
    CHECK(contains(sec, "drawFastHLine(0, 23, 320, SIMPLE_LINE)"), "top bar divider drawn");
    CHECK(contains(sec, "runtimeStr"), "top bar has runtime cache");
    CHECK(contains(sec, "P_RUNTIME"), "runtime gated by P_RUNTIME");
    CHECK(contains(sec, "g_vd.runtimeS"), "runtime reads g_vd.runtimeS");
    CHECK(!contains(sec, "drawSimpleIcon"), "no icons in external simple page");
  }
  // 开机文案与 HELP、MCP 页范围同步到 13 页 (fix4 删 Round 页)
  CHECK(contains(mainCpp, "12 页:"), "boot banner says 12 pages (fix10)");
  CHECK(contains(mainCpp, "9=简表页"), "HELP mentions simple page 9 (fix10)");
  CHECK(contains(bridgeCc, "9 简表"), "MCP switch_page mentions simple page 9 (fix10)");
  CHECK(contains(bridgeCc, "kPropertyTypeInteger, 0, 11"), "MCP page range 0-11 (fix10)");

  printf("test_simple_page: %d pass, %d fail\n", g_pass, g_fail);
  return g_fail ? 1 : 0;
}

// fix27 美化五项+小智状态色 (2026-12-14 用户拍板全做, 简表色条亮版A)
// 源码检查: 单位统一/无数据灰/颜色语义/简表色条/小智状态色/Arc新页km/h真小写。
// 用法: ./test_fix27 [gauge目录] [board目录]
#include <cstdio>
#include <fstream>
#include <sstream>
#include <string>
static int g_pass = 0, g_fail = 0;
#define CHECK(cond, msg) do { \
  if (cond) { g_pass++; } \
  else { g_fail++; printf("FAIL: %s (line %d)\n", msg, __LINE__); } \
} while (0)
static std::string readFile(const std::string& p) {
  std::ifstream f(p); if (!f) return std::string();
  std::ostringstream ss; ss << f.rdbuf(); return ss.str();
}
static bool has(const std::string& h, const std::string& n) {
  return h.find(n) != std::string::npos;
}
int main(int argc, char** argv) {
  std::string gauge = argc > 1 ? argv[1] : "../main/boards/es3n28p-gauge/gauge";
  std::string board = argc > 2 ? argv[2] : "../main/boards/es3n28p-gauge";
  std::string ui = readFile(gauge + "/ui.cpp");
  std::string vb = readFile(gauge + "/vbpages.cpp");
  std::string xz = readFile(board + "/gauge_page_xiaozhi.cc");
  CHECK(!ui.empty() && !vb.empty() && !xz.empty(), "read sources");
  // 2 单位统一
  CHECK(!has(xz, "\" r/min\"") && has(xz, "\" RPM\""), "xiaozhi top r/min->RPM");
  CHECK(!has(vb, "\"%.1fL\""), "gps avg fuel no bare L");
  CHECK(has(vb, "\" L/100km\", FONT_CJK_9, EXT_DIM"), "gps avg fuel L/100km small unit");
  CHECK(has(vb, "drawCjkSpr(148 - cjkStrWidth(\"km/h\", FONT_CJK_12) / 2, 146, \"km/h\""),
        "arc2 km/h CJK12 true lowercase below speed box");
  CHECK(!has(vb, "pdText(148, 150, \"km/h\""), "arc2 km/h not PF_2 smallcaps");
  // 3 无数据灰
  CHECK(has(ui, "g_vd.cabinValid ? (cyber ? TFT_WHITE : C_GOLD) : C_DIM"),
        "king cabin nodata whole --C gray");
  CHECK(has(xz, "kNoData = 0x8410"), "xiaozhi nodata neutral gray const");
  CHECK(has(xz, "\"服务器 --\", FONT_CJK_9, kNoData"), "home server nodata gray");
  CHECK(has(xz, "\"服务 --\", FONT_CJK_9, kNoData"), "home hub nodata gray");
  // 4 颜色语义 King 电压/运行白
  CHECK(has(ui, "? TFT_WHITE : KING_EXT_RED"), "king volt white normal red abnormal");
  CHECK(!has(ui, "color = KING_EXT_CYAN"), "king runtime not cyan");
  // 5 简表色条亮版A
  CHECK(has(ui, "fillRect(cx, cy + 10, 3, 48, SIMPLE_CYAN)"), "simple six bars bright cyan");
  CHECK(!has(ui, "i < 2 ? SIMPLE_CYAN"), "simple bars not first-row only");
  // 6 小智状态色
  CHECK(has(xz, "s_home.serverOk ? kGreen : kRed"), "server ok text green");
  CHECK(has(xz, "s_home.hasHub ? kGreen : kNoData"), "hub all-green text green");
  printf("test_fix27: %d pass, %d fail\n", g_pass, g_fail);
  return g_fail ? 1 : 0;
}

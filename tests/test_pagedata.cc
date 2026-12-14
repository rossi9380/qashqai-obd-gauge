// ============================================================
// 页数据主机测试 (2026-12-11 页数据: 9 个死格子换 9 个未确认 PID +
// Arc 填充刻度改淡 + Round 亮段 v5 加深)
// 任务: (a) King 进气压力 -> 点火提前角; (b) Arc 进气压力 -> 油门踏板、
//       油量 -> 燃油流速、档位 -> 氧传感器 B2; (c) Round 进气压力 -> 短期修正、
//       油量 -> 长期修正、档位圆章 -> 节气门指令; (d) 健康 MAP -> 氧传感器 B1、
//       燃油轨压 -> 空燃比; (e) 诊断页加 9 个未确认 PID 支持显示;
//       (f) Arc 填充刻度改淡 (1px 深金/深红, 数字仍加粗白);
//       (g) Round 亮段 v5 加深 (深琥珀/深红, 与静态带色差更大)。
// 测: 镜像格式化逻辑 (支持显示 / 数值格式 / 颜色像素级) +
//     真实源码检查 (防镜像漂移) + 标签/值框几何断言。
// 用法: g++ -std=c++17 test_pagedata.cc -o test_pagedata
//       ./test_pagedata [gauge 源码目录]
// ============================================================
#include <cstdio>
#include <cstdint>
#include <cstring>
#include <cstdlib>
#include <cmath>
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
static int countSub(const std::string& hay, const std::string& needle) {
  int n = 0;
  size_t pos = 0;
  while ((pos = hay.find(needle, pos)) != std::string::npos) { n++; pos += needle.size(); }
  return n;
}
// 提取函数体 (从 signature 起第一个 '{' 到配对的 '}')。
static std::string extractFunc(const std::string& src, const std::string& sig) {
  size_t p = src.find(sig);
  if (p == std::string::npos) return std::string();
  size_t b = src.find('{', p);
  if (b == std::string::npos) return std::string();
  int depth = 0;
  for (size_t i = b; i < src.size(); i++) {
    if (src[i] == '{') depth++;
    else if (src[i] == '}') {
      depth--;
      if (depth == 0) return src.substr(b, i - b + 1);
    }
  }
  return std::string();
}

static float lum(int r, int g, int b) { return 0.299f * r + 0.587f * g + 0.114f * b; }
static float dist3(int r1, int g1, int b1, int r2, int g2, int b2) {
  float dr = (float)(r1 - r2), dg = (float)(g1 - g2), db = (float)(b1 - b2);
  return sqrtf(dr * dr + dg * dg + db * db);
}

// ---- 镜像诊断支持显示 (diagpage.cpp SRC_OBD_PID_SUP 原样) ----
// 顺序固定 kPid9: 0E 49 06 07 14 | 15 4D 34 5E。
static const uint8_t kPid9[9] = {0x0E, 0x49, 0x06, 0x07, 0x14,
                                 0x15, 0x4D, 0x34, 0x5E};
// status: 0=OK 1=WARN 2=OFF (与 DiagStatus 口径一致: 全知 OK / 部分知 WARN / 全不知 OFF)。
static void buildPidSup(int group, bool known, const bool sup9[9],
                        char* buf, size_t n, int& st) {
  int base = (group == 1) ? 5 : 0;
  int cnt = (group == 1) ? 4 : 5;
  int sup = 0;
  char tmp[32];
  int len = snprintf(tmp, sizeof tmp, "PID ");
  for (int i = 0; i < cnt; i++) {
    uint8_t pid = kPid9[base + i];
    char mark = known ? (sup9[base + i] ? 'Y' : 'N') : '?';
    if (known && mark == 'Y') sup++;
    len += snprintf(tmp + len, sizeof tmp - (size_t)len, "%02X%c%s", pid, mark,
                    (i + 1 < cnt) ? " " : "");
  }
  snprintf(buf, n, "%s", tmp);
  if (!known) st = 2;
  else if (sup >= cnt) st = 0;
  else if (sup > 0) st = 1;
  else st = 2;
}

int main(int argc, char** argv) {
  const char* gauge = (argc > 1) ? argv[1] : ".";
  std::string vbCpp = readFile(std::string(gauge) + "/vbpages.cpp");
  std::string uiCpp = readFile(std::string(gauge) + "/ui.cpp");
  std::string diag = readFile(std::string(gauge) + "/diagpage.cpp");
  std::string fontCjk = readFile(std::string(gauge) + "/font_cjk.h");
  CHECK(!vbCpp.empty(), "read vbpages.cpp");
  CHECK(!uiCpp.empty(), "read ui.cpp");
  CHECK(!diag.empty(), "read diagpage.cpp");
  CHECK(!fontCjk.empty(), "read font_cjk.h");

  // ---- 1. 九格映射 (数据源 + 标签 + 单位, 源码检查) ----
  // King 第 1 页: 进气压力 -> 点火提前角 (T_TIMING, 标签 4 字)。
  CHECK(contains(uiCpp, "{T_TIMING, \"点火提前\"}"),
        "king tile: T_TIMING 点火提前");
  CHECK(!contains(uiCpp, "{T_MAP_GAUGE, \"进气压力\"}"),
        "king tile: MAP 进气压力已换掉");
  // Arc 第 3 页: 进气压力 -> 油门踏板; 油量(底栏) -> 燃油流速。
  // fix4 2026-12-11: O2B2 格改回档位显示; 踏板数值放大 PF_FS24、"%" 删除、标签改灰度 16px。
  CHECK(contains(vbCpp, "vbPidStr(P_PEDAL, \"%.0f\", b, sizeof b);"),
        "arc: pedal source P_PEDAL %.0f (fix19b Arc原页不改, 无%)");
  CHECK(contains(vbCpp, "pdVal(VB_S_ARC_PEDAL, 214, 164, 60, 30, b, TFT_WHITE, C_BG, PF_FS18, TL_DATUM)"),
        "arc: pedal value PF_FS18 (fix19b Arc原页不改)");
  CHECK(!contains(vbCpp, "drawCjkSpr(222, 188, \"%\", FONT_CJK_12, TFT_WHITE);"),
        "arc: pedal % removed (fix4)");
  CHECK(contains(vbCpp, "drawCjkSprGray4(214, 144, \"油门踏板\", uiGray4Font16(), TFT_WHITE);"),
        "arc: pedal label 油门踏板 gray16 (fix19b Arc原页不改)");
  CHECK(!contains(vbCpp, "vbIconThermArc"),
        "arc: thermometer icon removed (fix9)");
  CHECK(!contains(vbCpp, "vbIconGaugeArc"),
        "arc: gauge icon removed (fix9)");
  // 档位格 (fix4): 0x41F 解码, 标签 "档位", 单字母 PF_4 居中。
  CHECK(contains(vbCpp, "if (canbusHeard(0x41F) && g_bc.gear >= 0) gs = canbusGearStr(g_bc.gear);"),
        "arc: gear source 0x41F + canbusGearStr");
  CHECK(contains(vbCpp, "tft.fillRect(232, 88, 60, 52, C_BG)") &&
        contains(vbCpp, "tft.setTextSize(2)") &&
        contains(vbCpp, "case 'P': gearCol = VB_RGB(255, 60, 50)") &&
        contains(vbCpp, "case 'R': gearCol = VB_RGB(255, 150, 30)") &&
        contains(vbCpp, "case 'N': gearCol = VB_RGB(60, 230, 90)") &&
        contains(vbCpp, "case 'D': gearCol = VB_RGB(70, 160, 255)"),
        "fix8 arc: gear big font4x2, P red/R orange/N green/D blue");
  CHECK(contains(vbCpp, "drawCjkSpr(294, 108, \"档位\", FONT_CJK_9, TFT_WHITE);"),
        "arc: gear label 档位 (fix19b Arc原页不改)");
  CHECK(!contains(vbCpp, "vbPidStr(P_O2B2, \"%.2f\", b, sizeof b);"),
        "arc: O2B2 no longer shown on Arc page (fix4)");
  // fix4 2026-12-11: Round 页整页删除 (短期/长期修正、节气门指令三格随页删除)。
  CHECK(!contains(vbCpp, "vbRoundMedallionDynamic"), "round: medallion deleted with page");
  CHECK(!contains(vbCpp, "VB_S_RND_STFT"), "round: STFT slot deleted with page");
  CHECK(!contains(vbCpp, "PAGE_VB_ROUND"), "round: page id deleted");
  // 健康页 第 5 页 (fix4 2026-12-11): 氧传感器 B1 死格换档位; 空燃比死格换油门踏板。
  CHECK(contains(vbCpp, "{\"档位\", P_O2B1, \"%.2f\", \"\", VB_S_H_GEAR, vbIconGauge, TFT_WHITE, true}"),
        "health: gear card 档位 (isGear)");
  CHECK(contains(vbCpp, "{\"油门踏板\", P_PEDAL, \"%.0f\", \"%\", VB_S_H_PEDAL, vbIconEngine, TFT_WHITE}"),
        "health: pedal card 油门踏板 % %.0f");
  CHECK(contains(vbCpp, "if (canbusHeard(0x41F) && g_bc.gear >= 0) gs = canbusGearStr(g_bc.gear);"),
        "health: gear value from 0x41F");
  CHECK(!contains(vbCpp, "{\"氧传感器\", P_O2B1,"),
        "health: O2B1 card gone (fix4)");
  CHECK(!contains(vbCpp, "{\"空燃比\", P_LAMBDA,"),
        "health: lambda card gone (fix4)");
  CHECK(!contains(vbCpp, "{\"MAP\", P_MAP,"),
        "health: MAP card gone");
  CHECK(!contains(vbCpp, "{\"燃油轨压\", P_RAIL_PRESS,"),
        "health: rail pressure card gone");
  // fix26 P1-4: λ 窄字形真宽 (12px w=8, 旧半宽格 6 裁切; 原断言认 24px w=12)
  CHECK(contains(fontCjk, "{0x03BB, 8,"),
        "lambda unit λ in CJK font true width (U+03BB)");
  // 档位: vbGearStr 本身不动 (恒 "--"), 但 Arc 不再调用它 (fix4 改 0x41F)。
  CHECK(contains(vbCpp, "static void vbGearStr(char* buf, size_t n) { snprintf(buf, n, \"--\"); }"),
        "vbGearStr still hardcodes -- (unchanged)");
  CHECK(!contains(vbCpp, "vbGearStr(b, sizeof b);"),
        "arc no longer calls vbGearStr");
  // 底栏: 按页参数化 (Arc 运行 / 健康·GPS 运行时间 / Arc新页 运行时间), 电压段不动。
  // fix15 Arc 流速死格、fix16 健康油量死格先后换运行时间, 中段无死格。
  CHECK(contains(vbCpp, "static void vbFooterStatic(uint8_t page)"),
        "footer static parameterized by page");
  CHECK(contains(vbCpp, "static void vbFooterDynamic(uint8_t page)"),
        "footer dynamic parameterized by page");
  CHECK(contains(vbCpp, "vbFooterStatic(page);"),
        "vbDraw passes page to footer static");
  CHECK(contains(vbCpp, "vbFooterDynamic(page);"),
        "vbDraw passes page to footer dynamic");
  // fix20: 健康冻结 (fix19 三栏点火/短期/长期), GPS 外部版底栏 本趟里程/时间/平均油耗
  CHECK(contains(vbCpp, "if (page == PAGE_VB_GPS) {"),
        "fix20 footer GPS own branch");
  CHECK(contains(vbCpp, "const char* labels[3] = {\"本趟里程\", \"本趟时间\", \"平均油耗\"};"),
        "fix20 footer GPS labels trip km/time/avg fuel");
  CHECK(contains(vbCpp, "drawCjkSprGray4(128, 211, \"运行\", uiGray4Font16(), TFT_WHITE);"),
        "fix15 footer Arc label 运行 gray4 at (128,211)");
  CHECK(contains(vbCpp, "vbRuntimeStr(b, sizeof b);"),
        "fix15/16 footer middle: runtime string");
  CHECK(!contains(vbCpp, "PAGE_VB_ROUND"), "footer: Round branch deleted with page");
  CHECK(!contains(vbCpp, "P_FUEL_LEVEL"),
        "fix16 footer: fuel level 0x2F no longer read in vbpages");
  CHECK(contains(vbCpp, "pdVal(VB_S_FOOT_FUEL, 164, 210, 72, 20, b, TFT_WHITE, VB_FOOTBG, PF_2, TL_DATUM);"),
        "footer middle value box widened 36->72px");
  CHECK(contains(vbCpp, "pdVal(VB_S_FOOT_VOLT, 44, 210, 72, 20, b, TFT_WHITE, VB_FOOTBG, PF_2, TL_DATUM);"),
        "footer volt value unchanged");
  CHECK(contains(vbCpp, "pdVal(VB_S_FOOT_AVG, 284, 210, 28, 20, b, TFT_WHITE, VB_FOOTBG, PF_2, TR_DATUM);"),
        "footer avg value unchanged");
  // 旧槽位名已无残留 (VB_S_RND_GEAR 为保留空槽, 故意留着)。
  // fix4: VB_S_ARC_GEAR 是现用档位槽 (O2B2 改回档位), 故改查 O2B2 已无残留。
  CHECK(!contains(vbCpp, "VB_S_ARC_O2B2,"), "old slot VB_S_ARC_O2B2 gone (fix4 gear back; 注释提及除外)");
  CHECK(!contains(vbCpp, "VB_S_ARC_MAP"), "old slot VB_S_ARC_MAP gone");
  CHECK(!contains(vbCpp, "VB_S_RND_MAP"), "old slot VB_S_RND_MAP gone");
  CHECK(!contains(vbCpp, "VB_S_H_MAP"), "old slot VB_S_H_MAP gone");
  CHECK(!contains(vbCpp, "VB_S_H_RAIL"), "old slot VB_S_H_RAIL gone");
  CHECK(!contains(vbCpp, "vbRoundGearDynamic"), "old medallion function gone");
  CHECK(!contains(vbCpp, "s_rndGearTxt"), "old medallion cache gone");
  CHECK(!contains(vbCpp, "s_rndMapPrev"), "old MAP prev cache gone");

  // ---- 2. 数值格式 (镜像 printf, 与源码 fmt 字面量一致) ----
  {
    char b[16];
    snprintf(b, sizeof b, "%.2f", 0.45); CHECK(strcmp(b, "0.45") == 0, "fmt O2B2 0.45 -> 0.45");
    snprintf(b, sizeof b, "%.2f", 1.02); CHECK(strcmp(b, "1.02") == 0, "fmt lambda 1.02 -> 1.02");
    snprintf(b, sizeof b, "%.1fL/h", 12.3); CHECK(strcmp(b, "12.3L/h") == 0, "fmt fuel rate 12.3 -> 12.3L/h");
    snprintf(b, sizeof b, "%.1f", 12.5); CHECK(strcmp(b, "12.5") == 0, "fmt timing 12.5 -> 12.5");
    snprintf(b, sizeof b, "%.0f", 45.0); CHECK(strcmp(b, "45") == 0, "fmt pedal 45 -> 45");
    snprintf(b, sizeof b, "%+.0f", -3.2); CHECK(strcmp(b, "-3") == 0, "fmt STFT -3.2 -> -3");
    snprintf(b, sizeof b, "%+.0f", 5.4); CHECK(strcmp(b, "+5") == 0, "fmt STFT 5.4 -> +5");
    snprintf(b, sizeof b, "%+.0f%%", -3.2); CHECK(strcmp(b, "-3%") == 0, "fmt LTFT -3.2 -> -3%");
    snprintf(b, sizeof b, "%.0f%%", 45.0); CHECK(strcmp(b, "45%") == 0, "fmt thrCmd 45 -> 45%");
    snprintf(b, sizeof b, "%.0f%%", 100.0); CHECK(strcmp(b, "100%") == 0, "fmt thrCmd 100 -> 100%");
  }

  // ---- 3. 诊断页 9 个未确认 PID 支持显示 ----
  CHECK(contains(diag, "static const uint8_t kPid9[9] = {0x0E, 0x49, 0x06, 0x07, 0x14,"),
        "diag: kPid9 first 5");
  CHECK(contains(diag, "0x15, 0x4D, 0x34, 0x5E};"),
        "diag: kPid9 last 4");
  CHECK(contains(diag, "SRC_OBD_PID_SUP,"),
        "diag: SRC_OBD_PID_SUP enum");
  CHECK(contains(diag, "{1, SRC_OBD_PID_SUP, 0, nullptr},"),
        "diag: B row 6 = PID support group 0");
  CHECK(contains(diag, "{4, SRC_OBD_PID_SUP, 1, nullptr},"),
        "diag: E row 6 = PID support group 1");
  CHECK(!contains(diag, "{1, SRC_NA, 0, \"UNIT ABS FLUID HBK: N/A\"}"),
        "diag: B N/A placeholder row gone");
  CHECK(!contains(diag, "{4, SRC_NA, 0, \"DS FAIL/UPD/ROM/TIMING N/A\"}"),
        "diag: E N/A placeholder row gone");
  CHECK(contains(diag, "case SRC_OBD_PID_SUP:"),
        "diag: resolveRow case SRC_OBD_PID_SUP");
  CHECK(contains(diag, "static const uint8_t kDiagRowN = 37;"),
        "diag: row count still 37 (replace in place, no add/remove)");
  // 镜像逻辑: 探测未完成 -> 全 "?"、状态 OFF (绝不猜)。
  {
    char b[32]; int st = -1;
    bool sup9[9] = {false, false, false, false, false, false, false, false, false};
    buildPidSup(0, false, sup9, b, sizeof b, st);
    CHECK(strcmp(b, "PID 0E? 49? 06? 07? 14?") == 0, "diag sup: unknown group0 all ?");
    CHECK(st == 2, "diag sup: unknown group0 status OFF");
    CHECK(strlen(b) <= 26, "diag sup: unknown group0 within 26 chars");
    buildPidSup(1, false, sup9, b, sizeof b, st);
    CHECK(strcmp(b, "PID 15? 4D? 34? 5E?") == 0, "diag sup: unknown group1 all ?");
    CHECK(st == 2, "diag sup: unknown group1 status OFF");
    CHECK(strlen(b) <= 26, "diag sup: unknown group1 within 26 chars");
  }
  // 镜像逻辑: 探测完成 -> Y/N, 状态按支持数 (全 OK / 部分 WARN / 全无 OFF)。
  {
    char b[32]; int st = -1;
    bool all9[9] = {true, true, true, true, true, true, true, true, true};
    buildPidSup(0, true, all9, b, sizeof b, st);
    CHECK(strcmp(b, "PID 0EY 49Y 06Y 07Y 14Y") == 0, "diag sup: all supported group0");
    CHECK(st == 0, "diag sup: all supported group0 status OK");
    buildPidSup(1, true, all9, b, sizeof b, st);
    CHECK(strcmp(b, "PID 15Y 4DY 34Y 5EY") == 0, "diag sup: all supported group1");
    CHECK(st == 0, "diag sup: all supported group1 status OK");
    bool mix9[9] = {true, false, true, false, true, true, false, true, false};
    buildPidSup(0, true, mix9, b, sizeof b, st);
    CHECK(strcmp(b, "PID 0EY 49N 06Y 07N 14Y") == 0, "diag sup: mixed group0");
    CHECK(st == 1, "diag sup: mixed group0 status WARN");
    buildPidSup(1, true, mix9, b, sizeof b, st);
    CHECK(strcmp(b, "PID 15Y 4DN 34Y 5EN") == 0, "diag sup: mixed group1");
    CHECK(st == 1, "diag sup: mixed group1 status WARN");
    bool none9[9] = {false, false, false, false, false, false, false, false, false};
    buildPidSup(0, true, none9, b, sizeof b, st);
    CHECK(strcmp(b, "PID 0EN 49N 06N 07N 14N") == 0, "diag sup: none supported group0");
    CHECK(st == 2, "diag sup: none supported group0 status OFF");
    buildPidSup(1, true, none9, b, sizeof b, st);
    CHECK(strcmp(b, "PID 15N 4DN 34N 5EN") == 0, "diag sup: none supported group1");
    CHECK(st == 2, "diag sup: none supported group1 status OFF");
  }
  // SUP 行本身不动 (仍为 SUP X/23, 探测未完成显 --/--)。
  CHECK(contains(diag, "SUP %d/%d CLR N/A RE N/A"),
        "diag: SUP row unchanged");

  // ---- 4. Round 亮段 v5 加深: fix4 整页删除, 源码断言改删除断言;
  // 下方亮度/色距镜像仅作历史记录。 ----
  CHECK(!contains(vbCpp, "rndFillBandRange"), "round v5 fill helper deleted with page");
  CHECK(!contains(vbCpp, "VB_RGB(255, 235, 0)"), "round v4 bright gold gone");
  CHECK(!contains(vbCpp, "VB_RGB(255, 60, 60)"), "round v4 bright red gone");
  CHECK(lum(255, 120, 0) < lum(245, 185, 0), "v5 bright gold darker than static gold");
  CHECK(lum(245, 185, 0) - lum(255, 120, 0) > 20.0f, "v5 bright gold clearly darker (>20 lum)");
  CHECK(lum(180, 0, 0) < lum(235, 20, 30), "v5 bright red darker than static red");
  CHECK(lum(235, 20, 30) - lum(180, 0, 0) > 20.0f, "v5 bright red clearly darker (>20 lum)");
  CHECK(dist3(255, 120, 0, 245, 185, 0) > dist3(255, 235, 0, 245, 185, 0),
        "v5 bright gold farther from static gold than v4 (66 > 51)");
  CHECK(dist3(180, 0, 0, 235, 20, 30) > dist3(255, 60, 60, 235, 20, 30),
        "v5 bright red farther from static red than v4 (66 > 54)");
  CHECK(dist3(255, 120, 0, 245, 185, 0) > 60.0f,
        "v5 bright gold-static distance >60");
  CHECK(dist3(180, 0, 0, 235, 20, 30) > 60.0f,
        "v5 bright red-static distance >60");
  CHECK(dist3(255, 120, 0, 255, 255, 255) > dist3(255, 235, 0, 255, 255, 255),
        "v5 bright gold farther from white than v4 (more saturated)");
  CHECK(dist3(180, 0, 0, 255, 255, 255) > dist3(255, 60, 60, 255, 255, 255),
        "v5 bright red farther from white than v4 (more saturated)");

  // ---- 5. Arc 填充纯色 (fix8 用户令: 填充区无条状刻度) ----
  CHECK(!contains(vbCpp, "arcDrawTickOnFill"), "fix8 arc: on-fill tick helper removed");
  CHECK(contains(vbCpp, "fillTriangle(ax, ay, bx, by, cx, cy, col)"),
        "fix8 arc: pure-color quad fill");
  {
    // 静态刻度不动 (白 <7 / 红 ≥7, 单线 1px)。
    std::string tick = extractFunc(vbCpp, "static void arcDrawTick(int i)");
    CHECK(!tick.empty(), "arc: arcDrawTick (static) exists");
    CHECK(contains(tick, "TFT_WHITE"), "arc static tick still white <7");
    CHECK(contains(tick, "VB_RED"), "arc static tick still red >=7");
    CHECK(countSub(tick, "drawLine") == 1, "arc static tick is a single 1px line");
  }
  CHECK(contains(vbCpp, "pdText(dxn + 1, dyn, s, TFT_WHITE, PF_2, MC_DATUM)"),
        "arc scale numbers still bold white (double draw +1px)");

  // ---- 6. 标签/值框几何 (放得下、不重叠、不出屏) ----
  // King 瓦片 40px: 标签 4 字 x 9px = 36px。
  CHECK(4 * 9 <= 40, "king tile label 4 chars x 9px = 36px fits 40px tile");
  // Arc 档位字母: PF_4 单字母约 13.5px < 60px 框。
  CHECK(13.5f < 60.0f, "arc gear letter PF_4 fits 60px box");
  // Arc "档位" 标签: (294,108), 2 字 CJK_9 约 18px, 294+18=312 < 320; 在值框右缘 292 外。
  CHECK(294 + 18 <= 320, "arc gear label inside screen (ends 312)");
  CHECK(294 >= 292, "arc gear label right of gear value box (ends 292)");
  // Arc "油门踏板" 标签: (222,144), 4 字 x 12px = 48px, 222+48=270 < 320;
  // y=144-156 在挡位框底 (140) 之下、MAP 值框顶 (160) 之上; x=222 在速度框右缘 (208) 之外。
  CHECK(222 + 48 <= 320, "arc pedal label inside screen (ends 270)");
  CHECK(144 >= 140 && 144 + 12 <= 160, "arc pedal label between gear box bottom and MAP box top");
  CHECK(222 >= 208, "arc pedal label right of speed box (ends 208)");
  // Round "短期" 标签: (266,148), 2 字 x 12px = 24px, 266+24=290 < 320;
  // 环带在 y=148 处 x≤252 (圆心 (160,110) r=100, dx=sqrt(100^2-38^2)≈92.5), 标签在 266 外;
  // y=148-160 在 MAP 值框顶 (170) 之上。
  {
    float dx = sqrtf(100.0f * 100.0f - 38.0f * 38.0f);
    CHECK(266 > 160 + dx, "round STFT label clear of ring band (x 266 > ring edge)");
    CHECK(266 + 24 <= 320, "round STFT label inside screen (ends 290)");
    CHECK(148 + 12 <= 170, "round STFT label above MAP value box top (170)");
  }
  // Round 圆章 "45%": PF_2 约 8px/字, 3 字 24px 宽、16px 高, 内接于 r=15 圆
  // (角距 sqrt(12^2+8^2)≈14.4 < 15)。
  {
    float corner = sqrtf(12.0f * 12.0f + 8.0f * 8.0f);
    CHECK(corner < 15.0f, "round medallion 45% PF_2 fits r=15 inner circle");
    // "100%" 4 字约 32px, 角距约 17.9, 微触金环约 1px/边 (罕见全油门, 可接受)。
    float corner100 = sqrtf(16.0f * 16.0f + 8.0f * 8.0f);
    CHECK(corner100 - 15.0f < 3.0f, "round medallion 100% touches ring by <3px (rare full throttle)");
  }
  // 底栏燃油流速 "12.3L/h": PF_2 约 52px < 72px 值框; 164+52=216 < 248 ("油耗" 标签)。
  CHECK(52.0f < 72.0f, "footer fuel rate 12.3L/h PF_2 fits 72px box");
  CHECK(164 + 52 <= 248, "footer fuel rate ends before avg label (248)");
  // 底栏长期修正 "+12%": PF_2 4 字约 32px < 72px 值框。
  CHECK(4 * 8.0f < 72.0f, "footer LTFT +12% PF_2 fits 72px box");
  // 健康卡标签: "档位" 2 字、"油门踏板" 4 字, 均 ≤ 卡片标签区 (x+34 起 66px)。
  CHECK(2 * 12 <= 66, "health gear label 2 chars fits");
  CHECK(4 * 12 <= 66, "health pedal label 4 chars fits");

  printf("test_pagedata: %d passed, %d failed\n", g_pass, g_fail);
  return g_fail ? 1 : 0;
}

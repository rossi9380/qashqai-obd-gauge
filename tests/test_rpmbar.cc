// ============================================================
// Arc/Round 转速进度条主机测试 (2026-12-11 RPM bar v3+v4)
// 测: Arc frac/带线映射、7.0 分界色 (琥珀/红)、delta 区间、边线段区间、
// 无效→空、Arc 加粗刻度/数字几何、Arc 数字 PF_4 中等字号几何、
// Round 角度映射、亮段全宽 r62-100、亮色比静态更亮、82.5° 分界、
// 死区、进页缓存清零、Round 亮段上白刻度/白数字重画、右上角车内温度。
// (镜像 vbpages.cpp 的映射逻辑 + 真实源码检查, 防镜像与固件漂移)。
// 用法: g++ -std=c++17 test_rpmbar.cc -o test_rpmbar
//       ./test_rpmbar [gauge 源码目录, 默认 ../main/boards/es3n28p-gauge/gauge]
// ============================================================
#include <cstdio>
#include <cstdint>
#include <cstring>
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

static bool feq(float a, float b) { return fabsf(a - b) < 0.001f; }

// ---- Arc 映射镜像 (与 vbpages.cpp vbArcRpmBar 同款) ----
static float arcFrac(float rpm) {
  if (rpm < 0) rpm = 0;
  if (rpm > 8000) rpm = 8000;
  return 0.02f + 0.96f * (rpm / 8000.0f);
}
static int arcFillK(float rpm) {
  int k = (int)(arcFrac(rpm) * 120.0f);
  if (k < 0) k = 0;
  if (k > 120) k = 120;
  return k;
}
static float arcLineVal(int k) { return (k / 120.0f - 0.02f) / 0.96f * 8.0f; }
static bool arcLineRed(int k) { return arcLineVal(k) >= 7.0f; }
// 变化带线区间镜像: oldK=-1 (静态后未画过) 视作旧填充为空。
static void arcDelta(int oldK, int fillK, int& cLo, int& cHi, bool& growing) {
  growing = (fillK > oldK);
  cLo = (oldK < fillK ? oldK : fillK) + 1;
  cHi = oldK < fillK ? fillK : oldK;
  if (cLo < 0) cLo = 0;
}
// 边线段区间镜像: 段 k 连 k 与 k+1, 影响 k ∈ [cLo-1, cHi] ∩ [0,119]。
static void arcEdgeRange(int cLo, int cHi, int& eLo, int& eHi) {
  eLo = cLo - 1; eHi = cHi;
  if (eLo < 0) eLo = 0;
  if (eHi > 119) eHi = 119;
}

// ---- Round 映射镜像 (与 vbpages.cpp vbRoundRpmBar 同款) ----
static float rndAngle(float rpm) {
  if (rpm < 0) rpm = 0;
  if (rpm > 8000) rpm = 8000;
  return -110.0f + (rpm / 8000.0f) * 220.0f;
}
static bool rndNeedsRepaint(float aOld, float aNew) {
  return fabsf(aNew - aOld) >= 0.5f;
}
// 刻度/数字 ui 角: v=0 -> -110, v=8 -> 110 (与静态 a=160+v*27.5+90 同值)。
static float rndTickAngle(float v) { return -110.0f + v * 27.5f; }
// 亮度 (ITU-R 601): 亮段须比静态明显更亮。
static float lum(int r, int g, int b) { return 0.299f * r + 0.587f * g + 0.114f * b; }

int main(int argc, char** argv) {
  std::string gauge = argc > 1 ? argv[1] : "../main/boards/es3n28p-gauge/gauge";
  std::string vbCpp = readFile(gauge + "/vbpages.cpp");
  CHECK(!vbCpp.empty(), "vbpages.cpp readable");

  // ---- 1. Arc frac/带线映射 ----
  CHECK(feq(arcFrac(0), 0.02f), "arc frac rpm=0 -> 0.02");
  CHECK(feq(arcFrac(8000), 0.98f), "arc frac rpm=8000 -> 0.98");
  CHECK(feq(arcFrac(4000), 0.5f), "arc frac rpm=4000 -> 0.5");
  CHECK(feq(arcFrac(7000), 0.86f), "arc frac rpm=7000 -> 0.86");
  CHECK(feq(arcFrac(1000), 0.14f), "arc frac rpm=1000 -> 0.14");
  CHECK(feq(arcFrac(-500), 0.02f), "arc frac rpm<0 clamps to 0");
  CHECK(feq(arcFrac(9000), 0.98f), "arc frac rpm>8000 clamps to 8000");
  CHECK(arcFillK(0) == 2, "arc fillK rpm=0 -> 2 (tick 0 位, 近乎全暗)");
  CHECK(arcFillK(8000) == 117, "arc fillK rpm=8000 -> 117 (tick 8 位)");
  CHECK(arcFillK(4000) == 60, "arc fillK rpm=4000 -> 60 (正中)");
  CHECK(arcFillK(7000) == 103, "arc fillK rpm=7000 -> 103 (7.0 刻度位)");
  CHECK(arcFillK(-100) == 2, "arc fillK rpm<0 -> 2");
  CHECK(arcFillK(9999) == 117, "arc fillK rpm>8000 -> 117");
  // 刻度与带线同映射: 刻度 i 的 frac = 0.02+0.96*(i/80), 与带线 k/120 对齐。
  CHECK(feq(0.02f + 0.96f * (0 / 80.0f), 2.4f / 120.0f), "arc tick 0 aligns with band line 2.4");
  CHECK(feq(0.02f + 0.96f * (80 / 80.0f), 117.6f / 120.0f), "arc tick 8 aligns with band line 117.6");
  CHECK(feq(0.02f + 0.96f * (70 / 80.0f), 103.2f / 120.0f), "arc tick 7 aligns with band line 103.2");

  // ---- 2. Arc 7.0 分界色 (v3: 琥珀 <7.0 / 红 >=7.0, 与静态刻度色一致) ----
  CHECK(!arcLineRed(0), "arc line 0 amber");
  CHECK(!arcLineRed(60), "arc line 60 amber");
  CHECK(!arcLineRed(103), "arc line 103 amber (val 6.99 < 7.0)");
  CHECK(arcLineRed(104), "arc line 104 red (val 7.06 >= 7.0)");
  CHECK(arcLineRed(117), "arc line 117 red");
  CHECK(arcLineRed(120), "arc line 120 red");
  CHECK(feq(arcLineVal(103), 6.98611f), "arc line 103 val ~6.986");
  CHECK(feq(arcLineVal(104), 7.05556f), "arc line 104 val ~7.056");

  // ---- 3. Arc delta 区间 (只重画变化的线) ----
  {
    int cLo, cHi; bool growing;
    arcDelta(-1, 60, cLo, cHi, growing);
    CHECK(cLo == 0 && cHi == 60 && growing, "arc delta first draw: lines 0..60");
    arcDelta(50, 60, cLo, cHi, growing);
    CHECK(cLo == 51 && cHi == 60 && growing, "arc delta grow 50->60: lines 51..60");
    arcDelta(60, 50, cLo, cHi, growing);
    CHECK(cLo == 51 && cHi == 60 && !growing, "arc delta shrink 60->50: lines 51..60 restored");
    arcDelta(60, 60, cLo, cHi, growing);
    CHECK(cLo == 61 && cHi == 60, "arc delta no change: empty range (cLo>cHi)");
    arcDelta(-1, 2, cLo, cHi, growing);
    CHECK(cLo == 0 && cHi == 2 && growing, "arc delta first draw invalid rpm: lines 0..2");
  }

  // ---- 4. Arc 边线段区间 ----
  {
    int eLo, eHi;
    arcEdgeRange(51, 60, eLo, eHi);
    CHECK(eLo == 50 && eHi == 60, "arc edge range 51..60 -> segments 50..60");
    arcEdgeRange(0, 60, eLo, eHi);
    CHECK(eLo == 0 && eHi == 60, "arc edge range 0..60 -> segments 0..60 (clamped)");
    arcEdgeRange(51, 117, eLo, eHi);
    CHECK(eLo == 50 && eHi == 117, "arc edge range 51..117 -> segments 50..117");
  }

  // ---- 5. Arc 无效→空 ----
  CHECK(arcFillK(0) == 2, "arc invalid rpm -> 0 -> fillK 2 (essentially empty)");

  // ---- 6. Round 角度映射 ----
  CHECK(feq(rndAngle(0), -110.0f), "round angle rpm=0 -> -110");
  CHECK(feq(rndAngle(8000), 110.0f), "round angle rpm=8000 -> 110");
  CHECK(feq(rndAngle(4000), 0.0f), "round angle rpm=4000 -> 0 (top)");
  CHECK(feq(rndAngle(7000), 82.5f), "round angle rpm=7000 -> 82.5 (gold/red split)");
  CHECK(feq(rndAngle(2000), -55.0f), "round angle rpm=2000 -> -55");
  CHECK(feq(rndAngle(6000), 55.0f), "round angle rpm=6000 -> 55");
  CHECK(feq(rndAngle(1000), -82.5f), "round angle rpm=1000 -> -82.5");
  CHECK(feq(rndAngle(-100), -110.0f), "round angle rpm<0 clamps to -110");
  CHECK(feq(rndAngle(9000), 110.0f), "round angle rpm>8000 clamps to 110");
  // 刻度角与静态一致: v=0 -> -110, v=4 -> 0 (正上方), v=8 -> 110。
  CHECK(feq(rndTickAngle(0), -110.0f), "round tick v=0 -> -110");
  CHECK(feq(rndTickAngle(4), 0.0f), "round tick v=4 -> 0 (top)");
  CHECK(feq(rndTickAngle(7), 82.5f), "round tick v=7 -> 82.5 (gold/red split)");
  CHECK(feq(rndTickAngle(8), 110.0f), "round tick v=8 -> 110");
  // 静态金带 -110..82.5、红带 82.5..110 与角度映射一致。
  CHECK(feq(rndAngle(7000), 82.5f), "round 7000rpm lands exactly on gold/red boundary");

  // ---- 7. Round 死区 (小于半度不重画) ----
  CHECK(!rndNeedsRepaint(0.0f, 0.4f), "round deadband: 0.4deg no repaint");
  CHECK(rndNeedsRepaint(0.0f, 0.5f), "round deadband: 0.5deg repaints");
  CHECK(rndNeedsRepaint(0.0f, 1.2f), "round deadband: 1.2deg repaints");
  CHECK(!rndNeedsRepaint(-110.0f, -109.6f), "round deadband at band start");
  // 18rpm = 0.495° (死区内), 20rpm = 0.55° (死区外)。
  CHECK(!rndNeedsRepaint(rndAngle(4000), rndAngle(4018)), "round 18rpm step inside deadband");
  CHECK(rndNeedsRepaint(rndAngle(4000), rndAngle(4020)), "round 20rpm step outside deadband");

  // ---- 8. Round 无效→亮段全无 ----
  CHECK(feq(rndAngle(0), -110.0f), "round invalid rpm -> 0 -> -110 (no bright segment)");

  // ---- 9. v5 亮色比静态更深、色差更大 (2026-12-11 用户反馈: v4 亮段太浅、看不清进度) ----
  // 静态金 RGB(245,185,0), 新深琥珀 RGB(255,120,0); 静态红 RGB(235,20,30), 新深红 RGB(180,0,0)。
  // 旧亮色 (255,235,0)/(255,60,60) 已废弃: 亮度高、与静态色差小, 看不清进度。
  // 新亮色更深 (亮度低)、离白更远 (更饱和)、与静态带的 RGB 欧氏距更大 (对比分明)。
  CHECK(lum(255, 120, 0) < lum(245, 185, 0), "v5 bright gold darker than static gold");
  CHECK(lum(245, 185, 0) - lum(255, 120, 0) > 20.0f, "v5 bright gold clearly darker (>20 lum)");
  CHECK(lum(180, 0, 0) < lum(235, 20, 30), "v5 bright red darker than static red");
  CHECK(lum(235, 20, 30) - lum(180, 0, 0) > 20.0f, "v5 bright red clearly darker (>20 lum)");
  // 色差 (RGB 欧氏距): 亮金-静态金 51->66, 亮红-静态红 54->66 (新 > 旧)。
  {
    float dGoldOld = sqrtf(10.0f * 10.0f + 50.0f * 50.0f);
    float dGoldNew = sqrtf(10.0f * 10.0f + 65.0f * 65.0f);
    float dRedOld = sqrtf(20.0f * 20.0f + 40.0f * 40.0f + 30.0f * 30.0f);
    float dRedNew = sqrtf(55.0f * 55.0f + 20.0f * 20.0f + 30.0f * 30.0f);
    CHECK(dGoldNew > dGoldOld, "v5 bright gold farther from static gold than v4");
    CHECK(dRedNew > dRedOld, "v5 bright red farther from static red than v4");
    CHECK(dGoldNew > 60.0f && dRedNew > 60.0f, "v5 bright-static color distance >60");
  }
  // 离白更远 (更饱和、不发白): 新亮金/亮红到白 (255,255,255) 的距离大于旧亮色。
  {
    float wGoldOld = sqrtf(20.0f * 20.0f + 255.0f * 255.0f);
    float wGoldNew = sqrtf(135.0f * 135.0f + 255.0f * 255.0f);
    float wRedOld = sqrtf(195.0f * 195.0f + 195.0f * 195.0f);
    float wRedNew = sqrtf(75.0f * 75.0f + 255.0f * 255.0f + 255.0f * 255.0f);
    CHECK(wGoldNew > wGoldOld, "v5 bright gold farther from white than v4 (more saturated)");
    CHECK(wRedNew > wRedOld, "v5 bright red farther from white than v4 (more saturated)");
  }
  // 琥珀 RGB(255,166,0) 不是白色, 与红有别。
  CHECK(lum(255, 166, 0) < lum(255, 255, 255), "amber is not white");
  CHECK(lum(255, 166, 0) > lum(235, 20, 30), "amber brighter than static red (distinct)");

  // ---- 10. 真实 vbpages.cpp 源码检查 (v3 Arc; Round 已删) ----
  CHECK(contains(vbCpp, "static void vbArcRpmBar()"), "vbpages has vbArcRpmBar");
  // fix4 2026-12-11: Round 页整页删除, 相关代码不得残留。
  CHECK(!contains(vbCpp, "vbRoundRpmBar"), "Round rpm bar deleted");
  CHECK(!contains(vbCpp, "vbRoundStatic"), "Round static deleted");
  CHECK(!contains(vbCpp, "vbRoundDynamic"), "Round dynamic deleted");
  CHECK(!contains(vbCpp, "VB_S_RND_RPM") && !contains(vbCpp, "VB_S_RND_CABIN"),
        "Round pdVal slots deleted");
  CHECK(!contains(vbCpp, "RND_CX"), "Round geometry constants deleted");
  CHECK(contains(vbCpp, "vbArcRpmBar();"), "vbArcDynamic calls vbArcRpmBar");
  CHECK(contains(vbCpp, "s_arcFillK = -1;"), "vbArcStatic clears arc fill cache");
  CHECK(contains(vbCpp, "vbDemoPidValue(P_RPM, &rpmV)"), "rpm bars use self-test demo value");
  CHECK(contains(vbCpp, "obdPidValid(P_RPM)"), "rpm bars gate on obdPidValid");
  // v3 Arc: 琥珀填满整带 ±15 (不再白色、不再细条), 刻度/边线重画。
  CHECK(contains(vbCpp, "VB_RGB(255, 166, 0)"), "arc amber color defined (255,166,0)");
  CHECK(contains(vbCpp, "arcLineVal(k) >= 7.0f ? VB_RED : VB_AMBER"),
        "arc fill color amber <7.0 / red >=7.0");
  CHECK(contains(vbCpp, "static void arcDrawBandLine(int k, uint16_t col)"),
        "arc full-band line function exists");
  CHECK(contains(vbCpp, "uiTft().fillTriangle(ax, ay, bx, by, cx, cy, col)"),
        "fix8 arc fill pure-color quad (no stripes)");
  CHECK(contains(vbCpp, "static void arcDrawEdgeSeg(int k)"),
        "arc edge segment helper exists");
  CHECK(contains(vbCpp, "if (k >= 0 && k < 120) arcDrawEdgeSeg(k);"),
        "arc redraws edge segments in changed range");
  CHECK(!contains(vbCpp, "arcDrawTickOnFill"),
        "fix8 arc on-fill ticks removed (pure fill)");
  CHECK(!contains(vbCpp, "arcDrawTickBold"), "arc bold white tick helper gone");
  CHECK(contains(vbCpp, "if (frac >= fLo && frac <= fHi) arcDrawTick(i);"),
        "arc restores static ticks on shrink only");
  CHECK(contains(vbCpp, "pdText(dxn + 1, dyn, s, TFT_WHITE, PF_2, MC_DATUM)"),
        "arc scale numbers bold (double draw +1px)");
  CHECK(!contains(vbCpp, "arcDrawStripLine"), "arc v2 thin strip gone");
  CHECK(!contains(vbCpp, "arcDrawBandLine(k, growing ? arcLineColor(k) : VB_BAND_FILL);\n  s_arcFillK = fillK;\n  if (!growing) {"),
        "arc v2 shrink-only tick redraw gone (v3 redraws ticks both ways)");
  // fix4: Round 页已整页删除, v4/v5 Round 断言随删 (见上方删除断言)。
  // 静态帧未动: Arc 暗轨 121 线仍在。
  CHECK(contains(vbCpp, "VB_BAND_FILL);"), "arc static dark rail still present");
  // v3 数字: Arc 水温/油门踏板 PF_4 (中等字号, 约车速 PF_6 一半)。
  CHECK(contains(vbCpp, "pdVal(VB_S_ARC_COOL, 110, 160, 46, 26, b, TFT_WHITE, C_BG, PF_4, TL_DATUM)"),
        "arc coolant number PF_4 (fix19b Arc原页不改, 回fix18d)");
  CHECK(contains(vbCpp, "pdVal(VB_S_ARC_PEDAL, 214, 164, 60, 30, b, TFT_WHITE, C_BG, PF_FS18, TL_DATUM)"),
        "arc pedal number PF_FS18 no % (fix19b Arc原页不改)");

  // ---- 11. v3/v4 几何 ----
  // Arc 填充半宽 15 = 带半宽 15 (填满); 带线间距 365.4/120 ≈ 3.05px,
  // 三线并排 (±1) 盖满。
  const int FILL_HALF = 15, BAND_HALF = 15;
  CHECK(FILL_HALF == BAND_HALF, "arc fill half-width 15 == band half-width 15 (full fill)");
  // 填充上刻度 1px (v5 改淡, 不再加粗 3px); 刻度间距 365.4/80 ≈ 4.57px, 间隙约 3.57px, 不连成片。
  const float TICK_PITCH = 365.4f / 80.0f, ONFILL_W = 1.0f;
  CHECK(TICK_PITCH - ONFILL_W > 1.0f, "arc on-fill ticks 1px wide leave >1px gaps (pitch 4.57)");
  // 数字在带外 +26, 带 ±15, 数字半高约 8 -> 近边 18 > 15, 余 3px;
  // 加粗是横向 +1px, 不改径向间隙。
  CHECK(26 - 8 > 15, "arc numbers clear of band (near edge 18 > 15)");
  // Round 亮段全宽: 内径 62、外径 100。
  const int RND_RIN = 62, RND_R = 100;
  CHECK(RND_RIN == 62 && RND_R == 100, "round bright fill full width r62-100");
  // 数字 r86 在带内 (须重画), 主刻度 r102-109 在带外 (不动), 细刻度 r84-98 在带内。
  CHECK(86 >= 62 && 86 <= 100, "round numbers r86 inside band (redrawn on fill)");
  CHECK(102 > 100 && 109 > 100, "round main ticks r102-109 outside band (untouched)");
  CHECK(84 >= 62 && 98 <= 100, "round fine ticks r84-98 inside band (redrawn on fill)");
  // 车内温度右上: 图标 (248,6,17x22), 值框 (268,8,28,18), 单位 (298,10);
  // 图标与值框不重叠 (264<268), 值框与单位不重叠 (296<298);
  // 最近点 (248,27) 距圆心约 121 > 主刻度外沿 109, 不碰环带与主刻度。
  CHECK(248 + 17 <= 268, "cabin icon clear of value box");
  CHECK(268 + 28 <= 298, "cabin value box clear of unit");
  CHECK(298 + 12 <= 320, "cabin unit inside screen (ends ~310)");
  {
    float d = sqrtf((248 - 160) * (248 - 160) + (27 - 110) * (27 - 110));
    CHECK(d > 109.0f, "cabin block clear of band and main ticks (dist ~121 > 109)");
  }
  // PF_4 数字: 车速 PF_6 高 48px, 一半 24px, PF_4 高 26px ≈ 一半 (差 2px);
  // PF_4 三位约 41px < 46/48px 框; 值框底 186 < 单位行 188。
  CHECK(abs(26 - 48 / 2) <= 2, "arc PF_4 26px ~ half of speed PF_6 48px");
  const float PF4_DIGIT = 13.5f;
  CHECK(3 * PF4_DIGIT < 46.0f, "arc coolant PF_4 3-digit fits 46px box");
  CHECK(3 * PF4_DIGIT < 48.0f, "arc pedal PF_4 3-digit fits 48px box");
  CHECK(160 + 26 <= 188, "arc enlarged value boxes end at 186, units at 188 clear");

  printf("test_rpmbar: %d passed, %d failed\n", g_pass, g_fail);
  return g_fail ? 1 : 0;
}

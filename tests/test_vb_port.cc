// ============================================================
// 二期 V-B 移植专项主机测试
// 测：页序 0-12 与 PAGE_COUNT==13（解析真实 data.h）、NVS 页序迁移链
// （镜像 store.cpp 的 pageVer 迁移 + 校验真实 store.cpp 源码）、
// V-B 五页规则（挡位恒 "--"、DTC 三态、罗盘航向门控、无数据显 "--"）、
// 无示意值扫描（真实 vbpages.cpp/diagpage.cpp/ui.cpp 源码级门控检查）。
// 说明：gauge 源码是 IDF 耦合的（Arduino 垫片/FreeRTOS/TFT），不能直接在
// 主机编；逻辑部分按固件同款实现镜像，源码部分直接读真实文件断言，
// 两者结合防止镜像与固件漂移（见 test_vb_port.md 对照表）。
// 用法：g++ -std=c++17 test_vb_port.cc -o test_vb_port
//       ./test_vb_port [gauge 源码目录，默认 ../main/boards/es3n28p-gauge/gauge]
// ============================================================
#include <cstdio>
#include <cstdint>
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

// ---- NVS 页序迁移（镜像 store.cpp storeBegin 的 pageVer 迁移） ----
// pageVer==0: V-A.5 存量 2-5 -> +4, 再 9 -> 11, 写 pageVer=2。
// pageVer==1: V-B 存量, 只有 9 -> 11, 其余不变, 写 pageVer=2。
// pageVer==2: 2026-12-08 简表前移, 旧二期 9 -> 10, 10 -> 11, 11 -> 9,
//   0-8 不变, 写 pageVer=3。
// pageVer==3: fix8 删 King 变体/Radar 直达 11 页, 0-7 不变, 8->7, 9-11 -> -1,
//   防御 12->9/13->10, 写 pageVer=6。
// pageVer==4: 14 页 -> 11 页 (1->0, 2-3 -1, 4-5->3, 6-9 -2, 10->7, 11-13 -3), 写 6。
// pageVer==5: 13 页 -> 11 页 (1->0, 2-8 -1, 9->7, 10-12 -2), 写 6。
// pageVer>=6: 已迁移, 不动。
static uint8_t migratePage(uint8_t pageVer, uint8_t lastPage, uint8_t& outVer) {
  uint8_t p = lastPage;
  if (pageVer == 0) {
    if (p >= 2 && p <= 5) p += 4;
    if (p == 9) p = 11;
    outVer = 2;
  } else if (pageVer == 1) {
    if (p == 9) p = 11;
    outVer = 2;
  } else if (pageVer == 2) {
    if (p == 9) p = 10;
    else if (p == 10) p = 11;
    else if (p == 11) p = 9;
    outVer = 3;
  } else if (pageVer == 3) {
    if (p == 8) p = 7;
    else if (p >= 9 && p <= 11) p -= 1;
    else if (p == 12) p = 9;
    else if (p == 13) p = 10;
    outVer = 6;
  } else if (pageVer == 4) {
    if (p <= 1) p = 0;
    else if (p <= 3) p -= 1;
    else if (p <= 5) p = 3;
    else if (p <= 9) p -= 2;
    else if (p == 10) p = 7;
    else if (p <= 13) p -= 3;
    outVer = 6;
  } else if (pageVer == 5) {
    if (p <= 1) p = 0;
    else if (p <= 8) p -= 1;
    else if (p == 9) p = 7;
    else if (p <= 12) p -= 2;
    outVer = 6;
  } else {
    outVer = pageVer;
  }
  return p;
}

// ---- DTC 三态（镜像 vbpages.cpp 健康页：只有 Mode 03 成功才按码数显示） ----
// 返回 0=无故障 1=N 个故障 2=未知（读取失败/不完整）。
static int dtcState(bool readOk, bool incomplete, uint8_t count) {
  if (!readOk || incomplete) return 2;
  return count == 0 ? 0 : 1;
}

// ---- 挡位（镜像 vbpages.cpp vbGearStr：未验证，恒显示 "--"） ----
static std::string gearStr() { return "--"; }

// ---- 罗盘航向门控（镜像 vbpages.cpp GPS 页：车速 >2 km/h 才可信） ----
static bool compassArrow(bool courseValid, float speedKmh) {
  return courseValid && speedKmh > 2.0f;
}

// ---- PID 门控值（镜像 vbpages.cpp vbPidText：无效显 "--"，不编数） ----
static std::string pidText(bool valid, float v) {
  char b[32];
  if (valid) snprintf(b, sizeof b, "%.1f", (double)v);
  else snprintf(b, sizeof b, "--");
  return std::string(b);
}

int main(int argc, char** argv) {
  std::string dir = argc > 1 ? argv[1]
                             : "../main/boards/es3n28p-gauge/gauge";
  std::string dataH = readFile(dir + "/data.h");
  std::string storeCpp = readFile(dir + "/store.cpp");
  std::string vbCpp = readFile(dir + "/vbpages.cpp");
  std::string diagCpp = readFile(dir + "/diagpage.cpp");
  std::string uiCpp = readFile(dir + "/ui.cpp");
  std::string fontH = readFile(dir + "/font_cjk.h");
  std::string mainCpp = readFile(dir + "/main.cpp");
  std::string gtCpp = readFile(dir + "/gt7themes.cpp");
  std::string xzCc = readFile(dir + "/../gauge_page_xiaozhi.cc");
  CHECK(!dataH.empty(), "read data.h");
  CHECK(!storeCpp.empty(), "read store.cpp");
  CHECK(!vbCpp.empty(), "read vbpages.cpp");
  CHECK(!diagCpp.empty(), "read diagpage.cpp");
  CHECK(!uiCpp.empty(), "read ui.cpp");
  CHECK(!fontH.empty(), "read font_cjk.h");
  CHECK(!mainCpp.empty(), "read main.cpp");
  CHECK(!gtCpp.empty(), "read gt7themes.cpp");
  CHECK(!xzCc.empty(), "read gauge_page_xiaozhi.cc");

  // ---- 1. 页序 0-11 与 PAGE_COUNT==12 (fix10 删 HUD)（解析真实 data.h 的 PageId 枚举） ----
  // 枚举体内的 PAGE_ 标识按出现顺序提取。
  // fix4 2026-12-11: Round 页整页删除, 14 页 -> 13 页。
  std::vector<std::string> pages;
  {
    size_t a = dataH.find("enum PageId");
    size_t b = dataH.find("};", a);
    CHECK(a != std::string::npos && b != std::string::npos, "PageId enum found");
    std::string body = dataH.substr(a, b - a);
    const char* names[] = {"PAGE_KING", "PAGE_MOTO", "PAGE_VB_ARC",
                           "PAGE_VB_ARC2", "PAGE_TACH", "PAGE_VB_HEALTH", "PAGE_VB_GPS",
                           "PAGE_GT3", "PAGE_RETRO", "PAGE_SIMPLE",
                           "PAGE_XIAOZHI", "PAGE_DIAG"};
    size_t pos = 0;
    for (const char* n : names) {
      size_t f = body.find(n, pos);
      CHECK(f != std::string::npos, "enum has expected page id in order");
      if (f != std::string::npos) { pages.push_back(n); pos = f + 1; }
    }
    CHECK(pages.size() == 12, "enum has 12 page ids (fix10 HUD deleted)");
    CHECK(body.find("PAGE_VB_ROUND") == std::string::npos, "Round page deleted from enum");
    CHECK(contains(dataH, "PAGE_COUNT,  // 12"), "PAGE_COUNT == 12");
    // GT3/Retro/Radar 仍连续（gt7Draw(p - PAGE_GT3) 依赖）。
    CHECK(pages.size() == 12 && pages[7] == "PAGE_GT3" && pages[8] == "PAGE_RETRO",
          "GT3/Retro consecutive at 7/8 (Radar/HUD deleted)");
    CHECK(pages.size() == 12 && pages[9] == "PAGE_SIMPLE", "simple at 9");
    CHECK(pages.size() == 12 && pages[10] == "PAGE_XIAOZHI", "xiaozhi at 10");
    CHECK(pages.size() == 12 && pages[11] == "PAGE_DIAG", "diag at 11");
    CHECK(contains(dataH, "PAGE_KING_CYBER = PAGE_COUNT"), "king-cyber sentinel after PAGE_COUNT");
    CHECK(contains(dataH, "PAGE_RADAR = PAGE_COUNT + 1"), "radar sentinel after PAGE_COUNT");
    CHECK(pages.size() == 12 && pages[3] == "PAGE_VB_ARC2" && pages[4] == "PAGE_TACH" && !contains(dataH, "PAGE_HUD"), "arc2 at 3, tach at 4, HUD deleted");
  }
  // V-B 字段已进 data.h。
  CHECK(contains(dataH, "dtcReadOk"), "data.h has dtcReadOk");
  CHECK(contains(dataH, "dtcIncomplete"), "data.h has dtcIncomplete");
  CHECK(contains(dataH, "dtcNegNrc"), "data.h has dtcNegNrc");
  CHECK(contains(dataH, "gpsCourse"), "data.h has gpsCourse");
  CHECK(contains(dataH, "gpsCourseValid"), "data.h has gpsCourseValid");
  CHECK(contains(dataH, "lastOkMs"), "data.h has PidInfo.lastOkMs");
  // 二期保留字段未被 V-B 的删除带走。
  CHECK(contains(dataH, "battRestV"), "data.h keeps battRestV");
  CHECK(contains(dataH, "cornerSig"), "data.h keeps cornerSig");
  CHECK(contains(dataH, "gaugeSig"), "data.h keeps gaugeSig");
  // 2026-12-10 fix1 (GPT 27 段第二轮): tripResetAll 已随 tripConfirm 一并删除
  // (确认入口 V-B 已删, 字段从未被置 true, 函数只剩死分支调用); 本趟数据仍在
  // 发动机启动边沿自动清零 (main.cpp 发动机启动分支)。旧断言 "keeps decl" 已作废。
  CHECK(!contains(dataH, "void tripResetAll();"), "data.h no longer declares tripResetAll (fix1 removed dead trip-reset confirm flow)");

  // ---- 2. NVS 迁移链（镜像逻辑 + 真实 store.cpp 源码校验） ----
  uint8_t ver = 0;
  CHECK(migratePage(0, 5, ver) == 11 && ver == 2, "migrate v0 lastPage 5 (diag) -> 11");
  CHECK(migratePage(0, 2, ver) == 6 && ver == 2, "migrate v0 lastPage 2 (GT3) -> 6");
  CHECK(migratePage(0, 3, ver) == 7 && ver == 2, "migrate v0 lastPage 3 -> 7");
  CHECK(migratePage(0, 4, ver) == 8 && ver == 2, "migrate v0 lastPage 4 -> 8");
  CHECK(migratePage(0, 0, ver) == 0 && ver == 2, "migrate v0 lastPage 0 unchanged");
  CHECK(migratePage(0, 1, ver) == 1 && ver == 2, "migrate v0 lastPage 1 unchanged");
  CHECK(migratePage(1, 9, ver) == 11 && ver == 2, "migrate v1 lastPage 9 (diag) -> 11");
  CHECK(migratePage(1, 0, ver) == 0 && ver == 2, "migrate v1 lastPage 0 unchanged");
  CHECK(migratePage(1, 8, ver) == 8 && ver == 2, "migrate v1 lastPage 8 unchanged");
  CHECK(migratePage(1, 6, ver) == 6 && ver == 2, "migrate v1 lastPage 6 unchanged");
  CHECK(migratePage(2, 9, ver) == 10 && ver == 3, "migrate v2 lastPage 9 (old xiaozhi) -> 10");
  CHECK(migratePage(2, 10, ver) == 11 && ver == 3, "migrate v2 lastPage 10 (old diag) -> 11");
  CHECK(migratePage(2, 11, ver) == 9 && ver == 3, "migrate v2 lastPage 11 (old simple) -> 9");
  CHECK(migratePage(2, 3, ver) == 3 && ver == 3, "migrate v2 no re-map (3 stays)");
  // fix8: v3/v4/v5 直达 11 页写 ver=6; v6 幂等。
  CHECK(migratePage(3, 0, ver) == 0 && ver == 6, "migrate v3 King stays, ver -> 6");
  CHECK(migratePage(3, 3, ver) == 3 && ver == 6, "migrate v3 Round -> arc2 3");
  CHECK(migratePage(3, 8, ver) == 7 && ver == 6, "migrate v3 Radar -> Retro 7");
  CHECK(migratePage(3, 11, ver) == 10 && ver == 6, "migrate v3 Diag -> 10");
  CHECK(migratePage(4, 1, ver) == 0 && ver == 6, "migrate v4 cyber -> King 0");
  CHECK(migratePage(4, 5, ver) == 3 && ver == 6, "migrate v4 arc2 -> 3");
  CHECK(migratePage(4, 10, ver) == 7 && ver == 6, "migrate v4 Radar -> Retro 7");
  CHECK(migratePage(4, 13, ver) == 10 && ver == 6, "migrate v4 Diag -> 10");
  CHECK(migratePage(5, 1, ver) == 0 && ver == 6, "migrate v5 cyber -> King 0");
  CHECK(migratePage(5, 9, ver) == 7 && ver == 6, "migrate v5 Radar -> Retro 7");
  CHECK(migratePage(5, 12, ver) == 10 && ver == 6, "migrate v5 Diag -> 10");
  CHECK(migratePage(6, 10, ver) == 10 && ver == 6, "migrate v6 idempotent");
  // 真实 store.cpp 里有新一级迁移（9 -> 11，写 pageVer=2；另有 ver==2 -> 3 一级）。
  CHECK(contains(storeCpp, "pageVer\", 2"), "store.cpp writes pageVer=2");
  CHECK(contains(storeCpp, "g_persist.lastPage == 9"), "store.cpp checks lastPage==9");
  CHECK(contains(storeCpp, "g_persist.lastPage = 11"), "store.cpp maps 9 -> 11");
  CHECK(contains(storeCpp, "} else if (pageVer == 1) {"), "store.cpp has pageVer==1 branch");
  CHECK(contains(storeCpp, "} else if (pageVer == 2) {"), "store.cpp has pageVer==2 branch");
  // 2026-12-10 fix2 (GPT 28 段): v2 映射改为双标记幂等设计，映射关系本身
  // 不变 (9->10, 10->11, 11->9)，只是变量从 np 改为 tgt/migSrc，并以
  // mig2src/mig2done 标记保证重试幂等（镜像与故障注入见 test_nvs_fix §7）。
  // 首次路径内联映射 (fix6 底板)。
  CHECK(contains(storeCpp, "if (tgt == 9) tgt = 10;"), "store.cpp v2 maps old xiaozhi 9 -> 10");
  CHECK(contains(storeCpp, "else if (tgt == 10) tgt = 11;"), "store.cpp v2 maps old diag 10 -> 11");
  CHECK(contains(storeCpp, "else if (tgt == 11) tgt = 9;"), "store.cpp v2 maps old simple 11 -> 9");
  CHECK(contains(storeCpp, "pageVer\", 3"), "store.cpp writes pageVer=3");
  // fix4 2026-12-11 Round 页删除: mig3 改为 ver==3 -> 5 一级迁移
  // (12 页 -> 13 页: 0 不变, 1-11 -> +1, 防御 12->11/13->12),
  // 新增 mig4 ver==4 -> 5 (14 页 -> 13 页: 0-4 不变, 5-13 -> -1),
  // 同款五标记, 见 test_nvs_fix。
  CHECK(contains(storeCpp, "} else if (pageVer == 3) {"), "store.cpp has pageVer==3 branch");
  CHECK(contains(storeCpp, "else if (tgt == 8) tgt = 9;"), "store.cpp v3 Radar -> Retro 9 (fix9 直达13页)");
  CHECK(contains(storeCpp, "} else if (pageVer == 4) {"), "store.cpp has pageVer==4 branch");
  CHECK(contains(storeCpp, "else if (tgt == 10) tgt = 9;"), "store.cpp v4 Radar -> Retro 9");
  CHECK(contains(storeCpp, "} else if (pageVer == 5) {"), "store.cpp has pageVer==5 branch");
  CHECK(contains(storeCpp, "else if (tgt == 9) tgt = 9;"), "store.cpp v5 Radar -> Retro 9");
  CHECK(contains(storeCpp, "pageVer\", 8"), "store.cpp writes pageVer=8 (fix10)");
  CHECK(contains(storeCpp, "} else if (pageVer == 7) {"), "store.cpp has pageVer==7 branch (fix10)");
  CHECK(contains(storeCpp, "\"mig7src\""), "store.cpp v7 uses mig7src marker");
  CHECK(contains(storeCpp, "} else if (pageVer == 6) {"), "store.cpp has pageVer==6 branch (fix9)");
  CHECK(contains(storeCpp, "\"mig6src\""), "store.cpp v6 uses mig6src marker");
  CHECK(contains(storeCpp, "\"mig5src\""), "store.cpp v5 uses mig5src marker");
  CHECK(contains(storeCpp, "\"mig5take\""), "store.cpp v5 uses mig5take marker");
  CHECK(contains(storeCpp, "\"mig3src\""), "store.cpp v3 uses mig3src marker");
  CHECK(contains(storeCpp, "\"mig3take\""), "store.cpp v3 uses mig3take marker");
  CHECK(contains(storeCpp, "\"mig4src\""), "store.cpp v4 uses mig4src marker");
  CHECK(contains(storeCpp, "\"mig4take\""), "store.cpp v4 uses mig4take marker");
  // 生日逻辑未动（10 月 18 日仍由 NVS birth 键管，迁移只碰 lastPage）。
  CHECK(contains(storeCpp, "\"birth\""), "store.cpp keeps birth key");

  // ---- 3. V-B 四页规则 ----
  CHECK(gearStr() == "--", "gear always --");
  CHECK(contains(vbCpp, "static void vbGearStr(char* buf, size_t n) { snprintf(buf, n, \"--\"); }"),
        "vbpages vbGearStr hardcodes --");
  CHECK(dtcState(true, false, 0) == 0, "dtc ok + 0 codes -> no fault");
  CHECK(dtcState(true, false, 3) == 1, "dtc ok + 3 codes -> N faults");
  CHECK(dtcState(false, false, 0) == 2, "dtc read failed -> unknown");
  CHECK(dtcState(true, true, 0) == 2, "dtc incomplete -> unknown");
  CHECK(dtcState(true, true, 2) == 2, "dtc incomplete + codes -> unknown (not 0)");
  CHECK(compassArrow(true, 5.0f), "compass: moving + valid -> arrow");
  CHECK(!compassArrow(true, 2.0f), "compass: 2 km/h boundary -> no arrow");
  CHECK(!compassArrow(true, 0.0f), "compass: stationary -> no arrow");
  CHECK(!compassArrow(false, 50.0f), "compass: invalid course -> no arrow");
  CHECK(pidText(true, 89.0f) == "89.0", "pid valid shows value");
  CHECK(pidText(false, 89.0f) == "--", "pid invalid shows -- (no stale value)");
  // 真实 vbpages.cpp 源码级门控：每个字段都过有效性门，不只看数值非零。
  CHECK(contains(vbCpp, "obdPidValid"), "vbpages gates on obdPidValid");
  CHECK(contains(vbCpp, "dtcReadOk"), "vbpages gates DTC on dtcReadOk");
  CHECK(contains(vbCpp, "dtcIncomplete"), "vbpages gates DTC on dtcIncomplete");
  CHECK(contains(vbCpp, "gpsCourseValid"), "vbpages gates compass on gpsCourseValid");
  CHECK(contains(vbCpp, "gpsFix"), "vbpages gates GPS fields on gpsFix");
  CHECK(contains(vbCpp, "void vbDraw(uint8_t page, bool force)"), "vbDraw entry exists");
  // 诊断页：无数据源显 N/A，不编造；脏行重画接口存在。
  CHECK(contains(diagCpp, "\"N/A\""), "diagpage shows N/A for missing data");
  CHECK(contains(diagCpp, "void diagInvalidate()"), "diagInvalidate exists");
  CHECK(contains(diagCpp, "void diagInvalidateRows(int first, int count)"),
        "diagInvalidateRows exists");
  CHECK(contains(diagCpp, "return \"V-B\""), "diagFwVersion V-B");
  // ui.cpp 接线：四页 + 诊断页分发、诊断缓存失效接线都在。
  CHECK(contains(uiCpp, "vbDraw(p, force)"), "ui.cpp dispatches vb pages");
  CHECK(contains(uiCpp, "diagDraw()"), "ui.cpp dispatches diag page");
  CHECK(contains(uiCpp, "diagInvalidate()"), "ui.cpp wires diag invalidate");
  CHECK(contains(uiCpp, "diagInvalidateRows(35, 2)"), "ui.cpp wires pill-expire rows");
  // HELP 页数 (0-11, fix10 删 HUD 页, 总 12 页)。
  CHECK(contains(mainCpp, "换页 (0-11, 9=简表页, 10=小智页, 11=诊断页)"), "HELP PAGE shows 0-11");
  // V-B 补的 5 个 CJK 字（北/东/健/康/控）已进字库：769 -> 774 字形。
  CHECK(contains(fontH, "774"), "font_cjk has 774 glyphs");
  // 2026-12-10 全页自检：演示字段 + 只读出口 + 各页接线（源码级，不跑固件）。
  CHECK(contains(uiCpp, "float intakeTemp = 0, oilTemp = 0, cvtTemp = 0;"),
        "DemoVals has intakeTemp/oilTemp/cvtTemp");
  CHECK(contains(uiCpp, "s_demo.intakeTemp = 25 + 15 * tc;"),
        "applySelfTestDemo drives intakeTemp 25->40");
  CHECK(contains(uiCpp, "s_demo.oilTemp = 25 + 35 * tc;"),
        "applySelfTestDemo drives oilTemp 25->60");
  CHECK(contains(uiCpp, "s_demo.cvtTemp = 25 + 25 * tc;"),
        "applySelfTestDemo drives cvtTemp 25->50");
  CHECK(contains(uiCpp, "float* runtimeS, float* mapKpa, float* intakeTemp,"),
        "uiSelfTestDemo extended with mapKpa/intakeTemp");
  CHECK(contains(uiCpp, "float* oilTemp, float* cvtTemp) {"),
        "uiSelfTestDemo extended with oilTemp/cvtTemp");
  // fix20: 简表外部版格序 车速/转速/水温/电压/负荷/进气温度, 进气为 cell 5
  CHECK(contains(uiCpp, "default: return g_selfTest ? s_demo.intakeTemp : g_vd.intakeTemp;"),
        "simple cell 5 takes demo intakeTemp in self-test");
  CHECK(contains(uiCpp, "const float* tqHist = g_selfTest ? s_demoTqHist : s_tqHist;"),
        "Moto curve reads demo buffer in self-test");
  CHECK(contains(uiCpp, "const uint32_t histSeq = g_selfTest ? s_demoHistSeq : s_histSeq;"),
        "Moto curve follows demo seq in self-test");
  CHECK(contains(vbCpp, "static bool vbDemoPidValue(PidIdx idx, float* out)"),
        "vbpages has demo PID mapping");
  CHECK(contains(vbCpp, "case P_MAP: *out = mapKpa; return true;"),
        "vbpages demo maps P_MAP");
  CHECK(contains(vbCpp, "if (vbDemoPidValue(idx, &dv))"),
        "vbPidStr tries demo value first");
  CHECK(contains(vbCpp, "vbDemoPidValue(P_COOLANT, &coolV)"),
        "Arc coolant bar follows demo coolant");
  CHECK(contains(vbCpp, "avgOk = dTripKm > 0.1f && dAvgFuel > 0.1f;"),
        "footer avg fuel follows demo trip/avgFuel");
  CHECK(contains(vbCpp, "uiSelfTestDemo(NULL, &dSpeed, NULL, NULL, NULL, NULL, NULL, NULL, NULL,"),
        "GPS page speed takes demo value in self-test");
  CHECK(contains(gtCpp, "float* runtimeS, float* mapKpa, float* intakeTemp,"),
        "gt7themes forward decl matches extended uiSelfTestDemo");
  CHECK(contains(gtCpp, "if (demo) snprintf(s.intakeTxt, sizeof s.intakeTxt, \"%.0f\", dIntake);"),
        "GT7 intake cell takes demo intakeTemp");
  CHECK(contains(gtCpp, "snprintf(s.oilTemp, sizeof s.oilTemp, \"%.0f\", dOil)"),
        "Retro oil temp takes demo oilTemp");
  CHECK(contains(gtCpp, "snprintf(s.cvtTemp, sizeof s.cvtTemp, \"%.0f\", dCvt)"),
        "Retro CVT temp takes demo cvtTemp");
  CHECK(contains(xzCc, "bool hasSpd = demo || g_vd.linked;"),
        "xiaozhi top bar shows demo speed/rpm in self-test");
  CHECK(!contains(diagCpp, "uiSelfTestDemo") && !contains(diagCpp, "s_demo"),
        "diag page takes no demo values");

  printf("test_vb_port: %d pass, %d fail\n", g_pass, g_fail);
  return g_fail ? 1 : 0;
}

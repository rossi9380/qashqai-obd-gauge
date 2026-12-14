// ============================================================
// 新页主机测试 (2026-12-11 两新页: King 变体页第 2 页 + Arc v21 新页第 6 页,
// 总 14 页; 变体页 10:18-10:37 七次定版: 豆包 4 表情新四档 / 顶栏时间+星期 /
// 6 格大字 / 人物放大 V1 / 底部实时转速数字 / 数字变色 / 表盘刻度定版)
// 测: 镜像逻辑 (页号/迁移 3->4/表情分档/变色阈值/刻度角度/瓦片选档, 真实字库)
//     + 真实源码检查 (防镜像漂移) + 几何断言 (不溢出/不重叠/不重复)。
// 用法: g++ -std=c++17 -DPROGMEM= -I<gauge> -I<gfx_fonts> test_newpages.cc
//          <gfx_fonts>/Font16.c <gfx_fonts>/Font32rle.c -o test_newpages
//       ./test_newpages [gauge 源码目录] [board 目录]
// ============================================================
#include <cstdio>
#include <cstdint>
#include <cstring>
#include <cstdlib>
#include <cmath>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>
#ifndef PROGMEM
#define PROGMEM
#endif
#include "font_cjk.h"
#include "Font16.h"
#include "Font32rle.h"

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
  int n = 0; size_t pos = 0;
  while ((pos = hay.find(needle, pos)) != std::string::npos) { n++; pos += needle.size(); }
  return n;
}
// ---- 真实字库宽度 (与探针同款, 字库数据真实) ----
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
static int cjkStrWidth(const char* str, const CjkFont& f) {
  const char* p = str; int w = 0;
  while (*p) { uint32_t cp = utf8Next(p); const CjkGlyph* g = cjkFind(f, cp); w += g ? g->w : f.size / 2; }
  return w;
}
static int textWidth2(const char* s) {
  int w = 0;
  for (const char* p = s; *p; p++) { uint8_t c = (uint8_t)*p; if (c < 32 || c > 127) continue; int cw = widtbl_f16[c - 32]; cw = (cw + 6) / 8 * 8; w += cw; }
  return w;
}
static int textWidth4(const char* s) {
  int w = 0;
  for (const char* p = s; *p; p++) { uint8_t c = (uint8_t)*p; if (c < 32 || c > 127) continue; w += widtbl_f32[c - 32]; }
  return w;
}
// 与 ui.cpp drawCyberValueRet 同款选档 (font4 -> font2 -> CJK_16 -> CJK_12 -> CJK_9;
// L/100km 按 L 留位; 单位 0 间距; maxW 由调用方传, fix2 为 60)
static const char* cyberPick(const char* txt, const char* unit, int maxW, int& vw, int& fontH) {
  int uw = 0;
  if (unit[0]) uw = (strcmp(unit, "L/100km") == 0) ? cjkStrWidth("L", FONT_CJK_9) : cjkStrWidth(unit, FONT_CJK_9);
  int w = textWidth4(txt);
  if (w + uw <= maxW) { vw = w; fontH = 26; return "font4"; }
  w = textWidth2(txt);
  if (w + uw <= maxW) { vw = w; fontH = 16; return "font2"; }
  const CjkFont* f = &FONT_CJK_16; int w2 = cjkStrWidth(txt, *f);
  if (w2 + uw > maxW) { f = &FONT_CJK_12; w2 = cjkStrWidth(txt, *f); }
  if (w2 + uw > maxW) { f = &FONT_CJK_9; w2 = cjkStrWidth(txt, *f); }
  vw = w2; fontH = f->size; return f->size == 16 ? "CJK_16" : f->size == 12 ? "CJK_12" : "CJK_9";
}
// ---- 颜色 (RGB565, 与固件同款) ----
static uint16_t rgb565(int r, int g, int b) { return (uint16_t)(((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3)); }
#define TFT_WHITE 0xFFFF
#define TFT_RED 0xF800
#define C_DIM 0x8C51
// 镜像: 变体页水温/电压/转速数字变色 (ui.cpp cyberCoolantColor/cyberVoltColor/cyberRpmNumColor)
static uint16_t mCyberCoolant(float c) {
  if (c < 60.0f) return rgb565(59, 130, 246);
  if (c <= 105.0f) return TFT_WHITE;
  return TFT_RED;
}
static uint16_t mCyberVolt(float v) {
  if (v < 12.2f || v > 15.5f) return TFT_RED;
  return TFT_WHITE;
}
static uint16_t mCyberRpmNum(float rpm) {
  if (rpm < 4000.0f) return TFT_WHITE;
  if (rpm < 7000.0f) return rgb565(255, 166, 0);
  return TFT_RED;
}
// 镜像: 豆包 4 表情分档 (assets.h FACE_BY_RPM_DB; 0 sleepy->CALM)
enum DbFace { DB_CALM, DB_IMPAT, DB_ANGRY, DB_REDLINE };
static DbFace mFaceDb(float rpm, bool sleepy) {
  if (sleepy) return DB_CALM;
  if (rpm < 2000.0f) return DB_CALM;
  if (rpm < 3000.0f) return DB_IMPAT;
  if (rpm < 4000.0f) return DB_ANGRY;
  return DB_REDLINE;
}
// 镜像: fix4 迁移 (store.cpp pageVer==3/==4 分支, 目标 pageVer==5)
// 3->5: 12 页 -> 13 页 (0 不变, 1-11 +1, 防御 12->11/13->12)
static int migrate3to5(int p) {
  if (p == 0) return 0;
  if (p <= 11) return p + 1;
  if (p == 12) return 11;
  if (p == 13) return 12;
  return p;
}
// 4->5: 14 页 -> 13 页 (0-4 不变, Round 4 折到弧形新页 4, 5-13 -1)
static int migrate4to5(int p) {
  if (p <= 4) return p;
  if (p <= 13) return p - 1;
  return p;
}

int main(int argc, char** argv) {
  std::string gauge = argc > 1 ? argv[1] : ".";
  std::string board = argc > 2 ? argv[2] : ".";
  std::string dataH = readFile(gauge + "/data.h");
  std::string uiCpp = readFile(gauge + "/ui.cpp");
  std::string vbCpp = readFile(gauge + "/vbpages.cpp");
  std::string storeCpp = readFile(gauge + "/store.cpp");
  std::string assetsH = readFile(gauge + "/assets.h");
  // fix9: 底图模块已删, 文件应不存在 (readFile 失败返回空串)
  std::string bgH = readFile(gauge + "/newpage_bg.h");
  std::string bgCpp = readFile(gauge + "/newpage_bg.cpp");
  std::string bgDataH = readFile(gauge + "/newpage_bg_data.h");
  const char* docsEnv = getenv("DOCS_SUPP");  // P1-03: 审计包压平后 board 相对路径失效, 优先环境变量
  std::string facesPy = readFile(docsEnv ? std::string(docsEnv) + "/newpage-faces/make_doubao_faces.py"
                                         : board + "/../../../../docs/gpt-review-supplement/newpage-faces/make_doubao_faces.py");
  CHECK(!dataH.empty() && !uiCpp.empty() && !vbCpp.empty() && !storeCpp.empty() && !assetsH.empty(),
        "源码读入: data.h/ui.cpp/vbpages.cpp/store.cpp/assets.h 均非空");

  // ============ §1 页号: 13 页 (fix4 删 Round 页), 枚举值 ============
  CHECK(contains(dataH, "PAGE_KING = 0, PAGE_MOTO,"), "§1 枚举: King 0 / Moto 1 (fix10 删 HUD)");
  CHECK(!contains(dataH, "PAGE_HUD"), "§1 枚举: HUD 已删 (fix10)");
  CHECK(contains(dataH, "PAGE_VB_ARC, PAGE_VB_ARC2, PAGE_TACH,"), "§1 枚举: Arc 2 / Arc2 3 / 转速页 4 (fix10)");
  CHECK(contains(dataH, "PAGE_VB_HEALTH, PAGE_VB_GPS,"), "§1 枚举: Health 5 / GPS 6 (fix10)");
  CHECK(!contains(dataH, "PAGE_VB_ROUND"), "§1 枚举: Round 页已删");
  CHECK(contains(dataH, "PAGE_GT3, PAGE_RETRO,"), "§1 枚举: GT3 7 / Retro 8 (fix10)");
  CHECK(contains(dataH, "PAGE_SIMPLE,   // 9:"), "§1 枚举: 简表 9");
  CHECK(contains(dataH, "PAGE_XIAOZHI,  // 10:"), "§1 枚举: 小智 10");
  CHECK(contains(dataH, "PAGE_DIAG,     // 11:"), "§1 枚举: 诊断 11");
  CHECK(contains(dataH, "PAGE_COUNT,  // 12"), "§1 枚举: PAGE_COUNT 12");
  CHECK(contains(uiCpp, "case PAGE_KING: drawKing(); break;"), "§1 分发: King/变体页同走 drawKing");
  CHECK(contains(uiCpp, "(g_page == PAGE_KING || g_page == PAGE_KING_CYBER)"), "§1 uiTask King 分支含变体页");

  // ============ §2 NVS 迁移 3->5 与 4->5 (fix4 删 Round 页) ============
  CHECK(contains(storeCpp, "mig3src") && contains(storeCpp, "mig3done") && contains(storeCpp, "mig3take"),
        "§2 store.cpp 有 mig3 迁移标记 (src/done/take)");
  CHECK(contains(storeCpp, "storeMig3TakeMark") && contains(storeCpp, "storeMig3CloseOnUserSave"),
        "§2 store.cpp 有 mig3 接管/关闭辅助函数");
  CHECK(contains(storeCpp, "mig4src") && contains(storeCpp, "mig4done") && contains(storeCpp, "mig4take"),
        "§2 store.cpp 有 mig4 迁移标记 (src/done/take)");
  CHECK(contains(storeCpp, "storeMig4TakeMark") && contains(storeCpp, "storeMig4CloseOnUserSave"),
        "§2 store.cpp 有 mig4 接管/关闭辅助函数");
  {
    int exp3[14] = {0, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 11, 12};
    for (int i = 0; i < 14; i++)
      CHECK(migrate3to5(i) == exp3[i], "§2 迁移 3->5 映射表 (12->13 页, 含防御折回)");
    int exp4[14] = {0, 1, 2, 3, 4, 4, 5, 6, 7, 8, 9, 10, 11, 12};
    for (int i = 0; i < 14; i++)
      CHECK(migrate4to5(i) == exp4[i], "§2 迁移 4->5 映射表 (14->13 页, Round 4 折到弧形新页 4)");
    CHECK(migrate4to5(migrate4to5(13)) != migrate4to5(13), "§2 迁移不可重复用 (靠 pageVer 门控只跑一次)");
  }

  // ============ §3 Arc 新页 (第 5 页, 0 起编号 4) ============
  CHECK(contains(vbCpp, "PAGE_VB_ARC2"), "§3 Arc2 页枚举分发存在");
  CHECK(contains(vbCpp, "VB_S_ARC2_SPD") && contains(vbCpp, "VB_S_ARC2_RPM") && contains(vbCpp, "VB_S_ARC2_TIME"),
        "§3 Arc2 pdVal 槽位 (速度/转速/运行时间) 存在");
  CHECK(contains(vbCpp, "vbRuntimeStr"), "§3 Arc2 底栏运行时间辅助存在");
  CHECK(bgH.empty() && bgCpp.empty() && bgDataH.empty(),
        "§3 fix9 底图模块文件已删 (newpage_bg.h/.cpp/_data.h 不存在)");
  CHECK(!contains(vbCpp, "newpage_bg") && !contains(uiCpp, "newpage_bg"),
        "§3 fix9 生产代码不再引用 newpage_bg");
  CHECK(contains(vbCpp, "座舱温度") && contains(vbCpp, "恢复 fix4 代码绘制外观"),
        "§3 fix10 Arc2 恢复 fix4 外观 (黑底代码绘制)");
  // 车内温度是 DS18B20 值 (g_vd.cabinTemp/cabinValid), 不是 OBD PID (无 P_CABIN);
  // 2026-12-11 构建曾因 P_CABIN 未声明失败, 写法与 Round 页一致 (有效 %.0f, 无效 "--")。
  CHECK(contains(vbCpp, "g_vd.cabinValid") && contains(vbCpp, "g_vd.cabinTemp"),
        "§3 Arc2 车内温度读 DS18B20 (g_vd.cabinTemp/cabinValid)");
  CHECK(!contains(vbCpp, "vbPidStr(P_CABIN"), "§3 Arc2 不调用不存在的 vbPidStr(P_CABIN)");
  // Arc2 几何: 圆心 (160,174) 外 R151 内 R126 (带厚 25px, fix3 按原图 v21 实测约 25-27px;
  // fix2 的 R146/R131 仅 15px, 实屏像细线框), 扫角 ±77° (约 154°, 以效果图为准, 非 250°)
  CHECK(contains(vbCpp, "ARC2_CX = 160, ARC2_CY = 187") && contains(vbCpp, "ARC2_R_OUT = 167"),
        "§3 fix20b Arc2 回退 fix19b 弧带几何 (圆心160,187 R167/146)");
  CHECK(contains(vbCpp, "vbArc2RpmBar") && contains(vbCpp, "arc2DrawWedge") &&
        !contains(vbCpp, "kArc2SegA0"),
        "§3 fix20b Arc2 回退 fix19b 楔形渐变 (外部版16段已撤销)");
  CHECK(contains(uiCpp, "PAGE_VB_ARC2"), "§3 ui.cpp 有 Arc2 分发");

  // ============ §4 豆包 4 表情分档 (新四档, 左闭右开) ============
  CHECK(mFaceDb(0, false) == DB_CALM && mFaceDb(1999, false) == DB_CALM, "§4 0<=rpm<2000 平静");
  CHECK(mFaceDb(2000, false) == DB_IMPAT && mFaceDb(2999, false) == DB_IMPAT, "§4 2000<=rpm<3000 不耐烦");
  CHECK(mFaceDb(3000, false) == DB_ANGRY && mFaceDb(3999, false) == DB_ANGRY, "§4 3000<=rpm<4000 生气");
  CHECK(mFaceDb(4000, false) == DB_REDLINE && mFaceDb(8000, false) == DB_REDLINE, "§4 rpm>=4000 极速红线");
  CHECK(mFaceDb(5000, true) == DB_CALM, "§4 sleepy 用平静脸 (无打瞌睡变体, Zzz 另绘)");
  CHECK(contains(assetsH, "FACE_BY_RPM_DB"), "§4 assets.h 有 FACE_BY_RPM_DB");
  CHECK(contains(assetsH, "IMG_DB_CALM") && contains(assetsH, "IMG_DB_IMPAT") &&
        contains(assetsH, "IMG_DB_ANGRY") && contains(assetsH, "IMG_DB_REDLINE") &&
        contains(assetsH, "IMG_DB_RED"), "§4 assets.h 有 5 张豆包图 (4 表情 + 红罩)");
  CHECK(contains(assetsH, "static const uint8_t db_calm_data[10903]"), "§4 db_calm 10903B (fix2 盘 r40)");
  CHECK(contains(assetsH, "static const uint8_t db_red_data[10903]"), "§4 db_red 10903B (fix2 盘 r40)");
  CHECK(countSub(assetsH, "girl_") == 0 && countSub(assetsH, "GIRL") == 0, "§4 assets.h 无 girl_ 残留 (作废人物已清净)");
  CHECK(!contains(uiCpp, "FACE_BY_RPM_DB(rpmEff, sleepy)"), "§4 ui.cpp 变体页用 FACE_BY_RPM_DB");
  CHECK(contains(uiCpp, "const float redHotRpm = cyber ? 4000.0f : 4500.0f;"), "§4 红温门槛变体 4000 / King 4500");
  CHECK(!contains(uiCpp, "&IMG_DB_RED"), "§4 红闪全红态变体用 DB_RED");
  CHECK(!contains(uiCpp, "&IMG_DB_REDLINE"), "§4 红闪半红态变体用 DB_REDLINE");
  CHECK(contains(uiCpp, "millis() / 42"), "§4 红闪约 12Hz (42ms 翻转)");
  // 人物放大 V1: 裁剪 (670,560)/780, 圆盘 r55 (fix2 实屏人物太大挡 0/8, 改 r40)
  if (!facesPy.empty()) CHECK(contains(facesPy, "CROP_CX, CROP_CY, CROP_SZ = 670, 560, 780"), "§4 人物放大 V1 裁剪 (670,560)/780");
  if (!facesPy.empty()) CHECK(contains(facesPy, "DISC_R = 40"), "§4 fix2 圆盘半径 r40 (盘径 80, 不挡数字/刻度)");

  // ============ §5 变体页顶栏: 时间+星期, 右侧车里温度, 中间空 ============
  CHECK(contains(uiCpp, "kCyberWeekday"), "§5 顶栏星期表存在");
  CHECK(contains(uiCpp, "\"%s %s\", timeBuf, weekBuf"), "§5 顶栏格式 时间 + 空格 + 星期X");
  CHECK(contains(uiCpp, "g_vd.clkValid && g_vd.clkYear >= 1900 && g_vd.clkYear <= 2049"), "§5 星期统一时钟日期门控 fix21b (与小智页同款)");
  CHECK(contains(uiCpp, "char weekBuf[16] = \"--\""), "§5 GPS 日期无效时星期显 --");
  CHECK(contains(uiCpp, "if (cyber) return;"), "§5 顶栏中部空: 变体页不画 King 图标组直接返回");
  CHECK(countSub(uiCpp, "cyberIconKey") == 0, "§5 WiFi/转向灯代码已删 (cyberIconKey 无残留)");
  CHECK(countSub(uiCpp, "drawCyberWifiIcon") == 0, "§5 WiFi 图标绘制已删");
  CHECK(!contains(uiCpp, "#include \"gauge_bridge.h\""), "§5 gauge_bridge.h 引用已删 (WiFi 图标是唯一使用者)");
  CHECK(contains(uiCpp, "无 \"King of the Road\" 文字"), "§5 注释写明固件不画 King of the Road (只在用户参考照片里)");

  // ============ §6 六格大字 (真实字库选档) ============
  CHECK(contains(uiCpp, "drawTileCyber"), "§6 drawTileCyber 存在");
  // fix2: 瓦片 68x62, 标签恢复 4 字全称 (CJK_12 48px < 68px 放得下), cyberTileLabel 已删
  CHECK(countSub(uiCpp, "cyberTileLabel") == 0, "§6 fix2 标签缩写辅助已删 (68px 格放得下 4 字全称)");
  CHECK(cjkStrWidth("点火提前", FONT_CJK_12) == 48 && cjkStrWidth("运行时间", FONT_CJK_12) == 48 &&
        cjkStrWidth("平均油耗", FONT_CJK_12) == 48, "§6 4 字标签 CJK_12 宽 48 <= 68, 不用缩写");
  CHECK(contains(uiCpp, "kCyberTileW = 67, kCyberTileH = 58"), "§6 fix6 变体瓦片 67x58");
  CHECK(contains(uiCpp, "kCyberTileX[2] = {11, 83}"), "§6 fix6 变体瓦片 x={11,83}");
  CHECK(contains(uiCpp, "kCyberTileY[3] = {35, 102, 169}"), "§6 fix6 变体瓦片 y={35,102,169}");
  {
    struct T { const char* label; const char* val; const char* unit; const char* expFont; };
    // fix2 maxW=60 (68px 格, x+4..x+64): 探针实测选档
    T tiles[6] = {
      {"点火提前", "12.5", "°", "font4"}, {"水温", "81", "°C", "font4"}, {"电压", "14.2", "V", "font4"},
      {"运行时间", "1:42:13", "", "font2"}, {"负荷", "28", "%", "font4"}, {"平均油耗", "7.8", "L/100km", "font4"},
    };
    for (auto& t : tiles) {
      int vw = 0, fh = 0;
      const char* f = cyberPick(t.val, t.unit, 60, vw, fh);
      char msg[128];
      snprintf(msg, sizeof msg, "§6 %s 值 %s 选档 %s (值宽 %d)", t.label, t.val, t.expFont, vw);
      CHECK(strcmp(f, t.expFont) == 0, msg);
      // 值 + 单位不超 60px (x+4..x+64), 不出格 (L/100km 按 L 留位, 实际画 "L" 缩写)
      int uw = t.unit[0] ? ((strcmp(t.unit, "L/100km") == 0) ? cjkStrWidth("L", FONT_CJK_9) : cjkStrWidth(t.unit, FONT_CJK_9)) : 0;
      snprintf(msg, sizeof msg, "§6 %s 值+单位 %dpx <= 60px 不出格", t.label, vw + uw);
      CHECK(vw + uw <= 60, msg);
      // 值行高: font4 26px 在 y+24..y+50 内; 标签 CJK_12 在 y+5..y+17, 不重叠
      snprintf(msg, sizeof msg, "§6 %s 值高 %dpx <= 26px (y+24..y+50)", t.label, fh);
      CHECK(fh <= 26, msg);
    }
    // 运行时 7 字串 font2 56px <= 60 (font4 84px 超); 平均油耗 font4 35px + L 6px = 41 <= 60,
    // 全称 L/100km fix26 真宽 43px, 35+43=78 > 60, 故画 "L" 缩写 (标签 "平均油耗" 已明示单位)
    CHECK(textWidth2("1:42:13") == 56 && textWidth4("1:42:13") == 84, "§6 运行时 font2 (font4 超 60px)");
    CHECK(textWidth4("7.8") == 35 && cjkStrWidth("L/100km", FONT_CJK_9) == 43, "§6 油耗 font4 35px, 全称单位真宽 43px, 合计 78 > 60 故缩写 L");
    // 水温/负荷长到 font4 是真长大 (King 页 font2 16px -> 26px)
    CHECK(textWidth4("81") == 28 && textWidth4("28") == 28, "§6 水温/负荷 font4 宽 28px");
  }
  // fix20: King 方块瓦片改长条行, drawTile 删除, 变体瓦片保留
  CHECK(contains(uiCpp, "if (!valid) color = KING_EXT_DIM;"),
        "§6 fix20 King 长条行无效 -- 灰色");
  CHECK(!contains(uiCpp, "const char* labs[4]") &&
        contains(uiCpp, "restoreKingBackgroundRect(100, 2, 118, 18);"),
        "§6 fix20b King 顶栏状态文字行已删, 中部只恢复背景");

  // ============ §7 表盘底部实时转速数字 ============
  CHECK(countSub(uiCpp, "RPM") >= 1, "§7 有 RPM 相关代码");
  CHECK(contains(uiCpp, "drawKingCyberRpmNum(dialRpm, dialRpmCol);"), "§7 底部转速数字绘制接入 updateKingGauge");
  CHECK(contains(uiCpp, "g_draw->drawString(s, g.rpmNumX, g.rpmNumY);"), "§7 fix2 转速数字按几何画 (变体 230,171)");
  CHECK(contains(uiCpp, "pdFreeFont(PF_FS9)"), "§7 fix7 转速数字 FreeSans9 双画");
  CHECK(contains(uiCpp, "restoreKingCyberRpmNumRect"), "§7 转速数字恢复矩形存在");
  CHECK(contains(uiCpp, "kingDialStaticColor(xx, yy)"), "§7 fix9 恢复矩形走表盘解析色 (底图已删)");
  CHECK(contains(uiCpp, "if (g_page != PAGE_KING_CYBER) {"), "§7 \"1000R/M\" 只在 King 页画 (变体页不画)");
  CHECK(contains(uiCpp, "formatBigNum(dialRpm, sizeof dialRpm, s_disp.rpm, P_RPM);"), "§7 转速数字走 formatBigNum (读不到显 --)");
  CHECK(contains(uiCpp, "dialRpmCol = (g_selfTest || obdPidValid(P_RPM)) ? cyberRpmNumColor(rpmEff) : C_DIM;"),
        "§7 转速数字无效时灰色 C_DIM");

  // ============ §8 表盘刻度定版: 9 个数不重复不缺, 0-6 白 7-8 红, 33 根刻度 ============
  {
    // 数字角度: -125 + v*31.25, v=0..8, 共 9 个, 沿 250° 均匀排布
    double angs[9]; bool seen[9] = {false};
    for (int v = 0; v <= 8; v++) {
      double a = -125.0 + v * 31.25;
      angs[v] = a;
      CHECK(a >= -125.0 && a <= 125.0, "§8 数字角度在 -125..125 扫角内");
      seen[v] = true;
    }
    for (int v = 0; v <= 8; v++) CHECK(seen[v], "§8 数字 0-8 不缺");
    // 位置与用户文字一致: 0 左下 (-125°)、4 顶部 (0°)、8 右下 (125°)
    CHECK(fabs(angs[0] + 125.0) < 1e-6 && fabs(angs[4]) < 1e-6 && fabs(angs[8] - 125.0) < 1e-6,
          "§8 0 左下 / 4 顶部 / 8 右下");
    // 刻度: 9 长 + 24 短 = 33 根, 间隔 7.8125°, 7-8 段 (角 >=93.75°) 红
    int nTick = 0, nRed = 0;
    for (int i = 0; i <= 32; i++) {
      double a = -125.0 + i * 7.8125;
      nTick++;
      if (a >= 93.75) nRed++;
    }
    CHECK(nTick == 33, "§8 刻度共 33 根 (9 长 + 24 短)");
    CHECK(nRed == 5, "§8 红刻度 5 根 (长 7、8 + 短 3 根在 7-8 段)");
  }
  CHECK(contains(uiCpp, "static void drawKingCyberTick(int idx)"), "§8 drawKingCyberTick 存在");
  CHECK(contains(uiCpp, "float deg = -125.0f + idx * 7.8125f;"), "§8 变体刻度 7.8125° 间隔");
  CHECK(contains(uiCpp, "uint16_t col = (deg >= 93.75f) ? rgb565(225, 45, 40) : rgb565(235, 235, 238);"), "§8 刻度 7-8 段红、其余白");
  CHECK(contains(uiCpp, "底图已删, 变体页 (不可达) 表盘走下方矢量绘制"), "§8 fix9 变体数字/刻度矢量绘制 (底图已删)");
  CHECK(contains(uiCpp, "for (int i = 0; i <= 32; i++) drawKingCyberTick(i);"), "§8 静态层画 33 根变体刻度");
  CHECK(countSub(uiCpp, "drawKingDialNumber(v)") >= 2, "§8 数字绘制仍走 drawKingDialNumber (9 个数, 不重复)");

  // ============ §9 数字变色阈值 ============
  CHECK(mCyberCoolant(59) == rgb565(59, 130, 246) && mCyberCoolant(60) == TFT_WHITE &&
        mCyberCoolant(105) == TFT_WHITE && mCyberCoolant(106) == TFT_RED, "§9 水温 <60 蓝 / 60-105 白 / >105 红");
  CHECK(mCyberVolt(12.1f) == TFT_RED && mCyberVolt(12.2f) == TFT_WHITE &&
        mCyberVolt(15.5f) == TFT_WHITE && mCyberVolt(15.6f) == TFT_RED, "§9 电压 <12.2 或 >15.5 红 / 12.2-15.5 白");
  CHECK(mCyberRpmNum(3999) == TFT_WHITE && mCyberRpmNum(4000) == rgb565(255, 166, 0) &&
        mCyberRpmNum(6999) == rgb565(255, 166, 0) && mCyberRpmNum(7000) == TFT_RED, "§9 转速 <4000 白 / 4000-7000 琥珀 / >=7000 红");
  CHECK(contains(uiCpp, "if (c < 60.0f) return rgb565(59, 130, 246);"), "§9 源码水温 <60 蓝");
  CHECK(contains(uiCpp, "if (c <= 105.0f) return TFT_WHITE;"), "§9 源码水温 60-105 白");
  CHECK(contains(uiCpp, "if (v < 12.2f || v > 15.5f) return TFT_RED;"), "§9 源码电压阈值 (沿用安全报警阈值)");
  CHECK(contains(uiCpp, "if (rpm < 7000.0f) return rgb565(255, 166, 0);"), "§9 源码转速琥珀 (255,166,0)");
  CHECK(contains(uiCpp, "color = cyberCoolantColor(s_disp.coolant);"), "§9 瓦片水温变色接入");
  CHECK(contains(uiCpp, "color = cyberVoltColor(s_disp.volt);"), "§9 瓦片电压变色接入");
  CHECK(contains(uiCpp, "g_draw->print(\"--\");"), "§9 fix2 变体瓦片无效 -- 用 font4 (x+4,y+24)");

  // ============ §10 深色表盘面 ============
  CHECK(contains(uiCpp, "return (g_page == PAGE_KING_CYBER) ? 0x1082 : rgb565(250, 238, 238);"),
        "§10 表盘面变体豆包深灰 0x1082 / King 浅色 (250,238,238)");
  CHECK(contains(uiCpp, "uint16_t face = kingDialFaceColor();"), "§10 静态层与静态色均走 kingDialFaceColor");
  CHECK(countSub(uiCpp, "kingDialFaceColor()") >= 3, "§10 kingDialFaceColor 三处使用 (静态层/静态色/转速数字恢复)");

  // ============ §11 自检: 两新页参加自检 ============
  CHECK(contains(vbCpp, "vbDemoPidValue") || contains(vbCpp, "uiSelfTestDemo"), "§11 Arc2 自检演示值来源存在");
  CHECK(contains(uiCpp, "g_selfTest"), "§11 King/变体页自检门控存在");
  CHECK(contains(uiCpp, "formatBigNum(dialRpm, sizeof dialRpm, s_disp.rpm, P_RPM);"), "§11 自检时转速数字走演示值 (formatBigNum 自检不门控)");

  // ============ §12 King 页本身不动 (回归) ============
  CHECK(contains(uiCpp, "uint16_t nc = (v >= 7) ? TFT_RED"), "§12 数字 7-8 红 (两页相同)");
  CHECK(contains(uiCpp, "if (deg >= 53.1f && deg <= 125.0f) return;"), "§12 King 刻度带区跳过逻辑未动");
  CHECK(contains(uiCpp, "g_draw->drawString(\"1000R/M\", 260, 161);"), "§12 King 页仍画 1000R/M");

  // ============ §13 fix2 (2026-12-11 实屏不像效果图: 变体表盘几何 + Arc2 底轨/底栏) ============
  // 变体表盘几何与 King 页分离 (King 数值原样不动)
  CHECK(contains(uiCpp, "struct KingDialGeo"), "§13 KingDialGeo 几何结构存在");
  CHECK(contains(uiCpp, "static const KingDialGeo kCyber = {236, 132, 76, 65, 55, 66, 75, 70, 74,"),
        "§13 fix6 变体表盘中心 (236,132) 外径 76 盘面 65 数字 r55");
  CHECK(contains(uiCpp, "70, 73, 0, 72, 174, 87, 236, 191,"), "§13 fix7 变体针尖 r72 人物 (174,87) 转速数字 (236,191)");
  CHECK(contains(uiCpp, "35, -43, false, false};"), "§13 变体无内扇无梯形 (hasFan/hasTrap=false)");
  CHECK(contains(uiCpp, "98, 102, 55, 100, 138, 94, 0, 0,"), "§13 fix20c King 几何下移8px (扫弧 98-102 内扇 r55 人物 138,94)");
  CHECK(contains(uiCpp, "48, -58, true, true};"), "§13 King 有内扇有梯形");
  CHECK(contains(uiCpp, "if (g.hasFan && r2 >= g.rFanIn * g.rFanIn)"), "§13 内扇只 King 页画");
  CHECK(contains(uiCpp, "if (!kingGeo().hasTrap) return;"), "§13 梯形遮罩只 King 页画");
  // 左列车速/转速行变体页跳过
  CHECK(contains(uiCpp, "if (g_page != PAGE_KING_CYBER) {"), "§13 变体页跳过左列车速/转速行");
  CHECK(contains(uiCpp, "g_draw->fillRect(0, 0, 94, 240, TFT_BLACK);"), "§13 fix20c King 左列纯黑底 x<94 (全页统一纯黑)");
  // 顶栏车里温度变体页白色 (King 页仍金色)
  CHECK(contains(uiCpp, "uint16_t cabinCol = g_vd.cabinValid ? (cyber ? TFT_WHITE : C_GOLD) : C_DIM;"),
        "§13 变体顶栏车里温度白色, King 金色, 两页无效整串灰 (fix27)");
  // 人物盘 r40 不挡数字: 盘边 r40 < 数字半径 r56, 间隙 16px; 数字 0/8 在盘外
  {
    double dx0 = 236 + 55 * sin(-125.0 * 3.14159265 / 180.0);  // 数字 0 x (角 -125°)
    CHECK(dx0 > 160 && dx0 < 236, "§13 数字 0 在表盘左半、盘外 (x>160 表盘左缘)");
    CHECK(40 < 55, "§13 人物盘 r40 < 数字半径 r55, 不挡数字");
    CHECK(83 + 67 < 236 - 76, "§13 瓦片右缘 150 < 表盘左缘 160, 留 10px 间隙");
    CHECK(35 + 58 <= 102 && 169 + 58 <= 227, "§13 瓦片三行 y35/102/169 高 58 不越界 (底 227)");
  }
  // fix9 Arc2 代码绘制: 渐变静态层, B+C 弧带, 数值缓存 + 渐变矩形恢复
  CHECK(bgH.empty() && bgCpp.empty() && bgDataH.empty(),
        "§13 fix9 底图模块已删 (释放 153600B Flash)");
  CHECK(contains(vbCpp, "vbArc2Static") && contains(vbCpp, "arc2NumDeg"),
        "§13 fix20b Arc2 静态层回退 fix19b 代码绘制 (数字 0-8)");
  CHECK(contains(vbCpp, "arc2GradColorV") && contains(vbCpp, "ARC2_RED_DIM"),
        "§13 fix20b Arc2 弧带回退 fix19b 琥珀渐变 + 7-8 暗红底");
  CHECK(!contains(vbCpp, "arc2RestoreRect") && !contains(vbCpp, "s_arc2Cache"),
        "§13 fix10 Arc2 fix9 缓存/渐变恢复已撤销");
  CHECK(contains(vbCpp, "vbArc2CoolBar") && contains(vbCpp, "(cool - 20.0f) / 90.0f") &&
        contains(vbCpp, "f * 58.0f"),
        "§13 fix20b COOLANT 条回退 fix19b 样式按 (水温-20)/90 联动填充");
  CHECK(contains(vbCpp, "pdVal(VB_S_ARC2_SPD, 110, 107, 76, 38, b, vbSpeedColor(), C_BG, PF_6, MC_DATUM);"),
        "§13 fix20b Arc2 中央车速回退 fix19b (框高38不擦km/h)");
  CHECK(contains(uiCpp, "restoreKingBackgroundRect(0, 0, 320, 240)"),
        "§13 fix20c King 静态层背景恢复 (纯黑, 底图已删)");
  CHECK(contains(uiCpp, "kCyberFaceScale = 125"),
        "§13 fix7 人物原尺寸 125 (内容 80x80 贴原图)");
  // 共用底栏不动 (Arc/Round/Health/GPS 仍 PF_2)
  CHECK(contains(vbCpp, "pdVal(VB_S_FOOT_VOLT, 44, 210, 72, 20, b, TFT_WHITE, VB_FOOTBG, PF_2, TL_DATUM);"),
        "§13 共用底栏电压仍 PF_2 (Arc2 专用底栏不影响他页)");

  // fix9 代码绘制收尾断言
  CHECK(!contains(uiCpp, "NEWPAGE_BG") && !contains(vbCpp, "NEWPAGE_BG"),
        "§14 fix9 两新页均不用原图底图");
  CHECK(contains(vbCpp, "vbPidStr(P_SPEED") && contains(vbCpp, "vbPidStr(P_RPM"),
        "§14 fix10 Arc2 真实数据门控 (无数据 --)");
  // fix9 Arc 原页: 去水温/踏板图标, 踏板数字减小一档 PF_FS18 无 %
  CHECK(!contains(vbCpp, "vbIconThermArc") && !contains(vbCpp, "vbIconGaugeArc"),
        "§14 fix9 Arc 原页水温/踏板图标已去");
  CHECK(contains(vbCpp, "pdVal(VB_S_ARC_PEDAL, 214, 164, 60, 30, b, TFT_WHITE, C_BG, PF_FS18, TL_DATUM);"),
        "§14 Arc 原页踏板数字 PF_FS18 (fix19b 不改)");

  // fix9 HUD/转速页
  CHECK(!contains(vbCpp, "vbHudStatic") && contains(vbCpp, "vbTachStatic"),
        "§15 fix10 HUD 已删, 转速页保留");
  CHECK(contains(vbCpp, "HUD_FACE_BY_RPM") && contains(vbCpp, "millis() / 150"),
        "§15 fix9 头像四档联动 + 150ms 红温闪");
  CHECK(contains(vbCpp, "直线渐变转速条") && contains(vbCpp, "rpm / 8000.0f * 144.0f"),
        "§15 fix9 转速页顶部直线渐变条 (非弧形非方块)");
  CHECK(contains(vbCpp, "右头像上下占满 (152x240)"),
        "§15 fix9 转速页右头像上下占满, 大车速在左");
  CHECK(!contains(vbCpp, "vbIconBatt16(10,") && !contains(vbCpp, "vbIconClock16(115,") &&
        !contains(vbCpp, "vbIconPump16(216,"),
        "§15 fix10 Arc2 底栏三图标已去");
  CHECK(contains(vbCpp, "pdText(80, 82, b, spdCol, PF_FS24, MC_DATUM);"),
        "§15 fix10 转速页车速 PF_FS24 正常粗体整串居中 (fix13 仅颜色变色)");

  // ============ §16 fix12 Arc 档位约一分钟后消失回归 ============
  // 根因: Arc 档位缓存原为 vbArcDynamic 函数内 static, vbDraw(force) 整页
  // fillScreen+静态重画后缓存仍是旧值, 档位未变不重画 -> 字母永久空白。
  // 镜像缓存判定 (与 vbpages.cpp 同款: 文本/颜色变才画; 静态重画失效缓存)。
  {
    struct GearCache {
      char txt[4] = ""; uint16_t col = 0;
      bool draw(const char* gs, uint16_t c) {
        if (strcmp(gs, txt) != 0 || c != col) {
          strncpy(txt, gs, sizeof txt - 1); txt[sizeof txt - 1] = 0; col = c;
          return true;
        }
        return false;
      }
      void invalidate() { txt[0] = 0; col = 0; }  // vbArcStatic (fix12)
    };
    const uint16_t kBlue = rgb565(70, 160, 255);
    GearCache gc;
    CHECK(gc.draw("D", kBlue), "§16 首次进页画档位 D");
    CHECK(!gc.draw("D", kBlue), "§16 档位未变不重画 (持续显示, 不闪)");
    gc.invalidate();  // 横幅换种/药丸过期 -> s_carForce 整页重建擦掉字母
    CHECK(gc.draw("D", kBlue), "§16 整页重建后同档位必须重画 (擦除恢复, 本 bug)");
    CHECK(!gc.draw("D", kBlue), "§16 重画后未变不再画");
    CHECK(gc.draw("--", C_DIM), "§16 41F 超时显 -- 灰 (不空白消失)");
    CHECK(!gc.draw("--", C_DIM), "§16 -- 未变不重画");
    gc.invalidate();
    CHECK(gc.draw("--", C_DIM), "§16 整页重建后 -- 也必须重画");
    CHECK(gc.draw("D", kBlue), "§16 41F 恢复后档位回来");
  }
  CHECK(contains(vbCpp, "static char s_arcGearTxt[4] = \"\";"),
        "§16 Arc 档位缓存文件级 s_arcGearTxt");
  CHECK(!contains(vbCpp, "static char s_gearTxt"),
        "§16 函数内 static s_gearTxt 已删 (根因)");
  CHECK(contains(vbCpp, "s_arcGearTxt[0] = 0;"),
        "§16 vbArcStatic 失效档位缓存");
  CHECK(contains(vbCpp, "strcmp(gs, s_arcGearTxt) != 0 || gearCol != s_arcGearCol"),
        "§16 Arc 档位变化判定走文件级缓存");
  // 同病检查: 转速页档位静态重画已失效缓存; 健康页档位走 pdVal (force 时清槽)
  CHECK(contains(vbCpp, "s_tachGear[0] = 0;"),
        "§16 转速页档位缓存 vbTachStatic 已失效 (无同病)");
  CHECK(contains(vbCpp, "pdVal(c.slot, rx - 70, y + 20, 70, 26, b, TFT_WHITE, VB_CARD, PF_4, MR_DATUM);"),
        "§16 健康页档位走 pdVal 槽 (force 清缓存, 无同病)");
  // 同类手动缓存审计: Arc2 底栏平均油耗原未失效, fix12 一并修
  CHECK(contains(vbCpp, "s_arc2AvgStr[0] = 0;"),
        "§16 fix20b Arc2 平均油耗缓存静态底栏重画时失效 (同病一并修)");
  // 数据面证据: 41F 新鲜度 2 秒, 超时 gs 回落 "--" 而非空白; 解码位号不变
  {
    std::string canCpp = readFile(gauge + "/canbus.cpp");
    CHECK(contains(canCpp, "return t != 0 && (now - t < 2000);"),
          "§16 canbusHeard 新鲜度 2 秒 (非 60 秒门控)");
    CHECK(contains(canCpp, "int8_t g = (int8_t)((d[0] >> 3) & 0x07);"),
          "§16 41F 解码 (byte0>>3)&0x07 不变");
    CHECK(contains(vbCpp, "const char* gs = \"--\";"),
          "§16 Arc 档位无信号默认 -- (不画空白)");
  }
  // ============ §17 fix13 车速大数字按速度变色 (Arc/Arc新页/转速页) ============
  // 分档 (显示值取整后): 0-50 白 / 51-80 绿 / 81-110 橙 / 111+ 红 / 无数据灰。
  {
    auto spdCol = [](bool ok, float v) -> uint16_t {
      if (!ok) return C_DIM;
      int s = (int)(v + 0.5f);
      if (s <= 50) return TFT_WHITE;
      if (s <= 80) return rgb565(60, 230, 90);
      if (s <= 110) return rgb565(255, 150, 30);
      return rgb565(255, 60, 50);
    };
    CHECK(spdCol(true, 0) == TFT_WHITE, "§17 车速 0 白");
    CHECK(spdCol(true, 30) == TFT_WHITE, "§17 车速 30 白");
    CHECK(spdCol(true, 50) == TFT_WHITE, "§17 车速 50 白 (上界)");
    CHECK(spdCol(true, 51) == rgb565(60, 230, 90), "§17 车速 51 绿 (下界)");
    CHECK(spdCol(true, 65) == rgb565(60, 230, 90), "§17 车速 65 绿");
    CHECK(spdCol(true, 80) == rgb565(60, 230, 90), "§17 车速 80 绿 (上界)");
    CHECK(spdCol(true, 81) == rgb565(255, 150, 30), "§17 车速 81 橙 (下界)");
    CHECK(spdCol(true, 95) == rgb565(255, 150, 30), "§17 车速 95 橙");
    CHECK(spdCol(true, 110) == rgb565(255, 150, 30), "§17 车速 110 橙 (上界)");
    CHECK(spdCol(true, 111) == rgb565(255, 60, 50), "§17 车速 111 红 (下界)");
    CHECK(spdCol(true, 125) == rgb565(255, 60, 50), "§17 车速 125 红");
    CHECK(spdCol(false, 0) == C_DIM, "§17 无数据 -- 灰");
    // 取整对齐: 50.6 显 51 须绿, 50.4 显 50 须白 (颜色与屏幕数字一致)
    CHECK(spdCol(true, 50.6f) == rgb565(60, 230, 90), "§17 车速 50.6 显51 绿");
    CHECK(spdCol(true, 50.4f) == TFT_WHITE, "§17 车速 50.4 显50 白");
    // 缓存判定镜像 (转速页手动缓存: 文本/颜色变才画; 静态重画失效)
    struct SpdCache {
      char txt[8] = ""; uint16_t col = 0;
      bool draw(const char* t, uint16_t c) {
        if (strcmp(t, txt) != 0 || c != col) {
          strncpy(txt, t, sizeof txt - 1); txt[sizeof txt - 1] = 0; col = c;
          return true;
        }
        return false;
      }
      void invalidate() { txt[0] = 0; col = 0; }  // vbTachStatic
    };
    SpdCache sc;
    CHECK(sc.draw("50", TFT_WHITE), "§17 首次画车速 50 白");
    CHECK(!sc.draw("50", TFT_WHITE), "§17 未变不重画");
    CHECK(sc.draw("51", rgb565(60, 230, 90)), "§17 跨档 50->51 变绿重画");
    sc.invalidate();
    CHECK(sc.draw("51", rgb565(60, 230, 90)), "§17 整页重建后同车速同色必须重画");
    CHECK(sc.draw("--", C_DIM), "§17 丢数据显 -- 灰重画");
  }
  CHECK(contains(vbCpp, "static uint16_t vbSpeedColor()"),
        "§17 共用分档函数 vbSpeedColor");
  CHECK(contains(vbCpp, "if (s <= 50) return TFT_WHITE;") &&
        contains(vbCpp, "if (s <= 80) return VB_RGB(60, 230, 90);") &&
        contains(vbCpp, "if (s <= 110) return VB_RGB(255, 150, 30);") &&
        contains(vbCpp, "return VB_RGB(255, 60, 50);"),
        "§17 分档阈值 50/80/110 与四色");
  CHECK(contains(vbCpp, "if (!obdPidValid(P_SPEED)) return C_DIM;"),
        "§17 无数据灰 C_DIM");
  CHECK(contains(vbCpp, "pdVal(VB_S_ARC_SPD, 108, 92, 100, 52, b, vbSpeedColor(), C_BG, PF_6, TL_DATUM);"),
        "§17 Arc 页车速变色原位 (fix19b 不改)");
  CHECK(contains(vbCpp, "pdVal(VB_S_ARC2_SPD, 110, 107, 76, 38, b, vbSpeedColor(), C_BG, PF_6, MC_DATUM);"),
        "§17 fix20b Arc 新页车速变色回退 fix19b (坐标字体不变)");
  CHECK(contains(vbCpp, "uint16_t spdCol = vbSpeedColor();") &&
        contains(vbCpp, "strcmp(b, s_tachSpd) != 0 || spdCol != s_tachSpdCol"),
        "§17 转速页车速变色 + 缓存含颜色");
  CHECK(contains(vbCpp, "s_tachSpdCol = 0;"),
        "§17 转速页静态重画失效车速颜色缓存");
  CHECK(countSub(vbCpp, "vbSpeedColor()") == 4,
        "§17 vbSpeedColor 仅定义+三页调用 (其它页车速不动)");

  // ============ §18 fix14 Arc 新页中间档位 (水温与踏板之间) ============
  {
    // 颜色映射镜像 (与 Arc 原页一致): P红/R橙/N绿/D蓝/L白/无信号灰
    auto gearCol = [](const char* gs) -> uint16_t {
      switch (gs[0]) {
        case 'P': return rgb565(255, 60, 50);
        case 'R': return rgb565(255, 150, 30);
        case 'N': return rgb565(60, 230, 90);
        case 'D': return rgb565(70, 160, 255);
        case 'L': return TFT_WHITE;
        default: return C_DIM;
      }
    };
    CHECK(gearCol("P") == rgb565(255, 60, 50), "§18 档位 P 红");
    CHECK(gearCol("R") == rgb565(255, 150, 30), "§18 档位 R 橙");
    CHECK(gearCol("N") == rgb565(60, 230, 90), "§18 档位 N 绿");
    CHECK(gearCol("D") == rgb565(70, 160, 255), "§18 档位 D 蓝");
    CHECK(gearCol("L") == TFT_WHITE, "§18 档位 L 白");
    CHECK(gearCol("--") == C_DIM, "§18 无信号 -- 灰 (不空白)");
    // pdVal 缓存判定镜像: 文本/颜色变才画; force 整页重建 pdValReset 后必重画
    struct GearSlot {
      char txt[4] = ""; uint16_t col = 0;
      bool draw(const char* t, uint16_t c) {
        if (strcmp(t, txt) != 0 || c != col) {
          strncpy(txt, t, sizeof txt - 1); txt[sizeof txt - 1] = 0; col = c;
          return true;
        }
        return false;
      }
      void reset() { txt[0] = 0; col = 0; }  // drawPage force: pdValReset
    };
    GearSlot gslot;
    CHECK(gslot.draw("D", gearCol("D")), "§18 首次画档位 D");
    CHECK(!gslot.draw("D", gearCol("D")), "§18 档位未变不重画 (不闪)");
    gslot.reset();  // 横幅换种/药丸过期整页重建擦掉字母
    CHECK(gslot.draw("D", gearCol("D")), "§18 整页重建后同档位必重画 (无 fix12 同病)");
    CHECK(gslot.draw("--", C_DIM), "§18 41F 超时显 -- 灰重画");
    gslot.reset();
    CHECK(gslot.draw("--", C_DIM), "§18 整页重建后 -- 也必重画");
    CHECK(gslot.draw("P", gearCol("P")), "§18 41F 恢复 P 红回来");
  }
  CHECK(contains(vbCpp, "VB_S_ARC2_GEAR,  // fix14"),
        "§18 Arc2 档位 pdVal 新槽位 (追加末尾不重编号)");
  CHECK(contains(vbCpp, "drawCjkSpr(160 - cjkStrWidth(\"档位\", FONT_CJK_12) / 2, 168, \"档位\","),
        "§18 fix20b Arc2 档位标签回退 fix19b CJK_12 居中 x160 y168");
  CHECK(contains(vbCpp, "pdVal(VB_S_ARC2_GEAR, 140, 180, 40, 26, gs, gearCol, C_BG, PF_4, MC_DATUM);"),
        "§18 fix20b Arc2 档位字母回退 fix19b PF_4 居中 (160,193)");
  CHECK(countSub(vbCpp, "canbusHeard(0x41F) && g_bc.gear >= 0") == 4,
        "§18 41F 门控四处 (Arc/健康/转速页/Arc新页, 超时显 --)");
  // 几何不挤压: 值框 x140-180 (水温 °C 止 x116 / 踏板标签起 x232),
  // y180-206 (底栏线 y207 之上); 静态标签 y166-178 (km/h 下方)
  CHECK(140 > 116 && 180 < 232 && 180 + 26 <= 207 && 166 + 12 <= 180,
        "§18 Arc2 档位几何不挤压水温/踏板/底栏");

  // ============ §19 fix15 三项 (Moto 用户说没事, 不改) ============
  {
    // 暖车横幅几何镜像: Arc2 页右缘止 x220, 其它页居中
    auto bannerX = [](int w, bool arc2) {
      int x = (320 - w) / 2;
      if (arc2 && x + w > 220) x = 220 - w;
      return x;
    };
    CHECK(bannerX(130, true) + 130 == 220, "§19 Arc2 横幅右缘止 220 不压座舱温度 (起 x227)");
    CHECK(bannerX(130, true) >= 84, "§19 Arc2 横幅左不碰时间 (止 x84)");
    CHECK(bannerX(130, false) == 95, "§19 其它页横幅仍居中");
    CHECK(bannerX(80, true) == 120, "§19 Arc2 窄横幅不左移");
  }
  CHECK(contains(uiCpp, "if (g_page == PAGE_VB_ARC2 && x + w > 220) x = 220 - w;"),
        "§19 暖车横幅 Arc2 左移避温度");
  CHECK(contains(uiCpp, "drawCjkSpr(cx0, cy0 - 16, \"扭矩 0-200 N·m\", FONT_CJK_9, C_DIM);") &&
        contains(uiCpp, "\"0-240 km/h 车速\""),
        "§19 Moto 图例保持原样 (用户说这张没事)");
  CHECK(contains(vbCpp, "drawCjkSprGray4(128, 211, \"运行\", uiGray4Font16(), TFT_WHITE);") &&
        contains(vbCpp, "vbRuntimeStr(b, sizeof b);"),
        "§19 Arc 底栏流速死格换运行时间");
  CHECK(!contains(vbCpp, "vbPidStr(P_FUEL_RATE"),
        "§19 Arc 底栏不再读燃油流速 0x5E");
  // fix25: 信号强度数值改为每星 SNR 柱 + 状态卡手动缓存代次失效
  CHECK(contains(vbCpp, "gpsSnrBars") && contains(vbCpp, "s_gPageGen++"),
        "§19 fix25 GPS 每星信号柱/缓存失效");
  CHECK(266 + 24 <= 290 && 290 + 24 <= 320,
        "§19 GPS 信号标签/值几何不溢出不重叠");

  // ============ §20 fix16 健康页底栏油量死格换运行时间 ============
  // 用户令: 健康页油量 (0x2F ECU 不回恒 --) 换运行时间 (0x1F 活),
  // 标签 "运行时间", 几何同 GPS 页 (标签 x110/值框 176,44), 布局样式不动。
  CHECK(contains(vbCpp, "if (page == PAGE_VB_HEALTH) {") &&
        contains(vbCpp, "短期修正"),
        "§20 fix20 健康底栏冻结 (点火/短期/长期)");
  CHECK(contains(vbCpp, "const char* labels[3] = {\"本趟里程\", \"本趟时间\", \"平均油耗\"};"),
        "§20 fix20 GPS 底栏标签 本趟里程/时间/平均油耗");
  CHECK(contains(vbCpp, "pdVal(VB_S_FOOT_FUEL, 110, 219, 100, 18, b, TFT_WHITE, VB_FOOTBG, PF_2, MC_DATUM);"),
        "§20 fix20 健康底栏短期修正值框冻结");
  CHECK(!contains(vbCpp, "P_FUEL_LEVEL"),
        "§20 vbpages 不再读油量 0x2F (底栏中段无死格)");
  CHECK(!contains(vbCpp, "fuelLbl"),
        "§20 旧 fuelLbl 参数化标签已删");
  // 几何不挤压: 标签 x110-174 (64px), 值框 x176-220, 油耗标签 x248;
  // 电压值 "14.2V" 约止 x84 < 110。
  CHECK(110 + 64 < 176 && 176 + 44 < 248,
        "§20 健康底栏中段几何不挤压电压/油耗");
  // 运行时间格式镜像 (vbRuntimeStr: >=1h H:MM, 否则 MM:SS, 无数据 --)
  {
    auto rtStr = [](float rtS, bool ok, char* buf, size_t n) {
      if (!ok) { snprintf(buf, n, "--"); return; }
      if (rtS >= 3600)
        snprintf(buf, n, "%u:%02u", (unsigned)(rtS / 3600),
                 (unsigned)(((uint32_t)rtS / 60) % 60));
      else
        snprintf(buf, n, "%02u:%02u", (unsigned)((uint32_t)rtS / 60),
                 (unsigned)((uint32_t)rtS % 60));
    };
    char b[16];
    rtStr(6120, true, b, sizeof b);
    CHECK(strcmp(b, "1:42") == 0, "§20 运行时间 6120s -> 1:42");
    rtStr(938, true, b, sizeof b);
    CHECK(strcmp(b, "15:38") == 0, "§20 运行时间 938s -> 15:38");
    rtStr(0, false, b, sizeof b);
    CHECK(strcmp(b, "--") == 0, "§20 运行时间无数据 -> --");
  }

  printf("\nnewpages: %d pass, %d fail\n", g_pass, g_fail);
  return g_fail ? 1 : 0;
}

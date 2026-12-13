// ============================================================
// 小智页 v17 仪表盘式专项主机测试 (2026-12-08, 用户确认改回 v17)
// 定版样图 mockup/page5-xiaozhi-v17-{default,hot,fault,offline}.png,
// 规格 docs/UI定版规格.md「第五页」节; 固件 gauge_page_xiaozhi.cc。
// 测: 布局几何镜像 (四面板不越界、不重叠) + 猫姿势优先级镜像 +
// 四态判定镜像 + 离线存货标注镜像 + 车辆卡故障码语义 (未读≠无码) +
// 页号 12 + 真实源码检查 (防镜像漂移: 聊天式残留、农历/日落导出、
// IsOnline/唤醒进入、字库 11 缺字已补) + 关键字符串宽度 (320 实屏放得下)。
// 用法: g++ -std=c++17 test_xiaozhi_v17.cc -o test_xiaozhi_v17
//       ./test_xiaozhi_v17 [gauge 源码目录] [board 目录]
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

// ---- 宽度模型 (与固件 CJK 字库一致: 宽字=size, 其余=(size+1)/2) ----
static bool isWideCp(uint32_t cp) {
  return (0x1100 <= cp && cp <= 0x11FF) || (0x2E80 <= cp && cp <= 0x9FFF) ||
         (0xA000 <= cp && cp <= 0xA4CF) || (0xAC00 <= cp && cp <= 0xD7AF) ||
         (0xF900 <= cp && cp <= 0xFAFF) || (0xFE30 <= cp && cp <= 0xFE6F) ||
         (0xFF00 <= cp && cp <= 0xFF60) || (0x20000 <= cp && cp <= 0x2FA1F);
}
static int cjkWidth(const char* s, int size) {
  int w = 0;
  for (const unsigned char* p = (const unsigned char*)s; *p;) {
    uint32_t cp;
    int n;
    if (*p < 0x80) { cp = *p; n = 1; }
    else if ((*p & 0xE0) == 0xC0) { cp = ((*p & 0x1F) << 6) | (p[1] & 0x3F); n = 2; }
    else if ((*p & 0xF0) == 0xE0) { cp = ((*p & 0x0F) << 12) | ((p[1] & 0x3F) << 6) | (p[2] & 0x3F); n = 3; }
    else { cp = ((*p & 0x07) << 18) | ((p[1] & 0x3F) << 12) | ((p[2] & 0x3F) << 6) | (p[3] & 0x3F); n = 4; }
    w += isWideCp(cp) ? size : (size + 1) / 2;
    p += n;
  }
  return w;
}

// ---- 姿势优先级镜像 (与固件 selectCatPose 一致) ----
enum Pose { P_DEFAULT, P_LISTEN, P_TALK, P_STRETCH, P_HOT, P_COLD, P_RAIN, P_SUNNY, P_YAWN, P_NOD, P_SLEEP };
enum Chat { C_IDLE, C_LISTENING, C_SPEAKING };
static Pose selectPose(bool online, Chat chat, bool cabinValid, float cabinTemp,
                       uint32_t tripSec, bool engineOn, int hour, int cond, uint32_t uptimeMs) {
  if (chat == C_LISTENING) return P_LISTEN;
  if (chat == C_SPEAKING) return P_TALK;
  if (!online) return P_SLEEP;
  if (engineOn && tripSec >= 2 * 3600) return P_YAWN;
  if (cabinValid && cabinTemp >= 32) return P_HOT;
  if (cabinValid && cabinTemp <= 10) return P_COLD;
  if (cond == 3 || cond == 4) return P_RAIN;
  if (cond == 0) return P_SUNNY;
  if (hour >= 23 || hour < 5) return P_NOD;
  if (uptimeMs < 10000) return P_STRETCH;
  return P_DEFAULT;
}

int main(int argc, char** argv) {
  std::string gaugeDir = argc > 1 ? argv[1] : "../main/boards/es3n28p-gauge/gauge";
  std::string boardDir = argc > 2 ? argv[2] : "../main/boards/es3n28p-gauge";
  std::string pageCc = readFile(boardDir + "/gauge_page_xiaozhi.cc");
  std::string pageH = readFile(boardDir + "/gauge_page_xiaozhi.h");
  std::string uiCpp = readFile(gaugeDir + "/ui.cpp");
  std::string uiH = readFile(gaugeDir + "/ui.h");
  std::string dataH = readFile(gaugeDir + "/data.h");
  std::string bridgeCc = readFile(boardDir + "/gauge_bridge.cc");
  std::string bridgeH = readFile(boardDir + "/gauge_bridge.h");
  std::string fontH = readFile(gaugeDir + "/font_cjk.h");
  std::string assetsH = readFile(gaugeDir + "/assets.h");
  CHECK(!pageCc.empty(), "read gauge_page_xiaozhi.cc");
  CHECK(!pageH.empty(), "read gauge_page_xiaozhi.h");
  CHECK(!uiCpp.empty(), "read ui.cpp");
  CHECK(!uiH.empty(), "read ui.h");
  CHECK(!dataH.empty(), "read data.h");
  CHECK(!bridgeCc.empty(), "read gauge_bridge.cc");
  CHECK(!fontH.empty(), "read font_cjk.h");
  CHECK(!assetsH.empty(), "read assets.h");

  // ---- 1. 布局几何: 四面板在 320×240 内, 互不重叠 ----
  struct Rect { int x0, y0, x1, y1; const char* name; };
  Rect panels[4] = {
    {10, 30, 117, 230, "left"}, {123, 30, 310, 139, "weather"},
    {123, 145, 215, 230, "vehicle"}, {221, 145, 310, 230, "home"},
  };
  for (auto& r : panels) {
    CHECK(r.x0 >= 0 && r.y0 >= 28 && r.x1 <= 320 && r.y1 <= 240, "panel inside screen");
  }
  for (int i = 0; i < 4; i++)
    for (int j = i + 1; j < 4; j++) {
      bool overlap = panels[i].x0 < panels[j].x1 && panels[j].x0 < panels[i].x1 &&
                     panels[i].y0 < panels[j].y1 && panels[j].y0 < panels[i].y1;
      CHECK(!overlap, "panels do not overlap");
    }
  // 顶栏: 状态文字(21..69) + 日期(右缘 312) 之间留足车速转速居中区
  CHECK(cjkWidth("11月25日 · 农历十月初六", 9) <= 106 + 6, "date width fits");
  CHECK(cjkWidth("120", 12) + cjkWidth(" km/h", 9) + cjkWidth(" · ", 9) +
        cjkWidth("8000", 12) + cjkWidth(" r/min", 9) <= 137, "speed+rpm worst fits gap");

  // ---- 2. 猫姿势优先级 ----
  CHECK(selectPose(false, C_IDLE, true, 36, 0, true, 12, 0, 60000) == P_SLEEP, "offline->sleep beats hot");
  CHECK(selectPose(false, C_IDLE, true, 20, 0, true, 2, 0, 60000) == P_SLEEP, "offline->sleep beats night");
  CHECK(selectPose(false, C_LISTENING, true, 20, 0, true, 12, 0, 60000) == P_LISTEN, "listen overrides offline");
  CHECK(selectPose(true, C_SPEAKING, true, 20, 0, true, 12, 0, 60000) == P_TALK, "talk overrides");
  CHECK(selectPose(true, C_IDLE, true, 35, 7200, true, 12, 3, 60000) == P_YAWN, "long-drive beats hot");
  CHECK(selectPose(true, C_IDLE, true, 32, 0, true, 12, -1, 60000) == P_HOT, "cabin 32 -> hot");
  CHECK(selectPose(true, C_IDLE, true, 31.9f, 0, true, 12, -1, 60000) == P_DEFAULT, "cabin 31.9 not hot");
  CHECK(selectPose(true, C_IDLE, true, 10, 0, true, 12, -1, 60000) == P_COLD, "cabin 10 -> cold");
  CHECK(selectPose(true, C_IDLE, true, 35, 0, true, 12, 3, 60000) == P_HOT, "hot beats rain");
  CHECK(selectPose(true, C_IDLE, true, 20, 0, true, 12, 3, 60000) == P_RAIN, "rain cond 3");
  CHECK(selectPose(true, C_IDLE, true, 20, 0, true, 12, 4, 60000) == P_RAIN, "thunder cond 4");
  CHECK(selectPose(true, C_IDLE, true, 20, 0, true, 12, 0, 60000) == P_SUNNY, "sunny cond 0");
  CHECK(selectPose(true, C_IDLE, true, 20, 0, true, 12, 1, 60000) == P_DEFAULT, "cloudy cond 1 no pose");
  CHECK(selectPose(true, C_IDLE, false, 0, 0, true, 23, -1, 60000) == P_NOD, "night 23 -> nod");
  CHECK(selectPose(true, C_IDLE, false, 0, 0, true, 4, -1, 60000) == P_NOD, "night 4 -> nod");
  CHECK(selectPose(true, C_IDLE, false, 0, 0, true, 5, -1, 60000) == P_DEFAULT, "hour 5 not night");
  CHECK(selectPose(true, C_IDLE, false, 0, 0, true, 12, -1, 5000) == P_STRETCH, "startup stretch <10s");
  CHECK(selectPose(true, C_IDLE, false, 0, 0, true, 12, -1, 10000) == P_DEFAULT, "stretch only <10s");
  CHECK(selectPose(true, C_IDLE, true, 20, 7199, true, 12, -1, 60000) == P_DEFAULT, "trip 7199s not long-drive");
  CHECK(selectPose(true, C_IDLE, true, 20, 7200, false, 12, -1, 60000) == P_DEFAULT, "long-drive needs engineOn");

  // ---- 3. 四态判定 ----
  auto isFault = [](bool readOk, bool incomplete, int n) { return readOk && !incomplete && n > 0; };
  auto isHot = [](bool valid, float t) { return valid && t >= 32; };
  CHECK(isFault(true, false, 2) && !isFault(true, false, 0), "fault needs count>0");
  CHECK(!isFault(false, false, 2), "dtc unread is not fault");
  CHECK(!isFault(true, true, 2), "dtc incomplete is not fault");
  CHECK(isHot(true, 32) && !isHot(true, 31.9f) && !isHot(false, 40), "hot threshold");

  // ---- 4. 离线存货标注 (镜像固件格式) ----
  char r1[64];
  snprintf(r1, sizeof r1, "%s 更新的存货·已离线%u小时%u分", "14:32", 2, 48);
  CHECK(contains(r1, "存货") && contains(r1, "已离线"), "cached annotation has stock+offline");
  CHECK(contains(r1, "14:32"), "cached annotation has update time");
  CHECK(cjkWidth("23:59 更新的存货·已离线12小时30分", 9) <= 172, "cached line worst fits weather card");

  // ---- 5. 车辆卡故障码语义: 未读到 ≠ 无码 ----
  auto dtcText = [](bool readOk, bool incomplete, int n, char* out) {
    if (!readOk || incomplete) snprintf(out, 32, "故障码 --");
    else if (n > 0) snprintf(out, 32, "故障码 %u 个", n);
    else snprintf(out, 32, "无故障码");
  };
  char dt[32];
  dtcText(false, false, 0, dt); CHECK(!strcmp(dt, "故障码 --"), "dtc unread -> --");
  dtcText(true, true, 2, dt); CHECK(!strcmp(dt, "故障码 --"), "dtc incomplete -> --");
  dtcText(true, false, 2, dt); CHECK(!strcmp(dt, "故障码 2 个"), "dtc 2 -> red text");
  dtcText(true, false, 0, dt); CHECK(!strcmp(dt, "无故障码"), "dtc 0 read ok -> green");

  // ---- 6. 页号: 简表 10 / 小智 11 / 诊断 12 (fix4 删 Round 页, 总 13 页) ----
  CHECK(contains(dataH, "PAGE_SIMPLE,") && contains(dataH, "PAGE_XIAOZHI,") &&
        contains(dataH, "PAGE_DIAG,"), "page enum names");
  CHECK(contains(dataH, "PAGE_XIAOZHI,  // 10:"), "xiaozhi is page 10");
  CHECK(contains(dataH, "PAGE_SIMPLE,   // 9:"), "simple is page 9");
  CHECK(contains(dataH, "PAGE_DIAG,     // 11:"), "diag is page 11");
  CHECK(contains(uiCpp, "9 简表 →"), "short-press cycle order (简表 9)");
  CHECK(contains(uiCpp, "10 小智 → 11 诊断 → 回 0"), "short-press cycle order (小智 10 -> 诊断 11 -> 回 0)");

  // ---- 7. 源码检查: v17 内容在, 聊天式残留不在 ----
  const char* v17markers[] = {"车辆", "家里", "农历", "日落", "存货", "已离线",
    "小智在线", "小智离线", "selectCatPose", "IMG_CAT_HOT", "IMG_CAT_SLEEP",
    "IMG_CAT_RAIN", "IMG_CAT_SUNNY", "IMG_CAT_YAWN", "IMG_CAT_NOD",
    "IMG_CAT_COLD", "IMG_CAT_STRETCH", "xiaozhiPageSetWeather", "xiaozhiPageSetHome",
    "drawWeatherCard", "drawVehicleCard", "drawHomeCard", "drawCat("};
  for (auto m : v17markers) CHECK(contains(pageCc, m), "v17 marker present");
  const char* chatLeftovers[] = {"drawBubble", "长按 1 秒唤醒小智", "GetChatMessage",
    "字幕条", "drawSubtitle", "kBubble"};
  for (auto m : chatLeftovers) CHECK(!contains(pageCc, m), "chat leftover absent");
  // 农历/星期/日落已导出 (ui.cpp 非 static + ui.h 声明)
  CHECK(contains(uiCpp, "int weekdayOf(int y, int m, int d) {"), "weekdayOf exposed");
  CHECK(!contains(uiCpp, "static int weekdayOf"), "weekdayOf not static");
  CHECK(contains(uiCpp, "void lunarStr(int y, int m, int d, char* out, size_t n) {"), "lunarStr exposed");
  CHECK(!contains(uiCpp, "static void lunarStr"), "lunarStr not static");
  CHECK(contains(uiCpp, "float sunsetHour(float lat, float lon, int y, int m, int d, float tz) {"), "sunsetHour exposed");
  CHECK(!contains(uiCpp, "static float sunsetHour"), "sunsetHour not static");
  CHECK(contains(uiH, "int weekdayOf(int y, int m, int d);"), "weekdayOf declared");
  CHECK(contains(uiH, "void lunarStr(int y, int m, int d, char* out, size_t n);"), "lunarStr declared");
  CHECK(contains(uiH, "float sunsetHour(float lat, float lon, int y, int m, int d, float tz);"), "sunsetHour declared");
  // 桥: IsOnline + 唤醒进入门控
  CHECK(contains(bridgeH, "bool IsOnline();"), "IsOnline declared");
  CHECK(contains(bridgeCc, "bool GaugeBridge::IsOnline()"), "IsOnline defined");
  CHECK(contains(bridgeCc, "kDeviceStateIdle") && contains(bridgeCc, "kDeviceStateListening"), "IsOnline states");
  CHECK(contains(bridgeCc, "wakeEntry_"), "wakeEntry flag");
  CHECK(contains(bridgeCc, "if (!wakeEntry_) return;"), "idle return gated on wake entry");
  CHECK(contains(bridgeCc, "wakeEntry_ = true;"), "WakeXiaozhi sets wake entry");
  // 字库: 11 缺字已补 + 总数 1430 (公开版删一字, 作者署名补「搜」一字)
  const char* needHex[] = {"0x4ECA", "0x5385", "0x6674", "0x6E7F", "0x826F", "0x8D27",
                           "0x9634", "0x96E8", "0x96EA", "0x96F7", "0x96FE"};
  for (auto h : needHex) CHECK(contains(fontH, h), "font has new glyph");
  CHECK(contains(fontH, "FONT_CJK_9 = {9, 1430,"), "font count 1430 (public: one glyph removed, author signature glyph added)");
  // 猫图: 11 姿势全在 assets.h, 尺寸 fit 100×105 猫框
  const char* cats[] = {"IMG_CAT_DEFAULT", "IMG_CAT_LISTEN", "IMG_CAT_TALK",
    "IMG_CAT_STRETCH", "IMG_CAT_HOT", "IMG_CAT_COLD", "IMG_CAT_RAIN",
    "IMG_CAT_SUNNY", "IMG_CAT_YAWN", "IMG_CAT_NOD", "IMG_CAT_SLEEP"};
  for (auto c : cats) CHECK(contains(assetsH, c), "cat asset present");
  // 解析 IMG_CAT_* ={w,h,...} 验尺寸
  for (auto c : cats) {
    std::string key = std::string(c) + " = {";
    size_t p = assetsH.find(key);
    CHECK(p != std::string::npos, "cat asset def");
    if (p != std::string::npos) {
      int w = 0, h = 0;
      sscanf(assetsH.c_str() + p + key.size(), "%d, %d", &w, &h);
      CHECK(w > 0 && w <= 100 && h > 0 && h <= 105, "cat fits 100x105 box");
    }
  }

  // ---- 8. 关键字符串宽度 (320 实屏) ----
  CHECK(cjkWidth("17:20", 24) <= 91, "big time fits left col");
  CHECK(cjkWidth("车内 23.5℃", 12) <= 91, "cabin fits left col");
  CHECK(cjkWidth("日落 18:42", 12) <= 91, "sunset fits left col");
  CHECK(cjkWidth("今日 18~26°", 9) + cjkWidth("明日 多云 19~25°", 9) <= 171, "wx row1 fits");
  CHECK(cjkWidth("湿度62% 东南风2级", 9) + cjkWidth("空气良好 紫外线中等", 9) <= 171, "wx row2 fits");
  CHECK(cjkWidth("18时 23°", 9) <= 43, "hourly cell fits");
  CHECK(cjkWidth("平均油耗 8.2", 9) <= 73, "avg fuel fits vehicle card");
  CHECK(cjkWidth("故障码 2 个", 9) <= 73, "dtc text fits vehicle card");
  CHECK(cjkWidth("灯 开2个·关4个", 9) <= 71, "lights row fits home card");
  CHECK(cjkWidth("未配置", 12) <= 71, "unconfigured placeholder fits home card");
  CHECK(cjkWidth("本趟时长", 9) <= 43, "trip label fits cell");
  CHECK(cjkWidth("42 分钟", 12) <= 43, "trip value fits cell");
  CHECK(cjkWidth("18.6 km", 12) <= 43, "trip km fits cell");

  printf("test_xiaozhi_v17: %d passed, %d failed\n", g_pass, g_fail);
  return g_fail ? 1 : 0;
}

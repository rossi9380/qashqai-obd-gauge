// Copyright (c) 2026 抖音搜索啊赛 (Douyin search Asai) / rossi9380 - Qashqai OBD Gauge (see NOTICE / LICENSE)
// ============================================================
// 小智页 v17 仪表盘式 (第 10 页, 二期)
// 定版: 2026-11-25 用户「就这样」; 2026-12-08 用户确认改回此版
// 样图 mockup/page5-xiaozhi-v17-{default,hot,fault,offline}.png
// 规格 docs/UI定版规格.md「第五页」节 (左右分栏版 v14 系 + v17 收尾)
// 布局 320×240 (样图 1280×960 ÷4):
//   顶栏: 小智状态(在线绿点/离线灰点) + 车速·转速(居中, 随值变色) + 日期·农历(右)
//   左栏: 大时间 + 星期 + 车内温度(DS18B20, 金) + 日落(GPS 经纬度本地算) + 猫(上下居中)
//   右上天气卡: 天气图标 + 天气 + 大温度 / 今日高低温 / 明日 / 湿度·风力 / 空气·紫外线 / 逐时 4 格
//   右下双卡: 左「车辆」2×2 (电瓶/水温/平均油耗/故障码, OBD 本地实测) / 右「家里」(HA 状态)
// 四态: default / hot(车内≥32℃) / fault(有故障码) / offline(小智离线)
// 猫 11 姿势 (assets.h 已有全部 RLE, 零新增闪存): 优先级
//   久驾 > 冷/热 > 天气(雨/晴) > 深夜 > 默认; 聆听/说话即时覆盖;
//   离线睡姿优先于深夜; 启动伸懒腰只在通电后 10 秒内播一次。
// 真实数据原则: 天气/家里由联网任务填 (netfetch.cpp; 车上 M03X 到不了家里局域网,
//   但家里服务 自家服务 公网可达、/api/home-status 公开只读免鉴权, 可接;
//   公共天气接口用免 key 的 Open-Meteo), 无数据显 "--" / 离线态, 绝不编假数据。
//   天气离线有存货时: 大温度转暗色、明标「HH:MM 更新的存货·已离线 X 小时 X 分」,
//   逐时预报换成本趟数据条 (本趟时长/里程/平均车速/最高水温)。
// 配色纪律: 金色只给栏目标签(车辆/家里)与车内温度; 白=主数据; 灰=次数据;
//   暗灰=再次级(日落/服务); 绿/红只给状态点与报警; 橙只给天气卡顶部小段 accent。
// 绘制: 帧内缓存, 只重画变化区域; 状态/姿势变化时全量重画, 其余 1 秒刷新一次动态文字。
// 20 秒空闲回落只在长按唤醒进入时生效 (见 gauge_bridge.cc CheckIdleReturn):
//   短按循环进本页是正常仪表页, 不自动踢回。
// ============================================================
#include "gauge_page_xiaozhi.h"

#include <Arduino.h>  // millis()

#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>

#include <TFT_eSPI.h>

#include "gauge/assets.h"  // 二期：与 main/assets.h 重名，必须用 gauge/ 前缀取仪表那份
#include "data.h"
#include "obd.h"  // fix22: obdMilOn 存码措辞
#include "font_cjk.h"
#include "gauge_bridge.h"
#include "ui.h"

// 2026-12-10 全页自检: 自检演示值只读出口 (定义在 ui.cpp; 原型不进 ui.h,
// 与 gt7themes.cpp 同款文件内前向声明)。只读 s_demo, 绝不写; 非自检返回 false。
bool uiSelfTestDemo(float* rpm, float* speed, float* coolant, float* voltage,
                    float* load, float* throttle, float* tripKm, float* avgFuel,
                    float* runtimeS, float* mapKpa, float* intakeTemp,
                    float* oilTemp, float* cvtTemp);

static TFT_eSPI& tft = uiTft();

// ---------------- 颜色 (RGB565; 样图 RGB888 经 rgb565() 转) ----------------
static const uint16_t kBgTop = 0x10A2;     // 背景渐变顶 (23,20,18)
static const uint16_t kBgBot = 0x0841;     // 背景渐变底 (12,10,10)
static const uint16_t kDotCol = 0x2103;    // 背景点阵 (37,33,30)
static const uint16_t kPanel = 0x18C3;     // 卡片底 (31,27,24)
static const uint16_t kPanelHi = 0x2903;   // 卡片顶亮线 (40,35,30)
static const uint16_t kEdge = 0x4A06;      // 卡片描边 (74,64,55)
static const uint16_t kAccent = 0xFBC6;    // 橙 accent (255,120,50)
static const uint16_t kGold = 0xCD6D;      // 金 (206,172,104)
static const uint16_t kText = 0xF77C;      // 主字白 (242,237,230)
static const uint16_t kMuted = 0xAD12;     // 次字灰 (172,162,150)
static const uint16_t kFaint = 0x736C;     // 再次级暗灰 (118,110,100)
static const uint16_t kGreen = 0x4EF0;     // 绿 (74,222,128)
static const uint16_t kRed = 0xFA8A;       // 红 (248,80,80)
static const uint16_t kGrayDot = 0x6B6D;   // 离线灰点 (110,110,110)
static const uint16_t kNoData = 0x8410;    // fix27 美化03: 无数据中性灰 (128,128,128), -- 与单位同灰无米色残留
static const uint16_t kSun = 0xFE28;       // 太阳黄 (255,196,64)
static const uint16_t kCloud = 0xC659;     // 云灰 (196,200,206)
static const uint16_t kRainBlue = 0x653F;  // 雨蓝 (96,165,250)
static const uint16_t kZzz = 0x853B;       // Zzz 蓝 (130,165,220)

// ---------------- 布局 (320×240) ----------------
static const int kTopH = 28;  // 顶栏高
// 顶栏
static const int kDotCx = 14, kDotCy = 14, kDotR = 3;
static const int kStatusX = 21, kStatusY = 8;
static const int kDateRight = 312, kDateY = 10;
// 左栏 (10,30,117,230)
static const int kLeftX0 = 10, kLeftY0 = 30, kLeftX1 = 117, kLeftY1 = 230;
static const int kTimeX = 16, kTimeY = 37;      // 大时间 CJK24
static const int kWeekX = 16, kWeekY = 71;      // 星期 CJK12
static const int kCabinX = 16, kCabinY = 85;    // 车内温度 CJK12 金
static const int kSunsetX = 16, kSunsetY = 100; // 日落 CJK12 暗灰
static const int kLeftDivY = 117;               // 左栏分隔线
static const int kCatCx = 64, kCatBottom = 225; // 猫中心 x / 底边 y
// 天气卡 (123,30,310,139)
static const int kWxX0 = 123, kWxY0 = 30, kWxX1 = 310, kWxY1 = 139;
static const int kWxSunCx = 148, kWxSunCy = 61, kWxSunR = 10;
static const int kWxCondX = 168, kWxCondY = 47;  // 天气 CJK16
static const int kWxCityX = 168, kWxCityY = 67;  // 城市 CJK12 (47 号第一批)
static const int kWxTempCx = 251, kWxTempY = 42; // 大温度 CJK24 居中
static const int kWxRow1Y = 80, kWxRow2Y = 93;   // 两行 CJK9 (fix19 上移给逐时让位)
static const int kWxDivY = 108;                  // 天气卡分隔线
static const int kWxCellW = 46;                  // 逐时格宽 (fix19 43->46 拉开)
static const int kWxIconY = 119, kWxHourY = 129; // 逐时图标/文字 y
static const int kWxTripLabY = 117, kWxTripValY = 126; // 离线本趟条 标签/值 y
// 底部双卡 (fix19: y 145..218 上收, 底缘避开页码药丸 y221,
// 原卡底 230 被药丸压住裁切半行)
static const int kCardY0 = 145, kCardY1 = 218;
static const int kVehX0 = 123, kVehX1 = 215;   // 车辆卡
static const int kHomeX0 = 221, kHomeX1 = 310; // 家里卡
static const int kCardTitleY = 149;            // 栏目标签 CJK12 金 (47 号第一批)
static const int kCardRowY[4] = {165, 179, 193, 207}; // 行 y (CJK9, fix19 等距14)

// 天气状况码: 0 晴 1 多云 2 阴 3 雨 4 雷阵雨 5 雪 6 雾
static const char* kCondText[7] = {"晴", "多云", "阴", "雨", "雷阵雨", "雪", "雾"};

// ---------------- 天气 / 家里快照 (联网任务以后填; 现在无接口, 保持无数据) ----------------
static WeatherSnapshot s_weather;
static HomeSnapshot s_home;

void xiaozhiPageSetWeather(const WeatherSnapshot& w) { s_weather = w; }
void xiaozhiPageSetHome(const HomeSnapshot& h) { s_home = h; }

// ---------------- 猫姿势 ----------------
enum class CatPose : uint8_t {
  Default = 0, Listen, Talk, Stretch, Hot, Cold, Rain, Sunny, Yawn, Nod, Sleep
};

static const RleImg* catImg(CatPose p) {
  switch (p) {
    case CatPose::Listen: return &IMG_CAT_LISTEN;
    case CatPose::Talk: return &IMG_CAT_TALK;
    case CatPose::Stretch: return &IMG_CAT_STRETCH;
    case CatPose::Hot: return &IMG_CAT_HOT;
    case CatPose::Cold: return &IMG_CAT_COLD;
    case CatPose::Rain: return &IMG_CAT_RAIN;
    case CatPose::Sunny: return &IMG_CAT_SUNNY;
    case CatPose::Yawn: return &IMG_CAT_YAWN;
    case CatPose::Nod: return &IMG_CAT_NOD;
    case CatPose::Sleep: return &IMG_CAT_SLEEP;
    case CatPose::Default:
    default: return &IMG_CAT_DEFAULT;
  }
}

// 姿势优先级: 聆听/说话(即时) > 离线睡 > 久驾(≥2h) > 冷/热 > 天气(雨/晴) >
// 深夜(23-05) > 启动(通电 10 秒内) > 默认。离线睡姿优先于深夜。
static CatPose selectCatPose(bool online, GaugeChatState chat, bool cabinValid,
                             float cabinTemp, uint32_t tripSec, bool engineOn,
                             int hour, int cond, uint32_t uptimeMs) {
  if (chat == GaugeChatState::Listening) return CatPose::Listen;
  if (chat == GaugeChatState::Speaking) return CatPose::Talk;
  if (!online) return CatPose::Sleep;
  if (engineOn && tripSec >= 2 * 3600) return CatPose::Yawn;
  if (cabinValid && cabinTemp >= 32) return CatPose::Hot;
  if (cabinValid && cabinTemp <= 10) return CatPose::Cold;
  if (cond == 3 || cond == 4) return CatPose::Rain;
  if (cond == 0) return CatPose::Sunny;
  if (hour >= 23 || hour < 5) return CatPose::Nod;
  if (uptimeMs < 10000) return CatPose::Stretch;
  return CatPose::Default;
}

// ---------------- 状态缓存 (帧内变化检测) ----------------
static bool s_invalidate = true;
static bool s_lastOnline = false;
static CatPose s_lastPose = CatPose::Default;
static bool s_lastFault = false;
static bool s_lastWxLive = false;
static bool s_lastWxHas = false;
static uint32_t s_lastSecTick = 0;  // 上次 1 秒刷新 (秒)
static uint32_t s_offlineSinceMs = 0;  // 离线开始时刻 (有存货时算「已离线 X」)
static char s_lastClock[8] = "";

void xiaozhiPageInvalidate() { s_invalidate = true; }

// ---------------- 小工具 ----------------
static void drawPanel(int x0, int y0, int x1, int y1, bool tick) {
  tft.fillRoundRect(x0, y0, x1 - x0, y1 - y0, 6, kPanel);
  tft.drawRoundRect(x0, y0, x1 - x0, y1 - y0, 6, kEdge);
  tft.drawFastHLine(x0 + 7, y0 + 1, x1 - x0 - 14, kPanelHi);
  if (tick) tft.drawFastHLine(x0 + 8, y0 + 1, 30, kAccent);
}

static void drawBackground() {
  // 纵向渐变 (23,20,18)->(12,10,10) + 点阵 (每 46px, 偏移 23)
  for (int y = 0; y < 240; y++) {
    uint8_t r = (uint8_t)(23 - (23 - 12) * y / 239);
    uint8_t g = (uint8_t)(20 - (20 - 10) * y / 239);
    uint8_t b = (uint8_t)(18 - (18 - 10) * y / 239);
    tft.drawFastHLine(0, y, 320, rgb565(r, g, b));
  }
  for (int gy = 23; gy < 240; gy += 46)
    for (int gx = 23; gx < 320; gx += 46) tft.drawPixel(gx, gy, kDotCol);
}

// 天气小图标 (逐时格用, 中心 cx, 基线 y)
static void drawWxIconSmall(int cx, int y, int cond) {
  switch (cond) {
    case 0:  // 晴: 小太阳
      tft.fillCircle(cx, y, 5, kSun);
      for (int a = 0; a < 360; a += 45) {
        float rad = a * 3.14159f / 180.0f;
        int x0 = cx + (int)(7 * cosf(rad)), y0 = y + (int)(7 * sinf(rad));
        int x1 = cx + (int)(10 * cosf(rad)), y1 = y + (int)(10 * sinf(rad));
        tft.drawLine(x0, y0, x1, y1, kSun);
      }
      break;
    case 1:  // 多云: 太阳 + 小云
      tft.fillCircle(cx - 4, y - 2, 4, kSun);
      tft.fillCircle(cx + 2, y + 2, 4, kCloud);
      tft.fillCircle(cx + 6, y + 2, 3, kCloud);
      break;
    case 2:  // 阴: 云
      tft.fillCircle(cx - 3, y, 4, kCloud);
      tft.fillCircle(cx + 3, y, 4, kCloud);
      tft.fillRect(cx - 7, y, 14, 3, kCloud);
      break;
    case 3:  // 雨: 云 + 雨滴
      tft.fillCircle(cx - 3, y - 2, 4, kCloud);
      tft.fillCircle(cx + 3, y - 2, 4, kCloud);
      tft.fillRect(cx - 7, y - 2, 14, 3, kCloud);
      tft.drawLine(cx - 4, y + 4, cx - 5, y + 8, kRainBlue);
      tft.drawLine(cx, y + 4, cx - 1, y + 8, kRainBlue);
      tft.drawLine(cx + 4, y + 4, cx + 3, y + 8, kRainBlue);
      break;
    case 4:  // 雷阵雨: 云 + 闪电
      tft.fillCircle(cx - 3, y - 2, 4, kCloud);
      tft.fillCircle(cx + 3, y - 2, 4, kCloud);
      tft.fillRect(cx - 7, y - 2, 14, 3, kCloud);
      tft.fillTriangle(cx + 2, y + 3, cx - 2, y + 8, cx + 1, y + 8, kSun);
      tft.fillTriangle(cx + 1, y + 8, cx - 2, y + 13, cx + 2, y + 8, kSun);
      break;
    case 5:  // 雪: 云 + 雪点
      tft.fillCircle(cx - 3, y - 2, 4, kCloud);
      tft.fillCircle(cx + 3, y - 2, 4, kCloud);
      tft.fillRect(cx - 7, y - 2, 14, 3, kCloud);
      tft.fillCircle(cx - 4, y + 6, 1, kText);
      tft.fillCircle(cx, y + 7, 1, kText);
      tft.fillCircle(cx + 4, y + 6, 1, kText);
      break;
    case 6:  // 雾: 三横线
    default:
      tft.drawFastHLine(cx - 7, y - 3, 14, kCloud);
      tft.drawFastHLine(cx - 5, y + 1, 10, kCloud);
      tft.drawFastHLine(cx - 7, y + 5, 14, kCloud);
      break;
  }
}

// 逐时图标放大版 (fix19: 半径约 1.4 倍, 4 时段一眼看清)
static void drawWxIconMed(int cx, int y, int cond) {
  switch (cond) {
    case 0:
      tft.fillCircle(cx, y, 6, kSun);
      for (int a = 0; a < 360; a += 45) {
        float rad = a * 3.14159f / 180.0f;
        tft.drawLine(cx + (int)(8 * cosf(rad)), y + (int)(8 * sinf(rad)),
                     cx + (int)(11 * cosf(rad)), y + (int)(11 * sinf(rad)), kSun);
      }
      break;
    case 1:
      tft.fillCircle(cx - 5, y - 3, 5, kSun);
      tft.fillCircle(cx + 2, y + 2, 6, kCloud);
      tft.fillCircle(cx + 8, y + 2, 4, kCloud);
      tft.fillRect(cx - 4, y + 2, 16, 5, kCloud);
      break;
    case 2:
      tft.fillCircle(cx - 4, y, 6, kCloud);
      tft.fillCircle(cx + 4, y, 6, kCloud);
      tft.fillRect(cx - 10, y, 20, 5, kCloud);
      break;
    case 3:
      tft.fillCircle(cx - 4, y - 3, 6, kCloud);
      tft.fillCircle(cx + 4, y - 3, 6, kCloud);
      tft.fillRect(cx - 10, y - 3, 20, 5, kCloud);
      tft.drawLine(cx - 5, y + 5, cx - 6, y + 10, kRainBlue);
      tft.drawLine(cx, y + 5, cx - 1, y + 10, kRainBlue);
      tft.drawLine(cx + 5, y + 5, cx + 4, y + 10, kRainBlue);
      break;
    default:
      drawWxIconSmall(cx, y, cond);
      break;
  }
}

// 天气卡大太阳 (中心 cx,cy, 半径 r)
static void drawSunBig(int cx, int cy, int r) {
  tft.fillCircle(cx, cy, r, kSun);
  for (int a = 0; a < 360; a += 45) {
    float rad = a * 3.14159f / 180.0f;
    int x0 = cx + (int)((r + 3) * cosf(rad)), y0 = cy + (int)((r + 3) * sinf(rad));
    int x1 = cx + (int)((r + 8) * cosf(rad)), y1 = cy + (int)((r + 8) * sinf(rad));
    tft.drawLine(x0, y0, x1, y1, kSun);
  }
}

// 天气卡大云 (中心 cx,cy, 半径 s)
static void drawCloudBig(int cx, int cy, int s) {
  tft.fillCircle(cx - s / 2, cy, s / 2, kCloud);
  tft.fillCircle(cx + s / 2, cy, s / 2, kCloud);
  tft.fillCircle(cx, cy - s / 3, (int)(s * 0.6), kCloud);
  tft.fillRect(cx - s, cy, 2 * s, s / 2, kCloud);
}

// ---------------- 顶栏 ----------------
static void drawTopBar(bool online) {
  tft.fillRect(0, 0, 320, kTopH, kBgTop);
  // 状态
  tft.fillCircle(kDotCx, kDotCy, kDotR, online ? kGreen : kGrayDot);
  drawCjkSpr(kStatusX, kStatusY, online ? "小智在线" : "小智离线",
             FONT_CJK_12, online ? kText : kMuted);
  // 日期 + 农历 (右, CJK9)
  char dateBuf[48] = "";
  if (g_vd.clkValid && g_vd.clkYear >= 1900 && g_vd.clkYear <= 2049) {
    char lunar[24] = "";
    lunarStr(g_vd.clkYear, g_vd.clkMon, g_vd.clkDay, lunar, sizeof lunar);
    snprintf(dateBuf, sizeof dateBuf, "%u月%u日 · %.21s", g_vd.clkMon, g_vd.clkDay, lunar);
  } else {
    snprintf(dateBuf, sizeof dateBuf, "--月--日");
  }
  int dw = cjkStrWidth(dateBuf, FONT_CJK_9);
  drawCjkSpr(kDateRight - dw, kDateY, dateBuf, FONT_CJK_9, kMuted);
  // 车速 + 转速 (居中于状态文字末尾与日期开头之间; 超宽时丢单位保数字)
  int gapL = kStatusX + cjkStrWidth(online ? "小智在线" : "小智离线", FONT_CJK_12);
  int gapR = kDateRight - dw;
  int gapC = (gapL + gapR) / 2;
  char spd[8], rpmS[8];
  // 2026-12-10 全页自检: 顶栏车速/转速取演示值 (只动顶栏, 其余留真实值)。
  float dRpm = 0, dSpeed = 0;
  bool demo = uiSelfTestDemo(&dRpm, &dSpeed, NULL, NULL, NULL, NULL, NULL, NULL,
                             NULL, NULL, NULL, NULL, NULL);
  bool hasSpd = demo || g_vd.linked;
  float showSpd = demo ? dSpeed : g_vd.speed;
  float showRpm = demo ? dRpm : g_vd.rpm;
  if (hasSpd) snprintf(spd, sizeof spd, "%.0f", showSpd);
  else snprintf(spd, sizeof spd, "--");
  if (hasSpd) snprintf(rpmS, sizeof rpmS, "%.0f", showRpm);
  else snprintf(rpmS, sizeof rpmS, "--");
  const char* u1 = " km/h";
  const char* u2 = " RPM";  // fix27 美化02: r/min -> RPM (转速口径统一)
  int w1 = cjkStrWidth(spd, FONT_CJK_12) + cjkStrWidth(u1, FONT_CJK_9);
  int wsep = cjkStrWidth(" · ", FONT_CJK_9);
  int w2 = cjkStrWidth(rpmS, FONT_CJK_12) + cjkStrWidth(u2, FONT_CJK_9);
  int tot = w1 + wsep + w2;
  if (tot > gapR - gapL - 4) {  // 超宽: 去掉单位
    u1 = ""; u2 = "";
    w1 = cjkStrWidth(spd, FONT_CJK_12);
    w2 = cjkStrWidth(rpmS, FONT_CJK_12);
    tot = w1 + wsep + w2;
  }
  int x = gapC - tot / 2;
  uint16_t spdC = hasSpd ? speedColor5(showSpd) : kMuted;
  uint16_t rpmC = hasSpd ? rpmColor(showRpm) : kMuted;
  drawCjkSpr(x, 8, spd, FONT_CJK_12, spdC);
  x += cjkStrWidth(spd, FONT_CJK_12);
  drawCjkSpr(x, 11, u1, FONT_CJK_9, kMuted);
  x += cjkStrWidth(u1, FONT_CJK_9);
  drawCjkSpr(x, 11, " · ", FONT_CJK_9, kFaint);
  x += wsep;
  drawCjkSpr(x, 8, rpmS, FONT_CJK_12, rpmC);
  x += cjkStrWidth(rpmS, FONT_CJK_12);
  drawCjkSpr(x, 11, u2, FONT_CJK_9, kMuted);
}

// ---------------- 左栏 ----------------
static void drawLeftText() {
  // 只擦文字区 (y 32..117), 不碰顶亮线/分隔线/猫
  tft.fillRect(kLeftX0 + 1, 32, kLeftX1 - kLeftX0 - 2, kLeftDivY - 32, kPanel);
  // 大时间 (GPS 时间, 无效显 --:--)
  char clk[8] = "--:--";
  if (g_vd.clkValid) snprintf(clk, sizeof clk, "%02u:%02u", g_vd.clkHour, g_vd.clkMin);
  drawCjkSpr(kTimeX, kTimeY, clk, FONT_CJK_24, kText);
  // 星期 + 车内温度 + 日落
  static const char* kWeekday[7] = {"星期日", "星期一", "星期二", "星期三",
                                    "星期四", "星期五", "星期六"};
  char week[16] = "星期--";  // fix22: 无时间占位同宽, 行位不跳
  if (g_vd.clkValid && g_vd.clkYear >= 1900 && g_vd.clkYear <= 2049) {
    int w = weekdayOf(g_vd.clkYear, g_vd.clkMon, g_vd.clkDay);
    snprintf(week, sizeof week, "%s", kWeekday[w >= 0 && w < 7 ? w : 0]);
  }
  drawCjkSpr(kWeekX, kWeekY, week, FONT_CJK_12, kMuted);
  char cabin[24] = "车内 --℃";
  if (g_vd.cabinValid) snprintf(cabin, sizeof cabin, "车内 %.1f℃", g_vd.cabinTemp);
  drawCjkSpr(kCabinX, kCabinY, cabin, FONT_CJK_12, kGold);
  char sunset[24] = "日落 --:--";
  if (g_vd.gpsFix && g_vd.clkValid && g_vd.clkYear >= 1900 && g_vd.clkYear <= 2049) {
    float sh = sunsetHour((float)g_vd.gpsLat, (float)g_vd.gpsLon, g_vd.clkYear,
                          g_vd.clkMon, g_vd.clkDay, 8.0f);
    if (sh > 0) {
      if (sh >= 24) sh = 23.99f;
      uint8_t hh = (uint8_t)sh, mm = (uint8_t)((sh - hh) * 60 + 0.5f);
      if (mm >= 60) { hh++; mm -= 60; }
      if (hh > 23) hh = 23;
      snprintf(sunset, sizeof sunset, "日落 %02u:%02u", hh, mm);
    }
  }
  drawCjkSpr(kSunsetX, kSunsetY, sunset, FONT_CJK_12, kFaint);
}

static void drawLeftPanel() {
  drawPanel(kLeftX0, kLeftY0, kLeftX1, kLeftY1, true);
  drawLeftText();
  tft.drawFastHLine(kTimeX, kLeftDivY, kLeftX1 - kTimeX - 6, kEdge);
}

static void drawCat(CatPose pose, bool online) {
  // 擦猫区 (左栏内, 分隔线以下)
  tft.fillRect(kLeftX0 + 1, kLeftDivY + 1, kLeftX1 - kLeftX0 - 2,
               kLeftY1 - kLeftDivY - 2, kPanel);
  const RleImg* img = catImg(pose);
  int x = kCatCx - img->w / 2;
  int y = kCatBottom - img->h;
  drawRle(x, y, img);
  if (!online && pose == CatPose::Sleep) {
    // 离线睡姿: 猫右上方两个 Z
    drawCjkSpr(x + img->w - 14, y - 11, "Z", FONT_CJK_12, kZzz);
    drawCjkSpr(x + img->w - 3, y - 17, "Z", FONT_CJK_9, kZzz);
  }
}

// ---------------- 天气卡 ----------------
static void drawWeatherCard(bool online) {
  // 整卡重画 (圆角填底 + 描边 + 顶亮线 + 橙 accent)
  tft.fillRoundRect(kWxX0, kWxY0, kWxX1 - kWxX0, kWxY1 - kWxY0, 6, kPanel);
  tft.drawRoundRect(kWxX0, kWxY0, kWxX1 - kWxX0, kWxY1 - kWxY0, 6, kEdge);
  tft.drawFastHLine(kWxX0 + 7, kWxY0 + 1, kWxX1 - kWxX0 - 14, kPanelHi);
  tft.drawFastHLine(kWxX0 + 8, kWxY0 + 1, 30, kAccent);
  bool cached = !online && s_weather.hasData;
  // 32 号报告第 4 项: 实时须新鲜——在线且 45 分钟内取到过
  // (netfetch 每 30 分钟取一次, 45 = 间隔 + 余量; millis 相减无符号算, 绕回安全)。
  // 在线但数据过期不算实时 (绝不把缓存当实时, 行显 "--"); 离线时仍按存货显
  // (下面 cached 分支标更新时间与已离线时长)。
  bool fresh = s_weather.hasData &&
               (s_weather.updatedMs == 0 ||
                (uint32_t)(millis() - s_weather.updatedMs) < 45UL * 60 * 1000);
  bool live = online && fresh;
  uint16_t tempCol = live ? kText : kMuted;  // 存货/无数据都转暗色, 不装实时
  // 天气图标 + 天气 + 城市
  if (s_weather.hasData) {
    int cond = s_weather.cond >= 0 && s_weather.cond < 7 ? s_weather.cond : 0;
    if (cond == 0) drawSunBig(kWxSunCx, kWxSunCy, kWxSunR);
    else if (cond == 1) { drawSunBig(kWxSunCx - 4, kWxSunCy - 4, 6); drawCloudBig(kWxSunCx + 4, kWxSunCy + 4, 9); }
    else if (cond == 2) drawCloudBig(kWxSunCx, kWxSunCy, 12);
    else if (cond == 3) {
      drawCloudBig(kWxSunCx, kWxSunCy - 3, 12);
      tft.drawLine(kWxSunCx - 5, kWxSunCy + 6, kWxSunCx - 6, kWxSunCy + 11, kRainBlue);
      tft.drawLine(kWxSunCx, kWxSunCy + 6, kWxSunCx - 1, kWxSunCy + 11, kRainBlue);
      tft.drawLine(kWxSunCx + 5, kWxSunCy + 6, kWxSunCx + 4, kWxSunCy + 11, kRainBlue);
    } else if (cond == 4) {
      drawCloudBig(kWxSunCx, kWxSunCy - 3, 12);
      tft.fillTriangle(kWxSunCx + 2, kWxSunCy + 5, kWxSunCx - 2, kWxSunCy + 10,
                       kWxSunCx + 1, kWxSunCy + 10, kSun);
      tft.fillTriangle(kWxSunCx + 1, kWxSunCy + 10, kWxSunCx - 2, kWxSunCy + 15,
                       kWxSunCx + 2, kWxSunCy + 10, kSun);
    } else if (cond == 5) {
      drawCloudBig(kWxSunCx, kWxSunCy - 3, 12);
      tft.fillCircle(kWxSunCx - 5, kWxSunCy + 8, 1, kText);
      tft.fillCircle(kWxSunCx, kWxSunCy + 9, 1, kText);
      tft.fillCircle(kWxSunCx + 5, kWxSunCy + 8, 1, kText);
    } else drawWxIconSmall(kWxSunCx, kWxSunCy, 6);
    // 50 号第二阶段 step 2：天气状况词改灰度 16px，同坐标 (kWxCondX,kWxCondY)；
    // drawWeatherCard 每 1 秒 tick 前已 fillRoundRect 整卡恢复背景再画，灰度不二次混合。
    drawCjkSprGray4(kWxCondX, kWxCondY, kCondText[cond], uiGray4Font16(), tempCol);
    // 47 号第一批 step 2 (GPT 04:23 有条件通过): 城市 9→12px (24px, y67..79, 距行1 y82 有 2 行间隙)。
    drawCjkSpr(kWxCityX, kWxCityY, s_weather.city, FONT_CJK_12, kMuted);
  } else {
    drawCjkSprGray4(kWxCondX, kWxCondY, "--", uiGray4Font16(), kMuted);
    drawCjkSpr(kWxCityX, kWxCityY, "--", FONT_CJK_12, kMuted);
  }
  // 大温度: 实时或存货才显数字; 在线但数据过期显 "--", 不拿旧数装实时。
  char tmp[8] = "--°";
  if (live || cached) snprintf(tmp, sizeof tmp, "%d°", s_weather.tempC);
  int tw = cjkStrWidth(tmp, FONT_CJK_24);
  drawCjkSpr(kWxTempCx - tw / 2, kWxTempY, tmp, FONT_CJK_24, tempCol);
  // 两行
  if (live) {
    char r1l[24], r1r[24], r2l[32], r2r[48];
    snprintf(r1l, sizeof r1l, "今日 %d~%d°", s_weather.todayLow, s_weather.todayHigh);
    snprintf(r1r, sizeof r1r, "明日 %s %d~%d°", kCondText[s_weather.tomorrowCond],
             s_weather.tomorrowLow, s_weather.tomorrowHigh);
    snprintf(r2l, sizeof r2l, "湿度%d%% %.7s风%d级", s_weather.humidity, s_weather.windDir,
             s_weather.windLevel);
    snprintf(r2r, sizeof r2r, "空气%.15s 紫外线%.15s", s_weather.air, s_weather.uv);
    drawCjkSpr(131, kWxRow1Y, r1l, FONT_CJK_9, kText);
    drawCjkSpr(303 - cjkStrWidth(r1r, FONT_CJK_9), kWxRow1Y, r1r, FONT_CJK_9, kText);
    drawCjkSpr(131, kWxRow2Y, r2l, FONT_CJK_9, kMuted);
    drawCjkSpr(303 - cjkStrWidth(r2r, FONT_CJK_9), kWxRow2Y, r2r, FONT_CJK_9, kMuted);
  } else if (cached) {
    // 存货: 明标更新时间与已离线时长, 不装实时
    char upd[8] = "--:--";
    uint32_t upMs = s_weather.updatedMs;
    if (upMs > 0) {
      // 存货更新时刻按 GPS 时间换算: 用离线时长反推 (millis 计时, 与 GPS 时钟同为北京时间基准)
      uint32_t agoMin = (millis() > upMs) ? (millis() - upMs) / 60000 : 0;
      int hh = g_vd.clkHour, mm = g_vd.clkMin;
      if (g_vd.clkValid) {
        int tot = hh * 60 + mm - (int)agoMin;
        if (tot < 0) tot += 24 * 60;
        uint8_t uh = (uint8_t)(tot / 60), um = (uint8_t)(tot % 60);
        snprintf(upd, sizeof upd, "%02u:%02u", uh, um);
      }
    }
    uint32_t offMin = (millis() > s_offlineSinceMs) ? (millis() - s_offlineSinceMs) / 60000 : 0;
    char r1[80];
    snprintf(r1, sizeof r1, "%s 更新的存货·已离线%u小时%u分", upd,
             (unsigned)(offMin / 60), (unsigned)(offMin % 60));
    drawCjkSpr(131, kWxRow1Y, r1, FONT_CJK_9, kMuted);
    drawCjkSpr(131, kWxRow2Y, "联网后自动刷新", FONT_CJK_9, kFaint);
  } else {
    drawCjkSpr(131, kWxRow1Y, "今日 --~--°", FONT_CJK_9, kMuted);
    drawCjkSpr(303 - cjkStrWidth("明日 --", FONT_CJK_9), kWxRow1Y, "明日 --", FONT_CJK_9, kMuted);
    drawCjkSpr(131, kWxRow2Y, "湿度 --% 风力 --级", FONT_CJK_9, kMuted);
    drawCjkSpr(303 - cjkStrWidth("空气 -- 紫外线 --", FONT_CJK_9), kWxRow2Y,
               "空气 -- 紫外线 --", FONT_CJK_9, kMuted);
  }
  // 分隔线
  tft.drawFastHLine(131, kWxDivY, 302 - 131, kEdge);
  // 底部: 在线逐时 4 格 / 离线本趟数据条 (实时真数据)
  if (live) {
    for (int i = 0; i < 4; i++) {
      int cx = 126 + kWxCellW * i + kWxCellW / 2;
      const WeatherHour& h = s_weather.hours[i];
      drawWxIconMed(cx, kWxIconY, h.cond);  // fix19 放大
      char lab[24];
      snprintf(lab, sizeof lab, "%s %d°", h.label, h.tempC);
      int lw = cjkStrWidth(lab, FONT_CJK_9);
      drawCjkSpr(cx - lw / 2, kWxHourY, lab, FONT_CJK_9, kText);
    }
  } else if (!online) {
    // 离线: 本趟数据条
    static const char* kTripLab[4] = {"本趟时长", "本趟里程", "平均车速", "最高水温"};
    char vals[4][16];
    if (g_vd.tripSec < 3600) snprintf(vals[0], sizeof vals[0], "%u 分钟", (unsigned)(g_vd.tripSec / 60));
    else snprintf(vals[0], sizeof vals[0], "%u:%02u", (unsigned)(g_vd.tripSec / 3600),
                  (unsigned)((g_vd.tripSec / 60) % 60));
    snprintf(vals[1], sizeof vals[1], "%.1f km", g_vd.tripKm);
    float avgSpd = (g_vd.tripSec > 0) ? g_vd.tripKm / (g_vd.tripSec / 3600.0f) : 0;
    snprintf(vals[2], sizeof vals[2], "%.0f", avgSpd);
    if (g_vd.tripMaxCoolant > -40) snprintf(vals[3], sizeof vals[3], "%.0f℃", g_vd.tripMaxCoolant);
    else snprintf(vals[3], sizeof vals[3], "--");
    for (int i = 0; i < 4; i++) {
      int cx = 126 + kWxCellW * i + kWxCellW / 2;
      int lw = cjkStrWidth(kTripLab[i], FONT_CJK_9);
      drawCjkSpr(cx - lw / 2, kWxTripLabY, kTripLab[i], FONT_CJK_9, kFaint);
      int vw = cjkStrWidth(vals[i], FONT_CJK_12);
      drawCjkSpr(cx - vw / 2, kWxTripValY, vals[i], FONT_CJK_12, kMuted);
    }
  } else {
    // 在线但无数据: 逐时显 --
    for (int i = 0; i < 4; i++) {
      int cx = 126 + kWxCellW * i + kWxCellW / 2;
      const char* lab = (i == 0) ? "现在" : (i == 1) ? "18时" : (i == 2) ? "19时" : "20时";
      char tmp2[16];
      snprintf(tmp2, sizeof tmp2, "%s --°", lab);
      int lw = cjkStrWidth(tmp2, FONT_CJK_9);
      drawCjkSpr(cx - lw / 2, kWxHourY, tmp2, FONT_CJK_9, kMuted);
    }
  }
}

// ---------------- 车辆卡 ----------------
static void drawVehicleCard() {
  tft.fillRoundRect(kVehX0, kCardY0, kVehX1 - kVehX0, kCardY1 - kCardY0, 6, kPanel);
  tft.drawRoundRect(kVehX0, kCardY0, kVehX1 - kVehX0, kCardY1 - kCardY0, 6, kEdge);
  tft.drawFastHLine(kVehX0 + 7, kCardY0 + 1, kVehX1 - kVehX0 - 14, kPanelHi);
  // 47 号第一批 step 2: 卡题 车辆 9→12px (24px, y150..162, 距行0 y166 有 3 行间隙)。
  drawCjkSpr(kVehX0 + 8, kCardTitleY, "车辆", FONT_CJK_12, kGold);
  int tx = kVehX0 + 14;  // fix19 三卡内边距统一: 题+8 正文+14
  char buf[24];
  // 电瓶
  if (g_vd.linked) snprintf(buf, sizeof buf, "电瓶 %.1fV", g_vd.voltage);
  else snprintf(buf, sizeof buf, "电瓶 --V");
  tft.fillCircle(tx - 4, kCardRowY[0] + 4, 2, g_vd.linked ? kGreen : kGrayDot);
  drawCjkSpr(tx, kCardRowY[0], buf, FONT_CJK_9, kMuted);
  // 水温
  if (g_vd.linked) snprintf(buf, sizeof buf, "水温 %.0f℃", g_vd.coolant);
  else snprintf(buf, sizeof buf, "水温 --℃");
  drawCjkSpr(tx, kCardRowY[1], buf, FONT_CJK_9, kMuted);
  // 平均油耗
  // fix22: 油耗为 MAF 估算, 标签标「估」与加油账本对账口径一致
  if (g_vd.linked && g_vd.tripKm > 0.1f) snprintf(buf, sizeof buf, "平均油耗估 %.1f", g_vd.avgFuel);
  else snprintf(buf, sizeof buf, "平均油耗估 --");
  drawCjkSpr(tx, kCardRowY[2], buf, FONT_CJK_9, kMuted);
  // fix22 存码措辞: 未读到 ≠ 无码; 灯未亮显「存码N个·灯未亮」琥珀不吓人,
  // 灯亮才红显「故障灯亮·N个」。卡宽 92px, 9px 字约 8 字上限。
  // fix30: 60s 新鲜度门 (同 GT7/vbpages): 旧码不显, 显 --。
  if (!g_vd.dtcReadOk || g_vd.dtcIncomplete ||
      (uint32_t)(millis() - g_vd.dtcReadMs) >= 60000) {
    snprintf(buf, sizeof buf, "存码 --");
    tft.fillCircle(tx - 4, kCardRowY[3] + 4, 2, kGrayDot);
    drawCjkSpr(tx, kCardRowY[3], buf, FONT_CJK_9, kMuted);
  } else if (g_vd.dtcCount > 0 && obdMilOn()) {
    snprintf(buf, sizeof buf, "故障灯亮·%u个", g_vd.dtcCount);
    tft.fillCircle(tx - 4, kCardRowY[3] + 4, 2, kRed);
    drawCjkSpr(tx, kCardRowY[3], buf, FONT_CJK_9, kRed);
  } else if (g_vd.dtcCount > 0) {
    snprintf(buf, sizeof buf, "存码%u个·灯未亮", g_vd.dtcCount);
    tft.fillCircle(tx - 4, kCardRowY[3] + 4, 2, kSun);
    drawCjkSpr(tx, kCardRowY[3], buf, FONT_CJK_9, kMuted);
  } else {
    snprintf(buf, sizeof buf, "无存码");
    tft.fillCircle(tx - 4, kCardRowY[3] + 4, 2, kGreen);
    drawCjkSpr(tx, kCardRowY[3], buf, FONT_CJK_9, kMuted);
  }
}

// ---------------- 家里卡 ----------------
static void drawHomeCard(bool online) {
  tft.fillRoundRect(kHomeX0, kCardY0, kHomeX1 - kHomeX0, kCardY1 - kCardY0, 6, kPanel);
  tft.drawRoundRect(kHomeX0, kCardY0, kHomeX1 - kHomeX0, kCardY1 - kCardY0, 6, kEdge);
  tft.drawFastHLine(kHomeX0 + 7, kCardY0 + 1, kHomeX1 - kHomeX0 - 14, kPanelHi);
  // 47 号第一批 step 2: 卡题 家里 9→12px (同车辆)。
  drawCjkSpr(kHomeX0 + 8, kCardTitleY, "家里", FONT_CJK_12, kGold);
  int tx = kHomeX0 + 14;
  (void)online;  // fix21: 是否显示只看快照本身, 不看当前在线态
  if (!s_home.online) {
    // fix21: 从未取到过才显 -- (不空白); 取到过则失败/离线保留上次值
    // 继续显示 (netfetch 失败不覆盖快照), 联网恢复后自动刷新。
    // 布局/字号/颜色与有数据时同行同位, 只换文案。
    drawCjkSpr(tx, kCardRowY[0], "灯 --", FONT_CJK_9, kNoData);
    drawCjkSpr(tx, kCardRowY[1], "客厅 --℃", FONT_CJK_9, kNoData);
    drawCjkSpr(tx, kCardRowY[2], "服务器 --", FONT_CJK_9, kNoData);
    drawCjkSpr(tx, kCardRowY[3], "服务 --", FONT_CJK_9, kNoData);
    return;
  }
  char buf[32];
  snprintf(buf, sizeof buf, "灯 开%u个·关%u个", s_home.lightsOn, s_home.lightsOff);
  tft.fillCircle(tx - 4, kCardRowY[0] + 4, 2, s_home.lightsOn > 0 ? kSun : kGrayDot);
  drawCjkSpr(tx, kCardRowY[0], buf, FONT_CJK_9, kMuted);
  if (s_home.hasLivingTemp) snprintf(buf, sizeof buf, "客厅 %.1f℃", s_home.livingTempC);
  else snprintf(buf, sizeof buf, "客厅 --℃");
  drawCjkSpr(tx, kCardRowY[1], buf, FONT_CJK_9,
             s_home.hasLivingTemp ? kMuted : kNoData);  // fix27 美化03
  if (s_home.hasServer) {
    snprintf(buf, sizeof buf, "服务器 %s", s_home.serverOk ? "正常" : "异常");
    tft.fillCircle(tx - 4, kCardRowY[2] + 4, 2, s_home.serverOk ? kGreen : kRed);
  } else {
    snprintf(buf, sizeof buf, "服务器 --");
    tft.fillCircle(tx - 4, kCardRowY[2] + 4, 2, kGrayDot);
  }
  // fix27 美化06: 服务器正常文字绿 (与绿点同色), 异常红, 无数据灰。
  drawCjkSpr(tx, kCardRowY[2], buf, FONT_CJK_9,
             s_home.hasServer ? (s_home.serverOk ? kGreen : kRed) : kNoData);
  if (s_home.hasHub) snprintf(buf, sizeof buf, "服务 %u 项全绿", s_home.hubOk);
  else snprintf(buf, sizeof buf, "服务 --");
  // fix27 美化06/03: 服务全绿文字绿, 无数据灰。
  drawCjkSpr(tx, kCardRowY[3], buf, FONT_CJK_9,
             s_home.hasHub ? kGreen : kNoData);
}

// ---------------- fix23 唤醒反馈覆盖层 (不改布局, 底部状态带) ----------------
// 聆听: 绿带+麦克风+声波条动画+「我在听」; 思考: 琥珀带+转圈+
// 「思考中」; 没听清: 红带+「没听清，请再说一遍」(2.5 秒桥侧自动撤,
// 撤后 s_invalidate 全量重画恢复原页)。
static WakeFeedback s_lastFeedback = WakeFeedback::None;
static void drawWakeFeedback(WakeFeedback f, uint32_t sinceMs) {
  if (f == WakeFeedback::None) return;
  const int x0 = 40, y0 = 192, w = 240, h = 42;
  uint16_t col = f == WakeFeedback::Listening ? kGreen
                 : f == WakeFeedback::Thinking ? kAccent : kRed;
  tft.fillRoundRect(x0, y0, w, h, 10, 0x1082);
  tft.drawRoundRect(x0, y0, w, h, 10, col);
  tft.drawRoundRect(x0 + 1, y0 + 1, w - 2, h - 2, 9, col);
  uint32_t now = millis();
  // 麦克风图标 (圆头+弧+杆)
  int mx = x0 + 26, my = y0 + 21;
  tft.fillRoundRect(mx - 5, my - 12, 10, 16, 5, col);
  tft.drawCircle(mx, my - 2, 10, col);
  tft.drawFastVLine(mx, my + 8, 6, col);
  tft.drawFastHLine(mx - 7, my + 14, 14, col);
  const char* txt = f == WakeFeedback::Listening ? "我在听"
                    : f == WakeFeedback::Thinking ? "思考中" : "没听清";
  drawCjkSpr(x0 + 48, y0 + 9, txt, FONT_CJK_24, kText);
  if (f == WakeFeedback::Listening) {
    // 声波条: 5 条高度随时间起伏
    for (int i = 0; i < 5; i++) {
      int bh = 6 + (int)(10 * (0.5f + 0.5f * sinf(now / 140.0f + i * 1.1f)));
      int bx = x0 + 140 + i * 14;
      tft.fillRoundRect(bx, my - bh / 2, 7, bh, 3, col);
    }
  } else if (f == WakeFeedback::Thinking) {
    // 转圈: 8 点轮流亮
    int cx = x0 + 165, cy = my;
    int head = (now / 120) % 8;
    for (int i = 0; i < 8; i++) {
      float a = i * 3.14159f / 4;
      int px = cx + (int)(13 * cosf(a)), py = cy + (int)(13 * sinf(a));
      tft.fillCircle(px, py, i == head ? 4 : 2, i == head ? col : kFaint);
    }
  } else {
    drawCjkSpr(x0 + 140, y0 + 14, "请再说一遍", FONT_CJK_16, kMuted);
  }
  (void)sinceMs;
}

// ---------------- 主入口 ----------------
void drawXiaozhiPage() {
  GaugeBridge& bridge = GaugeBridge::GetInstance();
  bool online = bridge.IsOnline();
  GaugeChatState chat = bridge.GetChatState();
  bool fault = g_vd.dtcReadOk && !g_vd.dtcIncomplete && g_vd.dtcCount > 0 && obdMilOn() &&
               (uint32_t)(millis() - g_vd.dtcReadMs) < 60000;  // fix22 存码灯未亮不进故障态; fix30 旧码不进故障态
  int hour = g_vd.clkValid ? g_vd.clkHour : 12;
  int cond = s_weather.hasData ? s_weather.cond : -1;
  CatPose pose = selectCatPose(online, chat, g_vd.cabinValid, g_vd.cabinTemp,
                               g_vd.tripSec, g_vd.engineOn, hour, cond, millis());
  bool wxLive = online && s_weather.hasData &&
                (s_weather.updatedMs == 0 ||
                 (uint32_t)(millis() - s_weather.updatedMs) < 45UL * 60 * 1000);
  bool wxHas = s_weather.hasData;

  // 离线计时: 在线->离线跳变时记起点 (只用于存货「已离线 X」)
  if (!online && s_lastOnline) s_offlineSinceMs = millis();
  if (online) s_offlineSinceMs = millis();

  // GPS 时钟 (顶栏刷新检测)
  char clk[8] = "";
  if (g_vd.clkValid) snprintf(clk, sizeof clk, "%02u:%02u", g_vd.clkHour, g_vd.clkMin);

  bool full = s_invalidate;
  bool stateChanged = (online != s_lastOnline) || (pose != s_lastPose) ||
                      (fault != s_lastFault) || (wxLive != s_lastWxLive) ||
                      (wxHas != s_lastWxHas);
  bool clockChanged = (strcmp(clk, s_lastClock) != 0);
  uint32_t secNow = millis() / 1000;
  bool tick = (secNow != s_lastSecTick);

  if (full) {
    drawBackground();
    drawTopBar(online);
    drawLeftPanel();
    drawCat(pose, online);
    drawWeatherCard(online);
    drawVehicleCard();
    drawHomeCard(online);
    s_invalidate = false;
    s_lastSecTick = secNow;
  } else {
    if (stateChanged) {
      // 姿势/在线/故障/天气态变化: 全量重画 (猫图与卡片联动)
      drawBackground();
      drawTopBar(online);
      drawLeftPanel();
      drawCat(pose, online);
      drawWeatherCard(online);
      drawVehicleCard();
      drawHomeCard(online);
      s_lastSecTick = secNow;
    } else if (tick || clockChanged) {
      // 1 秒刷新: 只重画动态文字区 (猫不动)
      drawTopBar(online);
      drawLeftText();
      drawWeatherCard(online);
      drawVehicleCard();
      drawHomeCard(online);
      s_lastSecTick = secNow;
    }
  }

  // fix23 唤醒反馈覆盖层: 每帧画 (动画); 状态变化/消失时全量重画
  // 恢复被覆盖的卡片区 (消失那帧 invalidate, 下一帧整页恢复)。
  {
    uint32_t fbSince = 0;
    WakeFeedback fb = bridge.GetWakeFeedback(&fbSince);
    if (fb != s_lastFeedback) {
      if (fb == WakeFeedback::None) s_invalidate = true;
      s_lastFeedback = fb;
    }
    drawWakeFeedback(fb, fbSince);
  }

  s_lastOnline = online;
  s_lastPose = pose;
  s_lastFault = fault;
  s_lastWxLive = wxLive;
  s_lastWxHas = wxHas;
  snprintf(s_lastClock, sizeof s_lastClock, "%s", clk);
}

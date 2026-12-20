// Copyright (c) 2026 抖音搜索啊赛 (Douyin search Asai) / rossi9380 - Qashqai OBD Gauge (see NOTICE / LICENSE)
// ============================================================
// V-B 四页实现 (见 vbpages.h 头注释: 视觉依据 / 不闪原则 / 数据铁律)。
// 只读 g_vd / g_bc / g_persist 与 obdPid* 访问器; 不改任何全局量,
// 不发 CAN/UDS 请求, 不改原有页面数据逻辑。
// ============================================================
#include "vbpages.h"

#include <cmath>
#include <cstdio>
#include <cstring>

#include "canbus.h"
#include "obd.h"
#include "sensors.h"  // fix25: g_track 轨迹点
#include "pagedraw.h"
#include "hud_faces.h"  // fix9 转速页头像四表情 (fix10 HUD 页已删, 素材保留)
#include "ui.h"

// 2026-12-10 全页自检: 自检演示值只读出口 (定义在 ui.cpp; 原型不进 ui.h,
// 与 gt7themes.cpp 同款文件内前向声明)。只读 s_demo, 绝不写; 非自检返回 false。
bool uiSelfTestDemo(float* rpm, float* speed, float* coolant, float* voltage,
                    float* load, float* throttle, float* tripKm, float* avgFuel,
                    float* runtimeS, float* mapKpa, float* intakeTemp,
                    float* oilTemp, float* cvtTemp);

// ---------------- V-B 专有色 (RGB888 -> RGB565, 与脚本色值一致) ----------------
#define VB_RGB(r, g, b) (uint16_t)(((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3))
static const uint16_t VB_GOLD_BAND = VB_RGB(245, 185, 0);   // 刻度带 0-7 金
static const uint16_t VB_RED       = VB_RGB(235, 20, 30);   // 刻度带 7-8 红
static const uint16_t VB_AMBER     = VB_RGB(255, 166, 0);   // 弧带填充琥珀 (与 C_AMBER 同色)
static const uint16_t VB_GOLD_RING = VB_RGB(255, 205, 80);   // 档位金环
static const uint16_t VB_BROWN     = VB_RGB(58, 36, 21);    // 内盘下半棕
static const uint16_t VB_BROWN2    = VB_RGB(46, 29, 15);    // 底部棕带
static const uint16_t VB_DARK_BRWN = VB_RGB(40, 18, 5);     // 档位深棕内盘
static const uint16_t VB_BRWN_SOFT = VB_RGB(110, 90, 70);   // 档位柔和棕描边
static const uint16_t VB_CARD      = VB_RGB(13, 26, 38);    // 健康卡片底
static const uint16_t VB_FOOTBG    = VB_RGB(22, 25, 30);    // 底栏底
static const uint16_t VB_CYAN      = VB_RGB(0, 200, 235);   // 青 (水温/定位针)
static const uint16_t VB_GREEN     = VB_RGB(0, 225, 60);    // 绿
static const uint16_t VB_YELLOW    = VB_RGB(255, 225, 0);   // 黄 (RPM/km/h/°C)
static const uint16_t VB_EDGE      = VB_RGB(120, 130, 140); // 内盘描边
static const uint16_t VB_GREY_LINE = VB_RGB(120, 120, 120); // 棕带上下灰线
static const uint16_t VB_DIV       = VB_RGB(90, 100, 110);  // 分隔线/底栏线
static const uint16_t VB_CARD_EDGE = VB_RGB(70, 85, 95);    // 卡片描边
static const uint16_t VB_ROW_LINE  = VB_RGB(70, 78, 86);    // GPS 行分隔线
static const uint16_t VB_FOOT_L2   = VB_RGB(60, 68, 76);    // 底栏第二线
static const uint16_t VB_SEG_DARK  = VB_RGB(40, 40, 40);    // 水温条未亮段
static const uint16_t VB_BAND_FILL = VB_RGB(8, 8, 8);       // 弧形带底 (近黑)
static const uint16_t VB_BAND_EDGE = VB_RGB(120, 140, 155); // 弧形带钢蓝边线
static const uint16_t VB_WAVE      = VB_RGB(170, 170, 170); // 圆形页波浪分隔线

// pdVal 槽位 (140-199, 与 GT7 已用 0-130 错开; 切页时 pdValReset 清零)。
enum VbSlot : uint8_t {
  VB_S_FOOT_VOLT = 140, VB_S_FOOT_FUEL, VB_S_FOOT_AVG, VB_S_TIME,
  VB_S_ARC_SPD, VB_S_ARC_GEAR, VB_S_ARC_COOL, VB_S_ARC_PEDAL,  // VB_S_ARC_GEAR 原 VB_S_ARC_O2B2 (fix4 档位格, 槽位号不变)
  // fix4 2026-12-11: Round 页整页删除, VB_S_RND_* 槽位一并删除 (不留死代码);
  // 槽位只是 pdVal 运行时缓存键、切页即清零, 不进 NVS, 后续槽位重编号安全。
  VB_S_H_WATER, VB_S_H_INTAKE, VB_S_H_MAF, VB_S_H_GEAR, VB_S_H_PEDAL,  // VB_S_H_GEAR 原 VB_S_H_O2B1, VB_S_H_PEDAL 原 VB_S_H_LAMBDA (fix4, 槽位号不变)
  VB_S_H_VOLT,
  VB_S_G_SPD, VB_S_G_ALT, VB_S_G_SATS,
  VB_S_ARC2_SPD, VB_S_ARC2_RPM, VB_S_ARC2_COOL, VB_S_ARC2_PEDAL,  // 弧形新页 (2026-12-11, 追加在末尾)
  VB_S_ARC2_TIME, VB_S_ARC2_CABIN,  // 弧形新页顶部: GPS 时间 / 车内温度
  VB_S_TACH_RPM, VB_S_TACH_COOL, VB_S_TACH_PEDAL, VB_S_TACH_GEAR,
  VB_S_ARC2_GEAR,  // fix14 Arc 新页中间档位 (追加末尾, 不重编号既有槽位)
  VB_S_G_SNR,      // fix15 GPS 页最强 SNR (追加末尾)
};

// ---------------- 通用小件 ----------------
// 顶角时间: GPS 时间 (与其他页同规则), 无时间显示 "--:--"。
static void vbTimeStr(char* buf, size_t n) {
  if (g_vd.clkValid) snprintf(buf, n, "%02u:%02u", g_vd.clkHour, g_vd.clkMin);  // fix21b 统一时钟
  else snprintf(buf, n, "--:--");
}

// 2026-12-10 全页自检: 演示值按 PID 映射 (只读出口 uiSelfTestDemo 的薄封装)。
// 有演示源的 PID 返回 true 并写出演示值; 无演示源 (油量/进气温度/MAF/轨压等)
// 返回 false, 调用方回落到正常门控 (自检时无 ECU 数据, 显示 "--")。
static bool vbDemoPidValue(PidIdx idx, float* out) {
  if (!g_selfTest || !out) return false;
  float rpm, speed, coolant, voltage, load, throttle, mapKpa;
  if (!uiSelfTestDemo(&rpm, &speed, &coolant, &voltage, &load, &throttle, NULL,
                      NULL, NULL, &mapKpa, NULL, NULL, NULL))
    return false;
  switch (idx) {
    case P_RPM: *out = rpm; return true;
    case P_SPEED: *out = speed; return true;
    case P_COOLANT: *out = coolant; return true;
    case P_VOLT: *out = voltage; return true;
    case P_MAP: *out = mapKpa; return true;
    case P_LOAD: *out = load; return true;
    case P_THROTTLE: *out = throttle; return true;
    default: return false;
  }
}

// PID 值串: 有效才格式化, 否则 "--"。fmt 按字段取 ("%.0f" / "%.1f")。
// 2026-12-10 全页自检: 自检时有演示源的 PID 直接取演示值 (不受 OBD 门控);
// 无演示源的 PID 回落原门控 (自检时无 ECU 数据, 显示 "--")。
static void vbPidStr(PidIdx idx, const char* fmt, char* buf, size_t n) {
  float dv;
  if (vbDemoPidValue(idx, &dv)) { snprintf(buf, n, fmt, (double)dv); return; }
  if (obdPidValid(idx)) snprintf(buf, n, fmt, (double)obdPidValue(idx));
  else snprintf(buf, n, "--");
}

// 车速大数字变色 (fix13 用户令: Arc / Arc 新页 / 转速页同一套分档):
// 显示值 (%.0f 取整后) 0-50 白 / 51-80 绿 / 81-110 橙 / 111+ 红;
// 无数据 "--" 灰 C_DIM。按取整后整数分档, 颜色与屏幕上数字严格对应
// (如 50.6 显 "51" 即绿, 不出现显 51 却白)。自检演示车速同走此分档。
// 只换颜色, 字体/大小/位置/布局不动; km/h 单位保持原色。
static uint16_t vbSpeedColor() {
  float v;
  if (!vbDemoPidValue(P_SPEED, &v)) {
    if (!obdPidValid(P_SPEED)) return C_DIM;
    v = obdPidValue(P_SPEED);
  }
  int s = (int)(v + 0.5f);
  if (s <= 50) return TFT_WHITE;
  if (s <= 80) return VB_RGB(60, 230, 90);
  if (s <= 110) return VB_RGB(255, 150, 30);
  return VB_RGB(255, 60, 50);
}

// 挡位: 未验证, 恒 "--"。UDS 22 2C04 gearRatio 未验证; CAN 0x41F
// DBC 未标定, 均不可信 (效果图里的 "5" 只是示意)。
// 2026-12-11 页数据: Arc/Round 档位格已换其他数据, 暂无调用方; 保留本函数
// (0x41F 验证后接线时用), [[maybe_unused]] 免 -Wunused-function 警告。
[[maybe_unused]] static void vbGearStr(char* buf, size_t n) { snprintf(buf, n, "--"); }

// 平均油耗有效门控 (与 GT7/King/Moto 同口径: tripKm>0.1 且 avgFuel>0.1)。
static bool vbAvgFuelValid() {
  return g_vd.tripKm > 0.1f && g_vd.avgFuel > 0.1f;
}


// ---------------- fix20 外部改版 (page07 GPS 等; page04 Arc新页 fix20b 已回退 fix19b,
// 简表 page10 在 ui.cpp 同口径): 外部包布局说明坐标/RGB 原值, 字号映射现有档
// (12/13/14px 标签->CJK_12, 15/16/17px->灰度16/CJK_16/PF_2, 20/22/28px->PF_4,
// 38/44/54px->PF_6, 标题14px->灰度16)。静态只在 force 画, 动态 pdVal/手动
// 缓存, 手动缓存一律在对应 Static 里失效 (fix12 档位消失教训)。 ----------------
static const uint16_t EXT_BG    = VB_RGB(5, 8, 12);      // #05080C
static const uint16_t EXT_CARD  = VB_RGB(16, 24, 33);    // #101821
static const uint16_t EXT_LABEL = VB_RGB(143, 163, 184); // #8FA3B8
static const uint16_t EXT_DIM   = VB_RGB(107, 119, 133); // #6B7785
static const uint16_t EXT_LINE  = VB_RGB(36, 50, 64);    // #243240
static const uint16_t EXT_GREEN = VB_RGB(53, 224, 122);  // #35E07A
static const uint16_t EXT_AMBER = VB_RGB(255, 176, 32);  // #FFB020
static const uint16_t EXT_RED   = VB_RGB(255, 64, 64);   // #FF4040
static const uint16_t EXT_CYAN  = VB_RGB(53, 195, 255);  // #35C3FF
static const uint16_t EXT_ORANGE = VB_RGB(255, 140, 26); // #FF8C1A

// CJK_12 标签: cx 为中心 x, y 为顶边。
static void extLabelC(int cx, int y, const char* txt, uint16_t color) {
  drawCjkSpr(cx - cjkStrWidth(txt, FONT_CJK_12) / 2, y, txt, FONT_CJK_12, color);
}
// 顶栏: 青色竖条 + 灰度16 标题 + 分隔线 y23 (健康/GPS; 时间动态右上)。
static void extTitleBar(const char* title) {
  TFT_eSPI& tft = uiTft();
  tft.fillRect(0, 0, 320, 240, EXT_BG);
  tft.fillRect(6, 5, 3, 14, EXT_CYAN);
  drawCjkSprGray4(14, 4, title, uiGray4Font16(), TFT_WHITE);
  tft.drawLine(0, 23, 319, 23, EXT_LINE);
}
// 底栏一格静态标签 (CJK_12 居中, 顶边 y210) + 动态值手动缓存 (CJK_16 居中)。
struct ExtFootCache { char txt[20] = ""; uint16_t col = 0; bool init = false; };
static void extFootVal(ExtFootCache& c, int cx, const char* txt, uint16_t col) {
  if (c.init && strcmp(txt, c.txt) == 0 && col == c.col) return;
  uiTft().fillRect(cx - 39, 222, 78, 18, EXT_BG);
  pdText(cx, 231, txt, col, PF_2, MC_DATUM);  // 底栏值全 ASCII, PF_2 16px
  strncpy(c.txt, txt, sizeof c.txt - 1);
  c.txt[sizeof c.txt - 1] = 0;
  c.col = col;
  c.init = true;
}
// 本趟里程/时间/平均油耗串 (Arc新页/GPS 底栏共用; 无行程数据显 "--")。
static void extTripKmStr(char* buf, size_t n, bool* ok) {
  float km = g_vd.tripKm;
  bool good = g_vd.linked || km > 0.05f;
  if (g_selfTest) {
    float dKm = 0;
    if (uiSelfTestDemo(NULL, NULL, NULL, NULL, NULL, NULL, &dKm, NULL, NULL,
                       NULL, NULL, NULL, NULL)) { km = dKm; good = true; }
  }
  if (good) snprintf(buf, n, "%.1fkm", (double)km);
  else snprintf(buf, n, "--");
  if (ok) *ok = good;
}
static void extTripTimeStr(char* buf, size_t n, bool* ok) {
  uint32_t sec = g_vd.tripSec;
  bool good = g_vd.linked || sec > 0;
  if (g_selfTest) {
    float rtS = 0;
    if (uiSelfTestDemo(NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, &rtS,
                       NULL, NULL, NULL, NULL)) { sec = (uint32_t)rtS; good = true; }
  }
  if (good && sec >= 3600)
    snprintf(buf, n, "%u:%02u", (unsigned)(sec / 3600),
             (unsigned)((sec / 60) % 60));
  else if (good)
    snprintf(buf, n, "%02u:%02u", (unsigned)(sec / 60), (unsigned)(sec % 60));
  else snprintf(buf, n, "--");
  if (ok) *ok = good;
}
static void extAvgFuelStr(char* buf, size_t n, bool* ok) {
  float avgV = g_vd.avgFuel;
  bool good = vbAvgFuelValid();
  if (g_selfTest) {
    float dKm = 0, dAvg = 0;
    if (uiSelfTestDemo(NULL, NULL, NULL, NULL, NULL, NULL, &dKm, &dAvg, NULL,
                       NULL, NULL, NULL, NULL)) {
      avgV = dAvg;
      good = dKm > 0.1f && dAvg > 0.1f;
    }
  }
  // fix27 美化02: 只回数值串, 单位 "L/100km" 由 vbFooterDynamic 以
  // CJK_9 小字混排 (同 Arc 新页口径), 整组居中; 无数据 "--" 不带单位。
  if (good) snprintf(buf, n, "%.1f", (double)avgV);
  else snprintf(buf, n, "--");
  if (ok) *ok = good;
}

// 五页共用底栏 (分隔线 y=201、栏底、电压/运行/油耗三段)。
// 静态标签只在 force 时画; 三个值每 tick 走 pdVal。
// 49 号：三标签由 1-bit FONT_CJK_16 改 16px 4-bit 灰度（同几何替换：
// advance 已验与 1-bit 16px 一致，坐标/字号/颜色不动；字库经 uiGray4Font16()
// 取唯一实例，不直接 include 字库头以免每 TU 拷一份 32KB）。
// 2026-12-11 页数据: 中段按页换数据 (Arc=燃油流速, Round=长期修正,
// 健康/GPS=油量, 弧形新页=运行时间)。电压/油耗两段不动; 标签/值框坐标、字体、颜色不动。
// fix15: Arc 中段流速死格换运行时间 (标签 "运行"); fix16: 健康中段油量死格
// (0x2F ECU 不回, 恒 "--") 换运行时间 (标签 "运行时间", 几何同 GPS)。
// 中段值框 36->72px (燃油流速 "12.3L/h" 约 52px, 旧框擦不净会留残影;
// 72px 仍不碰 "油耗" 标签 x=248, 各页共用)。
// 弧形新页中段: 标签 "运行时间" (四字均在灰度字库内) x=120, 值框
// (188,210,48,20) "15:38" 约 40px; 左值框止 x=116、右标签 x=248, 均不碰。
// 共用底栏: Arc 原页/健康页保持 fix19b 原样 (冻结, 逐字节不变);
// GPS 走 fix20 外部版底栏 (分隔线 y206 + CJK_12 标签上 + CJK_16 值下),
// 字段本趟里程/本趟时间/平均油耗 (外部版电压/运行时间/发动机负荷与
// GPS 无关属凑数, 按评审换真实行程字段)。
static ExtFootCache s_gpsFootCache[3];
static void vbFooterStatic(uint8_t page) {
  TFT_eSPI& tft = uiTft();
  if (page == PAGE_VB_GPS) {
    tft.drawLine(0, 206, 319, 206, EXT_LINE);
    const char* labels[3] = {"本趟里程", "本趟时间", "平均油耗"};
    const int cx[3] = {53, 160, 266};
    for (int i = 0; i < 3; i++) {
      extLabelC(cx[i], 210, labels[i], EXT_LABEL);
      s_gpsFootCache[i].init = false;  // 静态重画后强制动态重画 (fix12 教训)
    }
    return;
  }
  if (page == PAGE_VB_HEALTH) {
    // fix19: 健康底栏不再与格内重复 (原电压/运行时间/油耗), 换三项活数据
    // 点火提前/短期修正/长期修正; 标签上 (CJK_12 y204) 数值下 (PF_2 y219),
    // 三栏竖分隔, 与 Arc 新页底栏同口径。
    tft.drawLine(0, 201, 320, 201, VB_DIV);
    tft.fillRect(0, 202, 320, 38, VB_FOOTBG);
    tft.drawLine(0, 202, 320, 202, VB_FOOT_L2);
    tft.drawLine(106, 202, 106, 239, VB_DIV);
    tft.drawLine(213, 202, 213, 239, VB_DIV);
    drawCjkSpr(53 - cjkStrWidth("点火提前", FONT_CJK_12) / 2, 204, "点火提前", FONT_CJK_12, C_DIM);
    drawCjkSpr(160 - cjkStrWidth("短期修正", FONT_CJK_12) / 2, 204, "短期修正", FONT_CJK_12, C_DIM);
    drawCjkSpr(266 - cjkStrWidth("长期修正", FONT_CJK_12) / 2, 204, "长期修正", FONT_CJK_12, C_DIM);
    return;
  }
  tft.drawLine(0, 201, 320, 201, VB_DIV);
  tft.fillRect(0, 202, 320, 38, VB_FOOTBG);
  tft.drawLine(0, 202, 320, 202, VB_FOOT_L2);
  drawCjkSprGray4(8, 211, "电压", uiGray4Font16(), TFT_WHITE);
  // fix15: Arc 底栏中段原 "流速" (燃油流速 0x5E ECU 不回, 恒 "--" 死格)
  // 换运行时间 (0x1F 活), 标签 "运行"; 用户未选、暂定运行时间, 可改。
  drawCjkSprGray4(128, 211, "运行", uiGray4Font16(), TFT_WHITE);
  drawCjkSprGray4(248, 211, "油耗", uiGray4Font16(), TFT_WHITE);
}

// 运行时间串 (与简表同格式同门控: >=1h 显 H:MM, 否则 MM:SS; 自检读演示值,
// 否则 obdPidValid(P_RUNTIME) 门控, 无效 "--")。
static void vbRuntimeStr(char* buf, size_t n) {
  float rtS = 0;
  bool ok = false;
  if (g_selfTest) {
    if (uiSelfTestDemo(NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, &rtS,
                       NULL, NULL, NULL, NULL)) {
      ok = true;
    }
  } else if (obdPidValid(P_RUNTIME)) {
    rtS = obdPidValue(P_RUNTIME);
    ok = true;
  }
  if (!ok) {
    snprintf(buf, n, "--");
    return;
  }
  if (rtS >= 3600) {
    snprintf(buf, n, "%u:%02u", (unsigned)(rtS / 3600),
             (unsigned)(((uint32_t)rtS / 60) % 60));
  } else {
    snprintf(buf, n, "%02u:%02u", (unsigned)((uint32_t)rtS / 60),
             (unsigned)((uint32_t)rtS % 60));
  }
}

static void vbFooterDynamic(uint8_t page) {
  char b[16];
  if (page == PAGE_VB_GPS) {
    const int cx[3] = {53, 160, 266};
    bool ok = false;
    extTripKmStr(b, sizeof b, &ok);
    extFootVal(s_gpsFootCache[0], cx[0], b, ok ? TFT_WHITE : EXT_DIM);
    extTripTimeStr(b, sizeof b, &ok);
    extFootVal(s_gpsFootCache[1], cx[1], b, ok ? TFT_WHITE : EXT_DIM);
    extAvgFuelStr(b, sizeof b, &ok);
    // fix27 美化02: GPS 平均油耗 "7.8L" -> "7.8 L/100km" (数值 PF_2 +
    // 单位 CJK_9 EXT_DIM, 整组居中 cx266; 擦除宽 104 覆盖整组防残影,
    // 列宽 213..319 内)。缓存键含 ok 态, 值/态变化才重画。
    {
      ExtFootCache& c = s_gpsFootCache[2];
      char key[20];
      snprintf(key, sizeof key, "%s%c", b, ok ? '1' : '0');
      if (!c.init || strcmp(key, c.txt) != 0) {
        TFT_eSPI& tft = uiTft();
        tft.fillRect(cx[2] - 52, 222, 104, 18, EXT_BG);
        if (ok) {
          pdSetFont(PF_2);
          int vw = tft.textWidth(b);
          int uw = cjkStrWidth(" L/100km", FONT_CJK_9);
          int x0 = cx[2] - (vw + uw) / 2;
          tft.setTextColor(TFT_WHITE, TFT_WHITE);
          tft.setTextDatum(TL_DATUM);
          tft.setCursor(x0, 223);
          tft.print(b);
          drawCjkSpr(x0 + vw, 223 + 16 - 9, " L/100km", FONT_CJK_9, EXT_DIM);
        } else {
          pdText(cx[2], 231, b, EXT_DIM, PF_2, MC_DATUM);
        }
        strncpy(c.txt, key, sizeof c.txt - 1);
        c.txt[sizeof c.txt - 1] = 0;
        c.col = ok ? TFT_WHITE : EXT_DIM;
        c.init = true;
      }
    }
    return;
  }
  if (page == PAGE_VB_HEALTH) {
    // fix19: 点火提前 (0x0E, °) / 短期修正 (0x06, %) / 长期修正 (0x07, %),
    // 均已验活; 无数据 "--" (vbPidStr 门控)。槽位复用底栏三槽。
    vbPidStr(P_TIMING, "%.1f", b, sizeof b);
    pdVal(VB_S_FOOT_VOLT, 3, 219, 100, 18, b, TFT_WHITE, VB_FOOTBG, PF_2, MC_DATUM);
    vbPidStr(P_STFT, "%+.0f%%", b, sizeof b);
    pdVal(VB_S_FOOT_FUEL, 110, 219, 100, 18, b, TFT_WHITE, VB_FOOTBG, PF_2, MC_DATUM);
    vbPidStr(P_LTFT, "%+.0f%%", b, sizeof b);
    pdVal(VB_S_FOOT_AVG, 216, 219, 100, 18, b, TFT_WHITE, VB_FOOTBG, PF_2, MC_DATUM);
    return;
  }
  vbPidStr(P_VOLT, "%.1fV", b, sizeof b);
  pdVal(VB_S_FOOT_VOLT, 44, 210, 72, 20, b, TFT_WHITE, VB_FOOTBG, PF_2, TL_DATUM);
  vbRuntimeStr(b, sizeof b);
  pdVal(VB_S_FOOT_FUEL, 164, 210, 72, 20, b, TFT_WHITE, VB_FOOTBG, PF_2, TL_DATUM);
  // 2026-12-10 全页自检: 油耗取演示行程/油耗, 有效门控与真实口径一致
  // (演示行程 0→5km, 起步瞬间仍为 "--")。
  float avgV = g_vd.avgFuel;
  bool avgOk = vbAvgFuelValid();
  if (g_selfTest) {
    float dTripKm = 0, dAvgFuel = 0;
    if (uiSelfTestDemo(NULL, NULL, NULL, NULL, NULL, NULL, &dTripKm, &dAvgFuel,
                       NULL, NULL, NULL, NULL, NULL)) {
      avgV = dAvgFuel;
      avgOk = dTripKm > 0.1f && dAvgFuel > 0.1f;
    }
  }
  if (avgOk) snprintf(b, sizeof b, "%.1f", (double)avgV);
  else snprintf(b, sizeof b, "--");
  pdVal(VB_S_FOOT_AVG, 284, 210, 28, 20, b, TFT_WHITE, VB_FOOTBG, PF_2, TR_DATUM);
}

// 顶栏时间: Arc 原页左上/健康右上保持 fix19b 坐标底色 (冻结);
// GPS 右上外部版 (x314 中线y12, EXT_BG)。
static void vbTimeDynamic(uint8_t page) {
  char b[8];
  vbTimeStr(b, sizeof b);
  if (page == PAGE_VB_GPS)
    pdVal(VB_S_TIME, 252, 4, 62, 16, b, TFT_WHITE, EXT_BG, PF_2, TR_DATUM);
  else if (page == PAGE_VB_HEALTH)
    pdVal(VB_S_TIME, 252, 8, 60, 18, b, TFT_WHITE, C_BG, PF_2, TR_DATUM);
  else pdVal(VB_S_TIME, 8, 8, 64, 18, b, TFT_WHITE, C_BG, PF_2, TL_DATUM);
}

// ---- 弧形新页专用底栏 (fix2 2026-12-11, 按 v21 效果图; fix4 2026-12-11 按
// 用户原图重做: 分隔线 y207、填充 y208-240、值 PF_2 (16px) 在上 (y212-228)、
// 标签 CJK_12 (12px) 在下 (y228-240)、每格值左侧 16×16 小图标) ----
// 布局: 三栏 (x 0..106 / 107..213 / 214..319, 竖分隔线 x=106/213), 值 PF_2 (16px)
// 在上 (y212..228)、标签 CJK_12 (12px) 在下 (y228..240, 栏内居中)。
// fix10: 图标已去, 数值整栏居中。
// 平均油耗: 数值 PF_2 + 单位 "L/100km" CJK_9 混排, 整组居中; 宽度变化时只重填
// 值区 (x233..299, y212..228), 不擦图标。无效 "--" 灰色。
// 平均油耗值缓存: 静态底栏重画 (force 整页重建) 时必须失效, 否则值未变
// 不重画、底栏油耗永久空白 (与 Arc 档位 fix12 同病)。
static char s_arc2AvgStr[16] = "";
static void vbArc2FooterStatic() {
  TFT_eSPI& tft = uiTft();
  tft.drawLine(0, 207, 320, 207, VB_DIV);
  tft.fillRect(0, 208, 320, 32, VB_FOOTBG);
  tft.drawLine(0, 208, 320, 208, VB_FOOT_L2);
  tft.drawLine(106, 208, 106, 239, VB_DIV);
  tft.drawLine(213, 208, 213, 239, VB_DIV);
  // fix10: 底栏三图标去掉 (用户令), 只留数值+标签, 数值栏内居中。
  // fix19: 标签上 (CJK_12 y210..222) 数值下 (PF_2 y223..239), 与全固件
  // 其余底栏标签在上口径统一 (原值上标签下与他页相反)。
  drawCjkSpr(53 - cjkStrWidth("电压", FONT_CJK_12) / 2, 210, "电压", FONT_CJK_12, C_DIM);
  drawCjkSpr(160 - cjkStrWidth("运行时间", FONT_CJK_12) / 2, 210, "运行时间", FONT_CJK_12, C_DIM);
  drawCjkSpr(266 - cjkStrWidth("平均油耗", FONT_CJK_12) / 2, 210, "平均油耗", FONT_CJK_12, C_DIM);
  s_arc2AvgStr[0] = 0;  // fix12: 静态重画后强制动态重画平均油耗
}
static void vbArc2FooterDynamic() {
  TFT_eSPI& tft = uiTft();
  char b[16];
  // 电压 (PF_2, 左栏: 图标 x10-26, 值槽 x30-76 居中 53)
  vbPidStr(P_VOLT, "%.1fV", b, sizeof b);
  pdVal(VB_S_FOOT_VOLT, 3, 223, 100, 16, b, TFT_WHITE, VB_FOOTBG, PF_2, MC_DATUM);
  // 运行时间 (PF_2, 中栏: 图标 x115-131, 值槽 x137-183 居中 160)
  vbRuntimeStr(b, sizeof b);
  pdVal(VB_S_FOOT_FUEL, 110, 223, 100, 16, b, TFT_WHITE, VB_FOOTBG, PF_2, MC_DATUM);
  // 平均油耗 (PF_2 数值 + CJK_9 单位 "L/100km" 混排, 右栏: 图标 x216-232,
  // 值槽 x233-299 居中 266; 自带缓存, 变化时只重填值区)
  float avgV = g_vd.avgFuel;
  bool avgOk = vbAvgFuelValid();
  if (g_selfTest) {
    float dTripKm = 0, dAvgFuel = 0;
    if (uiSelfTestDemo(NULL, NULL, NULL, NULL, NULL, NULL, &dTripKm, &dAvgFuel,
                       NULL, NULL, NULL, NULL, NULL)) {
      avgV = dAvgFuel;
      avgOk = dTripKm > 0.1f && dAvgFuel > 0.1f;
    }
  }
  if (avgOk) snprintf(b, sizeof b, "%.1f", (double)avgV);
  else snprintf(b, sizeof b, "--");
  if (strcmp(b, s_arc2AvgStr) != 0) {
    tft.fillRect(216, 223, 100, 16, VB_FOOTBG);
    uint16_t col = avgOk ? TFT_WHITE : C_DIM;
    if (avgOk) {
      // 数值 PF_2 + 单位 CJK_9, 整组居中 266
      pdSetFont(PF_2);
      int vw = tft.textWidth(b);
      int uw = cjkStrWidth("L/100km", FONT_CJK_9);
      int x0 = 266 - (vw + uw) / 2;
      tft.setTextColor(col, col);
      tft.setTextDatum(TL_DATUM);
      tft.setCursor(x0, 223);
      tft.print(b);
      drawCjkSpr(x0 + vw, 223 + 16 - 9, "L/100km", FONT_CJK_9, C_DIM);
    } else {
      pdText(266, 231, b, col, PF_2, MC_DATUM);
    }
    strncpy(s_arc2AvgStr, b, sizeof s_arc2AvgStr - 1);
    s_arc2AvgStr[sizeof s_arc2AvgStr - 1] = 0;
  }
}

// ---------------- 手绘线条图标 (Tabler 等价, 位置尺寸与脚本一致) ----------------
// 温度计 (x,y 左上角, h=22; waves 恒 false, 用户点选去波浪版)。
static void vbIconTherm(int x, int y, uint16_t color) {
  TFT_eSPI& tft = uiTft();
  tft.drawEllipse(x + 7, y + 17, 4, 4, color);       // 球茎
  tft.drawRect(x + 5, y + 1, 5, 15, color);          // 杆身
  tft.drawLine(x + 11, y + 4, x + 16, y + 4, color); // 右侧三刻度
  tft.drawLine(x + 11, y + 9, x + 16, y + 9, color);
  tft.drawLine(x + 11, y + 14, x + 16, y + 14, color);
}

// 仪表 gauge (20x20): 圆 + 两根指针线。
static void vbIconGauge(int x, int y, uint16_t color) {
  TFT_eSPI& tft = uiTft();
  tft.drawEllipse(x + 10, y + 10, 10, 10, color);
  tft.drawLine(x + 10, y + 10, x + 15, y + 5, color);
  tft.drawLine(x + 10, y + 10, x + 5, y + 13, color);
}

// 风 (MAF): 三横线 + 末端小圈 (Tabler wind 的卷须近似)。
static void vbIconWind(int x, int y, uint16_t color) {
  TFT_eSPI& tft = uiTft();
  tft.drawLine(x + 1, y + 4, x + 14, y + 4, color);
  tft.drawLine(x + 1, y + 9, x + 18, y + 9, color);
  tft.drawLine(x + 1, y + 14, x + 12, y + 14, color);
  tft.drawCircle(x + 16, y + 2, 2, color);
  tft.drawCircle(x + 20, y + 7, 2, color);
  tft.drawCircle(x + 14, y + 12, 2, color);
}

// 发动机 (燃油轨压): 矩形机体 + 进气线 + 排气折线。
static void vbIconEngine(int x, int y, uint16_t color) {
  TFT_eSPI& tft = uiTft();
  tft.drawRect(x + 2, y + 8, 9, 13, color);
  tft.drawLine(x + 6, y + 1, x + 6, y + 8, color);
  tft.drawLine(x + 2, y + 4, x + 10, y + 4, color);
  tft.drawLine(x + 12, y + 6, x + 17, y + 6, color);
  tft.drawLine(x + 17, y + 6, x + 17, y + 18, color);
}

// 电池: 矩形 + 绿 "+" + 黄 "-"。
static void vbIconBatt(int x, int y, uint16_t color) {
  TFT_eSPI& tft = uiTft();
  tft.drawRect(x + 1, y + 4, 19, 15, color);
  tft.drawLine(x + 6, y + 8, x + 6, y + 14, VB_GREEN);
  tft.drawLine(x + 3, y + 11, x + 9, y + 11, VB_GREEN);
  tft.drawLine(x + 14, y + 8, x + 14, y + 14, VB_YELLOW);
  tft.drawLine(x + 11, y + 11, x + 17, y + 11, VB_YELLOW);
}

// 警告三角 (DTC): fix19 改描边三角 (2px) + 黄 "!", 与其余线条图标统一
// (原实心填充与其余线框风格不一)。
static void vbIconWarn(int x, int y) {
  TFT_eSPI& tft = uiTft();
  for (int o = 0; o < 2; o++) {
    tft.drawLine(x + 10, y + 1 + o, x + 20 - o, y + 19, VB_YELLOW);
    tft.drawLine(x + 10, y + 1 + o, x + o, y + 19, VB_YELLOW);
    tft.drawLine(x, y + 19 - o, x + 20, y + 19 - o, VB_YELLOW);
  }
  pdText(x + 10, y + 12, "!", VB_YELLOW, PF_1, MC_DATUM);
}

// 对勾圆圈 (ECU): 绿圈 + 对勾。
static void vbIconCheck(int x, int y) {
  TFT_eSPI& tft = uiTft();
  tft.drawCircle(x + 10, y + 10, 10, VB_GREEN);
  tft.drawCircle(x + 10, y + 10, 9, VB_GREEN);
  tft.drawLine(x + 4, y + 11, x + 8, y + 15, VB_GREEN);
  tft.drawLine(x + 8, y + 15, x + 17, y + 5, VB_GREEN);
  tft.drawLine(x + 4, y + 10, x + 8, y + 14, VB_GREEN);
  tft.drawLine(x + 8, y + 14, x + 17, y + 4, VB_GREEN);
}

// 信号格 (通信状态): 四格递增绿条 (Tabler antenna-bars-5)。
static void vbIconSignal(int x, int y) {
  TFT_eSPI& tft = uiTft();
  const int hh[4] = {6, 10, 14, 18};
  for (int i = 0; i < 4; i++)  // fix19: 实心条改描边框, 与线条图标统一
    tft.drawRect(x + i * 5, y + 20 - hh[i], 4, hh[i], VB_GREEN);
}

// 汽车 (健康页标题): 简化侧面轮廓 + 两轮。
static void vbIconCar(int x, int y) {
  TFT_eSPI& tft = uiTft();
  tft.drawLine(x + 5, y + 8, x + 9, y + 2, TFT_WHITE);
  tft.drawLine(x + 9, y + 2, x + 16, y + 2, TFT_WHITE);
  tft.drawLine(x + 16, y + 2, x + 20, y + 8, TFT_WHITE);
  tft.fillRect(x, y + 8, 24, 5, TFT_WHITE);
  tft.fillCircle(x + 6, y + 14, 3, TFT_BLACK);
  tft.drawCircle(x + 6, y + 14, 3, TFT_WHITE);
  tft.fillCircle(x + 18, y + 14, 3, TFT_BLACK);
  tft.drawCircle(x + 18, y + 14, 3, TFT_WHITE);
}

// ============================================================
// 第 1 张: 弧形转速表 (page3)
// 弧形刻度带: 三次贝塞尔 spine (0,152)->(55,48)->(180,14)->(318,10),
// 带厚 ±15px, 等弧长取点 (与脚本一致)。刻度 0-8 (转速只到 8000),
// 7-8 红区 (三条粗红竖条 + 一条粗白竖条 + 7/8 端刻)。
// ============================================================
struct ArcPt { float x, y, nx, ny; };
static ArcPt s_arcTab[121];
static bool s_arcInit = false;

static void arcSpine(float t, float& x, float& y) {
  float u = 1.0f - t;
  x = u * u * u * 0.0f + 3 * u * u * t * 55.0f + 3 * u * t * t * 180.0f +
      t * t * t * 318.0f;
  y = u * u * u * 152.0f + 3 * u * u * t * 48.0f + 3 * u * t * t * 14.0f +
      t * t * t * 10.0f;
}

// 等弧长重采样表 (200 段累计长度, 只算一次; 几何固定)。
static void arcInit() {
  if (s_arcInit) return;
  float px[201], py[201], cum[201];
  for (int i = 0; i <= 200; i++) {
    float t = i / 200.0f;
    arcSpine(t, px[i], py[i]);
  }
  cum[0] = 0;
  for (int i = 1; i <= 200; i++)
    cum[i] = cum[i - 1] + hypotf(px[i] - px[i - 1], py[i] - py[i - 1]);
  float total = cum[200];
  for (int k = 0; k <= 120; k++) {
    float target = (k / 120.0f) * total;
    int i = 1;
    while (i <= 200 && cum[i] < target) i++;
    if (i > 200) i = 200;
    float f = (cum[i] - cum[i - 1]) > 1e-6f ? (target - cum[i - 1]) / (cum[i] - cum[i - 1]) : 0;
    float x = px[i - 1] + f * (px[i] - px[i - 1]);
    float y = py[i - 1] + f * (py[i] - py[i - 1]);
    float dx = px[i] - px[i - 1], dy = py[i] - py[i - 1];
    float L = hypotf(dx, dy);
    if (L < 1e-6f) { dx = 1; dy = 0; L = 1; }
    s_arcTab[k].x = x; s_arcTab[k].y = y;
    s_arcTab[k].nx = -dy / L; s_arcTab[k].ny = dx / L;
  }
  s_arcInit = true;
}

// frac 0..1 -> 带上点 + 单位法线 (线性插值)。
static void arcAt(float frac, float& x, float& y, float& nx, float& ny) {
  arcInit();
  float fi = frac * 120.0f;
  if (fi < 0) fi = 0;
  if (fi > 120) fi = 120;
  int i = (int)fi;
  if (i > 119) i = 119;
  float f = fi - i;
  x = s_arcTab[i].x + f * (s_arcTab[i + 1].x - s_arcTab[i].x);
  y = s_arcTab[i].y + f * (s_arcTab[i + 1].y - s_arcTab[i].y);
  nx = s_arcTab[i].nx + f * (s_arcTab[i + 1].nx - s_arcTab[i].nx);
  ny = s_arcTab[i].ny + f * (s_arcTab[i + 1].ny - s_arcTab[i].ny);
  float L = hypotf(nx, ny);
  if (L > 1e-6f) { nx /= L; ny /= L; }
}

// 水温条亮段数缓存 (-1=未画): 只在亮段数变化时重画该条, 不每 tick 擦写。
static int s_arcCoolLit = -1;
// 转速弧带填充缓存 (-1=静态后未画过): 已填充到的带线序号 (0..120)。
static int s_arcFillK = -1;
// Arc 档位值缓存 (fix12): 必须文件级 + 静态重画时失效。此前是 vbArcDynamic
// 函数内 static, vbDraw(force) 整页 fillScreen+静态重画后缓存仍是旧值,
// 档位未变就不重画, 字母永久空白只剩 "档位" 标签 (实车约一分钟后消失:
// 横幅换种/药丸过期触发 V-B 页 s_carForce 整页重建)。与 s_arcCoolLit/
// s_arcFillK 同款处理。
static char s_arcGearTxt[4] = "";
static uint16_t s_arcGearCol = 0;

// 带线 k 对应的转速值 (k/120 -> frac -> 值 0..8, 与静态刻度同映射)。
static float arcLineVal(int k) {
  return (k / 120.0f - 0.02f) / 0.96f * 8.0f;
}

// 带线填充色 (v3: 7.0 以下琥珀, 7.0 及以上红; 不再用白色, 白填会吃掉白刻度)。
static uint16_t arcLineColor(int k) {
  return arcLineVal(k) >= 7.0f ? VB_RED : VB_AMBER;
}

// 重画一条带线 (v3: 填满整带 ±15, 与静态暗轨同款; 沿切线 ±1 各画一条,
// 三线并排保证填实 (带线间距约 3px), 且收缩擦除时能盖掉加粗刻度的 ±1 宽边)。
[[maybe_unused]] static void arcDrawBandLine(int k, uint16_t col) {
  TFT_eSPI& tft = uiTft();
  float x, y, nx, ny;
  arcAt(k / 120.0f, x, y, nx, ny);
  float tx = -ny, ty = nx;  // 切线 (单位法线的垂线)
  for (int d = -1; d <= 1; d++) {
    tft.drawLine((int)(x - nx * 15 + tx * d), (int)(y - ny * 15 + ty * d),
                 (int)(x + nx * 15 + tx * d), (int)(y + ny * 15 + ty * d), col);
  }
}

// 重画一条边线段 (v3: 填充/擦除会盖住 ±15 边线顶点, 变化区间内的边线须补画,
// 与 vbArcStatic 的边线循环同款; 段 k 连 k 与 k+1)。
static void arcDrawEdgeSeg(int k) {
  TFT_eSPI& tft = uiTft();
  float x0, y0, nx0, ny0, x1, y1, nx1, ny1;
  arcAt(k / 120.0f, x0, y0, nx0, ny0);
  arcAt((k + 1) / 120.0f, x1, y1, nx1, ny1);
  tft.drawLine((int)(x0 - nx0 * 15), (int)(y0 - ny0 * 15), (int)(x1 - nx1 * 15),
               (int)(y1 - ny1 * 15), VB_BAND_EDGE);
  tft.drawLine((int)(x0 + nx0 * 15), (int)(y0 + ny0 * 15), (int)(x1 + nx1 * 15),
               (int)(y1 + ny1 * 15), VB_BAND_EDGE);
}

// 重画一根刻度 (与 vbArcStatic 的刻度循环同款)。
static void arcDrawTick(int i) {
  TFT_eSPI& tft = uiTft();
  float frac = 0.02f + 0.96f * (i / 80.0f);
  float x, y, nx, ny;
  arcAt(frac, x, y, nx, ny);
  float val = i / 10.0f;
  int ln = (i % 10 == 0) ? 24 : ((i % 5 == 0) ? 16 : 11);
  uint16_t col = (val >= 7.0f) ? VB_RED : TFT_WHITE;
  tft.drawLine((int)(x - nx * ln / 2), (int)(y - ny * ln / 2),
               (int)(x + nx * ln / 2), (int)(y + ny * ln / 2), col);
}

// 转速弧带进度 (2026-12-11 RPM bar v3): 自检取演示转速, 平时取有效 OBD 转速,
// 无效为 0 (全暗轨)。v3 填满整带 ±15: 7.0 以下琥珀、7.0 及以上红 (不用白色,
// 白填会吃掉白刻度); fix8 用户令: 填充区纯色覆盖, 内部不画条状刻度——
// 伸长只画纯色填充 (盖住静态刻度), 收缩恢复静态细刻度 (白 <7 / 红 ≥7); 边线段同区间补画。
// 只重画变化的 delta 段。
static void vbArcRpmBar() {
  float rpmV = 0;
  if (vbDemoPidValue(P_RPM, &rpmV)) {
    // 自检演示值
  } else if (obdPidValid(P_RPM)) {
    rpmV = obdPidValue(P_RPM);
  } else {
    rpmV = 0;  // 无效: 进度 0, 全暗轨
  }
  if (rpmV < 0) rpmV = 0;
  if (rpmV > 8000) rpmV = 8000;
  int fillK = (int)((0.02f + 0.96f * (rpmV / 8000.0f)) * 120.0f);
  if (fillK < 0) fillK = 0;
  if (fillK > 120) fillK = 120;
  int oldK = s_arcFillK;  // -1 = 静态后未画过, 旧填充为空
  if (oldK == fillK) return;
  int cLo = (oldK < fillK ? oldK : fillK) + 1;  // 变化带线的下界
  int cHi = oldK < fillK ? fillK : oldK;        // 变化带线的上界
  if (cLo < 0) cLo = 0;
  bool growing = (fillK > oldK);
  // fix8 纯色覆盖: 相邻带线间四边形填实 (两三角), 无条纹/点阵纹理。
  for (int k = cLo - 1; k < cHi; k++) {
    if (k < 0 || k >= 120) continue;
    float x0, y0, nx0, ny0, x1, y1, nx1, ny1;
    arcAt(k / 120.0f, x0, y0, nx0, ny0);
    arcAt((k + 1) / 120.0f, x1, y1, nx1, ny1);
    uint16_t col = growing ? arcLineColor(k + 1) : VB_BAND_FILL;
    int ax = (int)(x0 - nx0 * 15), ay = (int)(y0 - ny0 * 15);
    int bx = (int)(x0 + nx0 * 15), by = (int)(y0 + ny0 * 15);
    int cx = (int)(x1 + nx1 * 15), cy = (int)(y1 + ny1 * 15);
    int dx = (int)(x1 - nx1 * 15), dy = (int)(y1 - ny1 * 15);
    uiTft().fillTriangle(ax, ay, bx, by, cx, cy, col);
    uiTft().fillTriangle(ax, ay, cx, cy, dx, dy, col);
  }
  s_arcFillK = fillK;
  // 边线: 填充/擦除盖住 ±15 边线顶点, 变化区间内的边线段补画
  // (段 k 连 k 与 k+1, 影响 k ∈ [cLo-1, cHi])。
  for (int k = cLo - 1; k <= cHi; k++) {
    if (k >= 0 && k < 120) arcDrawEdgeSeg(k);
  }
  // 刻度 (fix8): 填充区纯色, 伸长不重画内部刻度; 只有收缩擦除后,
  // 才在露出的未填充区恢复静态细刻度 (frac 落入变化区间 ±0.012 即重画)。
  if (!growing) {
    float fLo = cLo / 120.0f - 0.012f;
    float fHi = cHi / 120.0f + 0.012f;
    for (int i = 0; i <= 80; i++) {
      float frac = 0.02f + 0.96f * (i / 80.0f);
      if (frac >= fLo && frac <= fHi) arcDrawTick(i);
    }
  }
}

static void vbArcStatic() {
  TFT_eSPI& tft = uiTft();
  // --- 弧形刻度带: 121 条横贯线填带 + 上下边线
  for (int k = 0; k <= 120; k++) {
    float x, y, nx, ny;
    arcAt(k / 120.0f, x, y, nx, ny);
    tft.drawLine((int)(x - nx * 15), (int)(y - ny * 15), (int)(x + nx * 15),
                 (int)(y + ny * 15), VB_BAND_FILL);
  }
  for (int k = 0; k < 120; k++) {
    float x0, y0, nx0, ny0, x1, y1, nx1, ny1;
    arcAt(k / 120.0f, x0, y0, nx0, ny0);
    arcAt((k + 1) / 120.0f, x1, y1, nx1, ny1);
    tft.drawLine((int)(x0 - nx0 * 15), (int)(y0 - ny0 * 15), (int)(x1 - nx1 * 15),
                 (int)(y1 - ny1 * 15), VB_BAND_EDGE);
    tft.drawLine((int)(x0 + nx0 * 15), (int)(y0 + ny0 * 15), (int)(x1 + nx1 * 15),
                 (int)(y1 + ny1 * 15), VB_BAND_EDGE);
  }
  // --- 刻度: 0-8.0 步进 0.1, 整点加长, 7 以上红
  for (int i = 0; i <= 80; i++) {
    float frac = 0.02f + 0.96f * (i / 80.0f);
    float x, y, nx, ny;
    arcAt(frac, x, y, nx, ny);
    float val = i / 10.0f;
    int ln = (i % 10 == 0) ? 24 : ((i % 5 == 0) ? 16 : 11);
    uint16_t col = (val >= 7.0f) ? VB_RED : TFT_WHITE;
    tft.drawLine((int)(x - nx * ln / 2), (int)(y - ny * ln / 2),
                 (int)(x + nx * ln / 2), (int)(y + ny * ln / 2), col);
  }
  // --- 红区粗条与 7/8 端刻: 已删除 (2026-12-07 实屏修复, 由 V-B 移植)
  // 原设计 (与脚本同值位): 4 根粗条 (frac 0.824/0.848/0.884/0.908, 宽 5/5/4/4)
  // + 2 处端刻 (frac 0.875/0.985, 向带外伸到 ±22)。实屏验证三处死因, 均与渲染
  // 图元无关、无法靠换图元修掉, 故整段删除、红区改由刻度循环里的红色细刻度表示
  // (7.0-8.0 全红, 含 7/8 两处 24px 整点红刻度, 红区语义保留):
  // ① 盖字是几何死因: 0.848 粗条中心距数字 7 中心仅 3.5px, 而数字半宽 4px +
  //    条半宽 3px = 7px, 重叠 3.5px; 数字位置与粗条值位均不得改, 换四边形画法后
  //    宿主渲染仍测得 7 左半 46 个红像素, 肉眼仍是“红条盖住 7 一半”。
  // ② 拖带是设计死因: 端刻本就伸到 ±22 (±23.5 含圆角端), 超出带宽 ±15, 实屏
  //    上呈红条下滴; 验收要求刻度不得拖出弧带。
  // ③ 粗糙是图元死因: drawWideLine = AA 圆角线 (半径+0.5), 边缘毛糙、端部伸出
  //    弧带 1px; 四边形版虽干净, 但死于①, 故不保留。
  // --- 刻度数字 0-8 (等弧长排布, 8 落弧尾)
  // 数字不在带脊上: 带脊正是 24px 整点刻度线的交叉处, PF_2 数字会被白刻度线
  // 横穿、看不清。沿法线 (nx,ny, 指向带内侧/下方) 内移 26px: 带半宽 15 +
  // 整点刻度半长 12 + 数字半高约 8, 再留余量, 数字近边离刻度端约 6px;
  // 26px 位已验算不撞速度/挡位值框、"km/h"、"RPM x 1000"、水温条 (32 号报告)。
  for (int n = 0; n <= 8; n++) {
    float x, y, nx, ny;
    arcAt(0.035f + 0.94f * (n / 8.0f), x, y, nx, ny);
    char s[2] = {(char)('0' + n), 0};
    // v3: 刻度数字加粗白色 (pdText 透明底, 横向错 1px 双画即加粗;
    // 数字在带外 +26 处, 填充 (±15) 盖不到, 静态画一次即可)。
    int dxn = (int)(x + nx * 26), dyn = (int)(y + ny * 26);
    pdText(dxn, dyn, s, TFT_WHITE, PF_2, MC_DATUM);
    pdText(dxn + 1, dyn, s, TFT_WHITE, PF_2, MC_DATUM);
  }
  pdText(318, 66, "RPM x 1000", TFT_WHITE, PF_1, TR_DATUM);
  // 档位格 (fix4 2026-12-11 用户令: O2B2 电压改回档位显示; 标签 "档位" 在值框右侧
  // (294,108, 框右缘 292 外, 不碰弧带 / "RPM x 1000" / 值框擦除区)。
  // 档位取 0x41F 解码 (fix3 已修位号 (byte0>>3)&0x07), 无信号显 "--"。
  drawCjkSpr(294, 108, "档位", FONT_CJK_9, TFT_WHITE);
  // --- 中央: "km/h" 标签 (静态) + 速度/挡位 (动态, pdVal)
  pdText(62, 128, "km/h", TFT_WHITE, PF_2, TL_DATUM);
  // --- 左下水温: fix9 去温度计图标, 条/L/M/H/红标左移补位 + 分段条框
  tft.fillRect(100, 170, 3, 15, VB_RED);  // 末端红标 (固定)
  pdText(24, 186, "L", TFT_WHITE, PF_1, TL_DATUM);
  pdText(60, 186, "M", TFT_WHITE, PF_1, TC_DATUM);
  pdText(94, 186, "H", TFT_WHITE, PF_1, TC_DATUM);
  // 2026-12-07: "°C" 走 PF_1 会画 GLCD 乱码 (同健康页), 改 CJK 12px; "kPa" 8px->12px。
  // 值框 (y160..185) 不盖单位行 (y188 起), 静态画一次即可。
  drawCjkSpr(112, 188, "°C", FONT_CJK_12, TFT_WHITE);
  // --- 右下油门踏板: fix9 去圆形表盘图标, 标签/数值左移补位;
  // 数值减小一档 PF_FS18, "%" 不显示。
  drawCjkSprGray4(214, 144, "油门踏板", uiGray4Font16(), TFT_WHITE);
  s_arcCoolLit = -1;  // 强制下次动态重画水温条
  s_arcFillK = -1;    // 强制下次动态重画转速弧带 (静态只画了暗轨)
  s_arcGearTxt[0] = 0;  // fix12: 强制下次动态重画档位 (整页重建已擦掉字母)
  s_arcGearCol = 0;
}

static void vbArcDynamic() {
  TFT_eSPI& tft = uiTft();
  vbArcRpmBar();  // 转速弧带进度 (只画变化的 delta 区间)
  char b[16];
  vbPidStr(P_SPEED, "%.0f", b, sizeof b);
  // fix13: 车速按速度变色 (pdVal 缓存含颜色, 变档必重画; force 整页重建
  // 时 drawPage 已 pdValReset, 颜色正确重画, 无 fix12 档位同病)。
  pdVal(VB_S_ARC_SPD, 108, 92, 100, 52, b, vbSpeedColor(), C_BG, PF_6, TL_DATUM);
  // 档位格 (fix4 2026-12-11: O2B2 电压改回档位; 0x41F 解码值 P/R/N/D/L,
  // fix3 位号 (byte0>>3)&0x07; 2 秒内未听到 0x41F 或 gear<0 时显 "--")。
  // fix8 用户令: 档位加大 (font4 x2) 居中 (槽 232,88,60,52, 中心 (262,114)),
  // 颜色 P 红 / R 橙 / N 绿 / D 蓝 / L 白, 无信号 -- 灰色。
  {
    char gsBuf[8];
    const char* gs = "--";
    uint16_t gearCol = C_DIM;
    if (canbusHeard(0x41F) && g_bc.gear >= 0) {
      gs = canbusGearStr(g_bc.gear);
      switch (gs[0]) {
        case 'P': gearCol = VB_RGB(255, 60, 50); break;
        case 'R': gearCol = VB_RGB(255, 150, 30); break;
        case 'N': gearCol = VB_RGB(60, 230, 90); break;
        case 'D': gearCol = VB_RGB(70, 160, 255); break;
        case 'L': gearCol = TFT_WHITE; break;
        default: gearCol = C_DIM; break;
      }
    }
    // PF_6 只有数字字形, 字母画不出; 档位用 font4 放大 2 倍 (约 52px 高)。
    // 缓存 s_arcGearTxt/s_arcGearCol 文件级, vbArcStatic 重画时失效 (fix12)。
    if (strcmp(gs, s_arcGearTxt) != 0 || gearCol != s_arcGearCol) {
      strncpy(s_arcGearTxt, gs, sizeof s_arcGearTxt - 1);
      s_arcGearTxt[sizeof s_arcGearTxt - 1] = 0;
      s_arcGearCol = gearCol;
      tft.fillRect(232, 88, 60, 52, C_BG);
      tft.setTextFont(4);
      tft.setTextSize(2);
      tft.setTextColor(gearCol, C_BG);
      tft.setTextDatum(MC_DATUM);
      tft.drawString(gs, 262, 114);
      tft.setTextSize(1);
      tft.setTextDatum(TL_DATUM);
    }
  }
  // 水温值 + 水温条 (亮段 = 水温/120°C 满量程, 无效时 0 段全暗)。
  // 满量程 120°C 为显示口径假设 (效果图 85°C 对应 13/18 段 = 72%,
  // 85/120=71% 吻合); 仅作液位示意, 数值以右侧数字为准, 待用户确认。
  vbPidStr(P_COOLANT, "%.0f", b, sizeof b);
  // v3 核实: 车速 PF_6 高 48px, 一半 24px, PF_4 高 26px ≈ 一半 (框 126,160,46,26;
  // PF_4 三位约 41px<46, 字高 26px, 框底 186, °C 单位仍在 y188, 不碰水温条/速度框/弧带)。
  pdVal(VB_S_ARC_COOL, 110, 160, 46, 26, b, TFT_WHITE, C_BG, PF_4, TL_DATUM);
  int lit = 0;
  float coolV = 0;
  bool coolOk = false;
  if (vbDemoPidValue(P_COOLANT, &coolV)) coolOk = true;  // 2026-12-10 全页自检: 水温条跟演示值
  else if (obdPidValid(P_COOLANT)) { coolV = obdPidValue(P_COOLANT); coolOk = true; }
  if (coolOk) {
    lit = (int)(coolV / 120.0f * 18.0f + 0.5f);
    if (lit < 0) lit = 0;
    if (lit > 18) lit = 18;
  }
  if (lit != s_arcCoolLit) {
    s_arcCoolLit = lit;
    tft.fillRect(24, 170, 72, 15, C_BG);
    for (int i = 0; i < 18; i++)
      tft.fillRect(24 + i * 4, 170, 3, 15, i < lit ? TFT_WHITE : VB_SEG_DARK);
  }
  // 油门踏板: fix9 去图标后左移, 数值 PF_FS18 (比 fix4 PF_FS24 小一档), 无 "%"。
  vbPidStr(P_PEDAL, "%.0f", b, sizeof b);
  pdVal(VB_S_ARC_PEDAL, 214, 164, 60, 30, b, TFT_WHITE, C_BG, PF_FS18, TL_DATUM);
}

// ============================================================
// Arc 新页 (fix10: 恢复 fix4 代码绘制外观, 来源 newpage-fix5-backup 的
// vbpages.cpp Arc2 段; 仅底栏去图标 + COOLANT 条填充随水温联动)
// 对称圆弧带 (用户原图 CEB8B28B, fix4 逐像素重做): 带子圆心 (160,187)、
// 外 R=167、内 R=146 (带厚 21px)、带端 ±68.5°; 数字圆心 (160,204)、R=138、
// 扫角 ±60.7° (与带子圆心不同, 原图实测); 0 在左下、8 在右下、4 在正上方;
// 数字 0-8 在带下方、加粗白、与带子留空隙。
// 顶部无横杠: GPS 时间左上 PF_4、座舱温度 (DS18B20) 右上、裸字贴背景。
// 中央大车速 + 右侧 RPM 数字框 (上写 RPM、下写转速数字, 框里不再写第二个 RPM)。
// 底部左水温 (COOLANT + 蓝->青渐变条 + 值)、底部右油门踏板; 底栏三格专用
// (电压/运行时间/平均油耗, 值 PF_2 + 小图标)。
// 填充: 有转速段琥珀金渐变 (0 琥珀 (255,166,0) -> 8 橙红 (255,64,0))、
// 无转速段暗渐变、7-8 段默认暗红底 (红区标记, 转速没到也一直显示红)。
// 带子分段: 值 0.5..7.5 处 15 根细暗径向分隔线 (原图实测半格一段, 共 16 段)。
// 只重画变化的 delta 段 (与 Arc 页 vbArcRpmBar 同策略), 分隔线在变化段内重画。
// ============================================================
// fix4 2026-12-11: 几何按用户原图重测 (fix3 中心 (160,174)/R151/R126/±77°
// 带子太窄太靠上弧度太弯, 与原图不符)。
static const int ARC2_CX = 160, ARC2_CY = 187;
static const int ARC2_R_OUT = 167, ARC2_R_IN = 146;
// 数字圆 (独立圆心, 原图实测)。
static const int ARC2_NUM_CX = 160, ARC2_NUM_CY = 204, ARC2_R_NUM = 138;
static const float ARC2_A0 = -68.5f, ARC2_A1 = 68.5f;  // 带端, 扫角 137°
// 7-8 区暗红底 (原图 7-8 区未亮时为暗红, 非亮红)。
static const uint16_t ARC2_RED_DIM = VB_RGB(180, 25, 25);
// 分隔线色 (细暗线)。
static const uint16_t ARC2_DIV = VB_RGB(30, 18, 6);

// 转速值 0..8 -> 带角 (polar 角, 0=12 点顺时针): -67+16.75v。
static float arc2ValToDeg(float v) {
  if (v < 0) v = 0;
  if (v > 8) v = 8;
  return -67.0f + 16.75f * v;
}
// 转速值 0..8 -> 数字角 (数字圆心 (160,204), R138): -60.7+15.175v。
static float arc2NumDeg(float v) {
  if (v < 0) v = 0;
  if (v > 8) v = 8;
  return -60.7f + 15.175f * v;
}
// 渐变填充色: 0 琥珀 (255,166,0) -> 8 橙红 (255,64,0), 线性插值。
static uint16_t arc2GradColorV(float v) {
  if (v < 0) v = 0;
  if (v > 8) v = 8;
  float t = v / 8.0f;
  int g = (int)(166 + (64 - 166) * t + 0.5f);
  return VB_RGB(255, g, 0);
}
// 未亮区暗渐变: 亮渐变 ×0.52 (原图未亮带采样 v4=(143,82,35)/v5=(121,60,13))。
static uint16_t arc2DarkColor(float v) {
  if (v < 0) v = 0;
  if (v > 8) v = 8;
  float t = v / 8.0f;
  int g = (int)(166 + (64 - 166) * t + 0.5f);
  return VB_RGB((int)(255 * 0.52f), (int)(g * 0.52f), 0);
}
// 填充缓存 (-1=静态后未画过): 已填充到的角度序号 (0..137, 1° 一格)。
static int s_arc2FillK = -1;
// 画一段 1° 填充楔 (行填充, 无针孔; 颜色由调用方定)。
static void arc2DrawWedge(int k, uint16_t col) {
  float a0 = ARC2_A0 + (float)k, a1 = a0 + 1.0f;
  fillArcBandFast(ARC2_CX, ARC2_CY, ARC2_R_IN, ARC2_R_OUT, a0, a1, col);
}
// 分隔线: 值 v (0.5..7.5) 处一条细暗径向线, 贯穿带厚 (内 R->外 R)。
static void arc2DrawDivider(float v, uint16_t col) {
  TFT_eSPI& tft = uiTft();
  float deg = arc2ValToDeg(v);
  int x0, y0, x1, y1;
  polar(ARC2_CX, ARC2_CY, ARC2_R_IN, deg, x0, y0);
  polar(ARC2_CX, ARC2_CY, ARC2_R_OUT, deg, x1, y1);
  tft.drawLine(x0, y0, x1, y1, col);
}
// 弧带外圈连续线 (fix2 2026-12-11: 钢蓝细边线已删; 效果图里带子是粗实心带、
// 无细线框, 边线由填充/底轨色与黑底的交界自然形成)。
static void arc2DrawEdges(float a0, float a1) {
  (void)a0; (void)a1;  // 无边线可画, 保留调用点 (变化段边线重描已无意义)
}
// 转速弧带 delta 更新 (与 Arc 页 vbArcRpmBar 同策略): 只画变化段;
// 长段按 1° 楔子渐变填 (或按 7 分界恢复暗渐变/暗红底); 变化段内分隔线重画
// (分隔线贯穿带厚, 填充与底轨上都画同一条暗线); 变化段边线重描。
// 带端 ±68.5°, 共 137°; 填充序号 k = round(137 * rpm/8000)。
static void vbArc2RpmBar() {
  float rpm = 0;
  if (vbDemoPidValue(P_RPM, &rpm)) {
    // 自检演示值
  } else if (obdPidValid(P_RPM)) {
    rpm = obdPidValue(P_RPM);
  } else {
    rpm = 0;  // 无效: 进度 0, 全暗轨
  }
  if (rpm < 0) rpm = 0;
  if (rpm > 8000) rpm = 8000;
  int k = (int)(137.0f * rpm / 8000.0f + 0.5f);  // 填充到的角度序号 0..137
  if (k == s_arc2FillK) return;
  if (s_arc2FillK < 0) {
    // 首次: 全段按当前转速画一次 (底轨已在静态画好, 只补填充段)。
    for (int i = 0; i < k; i++) arc2DrawWedge(i, arc2GradColorV((i + 0.5f) / 137.0f * 8.0f));
    float a1 = ARC2_A0 + (float)k;
    for (int d = 1; d <= 15; d++) {
      if (arc2ValToDeg(d * 0.5f) <= a1 + 0.5f) arc2DrawDivider(d * 0.5f, ARC2_DIV);
    }
    arc2DrawEdges(ARC2_A0, a1);
    s_arc2FillK = k;
    return;
  }
  int lo = (k < s_arc2FillK) ? k : s_arc2FillK;  // 变化段 [lo, hi]
  int hi = (k < s_arc2FillK) ? s_arc2FillK : k;
  if (k > s_arc2FillK) {
    // 长: 补填渐变楔。
    for (int i = s_arc2FillK; i < k; i++) arc2DrawWedge(i, arc2GradColorV((i + 0.5f) / 137.0f * 8.0f));
  } else {
    // 缩: 按 7 分界恢复底轨 (暗渐变/暗红底)。
    for (int i = k; i < s_arc2FillK; i++) {
      float v = (i + 0.5f) / 137.0f * 8.0f;
      arc2DrawWedge(i, (v >= 7.0f) ? ARC2_RED_DIM : arc2DarkColor(v));
    }
  }
  float aLo = ARC2_A0 + (float)lo, aHi = ARC2_A0 + (float)hi;
  for (int d = 1; d <= 15; d++) {
    float deg = arc2ValToDeg(d * 0.5f);
    if (deg < aLo - 1.0f || deg > aHi + 1.0f) continue;
    arc2DrawDivider(d * 0.5f, ARC2_DIV);
  }
  arc2DrawEdges(aLo - 1.0f, aHi + 1.0f);
  s_arc2FillK = k;
}


// fix10: COOLANT 条样式不变 (fix4 蓝->青渐变 x22-79 y186-196), 填充长度
// 随真实水温联动: 20°C 空 -> 110°C 满; 未填充段同渐变压暗作轨道;
// 无数据空条 (全暗轨), 数值显 --。
static int s_arc2CoolPx = -1;
static void vbArc2CoolBar() {
  float cool = 0;
  bool ok = vbDemoPidValue(P_COOLANT, &cool);
  if (!ok && obdPidValid(P_COOLANT)) { cool = obdPidValue(P_COOLANT); ok = true; }
  int px = 0;
  if (ok) {
    float f = (cool - 20.0f) / 90.0f;
    if (f < 0) f = 0;
    if (f > 1) f = 1;
    px = (int)(f * 58.0f + 0.5f);
  }
  int cachePx = ok ? px : -2;  // fix22: 无数据与低温空条分开缓存
  if (cachePx == s_arc2CoolPx) return;
  TFT_eSPI& tft = uiTft();
  for (int x = 22; x <= 79; x++) {
    if (!ok) {  // fix22: 无数据整条灰, 不留深青残段误读为有水温
      tft.fillRect(x, 186, 1, 10, VB_RGB(48, 48, 48));
      continue;
    }
    float t = (float)(x - 22) / 57.0f;
    int r = (int)(90 + (55 - 90) * t + 0.5f);
    int g = (int)(130 + (172 - 130) * t + 0.5f);
    int b = (int)(218 + (181 - 218) * t + 0.5f);
    if (x - 22 >= px) { r = r / 4; g = g / 4; b = b / 4; }
    tft.fillRect(x, 186, 1, 10, VB_RGB(r, g, b));
  }
  s_arc2CoolPx = cachePx;
}
// 转速页直线条渐变色 + PID 有效判定 (fix9 保留, 供转速页/底栏用)。
static bool arc2PidOk(PidIdx idx) {
  float dv;
  return vbDemoPidValue(idx, &dv) || obdPidValid(idx);
}
static uint16_t arc2GradColor(float t, int lighten) {
  static const float kT[5] = {0.0f, 0.45f, 0.75f, 0.875f, 1.0f};
  static const uint8_t kC[5][3] = {{255,176,0},{255,128,0},{244,84,0},
                                   {220,32,24},{200,16,24}};
  if (t < 0) t = 0;
  if (t > 1) t = 1;
  int i = 0;
  while (i < 3 && t > kT[i + 1]) i++;
  float f = (t - kT[i]) / (kT[i + 1] - kT[i]);
  int out[3];
  for (int c = 0; c < 3; c++) {
    int v = (int)(kC[i][c] + (kC[i + 1][c] - kC[i][c]) * f + 0.5f) + lighten;
    out[c] = v > 255 ? 255 : v;
  }
  return VB_RGB(out[0], out[1], out[2]);
}

static void vbArc2Static() {
  TFT_eSPI& tft = uiTft();
  // --- 弧带底轨: 逐楔暗渐变 (0-7) + 暗红底 (7-8, 默认红区标记, 转速没到也显示红) ---
  for (int i = 0; i < 137; i++) {
    float v = (i + 0.5f) / 137.0f * 8.0f;
    arc2DrawWedge(i, (v >= 7.0f) ? ARC2_RED_DIM : arc2DarkColor(v));
  }
  arc2DrawEdges(ARC2_A0, ARC2_A1);
  // --- 分隔线: 值 0.5..7.5 处 15 根细暗线 (贯穿带厚, 半格一段) ---
  for (int d = 1; d <= 15; d++) arc2DrawDivider(d * 0.5f, ARC2_DIV);
  // --- 刻度数字 0-8 (数字圆 (160,204) R138, 加粗白, 与带子留空隙) ---
  for (int n = 0; n <= 8; n++) {
    int x, y;
    polar(ARC2_NUM_CX, ARC2_NUM_CY, ARC2_R_NUM, arc2NumDeg((float)n), x, y);
    char s[2] = {(char)('0' + n), 0};
    pdText(x, y, s, TFT_WHITE, PF_2, MC_DATUM);
    pdText(x + 1, y, s, TFT_WHITE, PF_2, MC_DATUM);  // 加粗 (横向错 1px 双画)
  }
  // --- 顶部: 座舱温度标签 (1-bit CJK_12, 原图 12px; "舱" 须补进 1-bit 字库) ---
  drawCjkSpr(227, 10, "座舱温度", FONT_CJK_12, TFT_WHITE);
  drawCjkSprGray4(292, 8, "°C", uiGray4Font16(), TFT_WHITE);
  // --- RPM 数字框 (静态: 暗灰框 + "RPM" 标签; 数字动态, 框里不再写第二个 RPM) ---
  tft.drawRect(190, 118, 58, 42, VB_RGB(96, 96, 96));
  pdText(219, 123, "RPM", C_DIM, PF_1, MC_DATUM);
  // --- 中央 "km/h" 标签 (静态), 车速动态 ---
  // fix27 美化01/02: PF_2 小写字形呈小型大写且墨顶 y142 被车速值框
  // (110,107,76,38 底 y145) 擦掉上半, 实渲像 "KM/H" 残字; 改 CJK_12
  // 真小写 (33px), 顶 y146 在值框之下、档位标签 y168 之上, 中心 x148 不变。
  drawCjkSpr(148 - cjkStrWidth("km/h", FONT_CJK_12) / 2, 146, "km/h",
             FONT_CJK_12, TFT_WHITE);
  // --- 左下水温: "COOLANT" 标签 + 蓝->青静态渐变条 + "°C" ---
  // 渐变条 x22-79、y186-196 (原图实测为蓝->青/蓝绿静态渐变, 非蓝->红):
  // x22 (90,130,218) -> x79 (55,172,181), 逐列插值。
  s_arc2CoolPx = -1;  // 动态填充在 vbArc2CoolBar (fix10 联动)
  vbArc2CoolBar();
  // fix19: COOLANT 英文改中文"水温" (CJK_12, 与全页中文统一), 同左缘同色。
  drawCjkSpr(22, 172, "水温", FONT_CJK_12, VB_RGB(120, 140, 180));
  drawCjkSpr(104, 186, "°C", FONT_CJK_12, TFT_WHITE);
  // --- 右下油门踏板: 标签 (数值动态, 含 "%", 不再单独画 "%") ---
  drawCjkSpr(232, 176, "油门踏板", FONT_CJK_12, TFT_WHITE);
  // --- 中间档位 (fix14 用户令: 水温与油门踏板中间空位加档位):
  // 标签 CJK_12 居中 x160 (y166-178, km/h 下方); 字母动态 PF_4 居中
  // (160,193), 值框 (140,180,40,26) 底缘 y206 在底栏线 y207 之上,
  // 左不碰水温 °C (止 x116)、右不碰踏板标签 (起 x232)。---
  drawCjkSpr(160 - cjkStrWidth("档位", FONT_CJK_12) / 2, 168, "档位",
             FONT_CJK_12, TFT_WHITE);
  s_arc2FillK = -1;
}

static void vbArc2Dynamic() {
  char b[16];
  // --- 顶部: GPS 时间 (左上 PF_4, 裸字, 无顶栏) ---
  vbTimeStr(b, sizeof b);
  pdVal(VB_S_ARC2_TIME, 8, 6, 76, 28, b, TFT_WHITE, C_BG, PF_4, TL_DATUM);
  // --- 顶部: 座舱温度 (右上 PF_2, 裸字; 标签在静态画, 右缘 x290, "°C" 在 x292) ---
  // DS18B20 值 (g_vd.cabinTemp/cabinValid), 不是 OBD PID (无 P_CABIN);
  // 写法与 Round 页一致 (有效 %.0f, 无效 "--")。
  if (g_vd.cabinValid) snprintf(b, sizeof b, "%.0f", (double)g_vd.cabinTemp);
  else snprintf(b, sizeof b, "--");
  pdVal(VB_S_ARC2_CABIN, 272, 8, 18, 18, b, g_vd.cabinValid ? TFT_WHITE : C_DIM, C_BG, PF_2, TR_DATUM);  // fix22 无数据灰
  // --- 转速弧带 (delta 更新) ---
  vbArc2RpmBar();
  vbArc2CoolBar();
  // --- 中央大车速 (km/h, 原图中心 (148,131); fix13 按速度变色, 同 Arc 页分档) ---
  vbPidStr(P_SPEED, "%.0f", b, sizeof b);
  pdVal(VB_S_ARC2_SPD, 110, 107, 76, 38, b, vbSpeedColor(), C_BG, PF_6, MC_DATUM);  // fix19 框高48->38
  // fix30 标签遮盖: PF_6 字形高约48px, MC 居中后字形背景填到
  // y≈150, 擦掉下方 km/h 的 k/h 上伸部 (实渲 km/h 像 km/n)。
  // 车速重画后把标签画回上层 (位置/字体/颜色不变)。
  drawCjkSpr(148 - cjkStrWidth("km/h", FONT_CJK_12) / 2, 146, "km/h",
             FONT_CJK_12, TFT_WHITE);
  // --- RPM 数字框 (琥珀色数字, 原图框内; fix19 PF_2 放大 PF_4,
  // 值框 y131..157 在框 118..160 内) ---
  vbPidStr(P_RPM, "%.0f", b, sizeof b);
  pdVal(VB_S_ARC2_RPM, 191, 131, 56, 26, b, b[0]=='-' ? C_DIM : VB_AMBER, C_BG, PF_4, MC_DATUM);  // fix22 无数据灰  // PF_FS18 四位溢出框, PF_4 放大一档且合框
  // --- 左下水温: 值 (渐变条为静态, 不随水温变) ---
  vbPidStr(P_COOLANT, "%.0f", b, sizeof b);
  pdVal(VB_S_ARC2_COOL, 84, 184, 20, 18, b, b[0]=='-' ? C_DIM : TFT_WHITE, C_BG, PF_2, TL_DATUM);  // fix22
  // --- 右下油门踏板 (自检无演示源, 与 Arc 页一致显示 "--"; 橙色, 含 "%") ---
  vbPidStr(P_PEDAL, "%.0f%%", b, sizeof b);
  pdVal(VB_S_ARC2_PEDAL, 250, 186, 32, 18, b, b[0]=='-' ? C_DIM : VB_AMBER, C_BG, PF_2, MC_DATUM);  // fix22 无数据灰
  // --- 中间档位 (fix14: 0x41F 解码 P/R/N/D/L, 颜色与 Arc 原页一致
  // P红/R橙/N绿/D蓝/L白; 2 秒内未听到 0x41F 或 gear<0 显 "--" 灰, 不空白。
  // 走 pdVal 槽: 缓存含文本+颜色, 整页重建 force 时 drawPage 已 pdValReset,
  // 档位未变也必重画, 无 fix12 同病。) ---
  {
    char gsBuf[8];
    const char* gs = "--";
    uint16_t gearCol = C_DIM;
    if (canbusHeard(0x41F) && g_bc.gear >= 0) {
      gs = canbusGearStr(g_bc.gear);
      switch (gs[0]) {
        case 'P': gearCol = VB_RGB(255, 60, 50); break;
        case 'R': gearCol = VB_RGB(255, 150, 30); break;
        case 'N': gearCol = VB_RGB(60, 230, 90); break;
        case 'D': gearCol = VB_RGB(70, 160, 255); break;
        case 'L': gearCol = TFT_WHITE; break;
        default: gearCol = C_DIM; break;
      }
    }
    pdVal(VB_S_ARC2_GEAR, 140, 180, 40, 26, gs, gearCol, C_BG, PF_4, MC_DATUM);
  }
}

// ============================================================
// 第 3 张: 车辆健康监测 (page5)
// 3x3 卡片 (100x48, x=6/110/214, y=44/96/148); 顶栏分隔线 y=40;
// 第 1 行水温/进气温度/MAF, 第 2 行 MAP/燃油轨压/电压,
// 第 3 行 DTC/ECU/通信 (状态文字卡, 值居中)。
// ============================================================
struct VbNumCard {
  const char* label;
  PidIdx pid;  // isGear=true 时不用 (档位非 PID, 走 canbus 0x41F)
  const char* fmt;
  const char* unit;
  VbSlot slot;
  void (*icon)(int, int, uint16_t);
  uint16_t iconColor;
  bool isGear = false;  // 档位卡: 值取 0x41F 解码, 非 PID
};

static const VbNumCard kVbNumCards[6] = {
    {"水温", P_COOLANT, "%.0f", "°C", VB_S_H_WATER, vbIconTherm, VB_CYAN},
    {"进气温度", P_INTAKE_T, "%.0f", "°C", VB_S_H_INTAKE, vbIconTherm, VB_CYAN},
    {"MAF", P_MAF, "%.1f", "g/s", VB_S_H_MAF, vbIconWind, TFT_WHITE},
    // fix4 2026-12-11 用户令: 氧传感器 B1 死格 (P_O2B1 恒 --) 换档位;
    // 空燃比死格 (P_LAMBDA 恒 --) 换油门踏板。
    // 标签/单位/数据源一起换, 卡片位置/尺寸/图标/字体不动。
    {"档位", P_O2B1, "%.2f", "", VB_S_H_GEAR, vbIconGauge, TFT_WHITE, true},
    {"油门踏板", P_PEDAL, "%.0f", "%", VB_S_H_PEDAL, vbIconEngine, TFT_WHITE},
    {"电压", P_VOLT, "%.1f", "V", VB_S_H_VOLT, vbIconBatt, TFT_WHITE},  // 2026-12-07: 单位 "v"->"V" (与底栏 "13.1V" 一致)
};

// 状态卡手动缓存 (值 + 颜色, 变了才擦该卡值区重画)。
static char s_hStatusTxt[3][16];
static uint16_t s_hStatusColor[3];
static bool s_hStatusInit = false;

static void vbHealthStatusText(int card, int x, int y, const char* txt, uint16_t color) {
  TFT_eSPI& tft = uiTft();
  if (s_hStatusInit && strcmp(txt, s_hStatusTxt[card]) == 0 &&
      color == s_hStatusColor[card])
    return;
  tft.fillRect(x + 2, y + 24, 96, 18, VB_CARD);
  int tw = cjkStrWidth(txt, FONT_CJK_16);
  // 50 号第二阶段 step 2：状态值改灰度 16px；advance 与 1-bit 16px 一致，居中不变；
  // 先 fillRect(VB_CARD) 恢复背景再画，灰度不二次混合；只在文本/颜色变化时画。
  drawCjkSprGray4(x + 2 + (96 - tw) / 2, y + 24, txt, uiGray4Font16(), color);
  strncpy(s_hStatusTxt[card], txt, sizeof s_hStatusTxt[card] - 1);
  s_hStatusTxt[card][sizeof s_hStatusTxt[card] - 1] = 0;
  s_hStatusColor[card] = color;
  s_hStatusInit = true;
}

static void vbHealthStatic() {
  TFT_eSPI& tft = uiTft();
  vbIconCar(6, 8);
  // 50 号第二阶段 step 2：标题改灰度 16px，同坐标 (52,8)；静态只在入页 force 时画。
  drawCjkSprGray4(52, 8, "车辆健康监控", uiGray4Font16(), TFT_WHITE);
  tft.drawLine(0, 40, 320, 40, VB_DIV);
  const int xs[3] = {6, 110, 214};
  const int ys[3] = {44, 96, 148};
  for (int i = 0; i < 6; i++) {
    int x = xs[i % 3], y = ys[i / 3];
    const VbNumCard& c = kVbNumCards[i];
    tft.fillRoundRect(x, y, 100, 48, 7, VB_CARD);
    tft.drawRoundRect(x, y, 100, 48, 7, VB_CARD_EDGE);
    c.icon(x + 8, y + 7, c.iconColor);
    c.icon(x + 9, y + 7, c.iconColor);  // fix19: 错 1px 双画统一 2px 线宽
    drawCjkSpr(x + 34, y + 6, c.label, FONT_CJK_12, TFT_WHITE);
    // 单位静态贴右缘; 数值 pdVal 右对齐到单位左侧 (单位宽动态量, 见下)。
    // 2026-12-07: PF_1 (font1) 按字节画 UTF-8, "°" (0xC2 0xB0) 会画出两格
    // GLCD 乱码 ("91 ▒C"); 改走 CJK 12px (字库内含 °, 基线已修), 8px->12px。
    { int uw12 = cjkStrWidth(c.unit, FONT_CJK_12);
      drawCjkSpr(x + 100 - 6 - uw12, y + 24, c.unit, FONT_CJK_12, TFT_WHITE); }
  }
  // 第 3 行状态卡: 图标 + 标签 (值动态, 缓存绘制)。
  const char* labels[3] = {"DTC故障码", "MIL故障灯", "通信状态"};  // fix19: ECU状态改 MIL 故障灯 (与有存码并排不误读)
  for (int i = 0; i < 3; i++) {
    int x = xs[i], y = ys[2];
    tft.fillRoundRect(x, y, 100, 48, 7, VB_CARD);
    tft.drawRoundRect(x, y, 100, 48, 7, VB_CARD_EDGE);
    if (i == 0) vbIconWarn(x + 8, y + 7);
    else if (i == 1) vbIconCheck(x + 8, y + 7);
    else vbIconSignal(x + 8, y + 7);
    drawCjkSpr(x + 34, y + 6, labels[i], FONT_CJK_12, TFT_WHITE);
  }
  s_hStatusInit = false;
  s_hStatusTxt[0][0] = 0; s_hStatusTxt[1][0] = 0; s_hStatusTxt[2][0] = 0;
}

static void vbHealthDynamic() {
  const int xs[3] = {6, 110, 214};
  const int ys[3] = {44, 96, 148};
  char b[16];
  for (int i = 0; i < 6; i++) {
    int x = xs[i % 3], y = ys[i / 3];
    const VbNumCard& c = kVbNumCards[i];
    if (c.isGear) {
      // 档位卡 (fix4): 0x41F 解码值 P/R/N/D/L, 2 秒内未听到或 gear<0 时显 "--"。
      const char* gs = "--";
      if (canbusHeard(0x41F) && g_bc.gear >= 0) gs = canbusGearStr(g_bc.gear);
      snprintf(b, sizeof b, "%s", gs);
    } else {
      vbPidStr(c.pid, c.fmt, b, sizeof b);
    }
    int uw = cjkStrWidth(c.unit, FONT_CJK_12);  // 2026-12-07: 与静态单位同口径 (CJK 12px)
    int rx = x + 100 - 6 - uw - 3;  // 数值右缘 (单位左侧留 3px)
    pdVal(c.slot, rx - 70, y + 20, 70, 26, b, TFT_WHITE, VB_CARD, PF_4, MR_DATUM);
  }
  // DTC: 只有 Mode 03 读取成功且完整才按码数定性; 失败/不完整 -> "未知"。
  // (读取失败绝不能显示成"无故障"。)
  // 2026-12-11 fix3 MIL 门控: 故障红字只按 PID 0x01 byte A bit7 (obdMilOn())。
  // MIL 位 0 但有存码时显"有存码"白字 (不报警、不亮红); 码数只在诊断页显示。
  const int y3 = ys[2];
  // fix30: 旧故障码新鲜度门 (与 GT7 图标/清码同口径 60s):
  // 超过 60s 未成功重读的码集只显"未知", 不拿旧码定性。
  if (g_vd.dtcReadOk && !g_vd.dtcIncomplete &&
      (uint32_t)(millis() - g_vd.dtcReadMs) < 60000) {
    if (g_vd.dtcCount == 0)
      vbHealthStatusText(0, xs[0], y3, "无故障", TFT_WHITE);
    else if (obdMilOn()) {
      snprintf(b, sizeof b, "%u 个故障", g_vd.dtcCount);
      vbHealthStatusText(0, xs[0], y3, b, TFT_RED);
    } else {
      vbHealthStatusText(0, xs[0], y3, "有存码", TFT_WHITE);
    }
  } else {
    vbHealthStatusText(0, xs[0], y3, "未知", C_AMBER);
  }
  // MIL 故障灯 (fix19): 只按 PID 0x01 bit7 (obdMilOn); P_MIL 无效显"未知",
  // 不凭连接状态猜未亮。有存码但 MIL 未亮时与左卡"有存码"并排语义自洽。
  if (!obdPidValid(P_MIL)) vbHealthStatusText(1, xs[1], y3, "未知", C_AMBER);
  else if (obdMilOn()) vbHealthStatusText(1, xs[1], y3, "亮起", TFT_RED);
  else vbHealthStatusText(1, xs[1], y3, "未亮", TFT_WHITE);
  // 通信状态: linked = 最近 2 秒内收到响应, 超时 -> "离线"。
  if (g_vd.linked) vbHealthStatusText(2, xs[2], y3, "正常", TFT_WHITE);
  else vbHealthStatusText(2, xs[2], y3, "离线", TFT_RED);
}

// ============================================================
// fix25 GPS 全信息页 (用户确认主图 gps-all-main + 轨迹右下小指南针):
// 左轨迹小图 (实时轨迹, 等比例缩放, 起点灰/当前绿, 右下指南针;
// fix25b 停车位置取消, 轨迹框放大占满左栏); 右 GPS 车速 + OBD 对照 +
// 航向/海拔/经纬度;
// 状态卡定位类型 2D/3D + 卫星用/见 + GPS/北斗分星座用星 + HDOP 精度 +
// 每星 SNR 信号柱; 顶栏时间源 GPS/网络。全部真实数据, 无数据显 --。
// ============================================================
static char s_gTxtCache[10][40];
static uint16_t s_gTxtCol[10];
static bool s_gTxtInit = false;
static uint32_t s_gPageGen = 0;  // 入页代次: 状态卡手动缓存失效用
static uint32_t s_gTrackSig = 0;
static bool s_gTrackInit = false;
static int s_gCompassBucket = -999;  // -1=低速灰停北, >=0=航向/3 度桶

// 混排绘制 (fix25 SHOT 实测): CJK 字库拉丁字形右半残缺 (GPS 像 CFS、
// OBD 像 CBC), ASCII 段改 FreeSans (pdText), 中文段仍 CJK 字库。
static PdFont vbGpsAsciiFont(const CjkFont& f) {
  return f.size <= 9 ? PF_1 : f.size <= 12 ? PF_FS9 : PF_FS12;
}
static int vbGpsMixedWidth(const char* txt, const CjkFont& font) {
  int w = 0;
  const char* p = txt;
  while (*p) {
    bool ascii = (unsigned char)*p < 0x80;
    const char* q = p;
    while (*q && (((unsigned char)*q < 0x80) == ascii)) q++;
    char run[48];
    size_t n = (size_t)(q - p);
    if (n >= sizeof run) n = sizeof run - 1;
    memcpy(run, p, n);
    run[n] = 0;
    w += ascii ? pdTextWidth(run, vbGpsAsciiFont(font))
               : cjkStrWidth(run, font);
    p = q;
  }
  return w;
}
static void vbGpsDrawMixed(int x, int y, const char* txt,
                           const CjkFont& font, uint16_t color) {
  int cx = x;
  const char* p = txt;
  while (*p) {
    bool ascii = (unsigned char)*p < 0x80;
    const char* q = p;
    while (*q && (((unsigned char)*q < 0x80) == ascii)) q++;
    char run[48];
    size_t n = (size_t)(q - p);
    if (n >= sizeof run) n = sizeof run - 1;
    memcpy(run, p, n);
    run[n] = 0;
    if (ascii) {
      // FreeSans TL 锚点比 CJK 顶边低约 2px, 上提对齐中文段
      int dy = font.size <= 9 ? 0 : -2;
      pdText(cx, y + dy, run, color, vbGpsAsciiFont(font), TL_DATUM);
      cx += pdTextWidth(run, vbGpsAsciiFont(font));
    } else {
      drawCjkSpr(cx, y, run, font, color);
      cx += cjkStrWidth(run, font);
    }
    p = q;
  }
}

// 通用文本缓存绘制: slot 区分区域, 文本/颜色未变不重画 (fix12 教训:
// 静态重画时 s_gTxtInit=false 强制失效)。
static void vbGpsText(int slot, int x, int y, int w, int h, const char* txt,
                      const CjkFont& font, uint16_t color, uint16_t bg,
                      bool rightAlign) {
  if (s_gTxtInit && strcmp(txt, s_gTxtCache[slot]) == 0 &&
      color == s_gTxtCol[slot])
    return;
  TFT_eSPI& tft = uiTft();
  tft.fillRect(x, y, w, h, bg);
  int tx = rightAlign ? x + w - vbGpsMixedWidth(txt, font) : x;
  vbGpsDrawMixed(tx, y + (h - font.size) / 2, txt, font, color);
  strncpy(s_gTxtCache[slot], txt, sizeof s_gTxtCache[slot] - 1);
  s_gTxtCache[slot][sizeof s_gTxtCache[slot] - 1] = 0;
  s_gTxtCol[slot] = color;
  s_gTxtInit = true;
}

static const char* vbDir8(float deg) {
  static const char* kDir[8] = {"北", "东北", "东", "东南",
                                "南", "西南", "西", "西北"};
  int idx = (int)((deg + 22.5f) / 45.0f) % 8;
  if (idx < 0) idx += 8;
  return kDir[idx];
}

// 轨迹小图 + 右下小指南针。包围盒含轨迹点/当前位置, 经度按
// cos(纬度) 修正后等比例 fit (开得远自动缩小, 纵横比不变)。
static void vbGpsTrackMap(bool courseValid, float courseDeg) {
  TFT_eSPI& tft = uiTft();
  const int bx = 6, by = 26, bw = 122, bh = 140;  // fix25b 停车卡取消后放大
  const int px0 = bx + 5, px1 = bx + bw - 5;    // 绘图区 x 11..123
  const int py0 = by + 14, py1 = by + bh - 5;   // 绘图区 y 40..161
  bool hasCur = g_vd.gpsFix && g_vd.gpsLat != 0;
  // 签名: 点数 + 当前坐标量化 + 定位状态, 变了才重画整图
  uint32_t sig = (uint32_t)g_trackN * 2654435761u;
  if (hasCur) sig ^= (uint32_t)(g_vd.gpsLat * 100000.0) * 97u ^
                     (uint32_t)(g_vd.gpsLon * 100000.0);
  int bucket = courseValid ? (int)(courseDeg / 3.0f) : -1;
  bool trackChanged = !s_gTrackInit || sig != s_gTrackSig;
  if (!trackChanged && bucket == s_gCompassBucket) return;
  if (trackChanged) {
    s_gTrackSig = sig;
    s_gTrackInit = true;
    tft.fillRoundRect(bx, by, bw, bh, 4, EXT_CARD);
    tft.drawRoundRect(bx, by, bw, bh, 4, EXT_LINE);
    for (int gx = bx + 20; gx < bx + bw - 4; gx += 20)
      tft.drawLine(gx, by + 3, gx, by + bh - 3, VB_RGB(18, 42, 56));
    for (int gy = by + 18; gy < by + bh - 4; gy += 18)
      tft.drawLine(bx + 3, gy, bx + bw - 3, gy, VB_RGB(18, 42, 56));
    drawCjkSpr(bx + 5, by + 3, "轨迹", FONT_CJK_9, EXT_LABEL);
    // 包围盒
    double minLat = 1e9, maxLat = -1e9, minLon = 1e9, maxLon = -1e9;
    int nPts = 0;
    auto grow = [&](double la, double lo) {
      if (la < minLat) minLat = la;
      if (la > maxLat) maxLat = la;
      if (lo < minLon) minLon = lo;
      if (lo > maxLon) maxLon = lo;
      nPts++;
    };
    if (g_track) for (int i = 0; i < g_trackN; i++) grow(g_track[i].lat, g_track[i].lon);
    if (hasCur) grow(g_vd.gpsLat, g_vd.gpsLon);
    if (nPts == 0) {
      drawCjkSpr(bx + bw / 2 - cjkStrWidth("--", FONT_CJK_16) / 2,
                 by + bh / 2 - 8, "--", FONT_CJK_16, EXT_DIM);
    } else {
      double midLat = (minLat + maxLat) / 2.0;
      double cosLat = cos(midLat * M_PI / 180.0);
      if (cosLat < 0.2) cosLat = 0.2;
      double spanLat = maxLat - minLat;
      double spanLon = (maxLon - minLon) * cosLat;
      // 最小跨度约 55m, 防单点/停车漂移把图放大到抖动
      if (spanLat < 0.0005) spanLat = 0.0005;
      if (spanLon < 0.0005) spanLon = 0.0005;
      double scale = fmin((px1 - px0) / spanLon, (py1 - py0) / spanLat);
      double cLat = midLat, cLon = (minLon + maxLon) / 2.0;
      auto proj = [&](double la, double lo, int& x, int& y) {
        x = (px0 + px1) / 2 + (int)((lo - cLon) * cosLat * scale);
        y = (py0 + py1) / 2 - (int)((la - cLat) * scale);
        if (x < px0) x = px0;
        if (x > px1) x = px1;
        if (y < py0) y = py0;
        if (y > py1) y = py1;
      };
      int x, y, px = -1, py = -1;
      if (g_track) {
        for (int i = 0; i < g_trackN; i++) {
          proj(g_track[i].lat, g_track[i].lon, x, y);
          if (px >= 0) {  // fix25b 发光感: 暗青晕染 + 亮芯
            tft.drawLine(px, py + 1, x, y + 1, VB_RGB(10, 70, 90));
            tft.drawLine(px + 1, py, x + 1, y, VB_RGB(10, 70, 90));
            tft.drawLine(px, py, x, y, EXT_CYAN);
          }
          px = x; py = y;
        }
        if (g_trackN > 0) {  // 起点灰点
          proj(g_track[0].lat, g_track[0].lon, x, y);
          tft.fillCircle(x, y, 3, EXT_LABEL);
        }
        if (!hasCur && g_trackN > 0) {  // 无当前定位: 末点作轨迹终点
          proj(g_track[g_trackN - 1].lat, g_track[g_trackN - 1].lon, x, y);
          tft.fillCircle(x, y, 3, EXT_CYAN);
        }
      }
      if (hasCur) {  // 当前位置绿点
        proj(g_vd.gpsLat, g_vd.gpsLon, x, y);
        if (px >= 0 && g_trackN > 0) tft.drawLine(px, py, x, y, EXT_CYAN);
        tft.drawCircle(x, y, 7, VB_RGB(20, 90, 40));  // 当前点光晕
        tft.fillCircle(x, y, 4, EXT_GREEN);
        tft.drawCircle(x, y, 4, EXT_BG);
      }
    }
  }
  // 右下小指南针: 圆盘 + 北字 + 红白指针随航向转; 低速无航向灰停北。
  {
    const int cx = bx + bw - 17, cy = by + bh - 17, r = 14;
    tft.fillCircle(cx, cy, r, VB_RGB(10, 20, 28));
    tft.drawCircle(cx, cy, r, EXT_LINE);
    tft.drawCircle(cx, cy, r - 3, VB_RGB(24, 48, 64));  // fix25b 内圈质感
    for (int k = 0; k < 4; k++) {  // 四向刻度
      float a = k * (float)M_PI / 2.0f;
      tft.drawLine(cx + (int)((r - 2) * sinf(a)), cy - (int)((r - 2) * cosf(a)),
                   cx + (int)(r * sinf(a)), cy - (int)(r * cosf(a)), EXT_LABEL);
    }
    drawCjkSpr(cx - cjkStrWidth("北", FONT_CJK_9) / 2, cy - r + 1, "北",
               FONT_CJK_9, courseValid ? EXT_LABEL : EXT_DIM);
    float deg = courseValid ? courseDeg : 0.0f;
    float th = deg * (float)M_PI / 180.0f;
    float sx = sinf(th), sy = -cosf(th);
    float qx = cosf(th), qy = sinf(th);
    int ny = cy + 2;  // 针心下移, 不压盘顶北字
    int tipX = cx + (int)(6 * sx), tipY = ny + (int)(6 * sy);
    int tailX = cx - (int)(6 * sx), tailY = ny - (int)(6 * sy);
    int lX = cx + (int)(3 * qx), lY = ny + (int)(3 * qy);
    int rX = cx - (int)(3 * qx), rY = ny - (int)(3 * qy);
    tft.fillTriangle(tipX, tipY, lX, lY, rX, rY,
                     courseValid ? EXT_RED : EXT_DIM);
    tft.fillTriangle(tailX, tailY, lX, lY, rX, rY,
                     courseValid ? TFT_WHITE : EXT_LINE);
    tft.fillCircle(cx, ny, 1, EXT_BG);
    s_gCompassBucket = bucket;
  }
}

static void vbGpsStatic() {
  TFT_eSPI& tft = uiTft();
  extTitleBar("定位");
  // 标题 GPS 用 FreeSans (灰度字库拉丁残缺), 定位二字右移避让
  uiTft().fillRect(14, 2, 70, 20, EXT_BG);
  pdText(14, 3, "GPS", TFT_WHITE, PF_FS12, TL_DATUM);
  drawCjkSprGray4(14 + pdTextWidth("GPS", PF_FS12) + 2, 4, "定位",
                  uiGray4Font16(), TFT_WHITE);
  drawCjkSpr(176, 6, "时间源", FONT_CJK_12, EXT_LABEL);
  // 右侧标签 + 分隔线 + 单位
  vbGpsDrawMixed(140, 24, "GPS车速", FONT_CJK_12, EXT_LABEL);
  vbGpsDrawMixed(198, 64, "km/h", FONT_CJK_12, EXT_LABEL);
  const char* rows[4] = {"航向", "海拔", "纬度", "经度"};
  for (int i = 0; i < 4; i++) {
    int y = 84 + i * 21;
    drawCjkSpr(140, y, rows[i], FONT_CJK_12, EXT_LABEL);
    tft.drawLine(140, y + 16, 312, y + 16, EXT_LINE);
  }
  // 状态卡
  tft.fillRoundRect(6, 170, 308, 32, 5, EXT_CARD);
  tft.drawRoundRect(6, 170, 308, 32, 5, EXT_LINE);  // fix25b 状态卡描边
  tft.drawLine(104, 174, 104, 198, EXT_LINE);
  tft.drawLine(204, 174, 204, 198, EXT_LINE);
  drawCjkSpr(12, 173, "定位状态", FONT_CJK_9, EXT_LABEL);
  vbGpsDrawMixed(208, 173, "精度 HDOP", FONT_CJK_9, EXT_LABEL);
  // 缓存全失效 (fix12 教训)
  s_gTxtInit = false;
  s_gPageGen++;
  for (auto& t : s_gTxtCache) t[0] = 0;
  s_gTrackInit = false;
  s_gCompassBucket = -999;
}

static void vbGpsDynamic() {
  TFT_eSPI& tft = uiTft();
  char b[40];
  bool fresh = (uint32_t)(millis() - g_vd.gpsLastMs) <= 5000;
  // 时间源 (顶栏): 1=GPS 2=网络 0=无
  if (g_vd.clkSource == 1)
    vbGpsText(0, 214, 4, 36, 16, "GPS", FONT_CJK_12, EXT_GREEN, EXT_BG, false);
  else if (g_vd.clkSource == 2)
    vbGpsText(0, 214, 4, 36, 16, "网络", FONT_CJK_12, EXT_CYAN, EXT_BG, false);
  else
    vbGpsText(0, 214, 4, 36, 16, "--", FONT_CJK_12, EXT_DIM, EXT_BG, false);
  // 航向门控: 有定位 + 航向有效 + GPS 车速 >=5km/h (低速指南针灰停北)
  bool cv = g_vd.gpsFix && g_vd.gpsCourseValid && g_vd.gpsSpeed >= 5.0f;
  vbGpsTrackMap(cv, cv ? g_vd.gpsCourse : 0.0f);
  // GPS 车速 (自检取演示车速, 其余 GPS 字段不编造)
  bool spdOk = false;
  float spdV = 0;
  if (g_selfTest) {
    float dSpeed = 0;
    if (uiSelfTestDemo(NULL, &dSpeed, NULL, NULL, NULL, NULL, NULL, NULL, NULL,
                       NULL, NULL, NULL, NULL)) { spdV = dSpeed; spdOk = true; }
  } else if (g_vd.gpsFix) { spdV = g_vd.gpsSpeed; spdOk = true; }
  if (spdOk) snprintf(b, sizeof b, "%.0f", (double)spdV);
  else snprintf(b, sizeof b, "--");
  uint16_t spdCol = EXT_DIM;
  if (spdOk) {
    int s = (int)(spdV + 0.5f);
    spdCol = s <= 50 ? TFT_WHITE : s <= 80 ? EXT_GREEN
             : s <= 110 ? EXT_ORANGE : EXT_RED;
  }
  pdVal(VB_S_G_SPD, 138, 46, 58, 32, b, spdCol, EXT_BG, PF_6, ML_DATUM);
  // PF_6 字形背景高过值框, 会清掉上方标签下半 (SHOT 实测), 每帧补画标签
  vbGpsDrawMixed(140, 24, "GPS车速", FONT_CJK_12, EXT_LABEL);
  // OBD 车速对照 + 差值 (GPS-OBD, 两者都有才算差)
  float obdV = 0;
  bool obdOk = vbDemoPidValue(P_SPEED, &obdV) || obdPidValid(P_SPEED);
  if (obdOk && !g_selfTest) obdV = obdPidValue(P_SPEED);
  if (obdOk) snprintf(b, sizeof b, "OBD %.0f", (double)obdV);
  else snprintf(b, sizeof b, "OBD --");
  vbGpsText(3, 238, 36, 74, 16, b, FONT_CJK_12,
            obdOk ? TFT_WHITE : EXT_DIM, EXT_BG, false);
  if (spdOk && obdOk)
    snprintf(b, sizeof b, "差 %+.0f", (double)(spdV - obdV));
  else
    snprintf(b, sizeof b, "差 --");
  vbGpsText(4, 244, 54, 68, 16, b, FONT_CJK_12,
            (spdOk && obdOk) ? EXT_AMBER : EXT_DIM, EXT_BG, false);
  // 右侧四行值
  if (cv) snprintf(b, sizeof b, "%s %.0f°", vbDir8(g_vd.gpsCourse),
                   (double)g_vd.gpsCourse);
  else snprintf(b, sizeof b, "--");
  vbGpsText(5, 196, 82, 116, 18, b, FONT_CJK_16,
            cv ? TFT_WHITE : EXT_DIM, EXT_BG, true);
  if (g_vd.gpsFix) snprintf(b, sizeof b, "%.1f m", (double)g_vd.gpsAlt);
  else snprintf(b, sizeof b, "--");
  vbGpsText(6, 196, 103, 116, 18, b, FONT_CJK_16,
            g_vd.gpsFix ? TFT_WHITE : EXT_DIM, EXT_BG, true);
  if (g_vd.gpsFix)
    snprintf(b, sizeof b, "%s%.4f°", g_vd.gpsLat >= 0 ? "北" : "南",
             fabs(g_vd.gpsLat));
  else snprintf(b, sizeof b, "--");
  vbGpsText(7, 196, 124, 116, 18, b, FONT_CJK_16,
            g_vd.gpsFix ? TFT_WHITE : EXT_DIM, EXT_BG, true);
  if (g_vd.gpsFix)
    snprintf(b, sizeof b, "%s%.4f°", g_vd.gpsLon >= 0 ? "东" : "西",
             fabs(g_vd.gpsLon));
  else snprintf(b, sizeof b, "--");
  vbGpsText(8, 196, 145, 116, 18, b, FONT_CJK_16,
            g_vd.gpsFix ? TFT_WHITE : EXT_DIM, EXT_BG, true);
  // 状态卡: 定位状态+类型 / 卫星用见+分星座 / HDOP+信号柱
  if (g_vd.gpsFix && g_vd.gpsFixTypeValid && g_vd.gpsFixType >= 2)
    snprintf(b, sizeof b, "定位正常 · %uD", g_vd.gpsFixType);
  else if (g_vd.gpsFix)
    snprintf(b, sizeof b, "定位正常");
  else
    snprintf(b, sizeof b, "未定位");
  vbGpsText(9, 12, 185, 92, 16, b, FONT_CJK_12,
            g_vd.gpsFix ? EXT_GREEN : EXT_AMBER, EXT_CARD, false);
  // 卫星用/见标签行 + 分星座用星值行 (槽位复用: 标签/值各一槽不够,
  // 用静态区手动缓存字符串比较)
  {
    static char s_satsLabel[32] = "";
    static char s_constTxt[32] = "";
    static uint32_t s_satsGen = 0;
    bool s_satsInit = (s_satsGen == s_gPageGen);
    char lab[32], con[32];
    if (fresh) snprintf(lab, sizeof lab, "卫星 用/见 %u/%u", g_vd.gpsSats,
                        g_vd.gpsSatsInView);
    else snprintf(lab, sizeof lab, "卫星 用/见 --");
    if (fresh && g_vd.gpsUsedConstValid)
      snprintf(con, sizeof con, "GPS%u·北斗%u", g_vd.gpsUsedGps,
               g_vd.gpsUsedBds);
    else
      snprintf(con, sizeof con, "GPS--·北斗--");
    if (!s_satsInit || strcmp(lab, s_satsLabel) != 0) {
      tft.fillRect(108, 172, 96, 12, EXT_CARD);
      vbGpsDrawMixed(108, 173, lab, FONT_CJK_9, EXT_LABEL);
      strncpy(s_satsLabel, lab, sizeof s_satsLabel - 1);
      s_satsLabel[sizeof s_satsLabel - 1] = 0;
    }
    if (!s_satsInit || strcmp(con, s_constTxt) != 0) {
      tft.fillRect(108, 185, 96, 16, EXT_CARD);
      vbGpsDrawMixed(108, 187, con, FONT_CJK_12,
                 (fresh && g_vd.gpsUsedConstValid) ? TFT_WHITE : EXT_DIM);
      strncpy(s_constTxt, con, sizeof s_constTxt - 1);
      s_constTxt[sizeof s_constTxt - 1] = 0;
    }
    s_satsGen = s_gPageGen;
  }
  {
    static char s_hdopTxt[24] = "";
    static uint8_t s_barsCache[8] = {0xFF};
    static uint32_t s_hdopGen = 0;
    bool s_hdopInit = (s_hdopGen == s_gPageGen);
    char hd[24];
    uint16_t hdCol = EXT_DIM;
    if (g_vd.gpsFix && g_vd.gpsHdopValid) {
      const char* grade = g_vd.gpsHdop <= 1.0f ? "优"
                          : g_vd.gpsHdop <= 2.0f ? "良"
                          : g_vd.gpsHdop <= 5.0f ? "一般" : "差";
      hdCol = g_vd.gpsHdop <= 2.0f ? EXT_GREEN
              : g_vd.gpsHdop <= 5.0f ? EXT_AMBER : EXT_RED;
      snprintf(hd, sizeof hd, "%.1f %s", (double)g_vd.gpsHdop, grade);
    } else snprintf(hd, sizeof hd, "--");
    if (!s_hdopInit || strcmp(hd, s_hdopTxt) != 0) {
      tft.fillRect(208, 185, 52, 16, EXT_CARD);
      vbGpsDrawMixed(208, 187, hd, FONT_CJK_12, hdCol);
      strncpy(s_hdopTxt, hd, sizeof s_hdopTxt - 1);
      s_hdopTxt[sizeof s_hdopTxt - 1] = 0;
    }
    // 每星 SNR 信号柱 (降序前 8, 高度按 SNR/45, 色分档同旧信号格)
    uint8_t bars[8] = {0};
    if (fresh) memcpy(bars, g_vd.gpsSnrBars, sizeof bars);
    if (!s_hdopInit || memcmp(bars, s_barsCache, sizeof bars) != 0) {
      memcpy(s_barsCache, bars, sizeof bars);
      tft.fillRect(262, 184, 48, 16, EXT_CARD);
      for (int i = 0; i < 8; i++) {
        int v = bars[i];
        int h = v > 0 ? 2 + v * 14 / 45 : 3;
        if (h > 16) h = 16;
        uint16_t col = v >= 35 ? EXT_GREEN : v >= 25 ? EXT_AMBER
                       : v > 0 ? EXT_RED : EXT_LINE;
        tft.fillRect(262 + i * 6, 200 - h, 4, h, col);
        if (h > 4) tft.fillRect(262 + i * 6, 200 - h, 4, 2, TFT_WHITE);  // 柱顶高光
      }
    }
    s_hdopGen = s_gPageGen;
  }
  s_gTxtInit = true;
}


// ============================================================
// 分发
// ============================================================

// ============================================================
// fix9 新增转速页 (顶部直线渐变转速条 + 左大车速 + 右头像上下占满);
// fix10 HUD 主页已删。头像四档联动转速:
// 0-2000 平静 / 2000-3000 不耐烦 / 3000-4000 怒目 / 4000-8000
// 闭眼红脸 + 150ms 红温闪烁。代码绘制, 不用原图底图; 真实数据
// 门控, 无数据显 --; 参与自检 (演示转速驱动表情/转速条)。
// ============================================================
static float vbRpmNow() {
  float rpm = 0;
  if (vbDemoPidValue(P_RPM, &rpm)) return rpm;
  if (obdPidValid(P_RPM)) return obdPidValue(P_RPM);
  return 0;
}
struct VbFaceCache { const RleImg* img; int phase; };
static VbFaceCache s_tachFace = {nullptr, -1};
// RLE 头像缩放绘制 (最近邻, 透明跳过; tintRed=红温闪相位整图染红)。
static void vbDrawFace(int x, int y, int dw, int dh, const RleImg* img,
                       bool tintRed, uint16_t bg) {
  TFT_eSPI& tft = uiTft();
  tft.fillRect(x, y, dw, dh, bg);
  const uint8_t* d = img->data;
  uint32_t i = 0;
  int pos = 0;
  const int total = img->w * img->h;
  while (i < img->len && pos < total) {
    uint8_t flag = d[i];
    int count = d[i + 1] | (d[i + 2] << 8);
    i += 3;
    if (flag == 0) { pos += count; continue; }
    for (int k = 0; k < count && pos < total; k++, pos++) {
      uint16_t c = d[i] | (d[i + 1] << 8);
      i += 2;
      if (tintRed) {
        int r = ((c >> 11) << 3) + 110; if (r > 255) r = 255;
        int g = (((c >> 5) & 0x3F) << 2) * 2 / 5;
        int b = ((c & 0x1F) << 3) * 2 / 5;
        c = VB_RGB(r, g, b);
      }
      int sx = pos % img->w, sy = pos / img->w;
      int dx0 = x + sx * dw / img->w, dx1 = x + (sx + 1) * dw / img->w;
      int dy0 = y + sy * dh / img->h, dy1 = y + (sy + 1) * dh / img->h;
      if (dx1 <= dx0) dx1 = dx0 + 1;
      if (dy1 <= dy0) dy1 = dy0 + 1;
      tft.fillRect(dx0, dy0, dx1 - dx0, dy1 - dy0, c);
    }
  }
}
static void vbFaceDynamic(VbFaceCache& cache, int x, int y, int dw, int dh,
                          uint16_t bg) {
  float rpm = vbRpmNow();
  const RleImg* img = HUD_FACE_BY_RPM(rpm);
  int phase = (rpm >= 4000) ? (int)((millis() / 150) % 2) : 0;
  if (cache.img == img && cache.phase == phase) return;
  vbDrawFace(x, y, dw, dh, img, phase == 1, bg);
  cache.img = img;
  cache.phase = phase;
}

// ---- 转速页: 顶部直线渐变转速条 + 左大车速 + 右头像上下占满 ----
static const uint16_t TACH_BG = VB_RGB(5, 8, 14);
static int s_tachBarPx = -1;
static char s_tachSpd[8] = "";
static uint16_t s_tachSpdCol = 0;  // fix13: 车速变色, 缓存须含颜色 (同档位缓存)
static char s_tachGear[4] = "";
static uint16_t s_tachGearCol = 0;
static void vbTachStatic() {
  TFT_eSPI& tft = uiTft();
  s_tachFace = {nullptr, -1};
  s_tachBarPx = -1;
  s_tachSpd[0] = 0;
  s_tachSpdCol = 0;
  s_tachGear[0] = 0;
  tft.fillScreen(TACH_BG);
  // 转速条轨道 + 0-8 刻度数字
  tft.fillRoundRect(8, 14, 144, 12, 6, VB_RGB(38, 34, 30));
  for (int i = 0; i <= 8; i++) {
    char s[2] = {(char)('0' + i), 0};
    int x = 8 + i * 18;
    tft.drawFastVLine(x, 27, 4, VB_RGB(120, 130, 140));
    pdText(x, 38, s, i >= 7 ? VB_RED : TFT_WHITE, PF_1, MC_DATUM);
  }
  pdText(80, 122, "km/h", VB_RGB(170, 180, 190), PF_FS12, MC_DATUM);
  static const char* kRow[3] = {"转速", "水温", "油门踏板"};
  for (int i = 0; i < 3; i++)
    drawCjkSprGray4(10, 140 + i * 26, kRow[i], uiGray4Font16(),
                    VB_RGB(170, 180, 190));
  drawCjkSpr(10, 220, "档位", FONT_CJK_12, VB_RGB(170, 180, 190));  // 档不在灰度字库
  drawCjkSprGray4(130, 166, "°C", uiGray4Font16(), VB_RGB(170, 180, 190));
}
static void vbTachDynamic() {
  TFT_eSPI& tft = uiTft();
  char b[20];
  float rpm = vbRpmNow();
  // 直线渐变转速条: 填充长度严格 rpm/8000, 颜色按位置琥珀->橙->红
  int fillPx = (int)(rpm / 8000.0f * 144.0f + 0.5f);
  if (fillPx < 0) fillPx = 0;
  if (fillPx > 144) fillPx = 144;
  if (fillPx != s_tachBarPx) {
    tft.fillRoundRect(8, 14, 144, 12, 6, VB_RGB(38, 34, 30));
    for (int x = 0; x < fillPx; x++)
      tft.drawFastVLine(8 + x, 15, 10, arc2GradColor(x / 144.0f, 0));
    s_tachBarPx = fillPx;
  }
  // 左大车速 (fix13: 按速度变色, 同 Arc/Arc 新页分档; 缓存含颜色,
  // 变档必重画, vbTachStatic 整页重建时失效重画, 无 fix12 同病)
  vbPidStr(P_SPEED, "%.0f", b, sizeof b);
  uint16_t spdCol = vbSpeedColor();
  if (strcmp(b, s_tachSpd) != 0 || spdCol != s_tachSpdCol) {
    tft.fillRect(8, 52, 144, 58, TACH_BG);
    // fix10: 车速整串 PF_FS24 FreeSans 正常粗体 (双画加粗), 紧凑字距,
    // 左半区居中 (x=80), 不拉伸不逐字拉开; km/h 在下方同中心对齐。
    pdText(80, 82, b, spdCol, PF_FS24, MC_DATUM);
    pdText(81, 82, b, spdCol, PF_FS24, MC_DATUM);
    strncpy(s_tachSpd, b, sizeof s_tachSpd - 1);
    s_tachSpd[sizeof s_tachSpd - 1] = 0;
    s_tachSpdCol = spdCol;
  }
  vbPidStr(P_RPM, "%.0f", b, sizeof b);
  pdVal(VB_S_TACH_RPM, 84, 138, 68, 22, b,
        arc2PidOk(P_RPM) ? VB_AMBER : C_DIM, TACH_BG, PF_FS12, TR_DATUM);
  vbPidStr(P_COOLANT, "%.0f", b, sizeof b);
  pdVal(VB_S_TACH_COOL, 84, 164, 42, 22, b,
        arc2PidOk(P_COOLANT) ? TFT_WHITE : C_DIM, TACH_BG, PF_FS12, TR_DATUM);
  vbPidStr(P_PEDAL, "%.0f%%", b, sizeof b);
  pdVal(VB_S_TACH_PEDAL, 84, 190, 68, 22, b,
        arc2PidOk(P_PEDAL) ? TFT_WHITE : C_DIM, TACH_BG, PF_FS12, TR_DATUM);
  // 档位样式 (fix10: 与 Arc 原页一致 P红/R橙/N绿/D蓝/L白/无信号灰;
  // fix11: 用户令稍微小一点, PF_FS18 减小一档 PF_FS12, 颜色/位置不变)
  char gsBuf[12];
  const char* gs = "--";
  uint16_t gearCol = C_DIM;
  if (canbusHeard(0x41F) && g_bc.gear >= 0) {
    gs = canbusGearStr(g_bc.gear);
    switch (gs[0]) {
      case 'P': gearCol = VB_RGB(255, 60, 50); break;
      case 'R': gearCol = VB_RGB(255, 150, 30); break;
      case 'N': gearCol = VB_RGB(60, 230, 90); break;
      case 'D': gearCol = VB_RGB(70, 160, 255); break;
      case 'L': gearCol = TFT_WHITE; break;
      default: gearCol = C_DIM; break;
    }
  }
  if (strcmp(gs, s_tachGear) != 0 || gearCol != s_tachGearCol) {
    tft.fillRect(84, 212, 68, 28, TACH_BG);
    pdText(118, 226, gs, gearCol, PF_FS12, MC_DATUM);
    pdText(119, 226, gs, gearCol, PF_FS12, MC_DATUM);
    strncpy(s_tachGear, gs, sizeof s_tachGear - 1);
    s_tachGear[sizeof s_tachGear - 1] = 0;
    s_tachGearCol = gearCol;
  }
  // 右头像上下占满 (152x240)
  vbFaceDynamic(s_tachFace, 168, 0, 152, 240, TACH_BG);
}

void vbDraw(uint8_t page, bool force) {
  TFT_eSPI& tft = uiTft();
  if (force) {
    // 入页全量: 一次清屏 (与 GT7 同款入场行为, 非每 tick 闪),
    // 再画静态帧; pdVal 缓存由 drawPage() 在 force 时清过。
    tft.fillScreen(C_BG);  // fix9 Arc 新页代码绘制, 入页清屏后画渐变静态层
    switch (page) {
      case PAGE_TACH: vbTachStatic(); break;
      case PAGE_VB_ARC: vbArcStatic(); break;
      case PAGE_VB_ARC2: vbArc2Static(); break;
      case PAGE_VB_HEALTH: vbHealthStatic(); break;
      case PAGE_VB_GPS: vbGpsStatic(); break;
      default: break;
    }
    // 弧形新页用专用大字底栏 (fix2), 其余页共用 vbFooterStatic。
    if (page == PAGE_VB_ARC2) {
      vbArc2FooterStatic();
    } else if (page != PAGE_TACH) {
      vbFooterStatic(page);
    }
  }
  switch (page) {
    case PAGE_TACH: vbTachDynamic(); break;
    case PAGE_VB_ARC: vbArcDynamic(); break;
    case PAGE_VB_ARC2: vbArc2Dynamic(); break;
    case PAGE_VB_HEALTH: vbHealthDynamic(); break;
    case PAGE_VB_GPS: vbGpsDynamic(); break;
    default: break;
  }
  // 弧形新页用专用大字底栏 (fix2), 其余页共用 vbFooterDynamic。
  if (page == PAGE_VB_ARC2) vbArc2FooterDynamic();
  else if (page != PAGE_TACH) vbFooterDynamic(page);
  // 弧形新页/转速页自画顶栏, 不走共用小字号顶栏时间。
  if (page != PAGE_VB_ARC2 && page != PAGE_TACH)
    vbTimeDynamic(page);
}

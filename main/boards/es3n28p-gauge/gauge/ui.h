// Copyright (c) 2026 抖音搜索啊赛 (Douyin search Asai) / rossi9380 - Qashqai OBD Gauge (see NOTICE / LICENSE)
// ============================================================
// 仪表 UI (TFT_eSPI 直接画, 不用 LVGL)
// 320x240 RGB565, 直画版; 12 页: 公路之王/机车风/V-B 弧形/弧形新页/转速页/健康/GPS/GT3/Retro/简表/小智/系统诊断// ============================================================
#pragma once
#include "data.h"
#include "font_cjk.h"
#include <TFT_eSPI.h>

// 49 号：灰度字库是 static 表（font_cjk_gray4.h），ui.h 不直接 include 它——
// 否则每个 include ui.h 的翻译单元都会拷一份 32KB 字库（首版构建实测多出
// 35,632 B，map 证实 ui.cpp.obj 与 vbpages.cpp.obj 各一份）。字库唯一实例
// 在 ui.cpp（问候语原有用处），其余文件经 uiGray4Font16() 取引用。
// 50 号（GPT 07:18 要求）：uiGray4Font16() 是灰度字库唯一访问入口；新增灰度
// 调用点不得在公共头文件里重定义 static 字库实例。
struct CjkFont4;  // font_cjk_gray4.h 定义
const CjkFont4& uiGray4Font16();  // 49 号：16px 4-bit 灰度字库唯一实例（ui.cpp 定义）

struct RleImg;  // assets.h 定义；drawRle 声明只需前置声明

TFT_eSPI& uiTft();  // 供 pagedraw/gt7themes 共用同一块屏

void uiBegin(bool dark = false);  // dark=true: 静默核查暗启动 (背光 0 + 面板睡眠, 不亮屏)
void uiTask();            // 每 loop 调用: 插值 + 重画当前页
void uiSetPage(uint8_t p);
void uiNextPage();
void uiForceRedraw();
void uiSetSelfTest(bool on);
bool uiSelfTestActive();
void uiShowFarewell();    // 熄火告别 8 秒 (fix21)
bool uiFarewellActive();
void uiCancelFarewell();  // 取消告别屏 (启动/熄火边沿调, 清 s_farewell, P1-21)
void uiSetBrightness(uint8_t v);  // 背光目标 0-255 (IO45 PWM)
void uiBacklightOffNow();         // fix23: 立即关背光 (深度休眠睡前, 不走渐变)
void uiPanelSleepNow();           // P1-01: LCD 控制器 DISPOFF+SLPIN (睡前/静默核查)
void uiPanelWakeNow();            // P1-01: SLPOUT+DISPON+整屏重推 (静默退出正常开机)
void uiSampleHistory();   // 每 100ms 采一次曲线历史 (main 调)

// P2-24 (分支 a): 监听页原始帧环喂入 (定义在 ui.cpp; obd.cpp canListenTask 收帧后调)。
void uiNoteRawFrame(uint32_t id, uint8_t dlc, const uint8_t* data);

// DTC-N10 (V-A.4 方案①): 只把 DTC 告警基线已建立标志置 false (不清 DTC、不清锁存、不改读取状态)。
// 由 obd.cpp 的 canListenEnd()/obdProbeSetBaud()/obdTask() 内联自动换波特率调用; 定义在 ui.cpp。
void uiResetDtcBaseline();

// 二期小智页进出（gauge_page_xiaozhi.cc 实现绘制，见 drawXiaozhiPage）
void uiEnterXiaozhiPage();  // 长按 1 秒唤醒：记下当前仪表页，切到小智页
void uiExitXiaozhiPage();   // 回到进入小智页前的仪表页
bool uiIsXiaozhiPage();
void drawXiaozhiPage();     // 小智页 v17 仪表盘式：顶栏状态+车速转速+日期农历 / 左栏时间+猫 / 天气卡 / 车辆+家里双卡
// 农历/星期/日落 (ui.cpp 定义, v17 小智页用; 农历表 1900-2049, 日落 NOAA 近似公式)
int weekdayOf(int y, int m, int d);  // 0=日 1=一 ... 6=六
void lunarStr(int y, int m, int d, char* out, size_t n);  // "农历十月初六" / 越界 "农历 --"
float sunsetHour(float lat, float lon, int y, int m, int d, float tz);  // 日落小时 (如 18.03); 极昼夜 -1
// 告警横幅 (水温过高/电压过低/新增故障码, 短按任一键确认消除)
void uiShowAlert(const char* txt, uint16_t color);
// fix22: 手动横幅保持期 (清码确认/结果)。checkAlerts 无条件时不清手动横幅,
// 到期自动消; 真告警条件出现时覆盖。默认 uiShowAlert 保持 6 秒。
void uiShowAlertHold(const char* txt, uint16_t color, uint32_t holdMs);
bool uiAlertActive();
void uiAlertAck();
void uiDrawBanners();     // 画横幅 (告警 > 暖车)

// 供 input.cpp 复用的绘图基础 (ui.cpp 定义)
void drawCjkSpr(int x, int y, const char* str, const CjkFont& f, uint16_t color);
void drawCjkSprGray4(int x, int y, const char* str, const CjkFont4& f, uint16_t color);  // 43 号定版，49 号起底栏三标签用
int cjkStrWidth4(const char* str, const CjkFont4& f);
extern uint32_t g_gray4MissingCount;     // 43 号：灰度缺字累计次数
extern uint32_t g_gray4MissingDistinct;  // 49 号 C：灰度缺字不同码点数（已报告过的不重复打日志）
int cjkStrWidth(const char* str, const CjkFont& f);
void drawRle(int x, int y, const RleImg* img);  // 二期：小智页画猫图也用它
void drawArcBand(int cx, int cy, int r0, int r1, float a0, float a1, uint16_t color);
void fillArcBandFast(int cx, int cy, int r0, int r1, float a0, float a1, uint16_t color);  // 行填充弧带 (ui.cpp; 角度须在 -180..180 内, a0<=a1)
void polar(int cx, int cy, int r, float deg, int& x, int& y);
uint16_t mix565(uint16_t a, uint16_t b, uint8_t t);

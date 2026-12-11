// ============================================================
// GT7 5 套主题移植 (TFT_eSPI 直画重写)
// 版式来源: GT7 项目 src/dashboard/themes/*.inc (纯文本读取, 未复制源码)
// 渲染策略: 静态帧 force 时画一次; 动态值走 pdVal 缓存; RPM 段只画变化段。
// ============================================================
#include "gt7themes.h"
#include "pagedraw.h"
#include "ui.h"
#include "obd.h"
#include "canbus.h"
#include "icons_gt3.h"  // GT3 中部状态图标 12x12 RLE (用户抠图转换, 见 icons_gt3.h 头注)
#include <algorithm>  // 二期：std::min（Arduino min 宏会污染标准库，不用宏）
#include <math.h>

static TFT_eSPI& tft = uiTft();

#define RPM_MAX 8000
#define REDLINE_RPM 6500
#define SHIFT_RPM 4500
#define REDLINE_PCT 81  // 6500/8000

// ---------------- OBD -> GT7 状态 ----------------
// DSP-1 (P1-37): 自检演示值只读出口 (定义在 ui.cpp B 段, 原型不进 ui.h——
// 本组文件范围只含 ui.cpp/gt7themes.cpp/pagedraw.cpp, 故文件内前向声明)。
// 只读 s_demo, 绝不写; 非自检返回 false 且不碰输出参数; 空指针参数跳过。
bool uiSelfTestDemo(float* rpm, float* speed, float* coolant, float* voltage,
                    float* load, float* throttle, float* tripKm, float* avgFuel,
                    float* runtimeS, float* mapKpa, float* intakeTemp,
                    float* oilTemp, float* cvtTemp);

struct GtState {
  int rpmPct = 0;       // 0-100
  int rpm = 0;
  bool rpmValid = false;  // B8 (第三轮): P_RPM 是否有效; 无效时转速数字显示 "--",
                          // 不再显示门控归零的 0 (转速条/换挡/红线仍由已门控的 s.rpm==0 导出, 归零不变)
  int redlinePct = REDLINE_PCT;
  bool revLimit = false;
  bool shift = false;   // >= 4500
  char gear[4] = "--";
  char speed[8] = "--";
  bool speedValid = false;
  char fuel[8] = "--";
  int fuelPct = 0;
  bool fuelValid = false;
  int thr = -1, thrF = -1;  // 油门 0-100, -1=无效
  int brk = -1, brkF = -1;  // 刹车 0-100, -1=无效
  // 本趟 (替代圈速 LAP/BEST/LAST)
  char tripTime[16] = "--";   // 本趟时间 H:MM:SS
  char tripMax[8] = "--";     // 本趟最快车速
  char tripAvg[8] = "--";     // 本趟平均车速
  char tripKm[8] = "--";      // 本趟里程
  // 瞬时油耗 (替代 Delta)
  char instFuel[8] = "--";    // L/100km
  bool instFuelValid = false;
  // 剩余燃油 / 续航 (替代 POS/REM)
  char fuelRemain[8] = "--";  // L
  char rangeKm[8] = "--";     // km
  bool fuelRemainValid = false;
  bool rangeValid = false;
  float avgFuel = 0;
  bool avgFuelValid = false;
  // 胎压 kPa (替代胎温), 顺序 FL/FR/RL/RR
  char tire[4][8] = {"--", "--", "--", "--"};
  bool tireValid[4] = {false, false, false, false};
  uint16_t tireColor[4] = {0, 0, 0, 0};
  // 胎温 (无数据源, 全部 "--"; Retro 底行2 由胎压改成胎温)
  char tireTemp[4][8] = {"--", "--", "--", "--"};
  // 机油温度 / CVT 油温 (Retro 底行2 踏板条改成温度数字显示)
  char oilTemp[8] = "--";   // VVT 机油温 22 111F (OBDb 已验证)
  bool oilTempValid = false;
  char cvtTemp[8] = "--";   // CVT 油温 22 110C (未验证, 上车才知道)
  bool cvtTempValid = false;
  // 刹车灯 / ESP (替代 ABS/TCS): -1=未知, 0=灭/开, 1=亮/关
  int brakeLamp = -1;
  int espLamp = -1;
  bool dtcIcon = false;  // CAN-8: DTC 图标新鲜度门控 (见 buildState: 60 秒内成功读 + 有码才亮)
  // GT3 底部后三格 (用户改动: 名次/刹车灯/ESP -> 水温/电压/平均油耗)
  char coolant[8] = "--";
  bool coolantValid = false;
  char voltage[8] = "--";
  bool voltageValid = false;
  char avgFuelTxt[8] = "--";
  // GT3 底部前两格 (用户改动: 燃油/续航 -> 发动机负荷/进气温度, 百分之百能读到)
  char loadTxt[8] = "--";    // 发动机负荷 "45%"
  char loadNum[8] = "--";    // 发动机负荷数字 "45" (无 % 号, Retro 底行2 刹车格用)
  char intakeTxt[8] = "--";  // 进气温度 "30" (无 ° 字形, 标签已说明单位)
  // 运行时间 (PID 0x1F, Retro 底行2 ESP 格用)
  char runtimeTxt[16] = "--";  // H:MM:SS
  // 车内温度 (DS18B20, Retro 底行2 胎温格用)
  char cabinTxt[8] = "--";
};

static void buildState(GtState& s) {
  // DSP-1 (P1-37): 自检时读影子演示值, 不读 g_vd/OBD 门控 (演示不是真实值,
  // 不得污染真实统计; 燃油/胎压/油温/刹车/挡位/车内温度无演示数据源, 仍走原有效性门控)。
  float dRpm = 0, dSpeed = 0, dCool = 0, dVolt = 0, dLoad = 0, dThr = 0,
        dTripKm = 0, dAvgFuel = 0, dRunS = 0, dIntake = 0, dOil = 0, dCvt = 0;
  bool demo = uiSelfTestDemo(&dRpm, &dSpeed, &dCool, &dVolt, &dLoad, &dThr,
                             &dTripKm, &dAvgFuel, &dRunS, NULL, &dIntake,
                             &dOil, &dCvt);
  s.rpmValid = demo || obdPidValid(P_RPM);  // B8: 转速数字文本门控 (见 drawGt3/drawRetro/drawRadar)
  s.rpm = demo ? (int)dRpm : (s.rpmValid ? (int)g_vd.rpm : 0);
  s.rpmPct = (int)(s.rpm / (float)RPM_MAX * 100.0f);  // 由已门控的 s.rpm 导出, 无效时转速条归零
  if (s.rpmPct < 0) s.rpmPct = 0;
  if (s.rpmPct > 100) s.rpmPct = 100;
  s.revLimit = s.rpm >= REDLINE_RPM;  // P1-39: 由已门控的 s.rpm 导出
  s.shift = s.rpm >= SHIFT_RPM;
  // DSP-6: 挡位加 0x41F 新鲜度门控 (canbusHeard 认 t*, 2 秒), 过期显示 "--", 不冻结旧挡。
  const char* g = canbusHeard(0x41F) ? canbusGearStr(g_bc.gear) : nullptr;
  snprintf(s.gear, sizeof s.gear, "%s", g ? g : "--");
  if (demo) {
    snprintf(s.speed, sizeof s.speed, "%.0f", dSpeed);
    s.speedValid = true;
  } else if (obdPidValid(P_SPEED) && g_vd.speed >= 0) {
    snprintf(s.speed, sizeof s.speed, "%.0f", g_vd.speed);
    s.speedValid = true;
  } else {
    snprintf(s.speed, sizeof s.speed, "--");
    s.speedValid = false;
  }
  if (obdPidValid(P_FUEL_LEVEL)) {
    snprintf(s.fuel, sizeof s.fuel, "%.0f%%", g_vd.fuelLevel);
    s.fuelPct = (int)g_vd.fuelLevel;
    s.fuelValid = true;
  } else {
    snprintf(s.fuel, sizeof s.fuel, "--");
    s.fuelPct = 0;
    s.fuelValid = false;
  }
  if (demo) {
    s.thr = s.thrF = (int)dThr;
  } else if (obdPidValid(P_THROTTLE)) {
    s.thr = s.thrF = (int)g_vd.throttle;
  } else {
    s.thr = s.thrF = -1;
  }
  // CAN-3 (P1-11 B/B2/B3) + CAN-4: brk 统一先 CAN (canbusHeard 认 t*, 2 秒) 后 UDS。
  // B: CAN 过期 + brakeValid=false → -1; B2: CAN 过期 + brakeValid=true 松开 → 0;
  // B3: CAN 过期 + brakeValid=true 踩下 → 100。CAN 广播 10-100Hz 比 UDS 1 秒轮询新鲜。
  if (canbusHeard(0x454)) {
    s.brk = s.brkF = g_bc.brakePedal ? 100 : 0;
  } else if (g_vd.brakeValid) {
    s.brk = s.brkF = g_vd.brakeOn ? 100 : 0;
  } else {
    s.brk = s.brkF = -1;
  }
  // ---- 本趟 (替代圈速 LAP/BEST/LAST) ----
  // DSP-1: 自检时本趟时间取演示运行时间作基数, 最快车速跟演示车速,
  // 平均车速由演示行程/演示运行时间派生; 不碰 g_vd 真实统计。
  {
    uint32_t ts = demo ? (uint32_t)dRunS : g_vd.tripSec;
    // 二期：小时封顶 99（H:MM:SS 显示位宽，超长行程显示 99:59:59；同时让
    // -Wformat-truncation 能证明输出 ≤11 字节，塞进 tripTime[16]）
    unsigned hh = ts / 3600; if (hh > 99) hh = 99;
    snprintf(s.tripTime, sizeof s.tripTime, "%u:%02u:%02u",
             hh, (unsigned)((ts / 60) % 60), (unsigned)(ts % 60));
    float maxSpd = demo ? dSpeed : g_vd.tripMaxObdSpeed;
    if (maxSpd > 0) snprintf(s.tripMax, sizeof s.tripMax, "%.0f", maxSpd);
    else snprintf(s.tripMax, sizeof s.tripMax, "--");
    float tkm = demo ? dTripKm : g_vd.tripKm;
    if (tkm > 0.1f && ts > 0) {
      float av = tkm / (ts / 3600.0f);
      snprintf(s.tripAvg, sizeof s.tripAvg, "%.1f", av);
    } else {
      snprintf(s.tripAvg, sizeof s.tripAvg, "--");
    }
    if (tkm > 0.05f) snprintf(s.tripKm, sizeof s.tripKm, "%.1f", tkm);
    else snprintf(s.tripKm, sizeof s.tripKm, "--");
  }
  // ---- 运行时间 (PID 0x1F, 发动机启动后秒数, Retro 底行2 ESP 格用) ----
  // DSP-1: 自检时取演示运行时间。
  if (demo) {
    uint32_t rs = (uint32_t)dRunS;
    unsigned rh0 = rs / 3600; if (rh0 > 99) rh0 = 99;  // 二期：同非演示分支, 小时封顶 99
    snprintf(s.runtimeTxt, sizeof s.runtimeTxt, "%u:%02u:%02u",
             rh0, (unsigned)((rs / 60) % 60), (unsigned)(rs % 60));
  } else if (obdPidValid(P_RUNTIME)) {
    uint32_t rs = (uint32_t)g_vd.runtimeS;
    unsigned rh = rs / 3600; if (rh > 99) rh = 99;  // 二期：同上，小时封顶 99
    snprintf(s.runtimeTxt, sizeof s.runtimeTxt, "%u:%02u:%02u",
             rh, (unsigned)((rs / 60) % 60), (unsigned)(rs % 60));
  } else {
    snprintf(s.runtimeTxt, sizeof s.runtimeTxt, "--");
  }
  // ---- 瞬时油耗 (替代 Delta): MAF 估算, 车速>5 且 MAF 有效才可信 ----
  if (obdPidValid(P_SPEED) && obdPidValid(P_MAF) && g_vd.speed > 5 && g_vd.maf > 0.1f && g_vd.instFuel > 0) {
    snprintf(s.instFuel, sizeof s.instFuel, "%.1f", g_vd.instFuel);
    s.instFuelValid = true;
  } else {
    snprintf(s.instFuel, sizeof s.instFuel, "--");
    s.instFuelValid = false;
  }
  // ---- 剩余燃油 / 续航 (替代 POS/REM) ----
  if (g_vd.fuelRemainValid) {
    snprintf(s.fuelRemain, sizeof s.fuelRemain, "%.1f", g_vd.fuelRemainL);
    s.fuelRemainValid = true;
  } else {
    snprintf(s.fuelRemain, sizeof s.fuelRemain, "--");
    s.fuelRemainValid = false;
  }
  // DSP-1: 自检时平均油耗取演示值 (瞬时油耗无演示数据源, 演示时仍为 "--", 不拿平均油耗冒充)。
  s.avgFuel = demo ? dAvgFuel : g_vd.avgFuel;
  s.avgFuelValid = demo ? (dTripKm > 0.1f && dAvgFuel > 0.1f)
                        : (g_vd.tripKm > 0.1f && g_vd.avgFuel > 0.1f);
  if (s.fuelRemainValid && s.avgFuelValid) {
    float r = g_vd.fuelRemainL / g_vd.avgFuel * 100.0f;
    if (r > 0 && r < 2000) { snprintf(s.rangeKm, sizeof s.rangeKm, "%.0f", r); s.rangeValid = true; }
    else { snprintf(s.rangeKm, sizeof s.rangeKm, "--"); s.rangeValid = false; }
  } else {
    snprintf(s.rangeKm, sizeof s.rangeKm, "--");
    s.rangeValid = false;
  }
  // ---- GT3 底部后三格: 水温 / 电压 / 平均油耗 (替代名次/刹车灯/ESP) ----
  //   水温: FreeSans 字体无 ° 字形, 值只写数字 (标签"水温"已说明单位)
  // DSP-1: 自检时水温/电压取演示值。
  if (demo) { snprintf(s.coolant, sizeof s.coolant, "%.0f", dCool); s.coolantValid = true; }
  else if (obdPidValid(P_COOLANT)) { snprintf(s.coolant, sizeof s.coolant, "%.0f", g_vd.coolant); s.coolantValid = true; }
  else { snprintf(s.coolant, sizeof s.coolant, "--"); s.coolantValid = false; }
  if (demo) { snprintf(s.voltage, sizeof s.voltage, "%.1f", dVolt); s.voltageValid = true; }
  else if (obdPidValid(P_VOLT)) { snprintf(s.voltage, sizeof s.voltage, "%.1f", g_vd.voltage); s.voltageValid = true; }
  else { snprintf(s.voltage, sizeof s.voltage, "--"); s.voltageValid = false; }
  if (s.avgFuelValid) snprintf(s.avgFuelTxt, sizeof s.avgFuelTxt, "%.1f", s.avgFuel);
  else snprintf(s.avgFuelTxt, sizeof s.avgFuelTxt, "--");
  // ---- GT3 底部前两格: 发动机负荷 / 进气温度 (替代燃油/续航) ----
  //   负荷 PID 0x04 / 进气温度 PID 0x0F, 均为标准 PID, 百分之百能读到
  // DSP-1: 自检时负荷/进气温度取演示值 (2026-12-10 全页自检)。
  if (demo) snprintf(s.loadTxt, sizeof s.loadTxt, "%.0f%%", dLoad);
  else if (obdPidValid(P_LOAD)) snprintf(s.loadTxt, sizeof s.loadTxt, "%.0f%%", g_vd.load);
  else snprintf(s.loadTxt, sizeof s.loadTxt, "--");
  if (demo) snprintf(s.loadNum, sizeof s.loadNum, "%.0f", dLoad);
  else if (obdPidValid(P_LOAD)) snprintf(s.loadNum, sizeof s.loadNum, "%.0f", g_vd.load);
  else snprintf(s.loadNum, sizeof s.loadNum, "--");
  if (demo) snprintf(s.intakeTxt, sizeof s.intakeTxt, "%.0f", dIntake);
  else if (obdPidValid(P_INTAKE_T)) snprintf(s.intakeTxt, sizeof s.intakeTxt, "%.0f", g_vd.intakeTemp);
  else snprintf(s.intakeTxt, sizeof s.intakeTxt, "--");
  // ---- 胎压 kPa (替代胎温), bar->kPa ----
  for (int i = 0; i < 4; i++) {
    if (g_vd.tireValid[i]) {
      int kpa = (int)(g_vd.tireBar[i] * 100.0f + 0.5f);
      snprintf(s.tire[i], sizeof s.tire[i], "%d", kpa);
      s.tireValid[i] = true;
      s.tireColor[i] = (kpa < 180 || kpa > 320) ? TFT_RED
                       : (kpa < 220 || kpa > 280) ? TFT_ORANGE : TFT_GREEN;
    } else {
      snprintf(s.tire[i], sizeof s.tire[i], "--");
      s.tireValid[i] = false;
      s.tireColor[i] = rgb565(120, 120, 120);
    }
  }
  // ---- 机油温度 / CVT 油温 (Retro 底行2 踏板条改温度显示) ----
  // DSP-1: 自检时取演示值 (2026-12-10 全页自检)。
  if (demo) { snprintf(s.oilTemp, sizeof s.oilTemp, "%.0f", dOil); s.oilTempValid = true; }
  else if (g_vd.vvtOilValid) { snprintf(s.oilTemp, sizeof s.oilTemp, "%.0f", g_vd.vvtOilTemp); s.oilTempValid = true; }
  else { snprintf(s.oilTemp, sizeof s.oilTemp, "--"); s.oilTempValid = false; }
  if (demo) { snprintf(s.cvtTemp, sizeof s.cvtTemp, "%.0f", dCvt); s.cvtTempValid = true; }
  else if (g_vd.cvtTempValid) { snprintf(s.cvtTemp, sizeof s.cvtTemp, "%.0f", g_vd.cvtTemp); s.cvtTempValid = true; }
  else { snprintf(s.cvtTemp, sizeof s.cvtTemp, "--"); s.cvtTempValid = false; }
  // 车内温度 (DS18B20, Retro 底行2 胎温格用)
  if (g_vd.cabinValid) snprintf(s.cabinTxt, sizeof s.cabinTxt, "%.0f", g_vd.cabinTemp);
  else snprintf(s.cabinTxt, sizeof s.cabinTxt, "--");
  // 胎温无数据源, s.tireTemp 保持 "--" (Retro 底行2 胎温格已改车内温度, 此字段暂无页面使用)
  // ---- 刹车灯 / ESP (替代 ABS/TCS) ----
  // CAN-3 (P1-11 B/B2/B3) + CAN-4: 与 brk 同口径, 先 CAN (canbusHeard 认 t*, 2 秒) 后 UDS;
  // espLamp 仅 CAN 0x299, 不取 UDS (CAN 过期即 -1, 不回落 UDS)。
  if (canbusHeard(0x454)) s.brakeLamp = g_bc.brakeLight ? 1 : 0;
  else if (g_vd.brakeValid) s.brakeLamp = g_vd.brakeOn ? 1 : 0;
  else s.brakeLamp = -1;
  if (canbusHeard(0x299)) s.espLamp = g_bc.espDisabled ? 1 : 0;
  else s.espLamp = -1;
  // CAN-8: DTC 图标新鲜度门控 (与同行图标同口径, P2-33 同款 60 秒): 成功读码 60 秒内且
  // 有码才亮; 读失败/不完整/无码/过期都灭, 不亮旧码。读码周期 30 秒, 故用 60 秒门控。
  s.dtcIcon = g_vd.dtcReadOk && !g_vd.dtcIncomplete && g_vd.dtcCount > 0 &&
              (millis() - g_vd.dtcReadMs < 60000);
}

bool gt7ShiftActive() {
  // DSP-6: 加转速有效性门控 (失效时不亮换挡提示; 本函数不在抽取范围, 主机测不到, 以 PIO 编译 + 台架验证为准)。
  return obdPidValid(P_RPM) && g_vd.rpm >= SHIFT_RPM;
}

// ---------------- 通用小件 ----------------
// 分段条: 只画 [i0,i1) 段 (on=激活色数组, off=暗色)
static void segRange(int x, int y, int n, int segW, int segH, int gap,
                     int i0, int i1, const uint16_t* onColors, uint16_t offColor, bool on) {
  for (int i = i0; i < i1 && i < n; i++) {
    tft.fillRect(x + i * (segW + gap), y, segW, segH, on ? onColors[i] : offColor);
  }
}
// 分段条增量更新 (force=全画)
static void segBar(int x, int y, int n, int segW, int segH, int gap, int active,
                   const uint16_t* onColors, uint16_t offColor, int& prevActive, bool force) {
  if (force) {
    segRange(x, y, n, segW, segH, gap, 0, n, onColors, offColor, false);
    segRange(x, y, n, segW, segH, gap, 0, active, onColors, offColor, true);
    prevActive = active;
    return;
  }
  if (active == prevActive) return;
  if (active > prevActive) segRange(x, y, n, segW, segH, gap, prevActive, active, onColors, offColor, true);
  else segRange(x, y, n, segW, segH, gap, active, prevActive, onColors, offColor, false);
  prevActive = active;
}
// 横向空心条 (框 + 填充, 不填底色, 纸底用)
static void pedalBarHollow(int x, int y, int w, int h, int pct, uint16_t frameC,
                            uint16_t fillC, uint16_t bgC, int& prevPct, bool force) {
  if (!force && pct == prevPct) return;
  prevPct = pct;
  tft.drawRect(x, y, w, h, frameC);
  tft.fillRect(x + 1, y + 1, w - 2, h - 2, bgC);
  if (pct > 0) tft.fillRect(x + 1, y + 1, (w - 2) * pct / 100, h - 2, fillC);
}

// 横向踏板条 (从左往右填充)
static void pedalBarH(int x, int y, int w, int h, int pct, uint16_t color, int& prevPct, bool force) {
  if (!force && pct == prevPct) return;
  prevPct = pct;
  tft.fillRect(x, y, w, h, rgb565(30, 30, 30));
  if (pct > 0) tft.fillRect(x, y, w * pct / 100, h, color);
}

// ---------------- 中文标签/动态值 ----------------
// 静态中文标签 (force 时画一次, 按 datum 锚定; drawCjkSpr 只画前景像素,
// 静态帧先 fillScreen 过, 不用擦底)
static void cjkLabel(int x, int y, const char* txt, const CjkFont& f, uint16_t color, uint8_t datum) {
  int tw = cjkStrWidth(txt, f);
  int ax = x, ay = y;
  switch (datum) {
    case TC_DATUM: ax = x - tw / 2; break;
    case TR_DATUM: ax = x - tw; break;
    case ML_DATUM: ay = y - (int)f.size / 2; break;
    case MC_DATUM: ax = x - tw / 2; ay = y - (int)f.size / 2; break;
    case MR_DATUM: ax = x - tw; ay = y - (int)f.size / 2; break;
    default: break;  // TL_DATUM
  }
  drawCjkSpr(ax, ay, txt, f, color);
}

// 56 号：16px 4-bit 灰度中文标签 (datum 锚定, 与 cjkLabel 同口径, 字号固定 16)。
//   宽度用 cjkStrWidth4(灰度库) 计：灰度 advance == 1-bit 16px advance (§20b)，
//   几何与原 1-bit 16px 标签一致；刻意不用 cjkStrWidth(FONT_CJK_16)——
//   gt7themes.cpp 目前不引用 FONT_CJK_16，用它会把 1-bit 16px 字库整份
//   (57,696 B) 重新拉进本翻译单元（53 号刚靠链接器去重省掉的那份）。
//   字库唯一入口 uiGray4Font16()；缺字走 drawCjkSprGray4 的 [FONT4] 路径。
static void cjkLabelGray4(int x, int y, const char* txt, uint16_t color, uint8_t datum) {
  int tw = cjkStrWidth4(txt, uiGray4Font16());
  int ax = x, ay = y;
  switch (datum) {
    case TC_DATUM: ax = x - tw / 2; break;
    case TR_DATUM: ax = x - tw; break;
    case ML_DATUM: ay = y - 16 / 2; break;
    case MC_DATUM: ax = x - tw / 2; ay = y - 16 / 2; break;
    case MR_DATUM: ax = x - tw; ay = y - 16 / 2; break;
    default: break;  // TL_DATUM
  }
  drawCjkSprGray4(ax, ay, txt, uiGray4Font16(), color);
}

// 灯态点: state -1=未知("--"), 0=灭(空心), 1=亮(实心); 只在 force 或状态变化时画
static void drawLampDot(int x, int y, int r, int state, uint16_t onColor,
                        uint16_t dimColor, uint16_t bg, int& prevState, bool force) {
  if (!force && state == prevState) return;
  prevState = state;
  tft.fillRect(x - r - 2, y - r - 2, (r + 2) * 2, (r + 2) * 2, bg);
  if (state < 0) {
    tft.setTextFont(1);
    tft.setTextColor(dimColor, bg);
    tft.setTextDatum(MC_DATUM);
    tft.drawString("--", x, y);
    tft.setTextDatum(TL_DATUM);
  } else if (state > 0) {
    tft.fillCircle(x, y, r, onColor);
  } else {
    tft.drawCircle(x, y, r, dimColor);
  }
}

// 胎压颜色 (浅底主题 Retro/Pocket 用深色版, 深底主题用 s.tireColor)
static uint16_t tireColorLight(int i) {
  if (!g_vd.tireValid[i]) return rgb565(120, 120, 120);
  int kpa = (int)(g_vd.tireBar[i] * 100.0f + 0.5f);
  if (kpa < 180 || kpa > 320) return rgb565(178, 55, 39);
  if (kpa < 220 || kpa > 280) return rgb565(176, 108, 0);
  return rgb565(0, 138, 44);
}

// ============================================================
// GT3 (默认深色赛车风)
// 版式来源: GT7 项目 src/dashboard/themes/GT3Theme.inc +
//           src/SHCustomProtocol.h DashboardLayout (320x240 原样),
//           原版实拍 photos/theme_gt3.png 逐元素核对一致。
// 用户指定的改动 (2026-12-03 对照原版后修正):
//   (1) 中央巨大数字从挡位改成车速, 挡位挪到转速弧下方小框;
//       车速 48px (PF_6, 与原版左框车速 "89" 同大), 不用原版挡位字的 75px;
//   (2) 中央数字下方的 6 个小矩形 (踏板条区域) 删掉, 车速下方留空黑;
//       屏幕底部 FUEL/LEFT/LAP/POS/ABS/TCS 一行恢复 (上一轮误删),
//       文字和数据改中文 + 换数据后字段;
//   (3) 其余格子里的字和数据改中文 (左: 转速/瞬时油耗, 右: 本趟时间/最快车速/平均车速)。
// 其余一切 (弧形条/左右框/虚线圆环/颜色/字体/位置/比例) 照原版, 不动。
// ============================================================
// 弧形转速条单段渐变色 (原版 drawRpmMeterGT3: stops {0,.25m,.5m,.75m,m,1}, m=红线%)
static uint16_t gt3SegColor(float p, float m) {
  float stops[6] = {0.0f, 0.25f * m, 0.5f * m, 0.75f * m, m, 1.0f};
  static const uint8_t rgb[6][3] = {
    {0, 112, 255}, {0, 218, 255}, {35, 232, 118},
    {255, 220, 0}, {255, 112, 0}, {255, 20, 28}};
  if (p <= 0.0f) return rgb565(rgb[0][0], rgb[0][1], rgb[0][2]);
  if (p >= 1.0f) return rgb565(rgb[5][0], rgb[5][1], rgb[5][2]);
  int s = 0;
  while (s < 4 && p > stops[s + 1]) s++;
  float f = (p - stops[s]) / (stops[s + 1] - stops[s]);
  int r = (int)(rgb[s][0] + (rgb[s + 1][0] - rgb[s][0]) * f + 0.5f);
  int g = (int)(rgb[s][1] + (rgb[s + 1][1] - rgb[s][1]) * f + 0.5f);
  int b = (int)(rgb[s][2] + (rgb[s + 1][2] - rgb[s][2]) * f + 0.5f);
  return rgb565(r, g, b);
}
// 弧形条第 i 段 (原版: 36 段, pitch 8, 宽 6, 高 18, y=15+dx^2/1800)
static void gt3Seg(int i, uint16_t color) {
  int cx = 160 + (2 * i - 35) * 4;
  int dx = cx - 160;
  int y = 15 + (dx * dx) / 1800;
  tft.fillRect(cx - 3, y, 6, 18, color);
}
// RLE 图标绘制 (与旧版 firmware/src/ui.cpp drawRle 完全相同的编码格式与解码算法)
// 编码: 每 run 3 字节头 [flags, cnt_lo, cnt_hi] (cnt 小端 uint16);
//   flags==0: 透明 run, 跳过 cnt 像素, 无像素数据;
//   flags!=0: 实色 run, 随后 cnt 个 uint16 小端像素。
// P2-49 (2026-12-06 第二轮): 旧检查只在每 run 开头判 p-data>=len,
//   仅保证 flags 字节可读, 其后 cnt 两字节与 cnt*2 像素字节均无检查,
//   且超长实色 run 可把 xx 写出图标宽度。现逐项补齐, 截断/损坏数据一律安全停解,
//   不越界读、不越界写、不死循环。len 是可信长度 (9 个真实图标均为 sizeof 数组)。
static void drawGt3Rle(int x, int y, const Gt3RleImg* img) {
  if (!img || !img->data || img->w == 0 || img->h == 0) return;
  const uint8_t* p = img->data;
  const uint8_t* end = img->data + img->len;
  int w = img->w, h = img->h;
  for (int yy = 0; yy < h; yy++) {
    int xx = 0;
    while (xx < w) {
      // ① 读标志字节前: 至少剩 1 字节
      if (p >= end) return;
      uint8_t flags = *p++;
      // ② 读完整 3 字节头: cnt 还需 2 字节
      if (end - p < 2) return;
      uint16_t cnt = (uint16_t)(p[0] | (p[1] << 8)); p += 2;
      // ③ cnt==0: 空 run, 不画不跳; 每轮必耗 3 字节头, 不死循环
      if (cnt == 0) continue;
      if (flags == 0) {  // 透明 run: 只跳过, 不读像素数据
        xx += cnt;
        if (xx > w) xx = w;  // 超长跳过钳制到行尾, 不越行
        continue;
      }
      // ④ 读像素前: 剩余完整像素数; ⑤ 写目标前: 行剩余列数; 两者取小钳制
      int avail = (int)((end - p) / 2);
      int room = w - xx;
      int n = cnt;
      if (n > avail) n = avail;
      if (n > room) n = room;
      for (int i = 0; i < n; i++) {
        uint16_t c = (uint16_t)(p[0] | (p[1] << 8)); p += 2;
        tft.drawPixel(x + xx, y + yy, c);
        xx++;
      }
      // run 未画完 = 数据截断或超长 run (流已损坏): 停解, 不按错位流继续
      if (n < cnt) return;
    }
  }
}
// 虚线圆环 (原版 drawGearShiftArcs: 半径 54, 厚 3, 每侧 4 段;
//   GT7 角 0=东, polar 0=北, 故 +90)
static void gt3Ring(const char* gear) {
  static const float dash[8][2] = {
    {118, 136}, {93, 111}, {68, 86}, {43, 61},      // 右侧
    {224, 242}, {249, 267}, {274, 292}, {299, 317}  // 左侧 (镜像)
  };
  int gn = atoi(gear);  // 1-4 标当前挡
  for (int i = 0; i < 8; i++) {
    uint16_t c = (gn >= 1 && gn <= 4 && (i % 4) == gn - 1)
                 ? rgb565(72, 76, 82) : rgb565(218, 220, 224);
    drawArcBand(160, 120, 52, 54, dash[i][0], dash[i][1], c);
  }
}
static void drawGt3(const GtState& s, bool force) {
  const uint16_t panelLine = rgb565(82, 86, 92);
  const uint16_t labelColor = rgb565(155, 158, 162);
  const float redM = REDLINE_PCT / 100.0f;  // 红线位置 0.81
  const uint16_t segOff = rgb565(48, 56, 60);
  static int prevActive = -1;
  static bool prevFlash = false;
  static char prevSpeedTxt[8] = "";
  static char prevGearTxt[4] = "";
  static uint8_t prevIconMask = 0xFF;  // 中部状态图标行上次掩码
  static uint8_t prevDoorVar = 0xFF;   // 上次车门变体 (0 无 1 左 2 右 3 两侧)

  if (force) {
    tft.fillScreen(TFT_BLACK);
    // 左右大框 (原版: 左 (2,50,97,143), 右 (221,50,97,143))
    tft.drawRoundRect(2, 50, 97, 143, 5, panelLine);
    tft.drawRoundRect(221, 50, 97, 143, 5, panelLine);
    // 分隔线 (原版: 左 y=126 宽 89; 右 y=95/142 宽 90)
    tft.drawFastHLine(5, 126, 89, panelLine);
    tft.drawFastHLine(225, 95, 90, panelLine);
    tft.drawFastHLine(225, 142, 90, panelLine);
    // 标签 (中文, 原版位置; 56 号：以下 8 处改 16px 4-bit 灰度，同坐标同 datum)
    cjkLabelGray4(5, 52, "转速", labelColor, TL_DATUM);
    pdText(81, 120, "RPM", labelColor, PF_1, MR_DATUM);  // 用户令: 转速那个 RPM 往中间一点 (原 91, 右移 10px 会贴右框, 故左移 10px 向框中央靠)
    cjkLabelGray4(5, 131, "瞬时油耗", labelColor, TL_DATUM);
    cjkLabelGray4(225, 52, "本趟时间", labelColor, TL_DATUM);
    cjkLabelGray4(225, 99, "最快车速", labelColor, TL_DATUM);
    cjkLabelGray4(225, 146, "平均车速", labelColor, TL_DATUM);
    // 挡位小框已按用户要求去掉 (原 (174,37,28,21)), 挡位本页不再显示
    // 底部 6 格 (原版: (2,194,316,44); 上一轮误删, 用户令恢复;
    //   文字和数据改中文 + 换数据后字段)
    tft.drawRoundRect(2, 194, 316, 44, 5, panelLine);
    tft.drawFastVLine(55, 194, 44, panelLine);
    tft.drawFastVLine(107, 194, 44, panelLine);
    tft.drawFastVLine(160, 194, 44, panelLine);
    tft.drawFastVLine(213, 194, 44, panelLine);
    tft.drawFastVLine(265, 194, 44, panelLine);
    // "负荷" 2 个字, 12px 和其他格一致 (用户: 改成"负荷"就好了)
    // 56 号：底部两字标签改 16px 4-bit 灰度，同坐标同 datum；
    //   墨底 y212 距值框顶 y213 零间隙但不重叠，值墨顶 y217（FS12 数字）间隙 4 行，见 56 号报告 §2
    cjkLabelGray4(28, 197, "负荷", labelColor, TC_DATUM);
    cjkLabel(81, 197, "进气温度", FONT_CJK_12, labelColor, TC_DATUM);
    cjkLabel(133, 197, "本趟里程", FONT_CJK_12, labelColor, TC_DATUM);
    cjkLabelGray4(186, 197, "水温", labelColor, TC_DATUM);
    cjkLabelGray4(239, 197, "电压", labelColor, TC_DATUM);
    cjkLabel(291, 197, "平均油耗", FONT_CJK_12, labelColor, TC_DATUM);
    // 红线标记 (原版: 黄三角 + 竖线, 色 (255,212,59), 位于红线%)
    {
      int mx = 20 + (int)(280 * redM + 0.5f);
      int mdx = mx - 160;
      int barY = 15 + (mdx * mdx) / 1800;
      int tipY = barY - 5;
      tft.fillTriangle(mx - 3, tipY - 5, mx + 3, tipY - 5, mx, tipY, rgb565(255, 212, 59));
      tft.drawFastVLine(mx, tipY + 1, barY + 20 - tipY, rgb565(255, 212, 59));
    }
    prevActive = -1; prevFlash = false;
    prevSpeedTxt[0] = 0; prevGearTxt[0] = 0;
    prevIconMask = 0xFF; prevDoorVar = 0xFF;  // 图标行 force 重画
  }

  // ---- 弧形转速条 (原版 drawRpmMeterGT3: 36 段渐变弧条) ----
  int active = (s.rpmPct * 36 + 99) / 100;
  if (active < 0) active = 0;
  if (active > 36) active = 36;
  bool flash = s.revLimit && ((millis() / 90) % 2 == 0);
  int redSeg = (int)(36 * redM + 0.5f);  // 红区起始段
  if (force) {
    for (int i = 0; i < 36; i++)
      gt3Seg(i, i < active ? gt3SegColor(i / 35.0f, redM) : segOff);
    prevActive = active; prevFlash = flash;
  } else {
    if (flash != prevFlash) {
      for (int i = redSeg; i < active; i++)
        gt3Seg(i, flash ? TFT_BLACK : gt3SegColor(i / 35.0f, redM));
      prevFlash = flash;
    }
    if (active != prevActive) {
      int lo = active < prevActive ? active : prevActive;
      int hi = active > prevActive ? active : prevActive;
      for (int i = lo; i < hi; i++) {
        uint16_t c = segOff;
        if (i < active) c = (flash && i >= redSeg) ? TFT_BLACK : gt3SegColor(i / 35.0f, redM);
        gt3Seg(i, c);
      }
      prevActive = active;
    }
  }

  // ---- 转速值文字 "3200 RPM" (原版: 实时转速 + RPM, 弧下方中央) ----
  // B8: 转速失效时值部显示 "--" ("-- RPM", 单位保留), 不再显示门控归零的 0。
  char rpmText[16];
  if (s.rpmValid) snprintf(rpmText, sizeof rpmText, "%d RPM", s.rpm);
  else snprintf(rpmText, sizeof rpmText, "-- RPM");
  uint16_t rpmTextColor = s.revLimit ? rgb565(255, 90, 69) : rgb565(160, 163, 168);
  pdVal(7, 112, 40, 56, 10, rpmText, rpmTextColor, TFT_BLACK, PF_1, MC_DATUM);

  // ---- 左栏: 转速 / 瞬时油耗 (原版 SPEED/DELTA 值框) ----
  // B8: 转速失效时显示 "--", 不再显示门控归零的 0。
  char rpmBuf[8];
  if (s.rpmValid) snprintf(rpmBuf, sizeof rpmBuf, "%d", s.rpm);
  else snprintf(rpmBuf, sizeof rpmBuf, "--");
  pdVal(0, 4, 70, 92, 43, rpmBuf, TFT_WHITE, TFT_BLACK, PF_4, MC_DATUM);
  pdVal(1, 4, 150, 92, 38, s.instFuel, TFT_WHITE, TFT_BLACK, PF_FS18, MC_DATUM);

  // ---- 挡位文字已去掉 (用户令去掉转速弧下方挡位小框, 挡位本页不再显示);
  //   虚线圆环仍按挡位标当前挡, 故 gearChanged 检测保留 ----

  // ---- 中央车速 (用户改动 1: 原挡位位置; 用户令改小: PF_6 48px,
  //   与原版左框车速 "89" 同大, 不用原版挡位字的 75px) ----
  // 用户令车速与虚线圆环整体下移约 12px: 圆环中心 (160,108)->(160,120),
  // 清屏框 / 车速 / km/h 跟着下移; 圆环底部 y=174, 不碰底部一行 (194 起)
  // PF_6 数字宽约 27px/个, 3 位共 81px; 清屏框 (115,92,90,56) 盖得住;
  // 框角会轻擦虚线圆环, 画完值后重画圆环
  bool speedChanged = (strcmp(prevSpeedTxt, s.speed) != 0);
  bool gearChanged = (strcmp(prevGearTxt, s.gear) != 0);
  if (force || speedChanged || gearChanged) {
    if (force || speedChanged) {
      tft.fillRect(115, 92, 90, 56, TFT_BLACK);
      pdText(160, 120, s.speed, TFT_WHITE, PF_6, MC_DATUM);
      pdText(160, 164, "km/h", labelColor, PF_1, MC_DATUM);
      snprintf(prevSpeedTxt, sizeof prevSpeedTxt, "%s", s.speed);
    }
    gt3Ring(s.gear);
    snprintf(prevGearTxt, sizeof prevGearTxt, "%s", s.gear);
  }

  // ---- 中部状态图标行 (用户 2026-12-02 抠出的图标, 12px; 只亮才显示, 按数量居中) ----
  //   位置: 中央车速下方空处 y=179 (虚线圆环底部 174 与底部行 194 之间), 居中横排, 间距 4px
  //   顺序: 左转向 / 右转向 / 车门 / 安全带 / 近光 / 远光 / 发动机故障
  //   数据: 转向/大灯 DBC 0x453 (bit11 左/ bit12 右/ bit5 大灯), 车门 DBC 0x454,
  //         安全带 DBC 0x4F9 (位未标定, seatbeltKnown=false 时不显示),
  //         发动机故障 Mode 03 有码即亮; 各自来源帧 2 秒内没听到就不显示该图标。
  //   远光: DBC 0x453 无远光信号位 (只有左/右转向+大灯), 图标已备好但暂无数据源, 不亮。
  uint8_t iconMask = 0;
  uint8_t doorVar = 0;  // 0 无 1 左开 2 右开 3 两侧开
  if (canbusHeard(0x453)) {
    if (g_bc.blinkerL) iconMask |= 0x01;
    if (g_bc.blinkerR) iconMask |= 0x02;
    if (g_bc.headlight) iconMask |= 0x10;  // 大灯开默认近光
  }
  if (canbusHeard(0x454)) {
    bool dl = g_bc.doorOpen[0] || g_bc.doorOpen[2];
    bool dr = g_bc.doorOpen[1] || g_bc.doorOpen[3];
    if (dl || dr || g_bc.bootOpen) {
      iconMask |= 0x04;
      if (dl && dr) doorVar = 3;
      else if (dl) doorVar = 1;
      else if (dr) doorVar = 2;
      else doorVar = 3;  // 仅尾门开: 显示两侧开通用图标
    }
  }
  if (canbusHeard(0x4F9) && g_bc.seatbeltKnown && !g_bc.seatbeltLatched) iconMask |= 0x08;
  // 0x20 远光: 无数据源, 保留位不置
  // CAN-8: DTC 图标走 buildState 的新鲜度门控 s.dtcIcon, 不再只看 dtcCount>0 (旧码可长期亮灯)。
  if (s.dtcIcon) iconMask |= 0x40;
  if (force || iconMask != prevIconMask || doorVar != prevDoorVar) {
    // 擦除图标行区域 (左右框之间 x=99..221, y=175..193; 不碰圆环底部 174 与底部行 194)
    tft.fillRect(99, 175, 122, 19, TFT_BLACK);
    const Gt3RleImg* row[7];
    int n = 0;
    if (iconMask & 0x01) row[n++] = &IMG_GT3_TURN_L;
    if (iconMask & 0x02) row[n++] = &IMG_GT3_TURN_R;
    if (iconMask & 0x04) row[n++] = (doorVar == 1) ? &IMG_GT3_DOOR_L : (doorVar == 2) ? &IMG_GT3_DOOR_R : &IMG_GT3_DOOR_BOTH;
    if (iconMask & 0x08) row[n++] = &IMG_GT3_BELT;
    if (iconMask & 0x10) row[n++] = &IMG_GT3_BEAM_LOW;
    if (iconMask & 0x20) row[n++] = &IMG_GT3_BEAM_HIGH;
    if (iconMask & 0x40) row[n++] = &IMG_GT3_ENG_FAULT;
    if (n > 0) {
      int total = n * 12 + (n - 1) * 4;
      int x = 160 - total / 2;
      for (int i = 0; i < n; i++) { drawGt3Rle(x, 179, row[i]); x += 16; }
    }
    prevIconMask = iconMask; prevDoorVar = doorVar;
  }

  // ---- 右栏三行: 本趟时间 / 最快车速 / 平均车速 (原版 BEST/LAST/CURRENT 值框) ----
  pdVal(3, 225, 70, 91, 24, s.tripTime, TFT_WHITE, TFT_BLACK, PF_FS12, MC_DATUM);
  pdVal(4, 225, 117, 91, 24, s.tripMax, TFT_WHITE, TFT_BLACK, PF_FS12, MC_DATUM);
  pdVal(5, 225, 164, 91, 24, s.tripAvg, TFT_WHITE, TFT_BLACK, PF_FS12, MC_DATUM);

  // ---- 底部 6 格的值 (原版 FUEL/LEFT/LAP/POS/ABS/TCS; 中文 + 换数据后字段) ----
  //   发动机负荷 s.loadTxt ("45%") / 进气温度 s.intakeTxt ("30") / 本趟里程 s.tripKm ("80.0")
  //   水温 s.coolant ("89") / 电压 s.voltage ("13.8") / 平均油耗 s.avgFuelTxt ("8.2")
  //   (中央数字下方的胎压框与踏板条已按用户要求删掉, 车速下方留空黑)
  pdVal(21, 3, 213, 51, 24, s.loadTxt, TFT_WHITE, TFT_BLACK, PF_FS12, MC_DATUM);
  pdVal(22, 56, 213, 50, 24, s.intakeTxt, TFT_WHITE, TFT_BLACK, PF_FS12, MC_DATUM);
  pdVal(23, 108, 213, 51, 24, s.tripKm, TFT_WHITE, TFT_BLACK, PF_FS12, MC_DATUM);
  pdVal(24, 161, 213, 51, 24, s.coolant, TFT_WHITE, TFT_BLACK, PF_FS12, MC_DATUM);
  pdVal(25, 214, 213, 51, 24, s.voltage, TFT_WHITE, TFT_BLACK, PF_FS12, MC_DATUM);
  pdVal(26, 266, 213, 51, 24, s.avgFuelTxt, TFT_WHITE, TFT_BLACK, PF_FS12, MC_DATUM);
}

// ============================================================
// Retro (vintage paper style, cream bg ink text)
// ============================================================
// Retro (vintage paper style, cream bg ink text)
// 版式来源: GT7 项目 src/dashboard/themes/RetroTheme.inc (源码为准, 实拍验证)
//   2026-12-03 按原版重写: 之前移植版边框/标签用了 faint、标题用了 FreeSans、
//   B/T 位置错 3px、RPM 截断未四舍五入、车速/挡位字号未按源码缩放、
//   胎压拆成 4 格带色、BRAKE/ESP 值与颜色不对、踏板条只有单填充, 全部按源码原值改回
// 原版布局 (320x240, 源码值):
//   顶条框 (2,2,316,47,r4,ink); RPM 段 28 (x=58+9i,y=24,7x17, 亮=ink, 灭=空心faint)
//   红线三角 x=258 (81%), y=17-22, 红 (178,55,39); RPM 值 (5,25,49,20) font2 MC, 四舍五入到 50
//   SPEED 框 (2,52,94,106,r4,ink), 值 (7,77,84,62) font7 x0.72/y0.82 MC
//   GEAR 框 (99,52,84,106,r4,ink), 值 (104,76,74,72) font7 x1.20/y1.22 (数字) / font4 x2.1 (字母)
//   右框 (186,52,132,106,r4,ink), 分隔线 y=87/122 faint; BEST/LAST/CURRENT font2 MR
//   底行1 (2,161,316,39,r4,ink), 分隔 x=80/157/237 faint
//   底行2 (2,203,316,35,r4,ink), 分隔 x=142/237 faint
//   踏板条 (164,211/224,68,7): 框 faint, 输入 ink, 实际 applied 绿 (74,93,69), 无效显示 "--"
//   胎压行: 单串 "FL.. FR.. RL.. RR.." (6,218,132,16) font1 MC ink
//   ABS/TCS 值 (273,205/220,40,15) font1 MC: 亮="ON" 红, 其余 "--" faint
// 数据替换 (沿用已定方案, 中文标签): BEST->本趟时间 / LAST->最快车速 / CURRENT->平均车速 /
//   Delta->瞬时油耗 / 底行1 第一格: 原水温与中央大字重复, 换电压, 再与中央大字互换
//   (中央大字->电压, 底行1 第一格->水温, 用户 2026-12-03 令) /
//   底行2 (用户 2026-12-03 令, 只换数据): 胎温->车内温度 (DS18B20) / 刹车->负荷 /
//   踏板条->机油温度 (22 111F) / 油门条->CVT 油温 (22 110C)
// ============================================================
// font7 RLE 字形 (TFT_eSPI Font7srle, 数字 32x48, 其余 12x48; 只画前景 run)
//   TFT_eSPI 的 setTextSize 只有整数倍, 源码的小数倍字号 (0.72/0.82、1.20/1.22)
//   只能按 RLE 解码后逐行缩放画, 见 retroFont7
extern const unsigned char widtbl_f7s[96];
extern const unsigned char* const chrtbl_f7s[96];
// font7 字串按 (sx,sy) 缩放画进 box (只支持 MC/MR/ML 水平锚点, 垂直居中); 不清底, 调用方先清
static void retroFont7(int bx, int by, int bw, int bh, const char* txt,
                       float sx, float sy, uint16_t color, uint8_t datum,
                       float gap = 0.0f) {  // gap: 字符间附加间距 px (默认 0; Radar 车速传 2, 用户 2026-12-03 令)
  int n = 0;
  int totalW = 0;
  for (const char* p = txt; *p; p++) {
    uint8_t c = (uint8_t)*p;
    if (c < 32 || c > 127) c = 32;
    totalW += (int)(widtbl_f7s[c - 32] * sx + 0.5f);
    n++;
  }
  if (n > 1) totalW += (int)(gap * (n - 1) + 0.5f);
  int totalH = (int)(48 * sy + 0.5f);
  int x0 = bx;
  if (datum == MC_DATUM) x0 = bx + (bw - totalW) / 2;
  else if (datum == MR_DATUM) x0 = bx + bw - totalW;
  int y0 = by + (bh - totalH) / 2;
  int cx = x0;
  for (const char* p = txt; *p; p++) {
    uint8_t c = (uint8_t)*p;
    if (c < 32 || c > 127) c = 32;
    int w = widtbl_f7s[c - 32];
    const uint8_t* data = chrtbl_f7s[c - 32];
    int pc = 0, di = 0;
    while (pc < w * 48) {
      uint8_t b = pgm_read_byte(data + di++);
      bool fg = (b & 0x80) != 0;
      int len = (b & 0x7F) + 1;
      if (fg) {
        int rem = len, cur = pc;
        while (rem > 0) {
          int px = cur % w, py = cur / w;
          int take = rem;
          if (px + take > w) take = w - px;
          int dx0 = cx + (int)(px * sx);
          int dx1 = cx + (int)((px + take - 1) * sx) + 1;
          int dy = y0 + (int)(py * sy);
          int dh = (int)((py + 1) * sy) - (int)(py * sy);
          if (dx1 > dx0 && dh > 0) tft.fillRect(dx0, dy, dx1 - dx0, dh, color);
          cur += take; rem -= take;
        }
      }
      pc += len;
    }
    cx += (int)(w * sx + 0.5f);
    if (p[1]) cx += (int)(gap + 0.5f);  // 字符间附加间距 (最后一个字符后不加)
  }
}
static void drawRetro(const GtState& s, bool force) {
  const uint16_t paper = rgb565(198, 186, 152);
  const uint16_t ink = rgb565(25, 31, 29);
  const uint16_t faint = rgb565(118, 116, 103);
  const uint16_t red = rgb565(178, 55, 39);
  static int prevSeg = -1;
  static bool prevWarn = false;
  static char prevSpeed[8] = "";
  static char prevBig[8] = "";  // 中央大字 (原挡位框) 上次值, 现为电压

  if (force) {
    tft.fillScreen(paper);
    tft.drawRoundRect(2, 2, 316, 47, 4, ink);
    tft.drawRoundRect(2, 52, 94, 106, 4, ink);
    tft.drawRoundRect(99, 52, 84, 106, 4, ink);
    tft.drawRoundRect(186, 52, 132, 106, 4, ink);
    tft.drawFastHLine(186, 87, 132, faint);
    tft.drawFastHLine(186, 122, 132, faint);
    tft.drawRoundRect(2, 161, 316, 39, 4, ink);
    tft.drawFastVLine(80, 161, 39, faint);
    tft.drawFastVLine(157, 161, 39, faint);
    tft.drawFastVLine(237, 161, 39, faint);
    tft.drawRoundRect(2, 203, 316, 35, 4, ink);
    tft.drawFastVLine(142, 203, 35, faint);
    tft.drawFastVLine(237, 203, 35, faint);
    // 标签改中文 (用户 2026-12-03 令, 只改文字, 位置/样式不动;
    //   右列三行、底行1、底行2 的 12px 标签底行会落在数值 pdVal 框顶行上,
    //   数值一变就被擦掉一行, 故这几处用 9px; 转速/车速/水温/油温无此问题, 用 12px,
    //   与 GT3 标签同字号; ESP/CVT 是标准缩写, 保留英文)
    // 56 号：转速/车速改 16px 4-bit 灰度，同坐标同 datum；
    //   电压不放大（NO-GO，留 12px）：16px 墨顶 y52 恰与中央大字框顶边 y52
    //   重合（同 ink 色），且压字主横画（字形行 2）落在 y53、与框顶边 0 行
    //   背景间隔——按 GPT 47 号规则不放大。12px 版墨顶 y53、主横画 y54，
    //   与框顶边之间有一行浅底，读作分离。证据见 56 号报告 §2.3。
    cjkLabelGray4(8, 8, "转速", ink, TL_DATUM);
    cjkLabelGray4(8, 59, "车速", ink, TL_DATUM);
    pdText(61, 143, "km/h", ink, PF_1, TL_DATUM);
    cjkLabel(141, 59, "电压", FONT_CJK_12, ink, MC_DATUM);  // 56 号 NO-GO，留 12px（见上注释）
    cjkLabel(192, 57, "车内温度", FONT_CJK_9, ink, TL_DATUM);
    cjkLabel(192, 92, "最快车速", FONT_CJK_9, ink, TL_DATUM);
    cjkLabel(192, 124, "平均车速", FONT_CJK_9, ink, TL_DATUM);
    cjkLabel(8, 166, "水温", FONT_CJK_9, ink, TL_DATUM);
    cjkLabel(86, 166, "平均油耗", FONT_CJK_9, ink, TL_DATUM);
    cjkLabel(163, 166, "本趟里程", FONT_CJK_9, ink, TL_DATUM);
    cjkLabel(243, 166, "进气温度", FONT_CJK_9, ink, TL_DATUM);
    // 右列上格与左下角互换 (用户 2026-12-03 令): 右列上格改车内温度, 左下角改本趟时间;
    // 底行2 字体/对齐统一 (用户 2026-12-03 令): 两格标签都 9px、y=208、左上对齐
    //   (油温原 12px 改 9px, 否则值框下移到 y=218 后会擦掉标签底行);
    //   两格值都 PF_1、MC 居中、值框统一 y=218 高 16, 基线一致
    cjkLabel(243, 208, "负荷", FONT_CJK_9, ink, TL_DATUM);
    // fix8 用户令: 左下空框加回运行时间 (覆盖 2026-12-05 删除留空决定)。
    cjkLabel(8, 208, "运行时间", FONT_CJK_9, ink, TL_DATUM);
    cjkLabel(148, 208, "油温", FONT_CJK_9, ink, TL_DATUM);
    // CVT 删掉 (用户 2026-12-03 令, 这格留空)
    prevSeg = -1; prevSpeed[0] = 0; prevBig[0] = 0;
  }
  // RPM 段 (源码 drawRetroRpm 原值: 28 段 x=58+9i, 7x17, y=24; 三角 x=258)
  int active = (s.rpmPct * 28 + 99) / 100;
  bool warn = (s.rpmPct >= REDLINE_PCT) || s.revLimit;
  bool warnPhase = warn && ((millis() / 166) % 2 == 0);
  uint16_t segOn = warnPhase ? TFT_WHITE : ink;
  if (force) {
    int mx = 58 + (int)(REDLINE_PCT / 100.0f * 9 * 27 + 0.5f) + 3;
    tft.fillTriangle(mx - 3, 17, mx + 3, 17, mx, 22, red);
  }
  if (force || warnPhase != prevWarn) {
    for (int i = 0; i < 28; i++) {
      if (i < active) tft.fillRect(58 + i * 9, 24, 7, 17, segOn);
      else { tft.fillRect(58 + i * 9, 24, 7, 17, paper); tft.drawRect(58 + i * 9, 24, 7, 17, faint); }
    }
    prevSeg = active; prevWarn = warnPhase;
  } else if (active != prevSeg) {
    if (active > prevSeg) { for (int i = prevSeg; i < active; i++) tft.fillRect(58 + i * 9, 24, 7, 17, segOn); }
    else { for (int i = active; i < prevSeg; i++) { tft.fillRect(58 + i * 9, 24, 7, 17, paper); tft.drawRect(58 + i * 9, 24, 7, 17, faint); } }
    prevSeg = active;
  }
  // RPM 值 (源码: ((rpm+25)/50)*50 四舍五入到 50, (5,25,49,20) font2 MC)
  // B8: 转速失效时显示 "--", 不再显示门控归零的 0。
  char rpmBuf[12];
  if (s.rpmValid) snprintf(rpmBuf, sizeof rpmBuf, "%d", ((s.rpm + 25) / 50) * 50);
  else snprintf(rpmBuf, sizeof rpmBuf, "--");
  pdVal(43, 5, 25, 49, 20, rpmBuf, s.revLimit ? red : ink, paper, PF_2, MC_DATUM);
  // 车速 (源码: (7,77,84,62) font7 x0.72/y0.82 MC)
  if (force || strcmp(s.speed, prevSpeed) != 0) {
    strncpy(prevSpeed, s.speed, sizeof(prevSpeed) - 1); prevSpeed[sizeof(prevSpeed) - 1] = 0;
    tft.fillRect(7, 77, 84, 62, paper);
    retroFont7(7, 77, 84, 62, s.speed, 0.72f, 0.82f, ink, MC_DATUM);
  }
  // 电压大字 (原挡位框 (104,76,74,72), 大小/颜色/位置照原挡位字; 电压 "13.8" 4 字符,
  //   font7 原始宽 32+32+12+32=108, x0.72 算出 78 超出 74 宽的格子,
  //   按实际塞进为准改用 x0.68/y0.78: 22+22+8+22=74 正好塞进; 无效显示 "--")
  if (force || strcmp(s.voltage, prevBig) != 0) {
    strncpy(prevBig, s.voltage, sizeof(prevBig) - 1); prevBig[sizeof(prevBig) - 1] = 0;
    tft.fillRect(104, 76, 74, 72, paper);
    bool digit = s.voltage[0] >= '0' && s.voltage[0] <= '9';
    if (digit) {
      retroFont7(104, 76, 74, 72, s.voltage, 0.68f, 0.78f, ink, MC_DATUM);
    } else {
      tft.setTextFont(4);
      tft.setTextSize(2);
      tft.setTextColor(ink, paper);
      tft.setTextDatum(MC_DATUM);
      tft.drawString(s.voltage, 104 + 74 / 2, 76 + 72 / 2);
      tft.setTextSize(1);
      tft.setTextDatum(TL_DATUM);
    }
  }
  // 右列三行 (源码: (190,68/103,124,17) font2 MR; (190,134,124,14) font2 MR;
  //   数据替换: 车内温度/最快车速/平均车速; 右列上格与左下角互换: 这格改车内温度;
  //   瞬时油耗 8.1 删掉 (用户 2026-12-03 令, 平均车速下面不画 8.1)
  pdVal(32, 190, 68, 124, 17, s.cabinTxt, ink, paper, PF_2, MR_DATUM);
  pdVal(33, 190, 103, 124, 17, s.tripMax, ink, paper, PF_2, MR_DATUM);
  pdVal(34, 190, 134, 124, 14, s.tripAvg, ink, paper, PF_2, MR_DATUM);
  // 底行1 (源码: (7/85/162/242,177,68/67/70/70,18) font2 MC;
  //   数据替换: 水温/平均油耗/本趟里程/进气温度, 百分之百能读到;
  //   第一格与中央大字互换: 中央大字改电压, 这格改回水温)
  pdVal(36, 7, 177, 68, 18, s.coolant, ink, paper, PF_2, MC_DATUM);
  pdVal(37, 85, 177, 67, 18, s.avgFuelTxt, ink, paper, PF_2, MC_DATUM);
  pdVal(38, 162, 177, 70, 18, s.tripKm, ink, paper, PF_2, MC_DATUM);
  pdVal(39, 242, 177, 70, 18, s.intakeTxt, ink, paper, PF_2, MC_DATUM);
  // 底行2: 左格运行时间 (fix8 加回, OBD 0x1F, H:MM:SS, 无数据 --;
  //   标签/值样式与同行负荷/油温一致: 9px 标签 + PF_1 MC 值);
  //   右格负荷 s.loadNum "45"。
  pdVal(41, 4, 218, 136, 16, s.runtimeTxt, ink, paper, PF_1, MC_DATUM);
  pdVal(40, 239, 218, 78, 16, s.loadNum, ink, paper, PF_1, MC_DATUM);
  // 底行2 右两格改温度数字显示 (原踏板条 B/T 位置, 只换内容):
  //   上行: 机油温度 s.oilTemp (VVT 22 111F); 下行 CVT 删掉, 留空
  pdVal(45, 144, 218, 92, 16, s.oilTemp, ink, paper, PF_1, MC_DATUM);
}

// ============================================================
// Radar (radar dial style, black bg, center dial)
// ============================================================
static void drawRadar(const GtState& s, bool force) {
  const uint16_t frame = rgb565(55, 59, 62);
  const uint16_t muted = rgb565(150, 154, 158);
  const uint16_t red = rgb565(255, 70, 52);
  const uint16_t orange = rgb565(255, 118, 25);
  static int prevSeg = -1;
  static bool prevFlash = false;

  // Center RPM ring: stock 36 fan segs (r 70-84, start 140 deg, sweep 260 deg), 5-stop gradient
  auto radarSegColor = [](float t) -> uint16_t {
    const float stops[5] = {0.0f, 0.3645f, 0.5832f, 0.81f, 1.0f};
    const uint8_t cols[5][3] = {{72,205,55},{130,225,45},{250,224,35},{255,126,22},{255,24,28}};
    if (t <= 0) return rgb565(cols[0][0], cols[0][1], cols[0][2]);
    if (t >= 1) return rgb565(cols[4][0], cols[4][1], cols[4][2]);
    for (int i = 0; i < 4; i++) {
      if (t >= stops[i] && t <= stops[i+1]) {
        float f = (t - stops[i]) / (stops[i+1] - stops[i]);
        uint8_t r = cols[i][0] + (uint8_t)((cols[i+1][0] - cols[i][0]) * f);
        uint8_t g = cols[i][1] + (uint8_t)((cols[i+1][1] - cols[i][1]) * f);
        uint8_t b = cols[i][2] + (uint8_t)((cols[i+1][2] - cols[i][2]) * f);
        return rgb565(r, g, b);
      }
    }
    return rgb565(cols[4][0], cols[4][1], cols[4][2]);
  };
  auto radarSeg = [&](int i, uint16_t color) {
    float c = (140.0f + i * (260.0f / 35.0f)) * M_PI / 180.0f;
    float h = (260.0f / 35.0f * 0.30f) * M_PI / 180.0f;
    for (float a = c - h; a <= c + h; a += 0.01f) {
      int x0 = 160 + (int)(cosf(a) * 70.0f), y0 = 108 + (int)(sinf(a) * 70.0f);
      int x1 = 160 + (int)(cosf(a) * 84.0f), y1 = 108 + (int)(sinf(a) * 84.0f);
      tft.drawLine(x0, y0, x1, y1, color);
    }
  };

  if (force) {
    tft.fillScreen(TFT_BLACK);
    tft.drawRoundRect(2, 20, 65, 179, 4, frame);
    tft.drawRoundRect(253, 20, 65, 179, 4, frame);
    tft.drawRoundRect(2, 203, 316, 35, 4, frame);
    tft.drawFastVLine(102, 204, 33, frame);
    tft.drawFastVLine(222, 204, 33, frame);
    tft.drawFastHLine(3, 64, 63, frame);
    tft.drawFastHLine(3, 108, 63, frame);
    tft.drawFastHLine(3, 152, 63, frame);
    tft.drawFastHLine(254, 64, 63, frame);
    tft.drawFastHLine(254, 108, 63, frame);
    tft.drawFastHLine(254, 152, 63, frame);
    // Center circle
    tft.fillCircle(160, 108, 88, TFT_BLACK);
    tft.drawCircle(160, 108, 88, rgb565(62, 65, 68));
    tft.drawCircle(160, 108, 86, rgb565(35, 38, 40));
    // Ticks (13, 140 deg start, 260 deg sweep)
    for (int i = 0; i < 13; i++) {
      float ang = (140.0f + 260.0f * i / 12.0f) * M_PI / 180.0f;
      float c = cosf(ang), sn = sinf(ang);
      int innerR = (i % 3 == 0) ? 60 : 63;
      int x0 = 160 + (int)(c * innerR), y0 = 108 + (int)(sn * innerR);
      int x1 = 160 + (int)(c * 68), y1 = 108 + (int)(sn * 68);
      tft.drawLine(x0, y0, x1, y1, (i % 3 == 0) ? TFT_WHITE : rgb565(85, 88, 92));
    }
    // 标签改中文 (用户 2026-12-03 令, 只改文字, 位置/样式不动; 原英文 PF_1 8px, 中文用 9px 最接近)
    cjkLabel(8, 25, "运行时间", FONT_CJK_9, muted, TL_DATUM);  // 用户 2026-12-03 令: 本趟时间改运行时间
    cjkLabel(8, 69, "进气温度", FONT_CJK_9, muted, TL_DATUM);
    cjkLabel(8, 113, "最快车速", FONT_CJK_9, muted, TL_DATUM);
    cjkLabel(8, 157, "平均车速", FONT_CJK_9, muted, TL_DATUM);
    cjkLabel(260, 25, "平均油耗", FONT_CJK_9, muted, TL_DATUM);
    cjkLabel(260, 69, "车内温度", FONT_CJK_9, muted, TL_DATUM);
    cjkLabel(258, 113, "本趟里程", FONT_CJK_9, muted, TL_DATUM);
    // 56 号：负荷 9px -> 16px 4-bit 灰度，同坐标同 datum（墨底 y170 距值框顶 y172 有 1 行）
    //   注：46 号 §9 误写此处为 12px，实测源码为 FONT_CJK_9；改动仍为批准的“负荷改 16px”
    cjkLabelGray4(258, 155, "负荷", muted, TL_DATUM);
    // 挡位删掉 (用户 2026-12-03 令, GEAR 标签和挡位大字都不画)
    pdText(160, 127, "km/h", muted, PF_1, MC_DATUM);  // 用户 2026-12-03 令: 转速组下移 10 + 车速-km/h 间距再 +3, 共下移 13 (原 114)
    // 56 号：中央转速 9px -> 12px 1-bit，同坐标同 datum（墨顶 y132 距 km/h 墨底 y129 有 2 行）
    cjkLabel(160, 138, "转速", FONT_CJK_12, muted, MC_DATUM);  // 用户 2026-12-03 令: 转速组下移 10 (原 128)
    // 底行左格改水温 (用户 2026-12-03 令, 原 BRAKE/ESP 删掉后加水温)
    cjkLabel(10, 208, "水温", FONT_CJK_9, muted, TL_DATUM);
    cjkLabel(110, 208, "瞬时油耗", FONT_CJK_9, muted, TL_DATUM);
    // 底行右格改电压 (用户 2026-12-03 令, 原 TYRE TEMP 删掉后加电压)
    cjkLabel(230, 208, "电压", FONT_CJK_9, muted, TL_DATUM);
    // Redline marker line (angle 140+260*81%=350.6 deg, r 65->87, sits in the gap between segs)
    float ra = (140.0f + 260.0f * REDLINE_PCT / 100.0f) * M_PI / 180.0f;
    tft.drawLine(160 + (int)(cosf(ra) * 65), 108 + (int)(sinf(ra) * 65),
                 160 + (int)(cosf(ra) * 87), 108 + (int)(sinf(ra) * 87), rgb565(255, 80, 42));
    // Brake/ESP lamps drawn in dynamic section (drawLampDot)
    prevSeg = -1; prevFlash = false;
  }

  // RPM ring incremental update (36 segs, lit = ceil(rpm%*36/100)); over-redline 3Hz white flash
  bool warn = (s.rpmPct >= REDLINE_PCT) || s.revLimit;
  bool flash = warn && ((millis() / 166) % 2 == 0);
  int active = (s.rpmPct * 36 + 99) / 100;
  if (force || active != prevSeg || flash != prevFlash) {
    if (force) { for (int i = 0; i < 36; i++) radarSeg(i, rgb565(48, 54, 58)); }
    else if (active < prevSeg) { for (int i = active; i < prevSeg; i++) radarSeg(i, rgb565(48, 54, 58)); }
    int start = (force || flash != prevFlash) ? 0 : prevSeg;
    for (int i = start; i < active; i++)
      radarSeg(i, flash ? TFT_WHITE : radarSegColor(i / 35.0f));
    prevSeg = active; prevFlash = flash;
  }

  // 挡位删掉 (用户 2026-12-03 令, GEAR 标签和挡位大字都不画)
  // Speed (源码: (115,121,90,39) font7 x0.66/y0.72 MC; 用户 2026-12-03 令上移到原挡位位置, y 121->71,
  //   中心 y=90.5 与原挡位框中心 y=91 一致; km/h、转速标签、转速值跟着上移 50, 相对间距不变)
  static char prevRadarSpeed[8] = "";
  if (force || strcmp(s.speed, prevRadarSpeed) != 0) {
    strncpy(prevRadarSpeed, s.speed, sizeof(prevRadarSpeed) - 1); prevRadarSpeed[sizeof(prevRadarSpeed) - 1] = 0;
    tft.fillRect(115, 71, 90, 39, TFT_BLACK);
    retroFont7(115, 71, 90, 39, s.speed, 0.66f, 0.72f, TFT_WHITE, MC_DATUM, 2.0f);  // 用户 2026-12-03 令: 字间距 +2px
  }
  // B8: 转速失效时显示 "--", 不再显示门控归零的 0。
  char rpmBuf[12];
  if (s.rpmValid) snprintf(rpmBuf, sizeof rpmBuf, "%d", ((s.rpm + 25) / 50) * 50);  // 源码: ((rpm+25)/50)*50 四舍五入到 50
  else snprintf(rpmBuf, sizeof rpmBuf, "--");
  pdVal(52, 127, 147, 66, 16, rpmBuf, s.revLimit ? red : orange, TFT_BLACK, PF_2, MC_DATUM);  // 用户 2026-12-03 令: 转速值下移 10 (原 y=137), 底 163 未顶圆圈底 196
  // Side bars: trip time / fuel remain / best speed / avg speed | fuel / range / trip km
  pdVal(53, 7, 36, 56, 24, s.runtimeTxt, TFT_WHITE, TFT_BLACK, PF_1, MC_DATUM);  // 用户 2026-12-03 令: 本趟时间改运行时间, 值改 PF_1 居中 (原 PF_2 16px 拉太高)
  pdVal(54, 7, 80, 56, 24, s.intakeTxt, TFT_WHITE, TFT_BLACK, PF_2, ML_DATUM);
  pdVal(55, 7, 124, 56, 24, s.tripMax, TFT_WHITE, TFT_BLACK, PF_2, ML_DATUM);  // 用户 2026-12-03 令: 左右值统一 PF_2 (原 PF_1)
  pdVal(56, 7, 168, 56, 24, s.tripAvg, TFT_WHITE, TFT_BLACK, PF_2, ML_DATUM);  // 用户 2026-12-03 令: 左右值统一 PF_2 (原 PF_1)
  pdVal(57, 257, 36, 57, 24, s.avgFuelTxt, TFT_WHITE, TFT_BLACK, PF_2, MR_DATUM);
  pdVal(58, 257, 80, 57, 24, s.cabinTxt, TFT_WHITE, TFT_BLACK, PF_2, MR_DATUM);
  pdVal(59, 257, 124, 57, 22, s.tripKm, TFT_WHITE, TFT_BLACK, PF_2, MR_DATUM);  // 用户 2026-12-03 令: 左右值统一 PF_2 (原 PF_1)
  // 踏板格换成负荷 (用户 2026-12-03 令, B/T 横条删掉, 改数值; 与右列其他格同格式: 标签左上、值右对齐)
  pdVal(63, 257, 172, 57, 24, s.loadNum, TFT_WHITE, TFT_BLACK, PF_2, MR_DATUM);
  // Bottom bar: coolant / inst fuel / voltage (用户 2026-12-03 令, 左右空格加水温/电压)
  pdVal(61, 6, 218, 92, 17, s.coolant, TFT_WHITE, TFT_BLACK, PF_2, MC_DATUM);
  pdVal(60, 106, 218, 112, 17, s.instFuel, TFT_WHITE, TFT_BLACK, PF_2, MC_DATUM);
  pdVal(62, 226, 218, 88, 17, s.voltage, TFT_WHITE, TFT_BLACK, PF_2, MC_DATUM);
}

// ============================================================
// Pocket (handheld pixel style, 4 greens)
// ============================================================
static void drawPocket(const GtState& s, bool force) {
  const uint16_t pale = rgb565(188, 205, 124);
  const uint16_t light = rgb565(154, 166, 92);
  const uint16_t light2 = rgb565(132, 146, 80);
  const uint16_t dark = rgb565(76, 95, 47);
  const uint16_t darkest = rgb565(23, 43, 18);
  static int prevSeg = -1;
  static bool prevWarn = false;
  static int prevThr = -1, prevBrk = -1;
  static uint16_t segColors[14];
  for (int i = 0; i < 14; i++) segColors[i] = darkest;

  auto dashedH = [&](int x, int y, int w, uint16_t c) {
    for (int i = 0; i < w; i += 12) tft.drawFastHLine(x + i, y, std::min(4, w - i), c);
  };
  auto dashedV = [&](int x, int y, int h, uint16_t c) {
    for (int i = 0; i < h; i += 12) tft.drawFastVLine(x, y + i, std::min(4, h - i), c);
  };

  if (force) {
    tft.fillScreen(light);
    tft.fillRect(5, 5, 310, 230, pale);
    // Top bar: trip time chip + fuel remain chip
    tft.fillRect(9, 14, 31, 18, darkest);
    tft.fillRect(172, 14, 31, 18, darkest);
    pdText(24, 23, "TRIP", pale, PF_1, MC_DATUM);
    pdText(188, 23, "FUEL", pale, PF_1, MC_DATUM);
    dashedH(8, 39, 304, dark);
    // Gear/speed dashed frame
    dashedH(7, 50, 158, dark); dashedH(7, 155, 158, dark);
    dashedV(7, 50, 105, dark); dashedV(165, 50, 105, dark);
    pdText(122, 127, "KM/H", darkest, PF_1, TL_DATUM);
    // Lap box
    tft.drawRoundRect(174, 49, 136, 106, 4, dark);
    dashedH(174, 84, 136, dark);
    dashedH(174, 118, 136, dark);
    pdText(178, 71, "BEST", darkest, PF_1, TL_DATUM);
    pdText(178, 105, "AVG", darkest, PF_1, TL_DATUM);
    pdText(178, 139, "TRIP", darkest, PF_1, TL_DATUM);
    // Fuel/brake/ESP frame
    dashedH(10, 162, 300, dark); dashedH(10, 231, 300, dark);
    dashedV(10, 162, 69, dark); dashedV(310, 162, 69, dark);
    dashedV(220, 162, 69, dark); dashedV(266, 162, 69, dark);
    pdText(198, 220, "FUEL", darkest, PF_1, MC_DATUM);
    pdText(243, 220, "BRAKE", darkest, PF_1, MC_DATUM);
    pdText(289, 220, "ESP", darkest, PF_1, MC_DATUM);
    pdText(18, 173, "RPM", darkest, PF_1, TL_DATUM);
    pdText(18, 204, "INST FUEL", darkest, PF_1, TL_DATUM);
    // Bottom bar (main panel already pale, no fill)
    pdText(8, 226, "TYRE", darkest, PF_1, ML_DATUM);
    prevSeg = -1; prevWarn = false; prevThr = -1; prevBrk = -1;
  }
  // Top bar values: trip time / fuel remain (right-aligned, same row as chips)
  pdVal(90, 52, 13, 118, 20, s.tripTime, darkest, pale, PF_2, MR_DATUM);
  pdVal(91, 215, 13, 92, 20, s.fuelRemain, darkest, pale, PF_2, MR_DATUM);
  // Gear/speed
  bool digit = s.gear[0] >= '1' && s.gear[0] <= '9';
  pdVal(92, 7, 54, 158, 58, s.gear, darkest, pale, digit ? PF_6 : PF_4, MC_DATUM);
  pdVal(93, 7, 116, 108, 30, s.speed, darkest, pale, PF_4, MC_DATUM);
  // Three rows: best speed / avg speed / trip time
  pdVal(94, 216, 59, 91, 24, s.tripMax, darkest, pale, PF_2, MR_DATUM);
  pdVal(95, 216, 93, 91, 24, s.tripAvg, darkest, pale, PF_2, MR_DATUM);
  pdVal(96, 216, 127, 91, 24, s.tripTime, darkest, pale, PF_2, MR_DATUM);
  // RPM seg bar (14 segs, redline triangle marker, fuel-cut 3Hz flash: lit segs pulse darkest/dark)
  bool warn = s.revLimit && ((millis() / 166) % 2 == 0);
  int active = (s.rpmPct * 14 + 99) / 100;
  for (int i = 0; i < 14; i++) segColors[i] = warn ? dark : darkest;
  segBar(24, 190, 14, 8, 12, 2, active, segColors, light, prevSeg, force || (warn != prevWarn));
  prevWarn = warn;
  // Redline triangle marker
  int rx = 24 + REDLINE_PCT * 138 / 100;
  tft.fillTriangle(rx - 3, 188, rx + 3, 188, rx, 182, darkest);
  // Inst fuel (replaces Delta; box 14 tall, does not cover tyre row below)
  pdVal(97, 78, 202, 90, 14, s.instFuel, darkest, pale, PF_2, MR_DATUM);
  // Fuel / brake / ESP (bottom row)
  pdVal(98, 176, 168, 44, 30, s.fuel, darkest, pale, PF_2, MC_DATUM);
  pdVal(99, 222, 168, 42, 30, s.brakeLamp < 0 ? "--" : (s.brakeLamp ? "ON" : "OFF"), darkest, pale, PF_FS12, MC_DATUM);
  pdVal(100, 268, 168, 42, 30, s.espLamp < 0 ? "--" : (s.espLamp ? "OFF" : "ON"), darkest, pale, PF_FS12, MC_DATUM);
  // Bottom bar: tyre 4 values (light green bg, dark tyre colors) + pedal bars
  pdVal(102, 40, 216, 30, 18, s.tire[0], tireColorLight(0), light, PF_1, MC_DATUM);
  pdVal(103, 72, 216, 30, 18, s.tire[1], tireColorLight(1), light, PF_1, MC_DATUM);
  pdVal(104, 104, 216, 30, 18, s.tire[2], tireColorLight(2), light, PF_1, MC_DATUM);
  pdVal(105, 136, 216, 30, 18, s.tire[3], tireColorLight(3), light, PF_1, MC_DATUM);
  pedalBarH(185, 218, 122, 7, s.brk < 0 ? 0 : s.brk, darkest, prevBrk, force);
  pedalBarH(185, 227, 122, 7, s.thr < 0 ? 0 : s.thr, darkest, prevThr, force);
}

// ============================================================
// Endurance (endurance race style, 14 shift LEDs + 3 columns)
// ============================================================
static void drawEndurance(const GtState& s, bool force) {
  const uint16_t panel = rgb565(23, 25, 24);
  const uint16_t line = rgb565(70, 74, 73);
  const uint16_t muted = rgb565(145, 149, 148);
  const uint16_t cyan = rgb565(0, 207, 255);
  const uint16_t magenta = rgb565(211, 21, 214);
  const uint16_t green = rgb565(0, 226, 115);
  const uint16_t yellow = rgb565(255, 225, 0);
  const uint16_t red = rgb565(255, 43, 50);
  static int prevLeds = -1;
  static bool prevWarn = false;
  static int prevThr = -1, prevBrk = -1;

  // Shift LEDs: 14 round LEDs
  auto drawLeds = [&](int lit, bool warn) {
    for (int i = 0; i < 14; i++) {
      int x = 76 + i * 13;
      uint16_t base = (i < 5) ? green : (i < 10) ? yellow : red;
      uint16_t c = (i < lit) ? (warn ? TFT_WHITE : base) : rgb565(24, 27, 27);
      tft.fillCircle(x, 11, 5, c);
      if (i == REDLINE_PCT * 14 / 100) tft.drawCircle(x, 11, 6, rgb565(255, 255, 179));
    }
  };

  if (force) {
    tft.fillScreen(TFT_BLACK);
    // Left column: trip km / fuel remain boxes
    tft.drawRoundRect(4, 23, 42, 34, 3, cyan);
    tft.drawRoundRect(50, 23, 42, 34, 3, magenta);
    pdText(25, 29, "LAP", cyan, PF_1, MC_DATUM);
    pdText(71, 29, "FUEL", magenta, PF_1, MC_DATUM);
    // Tyre box
    tft.drawRoundRect(4, 62, 88, 84, 4, line);
    tft.fillRect(28, 60, 40, 9, TFT_BLACK);
    pdText(48, 64, "TYRE", muted, PF_1, MC_DATUM);
    const int wx[] = {32, 50, 32, 50}, wy[] = {75, 75, 108, 108};
    for (int i = 0; i < 4; i++) tft.fillRoundRect(wx[i], wy[i], 11, 22, 3, rgb565(44, 47, 48));
    // Pedal boxes
    tft.fillRoundRect(4, 150, 42, 28, 4, rgb565(110, 28, 32));
    tft.fillRoundRect(50, 150, 42, 28, 4, rgb565(0, 88, 48));
    pdText(25, 153, "BRK", TFT_WHITE, PF_1, MC_DATUM);
    pdText(71, 153, "THR", TFT_WHITE, PF_1, MC_DATUM);
    // Fuel box
    tft.drawRoundRect(4, 182, 118, 54, 4, line);
    tft.fillRect(13, 180, 44, 9, TFT_BLACK);
    pdText(35, 184, "FUEL", muted, PF_1, MC_DATUM);
    // Center gear box
    tft.fillRoundRect(97, 23, 95, 104, 4, panel);
    tft.drawRoundRect(97, 23, 95, 104, 4, line);
    pdText(144, 30, "GEAR", muted, PF_1, MC_DATUM);
    // Speed white board
    tft.fillRoundRect(97, 131, 95, 27, 4, TFT_WHITE);
    pdText(177, 145, "KM/H", rgb565(48, 50, 49), PF_1, TL_DATUM);
    // RPM bar frame
    tft.drawRoundRect(97, 162, 95, 16, 3, line);
    // Right trip box
    tft.drawRoundRect(197, 23, 119, 155, 4, cyan);
    tft.fillRect(219, 20, 75, 9, TFT_BLACK);
    pdText(256, 24, "LAP TIMES", TFT_WHITE, PF_1, MC_DATUM);
    tft.drawFastHLine(197, 78, 119, rgb565(0, 83, 104));
    tft.drawFastHLine(197, 122, 119, rgb565(0, 83, 104));
    pdText(310, 70, "TRIP", muted, PF_1, MR_DATUM);
    pdText(310, 114, "BEST", muted, PF_1, MR_DATUM);
    pdText(310, 158, "AVG", muted, PF_1, MR_DATUM);
    // Bottom bar: inst fuel / brake / ESP
    tft.drawRoundRect(127, 182, 91, 54, 4, line);
    pdText(172, 190, "INST FUEL", muted, PF_1, MC_DATUM);
    tft.drawRoundRect(223, 182, 44, 54, 4, line);
    pdText(245, 190, "BRAKE", muted, PF_1, MC_DATUM);
    tft.drawRoundRect(272, 182, 44, 54, 4, line);
    pdText(294, 190, "ESP", muted, PF_1, MC_DATUM);
    prevLeds = -1; prevWarn = false; prevThr = -1; prevBrk = -1;
  }
  // Shift LEDs
  int lit = (s.rpmPct * 14 + 99) / 100;
  bool warn = s.revLimit && ((millis() / 166) % 2 == 0);
  if (force || lit != prevLeds || warn != prevWarn) {
    drawLeds(lit, warn);
    prevLeds = lit; prevWarn = warn;
  }
  // Left column values: trip km / fuel remain / tyre 4 values
  pdVal(110, 7, 34, 36, 20, s.tripKm, TFT_WHITE, TFT_BLACK, PF_FS12, MC_DATUM);
  pdVal(111, 53, 34, 36, 20, s.fuelRemain, TFT_WHITE, TFT_BLACK, PF_FS12, MC_DATUM);
  pdVal(112, 4, 78, 24, 16, s.tire[0], s.tireColor[0], TFT_BLACK, PF_2, MC_DATUM);
  pdVal(113, 61, 78, 24, 16, s.tire[1], s.tireColor[1], TFT_BLACK, PF_2, MC_DATUM);
  pdVal(114, 4, 111, 24, 16, s.tire[2], s.tireColor[2], TFT_BLACK, PF_2, MC_DATUM);
  pdVal(115, 61, 111, 24, 16, s.tire[3], s.tireColor[3], TFT_BLACK, PF_2, MC_DATUM);
  // Pedal values + fill bars
  char thrBuf[8], brkBuf[8];
  snprintf(thrBuf, sizeof thrBuf, "%d", s.thr < 0 ? 0 : s.thr);
  snprintf(brkBuf, sizeof brkBuf, "%d", s.brk < 0 ? 0 : s.brk);
  pdVal(116, 4, 162, 42, 14, s.brk < 0 ? "--" : brkBuf, TFT_WHITE, rgb565(110, 28, 32), PF_2, MC_DATUM);
  pdVal(117, 50, 162, 42, 14, s.thr < 0 ? "--" : thrBuf, TFT_WHITE, rgb565(0, 88, 48), PF_2, MC_DATUM);
  pedalBarH(4, 174, 34, 2, s.brk < 0 ? 0 : s.brk, red, prevBrk, force);
  pedalBarH(50, 174, 34, 2, s.thr < 0 ? 0 : s.thr, green, prevThr, force);
  // Fuel
  uint16_t fuelColor = !s.fuelValid ? TFT_DARKGREY
                       : s.fuelPct > 25 ? yellow
                       : s.fuelPct > 10 ? TFT_ORANGE : red;
  static int prevFuelPct = -1;
  if (force || s.fuelPct != prevFuelPct) {
    prevFuelPct = s.fuelPct;
    tft.fillRoundRect(10, 228, 106, 4, 2, rgb565(39, 41, 39));
    if (s.fuelValid) tft.fillRoundRect(10, 228, 106 * s.fuelPct / 100, 4, 2, fuelColor);
  }
  pdVal(118, 10, 194, 50, 20, s.fuel, fuelColor, TFT_BLACK, PF_2, ML_DATUM);
  // Range value/label moved up: old y=204/219 overlapped fuel bar (y=228) and each other's fill
  pdVal(119, 88, 192, 30, 20, s.rangeKm, TFT_WHITE, TFT_BLACK, PF_2, MC_DATUM);
  pdVal(130, 88, 214, 30, 12, "REM", muted, TFT_BLACK, PF_1, MC_DATUM);
  // Center gear/speed/RPM
  bool digit = s.gear[0] >= '1' && s.gear[0] <= '9';
  pdVal(121, 99, 36, 91, 88, s.gear, TFT_WHITE, panel, digit ? PF_8 : PF_6, MC_DATUM);
  pdVal(122, 101, 133, 61, 23, s.speed, TFT_BLACK, TFT_WHITE, PF_FS18, MC_DATUM);
  char rpmBuf[16];
  snprintf(rpmBuf, sizeof rpmBuf, "%d RPM", (s.rpm / 50) * 50);
  pdVal(123, 99, 163, 91, 14, rpmBuf, s.revLimit ? red : muted, TFT_BLACK, PF_FS9, MC_DATUM);
  // Right trip 3 rows: time / best speed / avg speed
  pdVal(124, 201, 39, 111, 26, s.tripTime, TFT_WHITE, TFT_BLACK, PF_FS12, MC_DATUM);
  pdVal(125, 201, 83, 111, 26, s.tripMax, TFT_WHITE, TFT_BLACK, PF_FS12, MC_DATUM);
  pdVal(126, 201, 127, 111, 26, s.tripAvg, TFT_WHITE, TFT_BLACK, PF_FS12, MC_DATUM);
  // Bottom bar: inst fuel / brake / ESP
  pdVal(127, 130, 199, 85, 29, s.instFuel, TFT_WHITE, TFT_BLACK, PF_FS12, MC_DATUM);
  pdVal(128, 231, 202, 28, 23, s.brakeLamp < 0 ? "--" : (s.brakeLamp ? "ON" : "OFF"), muted, TFT_BLACK, PF_FS9, MC_DATUM);
  pdVal(129, 280, 202, 28, 23, s.espLamp < 0 ? "--" : (s.espLamp ? "OFF" : "ON"), muted, TFT_BLACK, PF_FS9, MC_DATUM);
}

// ============================================================
// 分发
// ============================================================
void gt7Draw(uint8_t themeIdx, bool force) {
  GtState s;
  buildState(s);
  switch (themeIdx % 3) {
    case 0: drawGt3(s, force); break;
    case 1: drawRetro(s, force); break;
    case 2: drawRadar(s, force); break;
  }
}

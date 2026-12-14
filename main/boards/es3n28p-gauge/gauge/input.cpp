// Copyright (c) 2026 抖音搜索啊赛 (Douyin search Asai) / rossi9380 - Qashqai OBD Gauge (see NOTICE / LICENSE)
// ============================================================
// 单按钮导航实现 (IO3)
// ============================================================
#include "input.h"
#include "ui.h"
#include "data.h"
#include "store.h"
#include "obd.h"     // canToggleRecord
#include "canbus.h"
#include "audio.h"     // 切页音效 (2026-12-08: 短按切页成功响一声 OGG_POPUP)
#include "gauge_bridge.h"  // 二期：长按 1 秒唤醒小智
#include "config.h"        // 引脚唯一出处 (板级 config.h)

NavState g_nav;
uint16_t inputLong1Ms = 1000;
uint16_t inputLong3Ms = 3000;

// 本地名保留 (调用点/主机测试认这组名字), 数值只认 config.h。
#define BTN_PIN GAUGE_PAGE_BUTTON_GPIO  // 外接 12mm 换页按钮 (IO3)
#define BOOT_PIN BOOT_BUTTON_GPIO       // 板载 BOOT (IO0, 调试用)

// ---------------- 内部: 动作 ----------------
// fix26 (Claude fix25b 审计 P1-5): 清码确认状态。原 s_clearArmMs 是 actLong3
// 内 static, 短按关横幅 (uiAlertAck) 不清它, 用户以为已取消, 10 秒内再长按
// 3 秒仍会真清。现提为文件级, 任何取消动作 (短按/长按1秒/切页/进监听)
// 一律清零; 第二次长按还须确认横幅仍在屏上才执行 (见 actLong3)。
static uint32_t s_clearArmMs = 0;
static uint8_t s_clearArmPage = 0;  // 武装时的页号: 串口/语音切页不走 actNextPage, 靠页号变化识别
static void clearArmCancel() { s_clearArmMs = 0; }

static void actNextPage() {
  clearArmCancel();  // 切页即取消清码确认 (BOOT/短按切页都走这里)
  uiNextPage();
  storeSavePage(g_page);
}

static void actShort() {
  clearArmCancel();  // 短按 = 取消清码确认 (含关横幅那一下)
  if (g_selfTest) { uiSetSelfTest(false); Serial.println("[BTN] 跳过自检"); return; }
  if (uiAlertActive()) { uiAlertAck(); return; }
  // 二期：2026-12-08 起小智页进短按循环, 小智页上短按切到下一页
  // (退出小智页只走 20 秒空闲回落, 不再由短按触发)。
  if (g_mode != MODE_NORMAL) return;  // P2-34: 监听模式下短按无操作 (与 inputNextPage 一致)
  // 其他页: 短按切下一页；切页成功响一声（切页音效，只在短按切页成功时响一次；
  // 自检跳过/横幅确认/监听模式均不经过这里，不响）。
  actNextPage();
  audioPageBeep();
}

static void actLong1() {
  clearArmCancel();  // 长按 1 秒 (唤醒小智/关横幅) 同样取消清码确认
  if (g_selfTest) { uiSetSelfTest(false); return; }
  if (uiAlertActive()) { uiAlertAck(); return; }
  // 二期：长按 1 秒 = 小智唤醒（切小智页 + 开始聆听）；已在小智页上则重新聆听
  GaugeBridge::GetInstance().WakeXiaozhi();
}

static void actLong3() {
  // 2026-12-10 fix1 (GPT 27 段第二轮补证): 自检保护在最前——自检期间长按
  // 只退出自检, 不触发录制/清码 (与 actShort/actLong1 一致, P2-35)。
  if (g_selfTest) { uiSetSelfTest(false); return; }
  // 两分支 (按模式分, 无页号门控——任意页上长按 3 秒都按模式走):
  // 监听模式 = 录制开关; 正常模式且有故障码 = 清码 (过 doClearDtc 三重保险
  // + 60 秒数据新鲜度)。无故障码时不做任何事。
  if (g_mode == MODE_CAN_LISTEN) {
    clearArmCancel();  // 监听模式长按是录制开关, 不保留清码确认
    canToggleRecord();
    return;
  }
  if (g_vd.dtcCount > 0) {
    // fix22 清码防误触: 第一次长按3秒只上屏确认 (10秒窗口), 窗口内再长按3秒
    // 才真清。停车想唤醒按过头不会误清存码/误重置就绪。串口 CLEARDTC 不受此限。
    // fix26 P1-5: 短按/长按1秒/切页已清零 s_clearArmMs (取消即撤销); 这里再
    // 加一道: 确认横幅不在屏上 (被关/被抑制/已过期) 时不接受第二次长按,
    // 按第一次处理重新上屏确认, 绝不静默执行。
    uint32_t now = millis();
    if (s_clearArmMs == 0 || (uint32_t)(now - s_clearArmMs) > 10000 ||
        !uiAlertActive() || g_page != s_clearArmPage) {
      char buf[48];
      snprintf(buf, sizeof buf, "清存码%u个? 再长按3秒确认", g_vd.dtcCount);
      uiShowAlertHold(buf, C_AMBER, 10000);  // fix22 与确认窗口同长
      if (!uiAlertActive()) {
        // 横幅被 60 秒确认抑制期挡下没上屏: 不武装, 免得无提示状态下
        // 第二次长按直接清码 (安全方向; 抑制期过后重新长按即可)。
        clearArmCancel();
        Serial.println("[DTC] 清码确认横幅被抑制未上屏, 本次不武装");
        return;
      }
      s_clearArmMs = now;
      s_clearArmPage = g_page;
      Serial.println("[DTC] 清码待确认: 10秒内再长按3秒执行");
      return;
    }
    s_clearArmMs = 0;
    doClearDtc();
    return;
  }
  clearArmCancel();  // 无故障码时长按不留确认状态
}

// ---------------- IO3 状态机 ----------------
static bool s_btnLast = true;  // INPUT_PULLUP: HIGH=松开
static uint32_t s_btnDownMs = 0;
static uint32_t s_lastActivityMs = 0;  // fix23
uint32_t inputLastActivityMs() { return s_lastActivityMs; }

void inputTask() {
  // 动作按松开时的总按住时长判定 (避免 3 秒长按在 1 秒处先触发长按 1 秒的冲突):
  //   <1s 短按 / 1-3s 长按 1 秒 / >=3s 长按 3 秒; <50ms 抖动忽略
  bool pressed = digitalRead(BTN_PIN) == LOW;
  uint32_t now = millis();
  if (pressed && s_btnLast) {  // 按下
    s_btnDownMs = now;
    s_lastActivityMs = now;  // fix23
  }
  if (!pressed && !s_btnLast) {  // 松开
    uint32_t dur = now - s_btnDownMs;
    if (dur >= 50 && dur < inputLong1Ms) actShort();
    else if (dur >= inputLong1Ms && dur < inputLong3Ms) actLong1();
    else if (dur >= inputLong3Ms) actLong3();
  }
  s_btnLast = !pressed;
}

// ---------------- BOOT 键 (桌面调试切页) ----------------
// P1-30: 只留中断通路, 轮询通路已删。双通道会重复触发同一次按键:
// 按下时中断切一页, 松开时轮询 (dur>=50ms 且距上次切换 >=300ms) 又切一页。
// 中断沿 50ms 消抖 + 任务侧 300ms 切换守卫: 按住 >=300ms 只切一页。
static volatile bool s_bootIsrFired = false;
static volatile uint32_t s_bootIsrMs = 0;  // 上次中断沿时间 (消抖用)
static void IRAM_ATTR bootIsr() {
  uint32_t now = millis();
  if ((int32_t)(now - s_bootIsrMs) >= 50) {  // 20–50ms 消抖: 忽略抖动沿
    s_bootIsrMs = now;
    s_bootIsrFired = true;
  }
}
static uint32_t s_bootLastSwitchMs = 0;

void inputNextPage() {
  if (g_selfTest) { uiSetSelfTest(false); return; }
  if (g_mode != MODE_NORMAL) return;
  actNextPage();
  // 二期功能 11（C 组 2026-12-10）：BOOT 短按切页也响一声，与 12mm 按钮一致。
  // 注意：2026-12-08 旧版（V-B 固件 c77214f8）规格写的是“串口/BOOT 切页不响”，
  // 本次按二期准备任务指令补上；若用户坚持 BOOT 不响，删本行即可。
  audioPageBeep();
}

void inputBootTask() {
  if (!s_bootIsrFired) return;
  s_bootIsrFired = false;
  uint32_t now = millis();
  if ((int32_t)(now - s_bootLastSwitchMs) >= 300) {  // 按住 >=300ms 只切一页
    inputNextPage();
    s_bootLastSwitchMs = now;
    Serial.printf("[BOOT] 切到第 %d 页\n", g_page + 1);
  }
}

void inputBegin() {
  pinMode(BTN_PIN, INPUT_PULLUP);
  pinMode(BOOT_PIN, INPUT_PULLUP);
  attachInterrupt(digitalPinToInterrupt(BOOT_PIN), bootIsr, FALLING);
}

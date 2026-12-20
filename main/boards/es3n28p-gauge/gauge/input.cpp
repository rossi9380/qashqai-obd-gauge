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
#include <driver/gpio.h>   // fix29 C1: ISR 内 gpio_get_level 读 IO3 边沿电平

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
// fix29 C1: 原轮询 + dur>=50ms 门槛丢短按——20-49ms 的真实点按被当抖动
// 忽略, 且按下+松开都落在两次轮询之间时整下丢失 (gauge 循环一轮含
// UI/OBD, 间隔可达数十 ms; fix29 C2 后每轮还至少让出 1 tick)。
// 改为边沿锁存: CHANGE 中断把每个边沿的时刻+电平锁进环形队列,
// inputTask 按时间戳回放去抖, 轮询间隔不再影响捕获:
//   - 相邻边沿间隔 <kBtnDebounceMs 的一串边沿算一个抖动簇, 簇静默
//     >=kBtnDebounceMs 后按簇末电平确认; 簇末电平回到原稳定态 =
//     纯抖动/毛刺, 不产生动作 (防误触不靠拉长最短按压)。
//   - 按压时长 = 松开簇首边沿 - 按下簇首边沿 (抖动不虚增时长,
//     1s/3s 长按边界口径不变)。
//   - 最短有效按压 kBtnMinPressMs=20ms: 20-49ms 点按恢复为短按,
//     <20ms 仍按毛刺忽略。两次点按间隔 <12ms 会并成一下——人手
//     做不到, 与抖动不可区分, 按抖动处理。
static constexpr uint32_t kBtnDebounceMs = 12;
static constexpr uint32_t kBtnMinPressMs = 20;
struct BtnEdge {
  uint32_t ms;
  bool pressed;  // INPUT_PULLUP: LOW=按下
};
// fix30: 16->64 沿。抖动簇一簇可达十余沿, gauge 循环被 OBD
// 窗口/渲染占住数十 ms 时 15 沿易溢出整下作废; 64 沿 (每沿
// 8B 共 512B) 覆盖数簇抖动+连按, 溢出重同步逻辑不变。
static constexpr uint8_t kBtnEdgeCap = 64;  // 留一格判空, 实际存 63 沿
static volatile BtnEdge s_btnEdges[kBtnEdgeCap];
static volatile uint8_t s_btnEdgeHead = 0;  // ISR 写
static volatile uint8_t s_btnEdgeTail = 0;  // inputTask 读
static volatile bool s_btnEdgeOverflow = false;

static void IRAM_ATTR btnPushEdge(bool pressed) {
  uint8_t next = (uint8_t)((s_btnEdgeHead + 1) % kBtnEdgeCap);
  if (next == s_btnEdgeTail) {  // 满: 丢沿并标记, inputTask 重同步
    s_btnEdgeOverflow = true;
    return;
  }
  s_btnEdges[s_btnEdgeHead].ms = millis();
  s_btnEdges[s_btnEdgeHead].pressed = pressed;
  s_btnEdgeHead = next;
}
static void IRAM_ATTR btnIsr() {
  btnPushEdge(gpio_get_level((gpio_num_t)BTN_PIN) == 0);
}

static bool s_btnStablePressed = false;  // 去抖确认后的稳定态 (初值松开)
static uint32_t s_btnDownMs = 0;         // 按下簇首边沿时刻
static bool s_btnDownValid = false;      // s_btnDownMs 是否来自真实按下簇
static bool s_btnClusterActive = false;
static uint32_t s_btnClusterStartMs = 0;
static uint32_t s_btnClusterLastMs = 0;
static bool s_btnClusterFinalPressed = false;
static uint32_t s_lastActivityMs = 0;  // fix23
uint32_t inputLastActivityMs() { return s_lastActivityMs; }

static void btnConfirmCluster() {
  if (!s_btnClusterActive) return;
  s_btnClusterActive = false;
  if (s_btnClusterFinalPressed == s_btnStablePressed) return;  // 纯抖动/毛刺
  s_btnStablePressed = s_btnClusterFinalPressed;
  if (s_btnStablePressed) {  // 按下确认
    s_btnDownMs = s_btnClusterStartMs;
    s_btnDownValid = true;
    s_lastActivityMs = s_btnClusterStartMs;  // fix23: 记真实按下时刻
    return;
  }
  // 松开确认: 动作按总按住时长判定 (避免 3 秒长按在 1 秒处先触发
  // 长按 1 秒的冲突): 20ms-1s 短按 / 1-3s 长按 1 秒 / >=3s 长按 3 秒。
  if (!s_btnDownValid) return;  // 重同步后无按下起点, 不猜时长不动作
  s_btnDownValid = false;
  uint32_t dur = s_btnClusterStartMs - s_btnDownMs;
  if (dur >= kBtnMinPressMs && dur < inputLong1Ms) actShort();
  else if (dur >= inputLong1Ms && dur < inputLong3Ms) actLong1();
  else if (dur >= inputLong3Ms) actLong3();
}

void inputTask() {
  if (s_btnEdgeOverflow) {
    // 边沿丢失过 (抖动风暴或任务长时间没跑): 丢弃队列与未确认簇,
    // 按当前电平重同步稳定态; 按下起点作废, 本次松开不触发动作,
    // 免得把残缺时长误判成短按/长按。
    s_btnEdgeOverflow = false;
    s_btnEdgeTail = s_btnEdgeHead;
    s_btnClusterActive = false;
    s_btnDownValid = false;
    s_btnStablePressed = digitalRead(BTN_PIN) == LOW;
    if (s_btnStablePressed) s_lastActivityMs = millis();
    return;
  }
  while (s_btnEdgeTail != s_btnEdgeHead) {
    BtnEdge e;
    e.ms = s_btnEdges[s_btnEdgeTail].ms;
    e.pressed = s_btnEdges[s_btnEdgeTail].pressed;
    s_btnEdgeTail = (uint8_t)((s_btnEdgeTail + 1) % kBtnEdgeCap);
    if (!s_btnClusterActive) {
      if (e.pressed == s_btnStablePressed) continue;  // 孤立同态沿忽略
      s_btnClusterActive = true;
      s_btnClusterStartMs = e.ms;
      s_btnClusterLastMs = e.ms;
      s_btnClusterFinalPressed = e.pressed;
    } else if ((uint32_t)(e.ms - s_btnClusterLastMs) < kBtnDebounceMs) {
      s_btnClusterLastMs = e.ms;  // 簇内抖动: 只更新末沿/末电平
      s_btnClusterFinalPressed = e.pressed;
    } else {
      btnConfirmCluster();  // 上一簇已静默够久, 先确认再开新簇
      if (e.pressed != s_btnStablePressed) {
        s_btnClusterActive = true;
        s_btnClusterStartMs = e.ms;
        s_btnClusterLastMs = e.ms;
        s_btnClusterFinalPressed = e.pressed;
      }
    }
  }
  // 最后一簇静默 >=去抖窗即确认 (长按的按下确认、松开动作都在此落地,
  // 最多比真实边沿晚一轮轮询 + 12ms)。
  if (s_btnClusterActive &&
      (uint32_t)(millis() - s_btnClusterLastMs) >= kBtnDebounceMs) {
    btnConfirmCluster();
  }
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
  // fix29 C1: IO3 双边沿锁存 (见上方状态机说明)。
  attachInterrupt(digitalPinToInterrupt(BTN_PIN), btnIsr, CHANGE);
  // 开机时已按住: 无边沿可锁, 补一个按下沿, 与原轮询首轮见到按下
  // 等价 (时长从开机起算); 松开沿随后由中断正常锁存。
  if (digitalRead(BTN_PIN) == LOW) btnPushEdge(true);
  attachInterrupt(digitalPinToInterrupt(BOOT_PIN), bootIsr, FALLING);
}

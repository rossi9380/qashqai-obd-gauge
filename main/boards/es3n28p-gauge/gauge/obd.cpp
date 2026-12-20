// Copyright (c) 2026 抖音搜索啊赛 (Douyin search Asai) / rossi9380 - Qashqai OBD Gauge (see NOTICE / LICENSE)
// ============================================================
// OBD (TWAI) + UDS 0x22 + DTC + CAN 监听模式
// 板子: ES3N28P, CAN 模块 TX=IO14 / RX=IO21
// ============================================================
#include "obd.h"
#include "canbus.h"
#include "store.h"  // storageCleanupIfNeeded: 录制前先腾地方
#include "dtc_table.h"  // obdDtcDesc 复用二期 DTC 对照表
#include "input.h"  // L: obdReadDtc 切片等待时轮询按键 (inputTask, 同 gauge 任务)
#include <driver/twai.h>
#include <LittleFS.h>

// V-A.3 协调员合 patch (F2 P2-24 分支 a 接线): 监听页原始帧环喂入 (定义在 ui.cpp, 声明见 ui.h)。
// 此处只前向声明、不 include ui.h (ui.h 带 TFT_eSPI, 主机 obd 测试无该桩)。
void uiNoteRawFrame(uint32_t id, uint8_t dlc, const uint8_t* data);
// DTC-N10 (V-A.4 方案①): 只复位 DTC 告警基线标志 (定义在 ui.cpp, 声明见 ui.h)。
// 同样只前向声明、不 include ui.h。
void uiResetDtcBaseline();

// CAN 引脚只认板级 config.h (CAN_TX_PIN=IO14 / CAN_RX_PIN=IO21),
// 不再本地兜底定义, 防两处数值漂移。
#include "config.h"

// ---------------- Mode 01 PID 定义 ----------------
static float cvRPM   (uint8_t A, uint8_t B) { return (A * 256.0f + B) / 4.0f; }
static float cvSpeed (uint8_t A, uint8_t B) { (void)B; return (float)A; }
static float cvTemp  (uint8_t A, uint8_t B) { (void)B; return (float)A - 40.0f; }
static float cvMAP   (uint8_t A, uint8_t B) { (void)B; return (float)A; }
static float cvTiming(uint8_t A, uint8_t B) { (void)B; return (float)A / 2.0f - 64.0f; }
static float cvPct   (uint8_t A, uint8_t B) { (void)B; return (float)A * 100.0f / 255.0f; }
static float cvVolt  (uint8_t A, uint8_t B) { return (A * 256.0f + B) / 1000.0f; }
static float cvMAF   (uint8_t A, uint8_t B) { return (A * 256.0f + B) / 100.0f; }
static float cvTrim  (uint8_t A, uint8_t B) { (void)B; return ((float)A - 128.0f) * 100.0f / 128.0f; }
static float cvO2V   (uint8_t A, uint8_t B) { (void)B; return (float)A * 0.005f; }
static float cvLambda(uint8_t A, uint8_t B) { return (A * 256.0f + B) / 32768.0f; }
static float cvFuelRate(uint8_t A, uint8_t B) { return (A * 256.0f + B) * 0.05f; }
static float cvRailKpa(uint8_t A, uint8_t B) { return (A * 256.0f + B) * 10.0f; }  // P0-1: 0x23 轨压单位为 kPa, 非 MPa
static float cvRuntime(uint8_t A, uint8_t B) { return (float)(A * 256 + B); }
// 2026-12-11 诊断追加: MIL (Mode 01 PID 0x01, 4 字节响应 [A B C D],
// 只取 A 字节 bit7: 1=故障灯亮, 0=灭; A 低 7 位是 DTC 个数, 不在此取)。
// obdQuery 已支持 expLen=4 (needDlc=7, raw4 全取, 见 pidExpLen 0x00/0x20/0x40
// 前例); conv 只收 A、B 两字节, 对 MIL 已够用, 不改 PidDef2/解析逻辑。
static float cvMil(uint8_t A, uint8_t B) { (void)B; return (A & 0x80) ? 1.0f : 0.0f; }

struct PidDef2 {
  uint8_t pid;
  float (*conv)(uint8_t, uint8_t);
  uint16_t intervalMs;
  float* dest;       // 写入 g_vd 的目标 (空=只记 pids[])
  uint8_t expLen;    // P1-2: 该 PID 期望的数据字节数 (1=单字节, 2=双字节); 响应帧须 DLC>=3+expLen
};

static PidInfo s_pids[PID_N];
static bool s_support[0x61] = {false};
static bool s_supportKnown = false;
// P1-1: 支持探测分段独立状态 (0x00/0x20/0x40 各一段, 互不拖累)
enum SegState : uint8_t { SEG_UNPROBED, SEG_PROBED, SEG_GIVEN_UP };
static SegState s_segState[3] = {SEG_UNPROBED, SEG_UNPROBED, SEG_UNPROBED};
static uint8_t s_segFail[3] = {0, 0, 0};
// 跨文件接口 A (P1-32 熄火状态机用): 仅在对应 PID 成功读取时更新
static uint32_t s_lastRpmOkMs = 0;
static uint32_t s_lastSpeedOkMs = 0;

// fix26 (Claude fix25b 审计 P1-3): 慢 PID 降频给转速/车速让路。原表合计
// 需求 46.6 次/秒 (UDS 另 12.3), 超过 loop 供给 (25ms/轮=40 次/秒, 每轮
// 最多一查), 轮转排队把转速实际刷新拖到 0.6-1.5 秒 (设定 150ms)。
// 现: 水温/进气/燃油修正/氧传感/lambda/轨压 1s->2s, MAP/点火角 300->500ms,
// 节气门指令 500ms->1s; UDS 巡航设定/CVT 三油压 2s->5s, 滑差 1s->2s。
// 合计需求 Mode01 38.9 + UDS 10.6 = 49.5 次/秒 (全支持最坏情形; 实车
// 支持子集更少)。调度侧转速/车速到期优先 (见 obdTask), 慢项按逾期比例
// 公平分享剩余轮次, 不再严格交替空转。
static PidDef2 s_defs[PID_N] = {
  // pid, conv, intervalMs, dest, expLen (1=单字节, 2=双字节)
  {0x0C, cvRPM,     150,  &g_vd.rpm, 2},
  {0x0D, cvSpeed,   150,  &g_vd.speed, 1},
  {0x05, cvTemp,    2000, &g_vd.coolant, 1},
  {0x42, cvVolt,    500,  &g_vd.voltage, 2},
  {0x0B, cvMAP,     500,  &g_vd.mapKpa, 1},
  {0x0F, cvTemp,    2000, &g_vd.intakeTemp, 1},
  {0x0E, cvTiming,  500,  &g_vd.timing, 1},
  {0x11, cvPct,     300,  &g_vd.throttle, 1},
  {0x04, cvPct,     500,  &g_vd.load, 1},
  {0x10, cvMAF,     300,  &g_vd.maf, 2},
  {0x49, cvPct,     300,  &g_vd.pedal, 1},
  {0x06, cvTrim,    2000, &g_vd.stft, 1},
  {0x07, cvTrim,    2000, &g_vd.ltft, 1},
  {0x14, cvO2V,     2000, &g_vd.o2b1, 1},
  {0x15, cvO2V,     2000, &g_vd.o2b2, 1},
  {0x4D, cvPct,     1000, &g_vd.thrCmd, 1},
  {0x34, cvLambda,  2000, &g_vd.lambda_, 2},
  {0x5E, cvFuelRate,1000, &g_vd.fuelRate, 2},
  {0x23, cvRailKpa, 2000, &g_vd.railPress, 2},
  {0x2F, cvPct,     5000, &g_vd.fuelLevel, 1},
  {0x46, cvTemp,    5000, &g_vd.ambTemp, 1},
  {0x1F, cvRuntime, 1000, &g_vd.runtimeS, 2},
  // 2026-12-11 诊断追加: MIL (Mode 01 PID 0x01, J1979 强制支持, 5 秒一查;
  // dest 空=只记 pids[], 诊断页走 obdPidValid/Value(P_MIL); expLen=4 走
  // obdQuery 已有 4 字节路径, 不改解析。轮询自动拾取 (obdTask support 门控)。
  {0x01, cvMil,     5000, nullptr, 4},
};

// ---------------- UDS DID 定义 (0x22 / 0x21) ----------------
// 目标 ECU: ECM 7E0->7E8, TCM 7E1->7E9, ABS 740->760, TPMS 758->778
// 地址核对 (research/nissan-qashqai-pids-verified.md):
//   22 1214 真扭矩在 TCM 侧 7E1 (不是 ECM); 22 2C04 速比在 ECM 侧 7E0
//   22 0201-0204 胎压在 TPMS 758; 22 111F/122B/1186/2079/2095/1307/1313 在 ECM
//   22 110C/110A/110B/110E 在 TCM; 21 01/21 03 (Mode 0x21) 在 TCM
struct UdsDef {
  uint16_t did;    // 0x22: 两字节 DID; 0x21: 一字节 local ID
  uint8_t  svc;    // 0x22 或 0x21
  uint16_t txId, rxId;
  uint16_t intervalMs;
  uint8_t  kind;
  uint8_t  expLen;  // P1-4: 期望 DID 数据字节数 (即 payloadLen); 按 applyUds 实际用量定义
};
static const UdsDef s_uds[] = {
  // did, svc, txId, rxId, intervalMs, kind, expLen
  {0x1214, 0x22, 0x7E1, 0x7E9, 1000, 0, 2},   // 真扭矩 x/10 N·m (TCM, ECU 扭矩模型输出)
  {0x1208, 0x22, 0x740, 0x760, 1000, 1, 2},   // 转向角 x/10 度 (ABS, 有符号)
  {0x1305, 0x22, 0x740, 0x760, 1000, 2, 1},   // 刹车开关 bit5 (ABS)
  {0x110C, 0x22, 0x7E1, 0x7E9, 2000, 3, 1},   // CVT 油温 x-40 (TCM)
  {0x2C04, 0x22, 0x7E0, 0x7E8, 2000, 4, 2},   // 挡位速比 /100 (ECM, 未验证)
  {0x1186, 0x22, 0x7E0, 0x7E8, 5000, 5, 1},   // 剩余燃油 x L (ECM)
  {0x0201, 0x22, 0x758, 0x778, 5000, 6, 2},   // 左前胎压 x/4 psi (TPMS, 已验证)
  {0x0202, 0x22, 0x758, 0x778, 5000, 7, 2},   // 右前胎压 (TPMS, 已验证)
  {0x0203, 0x22, 0x758, 0x778, 5000, 8, 2},   // 左后胎压 (TPMS, 已验证)
  {0x0204, 0x22, 0x758, 0x778, 5000, 9, 2},   // 右后胎压 (TPMS, 已验证)
  {0x111F, 0x22, 0x7E0, 0x7E8, 2000, 10, 2},  // VVT 机油温 x-50 (ECM, 已验证)
  {0x2079, 0x22, 0x7E0, 0x7E8, 1000, 11, 1},  // 手刹 bit3 / 倒挡 bit6 (ECM)
  {0x122B, 0x22, 0x7E0, 0x7E8, 5000, 12, 2},  // 巡航设定车速 x*9/160 (ECM, 已验证)
  {0x1209, 0x22, 0x7E0, 0x7E8, 500,  13, 2},  // 制动总泵压力 原始值 (ECM, 换算未给出)
  {0x110A, 0x22, 0x7E1, 0x7E9, 5000, 14, 2},  // 从动轮压力 x*25 kPa (TCM)
  {0x110B, 0x22, 0x7E1, 0x7E9, 5000, 15, 2},  // 主动轮压力 x*25 kPa (TCM)
  {0x110E, 0x22, 0x7E1, 0x7E9, 5000, 16, 2},  // 主油压 x*25 kPa (TCM)
  {0x2095, 0x22, 0x7E0, 0x7E8, 5000, 17, 2},  // 机油温度 x*3/4-48 (ECM, 未验证)
  {0x1307, 0x22, 0x7E0, 0x7E8, 5000, 18, 1},  // 空调压缩机 on/off (ECM, 未验证, 暂按 bit0)
  {0x1313, 0x22, 0x7E0, 0x7E8, 5000, 19, 1},  // 冷却风扇 on/off (ECM, 未验证, 暂按 bit0)
  {0x0001, 0x21, 0x7E1, 0x7E9, 2000, 20, 2},  // 滑差转速 x rpm (Mode 0x21, TCM)
  {0x0003, 0x21, 0x7E1, 0x7E9, 5000, 21, 4},  // ATF 劣化计数 x (Mode 0x21, TCM; 4 字节: 阈值 210000 超出 16 位)
};
static const int UDS_N = sizeof(s_uds) / sizeof(s_uds[0]);
static_assert(UDS_N == 22, "UDS table size drifted; update UDS_N-dependent arrays");
static uint32_t s_udsLast[UDS_N] = {0};
static uint8_t  s_udsFail[UDS_N] = {0};
// V-A 2026-12-05: UDS 状态机 (GPT 源码审查)。失败项必须退出正常轮询,
// 否则不支持的 DID 每轮都阻塞 150ms 白白占用带宽。
// V-A 修正 2026-12-05 (GPT 审 V-A): 否定响应按 NRC 分类, 不是所有 0x7F 都等于不支持。
//   UNKNOWN: 未验证, 按间隔探测; 成功 -> ACTIVE; 0x11 否定 -> UNSUPPORTED;
//            暂时性失败 (超时 / 0x21/0x22/0x31/0x33 等 NRC) 连续 3 次 -> TEMP_DISABLED。
//   ACTIVE: 按间隔轮询; 成功清零; 0x11 否定 -> UNSUPPORTED; 暂时性失败连续 3 次 -> TEMP_DISABLED。
//   TEMP_DISABLED: 停 30 秒后低频再探一次; 成功 -> ACTIVE; 0x11 否定 -> UNSUPPORTED;
//            再探暂时性失败 -> 再停 30 秒, 累计 3 个失败周期 -> UNSUPPORTED。
//   UNSUPPORTED: 确认不支持, 停止正常轮询 (仅手动重扫可恢复, 本轮未实现)。
enum UdsState : uint8_t { UDS_UNKNOWN, UDS_ACTIVE, UDS_TEMP_DISABLED, UDS_UNSUPPORTED };
static UdsState s_udsState[UDS_N] = {UDS_UNKNOWN};
static uint32_t s_udsDisabledUntil[UDS_N] = {0};  // TEMP_DISABLED 后下次再探时间
static uint8_t  s_udsTempCycles[UDS_N] = {0};     // TEMP_DISABLED 再探失败周期数
#define UDS_FAIL_TO_TEMP 3        // 连续超时 3 次进 TEMP_DISABLED
#define UDS_TEMP_DISABLE_MS 30000 // TEMP_DISABLED 暂停 30 秒后低频再探
#define UDS_TEMP_MAX_CYCLES 3     // 再探失败 3 个周期升为 UNSUPPORTED

// ---------------- TWAI 状态 ----------------
static bool s_twaiUp = false;
static int  s_baudIdx = 0;  // 0=500k, 1=250k
static uint32_t s_linkStartMs = 0;
static uint32_t s_lastRxMs = 0;
static uint32_t s_lastSupportTry = 0;
static int  s_pollIdx = 0;
static int  s_udsIdx = 0;
static bool s_listenMode = false;
// fix29 B: Mode 01 应答模块锁定状态 (逻辑见 obd.h obdlogic)。
// 只认 ECM 0x7E8, 非 7E8 仅在累计 3 次无 7E8 后回退锁定并定期复核。
static obdlogic::Mode01Responder s_mode01Responder;

static bool twaiStartMode(int baudIdx, twai_mode_t mode) {
  twai_general_config_t g = TWAI_GENERAL_CONFIG_DEFAULT(
      (gpio_num_t)CAN_TX_PIN, (gpio_num_t)CAN_RX_PIN, mode);
  g.tx_queue_len = 5;
  g.rx_queue_len = 64;
  g.alerts_enabled = TWAI_ALERT_BUS_OFF | TWAI_ALERT_BUS_RECOVERED;  // H2
  // R-01（2026-12-08）：默认 intr_flags=LEVEL1 时 twai_driver_install 失败
  //（E intr_alloc: No free interrupt inputs for TWAI interrupt (flags 0x802)）。
  // 0x802 = INTRDISABLED | LEVEL1：当前核上 Level 1 中断输入已被 WiFi/音频/
  // SPI DMA 等占满。TWAI 中断是普通 C 中断（驱动只禁 IRAM），Level 2/3 同样
  // 可用；改 LOWMED（Level 1-3 任选），让分配器挑空闲级别。不改时序/队列/过滤。
  g.intr_flags = ESP_INTR_FLAG_LOWMED;
  twai_timing_config_t t;
  if (baudIdx == 0) t = TWAI_TIMING_CONFIG_500KBITS();
  else t = TWAI_TIMING_CONFIG_250KBITS();
  twai_filter_config_t f = TWAI_FILTER_CONFIG_ACCEPT_ALL();
  if (twai_driver_install(&g, &t, &f) != ESP_OK) return false;
  if (twai_start() != ESP_OK) { twai_driver_uninstall(); return false; }
  s_linkStartMs = millis();
  return true;
}

static void twaiStop() {
  twai_stop();
  twai_driver_uninstall();
}

// fix23 深度休眠睡前: 停 TWAI 驱动, CAN TX (IO14) 拉高保持隐性,
// 否则睡后 TX 浮空/低电平会钳住总线显性、整车模块醒不来且本板
// 被 CAN RX 低电平立即唤醒。RX (IO21) 留输入作 ext1 唤醒源。
void obdPrepareDeepSleep() {
  if (s_twaiUp) {
    twaiStop();
    s_twaiUp = false;
  }
  pinMode(CAN_TX_PIN, OUTPUT);
  digitalWrite(CAN_TX_PIN, HIGH);
}

// P1-1/P2-8: 复位支持探测分段状态 (换波特率/回正常模式时三段全部重探)
static void resetSupportProbe() {
  memset(s_support, 0, sizeof(s_support));
  for (int i = 0; i < 3; i++) { s_segState[i] = SEG_UNPROBED; s_segFail[i] = 0; }
  s_supportKnown = false;
}

// ---- fix4 2026-12-11: 首次上车启动后无数据显示 bug ----
// 根因: 板子由 OBD 16 脚常电供电, 熄火停放时板子一直在跑。ECU 未醒时
// 支持探测三段各失败 3 次即放弃, s_supportKnown=true 且位图全空; 之后
// Mode 01 轮询对全部 PID 跳过、UDS 项进 UNSUPPORTED 永不再探, 打着车后
// ECU 醒了也不恢复, 只有拔了重插 (复位) 才好。诊断页 CAN 行走广播帧,
// 不受支持位图门控, 故"诊断页正常、其他页无数据"。
// 修法: obdTask 每 loop 排空 RX 队列解广播帧 (保持 canbusHeard 新鲜);
// 位图为空且听到广播帧 (ECU 已醒) 时限速重探; 另加 120s 周期安全网。
static uint32_t s_lastReprobeResetMs = 0;  // 上次重探复位时刻 (限速用)

static bool supportBitmapEmpty() {
  for (int i = 1; i <= 0x60; i++) if (s_support[i]) return false;
  return true;
}

// UDS 项在 ECU 未醒时超时进 TEMP_DISABLED/UNSUPPORTED, 与真不支持 (NRC 0x11)
// 同终态、无法区分; 重探时一并复位回 UNKNOWN, 真不支持的会再收 0x11 回
// UNSUPPORTED, 代价只是点火后多几条 UDS 查询。
static void resetUdsForReprobe() {
  for (int i = 0; i < UDS_N; i++) {
    if (s_udsState[i] == UDS_UNSUPPORTED || s_udsState[i] == UDS_TEMP_DISABLED) {
      s_udsState[i] = UDS_UNKNOWN;
      s_udsFail[i] = 0;
      s_udsTempCycles[i] = 0;
      s_udsDisabledUntil[i] = 0;
    }
  }
}

// CAN-2: 22 项 UDS *Valid 同步清零 (与 P2-8 的 lastOkMs 清理同口径):
// UDS 值只在 applyUds 成功时置 valid、失败时由 udsMarkFailed 单项清,
// 但换波特率/进出监听的 resetPidValidity 原先只清 Mode 01 PID 有效性,
// 旧 UDS 值会继续显示为有效。复位时全部清零, 只清有效位、不清数值,
// 直到下次 UDS 成功轮询重建。cabinValid/gpsTimeValid 非 UDS, 不在此列。
static void clearUdsValidity() {
  g_vd.realTorqueValid = false;
  g_vd.steerValid = false;
  g_vd.brakeValid = false;
  g_vd.cvtTempValid = false;
  g_vd.gearValid = false;
  g_vd.fuelRemainValid = false;
  for (int w = 0; w < 4; w++) g_vd.tireValid[w] = false;
  g_vd.vvtOilValid = false;
  g_vd.handbrakeValid = false;
  g_vd.reverseValid = false;
  g_vd.cruiseSetValid = false;
  g_vd.brakePressValid = false;
  g_vd.secPressValid = false;
  g_vd.priPressValid = false;
  g_vd.linePressValid = false;
  g_vd.oilTemp2095Valid = false;
  g_vd.acCompValid = false;
  g_vd.coolFanValid = false;
  g_vd.slipValid = false;
  g_vd.cvtDeterValid = false;
}

// P2-8: 复位全部 PID 有效值 (换波特率/回正常模式时旧值作废, linked=false 直到收到新帧)
static void resetPidValidity() {
  for (int i = 0; i < PID_N; i++) {
    s_pids[i].valid = false; s_pids[i].failCnt = 0;
    s_pids[i].lastOkMs = 0;  // A4: 同步清成功时刻, 否则旧时刻冒充新鲜样本
  }
  s_lastRpmOkMs = 0;    // A4: 熄火状态机用 (跨文件接口 A), 同步清零
  s_lastSpeedOkMs = 0;  // A4: 同上
  s_lastRxMs = 0;
  g_vd.linked = false;
  clearUdsValidity();  // CAN-2: 22 项 UDS *Valid 同步作废
  // fix29 B: 换波特率/进出监听是新链路会话, Mode 01 应答模块重新
  // 识别 (先认 7E8, 回退须重新累计证据), 不沿用旧会话的锁定。
  obdlogic::mode01Reset(s_mode01Responder);
}

void obdBegin() {
  s_twaiUp = twaiStartMode(s_baudIdx, TWAI_MODE_NORMAL);
  Serial.printf("[OBD] TWAI start %s @%s\n", s_twaiUp ? "OK" : "FAIL",
                s_baudIdx == 0 ? "500k" : "250k");
  for (int i = 0; i < PID_N; i++) {
    s_pids[i].pid = s_defs[i].pid;
    s_pids[i].intervalMs = s_defs[i].intervalMs;
  }
}

// P1-2: 该 PID 期望的数据字节数 (响应帧须 DLC >= 3 + expLen)。
// 支持探测 PID (0x00/0x20/0x40) 须完整 4 字节位图 (DLC>=7); 未在 s_defs 中的
// PID (探测固件手动查) 默认 1 字节, 保持原有最小 DLC>=4 的行为。
static uint8_t pidExpLen(uint8_t pid) {
  if (pid == 0x00 || pid == 0x20 || pid == 0x40) return 4;
  for (int i = 0; i < PID_N; i++)
    if (s_defs[i].pid == pid) return s_defs[i].expLen;
  return 1;
}

// fix30: 窗口等待 tick 向上取整 (见 obd.h msToTicksCeil)。
static TickType_t obdWaitTicks(uint32_t ms) {
  return (TickType_t)obdlogic::msToTicksCeil(ms, configTICK_RATE_HZ);
}
// ---- Mode 01 查询 (阻塞等响应, 最长 150ms) ----
// P1-2: 短帧不采纳、不拿 0 补位: 长度不足的帧继续等下一帧, 超时按失败计。
// fix29 B: 应答模块锁定 (逻辑见 obd.h obdlogic::Mode01Responder)。
// 广播 0x7DF 下 0x7E8-0x7EF 都可应答, 旧实现先到先得, 同一 PID
// 数值会在 ECM/TCM 间随机跳。现只认 ECM 0x7E8; 非 7E8 帧在未锁定
// 或回退复核查中先暂存并等满窗口 (给慢一拍的 7E8 机会), 累计
// 3 次无 7E8 才回退锁定该模块, 防 ECM 非 7E8 时全无数据。
static bool obdQuery(uint8_t pid, uint8_t &outA, uint8_t &outB, uint8_t raw4[4]) {
  twai_message_t junk;
  while (twai_receive(&junk, 0) == ESP_OK) { canbusDecode(junk); }
  twai_message_t tx{};
  tx.identifier = 0x7DF;
  tx.data_length_code = 8;
  tx.data[0] = 0x02; tx.data[1] = 0x01; tx.data[2] = pid;
  if (twai_transmit(&tx, pdMS_TO_TICKS(50)) != ESP_OK) return false;
  uint8_t needDlc = 3 + pidExpLen(pid);  // [len, 0x41, pid, 数据...]
  obdlogic::Mode01QueryCtx ctx =
      obdlogic::mode01BeginQuery(s_mode01Responder, millis());
  uint16_t prevLocked = s_mode01Responder.lockedId;
  auto logLockIfChanged = [&]() {
    if (s_mode01Responder.lockedId != prevLocked) {
      Serial.printf("[OBD] Mode01 responder locked 0x%X\n",
                    (unsigned)s_mode01Responder.lockedId);
      prevLocked = s_mode01Responder.lockedId;
    }
  };
  uint8_t stashData[4] = {0, 0, 0, 0};  // 暂存帧的 data[3..6]
  uint32_t deadline = millis() + 150;
  while ((int32_t)(deadline - millis()) > 0) {
    twai_message_t rx;
    TickType_t wait = obdWaitTicks((uint32_t)(deadline - millis()));
    if (twai_receive(&rx, wait) != ESP_OK) break;
    canbusDecode(rx);  // 等回复时顺带收广播帧
    if (rx.extd || rx.rtr) continue;
    if (rx.identifier < 0x7E8 || rx.identifier > 0x7EF) continue;
    if (rx.data_length_code < 4) continue;
    // fix29 B: 7E8 的否定帧证明 ECM 在 7E8 (只是不支持该 PID),
    // 立即锁定 ECM, 不得因 ECM 拒绝某 PID 转锁其他模块。数据不采纳。
    if (rx.identifier == obdlogic::kEcmRxId &&
        rx.data[1] == 0x7F && rx.data[2] == 0x01) {
      obdlogic::mode01NoteEcmPresent(s_mode01Responder);
      continue;
    }
    if (rx.data[1] != 0x41 || rx.data[2] != pid) {
      // fix30: 迟到的 7E8 应答 (上一查的 PID) 同样证明 ECM 在
      // 7E8, 先锁 ECM 再丢弃数据; 旧实现直接 continue, 窗口内
      // 只见迟到帧时不锁, 候选回退可能误锁其他模块。
      if (rx.identifier == obdlogic::kEcmRxId && rx.data[1] == 0x41)
        obdlogic::mode01NoteEcmPresent(s_mode01Responder);
      continue;
    }
    if (rx.data_length_code < needDlc) {
      // P1-2: 短帧不采纳, 不用 0 补位。fix29 B: 7E8 短帧同样证明
      // ECM 在场并锁定, 非 7E8 短帧不作候选证据。
      if (rx.identifier == obdlogic::kEcmRxId)
        obdlogic::mode01NoteEcmPresent(s_mode01Responder);
      continue;
    }
    obdlogic::Mode01FrameAction act =
        obdlogic::mode01OnFrame(s_mode01Responder, ctx, (uint16_t)rx.identifier);
    if (act == obdlogic::Mode01FrameAction::IGNORE) continue;
    if (act == obdlogic::Mode01FrameAction::STASH) {
      for (int i = 0; i < 4; i++)
        stashData[i] = (i < pidExpLen(pid)) ? rx.data[3 + i] : 0;
      continue;  // 等满窗口, 给 7E8 机会
    }
    outA = rx.data[3];
    outB = (pidExpLen(pid) >= 2) ? rx.data[4] : 0;
    if (raw4) for (int i = 0; i < 4; i++)
      raw4[i] = (i < pidExpLen(pid)) ? rx.data[3 + i] : 0;
    s_lastRxMs = millis();
    g_vd.everLinked = true;
    logLockIfChanged();
    return true;
  }
  // 窗口到期: 回退复核查无 7E8 时采纳暂存帧; 未锁定时只累计候选
  // 证据 (样本不采纳, 本查按失败计, 锁定后下一查起正常采纳)。
  if (obdlogic::mode01OnTimeout(s_mode01Responder, ctx, millis())) {
    outA = stashData[0];
    outB = (pidExpLen(pid) >= 2) ? stashData[1] : 0;
    if (raw4) for (int i = 0; i < 4; i++) raw4[i] = stashData[i];
    s_lastRxMs = millis();
    g_vd.everLinked = true;
    logLockIfChanged();
    return true;
  }
  logLockIfChanged();
  return false;
}

// ---- UDS 查询 (0x22 两字节 DID / 0x21 一字节 local ID; 单帧响应) ----
// 0x22: 请求 [03 22 DID_H DID_L], 肯定响应 [xx 62 DID_H DID_L data...]
// 0x21: 请求 [02 21 LID],        肯定响应 [xx 61 LID data...]
// V-A 2026-12-05: 返回值区分三种结果。否定响应 0x7F = ECU 明确拒绝 (不支持该 DID),
// 与"无响应超时"分开, 前者直接进 UNSUPPORTED, 后者先进 TEMP_DISABLED。
// V-A 修正 2026-12-05 (GPT 审 V-A): 否定响应按 NRC 分类, 不是所有 0x7F 都等于不支持。
//   0x78 Response Pending: 延长等待窗口继续收 (最多延长 5 次, 约 5 秒), 不判失败。
//   0x11 Service Not Supported: 明确不支持 -> UDS_RES_NEG_UNSUPPORTED。
//   0x21/0x22/0x31/0x33/其他 NRC: 暂时性 -> UDS_RES_NEG_TEMP (按超时路径处理)。
//   twai_transmit 发送失败: UDS_RES_TX_ERROR, 不累计 ECU 无响应次数。
enum UdsResult : uint8_t {
  UDS_RES_OK,               // 收到肯定响应
  UDS_RES_TIMEOUT,          // ECU 无响应超时
  UDS_RES_NEG_UNSUPPORTED,  // 0x7F + NRC 0x11: ECU 明确表示服务不支持
  UDS_RES_NEG_TEMP,         // 0x7F + 暂时性 NRC (0x21/0x22/0x31/0x33/其他)
  UDS_RES_TX_ERROR          // twai_transmit 发送失败 (队列/总线问题, 非 ECU 无响应)
};
#define UDS_PENDING_EXT_MS 1000  // 0x78 待定: 每次延长等待窗口 1000ms
#define UDS_PENDING_MAX_EXT 5    // 0x78 最多延长 5 次 (约 5 秒), 之后按超时处理
static UdsResult udsQuery(const UdsDef& u, uint8_t out[4], uint8_t& outLen) {
  twai_message_t junk;
  while (twai_receive(&junk, 0) == ESP_OK) { canbusDecode(junk); }
  twai_message_t tx{};
  tx.identifier = u.txId;
  tx.data_length_code = 8;
  uint8_t posResp;
  if (u.svc == 0x21) {
    tx.data[0] = 0x02; tx.data[1] = 0x21; tx.data[2] = u.did & 0xFF;
    posResp = 0x61;
  } else {
    tx.data[0] = 0x03; tx.data[1] = 0x22;
    tx.data[2] = (u.did >> 8) & 0xFF; tx.data[3] = u.did & 0xFF;
    posResp = 0x62;
  }
  // V-A 修正: 发送失败是总线/队列问题, 不是 ECU 无响应, 单独返回
  if (twai_transmit(&tx, pdMS_TO_TICKS(50)) != ESP_OK) return UDS_RES_TX_ERROR;
  uint32_t deadline = millis() + 150;
  uint8_t pendingExt = 0;  // 0x78 延长次数
  while ((int32_t)(deadline - millis()) > 0) {
    twai_message_t rx;
    // SYS-1: 带超时轮询 + 让出: 单次 twai_receive 最多等 10ms, 空闲时 delay(1)
    // 让出 CPU, 避免 0x78 待定延长时单线程 loop 最长阻塞约 5 秒 (旧代码一次
    // twai_receive 等满整个剩余窗口)。请求内容、超时值 (150ms + 0x78 每次
    // 延长 1000ms、最多 5 次) 与车辆通信行为不变。
    uint32_t remainMs = (uint32_t)(deadline - millis());
    TickType_t wait = obdWaitTicks(remainMs > 10 ? 10 : remainMs);
    if (twai_receive(&rx, wait) != ESP_OK) {
      if ((int32_t)(deadline - millis()) <= 0) break;  // 到期: 按超时处理
      delay(1);  // 未到期: 让出一个时间片再轮询
      continue;
    }
    canbusDecode(rx);  // 等回复时顺带收广播帧 (挡位/转向灯等 live 数据)
    if (rx.extd || rx.rtr) continue;
    if (rx.identifier != u.rxId) continue;
    if (rx.data_length_code < 3) continue;
    // 否定响应 [03 7F 服务 NRC]: 按 NRC 分类 (V-A 修正: 不是所有 0x7F 都等于不支持)
    if (rx.data[1] == 0x7F && rx.data[2] == u.svc) {
      if (rx.data_length_code < 4) continue;  // 无 NRC 字节, 不是合法否定响应
      uint8_t nrc = rx.data[3];
      if (nrc == 0x78) {
        // Response Pending: ECU 还在处理, 延长等待窗口继续收肯定响应
        s_lastRxMs = millis(); g_vd.everLinked = true;  // ECU 活着, 链路未断
        if (++pendingExt <= UDS_PENDING_MAX_EXT) { deadline = millis() + UDS_PENDING_EXT_MS; continue; }
        return UDS_RES_TIMEOUT;  // 一直待定 (约 5 秒): 按超时处理, 不判不支持
      }
      if (nrc == 0x11) return UDS_RES_NEG_UNSUPPORTED;  // 服务不支持: 明确不支持
      return UDS_RES_NEG_TEMP;  // 0x21/0x22/0x31/0x33/其他: 暂时性, 按超时路径处理
    }
    if (rx.data[1] != posResp) continue;           // 肯定响应 0x62 / 0x61
    uint8_t hdrLen;                                 // 响应头长度 (服务+ID)
    if (u.svc == 0x21) {
      if (rx.data[2] != (u.did & 0xFF)) continue;
      hdrLen = 2;
    } else {
      if (rx.data_length_code < 5) continue;
      if (rx.data[2] != ((u.did >> 8) & 0xFF) || rx.data[3] != (u.did & 0xFF)) continue;
      hdrLen = 3;
    }
    // P1-3: 只接受合法 ISO-TP Single Frame (PCI 高 nibble 必须为 0x0);
    // First Frame (0x1) 等不解析, 另行记日志 (完整多帧接收留给 V-B)。
    uint8_t pciHi = rx.data[0] & 0xF0;
    if (pciHi != 0x00) {
      if (pciHi == 0x10)
        Serial.printf("[OBD] UDS %04X First Frame, ignored (multi-frame not supported)\n", u.did);
      else
        Serial.printf("[OBD] UDS %04X non-SF PCI 0x%02X, ignored\n", u.did, rx.data[0]);
      continue;
    }
    uint8_t pci = rx.data[0] & 0x0F;               // 单帧数据长度 (不含 PCI 字节)
    if (pci <= hdrLen || pci > 7) continue;
    uint8_t responseLen = pci + 1;                 // PCI 字节 + 数据字节
    if (responseLen > rx.data_length_code) continue;  // 帧实际长度不足, 不采纳
    uint8_t payloadLen = pci - hdrLen;
    if (payloadLen > 4) {  // 超出 out[4] 容量: 记日志并按异常处理, 不静默截断
      Serial.printf("[OBD] UDS %04X payload %d > 4, ignored\n", u.did, payloadLen);
      continue;
    }
    outLen = payloadLen;
    for (int i = 0; i < outLen; i++) out[i] = rx.data[1 + hdrLen + i];
    s_lastRxMs = millis();
    g_vd.everLinked = true;
    return UDS_RES_OK;
  }
  return UDS_RES_TIMEOUT;
}

// P1-4: n<2 时返回 false (错误), 不再退化成单字节值。
static bool u16be(const uint8_t* d, uint8_t n, uint16_t& out) {
  if (n < 2) return false;
  out = (uint16_t)((d[0] << 8) | d[1]);
  return true;
}
static uint32_t u32be(const uint8_t* d, uint8_t n) {
  uint32_t v = 0;
  for (uint8_t i = 0; i < n && i < 4; i++) v = (v << 8) | d[i];
  return v;
}

static void applyUds(int idx, const uint8_t* d, uint8_t n) {
  uint8_t k = s_uds[idx].kind;
  // P1-4: 长度已由 udsPollOnce 按 expLen 把关; 此处再防一层, 长度不足不写任何有效值。
  uint16_t u16 = 0;
  bool needU16 = (k == 0 || k == 1 || k == 4 || (k >= 6 && k <= 10) || k == 12 || k == 13 ||
                  k == 14 || k == 15 || k == 16 || k == 17 || k == 20);
  if (needU16 && !u16be(d, n, u16)) {
    Serial.printf("[OBD] UDS %04X short payload %d, ignored\n", s_uds[idx].did, n);
    return;
  }
  switch (k) {
    case 0: g_vd.realTorque = u16 / 10.0f; g_vd.realTorqueValid = true;
            // 2026-12-10 fix1: 只在成功解析一帧有效响应时刷新时间戳。
            // applyUds 只在 udsPollOnce 收到肯定响应且 payloadLen==expLen
            // 时调到, 且本函数开头已过 u16be 长度关; 发请求/超时/解析失败/
            // 长度不符都走不到这里, 不刷新。
            g_vd.realTorqueMs = millis(); break;
    case 1: g_vd.steerAngle = (int16_t)u16 / 10.0f; g_vd.steerValid = true; break;
    case 2: g_vd.brakeOn = (n >= 1) && ((d[0] >> 5) & 1); g_vd.brakeValid = true; break;
    case 3: g_vd.cvtTemp = (float)d[0] - 40.0f; g_vd.cvtTempValid = true; break;
    case 4: g_vd.gearRatio = u16 / 100.0f; g_vd.gearValid = true; break;
    case 5: g_vd.fuelRemainL = (float)d[0]; g_vd.fuelRemainValid = true; break;
    case 6: case 7: case 8: case 9: {  // 四轮胎压 x/4 psi -> bar
      int w = k - 6;  // FL/FR/RL/RR (轮位按 OBDb 顺序, 待上车核对)
      g_vd.tireBar[w] = (u16 / 4.0f) * 0.0689476f;
      g_vd.tireValid[w] = true;
      break;
    }
    case 10: g_vd.vvtOilTemp = (float)u16 - 50.0f; g_vd.vvtOilValid = true; break;
    case 11:  // 22 2079: 手刹 bit3 / 倒挡 bit6
      g_vd.handbrake = (n >= 1) && ((d[0] >> 3) & 1);
      g_vd.reverseGear = (n >= 1) && ((d[0] >> 6) & 1);
      g_vd.handbrakeValid = g_vd.reverseValid = true;
      break;
    case 12:  // 巡航设定车速 x*9/160 km/h; 0 = 未设定
      g_vd.cruiseSet = u16 * 9.0f / 160.0f; g_vd.cruiseSetValid = true; break;
    case 13: g_vd.brakePressRaw = u16; g_vd.brakePressValid = true; break;
    case 14: g_vd.secPressMPa = u16 * 25.0f / 1000.0f; g_vd.secPressValid = true; break;
    case 15: g_vd.priPressMPa = u16 * 25.0f / 1000.0f; g_vd.priPressValid = true; break;
    case 16: g_vd.linePressMPa = u16 * 25.0f / 1000.0f; g_vd.linePressValid = true; break;
    case 17: g_vd.oilTemp2095 = u16 * 3.0f / 4.0f - 48.0f; g_vd.oilTemp2095Valid = true; break;
    case 18: g_vd.acComp = (n >= 1) && (d[0] & 1); g_vd.acCompValid = true; break;
    case 19: g_vd.coolFan = (n >= 1) && (d[0] & 1); g_vd.coolFanValid = true; break;
    case 20: g_vd.slipRpm = u16; g_vd.slipValid = true; break;
    case 21: g_vd.cvtDeter = u32be(d, n); g_vd.cvtDeterValid = true; break;
  }
}

static void udsMarkFailed(uint8_t kind) {
  switch (kind) {
    case 0: g_vd.realTorqueValid = false; break;
    case 1: g_vd.steerValid = false; break;
    case 2: g_vd.brakeValid = false; break;
    case 3: g_vd.cvtTempValid = false; break;
    case 4: g_vd.gearValid = false; break;
    case 5: g_vd.fuelRemainValid = false; break;
    case 6: case 7: case 8: case 9: g_vd.tireValid[kind - 6] = false; break;
    case 10: g_vd.vvtOilValid = false; break;
    case 11: g_vd.handbrakeValid = g_vd.reverseValid = false; break;
    case 12: g_vd.cruiseSetValid = false; break;
    case 13: g_vd.brakePressValid = false; break;
    case 14: g_vd.secPressValid = false; break;
    case 15: g_vd.priPressValid = false; break;
    case 16: g_vd.linePressValid = false; break;
    case 17: g_vd.oilTemp2095Valid = false; break;
    case 18: g_vd.acCompValid = false; break;
    case 19: g_vd.coolFanValid = false; break;
    case 20: g_vd.slipValid = false; break;
    case 21: g_vd.cvtDeterValid = false; break;
  }
}

// ---------------- 探测固件 v0.2 公开接口 ----------------
bool obdProbeUds(uint8_t svc, uint16_t did, uint16_t txId, uint16_t rxId,
                 uint8_t out[4], uint8_t& outLen) {
  if (s_listenMode) return false;
  UdsDef u{};
  u.did = did; u.svc = svc; u.txId = txId; u.rxId = rxId;
  return udsQuery(u, out, outLen) == UDS_RES_OK;
}
bool obdProbePid(uint8_t pid, uint8_t raw4[4]) {
  if (s_listenMode) return false;
  uint8_t A, B;
  return obdQuery(pid, A, B, raw4);
}
bool obdProbeSetBaud(int baudIdx) {
  if (s_listenMode) return false;
  s_baudIdx = baudIdx & 1;
  twaiStop();
  s_twaiUp = twaiStartMode(s_baudIdx, TWAI_MODE_NORMAL);
  if (s_twaiUp) uiResetDtcBaseline();  // DTC-N10: 仅实际切上新波特率时复位基线
  resetSupportProbe();  // P1-1: 换波特率后三段重探
  resetPidValidity();   // P2-8: 旧 PID 值作废, linked=false 直到收到新帧
  s_lastRxMs = 0;
  g_vd.everLinked = false;
  return s_twaiUp;
}
int obdProbeBaudIdx() { return s_baudIdx; }

// P1-1: 支持探测分段独立 (0x00/0x20/0x40 各一段)。
// 每段失败只计该段 segFail, 不 break、不置全局 known, 下次再探; 某段连续失败
// 3 次后该段置"已放弃" (该段 support 全 false), 不影响其他段; 三段均已探
// (或已放弃) 时才置 s_supportKnown。成功收到完整 4 字节位图才算"已探"
// (DLC<7 的位图由 obdQuery 按 P1-2 挡掉, 本函数收到的即为完整位图)。
// P2-9: 重探前先清 s_support[] (本函数每次都重采三段位图, 不沿用旧值)。
static void querySupport() {
  memset(s_support, 0, sizeof(s_support));
  uint8_t bases[3] = {0x00, 0x20, 0x40};
  for (int b = 0; b < 3; b++) {
    if (s_segState[b] == SEG_GIVEN_UP) continue;  // 已放弃: 该段 support 全 false, 不再探
    uint8_t A, B, raw[4] = {0, 0, 0, 0};
    if (!obdQuery(bases[b], A, B, raw)) {
      if (++s_segFail[b] >= 3) {
        s_segState[b] = SEG_GIVEN_UP;
        Serial.printf("[OBD] support seg 0x%02X fail x3, given up\n", bases[b]);
      } else {
        // 本次没采到完整位图: 不算"已探", 退回未探态, 下次重探
        // (开头 memset 已清掉旧位图, 不能带着缺段的位图置 known)
        s_segState[b] = SEG_UNPROBED;
      }
      continue;  // 不 break: 继续探下一段, 下次调用再探本段
    }
    s_segFail[b] = 0;
    s_segState[b] = SEG_PROBED;
    for (int i = 0; i < 32; i++) {
      int pid = bases[b] + i + 1;
      if (pid > 0x60) break;
      if (raw[i / 8] & (0x80 >> (i % 8))) s_support[pid] = true;
    }
  }
  bool allDone = true;
  for (int b = 0; b < 3; b++)
    if (s_segState[b] == SEG_UNPROBED) { allDone = false; break; }
  if (!allDone) return;  // 还有段未探: 不置 s_supportKnown, 下次再探
  s_supportKnown = true;
  Serial.print("[OBD] supported PIDs:");
  for (int i = 1; i <= 0x60; i++) if (s_support[i]) Serial.printf(" %02X", i);
  Serial.println();
}

// V-A 修正 2026-12-05: UDS 轮询分支抽出为独立函数, 便于主机测试直接驱动。
// fix26 P1-3: 拆成资格判定 (udsEligible, 只读不消费) + 执行 (udsPollIdx),
// obdTask 按逾期比例在慢 Mode01 与 UDS 间统一选一个, 无到期项不空转一轮。
// 每调用最多发一个 UDS 查询 (CAN 负载口径不变: 每 loop 至多一查)。
static bool udsEligible(int idx, uint32_t now) {
  if (s_udsState[idx] == UDS_UNSUPPORTED) return false;  // 确认不支持: 不再轮询
  if (s_udsState[idx] == UDS_TEMP_DISABLED &&
      (int32_t)(now - s_udsDisabledUntil[idx]) < 0) return false;  // 未到再探时间 (有符号差值, 抗 millis 回绕)
  return now - s_udsLast[idx] >= s_uds[idx].intervalMs;
}
static void udsPollIdx(int idx, uint32_t now) {
    s_udsIdx = idx;
    s_udsLast[s_udsIdx] = now;
    uint8_t out[4]; uint8_t outLen = 0;
    UdsResult r = udsQuery(s_uds[s_udsIdx], out, outLen);
    // P1-4: 收到肯定响应但 payloadLen != expLen 时不进 applyUds, 按暂时性失败计
    // (下行 else-if 链按超时路径处理: 计数 3 次进 TEMP_DISABLED)。
    if (r == UDS_RES_OK && outLen != s_uds[s_udsIdx].expLen)
      Serial.printf("[OBD] UDS %04X len %d != exp %d, temp fail\n",
                    s_uds[s_udsIdx].did, outLen, s_uds[s_udsIdx].expLen);
    if (r == UDS_RES_OK && outLen == s_uds[s_udsIdx].expLen) {
      s_udsFail[s_udsIdx] = 0;
      s_udsTempCycles[s_udsIdx] = 0;
      s_udsState[s_udsIdx] = UDS_ACTIVE;
      applyUds(s_udsIdx, out, outLen);
    } else if (r == UDS_RES_NEG_UNSUPPORTED) {
      // 0x7F + NRC 0x11: ECU 明确表示服务不支持, 确认不支持, 停止正常轮询
      s_udsState[s_udsIdx] = UDS_UNSUPPORTED;
      udsMarkFailed(s_uds[s_udsIdx].kind);
      Serial.printf("[OBD] UDS %04X neg resp 0x11, unsupported\n", s_uds[s_udsIdx].did);
    } else if (r == UDS_RES_TX_ERROR) {
      // TWAI 发送失败 (队列/总线问题): 不是 ECU 无响应, 不累计失败次数
      // GPT 复审补丁 2026-12-05: TEMP_DISABLED 再探时发送失败, 不计周期,
      // 但把下次再探时间重新推迟 30 秒, 否则低频重探会退化成按轮询间隔频繁重试
      if (s_udsState[s_udsIdx] == UDS_TEMP_DISABLED)
        s_udsDisabledUntil[s_udsIdx] = now + UDS_TEMP_DISABLE_MS;
      // P2-6: 发送前已前置 s_udsLast=now; 发送失败时回拨为短退避后重试
      // (下次重试在 backoffMs 后, 而非等满整个 intervalMs; 模 2^32 运算抗 millis 回绕)
      uint16_t backoffMs = s_uds[s_udsIdx].intervalMs < 2000
                               ? s_uds[s_udsIdx].intervalMs : 2000;
      s_udsLast[s_udsIdx] = now - s_uds[s_udsIdx].intervalMs + backoffMs;
      Serial.printf("[OBD] UDS %04X tx error, not counted\n", s_uds[s_udsIdx].did);
    } else if (s_udsState[s_udsIdx] == UDS_TEMP_DISABLED) {
      // 再探暂时性失败 (超时 / 0x21/0x22/0x31/0x33 等 NRC): 再停 30 秒;
      // 累计 3 个失败周期升为 UNSUPPORTED
      if (++s_udsTempCycles[s_udsIdx] >= UDS_TEMP_MAX_CYCLES) {
        s_udsState[s_udsIdx] = UDS_UNSUPPORTED;
        udsMarkFailed(s_uds[s_udsIdx].kind);
        Serial.printf("[OBD] UDS %04X reprobe fail x3 cycles, unsupported\n", s_uds[s_udsIdx].did);
      } else {
        s_udsDisabledUntil[s_udsIdx] = now + UDS_TEMP_DISABLE_MS;
        Serial.printf("[OBD] UDS %04X reprobe fail %d/3\n",
                      s_uds[s_udsIdx].did, s_udsTempCycles[s_udsIdx]);
      }
      s_udsFail[s_udsIdx] = 0;
    } else {
      // UNKNOWN / ACTIVE 暂时性失败: 3 次进 TEMP_DISABLED (数据已不可信, 标记无效)
      if (++s_udsFail[s_udsIdx] >= UDS_FAIL_TO_TEMP) {
        s_udsFail[s_udsIdx] = 0;
        s_udsState[s_udsIdx] = UDS_TEMP_DISABLED;
        s_udsDisabledUntil[s_udsIdx] = now + UDS_TEMP_DISABLE_MS;
        udsMarkFailed(s_uds[s_udsIdx].kind);
        Serial.printf("[OBD] UDS %04X fail x3, temp-disabled 30s\n", s_uds[s_udsIdx].did);
      }
    }
}

// H3: J11 OBD-CAN 固定 500k; 未连上时不要在车上用 250k 发送(错误帧会干扰总线)。
static const bool kAllowBaudToggle = false;

// fix26 P1-3: 单个 Mode01 PID 查询 + 记账 (原 obdTask 内联体, 行为不变)。
static void mode01PollIdx(int idx, uint32_t now) {
  PidInfo& p = s_pids[idx];
  p.lastPoll = now;
  uint8_t A, B, raw[4];
  if (obdQuery(p.pid, A, B, raw)) {
    float v = s_defs[idx].conv(A, B);
    p.value = v; p.valid = true; p.failCnt = 0;
    p.lastOkMs = now;  // 跨文件接口 B: 仅成功读取时刷新 (供里程积分用)
    // 跨文件接口 A: 仅成功读取时更新, 不在查询发起时更新
    if (idx == P_RPM) s_lastRpmOkMs = now;
    else if (idx == P_SPEED) s_lastSpeedOkMs = now;
    if (s_defs[idx].dest) *s_defs[idx].dest = v;
  } else {
    // B14 2026-12-05 数据审计修: 单次超时不再立即打叉 (总线繁忙时偶发超时会让瓦片闪 "--"),
    // 连续 3 次失败才置 valid=false; 成功一次即清零恢复。
    // P2-2: 阈值统一为 3; failCnt 递增封顶 250 (防溢出回绕)。
    if (p.failCnt < 250) p.failCnt++;
    if (p.failCnt >= 3) p.valid = false;
  }
}
// 该 PID 是否可查 (支持位图门控; 不支持时顺手清 valid, 与原轮转口径一致)。
static bool pidEligible(int idx, uint32_t now) {
  PidInfo& p = s_pids[idx];
  if (s_supportKnown && !s_support[p.pid]) { p.valid = false; return false; }
  return now - p.lastPoll >= p.intervalMs;
}

void obdTask() {
  if (s_listenMode) return;  // 监听模式不发 OBD
  uint32_t now = millis();
  // H2: bus-off 恢复 (无 ACK/接线抖动导致 TEC>=256 后驱动不会自恢复)
  if (s_twaiUp) {
    uint32_t al = 0;
    if (twai_read_alerts(&al, 0) == ESP_OK) {
      if (al & TWAI_ALERT_BUS_OFF) { Serial.println("[CAN] bus-off, 恢复中"); twai_initiate_recovery(); }
      if (al & TWAI_ALERT_BUS_RECOVERED) { twai_start(); Serial.println("[CAN] 已恢复"); }
    }
  }
  // fix4: 接收泵。无查询时也排空 RX 队列解广播帧, 保持 canbusHeard 新鲜。
  // 否则位图为空 (ECU 未醒时探测放弃) 后所有查询停跑, 队列无人排空,
  // 广播帧被丢弃、canbusHeard 过期, 点火后也无法据此触发重探 (见
  // resetSupportProbe 下方根因说明)。查询响应由 obdQuery/udsQuery 在
  // 阻塞等待中直读, 本泵只在两次查询之间跑, 不抢响应; 帧数封顶防总线
  // 洪泛时饿死 UI (RX 队列深 64, 128 足够排空一轮)。
  if (s_twaiUp) {
    twai_message_t rx;
    int n = 0;
    while (n++ < 128 && twai_receive(&rx, 0) == ESP_OK) canbusDecode(rx);
  }
  // fix4: 位图为空 + 听到广播帧 (ECU 已醒) -> 限速 (距上次复位 >=10s) 重探;
  // 周期安全网: 位图仍空且距上次复位 >=120s 也重探 (广播被网关过滤时兜底)。
  // 正常运行位图非空, 本分支永不触发; 熄火停放时每 120s 探一轮, 流量可忽略。
  if (s_supportKnown && supportBitmapEmpty()) {
    bool heard = canbusHeard(0x453) || canbusHeard(0x454) ||
                 canbusHeard(0x299) || canbusHeard(0x41F);
    if ((heard && now - s_lastReprobeResetMs >= 10000) ||
        now - s_lastReprobeResetMs >= 120000) {
      s_lastReprobeResetMs = now;
      Serial.println("[OBD] support bitmap empty, reprobe (ECU wake?)");
      resetSupportProbe();
      resetUdsForReprobe();
      s_lastSupportTry = 0;  // 下一 loop 立即重探, 不等 800ms 门控
    }
  }
  if (!s_supportKnown && now - s_lastSupportTry > 800) {
    s_lastSupportTry = now;
    querySupport();
  }
  if (kAllowBaudToggle && !g_vd.everLinked && now - s_linkStartMs > 6000) {  // H3: 默认关闭自动换波特率
    s_baudIdx ^= 1;
    Serial.printf("[OBD] no response, switch baud -> %s\n", s_baudIdx == 0 ? "500k" : "250k");
    twaiStop();
    s_twaiUp = twaiStartMode(s_baudIdx, TWAI_MODE_NORMAL);
    // DTC-N10 (V-A.4 方案①的必要延伸): 实车自动换波特率走此处内联路径, 不走
    // obdProbeSetBaud() (后者在 src/ 内无生产调用方, 仅探测接口); 同一生命周期
    // 切换事件, 同样仅实际切上新波特率时复位基线 (s_twaiUp 为门控)。
    if (s_twaiUp) uiResetDtcBaseline();
    resetSupportProbe();  // P2-8: 换波特率后三段重探
    resetPidValidity();   // P2-8: 旧 PID 值作废, linked=false 直到收到新帧
  }
  g_vd.linked = g_vd.everLinked && (now - s_lastRxMs < 2000);

  // fix26 P1-3 调度 (每 loop 仍最多一查, CAN 负载上限不变):
  // 1) 转速/车速到期优先: 两者都到期时查逾期更久的 (同逾期轮换, 防饿死
  //    另一个)。设定 150ms, 实际刷新 = 150ms + 至多一轮 loop 延迟, 不再
  //    被 21 个慢 PID + 22 个 UDS 的轮转队列拖到 0.6-1.5 秒。
  // 2) 其余轮次: 慢 Mode01 与 UDS 统一按逾期比例 (已等/间隔) 选最逾期
  //    的一个; 无到期项直接返回。原严格交替在 UDS 无到期时整轮空转,
  //    且慢项轮转等分轮次 (300ms 的节气门和 5s 的油位同频), 现按需求
  //    比例公平分享: 间隔越短分得轮次越多, 长间隔项不饿死。
  // 仿真 (全支持最坏, loop 15/25/48ms): 转速/车速平均刷新
  // 297/1031/2016ms -> 150/150/192ms; 节气门 410/1031/2016 -> 310/432/1072;
  // 真扭矩最大间隔 48ms loop 下 3.84s < 5s 新鲜门限。见 test_fix26。
  {
    static int s_lastFastIdx = -1;
    int fastIdx = -1;
    uint32_t fastOverdue = 0;
    const int kFast[2] = {P_RPM, P_SPEED};
    for (int i = 0; i < 2; i++) {
      int idx = kFast[i];
      if (!pidEligible(idx, now)) continue;
      uint32_t overdue = (now - s_pids[idx].lastPoll) - s_pids[idx].intervalMs;
      if (fastIdx < 0 || overdue > fastOverdue ||
          (overdue == fastOverdue && idx != s_lastFastIdx)) {
        fastIdx = idx;
        fastOverdue = overdue;
      }
    }
    if (fastIdx >= 0) {
      s_lastFastIdx = fastIdx;
      mode01PollIdx(fastIdx, now);
      return;
    }
  }
  int bestPid = -1, bestUds = -1;
  float bestRatio = 1.0f;  // 只选已到期 (比例 >= 1) 者
  for (int i = 0; i < PID_N; i++) {
    if (i == P_RPM || i == P_SPEED) continue;  // 快项已在上面处理
    if (!pidEligible(i, now)) continue;
    float ratio = (float)(now - s_pids[i].lastPoll) / (float)s_pids[i].intervalMs;
    if (ratio > bestRatio || (ratio == bestRatio && bestPid < 0 && bestUds < 0)) {
      bestRatio = ratio; bestPid = i; bestUds = -1;
    }
  }
  for (int i = 0; i < UDS_N; i++) {
    if (!udsEligible(i, now)) continue;
    float ratio = (float)(now - s_udsLast[i]) / (float)s_uds[i].intervalMs;
    if (ratio > bestRatio) {
      bestRatio = ratio; bestUds = i; bestPid = -1;
    }
  }
  if (bestPid >= 0) { s_pollIdx = bestPid; mode01PollIdx(bestPid, now); }
  else if (bestUds >= 0) udsPollIdx(bestUds, now);
}

bool obdIsSupported(uint8_t pid) {
  if (pid > 0x60) return false;  // P1-8: 越界 PID 直接判不支持 (s_support[] 只有 0x61 项)
  return !s_supportKnown || s_support[pid];
}
bool obdSupportKnown(void) { return s_supportKnown; }
bool obdIsFailed(uint8_t pid) {
  for (int i = 0; i < PID_N; i++)
    if (s_pids[i].pid == pid) return s_pids[i].failCnt >= 3;  // P2-2: 阈值统一为 3
  return false;
}
float obdPidValue(PidIdx idx) {
  if ((int)idx < 0 || idx >= PID_N) return 0;  // P2-4: 越界保护
  return s_pids[idx].value;
}
bool obdPidValid(PidIdx idx) {
  if ((int)idx < 0 || idx >= PID_N) return false;  // P2-4: 越界保护
  // 58 号 King 无 ECU 缺陷修: 有效性须同时满足链路在线 (g_vd.linked,
  // obdTask 内按最近接收帧 2 秒新鲜度维护: everLinked && now-lastRxMs<2000)。
  // 仅靠 valid/failCnt 时, ECU 断开后须等该 PID 连续 3 次轮询失败才失效
  // (22 个 PID 轮询 + UDS 交替, 每失败查询最长阻塞约 200ms, 约 8-12 秒;
  // 监听模式下 obdTask 直接返回、轮询停跑, valid 永不失效), 期间 King
  // 仍把旧车速/转速当实时值显示。链路丢失后 2 秒内即失效 (显 "--");
  // 重连首帧恢复 linked, 随后成功轮询恢复 valid。bench 从未连过 ECU 时
  // everLinked=false, linked 恒 false, 与原来行为一致 (仍显 "--")。
  // obdPidHeld 不改: 诊断页用它表示"曾有效、现失败中" 的保持态。
  return g_vd.linked && s_pids[idx].valid && s_pids[idx].failCnt < 3 &&  // P2-2: 阈值统一为 3
         (!s_supportKnown || s_support[s_pids[idx].pid]);
}
// 2026-12-11 fix3: MIL 灯是否亮 (故障报警唯一门控)。
// 只按 Mode 01 PID 0x01 byte A bit7 (P_MIL, cvMil=(A&0x80)?1:0)。
// 有存码≠亮灯; MIL 位 0 或 P_MIL 无效时返回 false, 不报警。
bool obdMilOn() {
  return obdPidValid(P_MIL) && obdPidValue(P_MIL) > 0.5f;
}
// 2026-12-10 fix1 (GPT 27 段第二轮): 真实扭矩新鲜度统一口径。
// valid 为真且距上次成功解析未超 REAL_TORQUE_TIMEOUT_MS 才算新鲜。
// 无符号减法抗 millis 回绕 (差值 < 2^31 时恒正确); realTorqueMs 初值 0
// 且 valid 初值 false, 未收到过响应时返回 false。
bool realTorqueFresh(uint32_t now) {
  return g_vd.realTorqueValid &&
         (now - g_vd.realTorqueMs) < REAL_TORQUE_TIMEOUT_MS;
}
bool obdPidHeld(PidIdx idx) {
  if ((int)idx < 0 || idx >= PID_N) return false;  // P2-4: 越界保护, 与 obdPidValid 同口径
  return s_pids[idx].valid && s_pids[idx].failCnt > 0;
}
// 跨文件接口 B: 该 PID 最近一次成功读取时刻; idx 越界返回 0
uint32_t obdPidLastOkMs(PidIdx idx) {
  if ((int)idx < 0 || idx >= PID_N) return 0;
  return s_pids[idx].lastOkMs;
}
// 跨文件接口 A: 转速/车速 PID 最近一次成功读取时刻
uint32_t obdLastRpmOkMs(void) { return s_lastRpmOkMs; }
uint32_t obdLastSpeedOkMs(void) { return s_lastSpeedOkMs; }

// ---------------- DTC ----------------
static const char* dtcType(uint8_t b) {
  switch (b >> 6) { case 0: return "P"; case 1: return "C"; case 2: return "B"; default: return "U"; }
}

// ISO-TP 多帧（2026-12-08）：单帧与多帧重组后共用同一份 Mode 03 解析。
// p[0]=0x43, p[1]=count, p[2..]=码对；plen 为载荷长度（不含 PCI）。
// 行为与原单帧内联解析完全一致（DTC-N1 门在调用方、N2/N3/N9、U-26 尾部扫描、
// 去重、6 码上限），索引整体平移：原 rx.data[k] 对应 p[k-1]，PCI 长度 data[0]
// 对应 plen。调用方须先验 p[0]==0x43、plen>=2。
// fix29 B: 解析落暂存快照 staging, 不直接写 g_vd; 完整成功才由
// dtcCommitAttempt 整体提交, 失败/不完整保留上次成功快照。
static void parseDtcPayload(const uint8_t* p, size_t plen, uint32_t canId,
                            obdlogic::DtcSnapshot& staging, bool* bufFullLogged) {
  (void)canId;
  if (plen < 2) return;  // 至少 0x43 + count
  uint8_t n0 = p[1];  // DTC 个数 (count)
  // DTC-N2: count 与长度不一致时不静默截断: 超限仍限幅防越界, 但标不完整。
  uint8_t maxByLen = (uint8_t)((plen - 2) / 2);
  bool frameTruncated = (n0 > maxByLen);
  uint8_t n = frameTruncated ? maxByLen : n0;
  uint8_t seenPairs = 0;  // 本帧非 00 00 的有效码对数 (含去重掉的, 不含填充对)
  for (uint8_t i = 0; i < n; i++) {
    if (3 + i * 2 >= (int)plen) { frameTruncated = true; break; }  // 帧不够长，停止
    uint8_t hi = p[2 + i * 2], lo = p[3 + i * 2];
    if (hi == 0 && lo == 0) continue;
    seenPairs++;
    char code[6];
    snprintf(code, sizeof(code), "%s%02X%02X", dtcType(hi), hi & 0x3F, lo);
    bool dup = false;  // 不同 ECU 按响应 ID 区分收集, 重复码去重
    for (int j = 0; j < staging.count; j++)
      if (strcmp(staging.codes[j], code) == 0) { dup = true; break; }
    if (dup) continue;
    if (staging.count >= 6) {  // 缓冲区满: 记日志, 置 incomplete, 丢弃多余码
      if (!*bufFullLogged) {
        *bufFullLogged = true;
        Serial.println("[OBD] DTC buffer full (6), extra codes dropped");
      }
      staging.incomplete = true;  // A6: 码不全, 不得冒充完整成功
      continue;
    }
    snprintf(staging.codes[staging.count], 6, "%s", code);
    staging.count++;
  }
  // U-26(a)(b): 尾部扫描——载荷内、count 声明的码区之后仍有非零字节，
  // 说明 count 与实际内容不一致（旧格式多码帧 / count=0 却有码字节等）。
  bool tailNonZero = false;
  uint8_t tailByte = 0;  // V-A.5 定版: 日志打印真正触发的尾字节, 不是尾区首字节
  for (size_t k = 2 + 2 * n; k < plen; k++)
    if (p[k] != 0) { tailNonZero = true; tailByte = p[k]; break; }
  if (tailNonZero) {
    Serial.printf("[OBD] DTC trailing non-zero 0x%02X after count=%d, incomplete\n",
                  tailByte, n0);
    staging.incomplete = true;
  }
  if (frameTruncated) staging.incomplete = true;  // DTC-N2: 截断不完整
  // DTC-N3: count>0 但本帧一个有效码对都没有 (全是 00 00 填充) -> 不完整,
  // 不得当成"成功读到 0 码"。
  if (n0 > 0 && seenPairs == 0) staging.incomplete = true;
  // 只有通过全部合法性检查的帧才算"收到有效 0x43 帧": 截断/全填充帧不置
  // staging.readOk、不提交快照 (与 DTC-N1 的忽略口径一致)。
  if (!frameTruncated && !tailNonZero && !(n0 > 0 && seenPairs == 0)) {
    s_lastRxMs = millis();
    g_vd.everLinked = true;
    staging.readOk = true;  // 暂存: 收到有效 0x43 帧
  }
}

// fix29 B: DTC 操作互斥状态 (逻辑见 obd.h obdlogic::DtcOpState)。
// 读码窗口切片轮询 inputTask, 窗内长按清码会重入; 清码复读窗口
// 同理。任一操作进行中, 另一操作在发送任何帧之前返回 BUSY,
// 不再出现"Mode 04 已发、复读重入返回 false、误报清码失败"。
static obdlogic::DtcOpState s_dtcOpState;
struct DtcOpGuard {
  obdlogic::DtcOp op;
  bool held;
  explicit DtcOpGuard(obdlogic::DtcOp o)
      : op(o), held(obdlogic::dtcOpTryBegin(s_dtcOpState, o)) {}
  ~DtcOpGuard() { if (held) obdlogic::dtcOpEnd(s_dtcOpState, op); }
};

// 已发布快照 <-> g_vd DTC 字段 (字段布局不动, 只在本文件内转换)。
static obdlogic::DtcSnapshot dtcPublishedSnapshot() {
  obdlogic::DtcSnapshot snap;
  snap.count = g_vd.dtcCount;
  memcpy(snap.codes, g_vd.dtcCodes, sizeof(snap.codes));
  snap.readOk = g_vd.dtcReadOk;
  snap.incomplete = g_vd.dtcIncomplete;
  snap.negNrc = g_vd.dtcNegNrc;
  snap.readMs = g_vd.dtcReadMs;
  return snap;
}
static void dtcPublishSnapshot(const obdlogic::DtcSnapshot& snap) {
  g_vd.dtcCount = snap.count;
  memcpy(g_vd.dtcCodes, snap.codes, sizeof(g_vd.dtcCodes));
  g_vd.dtcReadOk = snap.readOk;
  g_vd.dtcIncomplete = snap.incomplete;
  g_vd.dtcNegNrc = snap.negNrc;
  g_vd.dtcReadMs = snap.readMs;
}

// P1-6/P1-7: 300ms 窗口内收集所有 0x7E8-0x7EF 的 0x43 单帧, 去重汇总。
// 多帧首帧发流控收连续帧重组 (ISO-TP，见下文首帧分支）。
// fix29 B: 本次结果先落暂存快照, 完整成功才提交; 超时/发送失败/
// 不完整保留上次成功快照 (count/codes/readOk/readMs 不动, 存码不
// 再暂消失), 只更新 incomplete/negNrc。调用方须已持有 DTC 操作
// 互斥 (READING, 或清码复读时的 CLEARING), 本函数不做重入判定。
static ObdDtcReadResult readDtcInternal() {
  obdlogic::DtcSnapshot staging;
  auto finish = [&]() -> ObdDtcReadResult {
    obdlogic::DtcSnapshot published = dtcPublishedSnapshot();
    ObdDtcReadResult result =
        obdlogic::dtcCommitAttempt(published, staging, millis());
    dtcPublishSnapshot(published);
    Serial.printf("[OBD] DTC staging count=%d ok=%d incomplete=%d "
                  "result=%d published count=%d\n",
                  staging.count, staging.readOk ? 1 : 0,
                  staging.incomplete ? 1 : 0, (int)result, published.count);
    for (int i = 0; i < staging.count; i++)
      Serial.printf("[OBD] DTC %s %s\n", staging.codes[i],
                    obdDtcDesc(staging.codes[i]));
    return result;
  };
  twai_message_t junk;
  while (twai_receive(&junk, 0) == ESP_OK) { canbusDecode(junk); }
  twai_message_t tx{};
  tx.identifier = 0x7DF;
  tx.data_length_code = 8;
  tx.data[0] = 0x01; tx.data[1] = 0x03;
  if (twai_transmit(&tx, pdMS_TO_TICKS(50)) != ESP_OK) return finish();
  uint32_t deadline = millis() + 300;
  bool bufFullLogged = false;
  while ((int32_t)(deadline - millis()) > 0) {
    twai_message_t rx;
    // L: 单次阻塞切片为 5ms, 每片间轮询一次按键状态机。原实现一次
    // twai_receive 等满剩余窗口 (最长 300ms), 其间 gaugeTaskLoop 轮不到
    // inputTask(), 一次 <300ms 的短按若按下+松开都落在窗内即丢失。
    // 切片后按键轮询间隔 ≤5ms+接收返回延迟, 与正常 loop 同量级。
    // 注意: 切片超时 (ESP_ERR_TIMEOUT) 只表示本片无帧, 须 continue 等到
    // deadline, 不得像原单次等待那样 break (否则窗口提前结束)。
    uint32_t remain = (uint32_t)(deadline - millis());
    TickType_t wait = obdWaitTicks(remain < 5 ? remain : 5);  // fix30: >=1tick真阻塞, 不忙等
    if (twai_receive(&rx, wait) != ESP_OK) {
      inputTask();
      continue;
    }
    canbusDecode(rx);
    if (rx.extd || rx.rtr) continue;
    if (rx.identifier < 0x7E8 || rx.identifier > 0x7EF) continue;
    // ISO-TP 多帧 (2026-12-08)：首帧 [0x10|lenHi, lenLo, 0x43, ...]，发流控后
    // 收连续帧重组，再走 parseDtcPayload（与单帧同一份解析）。
    // DTC-N4: 首帧须验 data[2]==0x43 才是 Mode 03 长响应；非 0x43 首帧
    // (如迟到的 UDS 长响应 0x62) 忽略, 不得误标 DTC 不完整。
    if (rx.data_length_code >= 3 && (rx.data[0] & 0xF0) == 0x10 && rx.data[2] == 0x43) {
      uint16_t totalLen = (uint16_t)(((rx.data[0] & 0x0F) << 8) | rx.data[1]);
      // 载荷 = 0x43 + count + 2 字节×码数；至少 2 字节，上限 256（重组缓冲）。
      if (totalLen < 2 || totalLen > 256) {
        Serial.printf("[OBD] DTC First Frame len %u invalid, incomplete\n", totalLen);
        staging.incomplete = true;
        continue;
      }
      static uint8_t s_dtcReasm[256];
      size_t got = 0;
      // 首帧载荷：data[2..7]，最多 6 字节
      size_t firstN = totalLen < 6 ? totalLen : 6;
      memcpy(s_dtcReasm, rx.data + 2, firstN);
      got = firstN;
      bool reasmOk = (got >= totalLen);  // 载荷全在首帧里，无须等连续帧
      if (!reasmOk) {
        // 发流控 FC：[0x30, BlockSize=0（不限块数）, STmin=0（无间隔）]，
        // 物理地址 0x7E0 + (响应 ID - 0x7E8)。DLC 沿用 8（与本文件请求一致）。
        twai_message_t fc{};
        fc.identifier = 0x7E0 + (rx.identifier - 0x7E8);
        fc.data_length_code = 8;
        fc.data[0] = 0x30; fc.data[1] = 0x00; fc.data[2] = 0x00;
        if (twai_transmit(&fc, pdMS_TO_TICKS(50)) != ESP_OK) {
          Serial.println("[OBD] DTC FlowControl send failed, incomplete");
          staging.incomplete = true;
          continue;
        }
        // 收连续帧：PCI 0x2x，序号从 1 递增（0x21..0x2F 后回 0x20 再 0x21...），
        // 每帧 7 字节载荷。超时：300ms 窗口 deadline + 每帧 100ms 无帧即放弃。
        // 等待期间其他 ECU 的单帧 0x43 仍解析（多 ECU 收集不断），第二路首帧只记
        // 不完整（不嵌套重组）。
        uint8_t expectSeq = 1;
        uint32_t lastCfMs = millis();
        while ((int32_t)(deadline - millis()) > 0) {
          twai_message_t cf;
          uint32_t remain = (uint32_t)(deadline - millis());
          TickType_t wait = obdWaitTicks(remain < 5 ? remain : 5);  // fix30: >=1tick真阻塞, 不忙等
          if (twai_receive(&cf, wait) != ESP_OK) {
            inputTask();
            if (millis() - lastCfMs > 100) break;  // 连续帧停滞 100ms，放弃
            continue;
          }
          canbusDecode(cf);
          if (cf.extd || cf.rtr) continue;
          if (cf.identifier < 0x7E8 || cf.identifier > 0x7EF) continue;
          // 连续帧：只认本路 ECU 的 0x2x 帧
          if (cf.identifier == rx.identifier && (cf.data[0] & 0xF0) == 0x20) {
            uint8_t seq = cf.data[0] & 0x0F;
            if (seq != expectSeq) {
              Serial.printf("[OBD] DTC CF seq mismatch: expect %u got %u, incomplete\n",
                            expectSeq, seq);
              break;
            }
            lastCfMs = millis();
            expectSeq = (uint8_t)((expectSeq + 1) & 0x0F);
            size_t n = totalLen - got;
            if (n > 7) n = 7;
            if (cf.data_length_code < 1 + n) {  // 帧不够长，放弃
              Serial.println("[OBD] DTC CF too short, incomplete");
              break;
            }
            memcpy(s_dtcReasm + got, cf.data + 1, n);
            got += n;
            if (got >= totalLen) { reasmOk = true; break; }
            continue;
          }
          // 其他 ECU 的单帧 0x43：照常解析（多 ECU 收集不断；U-26 原始帧留存同口径）
          if (cf.data_length_code >= 3 && cf.data[1] == 0x43 &&
              cf.data[0] >= 2 && cf.data[0] <= 7 &&
              (uint8_t)(cf.data[0] + 1) <= cf.data_length_code) {
            Serial.printf("[OBD] DTC raw 0x%X", (unsigned)cf.identifier);
            for (int b = 0; b < cf.data_length_code; b++) Serial.printf(" %02X", cf.data[b]);
            Serial.println();
            parseDtcPayload(cf.data + 1, cf.data[0], cf.identifier, staging, &bufFullLogged);
            continue;
          }
          // 第二路首帧：记不完整，不嵌套重组
          if (cf.data_length_code >= 3 && (cf.data[0] & 0xF0) == 0x10 && cf.data[2] == 0x43) {
            staging.incomplete = true;
            continue;
          }
        }
      }
      if (reasmOk) {
        Serial.printf("[OBD] DTC reassembled %u bytes from 0x%X:", totalLen, (unsigned)rx.identifier);
        for (uint16_t b = 0; b < totalLen; b++) Serial.printf(" %02X", s_dtcReasm[b]);
        Serial.println();
        parseDtcPayload(s_dtcReasm, totalLen, rx.identifier, staging, &bufFullLogged);
      } else {
        Serial.printf("[OBD] DTC reassembly failed (%u/%u bytes), incomplete\n",
                      (unsigned)got, totalLen);
        staging.incomplete = true;
      }
      continue;
    }
    // U-26(c): Mode 03 否定响应 [03 7F 03 NRC]：只记录、不升级状态机。
    // 须 DLC>=4 才有 NRC 字节（与 udsQuery :334 同口径）；记录后 continue，
    // 不得打断窗口内其他 ECU 的 0x43 帧收集。
    if (rx.data_length_code >= 4 && rx.data[1] == 0x7F && rx.data[2] == 0x03) {
      staging.negNrc = rx.data[3];
      Serial.printf("[OBD] DTC neg 0x7F svc 03 NRC 0x%02X from 0x%X\n",
                    rx.data[3], (unsigned)rx.identifier);
      continue;
    }
    if (rx.data_length_code < 3 || rx.data[1] != 0x43) continue;
    // U-26: 原始帧留存——每次处理 0x43 单帧都先记原始字节（含 PCI 非法帧），
    // 供事后逐字节对照；不记则 P0103/P0300 这类争议事后无法复核。
    Serial.printf("[OBD] DTC raw 0x%X", (unsigned)rx.identifier);
    for (int b = 0; b < rx.data_length_code; b++) Serial.printf(" %02X", rx.data[b]);
    Serial.println();
    // 修正 2026-12-05 (实车：故障灯无码也亮): Mode 03 响应格式为
    // [len, 0x43, count, DTC1hi, DTC1lo, DTC2hi, DTC2lo, ...]，
    // count 在 data[2]，故障码从 data[3] 起。原代码从 data[2] 起读码，
    // 把 count 字节当成了第一个码的高字节，报出的码全部错位
    // （如 P0300 会报成 P0103）。改为按 count 解析，并用长度字节限幅，
    // 0 码时 count=0 不读任何码（不受填充字节干扰）。
    // DTC-N1: PCI 长度字节合法性门: 单帧长度须 2..7 且与 DLC 一致, 否则不是合法
    // Mode 03 单帧 (如 PCI=0/1 的畸形帧不得当成"成功读到 0 码"); 忽略该帧
    // (不置 dtcReadOk、不更新 dtcReadMs, 与 A5 的忽略口径一致)。
    if (rx.data[0] < 2 || rx.data[0] > 7 || (uint8_t)(rx.data[0] + 1) > rx.data_length_code) continue;
    // 修正 2026-12-05 (实车：故障灯无码也亮): Mode 03 响应格式为
    // [len, 0x43, count, DTC1hi, DTC1lo, ...]，count 在 data[2]，故障码从 data[3] 起。
    // 解析走 parseDtcPayload（与多帧重组共用；p=rx.data+1，plen=PCI 长度）。
    parseDtcPayload(rx.data + 1, rx.data[0], rx.identifier, staging, &bufFullLogged);
    // 不 break: 继续收集窗口内其他 ECU 的 0x43 单帧
  }
  // R2/fix29 B: 不完整不得冒充成功, 也不得覆盖上次成功快照;
  // finish() 内 dtcCommitAttempt 按完整成功与否提交或保留。
  return finish();
}

ObdDtcReadResult obdReadDtcEx() {
  if (s_listenMode) return ObdDtcReadResult::FAIL;
  DtcOpGuard guard(obdlogic::DtcOp::READING);
  if (!guard.held) {
    Serial.println("[OBD] DTC read busy (read/clear in progress), not sent");
    return ObdDtcReadResult::BUSY;
  }
  return readDtcInternal();
}

bool obdReadDtc() { return obdReadDtcEx() == ObdDtcReadResult::OK; }

ObdDtcClearResult obdClearDtcEx() {
  if (s_listenMode) return ObdDtcClearResult::FAIL;
  // fix29 B: 操作互斥先于任何发送。读码窗口内长按清码重入时在此
  // 返回 BUSY 且不发 Mode 04, 上层可区分"稍后重试"与真失败;
  // 旧实现先发 Mode 04、复读撞重入保护返回 false, 误报清码失败。
  DtcOpGuard guard(obdlogic::DtcOp::CLEARING);
  if (!guard.held) {
    Serial.println("[OBD] DTC clear busy (read/clear in progress), "
                   "Mode 04 not sent");
    return ObdDtcClearResult::BUSY;
  }
  // P2-7: 发送前排空 RX 队列 (与其他三处一致), 防止旧帧被当成 0x44 响应
  twai_message_t junk;
  while (twai_receive(&junk, 0) == ESP_OK) { canbusDecode(junk); }
  twai_message_t tx{};
  tx.identifier = 0x7DF;
  tx.data_length_code = 8;
  tx.data[0] = 0x01; tx.data[1] = 0x04;
  if (twai_transmit(&tx, pdMS_TO_TICKS(50)) != ESP_OK)
    return ObdDtcClearResult::FAIL;
  uint32_t deadline = millis() + 1000;
  while ((int32_t)(deadline - millis()) > 0) {
    twai_message_t rx;
    TickType_t wait = obdWaitTicks((uint32_t)(deadline - millis()));
    if (twai_receive(&rx, wait) != ESP_OK) break;
    canbusDecode(rx);
    if (rx.extd || rx.rtr) continue;
    if (rx.identifier < 0x7E8 || rx.identifier > 0x7EF) continue;
    // DTC-N5: 验 PCI 长度字节: 合法 Mode 04 肯定响应为 [0x01, 0x44]。
    if (rx.data_length_code >= 2 && rx.data[0] == 0x01 && rx.data[1] == 0x44) {
      // P1-7: 仅当复读完整成功且 dtcCount==0 时返回 OK; 复读超时/
      // 不完整返回 FAIL, 不把"没读到"当成"已清干净" (fix29 B:
      // 复读失败时已发布快照仍是清前码集, count!=0 亦不会误判 OK)。
      // 复读是本 CLEARING 操作的一部分, 走内部读不经互斥判定。
      if (readDtcInternal() != ObdDtcReadResult::OK)
        return ObdDtcClearResult::FAIL;
      if (g_vd.dtcIncomplete) return ObdDtcClearResult::FAIL;
      return g_vd.dtcCount == 0 ? ObdDtcClearResult::OK
                                 : ObdDtcClearResult::FAIL;
    }
  }
  return ObdDtcClearResult::FAIL;
}

bool obdClearDtc() { return obdClearDtcEx() == ObdDtcClearResult::OK; }

// 常见故障码中文对照 (节选, 固件内置)
// 故障码中文含义：复用二期 DTC 对照表（dtc_table），不另维护一份小表。
// （原 32 码小表已并入 dtc_table.cc，共 190+ 码，含严重程度与行驶建议。）
const char* obdDtcDesc(const char* code) {
  const DtcInfo* info = dtcLookup(code);
  return info ? info->desc : "未知故障";
}

// ============================================================
// CAN 监听模式 (listen-only, 只收不发)
// ============================================================
static File s_logFile;
static bool s_recording = false;
static char s_logName[40] = {0};
static uint32_t s_frameCount = 0;
static uint32_t s_lastId = 0;
static uint32_t s_lastFrameMs = 0;
static uint32_t s_rateWindowMs = 0;
static uint32_t s_rateCount = 0;
static uint32_t s_rateFps = 0;

static void logLine(const char* line) {
  if (!s_recording || !s_logFile) return;
  s_logFile.println(line);
  if (s_logFile.size() > 512 * 1024) {  // 单文件上限 512KB, 停录
    s_logFile.close();
    s_recording = false;
    Serial.println("[CANLOG] file full (512KB), recording stopped");
  }
}

void canListenBegin() {
  if (s_listenMode) return;
  twaiStop();
  s_listenMode = true;
  resetPidValidity();  // CAN-2: 进监听后旧 PID/UDS 值作废, 不得继续显示为有效
  g_mode = MODE_CAN_LISTEN;
  s_frameCount = 0; s_rateCount = 0; s_rateWindowMs = millis();
  bool ok = twaiStartMode(0, TWAI_MODE_LISTEN_ONLY);  // 先 500k
  Serial.printf("[CAN] listen-only mode %s @500k (no TX, passive)\n", ok ? "ON" : "FAIL");
  Serial.println("[CAN] commands: CANLOG toggle record, CANEXPORT dump, CANLS list, CANNORMAL exit");
}

// B30: 监听退出待处理标志 (一次性, main.cpp derivedTask 消费)。
// canListenEnd 置位; derivedTask 下一次实际执行时取走并复位启动/熄火样本
// 计数, 覆盖 <200ms 短监听 (derivedTask 在 200ms 门控处直接返回, 从未
// 观测到监听态, s_wasListen 未立起、listenExitReeval 被跳过) 的复位缺口。
// 只用一个 bool + 取走即清的 getter, 不引入新的任务/回调/队列;
// 标志为 obd.cpp 文件作用域 static, 对外只暴露本 getter。
static bool s_listenExitPending = false;

// 取走监听退出标志 (取走即清, 只消费一次); 无监听退出事件时返回 false。
bool obdTakeListenExitPending() {
  bool p = s_listenExitPending;
  s_listenExitPending = false;
  return p;
}

void canListenEnd() {
  if (!s_listenMode) return;
  if (s_recording) canToggleRecord();  // 先停录
  twaiStop();
  s_listenMode = false;
  s_listenExitPending = true;  // B30: 监听退出待处理, 由 derivedTask 下次执行时消费一次
  g_mode = MODE_NORMAL;
  s_twaiUp = twaiStartMode(s_baudIdx, TWAI_MODE_NORMAL);
  resetSupportProbe();  // 回正常后重探 (三段全部重探)
  resetPidValidity();   // P2-8: 旧 PID 值作废, linked=false 直到收到新帧
  canbusReset();        // CAN-10: 出监听即清 g_bc (与 resetPidValidity 同处),
                        // 旧 CAN 值不再继续显示 live (只清 g_bc, 不碰 g_vd)
  // DTC-N10 / O-1 (有意不加 if (s_twaiUp) 门控, 见 V-A.5 审计):
  // 出监听是读取生命周期的切换, 不是一次 CAN 发送操作——监听期间不读 DTC
  // (obdReadDtc 在监听模式直接返回 false), 码集可能已被外部清码改变, 旧基线
  // 已失效; 无论本次 twaiStartMode() 是否成功, 旧基线都不得再用于下一次完整
  // 读取的比较, 否则会把“旧码去而复返”误报为新增故障码。下次成功读取只重建
  // 基线、不误报; 若 TWAI 本次未起来, 在它起来之前不可能有成功的 DTC 读取,
  // 故无条件复位无功能影响。另两处 (obdProbeSetBaud()、obdTask() 内联换波特率)
  // 是“可能失败的切换尝试”, 只有实际切上新波特率 (s_twaiUp) 才算进入新生命
  // 周期, 故那两处保留门控; 本处与同函数内无条件执行的 resetSupportProbe() /
  // resetPidValidity() / canbusReset() 口径一致 (出监听即状态失效)。
  uiResetDtcBaseline();  // DTC-N10: 出监听复位 DTC 告警基线, 下次完整读取只建基线不误报
  Serial.println("[CAN] back to normal OBD mode");
}

void canToggleRecord() {
  if (!s_listenMode) { Serial.println("[CANLOG] not in listen mode"); return; }
  if (s_recording) {
    s_logFile.close();
    s_recording = false;
    Serial.printf("[CANLOG] stopped: %s (%u frames)\n", s_logName, s_frameCount);
    return;
  }
  if (!LittleFS.begin(true)) { Serial.println("[CANLOG] LittleFS mount failed"); return; }
  storageCleanupIfNeeded();  // 录制前先腾地方 (用量≥15/16 时自动清理)
  // 文件名带时间戳: GPS 时间优先, 否则用 millis
  char name[40];
  if (g_vd.gpsTimeValid)
    snprintf(name, sizeof(name), "/canlog_%04d%02d%02d_%02d%02d%02d.txt",
             g_vd.gpsYear, g_vd.gpsMon, g_vd.gpsDay, g_vd.gpsHour, g_vd.gpsMin, g_vd.gpsSec);
  else
    snprintf(name, sizeof(name), "/canlog_%lu.txt", (unsigned long)millis());
  s_logFile = LittleFS.open(name, "w");
  if (!s_logFile) { Serial.println("[CANLOG] open file failed"); return; }
  strncpy(s_logName, name, sizeof(s_logName) - 1);
  s_recording = true;
  s_logFile.println("# CAN log: ms,id,ext,dlc,data(hex)");
  Serial.printf("[CANLOG] recording -> %s\n", name);
}

void canListenTask() {
  if (!s_listenMode) return;
  twai_message_t rx;
  char line[96];
  while (twai_receive(&rx, 0) == ESP_OK) {
    s_frameCount++;
    s_rateCount++;
    s_lastId = rx.identifier;
    s_lastFrameMs = millis();
    canbusDecode(rx);  // 预置解码: 0x453/0x454/0x41F/0x002 等直接解析
    uiNoteRawFrame(rx.identifier, rx.data_length_code, rx.data);  // V-A.3 F2 P2-24a: 喂入监听页原始帧环 (只存已收到的帧)
    // 录制始终存原始帧 (分析用)
    int n = snprintf(line, sizeof(line), "%lu,0x%X,%d,%d,",
                     (unsigned long)millis(), (unsigned)rx.identifier,
                     rx.extd ? 1 : 0, rx.data_length_code);
    for (int i = 0; i < rx.data_length_code && n < (int)sizeof(line) - 4; i++)
      n += snprintf(line + n, sizeof(line) - n, "%02X", rx.data[i]);
    if (canbusRawMode()) Serial.println(line);  // RAW: 每帧一行
    else canbusPrintDecoded(rx);                // DEC: 变化才打一行
    logLine(line);
  }
  uint32_t now = millis();
  if (now - s_rateWindowMs >= 1000) {
    s_rateFps = s_rateCount * 1000 / (now - s_rateWindowMs);
    s_rateCount = 0; s_rateWindowMs = now;
  }
  static uint32_t s_sumMs = 0;
  if (now - s_sumMs >= 5000) {  // 每 5 秒一行汇总 (两种模式都打)
    s_sumMs = now;
    canbusPrintSummary();
  }
}

bool canIsRecording() { return s_recording; }
uint32_t canFrameCount() { return s_frameCount; }
uint32_t canLastId() { return s_lastId; }
uint32_t canRateFps() { return s_rateFps; }
const char* canLogName() { return s_logName; }

void canListLogs() {
  if (!LittleFS.begin(true)) { Serial.println("[CAN] LittleFS mount failed"); return; }
  File root = LittleFS.open("/");
  Serial.println("[CAN] log files:");
  File f = root.openNextFile();
  while (f) {
    if (strstr(f.name(), "canlog_"))
      Serial.printf("  %s (%u bytes)\n", f.name(), (unsigned)f.size());
    f = root.openNextFile();
  }
}

void canExportLog(const char* name) {
  if (!LittleFS.begin(true)) { Serial.println("[CAN] LittleFS mount failed"); return; }
  char path[48];
  if (name && name[0]) snprintf(path, sizeof(path), "/%s", name);
  else if (s_logName[0]) snprintf(path, sizeof(path), "%s", s_logName);
  else {
    // 找最新的 canlog 文件
    File root = LittleFS.open("/");
    uint32_t best = 0; path[0] = 0;
    File f = root.openNextFile();
    while (f) {
      if (strstr(f.name(), "canlog_")) {
        uint32_t t = f.getLastWrite();
        if (t >= best) { best = t; snprintf(path, sizeof(path), "/%s", f.name()); }
      }
      f = root.openNextFile();
    }
    if (!path[0]) { Serial.println("[CANEXPORT] no log file"); return; }
  }
  File f = LittleFS.open(path, "r");
  if (!f) { Serial.printf("[CANEXPORT] open %s failed\n", path); return; }
  Serial.printf("[CANEXPORT] BEGIN %s (%u bytes)\n", path, (unsigned)f.size());
  uint8_t buf[512];
  while (f.available()) {
    size_t n = f.read(buf, sizeof(buf));
    Serial.write(buf, n);
  }
  Serial.printf("\n[CANEXPORT] END %s\n", path);
  f.close();
}

void canStatus() {
  Serial.printf("[CAN] mode=%s frames=%u lastId=0x%X rate=%u/s recording=%s %s\n",
                s_listenMode ? "LISTEN-ONLY" : "NORMAL", s_frameCount,
                (unsigned)s_lastId, s_rateFps,
                s_recording ? "YES" : "NO", s_recording ? s_logName : "");
}

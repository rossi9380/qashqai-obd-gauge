// Copyright (c) 2026 抖音搜索啊赛 (Douyin search Asai) / rossi9380 - Qashqai OBD Gauge (see NOTICE / LICENSE)
// ============================================================
// CAN 广播帧解码 (opendbc X-Trail 2017 DBC, MIT)
// 精确 placement 来源: cargeek.org 镜像 (opendbc rev 6b1645c362)
//   + research/nissan-qashqai-pids-verified.md
// DBC 位号约定: `start|len@0` = Motorola 大端, `start|len@1` = Intel 小端
// ============================================================
#include "canbus.h"
#include <cmath>  // 二期：fabsf（IDF 6.1 下 Arduino.h 不再间接带入）

// g_bc 定义在 globals.cpp, 这里只用
static bool s_rawMode = true;  // 默认 RAW 原始帧输出
static uint32_t s_lastFrameMs = 0;  // fix23 深度休眠: 最近任意帧时刻
uint32_t canbusLastFrameMs() { return s_lastFrameMs; }
static uint32_t s_lastBroadcastMs = 0;  // 最近广播帧 (非自身请求应答)
uint32_t canbusLastBroadcastMs() { return s_lastBroadcastMs; }
// 自身 OBD/UDS 请求的应答 ID: Mode01/DTC 0x7E8-0x7EF, UDS ABS 0x760/TPMS 0x778。
static bool isOwnResponseId(uint32_t id) {
  return (id >= 0x7E8 && id <= 0x7EF) || id == 0x760 || id == 0x778;
}

// ---------- DBC 信号提取 ----------
static uint64_t sigLE(const uint8_t* d, uint8_t start, uint8_t len) {
  // CAN-5: 与 sigBE() 同款入口校验 (A3 只修了 sigBE, sigLE 漏了)。
  // start>=64 时 (v >> start) 移位越界、len>64-start 时掩码 (1ULL<<len)
  // 移位越界, 均为 UB; 非法返回安全值 0。
  if (start >= 64 || len == 0 || len > 64 - start) return 0;
  uint64_t v = 0;
  for (int i = 0; i < 8; i++) v |= (uint64_t)d[i] << (8 * i);
  return (v >> start) & ((len >= 64) ? ~0ULL : ((1ULL << len) - 1));
}
static uint64_t sigBE(const uint8_t* d, uint8_t start, uint8_t len) {
  // A3: 参数校验先于一切移位运算。start+len>64 时 (64-start-len) 为负、
  // len==0 且 start==0 时移位 64, 均为 UB; 非法返回安全值 0。
  // (用 len > 64-start 而不用 start+len>64, 避免加法溢出。)
  if (start >= 64 || len == 0 || len > 64 - start) return 0;
  uint64_t v = 0;
  for (int i = 0; i < 8; i++) v = (v << 8) | d[i];  // d[0] 为最高字节
  return (v >> (64 - start - len)) & ((len >= 64) ? ~0ULL : ((1ULL << len) - 1));
}
static int64_t signExt(uint64_t v, uint8_t len) {
  if (len < 64 && (v & (1ULL << (len - 1)))) return (int64_t)(v | (~0ULL << len));
  return (int64_t)v;
}

void canbusSetRawMode(bool raw) { s_rawMode = raw; }
bool canbusRawMode() { return s_rawMode; }

bool canbusHeard(uint32_t id) {
  uint32_t now = millis(), t = 0;
  switch (id) {
    case 0x453: t = g_bc.t453; break;
    case 0x454: t = g_bc.t454; break;
    case 0x41F: t = g_bc.t41F; break;
    case 0x002: t = g_bc.t002; break;
    case 0x185: t = g_bc.t185; break;
    case 0x29A: t = g_bc.t29A; break;
    case 0x285: t = g_bc.t285; break;
    case 0x15C: t = g_bc.t15C; break;
    case 0x1C3: t = g_bc.t1C3; break;
    case 0x20B: t = g_bc.t20B; break;
    case 0x292: t = g_bc.t292; break;
    case 0x299: t = g_bc.t299; break;
    case 0x4F9: t = g_bc.t4F9; break;
    default: return false;
  }
  return t != 0 && (now - t < 2000);  // 2 秒内听到算 live
}

// ---------- heard* 超时清零 (P1-11) ----------
// 由调用方每 loop 调一次 (建议调用点见 canbus.h)。任一帧超过 2 秒
// 未收到, 把对应的 heard* 与 t* 一起清零, 让 heard* 本身带超时语义。
// canbusHeard() 语义不变 (仍查 t* 时间戳)。
// 注意: 不能只在 canbusDecode 内顺带做——总线彻底静默时无帧到达,
// decode 不跑, 超时就永远清不掉。
void canbusTick() {
  uint32_t now = millis();
  struct Slot { uint32_t* t; bool* heard; };
  static const Slot slots[] = {
    { &g_bc.t453, &g_bc.heard453 }, { &g_bc.t454, &g_bc.heard454 },
    { &g_bc.t41F, &g_bc.heard41F }, { &g_bc.t002, &g_bc.heard002 },
    { &g_bc.t185, &g_bc.heard185 }, { &g_bc.t29A, &g_bc.heard29A },
    { &g_bc.t285, &g_bc.heard285 }, { &g_bc.t15C, &g_bc.heard15C },
    { &g_bc.t1C3, &g_bc.heard1C3 }, { &g_bc.t20B, &g_bc.heard20B },
    { &g_bc.t292, &g_bc.heard292 }, { &g_bc.t299, &g_bc.heard299 },
    { &g_bc.t4F9, &g_bc.heard4F9 },
  };
  for (uint8_t i = 0; i < sizeof(slots) / sizeof(slots[0]); i++) {
    // 有符号差值比较, millis 回绕安全
    if (*slots[i].t != 0 && (int32_t)(now - *slots[i].t) >= 2000) {
      *slots[i].heard = false;
      *slots[i].t = 0;
    }
  }
}

// ---------- CAN-10: 监听退出时清零 g_bc ----------
// canListenEnd() (obd.cpp, F1 文件) 应在回正常模式时调用本函数:
// 出监听瞬间旧 CAN 值仍为 live (heard/t* 未过期), UI 会继续显示旧值最长
// 2 秒; canbusTick() 只清 heard/t*, 不清值字段, 故此处用 CanBroadcast{}
// 把 heard/t* 与全部值字段一起复位到构造初态, 与 resetPidValidity() 对
// OBD 值的立即作废对称。本函数只清 g_bc, 不碰 g_vd、不发 CAN 帧、
// 不改车辆通信行为。
void canbusReset() {
  g_bc = CanBroadcast{};
}

const char* canbusGearStr(int8_t g) {
  switch (g) {
    case 1: return "P";
    case 2: return "R";
    case 3: return "N";
    case 4: return "D";
    case 6: return "L";
    default: return "--";
  }
}

void canbusDecode(const twai_message_t& msg) {
  s_lastFrameMs = millis();  // fix23: 任意帧都算总线活动 (含 OBD 应答)
  if (!msg.extd && !isOwnResponseId(msg.identifier))
    s_lastBroadcastMs = s_lastFrameMs;  // 广播帧单独记 (静默核查自身应答不算活动)
  if (msg.extd || msg.rtr) return;
  uint8_t d[8] = {0};
  uint8_t n = msg.data_length_code > 8 ? 8 : msg.data_length_code;
  for (uint8_t i = 0; i < n; i++) d[i] = msg.data[i];
  uint32_t now = millis();

  switch (msg.identifier) {
    case 0x453: {  // LIGHTS: RIGHT `12|1@0+` LEFT `11|1@0+` HEAD `5|1@0+`
      if (msg.data_length_code < 2) return;  // P1-10: DLC 校验 (最高位 bit12 需 byte1)
      // 实车校准 2026-12-05: 本车 bit11/12 与 DBC 相反（左打灯亮右箭头）。
      // DBC (X-Trail) 称 bit11=左、bit12=右；本车实测相反，故对调。
      // 若日后 CAN 监听证实 bit11=左，则改回此处并检查图标素材是否左右颠倒。
      g_bc.blinkerR = sigBE(d, 11, 1);
      g_bc.blinkerL = sigBE(d, 12, 1);
      g_bc.headlight = sigBE(d, 5, 1);
      g_bc.heard453 = true; g_bc.t453 = now;
      break;
    }
    case 0x454: {  // DOORS_LIGHTS (实车标定 2026-12-11, X-Trail DBC 位号是错的)
      if (msg.data_length_code < 7) return;  // P1-10: DLC 校验 (最高位 bit55 需 byte6)
      // 逐门实测原始帧 (2026-12-11 13:12, 全关作基准):
      // 全关 EA C4 20 00 00 55 34 10; 左前开 ..80 95..; 右前开 ..80 65..;
      // 右后开 ..80 56..; 左后开 ..80 59..; 尾门开 ..80 55 B4..。
      // byte5 (第 6 字节) 每 2 位一扇门, 01=关、10=开:
      //   bits 7-6 左前、bits 5-4 右前、bits 3-2 左后、bits 1-0 右后。
      // byte6 bit7: 尾门, 0=关、1=开。byte4 bit7: 任一门开 (0=全关、1=有门开),
      //   六组实测均与五扇门开/关的或一致, 可作车门提醒总开关 (此处只注释,
      //   横幅逻辑仍走 doorOpen/bootOpen 的或, 不动)。
      // 旧 DBC (OPEN: FL 45/FR 47/RL 43/RR 41, boot 55) 在全关帧上
      // 全解出 1, 故车门提醒常亮误报。
      g_bc.doorOpen[0] = (((d[5] >> 6) & 0x03) == 0x02);  // 左前
      g_bc.doorOpen[1] = (((d[5] >> 4) & 0x03) == 0x02);  // 右前
      g_bc.doorOpen[2] = (((d[5] >> 2) & 0x03) == 0x02);  // 左后
      g_bc.doorOpen[3] = (((d[5] >> 0) & 0x03) == 0x02);  // 右后
      g_bc.bootOpen = ((d[6] >> 7) & 0x01) != 0;          // 尾门
      g_bc.brakeLight = sigBE(d, 54, 1);
      g_bc.brakePedal = sigBE(d, 23, 1);
      // 2026-12-11 诊断追加 (P2-24a): 原始帧快照, 供诊断页 RAW 行显示。
      for (uint8_t i = 0; i < 8; i++) g_bc.raw454[i] = d[i];
      g_bc.heard454 = true; g_bc.t454 = now;
      break;
    }
    case 0x41F: {  // GEARBOX: GEAR_SHIFTER (实车标定 2026-12-11, X-Trail DBC 位号是错的)
      if (msg.data_length_code < 2) return;  // P1-10: DLC 校验 (最高位 bit13 需 byte1)
      // P2-11: 挡位只接受 1/2/3/4/6, 其余值不更新 g_bc.gear
      // 实车挂挡实测 (2026-12-11 13:08): P 原始 0800、R 1000、N 1800、D 2000,
      // 第二字节恒 00; 挡位 = 第一字节 bits 3-5, 即 (byte0>>3)&0x07:
      // P=(0x08>>3)=1、R=(0x10>>3)=2、N=(0x18>>3)=3、D=(0x20>>3)=4。
      // 旧 DBC `5|3@0+` (sigBE(d,5,3)) 在这四组实测上全解出 0, 故一直显 --。
      // L 未实测, DBC 值 6 按此位号应为 0x30, 先按 6=L 写上, 待验。
      int8_t g = (int8_t)((d[0] >> 3) & 0x07);  // 1=P 2=R 3=N 4=D 6=L
      if (g == 1 || g == 2 || g == 3 || g == 4 || g == 6) g_bc.gear = g;
      g_bc.sports = sigBE(d, 13, 1);
      // 2026-12-11 诊断追加 (P2-24a): 原始帧快照 (2 字节), 供诊断页 41F 行显示。
      g_bc.raw41F[0] = d[0]; g_bc.raw41F[1] = d[1];
      g_bc.heard41F = true; g_bc.t41F = now;
      break;
    }
    case 0x002: {  // STEER_ANGLE_SENSOR: ANGLE `0|16@1-` x-0.1, RATE `16|8@1+`
      if (msg.data_length_code < 3) return;  // P1-10: DLC 校验 (RATE 占 byte2)
      g_bc.steerAngleBc = (float)signExt(sigLE(d, 0, 16), 16) * -0.1f;
      g_bc.steerRate = (float)sigLE(d, 16, 8);
      // P2-12: steerBcValid 全仓无读者 (ui.cpp 用 canbusHeard(0x002)), 不再写;
      // 字段删除见 data.h 修改请求。
      g_bc.heard002 = true; g_bc.t002 = now;
      break;
    }
    case 0x185: {  // STEER_TORQUE_SENSOR: ANGLE `23|18@0+` x-0.01+1310
                 // TORQUE_DRIVER `7|12@0+` x-0.01+20.47
      if (msg.data_length_code < 6) return;  // P1-10: DLC 校验 (ANGLE 占 bit23-40, 需 byte5)
      g_bc.steerAngle2 = (float)sigBE(d, 23, 18) * -0.01f + 1310.0f;
      // P2-11: 转向角2钳制到 ±720° (与 0x002 交叉核对未采用, 见汇报)
      if (g_bc.steerAngle2 > 720.0f) g_bc.steerAngle2 = 720.0f;
      else if (g_bc.steerAngle2 < -720.0f) g_bc.steerAngle2 = -720.0f;
      g_bc.steerTorque = (float)sigBE(d, 7, 12) * -0.01f + 20.47f;
      g_bc.heard185 = true; g_bc.t185 = now;
      break;
    }
    case 0x29A: {  // WHEEL_SPEEDS_FRONT: FR `7|16@0+` FL `23|16@0+` x0.005
      if (msg.data_length_code < 5) return;  // P1-10: DLC 校验 (FL 占 bit23-38, 需 byte4)
      // P2-11: raw==0xFFFF 为哨兵, 按未听到处理 (该轮不更新; 两轮都哨兵则不置 heard)
      bool ok29A = false;
      uint16_t rawFR = (uint16_t)sigBE(d, 7, 16);
      uint16_t rawFL = (uint16_t)sigBE(d, 23, 16);
      if (rawFR != 0xFFFF) { g_bc.wheelFR = (float)rawFR * 0.005f; ok29A = true; }
      if (rawFL != 0xFFFF) { g_bc.wheelFL = (float)rawFL * 0.005f; ok29A = true; }
      if (ok29A) { g_bc.heard29A = true; g_bc.t29A = now; }
      break;
    }
    case 0x285: {  // WHEEL_SPEEDS_REAR: RR `7|16@0+` RL `23|16@0+` x0.005
      if (msg.data_length_code < 5) return;  // P1-10: DLC 校验 (RL 占 bit23-38, 需 byte4)
      // P2-11: raw==0xFFFF 为哨兵, 按未听到处理 (该轮不更新; 两轮都哨兵则不置 heard)
      bool ok285 = false;
      uint16_t rawRR = (uint16_t)sigBE(d, 7, 16);
      uint16_t rawRL = (uint16_t)sigBE(d, 23, 16);
      if (rawRR != 0xFFFF) { g_bc.wheelRR = (float)rawRR * 0.005f; ok285 = true; }
      if (rawRL != 0xFFFF) { g_bc.wheelRL = (float)rawRL * 0.005f; ok285 = true; }
      if (ok285) { g_bc.heard285 = true; g_bc.t285 = now; }
      break;
    }
    case 0x15C: {  // GAS_PEDAL: GAS `47|10@0+` raw 0-1023 (DBC 无换算,
                   // 按满量程显示百分比, 待实车核对)
      if (msg.data_length_code < 8) return;  // P1-10: DLC 校验 (GAS 占 bit47-56, 需 byte7)
      g_bc.gasRaw = (uint16_t)sigBE(d, 47, 10);
      g_bc.gasPct = g_bc.gasRaw * 100.0f / 1023.0f;
      g_bc.heard15C = true; g_bc.t15C = now;
      break;
    }
    case 0x1C3: {  // PROPILOT_BRAKE: PRESSURE `5|9@0+` raw 0-511 (无换算)
                 // BRAKE_ACTIVE `47|1@0+`
      if (msg.data_length_code < 6) return;  // P1-10: DLC 校验 (BRAKE_ACTIVE 在 bit47, 需 byte5)
      g_bc.brakePressBc = (uint16_t)sigBE(d, 5, 9);
      g_bc.brakeActive = sigBE(d, 47, 1);
      g_bc.heard1C3 = true; g_bc.t1C3 = now;
      break;
    }
    case 0x20B: {  // CRUISE_THROTTLE: USER_BRAKE_PRESSED `21|1@0+`
      if (msg.data_length_code < 3) return;  // P1-10: DLC 校验 (bit21 需 byte2)
      g_bc.brakePedal20B = sigBE(d, 21, 1);
      g_bc.heard20B = true; g_bc.t20B = now;
      break;
    }
    case 0x292: {  // ACCEL: ROUGH_ACCEL `7|16@0+` x0.0005-16.5 m/s^2
      if (msg.data_length_code < 3) return;  // P1-10: DLC 校验 (bit7-22 需 byte2)
      g_bc.roughAccel = (float)sigBE(d, 7, 16) * 0.0005f - 16.5f;
      // CAN-6 (协调员裁定 D5): 旧注释称"钳制到合理范围 ±12 m/s²", 与代码
      // ±16.5 不符。已对 DBC 核实: research/nissan-qashqai-pids-verified.md:72
      // 只给换算 x0.0005-16.5, 满量程即 [-16.5, +16.2675], 未给 ±12 量程;
      // 工作区内无 .dbc 文件, 上游 opendbc 最小/最大值未取到, DBC 含糊。
      // 按 D5: 只改注释、代码值不动, ±12 是否改为真钳制限值记为未决, 待批准人定夺。
      // 注: 现有钳制 ±16.5 在满量程内恒不触发 (仅防浮点越界), 等效于不钳制;
      // 急刹判断不走此值 (走车速差分), 故不影响 harshBrake 计数。
      if (g_bc.roughAccel > 16.5f) g_bc.roughAccel = 16.5f;
      else if (g_bc.roughAccel < -16.5f) g_bc.roughAccel = -16.5f;
      g_bc.heard292 = true; g_bc.t292 = now;
      break;
    }
    case 0x299: {  // ESP: ESP_DISABLED `24|1@0+`
      if (msg.data_length_code < 4) return;  // P1-10: DLC 校验 (bit24 需 byte3)
      g_bc.espDisabled = sigBE(d, 24, 1);
      g_bc.heard299 = true; g_bc.t299 = now;
      break;
    }
    case 0x4F9: {  // HUD: 安全带帧. 位定义未在公开 DBC 镜像中确认,
                   // v1.0 只记"听到 + 原始数据", 不猜位.
                   // 上车标定: 系/解安全带, 看哪位翻转, 再填解码.
      g_bc.heard4F9 = true; g_bc.t4F9 = now;
      for (uint8_t i = 0; i < 8; i++) g_bc.raw4F9[i] = d[i];
      break;
    }
    default: break;
  }
}

// ---------- 监听模式解码打印 (变化才打一行) ----------
void canbusPrintDecoded(const twai_message_t& msg) {
  if (msg.extd || msg.rtr) return;
  // 各信号的上次打印值 (变化阈值防刷屏)
  static bool o_bl = false, o_br = false, o_hl = false;
  static bool o_do[4] = {false, false, false, false};
  static bool o_boot = false, o_blight = false, o_bped = false;
  static int8_t o_gear = -9;
  static bool o_sports = false;
  static float o_ang = 9999, o_rate = -1, o_ang2 = 9999, o_trq = 9999;
  static float o_fl = -1, o_fr = -1, o_rl = -1, o_rr = -1;
  static float o_gas = -1;
  static uint16_t o_bp = 0xFFFF;
  static bool o_ba = false;  // P2-13: 上次 brakeActive
  static float o_acc = 9999;
  static bool o_esp = false;
  static bool o_4f9 = false;
  static uint8_t o_raw4f9[8] = {0};

  switch (msg.identifier) {
    case 0x453:
      if (g_bc.blinkerL != o_bl || g_bc.blinkerR != o_br || g_bc.headlight != o_hl) {
        o_bl = g_bc.blinkerL; o_br = g_bc.blinkerR; o_hl = g_bc.headlight;
        Serial.printf("[DEC] 453 灯光 左转:%s 右转:%s 大灯:%s\n",
                      o_bl ? "ON" : "OFF", o_br ? "ON" : "OFF", o_hl ? "ON" : "OFF");
      }
      break;
    case 0x454:
      if (g_bc.doorOpen[0] != o_do[0] || g_bc.doorOpen[1] != o_do[1] ||
          g_bc.doorOpen[2] != o_do[2] || g_bc.doorOpen[3] != o_do[3] ||
          g_bc.bootOpen != o_boot || g_bc.brakeLight != o_blight ||
          g_bc.brakePedal != o_bped) {
        for (int i = 0; i < 4; i++) o_do[i] = g_bc.doorOpen[i];
        o_boot = g_bc.bootOpen; o_blight = g_bc.brakeLight; o_bped = g_bc.brakePedal;
        Serial.printf("[DEC] 454 车门 左前:%s 右前:%s 左后:%s 右后:%s 尾门:%s 刹车灯:%s 踏板:%s\n",
                      o_do[0] ? "开" : "关", o_do[1] ? "开" : "关",
                      o_do[2] ? "开" : "关", o_do[3] ? "开" : "关",
                      o_boot ? "开" : "关", o_blight ? "ON" : "OFF", o_bped ? "踩下" : "松开");
      }
      break;
    case 0x41F:
      if (g_bc.gear != o_gear || g_bc.sports != o_sports) {
        o_gear = g_bc.gear; o_sports = g_bc.sports;
        Serial.printf("[DEC] 41F 挡位:%s 运动模式:%s\n",
                      canbusGearStr(o_gear), o_sports ? "ON" : "OFF");
      }
      break;
    case 0x002:
      if (fabsf(g_bc.steerAngleBc - o_ang) >= 1.0f || fabsf(g_bc.steerRate - o_rate) >= 5.0f) {
        o_ang = g_bc.steerAngleBc; o_rate = g_bc.steerRate;
        Serial.printf("[DEC] 002 转向角:%+.1f° 角速度:%.0f°/s\n", o_ang, o_rate);
      }
      break;
    case 0x185:
      if (fabsf(g_bc.steerAngle2 - o_ang2) >= 1.0f || fabsf(g_bc.steerTorque - o_trq) >= 0.5f) {
        o_ang2 = g_bc.steerAngle2; o_trq = g_bc.steerTorque;
        Serial.printf("[DEC] 185 转向角2:%+.1f° 方向盘扭矩:%+.2fNm\n", o_ang2, o_trq);
      }
      break;
    case 0x29A:
      if (fabsf(g_bc.wheelFL - o_fl) >= 1.0f || fabsf(g_bc.wheelFR - o_fr) >= 1.0f) {
        o_fl = g_bc.wheelFL; o_fr = g_bc.wheelFR;
        Serial.printf("[DEC] 29A 前轮速 左:%.1f 右:%.1f km/h\n", o_fl, o_fr);
      }
      break;
    case 0x285:
      if (fabsf(g_bc.wheelRL - o_rl) >= 1.0f || fabsf(g_bc.wheelRR - o_rr) >= 1.0f) {
        o_rl = g_bc.wheelRL; o_rr = g_bc.wheelRR;
        Serial.printf("[DEC] 285 后轮速 左:%.1f 右:%.1f km/h\n", o_rl, o_rr);
      }
      break;
    case 0x15C:
      if (fabsf(g_bc.gasPct - o_gas) >= 2.0f) {
        o_gas = g_bc.gasPct;
        Serial.printf("[DEC] 15C 油门:%.0f%% (raw %u/1023)\n", o_gas, g_bc.gasRaw);
      }
      break;
    case 0x1C3:
      if (g_bc.brakePressBc != o_bp || g_bc.brakeActive != o_ba) {  // P2-13: 漏 brakeActive 已补
        o_bp = g_bc.brakePressBc; o_ba = g_bc.brakeActive;
        Serial.printf("[DEC] 1C3 刹车压力raw:%u 刹车激活:%s\n",
                      o_bp, o_ba ? "YES" : "NO");
      }
      break;
    case 0x292:
      if (fabsf(g_bc.roughAccel - o_acc) >= 0.1f) {
        o_acc = g_bc.roughAccel;
        Serial.printf("[DEC] 292 纵向加速度:%+.2f m/s^2\n", o_acc);
      }
      break;
    case 0x299:
      if (g_bc.espDisabled != o_esp) {
        o_esp = g_bc.espDisabled;
        Serial.printf("[DEC] 299 ESP:%s\n", o_esp ? "已关闭" : "开启");
      }
      break;
    case 0x4F9: {
      bool changed = !o_4f9;
      for (int i = 0; i < 8 && !changed; i++) changed = (g_bc.raw4F9[i] != o_raw4f9[i]);
      if (changed) {
        o_4f9 = true;
        for (int i = 0; i < 8; i++) o_raw4f9[i] = g_bc.raw4F9[i];
        Serial.print("[DEC] 4F9 安全带帧已收到 原始:");
        for (int i = 0; i < 8; i++) Serial.printf(" %02X", g_bc.raw4F9[i]);
        Serial.println(" (位定义待上车标定)");
      }
      break;
    }
    default: break;
  }
}

void canbusPrintSummary() {
  Serial.print("[SUM] ");
  Serial.printf("453:%s ", canbusHeard(0x453) ? "OK" : "--");
  Serial.printf("454:%s ", canbusHeard(0x454) ? "OK" : "--");
  Serial.printf("41F:%s ", canbusHeard(0x41F) ? canbusGearStr(g_bc.gear) : "--");
  Serial.printf("002:%s ", canbusHeard(0x002) ? String(g_bc.steerAngleBc, 1).c_str() : "--");
  // P1-12: 未听到印 `--`, 与同函数其他项一致
  if (canbusHeard(0x29A)) Serial.printf("29A:%.0f/%.0f ", g_bc.wheelFL, g_bc.wheelFR);
  else Serial.print("29A:--/-- ");
  if (canbusHeard(0x285)) Serial.printf("285:%.0f/%.0f ", g_bc.wheelRL, g_bc.wheelRR);
  else Serial.print("285:--/-- ");
  if (canbusHeard(0x15C)) Serial.printf("15C:%.0f%% ", g_bc.gasPct);
  else Serial.print("15C:-- ");
  Serial.printf("4F9:%s ", canbusHeard(0x4F9) ? "OK(位待定)" : "--");
  if (canbusHeard(0x1C3)) Serial.printf("1C3:%u ", g_bc.brakePressBc);
  else Serial.print("1C3:-- ");
  Serial.println();
}

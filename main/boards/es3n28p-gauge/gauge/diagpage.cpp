// Copyright (c) 2026 抖音搜索啊赛 (Douyin search Asai) / rossi9380 - Qashqai OBD Gauge (see NOTICE / LICENSE)
// ============================================================
// V-A.3 F4: SYSTEM DIAGNOSTICS 独立诊断页 (第 12 页, PAGE_DIAG; 二期: V-B 的第 10 页后移两位)
// 任务书第五部分 + 审计 §7 (58 行字段核对)。
// 只读显示: 每帧现取 g_vd / g_bc / g_persist 与访问器, 无值缓存,
// 不改全局量, 不发 CAN/UDS 请求, 不改原有页面数据逻辑。
// 状态色: OK 绿 / TIMEOUT·部分失效 琥珀 / 从未听到·无有效值 暗色 / N/A 暗色。
// 版式: 320x240, 标题 18px + 2 列 x 3 行分区 (每区 160x72, 头 11px + 6 行 x 9px),
// 每行 ≤26 字符 (font 1, 6px/字), putLine() 硬截断 26 字兜底, 永不越屏。
// 例外 (2026-12-11 诊断追加): A CAN 区 7 行 (41F 行 + RAW 行), 行距 8px
// (font 1 字高 8px, 7 行占 13+6*8+8=69 < 72, 不碰下一区区头); 其余五区
// 仍 6 行 x 9px。全页共 37 行, E/F 区行号顺延一位 (E 29/30, F 35/36)。
// V-B N-1 (方案 A 脏行重画): 首次绘制走全量路径并填渲染缓存
// (37 行 x 27B 文本 + 37B 状态, 约 1KB); 500ms 例行 tick 只重画文本或
// 状态变了的行 (擦该行 156x(8/9) C_BG + drawString), 静止值零绘制调用,
// 不再有每 500ms 一次 fillScreen 全屏擦黑。标题与区头只在首次画。
// 缓存失效点 (ui.cpp 接线): s_uiDirty / 告别结束 / 监听返回 / 横幅变化
// 走首次绘制; 药丸过期只标脏 F 区第 5、6 行 (行号 35、36)。
// resolveRow() 本体、kDiagRows[]、六区结构、500ms 周期一律不动。
// (2026-12-11 诊断追加除外: A 区加 41F/RAW 两行, 行号顺延, 见上。)
// 例外 (R-03 LCD 诊断补丁 2026-12-08, GPT 建议)：诊断页只读显示 USB CDC 统计，
// A6/B6/F6 三行原纯 N/A 占位改作 USB TX/NE/RX 行（原文见报告
// 24-usbdiag-patch-report.md，可恢复）；六区结构、500ms 周期不动。
// 例外二 (R-03 第二版诊断补丁 2026-12-08, GPT 建议)：C6 行原纯 N/A 占位
// "FAIL SEG UDS RAW RX SW N/A" 改作启动行 BOOT <计数> RST <复位原因短名>
// （启动时记 esp_reset_reason() + RTC 内存启动计数，只读显示，原文可恢复）；
// 其余 32 行、六区结构、500ms 周期不动。
// 补项 (IDF 审计 2026-12-08)：NE 行末尾加 CANWRITE 0/1，只读采样
// esp_usb_console_write_available()（TX 中断挂起标志，非端点健康证明），
// 回答“停滞态下它返回什么”；诊断期间不要在停滞态调 fflush（会丢 64B 暂存数据）。
// ============================================================
#include "diagpage.h"

#include <cstdio>
#include <cstring>

#include "author_mark.h"
#include "canbus.h"
#include "obd.h"
#include "sensors.h"
#include "ui.h"

#include <esp_heap_caps.h>
#include <esp_system.h>

const char* diagFwVersion() { return "V-B"; }

#ifndef DIAGPAGE_HOST_TEST
// 二期: Arduino 的 ESP.getFreeHeap()/getFreePsram() 在 IDF shim 里没有,
// 用 IDF 等价调用 (heap_caps_get_free_size(MALLOC_CAP_SPIRAM) = 空闲 PSRAM)。
uint32_t diagMemHeapFree() { return esp_get_free_heap_size(); }
uint32_t diagMemPsramFree() { return heap_caps_get_free_size(MALLOC_CAP_SPIRAM); }
#endif

// PID 字节表: 与 obd.cpp:55-76 s_pids[] 顺序一致 (PidIdx P_RPM..P_MIL)。
const uint8_t kDiagPidBytes[PID_N] = {
  0x0C, 0x0D, 0x05, 0x42, 0x0B, 0x0F, 0x0E, 0x11, 0x04, 0x10, 0x49,
  0x06, 0x07, 0x14, 0x15, 0x4D, 0x34, 0x5E, 0x23, 0x2F, 0x46, 0x1F,
  0x01,  // P_MIL (2026-12-11 诊断追加)
};

// 9 个未确认 PID (2026-12-11 页数据, 固定顺序): 0E 点火提前, 49 油门踏板,
// 06 短期修正, 07 长期修正, 14 氧 B1, 15 氧 B2, 4D 节气门指令, 34 空燃比, 5E 燃油流速。
static const uint8_t kPid9[9] = {0x0E, 0x49, 0x06, 0x07, 0x14,
                                 0x15, 0x4D, 0x34, 0x5E};

// ---------------- 状态 ----------------
enum DiagStatus : uint8_t {
  DIAG_OK,    // 正常 (绿)
  DIAG_WARN,  // 超时 / 部分失效 (琥珀)
  DIAG_OFF,   // 从未听到 / 无有效值 (暗色 --)
  DIAG_NA,    // 无数据源 (暗色 N/A)
};
static uint16_t statusColor(DiagStatus s) {
  switch (s) {
    case DIAG_OK: return C_GREEN;
    case DIAG_WARN: return C_AMBER;
    default: return C_DIM;  // DIAG_OFF / DIAG_NA
  }
}
// 全知 -> OK; 部分知 -> WARN; 全不知 -> OFF (供多值行统一口径)。
static DiagStatus combineStatus(int known, int total) {
  if (known >= total) return DIAG_OK;
  if (known > 0) return DIAG_WARN;
  return DIAG_OFF;
}

// ---------------- 有界格式化 (最坏宽度已核算, 见设计文档; putLine 再硬截断) ----------------
// 距上次时间戳: <10s 显示一位小数, 否则秒/分/时 (t==0 -> "--")。
static void fmtAge(uint32_t t, uint32_t now, char* buf, size_t n) {
  if (t == 0) { snprintf(buf, n, "--"); return; }
  uint32_t ageMs = now - t;
  if (ageMs < 10000) {
    snprintf(buf, n, "%lu.%lus", (unsigned long)(ageMs / 1000),
             (unsigned long)((ageMs % 1000) / 100));
  } else {
    uint32_t s = ageMs / 1000;
    if (s < 100000) snprintf(buf, n, "%lus", (unsigned long)s);
    else if (s / 60 < 100000) snprintf(buf, n, "%lum", (unsigned long)(s / 60));
    else snprintf(buf, n, "%luh", (unsigned long)(s / 3600));
  }
}
// 计数: <10000 原样, <1M 用 K, 否则 M。
static void fmtCount(uint32_t v, char* buf, size_t n) {
  if (v < 10000) snprintf(buf, n, "%lu", (unsigned long)v);
  else if (v < 1000000) snprintf(buf, n, "%luK", (unsigned long)(v / 1000));
  else snprintf(buf, n, "%luM", (unsigned long)(v / 1000000));
}
// 里程 km: <100000 原样取整, 否则 k (ODO/行程共用)。
static void fmtKm(float km, char* buf, size_t n) {
  if (km < 100000.0f) snprintf(buf, n, "%.0f", (double)km);
  else snprintf(buf, n, "%.0fk", (double)(km / 1000.0f));
}
// 整数值 (RPM/车速等): 超 99999 显示 99999+ (不溢出行宽)。
static void fmtInt0(float v, char* buf, size_t n) {
  if (v >= 100000.0f) snprintf(buf, n, "99999+");
  else if (v <= -10000.0f) snprintf(buf, n, "-9999+");
  else snprintf(buf, n, "%.0f", (double)v);
}
// 内存: KB <10000 显示 xK, 否则 xM (ESP32-S3 实测堆 <512K、PSRAM <8M, 远不到进位)。
static void fmtMemKB(uint32_t bytes, char* buf, size_t n) {
  uint32_t kb = bytes / 1024;
  if (kb < 10000) snprintf(buf, n, "%luK", (unsigned long)kb);
  else snprintf(buf, n, "%luM", (unsigned long)(kb / 1024));
}
static void fmtMemMB(uint32_t bytes, char* buf, size_t n) {
  uint32_t mb = bytes / 1048576;
  if (mb < 10000) snprintf(buf, n, "%luM", (unsigned long)mb);
  else snprintf(buf, n, "9999M+");
}
// 运行时间 HH:MM:SS (小时可超 99, millis() 上限 1193:02:47)。
static void fmtUptime(uint32_t ms, char* buf, size_t n) {
  snprintf(buf, n, "%lu:%02lu:%02lu", (unsigned long)(ms / 3600000),
           (unsigned long)((ms / 60000) % 60), (unsigned long)((ms / 1000) % 60));
}

// ---------------- CAN 槽位 (§7.1: 0x454/0x453/0x299) ----------------
struct CanSlot {
  uint32_t id;
  uint32_t CanBroadcast::*t;
};
static const CanSlot kCanSlots[] = {
  {0x454, &CanBroadcast::t454},
  {0x453, &CanBroadcast::t453},
  {0x299, &CanBroadcast::t299},
};

// ---------------- 字段映射表 (字段 -> 数据结构/字段名/无效时显示) ----------------
// sec: 0=A CAN, 1=B BRAKE, 2=C OBD, 3=D GPS, 4=E TEMP, 5=F SYSTEM。
// fixed 非空时为纯 N/A 行 (无数据源, 原文照显); 否则由 resolveRow() 现取 live 值。
// E5 行原预留 "TMP-3 PEND" 已由协调员合 patch 接入 dsLastError() (SRC_TMP_DS_ERR);
// 其余 N/A 项的接入方式见设计文档映射表 (须新增访问器/采集逻辑, 不属本组范围)。
enum DiagSrc : uint8_t {
  SRC_CAN_ID,       // p0 = kCanSlots 下标
  SRC_CAN_BAUD,     // 波特率 + 帧计数/速率 (监听模式才有意义)
  SRC_CAN_41F,      // 2026-12-11 诊断追加: 0x41F 收听状态 + 挡位值 + 原始 2 字节
  SRC_CAN_RAW,      // 2026-12-11 诊断追加 (P2-24a 实现): 0x454 最近原始帧 8 字节
  SRC_BRK_PAIR,     // 454 踏板 + 刹车灯
  SRC_BRK_SW_ESP,   // UDS 刹车开关 + 299 ESP
  SRC_BRK_PRESS,    // UDS 1209 原始值 + 1C3 原始值
  SRC_BRK_20B_ACC,  // 20B 踏板 + 292 纵向加速度 + 1C3 激活
  SRC_OBD_LINK,     // linked / everLinked
  SRC_OBD_PIDS,     // RPM + 车速 (obdPidValue/Valid)
  SRC_OBD_PIDS2,    // 水温 + 电压
  SRC_OBD_DTC,      // dtcCount/Codes/ReadOk/Incomplete/ReadMs
  SRC_OBD_SUP_CLR,  // 支持 PID 数 + 清码 N/A + 清码后复读 N/A
  SRC_OBD_PID_SUP,  // 2026-12-11 页数据: 9 个未确认 PID 支持状态 (p0=0 前 5 个, p0=1 后 4 个)
  SRC_GPS_FIX,      // gpsFix / gpsSats
  SRC_GPS_LAT,      // gpsLat (仅定位有效时显示, 丢星不残留)
  SRC_GPS_LON,      // gpsLon (同上)
  SRC_GPS_SPD_ALT,  // gpsSpeed / gpsAlt (同上)
  SRC_GPS_TIME,     // GPS 时间 + 距上次定位
  SRC_GPS_TRK_NA,   // 轨迹点数 + NMEA/PMTK N/A
  SRC_TMP_CABIN,    // cabinTemp / cabinValid (CRC 门) + CRC 状态
  SRC_TMP_COOL_INT, // 水温 + 进气温度 (PID)
  SRC_TMP_OILS,     // VVT 机油温 + 2095 机油温 + CVT 油温
  SRC_TMP_AMB,      // 环境温度 (PID 0x46)
  SRC_TMP_DS_ERR,   // DS18B20 最近一次失败原因码 (F3 TMP-3, dsLastError; 协调员合 patch 接入)
  SRC_SYS_FW_UP,    // 固件版本 + 运行时间
  SRC_SYS_PAGE,     // 当前页 / 模式 / 自检 / 夜间 / 亮度
  SRC_SYS_ODO,      // 累计里程 / 累计油耗
  SRC_SYS_EPOCH_HEAP,  // NVS 上次 GPS 时间 + 空闲堆
  SRC_SYS_TRIP_MEM,    // 本趟里程/时长 + PSRAM
  SRC_USB_TX,          // USB CDC TX 调用/接受/门控丢弃 (R-03 LCD 诊断补丁，只读快照)
  SRC_USB_NE,          // USB CDC 非空写调用/接受字节 (同上)
  SRC_USB_RX,          // USB CDC RX 字节 + 最近 TX/RX 时刻 (同上)
  SRC_SYS_BOOT,        // 启动计数 + 最近一次复位原因短名 (R-03 第二版诊断补丁，只读快照)
  SRC_NA,           // 纯 N/A 行 (fixed 原文照显)
};
struct DiagRow {
  uint8_t sec;
  DiagSrc src;
  uint8_t p0;
  const char* fixed;
};
static const DiagRow kDiagRows[] = {
  // A CAN (§7.1)
  {0, SRC_CAN_ID, 0, nullptr},  // 454: heard454/t454 + 踏板解码值
  {0, SRC_CAN_ID, 1, nullptr},  // 453: heard453/t453
  {0, SRC_CAN_ID, 2, nullptr},  // 299: heard299/t299
  {0, SRC_CAN_BAUD, 0, nullptr},  // 波特率 (obdProbeBaudIdx) + 帧计数/速率 (监听)
  // 2026-12-11 诊断追加: 41F 收听状态 + 挡位 + 原始 2 字节 (原固定 N/A 行
  // 拆为 41F 行 + RAW 行两行, A 区 7 行)。
  {0, SRC_CAN_41F, 0, nullptr},  // 41F: heard41F/t41F + 挡位值 + 原始字节
  {0, SRC_CAN_RAW, 0, nullptr},  // 454 最近原始帧 8 字节 (P2-24a 实现, 1Hz 刷新)
  {0, SRC_USB_TX, 0, nullptr},  // R-03 LCD 诊断补丁：USB TX 调用/接受/门控丢弃（原 "ERR N/A Q N/A BELT BIT N/A" 占位）
  // B BRAKE (§7.2)
  {1, SRC_BRK_PAIR, 0, nullptr},     // 踏板 + 刹车灯 (454, heard 门控)
  {1, SRC_BRK_SW_ESP, 0, nullptr},   // UDS 刹车开关 (brakeOn/Valid) + ESP (299)
  {1, SRC_BRK_PRESS, 0, nullptr},    // UDS 1209 原始值 + 1C3 原始值
  {1, SRC_BRK_20B_ACC, 0, nullptr},  // 20B 踏板 + 292 加速度 + 1C3 激活
  {1, SRC_OBD_PID_SUP, 0, nullptr},  // 9 个未确认 PID 支持状态前 5 个 (原 "UNIT ABS FLUID HBK: N/A" 占位行, 压力单位/ABS/油液位/手刹暂无数据源)
  {1, SRC_USB_NE, 0, nullptr},  // R-03 LCD 诊断补丁：USB 非空写调用/接受字节（原 "FALLBACK brk/lamp/esp N/A" 占位）
  // C OBD (§7.3)
  {2, SRC_OBD_LINK, 0, nullptr},     // linked / everLinked
  {2, SRC_OBD_PIDS, 0, nullptr},     // RPM + 车速
  {2, SRC_OBD_PIDS2, 0, nullptr},    // 水温 + 电压
  {2, SRC_OBD_DTC, 0, nullptr},      // DTC 码表/个数/读到与否/完整性/读取时刻
  {2, SRC_OBD_SUP_CLR, 0, nullptr},  // 支持 PID 数 + 清码状态 N/A + 清码后复读 N/A
  {2, SRC_SYS_BOOT, 0, nullptr},  // R-03 第二版诊断补丁：启动计数 + 复位原因（原 "FAIL SEG UDS RAW RX SW N/A" 占位）
  // D GPS (§7.4)
  {3, SRC_GPS_FIX, 0, nullptr},      // 定位 + 卫星数 (仅定位有效时显示卫星数)
  {3, SRC_GPS_LAT, 0, nullptr},      // 纬度 (丢星显 --)
  {3, SRC_GPS_LON, 0, nullptr},      // 经度 (丢星显 --)
  {3, SRC_GPS_SPD_ALT, 0, nullptr},  // 速度 + 海拔 (丢星显 --)
  {3, SRC_GPS_TIME, 0, nullptr},     // GPS 时间 + 距上次定位
  {3, SRC_GPS_TRK_NA, 0, nullptr},   // 轨迹点数/容量 + NMEA 计数/PMTK 应答 N/A
  // E TEMP (§7.5)
  {4, SRC_TMP_CABIN, 0, nullptr},    // 车内温度 + CRC 状态 (cabinValid 即 CRC 门)
  {4, SRC_TMP_COOL_INT, 0, nullptr},  // 水温 + 进气温度
  {4, SRC_TMP_OILS, 0, nullptr},     // VVT 机油温 + 2095 机油温 + CVT 油温
  {4, SRC_TMP_AMB, 0, nullptr},      // 环境温度
  {4, SRC_TMP_DS_ERR, 0, nullptr},   // DS18B20 故障原因码 (F3 TMP-3 已接入, 协调员合 patch)
  {4, SRC_OBD_PID_SUP, 1, nullptr},  // 9 个未确认 PID 支持状态后 4 个 (原 "DS FAIL/UPD/ROM/TIMING N/A" 占位行, DS 连续失败/ROM/时序暂无数据源)
  // F SYSTEM (§7.6)
  {5, SRC_SYS_FW_UP, 0, nullptr},       // 固件版本 + 运行时间
  {5, SRC_SYS_PAGE, 0, nullptr},        // 当前页 / 模式 / 自检 / 夜间 / 亮度
  {5, SRC_SYS_ODO, 0, nullptr},         // 累计里程 / 累计油耗
  {5, SRC_SYS_EPOCH_HEAP, 0, nullptr},  // NVS 上次 GPS 时间 + 空闲堆
  {5, SRC_SYS_TRIP_MEM, 0, nullptr},    // 本趟里程/时长 + PSRAM
  {5, SRC_USB_RX, 0, nullptr},  // R-03 LCD 诊断补丁：USB RX 字节 + 最近 TX/RX 时刻（原 "TASK ERR ENG FS PERF N/A" 占位）
};

// ---------------- MIL 后缀 (2026-12-11 诊断追加) ----------------
// Mode 01 PID 0x01 bit7 (P_MIL): 完整形 " MIL ON" / " MIL OFF" / " MIL --";
// 行宽 26 字, 基行 + 完整形超长时 (INC + 长 AGE) 退为紧凑形 " M1"/" M0"/" M?"
// (putLine 26 字硬截断是最后兜底, 此处先保证不断在 MIL 中间)。
// 只给 DTC 行追加, 不改任何报警/横幅行为; 状态色仍按 DTC 逻辑, 不随 MIL 变。
static void appendMilSuffix(char* buf, size_t n) {
  const char* full = nullptr;
  const char* compact = nullptr;
  if (obdPidValid(P_MIL)) {
    if (obdPidValue(P_MIL) > 0.5f) { full = " MIL ON"; compact = " M1"; }
    else { full = " MIL OFF"; compact = " M0"; }
  } else {
    full = " MIL --"; compact = " M?";
  }
  size_t len = strlen(buf);
  if (len + 1 >= n) return;
  if (len + strlen(full) <= 26) strncat(buf, full, n - len - 1);
  else strncat(buf, compact, n - len - 1);
}

// ---------------- 行解析 (现取 live 值, 无缓存) ----------------
static void resolveRow(const DiagRow& r, char* buf, size_t n, DiagStatus& st) {
  uint32_t now = millis();
  char a[16], b[16], c[16];
  switch (r.src) {
    case SRC_CAN_ID: {
      const CanSlot& s = kCanSlots[r.p0];
      bool live = canbusHeard(s.id);
      uint32_t t = g_bc.*(s.t);
      fmtAge(t, now, a, sizeof a);
      if (live) {
        st = DIAG_OK;
        if (r.p0 == 0) {
          // 454 行附带踏板解码值 (heard 门控, 非 heard 时不显示旧值)
          snprintf(buf, n, "%03X OK %s PED %s", (unsigned)s.id, a,
                   g_bc.brakePedal ? "ON" : "OFF");
        } else {
          snprintf(buf, n, "%03X OK %s", (unsigned)s.id, a);
        }
      } else if (t != 0) {
        st = DIAG_WARN;
        snprintf(buf, n, "%03X TIMEOUT %s", (unsigned)s.id, a);
      } else {
        st = DIAG_OFF;
        snprintf(buf, n, "%03X --", (unsigned)s.id);
      }
      return;
    }
    case SRC_CAN_BAUD: {
      int bidx = obdProbeBaudIdx();
      const char* baud = (bidx == 0) ? "500k" : (bidx == 1) ? "250k" : "--";
      if (g_mode == MODE_CAN_LISTEN) {
        // 监听模式才累计帧数 (正常模式 s_frameCount 不累计, 显示 N/A 见 na 组)
        fmtCount(canFrameCount(), a, sizeof a);
        uint32_t fps = canRateFps();
        if (fps > 999) snprintf(b, sizeof b, "999+");
        else snprintf(b, sizeof b, "%lu", (unsigned long)fps);
        snprintf(buf, n, "BAUD %s FRM %s %sfps", baud, a, b);
      } else {
        snprintf(buf, n, "BAUD %s FRM N/A", baud);
      }
      st = (bidx == 0 || bidx == 1) ? DIAG_OK : DIAG_WARN;
      return;
    }
    case SRC_CAN_41F: {
      // 2026-12-11 诊断追加: 0x41F 收听状态 + 挡位值 + 原始 2 字节。
      // 挡位与原始字节只在 live 时显示 (canbusTick 只清 heard/t*, 不清 gear
      // 值字段, 掉线后旧挡位值不可信, 故 TIMEOUT/-- 分支不显挡位与原始字节)。
      // 注意: 此处只读 g_bc.gear, 不接线 vbGearStr (0x41F 未标定, 须先验证)。
      bool live = canbusHeard(0x41F);
      uint32_t t = g_bc.t41F;
      fmtAge(t, now, a, sizeof a);
      if (live) {
        st = DIAG_OK;
        snprintf(buf, n, "41F OK %s %s %02X%02X", a, canbusGearStr(g_bc.gear),
                 g_bc.raw41F[0], g_bc.raw41F[1]);
      } else if (t != 0) {
        st = DIAG_WARN;
        snprintf(buf, n, "41F TIMEOUT %s", a);
      } else {
        st = DIAG_OFF;
        snprintf(buf, n, "41F --");
      }
      return;
    }
    case SRC_CAN_RAW: {
      // 2026-12-11 诊断追加 (P2-24a 实现): 0x454 最近原始帧 8 字节。
      // 454 帧率可达 10Hz+, 原始字节逐帧变会让行 500ms 一闪; 显示侧 1Hz 门控:
      // 字节变了且距上次显示刷新 >=1000ms 才更新显示快照, 其余时间显旧快照。
      // 从未听到显 "--"; 掉线 (t454==0) 立即回 "--" (不经门控, 状态变化不等 1 秒)。
      static uint8_t s_shown454[8] = {0};
      static uint32_t s_shown454Ms = 0;
      static bool s_shown454Init = false;
      if (g_bc.t454 == 0) {
        st = DIAG_OFF;
        snprintf(buf, n, "454 RAW --");
        s_shown454Init = false;
        return;
      }
      if (!s_shown454Init || (memcmp(g_bc.raw454, s_shown454, 8) != 0 &&
                               (uint32_t)(now - s_shown454Ms) >= 1000)) {
        memcpy(s_shown454, g_bc.raw454, 8);
        s_shown454Ms = now;
        s_shown454Init = true;
      }
      st = canbusHeard(0x454) ? DIAG_OK : DIAG_WARN;
      snprintf(buf, n, "454 RAW %02X%02X%02X%02X%02X%02X%02X%02X",
               s_shown454[0], s_shown454[1], s_shown454[2], s_shown454[3],
               s_shown454[4], s_shown454[5], s_shown454[6], s_shown454[7]);
      return;
    }
    case SRC_BRK_PAIR: {
      if (!canbusHeard(0x454)) {
        st = DIAG_OFF;
        snprintf(buf, n, "PEDAL -- LAMP --");
      } else {
        st = DIAG_OK;
        snprintf(buf, n, "PEDAL %s LAMP %s", g_bc.brakePedal ? "ON" : "OFF",
                 g_bc.brakeLight ? "ON" : "OFF");
      }
      return;
    }
    case SRC_BRK_SW_ESP: {
      int known = 0;
      const char* sw = "--";
      if (g_vd.brakeValid) { known++; sw = g_vd.brakeOn ? "ON" : "OFF"; }
      const char* esp = "--";
      if (canbusHeard(0x299)) { known++; esp = g_bc.espDisabled ? "OFF" : "ON"; }
      snprintf(buf, n, "SW UDS %s ESP %s", sw, esp);
      st = combineStatus(known, 2);
      return;
    }
    case SRC_BRK_PRESS: {
      int known = 0;
      if (g_vd.brakePressValid) { known++; snprintf(a, sizeof a, "%u", g_vd.brakePressRaw); }
      else snprintf(a, sizeof a, "--");
      if (canbusHeard(0x1C3)) { known++; snprintf(b, sizeof b, "%u", g_bc.brakePressBc); }
      else snprintf(b, sizeof b, "--");
      snprintf(buf, n, "PRESS UDS %s BC %s", a, b);
      st = combineStatus(known, 2);
      return;
    }
    case SRC_BRK_20B_ACC: {
      int known = 0;
      const char* p20 = "--";
      if (canbusHeard(0x20B)) { known++; p20 = g_bc.brakePedal20B ? "ON" : "OFF"; }
      if (canbusHeard(0x292)) {
        known++;
        float acc = g_bc.roughAccel;
        if (acc > 99.99f) acc = 99.99f;
        if (acc < -99.99f) acc = -99.99f;
        snprintf(a, sizeof a, "%+.2fg", (double)acc);
      } else snprintf(a, sizeof a, "--");
      const char* act = "--";
      if (canbusHeard(0x1C3)) { known++; act = g_bc.brakeActive ? "1" : "0"; }
      snprintf(buf, n, "20B %s ACC %s ACT %s", p20, a, act);
      st = combineStatus(known, 3);
      return;
    }
    case SRC_OBD_LINK: {
      snprintf(buf, n, "LINK %s EVER %s", g_vd.linked ? "ONLINE" : "OFFLINE",
               g_vd.everLinked ? "YES" : "NO");
      st = g_vd.linked ? DIAG_OK : (g_vd.everLinked ? DIAG_WARN : DIAG_OFF);
      return;
    }
    case SRC_OBD_PIDS: {
      int known = 0;
      if (obdPidValid(P_RPM)) { known++; fmtInt0(obdPidValue(P_RPM), a, sizeof a); }
      else snprintf(a, sizeof a, "--");
      if (obdPidValid(P_SPEED)) { known++; fmtInt0(obdPidValue(P_SPEED), b, sizeof b); }
      else snprintf(b, sizeof b, "--");
      // F-2: 保持值数字后加 * 并变琥珀 (失败 1-2 次期间仍显旧值); -- 不是保持值, 不加 *。
      bool heldRpm = obdPidHeld(P_RPM), heldSpd = obdPidHeld(P_SPEED);
      snprintf(buf, n, "RPM %s%s SPD %s%s", a, heldRpm ? "*" : "", b, heldSpd ? "*" : "");
      st = combineStatus(known, 2);
      if (st == DIAG_OK && (heldRpm || heldSpd)) st = DIAG_WARN;
      return;
    }
    case SRC_OBD_PIDS2: {
      int known = 0;
      if (obdPidValid(P_COOLANT)) { known++; fmtInt0(obdPidValue(P_COOLANT), a, sizeof a); }
      else snprintf(a, sizeof a, "--");
      if (obdPidValid(P_VOLT)) {
        known++;
        float v = obdPidValue(P_VOLT);
        if (v > 999.9f) v = 999.9f;
        if (v < -99.9f) v = -99.9f;
        snprintf(b, sizeof b, "%.1f", (double)v);
      } else snprintf(b, sizeof b, "--");
      // F-2: 保持值数字后加 * (* 紧跟数值、在 C 之前) 并变琥珀。
      bool heldCool = obdPidHeld(P_COOLANT), heldVolt = obdPidHeld(P_VOLT);
      snprintf(buf, n, "COOL %s%sC VOLT %s%s", a, heldCool ? "*" : "", b, heldVolt ? "*" : "");
      st = combineStatus(known, 2);
      if (st == DIAG_OK && (heldCool || heldVolt)) st = DIAG_WARN;
      return;
    }
    case SRC_OBD_DTC: {
      if (!g_vd.dtcReadOk) {
        st = DIAG_WARN;
        // U-26(c): 否定响应轮显 NEG xx (只记录、不升级状态机); 超时仍显 READ FAIL。
        if (g_vd.dtcNegNrc != 0) snprintf(buf, n, "DTC -- NEG %02X", g_vd.dtcNegNrc);
        else snprintf(buf, n, "DTC -- READ FAIL");
        appendMilSuffix(buf, n);  // 2026-12-11 诊断追加: MIL 只追加文本
        return;
      }
      fmtAge(g_vd.dtcReadMs, now, a, sizeof a);
      if (g_vd.dtcCount == 0) {
        st = DIAG_OK;
        snprintf(buf, n, "DTC 0 NONE OK %s", a);
      } else {
        const char* code = (g_vd.dtcCodes[0][0] != 0) ? g_vd.dtcCodes[0] : "????";
        if (g_vd.dtcIncomplete) {
          st = DIAG_WARN;
          snprintf(buf, n, "DTC %u %s INC %s", g_vd.dtcCount, code, a);
        } else {
          st = DIAG_OK;
          snprintf(buf, n, "DTC %u %s OK %s", g_vd.dtcCount, code, a);
        }
      }
      appendMilSuffix(buf, n);  // 2026-12-11 诊断追加: MIL 只追加文本
      return;
    }
    case SRC_OBD_SUP_CLR: {
      if (!obdSupportKnown()) {
        // F-1: 探测未完成时不支持数未知, 不得用乐观默认 22/22 冒充已确认。
        snprintf(buf, n, "SUP --/-- CLR N/A RE N/A");
        st = DIAG_OFF;
        return;
      }
      int sup = 0;
      for (int i = 0; i < PID_N; i++)
        if (obdIsSupported(kDiagPidBytes[i])) sup++;
      // 清码状态 / 清码后复读状态: 无上次清码记录字段, 一律 N/A (不得编造)。
      snprintf(buf, n, "SUP %d/%d CLR N/A RE N/A", sup, PID_N);
      st = (sup > 0) ? DIAG_OK : DIAG_OFF;
      return;
    }
    case SRC_OBD_PID_SUP: {
      // 2026-12-11 页数据: 9 个未确认 PID 支持状态 (p0=0 前 5 个, p0=1 后 4 个)。
      // 格式 "PID 0EY 49Y 06Y 07Y 14Y" (23 字) / "PID 15Y 4DY 34Y 5EY" (19 字),
      // 每项 = PID 十六进制 + Y(支持)/N(不支持); 顺序固定 (kPid9)。
      // obdIsSupported() 在探测完成前恒 true (乐观默认), 须先以 obdSupportKnown()
      // 门控, 未完成时全显 "?" (状态 OFF), 绝不猜 Y/N。行宽 26 字上限内。
      int base = (r.p0 == 1) ? 5 : 0;
      int cnt = (r.p0 == 1) ? 4 : 5;
      bool known = obdSupportKnown();
      int sup = 0;
      char tmp[32];
      int len = snprintf(tmp, sizeof tmp, "PID ");
      for (int i = 0; i < cnt; i++) {
        uint8_t pid = kPid9[base + i];
        char mark = known ? (obdIsSupported(pid) ? 'Y' : 'N') : '?';
        if (known && mark == 'Y') sup++;
        len += snprintf(tmp + len, sizeof tmp - (size_t)len, "%02X%c%s", pid, mark,
                        (i + 1 < cnt) ? " " : "");
      }
      snprintf(buf, n, "%s", tmp);
      st = known ? combineStatus(sup, cnt) : DIAG_OFF;
      return;
    }
    case SRC_GPS_FIX: {
      // GPS-1: 丢星后卫星数残留, 故仅定位有效时显示卫星数。
      // GPS-FIX 2026-12-08: 无定位但数据在流时显 "用星数/可见数" (如 0/3),
      // 证明模块在工作; 无数据才显 --。
      if (g_vd.gpsFix) {
        st = DIAG_OK;
        snprintf(buf, n, "FIX YES SATS %u", g_vd.gpsSats);
      } else if ((uint32_t)(millis() - g_vd.gpsLastMs) <= 5000) {
        st = DIAG_WARN;
        snprintf(buf, n, "FIX NO SATS %u/%u", g_vd.gpsSats, g_vd.gpsSatsInView);
      } else {
        st = DIAG_WARN;
        snprintf(buf, n, "FIX NO SATS --");
      }
      return;
    }
    case SRC_GPS_LAT: {
      if (g_vd.gpsFix) { st = DIAG_OK; snprintf(buf, n, "LAT %.6f", g_vd.gpsLat); }
      else { st = DIAG_WARN; snprintf(buf, n, "LAT --"); }
      return;
    }
    case SRC_GPS_LON: {
      if (g_vd.gpsFix) { st = DIAG_OK; snprintf(buf, n, "LON %.6f", g_vd.gpsLon); }
      else { st = DIAG_WARN; snprintf(buf, n, "LON --"); }
      return;
    }
    case SRC_GPS_SPD_ALT: {
      if (g_vd.gpsFix) {
        st = DIAG_OK;
        float sp = g_vd.gpsSpeed;
        if (sp > 999.9f) sp = 999.9f;
        if (sp < 0) sp = 0;
        float al = g_vd.gpsAlt;
        if (al > 9999.9f) al = 9999.9f;
        if (al < -9999.9f) al = -9999.9f;
        snprintf(buf, n, "SPD %.1f ALT %.1f", (double)sp, (double)al);
      } else {
        st = DIAG_WARN;
        snprintf(buf, n, "SPD -- ALT --");
      }
      return;
    }
    case SRC_GPS_TIME: {
      // 时间仅定位有效时可信 (丢星后 gpsHour 等残留); AGE 始终是距上次定位。
      fmtAge(gpsLastFixMs(), now, a, sizeof a);
      if (g_vd.gpsFix && g_vd.gpsTimeValid) {
        st = DIAG_OK;
        snprintf(buf, n, "TIME %02u:%02u:%02u AGE %s", g_vd.gpsHour, g_vd.gpsMin,
                 g_vd.gpsSec, a);
      } else {
        st = DIAG_WARN;
        snprintf(buf, n, "TIME -- AGE %s", a);
      }
      return;
    }
    case SRC_GPS_TRK_NA: {
      // GPS-FIX 2026-12-08: NMEA 计数改走真实采集 (gpsStats): ok=校验通过句数,
      // bad=行完整但校验失败句数 (fmtCount 缩写防行宽溢出)。旧文案
      // "NMEA PMTK N/A" 是无采集占位。(PMTK 1Hz 应答仍无采集, 保持不写。)
      GpsStats stt = gpsStats();
      char okS[16], badS[16];
      fmtCount(g_trackN, a, sizeof a);
      fmtCount(g_trackCap, b, sizeof b);
      fmtCount(stt.rxOk, okS, sizeof okS);
      fmtCount(stt.rxBad, badS, sizeof badS);
      // %.5s: fmtCount 输出上限 5 字 ("4294M"), 精度限流只为让 -Werror=format-truncation
      // 能证输出 ≤64B, 不截断任何真实值 (旧写法 4×%s 各算 15 字, 合计 73B 误报)。
      snprintf(buf, n, "TRK %.5s/%.5s NMEA %.5s/%.5s", a, b, okS, badS);
      st = DIAG_OK;
      return;
    }
    case SRC_TMP_CABIN: {
      // CRC 状态: cabinValid 只在 CRC 通过且量程内的读数后才置真
      // (sensors.cpp:402-418), 故 cabinValid 即"最近一次接受的读数 CRC 通过";
      // 无有效读数时 CRC 未知, 显示 -- (具体原因码见 E5 行)。
      // F-3: 连续失败 1-2 次期间仍显旧温度, 数字后加 * 并变琥珀 (与 F-2 同标记)。
      if (g_vd.cabinValid) {
        bool held = (dsFailCount() > 0);
        st = held ? DIAG_WARN : DIAG_OK;
        snprintf(buf, n, "CABIN %.1f%sC OK CRC OK", (double)g_vd.cabinTemp, held ? "*" : "");
      } else {
        st = DIAG_OFF;
        snprintf(buf, n, "CABIN -- CRC --");
      }
      return;
    }
    case SRC_TMP_DS_ERR: {
      // V-A.3 协调员合 patch (F3 TMP-3 接入): DS18B20 最近一次失败原因码。
      // dsLastError() 成功读数后回 NONE; 计数为自上电累计 (不清零)。
      // 最长行 "DS CAUSE RD_NO_DEV x9999" = 24 字, 在 26 字上限内。
      DsError e = dsLastError();
      static const char* kDsErrName[DS_ERR_N] = {
        "NONE", "NO_DEV", "RD_NO_DEV", "CRC", "ALL_ZERO", "PWR_ON", "OUT_RNG",
      };
      const char* name = (e < DS_ERR_N) ? kDsErrName[e] : "?";
      if (e == DS_ERR_NONE) {
        st = DIAG_OK;
        snprintf(buf, n, "DS CAUSE NONE");
      } else {
        st = DIAG_WARN;
        char cnt[8];
        fmtCount(dsErrorCount(e), cnt, sizeof cnt);
        snprintf(buf, n, "DS CAUSE %s x%s", name, cnt);
      }
      return;
    }
    case SRC_TMP_COOL_INT: {
      int known = 0;
      if (obdPidValid(P_COOLANT)) { known++; fmtInt0(obdPidValue(P_COOLANT), a, sizeof a); }
      else snprintf(a, sizeof a, "--");
      if (obdPidValid(P_INTAKE_T)) { known++; fmtInt0(obdPidValue(P_INTAKE_T), b, sizeof b); }
      else snprintf(b, sizeof b, "--");
      // F-2: 保持值数字后加 * 并变琥珀。
      bool heldCool2 = obdPidHeld(P_COOLANT), heldInt = obdPidHeld(P_INTAKE_T);
      snprintf(buf, n, "COOL %s%s INT %s%s", a, heldCool2 ? "*" : "", b, heldInt ? "*" : "");
      st = combineStatus(known, 2);
      if (st == DIAG_OK && (heldCool2 || heldInt)) st = DIAG_WARN;
      return;
    }
    case SRC_TMP_OILS: {
      int known = 0;
      if (g_vd.vvtOilValid) { known++; fmtInt0(g_vd.vvtOilTemp, a, sizeof a); }
      else snprintf(a, sizeof a, "--");
      if (g_vd.oilTemp2095Valid) { known++; fmtInt0(g_vd.oilTemp2095, b, sizeof b); }
      else snprintf(b, sizeof b, "--");
      if (g_vd.cvtTempValid) { known++; fmtInt0(g_vd.cvtTemp, c, sizeof c); }
      else snprintf(c, sizeof c, "--");
      snprintf(buf, n, "VVT %s 2095 %s CVT %s", a, b, c);
      st = combineStatus(known, 3);
      return;
    }
    case SRC_TMP_AMB: {
      if (obdPidValid(P_AMB_TEMP)) {
        // F-2: 保持值数字后加 * (* 在数值与 C 之间) 并变琥珀。
        bool heldAmb = obdPidHeld(P_AMB_TEMP);
        st = heldAmb ? DIAG_WARN : DIAG_OK;
        snprintf(buf, n, "AMB %.1f%sC", (double)obdPidValue(P_AMB_TEMP), heldAmb ? "*" : "");
      } else {
        st = DIAG_OFF;
        snprintf(buf, n, "AMB --");
      }
      return;
    }
    case SRC_SYS_FW_UP: {
      fmtUptime(now, a, sizeof a);
      snprintf(buf, n, "FW %s UP %s", diagFwVersion(), a);
      st = DIAG_OK;
      return;
    }
    case SRC_SYS_PAGE: {
      snprintf(buf, n, "PG %u %s ST%u NGT%u BR%u", (unsigned)(g_page + 1),
               g_mode == MODE_CAN_LISTEN ? "LISTEN" : "NORM",
               g_selfTest ? 1 : 0, g_night ? 1 : 0, g_brightness);
      st = DIAG_OK;
      return;
    }
    case SRC_SYS_ODO: {
      fmtKm(g_persist.odoKm, a, sizeof a);
      if (g_persist.totalFuelL < 10000.0f)
        snprintf(b, sizeof b, "%.1fL", (double)g_persist.totalFuelL);
      else snprintf(b, sizeof b, "%.0fk", (double)(g_persist.totalFuelL / 1000.0f));
      snprintf(buf, n, "ODO %s FUEL %s", a, b);
      st = DIAG_OK;
      return;
    }
    case SRC_SYS_EPOCH_HEAP: {
      // F-4 (方案 A, 待 GPT 与方案 B 二选一裁定): EPOCH 是 NVS 上次保存的 GPS 时间
      // (熄火边沿写, 见 main.cpp:342-348), 不是当前时间, 标签改为 LAST EPOCH。
      // 行宽已满 26 字, 堆值去标签裸显 (尾部 "120K" 即空闲堆 KB); 当前 GPS 时间见 D5 行。
      fmtMemKB(diagMemHeapFree(), b, sizeof b);
      if (g_persist.lastGpsEpoch != 0)
        snprintf(buf, n, "LAST EPOCH %lu %s", (unsigned long)g_persist.lastGpsEpoch, b);
      else snprintf(buf, n, "LAST EPOCH -- %s", b);
      st = DIAG_OK;
      return;
    }
    case SRC_SYS_TRIP_MEM: {
      fmtKm(g_vd.tripKm, a, sizeof a);
      uint32_t mins = g_vd.tripSec / 60;
      if (mins < 10000) snprintf(b, sizeof b, "%lum", (unsigned long)mins);
      else if (mins / 60 < 10000) snprintf(b, sizeof b, "%luh", (unsigned long)(mins / 60));
      else snprintf(b, sizeof b, "9999h");
      fmtMemMB(diagMemPsramFree(), c, sizeof c);
      snprintf(buf, n, "TRIP %skm %s PSRAM %s", a, b, c);
      st = DIAG_OK;
      return;
    }
    case SRC_SYS_BOOT: {
      // R-03 第二版诊断补丁：启动计数 + 最近一次复位原因短名（只读快照，
      // 启动时记 esp_reset_reason() + RTC 内存计数，见 arduino_compat.cc）。
      // 行宽：最长 "BOOT 99999 RST BROWNOUT" = 23 字，≤26 字上限；计数再大
      // 也只到 putLine 硬截断，不越屏。状态：干净上电 OK，其余复位原因 WARN
      // （R-03 诊断期间任何非上电复位都值得看一眼；USB=USB 外设复位芯片，
      // EXT=外部 EN 引脚——DTR/RTS 复位分支的关键判据）。
      snprintf(buf, n, "BOOT %lu RST %s", (unsigned long)bootDiagCount(),
               bootDiagResetReasonName());
      st = bootDiagResetReasonAbnormal() ? DIAG_WARN : DIAG_OK;
      return;
    }
    case SRC_USB_TX: {
      // R-03 LCD 诊断补丁：TX 调用/接受/门控丢弃（只读快照，不写 USB）。
      // 状态：5 秒内有真实写 → OK；写过但已停 → WARN；从未写 → OFF。
      UsbDiagStats s;
      usbDiagSnapshot(&s);
      fmtCount(s.app_tx_calls, a, sizeof a);
      fmtCount(s.app_tx_accepted_bytes, b, sizeof b);
      fmtCount(s.app_tx_dropped_calls, c, sizeof c);
      snprintf(buf, n, "USB TX C%s A%s D%s", a, b, c);
      if (s.app_tx_last_ms == 0) st = DIAG_OFF;
      else if ((uint32_t)(now - s.app_tx_last_ms) <= 5000) st = DIAG_OK;
      else st = DIAG_WARN;
      return;
    }
    case SRC_USB_NE: {
      // R-03 LCD 诊断补丁：非空写调用/接受字节 + CANWRITE 采样（只读快照）。
      // W = esp_usb_console_write_available()（即 cdc_acm_irq_tx_ready，
      // TX 中断挂起标志，不是端点健康证明；审计结论：停滞态下它返回什么是
      // GPT 实验要的唯一观测）。只读采样，不参与写逻辑。
      UsbDiagStats s;
      usbDiagSnapshot(&s);
      fmtCount(s.app_tx_nonempty_calls, a, sizeof a);
      fmtCount(s.app_tx_nonempty_bytes, b, sizeof b);
      snprintf(buf, n, "USB NE C%s B%s W%u", a, b, Serial.canWriteNow() ? 1 : 0);
      st = (s.app_tx_nonempty_calls > 0) ? DIAG_OK : DIAG_OFF;
      return;
    }
    case SRC_USB_RX: {
      // R-03 LCD 诊断补丁：RX 字节 + 最近 TX/RX 时刻（只读快照）。
      // T=距上次应用层真实写，R=距上次收到主机字节；t==0 时 fmtAge 显 "--"。
      UsbDiagStats s;
      usbDiagSnapshot(&s);
      fmtCount(s.rx_bytes, a, sizeof a);
      fmtAge(s.app_tx_last_ms, now, b, sizeof b);
      fmtAge(s.rx_last_byte_ms, now, c, sizeof c);
      snprintf(buf, n, "USB RX B%s T%s R%s", a, b, c);
      if (s.rx_last_byte_ms == 0) st = DIAG_OFF;
      else if ((uint32_t)(now - s.rx_last_byte_ms) <= 5000) st = DIAG_OK;
      else st = DIAG_WARN;
      return;
    }
    case SRC_NA:
    default: {
      // 纯 N/A 行: fixed 原文照显, 不拼接任何 live 值。
      snprintf(buf, n, "%s", r.fixed ? r.fixed : "N/A");
      st = DIAG_NA;
      return;
    }
  }
}

// ---------------- 绘制 ----------------
// 版式: 标题 (font 2, y=1) + 6 区 (2 列 x 3 行, 每区 160x72):
//   区头 fillRect 高 11px + 6 行 (font 1, 行距 9px, 首行 y=区顶+13)。
// 行宽上限 26 字 (160-2*2 边距 -> 156px / 6px), putLine 硬截断兜底。
// V-B N-1 渲染缓存 (方案 A): 存已显示文本 (截断后 26 字 + NUL) 与状态色;
// 脏行擦除矩形 (x0+2, y, 156, 9, C_BG) 宽盖整行文本区 (新文本比旧短时无残留),
// 高 9px 等行距、恰与下一行相接不重叠。
static const char* kSecTitles[6] = {"A CAN", "B BRAKE", "C OBD",
                                    "D GPS", "E TEMP", "F SYSTEM"};
static const uint8_t kSecY[3] = {20, 94, 168};  // 3 行区顶 (区高 72, 行距 74)
static const uint8_t kDiagRowN = 37;             // kDiagRows[] 行总数 (A 区 7 行、其余每区 6 行)

static char s_lastLines[kDiagRowN][27];   // 已显示行文本 (26 字 + NUL)
static uint8_t s_lastStatus[kDiagRowN];   // 已显示行状态 (DiagStatus; 0xFF=脏)
static bool s_diagFirstDraw = true;       // true=下次走全量路径并填缓存

void diagInvalidate() { s_diagFirstDraw = true; }

// 只标脏 [first, first+count) 行 (药丸过期用: F 区第 5、6 行 = 行号 35、36)。
// 越界下标静默忽略; 不碰其他行缓存, 不触发全量。
void diagInvalidateRows(int first, int count) {
  for (int i = first; i < first + count; i++)
    if (i >= 0 && i < kDiagRowN) s_lastStatus[i] = 0xFF;
}

// 药丸过期缝隙恢复 (报告 29): 行擦除覆盖不到的药丸残留。
//   行擦矩形 (tick 路径 fillRect(x0+2, y, 156, 9, C_BG), E/F 区仍为 9):
//     E 列 x=2..157、F 列 x=162..317, y 止于末行带底沿 (y=226+9=235, 不含)。
//   (A 区行擦高 8, 与此缝无关, 缝在 E/F 列。)
//   药丸矩形 (参数, drawPagePill 记录; 诊断页恒为 "12/12", x=131, w=57,
//   y=221, h=16) 内未被行擦覆盖的部分:
//     列间缝 x=158..161 (药丸全高, 含 "/" 底部字形)、
//     底边 (y=235..236, 药丸全宽, 含药丸底框)。
//   缝隙内无行文本, 只有 C_BG 底与 E/F 区边线 (x=159/160), 直接恢复,
//   不走行缓存。不改行擦几何、不扩整页刷新。
void diagRestorePillSeam(int pillX, int pillY, int pillW, int pillH) {
  TFT_eSPI& tft = uiTft();
  const int kSeamX0 = 158;      // E 列行擦右沿 (2+156, 不含)
  const int kSeamX1 = 162;      // F 列行擦左沿 (160+2)
  const int kRowEraseBot = 235;  // 末行擦除带底沿 (226+9, 不含)
  const int kEdgeL = 159;        // E 区右边线 (drawRect(0,168,160,72) 右沿)
  const int kEdgeR = 160;        // F 区左边线 (drawRect(160,168,160,72) 左沿)
  int pillX1 = pillX + pillW;
  int pillY1 = pillY + pillH;
  if (pillY1 > kRowEraseBot) {
    // 底边: 末行带底沿之下、药丸底沿之上的部分, 缝隙列除外 (下行处理)
    if (kSeamX0 > pillX)
      tft.fillRect(pillX, kRowEraseBot, kSeamX0 - pillX, pillY1 - kRowEraseBot, C_BG);
    if (pillX1 > kSeamX1)
      tft.fillRect(kSeamX1, kRowEraseBot, pillX1 - kSeamX1, pillY1 - kRowEraseBot, C_BG);
  }
  // 列间缝: 药丸全高恢复底色, 再画 E/F 区边线
  tft.fillRect(kSeamX0, pillY, kSeamX1 - kSeamX0, pillH, C_BG);
  tft.fillRect(kEdgeL, pillY, 1, pillH, C_EDGE);
  tft.fillRect(kEdgeR, pillY, 1, pillH, C_EDGE);
}

static void putLine(TFT_eSPI& tft, int x, int y, const char* s, uint16_t color) {
  char tmp[27];  // 26 字 + NUL
  size_t len = strlen(s);
  if (len > 26) len = 26;
  memcpy(tmp, s, len);
  tmp[len] = 0;
  tft.setTextFont(1);
  tft.setTextColor(color, color);  // 透明底: 单参不改粘滞的 textbgcolor_, 药丸白底会污染诊断页
  tft.drawString(tmp, x, y);
}

// 行距: A 区 7 行用 8px (font 1 字高 8px, 末行 13+6*8=61, 61+8=69 < 72,
// 不碰下一区区头); 其余区 6 行仍用 9px (末行 226+9=235, 药丸缝几何不动)。
static int diagRowPitch(uint8_t sec) { return (sec == 0) ? 8 : 9; }

void diagDraw() {
  TFT_eSPI& tft = uiTft();
  tft.setTextFont(1);
  if (s_diagFirstDraw) {
    // 首次绘制: 现有全量路径原样执行, 同时把每行文本与状态写入缓存。
    tft.fillScreen(C_BG);
    // 标题 (只 ASCII, 不用 CJK 字库; 固件版本在 F1 行, 不在标题栏重复)
    tft.setTextFont(2);
    tft.setTextColor(C_TEXT, C_TEXT);  // 透明底
    tft.drawString("SYSTEM DIAGNOSTICS", 4, 1);
    // Author attribution, title bar right side (empty area, covers no data).
    // CJK 9px bitmap font (glyph for the signature was added to FONT_CJK_9).
    drawCjkSpr(316 - cjkStrWidth(gaugeAuthorVisibleMark(), FONT_CJK_9), 5,
               gaugeAuthorVisibleMark(), FONT_CJK_9, C_DIM);
    // 六区: 按表顺序绘制, 每区头只画一次
    uint8_t drawnSec = 255;
    uint8_t lineIdx[6] = {0, 0, 0, 0, 0, 0};
    for (size_t i = 0; i < sizeof(kDiagRows) / sizeof(kDiagRows[0]); i++) {
      const DiagRow& r = kDiagRows[i];
      uint8_t sec = r.sec;
      uint8_t col = sec & 1;        // 0=左列, 1=右列
      uint8_t row = sec >> 1;       // 0/1/2 行
      int x0 = col * 160;
      int y0 = kSecY[row];
      if (drawnSec != sec) {
        drawnSec = sec;
        tft.fillRect(x0, y0, 160, 11, C_PANEL);
        tft.drawRect(x0, y0, 160, 72, C_EDGE);
        tft.setTextFont(1);
        tft.setTextColor(C_GOLD, C_GOLD);  // 透明底
        tft.drawString(kSecTitles[sec], x0 + 2, y0 + 2);
      }
      char line[64];  // 行缓冲 64B: 各分量 snprintf 皆有界, putLine 再硬截断 26 字
      DiagStatus st = DIAG_NA;
      resolveRow(r, line, sizeof line, st);
      int y = y0 + 13 + lineIdx[sec] * diagRowPitch(sec);
      lineIdx[sec]++;
      putLine(tft, x0 + 2, y, line, statusColor(st));
      // 填缓存: 存 putLine 实际显示的截断文本 (26 字), 比较口径与显示一致。
      size_t len = strlen(line);
      if (len > 26) len = 26;
      memcpy(s_lastLines[i], line, len);
      s_lastLines[i][len] = 0;
      s_lastStatus[i] = (uint8_t)st;
    }
    s_diagFirstDraw = false;
    return;
  }
  // 例行 tick (500ms): 37 行逐行 resolveRow() 现取 live 值; 文本与状态均
  // 与缓存一致 -> 跳过 (零绘制调用); 任一不同 -> 只擦该行再画新文本。
  // 标题与区头不在 tick 路径内 (静态不变, 不重画)。
  uint8_t lineIdx[6] = {0, 0, 0, 0, 0, 0};
  for (size_t i = 0; i < sizeof(kDiagRows) / sizeof(kDiagRows[0]); i++) {
    const DiagRow& r = kDiagRows[i];
    uint8_t sec = r.sec;
    uint8_t col = sec & 1;
    uint8_t row = sec >> 1;
    int x0 = col * 160;
    int y0 = kSecY[row];
    int y = y0 + 13 + lineIdx[sec] * diagRowPitch(sec);
    lineIdx[sec]++;
    char line[64];
    DiagStatus st = DIAG_NA;
    resolveRow(r, line, sizeof line, st);
    // 比较口径与显示一致: 截断到 26 字再比 (超长行尾变化不触发无意义重画)。
    char shown[27];
    size_t len = strlen(line);
    if (len > 26) len = 26;
    memcpy(shown, line, len);
    shown[len] = 0;
    if (s_lastStatus[i] == (uint8_t)st && strcmp(shown, s_lastLines[i]) == 0)
      continue;
    tft.fillRect(x0 + 2, y, 156, diagRowPitch(sec), C_BG);
    putLine(tft, x0 + 2, y, line, statusColor(st));
    memcpy(s_lastLines[i], shown, len + 1);
    s_lastStatus[i] = (uint8_t)st;
  }
}

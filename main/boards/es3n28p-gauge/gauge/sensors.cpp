// Copyright (c) 2026 抖音搜索啊赛 (Douyin search Asai) / rossi9380 - Qashqai OBD Gauge (see NOTICE / LICENSE)
// ============================================================
// GPS (ATGM336H, UART0, 9600 NMEA) + DS18B20 (IO2)
// 2026-12-02 全面审查 P0-1 修正：厂商规格书 GPIO43=TX0、GPIO44=RX0（ESP32-S3 默认 U0TXD=43/U0RXD=44），
// LCDWiki 网页引脚表写反了（RXD0(IO43)/TXD0(IO44) 是笔误）。旧代码 RX=43/TX=44 接反，GPS 全死。
// ============================================================
#include "sensors.h"
#include <driver/gpio.h>
#include <math.h>
#include "config.h"  // 引脚唯一出处 (板级 config.h)

// 本地名保留 (调用点/主机测试认这组名字), 数值只认 config.h。
#define GPS_RX_PIN GPS_UART_RX_PIN  // GPIO44 = RX0（MCU 收，GPS TX 接这里）
#define GPS_TX_PIN GPS_UART_TX_PIN  // GPIO43 = TX0（MCU 发，GPS RX 接这里）
#define DS_PIN DS18B20_PIN          // GPIO2

TrackPt* g_track = nullptr;
uint16_t g_trackN = 0;
uint16_t g_trackCap = 0;

// ---------------- GPS ----------------
static char s_nmea[128];
static uint8_t s_nmeaLen = 0;
static bool s_nmeaDrop = false;  // P2-28: 行缓冲满截断后, 丢弃本句剩余字符直到下一个 \n
static double s_lastLat = 0, s_lastLon = 0;
static bool s_haveLastFix = false;
static uint32_t s_lastTrackMs = 0;
// P1-42 跨文件接口: 最后一次有效定位更新时间 (RMC-A 或 GGA 定位质量>0 时刷新)。
// 与 g_vd.gpsLastMs 不同: gpsLastMs 是"最近收到有效句" (超时丢星判定用),
// s_lastGpsFixMs 专指"最后一次有效定位更新" (main.cpp 里程积分用)。
static uint32_t s_lastGpsFixMs = 0;
// A1 (P1-35): 监听进出 GPS 锚点保存/重建。
// 进入监听时保存原锚点 (s_savedLat/Lon/s_savedHaveFix), 不清除 gpsFix /
// gpsTimeValid / gpsLastMs / s_lastGpsFixMs (定位有效性与 5 秒丢星语义不变,
// 顶栏 GPS 时间、夜间亮度、问候行不受影响); 退出监听时 live 锚点失效,
// 首笔有效定位只建新基准 (不补算监听期位移), 第二笔起恢复正常累计。
// 保存的锚点副本予以保留 (不销毁); 重建基准始终用退出后首笔 live 定位,
// 而不用保存的旧锚点, 故监听期位移永不计入 tripKm。
static double s_savedLat = 0, s_savedLon = 0;
static bool s_savedHaveFix = false;
static bool s_wasListenGps = false;  // gpsTask 上一轮是否在监听模式
// fix29 A组: 跳点门控状态。s_prev* = 上一笔被接受的定位 (单步合理性
// 基准, 每笔合理定位都更新, 与只在 >5m 时更新的里程锚点 s_last* 分开);
// s_cand* = 被拒定位组成的候选轨迹 (末点/起始时刻), 持续合理满
// GPS_JUMP_REANCHOR_MS 后只重建锚点、不补计跳跃距离。
static double s_prevLat = 0, s_prevLon = 0;
static uint32_t s_prevMs = 0;
static double s_candLat = 0, s_candLon = 0;
static uint32_t s_candMs = 0;       // 候选轨迹末点时刻
static uint32_t s_candSinceMs = 0;  // 候选轨迹起始时刻
static bool s_candActive = false;
static void gpsClearJumpCand() { s_candActive = false; }
// fix30 尖峰扣住点 (见 sensors.h GPS_SPIKE_*): 只扣一笔, 下一笔裁决。
static double s_pendLat = 0, s_pendLon = 0;
static uint32_t s_pendMs = 0;
static bool s_pendActive = false;
static void gpsClearPend() { s_pendActive = false; }

// GPS-FIX 2026-12-08: NMEA 接收统计 (GPSSTAT 命令 / 诊断页 D6 行用)。
// 区分"模块没接/没数据" (rxOk==0) 与"有数据但没定位" (rxOk 在涨、fix=false)。
static uint32_t s_nmeaOk = 0, s_nmeaBad = 0, s_nmeaBytes = 0;
GpsStats gpsStats(void) { return GpsStats{s_nmeaOk, s_nmeaBad, s_nmeaBytes}; }

// fix17: GPSRAW 限时转发截止时刻 (millis, 0=关)。串口命令在仪表任务置位,
// gpsTask 同任务读, 无跨任务竞争。
static uint32_t s_gpsRawUntilMs = 0;
void gpsRawForward(uint32_t seconds) {
  if (seconds == 0) { s_gpsRawUntilMs = 0; return; }
  if (seconds > 120) seconds = 120;
  s_gpsRawUntilMs = millis() + seconds * 1000;
}
bool gpsRawForwardActive(void) {
  return s_gpsRawUntilMs != 0 && (int32_t)(millis() - s_gpsRawUntilMs) < 0;
}

uint32_t gpsLastFixMs(void) { return s_lastGpsFixMs; }

// P1-01 追加 (休眠亏电): CASIC PCAS 命令句发送 (校验和为 $ 与 *
// 之间全部字符异或)。只发待机/唤醒两句, 不改选句/星座/波特率
// 等配置, 不写 Flash ($PCAS00 不发), 断电即回出厂默认输出。
static void gpsSendPcas(const char* body) {
  uint8_t cs = 0;
  for (const char* p = body; *p; p++) cs ^= (uint8_t)*p;
  char buf[40]; snprintf(buf, sizeof buf, "$%s*%02X\r\n", body, cs); Serial0.print(buf);
}

// 睡前待机: $PCAS12,65535*1E。CASIC 协议规范 CAS12 为接收机
// 待机控制 (参数为待机秒数, 最大 65535, 到期自动开机); 同系列
// ATGM336H-6N 有实测待机/任意命令唤醒记录。本机模块 (6N-31)
// 待机是否生效、待机电流均未实测, 不宣称已达手册 <10uA。
// 65535 秒约 18.2 小时: 正常休眠每 30 分钟定时唤醒再睡时会
// 重发续期; 若板子长期断电/禁用休眠, 到期模块自行恢复输出,
// 不会永久睡死。待机跨 ESP deep sleep 保持 (GPS 3.3V 常供,
// ESP 睡眠不断该电源), 故每次正常开机必须发唤醒句 (gpsWake),
// 静默核查期间则保持待机不唤醒。
void gpsStandby() {
  gpsSendPcas("PCAS12,65535");
  delay(50);  // 9600 下整句约 17ms, 留余量确保发完再睡
}

// 唤醒: $PCAS06,0*1B (查询软硬件信息, 无副作用)。待机中的
// 模块收到任意命令即唤醒; 未待机时只是多一条查询应答, 解析器
// 对未知句直接忽略, 不影响 NMEA 输出配置。不用 $PCAS10,0 热
// 启动唤醒: 那会重启接收机, 模块本在跟踪时白丢一轮。
void gpsWake() { gpsSendPcas("PCAS06,0"); }

void gpsBegin(bool wakeModule) {
  Serial0.begin(9600, SERIAL_8N1, GPS_RX_PIN, GPS_TX_PIN);
  delay(50);
  // fix15: 删除原 $PMTK220,1000 配置句。PMTK 是 MediaTek 协议, ATGM336H 是
  // 中科微 CASIC (配置为 PCAS 系列), 该句一直被模块忽略; 模块出厂默认即
  // 1Hz GPS+北斗输出, 9600 下全语句组约 590 B/s 在容量内, 无需配置。
  // PCAS 选句/星座命令仍不发 (未实测核对); P1-01 只加待机/唤醒
  // 两句 (见上), 唤醒句每次正常开机发, 解上次休眠的待机。
  if (wakeModule) gpsWake();
}

static double nmeaDeg(const char* s) {
  // ddmm.mmmm -> 十进制度
  double v = atof(s);
  int deg = (int)(v / 100);
  return deg + (v - deg * 100) / 60.0;
}

static bool splitField(const char* line, int idx, char* out, int outLen) {
  int cur = 0, p = 0;
  for (int i = 0; line[i] && cur <= idx; i++) {
    if (line[i] == ',' || line[i] == '*') {
      if (cur == idx) { out[p] = 0; return true; }
      cur++; p = 0;
      continue;
    }
    if (cur == idx && p < outLen - 1) out[p++] = line[i];
  }
  if (cur == idx) { out[p] = 0; return true; }
  out[0] = 0; return false;
}

// fix15: GSV 按 talker (GP/GB/GL/GA/GN...) 分别存可见总数与最强 SNR,
// 显示值 = 近 3 秒内见过的各 talker 求和/取最大。旧代码只取最后一句的
// 字段 3, 多星座时分母在各星座总数间跳 (0/1、0/2、0/19 都出现过)。
// SNR 在每组 GSV 最后一句才发布 (组内逐句累积最大值), 避免组内跳动。
struct GsvTalker {
  char id[3] = {0, 0, 0};
  uint8_t total = 0;       // 该星座可见总数 (字段 3)
  uint8_t snrCycle = 0;    // 本组累积最强 SNR
  uint8_t snrMax = 0;      // 已发布最强 SNR (组末更新)
  // fix25: 每星 SNR (组内累积、组末发布, 与 snrMax 同口径防组内跳动)
  uint8_t snrCycleList[32] = {0};
  uint8_t snrCycleN = 0;
  uint8_t snrList[32] = {0};
  uint8_t snrN = 0;
  uint32_t lastMs = 0;
  bool used = false;
};
static GsvTalker s_gsv[6];
static void gpsPublishGsv() {
  uint32_t now = millis();
  int sum = 0;
  uint8_t snr = 0;
  int viewGps = 0, viewBds = 0;
  uint8_t bars[8] = {0};
  uint8_t barN = 0;
  for (auto& t : s_gsv) {
    if (!t.used || (uint32_t)(now - t.lastMs) > 3000) continue;
    sum += t.total;
    if (t.snrMax > snr) snr = t.snrMax;
    if (t.id[0] == 'G' && t.id[1] == 'P') viewGps += t.total;
    if ((t.id[0] == 'G' && t.id[1] == 'B') ||
        (t.id[0] == 'B' && t.id[1] == 'D')) viewBds += t.total;
    for (int i = 0; i < t.snrN; i++) {
      uint8_t v = t.snrList[i];
      if (v == 0) continue;
      // 插入降序前 8
      int pos = barN < 8 ? barN : 7;
      if (barN == 8 && v <= bars[7]) continue;
      while (pos > 0 && bars[pos - 1] < v) {
        if (pos < 8) bars[pos] = bars[pos - 1];
        pos--;
      }
      bars[pos] = v;
      if (barN < 8) barN++;
    }
  }
  if (sum > 99) sum = 99;
  g_vd.gpsSatsInView = (uint8_t)sum;
  g_vd.gpsSnrMax = snr;
  g_vd.gpsViewGps = (uint8_t)(viewGps > 99 ? 99 : viewGps);
  g_vd.gpsViewBds = (uint8_t)(viewBds > 99 ? 99 : viewBds);
  memcpy(g_vd.gpsSnrBars, bars, sizeof bars);
  g_vd.gpsSnrBarN = barN;
}
static void gpsClearGsv() {
  for (auto& t : s_gsv) t = GsvTalker();
  g_vd.gpsSatsInView = 0;
  g_vd.gpsSnrMax = 0;
  g_vd.gpsViewGps = 0;
  g_vd.gpsViewBds = 0;
  memset(g_vd.gpsSnrBars, 0, sizeof g_vd.gpsSnrBars);
  g_vd.gpsSnrBarN = 0;
}
// fix25: GSA/HDOP 新鲜度 (句停发 >5 秒清 valid, 不留旧值冒充当前)
static uint32_t s_gsaLastMs = 0;
static uint32_t s_hdopLastMs = 0;
static uint32_t s_usedGpsMs = 0;
static uint32_t s_usedBdsMs = 0;
static void gpsClearFixMeta() {
  g_vd.gpsHdop = 0;
  g_vd.gpsHdopValid = false;
  g_vd.gpsFixType = 0;
  g_vd.gpsFixTypeValid = false;
  g_vd.gpsUsedGps = 0;
  g_vd.gpsUsedBds = 0;
  g_vd.gpsUsedConstValid = false;
  s_gsaLastMs = 0;
  s_hdopLastMs = 0;
  s_usedGpsMs = 0;
  s_usedBdsMs = 0;
}

// GPS-1: 失定位/超时时同步清除 GPS 残留字段 (速度/坐标/卫星/海拔/
// 时间有效位), 只留 gpsLastMs / gpsLastFixMs 两个时钟不动 (超时判定与
// 里程锚点失效各用其一)。时/分/秒/日期数值不清零, 显示层以 gpsTimeValid
// 门控 (顶栏时间变 --), 与 5 秒超时分支原有口径一致。
static void gpsClearStale() {
  g_vd.gpsFix = false;
  g_vd.gpsTimeValid = false;
  g_vd.gpsSpeed = 0;
  g_vd.gpsSats = 0;
  gpsClearGsv();  // fix15: 可见星数/SNR 同款清零, 不残留
  g_vd.gpsLat = 0;
  g_vd.gpsLon = 0;
  g_vd.gpsAlt = 0;
  g_vd.gpsCourse = 0;        // V-B: 丢星同步清航向 (不得留旧方向)
  g_vd.gpsCourseValid = false;
  gpsClearFixMeta();         // fix25: HDOP/2D3D/分星座用星同步清
}

// GPS-FIX 2026-12-08: 无定位时只清位置类字段 (不碰时间/卫星/海拔)。
// RMC-V 时时间仍有效、卫星/海拔属 GGA 每秒自会刷新, 不得用 gpsClearStale()
// 全清 (旧代码 RMC-V 直接全清并 return, 时间被丢掉)。
static void gpsClearPosition() {
  g_vd.gpsFix = false;
  g_vd.gpsSpeed = 0;
  g_vd.gpsLat = 0;
  g_vd.gpsLon = 0;
  g_vd.gpsCourse = 0;
  g_vd.gpsCourseValid = false;
}

static void parseRmc(const char* line) {
  char f[16];
  // GPS-FIX 2026-12-08: 时间/日期先解析 (RMC 的 UTC 时间即使无定位也有效,
  // 是模块时钟); 再判定位状态。旧代码先判状态、V 直接全清 return, 导致
  // 室内无定位时顶栏时间永远 --:--、gpsLastMs 永不刷新、5 秒超时一直触发。
  // 日期 ddmmyy (先解析: 时间 +8 跨日时要 +1 天, 见下)
  int dDay = g_vd.gpsDay, dMon = g_vd.gpsMon, dYear = g_vd.gpsYear;
  bool hasDate = false;
  if (splitField(line, 9, f, sizeof(f)) && strlen(f) >= 6) {
    // P1-23: 日期字段逐字符判数字 (等价 isdigit, 不依赖 ctype) 再按当月天数判范围
    // (闰年 2 月 29 天); 非法则 hasDate 保持 false, 本句不更新日期
    bool dDigits = true;
    for (int i = 0; i < 6; i++) if (f[i] < '0' || f[i] > '9') { dDigits = false; break; }
    if (dDigits) {
      int dd = (f[0] - '0') * 10 + (f[1] - '0');
      int mm = (f[2] - '0') * 10 + (f[3] - '0');
      int yy = 2000 + (f[4] - '0') * 10 + (f[5] - '0');
      static const uint8_t dim0[12] = {31,28,31,30,31,30,31,31,30,31,30,31};
      int md = 0;
      if (mm >= 1 && mm <= 12) {
        md = dim0[mm - 1];
        if (mm == 2 && ((yy % 4 == 0 && yy % 100 != 0) || yy % 400 == 0)) md = 29;
      }
      if (md > 0 && dd >= 1 && dd <= md) {
        dDay = dd; dMon = mm; dYear = yy;
        hasDate = true;
      }
    }
  }
  // 时间 hhmmss: RMC 给的是 UTC, 存入时 +8 转北京时间 (B1 2026-12-05 数据审计修;
  // 顶栏/问候/夜间亮度都直接读 gpsHour, 必须存北京时间。gpsEpochNow() 里再减 8 小时转回 UTC epoch)
  if (splitField(line, 1, f, sizeof(f)) && strlen(f) >= 6) {
    // P1-23: 时间字段逐字符判数字再判范围 (时 0-23, 分/秒 0-59);
    // 非法则本句只更新 gpsLastMs, 不更新时间/日期 (见函数末尾)
    bool tDigits = true;
    for (int i = 0; i < 6; i++) if (f[i] < '0' || f[i] > '9') { tDigits = false; break; }
    int hUtc = tDigits ? (f[0] - '0') * 10 + (f[1] - '0') : -1;
    int tMin = tDigits ? (f[2] - '0') * 10 + (f[3] - '0') : -1;
    int tSec = tDigits ? (f[4] - '0') * 10 + (f[5] - '0') : -1;
    if (hUtc >= 0 && hUtc <= 23 && tMin >= 0 && tMin <= 59 && tSec >= 0 && tSec <= 59) {
      g_vd.gpsMin  = tMin;
      g_vd.gpsSec  = tSec;
      g_vd.gpsHour = (hUtc + 8) % 24;
      if (hasDate) {
        if (hUtc + 8 >= 24) {  // 跨日: 日期 +1 天 (含月末/年末进位)
          static const uint8_t dim[12] = {31,28,31,30,31,30,31,31,30,31,30,31};
          int md = dim[dMon - 1];
          if (dMon == 2 && ((dYear % 4 == 0 && dYear % 100 != 0) || dYear % 400 == 0)) md = 29;
          if (++dDay > md) { dDay = 1; if (++dMon > 12) { dMon = 1; dYear++; } }
        }
        g_vd.gpsDay = dDay; g_vd.gpsMon = dMon; g_vd.gpsYear = dYear;
      }
      g_vd.gpsTimeValid = true;
    }
  }
  // GPS-FIX 2026-12-08: 定位状态在这里判 (时间已解析完)。V = 无定位:
  // 只清位置类字段, 时间/卫星/海拔保留; gpsLastMs 照常刷新 (数据在流)。
  // 里程锚点不清 (另有 2.5 秒失效逻辑; 坐标清零后里程分支 gpsLat!=0 门控
  // 已不会用旧坐标累计)。
  if (!splitField(line, 2, f, sizeof(f)) || f[0] != 'A') {
    gpsClearPosition();
    g_vd.gpsLastMs = millis();
    return;
  }
  g_vd.gpsFix = true;
  // 纬度/经度
  char ns[2] = {0}, ew[2] = {0};
  bool hasLat = false, hasLon = false;
  if (splitField(line, 3, f, sizeof(f)) && f[0]) {
    double lat = nmeaDeg(f);
    splitField(line, 4, ns, sizeof(ns));
    if (ns[0] == 'S') lat = -lat;
    g_vd.gpsLat = lat;
    hasLat = true;
  }
  if (splitField(line, 5, f, sizeof(f)) && f[0]) {
    double lon = nmeaDeg(f);
    splitField(line, 6, ew, sizeof(ew));
    if (ew[0] == 'W') lon = -lon;
    g_vd.gpsLon = lon;
    hasLon = true;
  }
  // 速度 (节 -> km/h)
  // GPS-1: 速度空字段时清零, 不留旧值 (旧代码只在字段非空时更新)。
  if (splitField(line, 7, f, sizeof(f)) && f[0])
    g_vd.gpsSpeed = atof(f) * 1.852f;
  else
    g_vd.gpsSpeed = 0;
  // V-B: 航向 (RMC 第 8 字段, 对地航向, 度)。只在移动时可信: 静止
  // (gpsSpeed <= 2km/h, 与里程"静止"口径一致) 或空字段时置无效, 罗盘
  // 不画箭头, 不得伪造方向。波特率不动 (9600), 只加解析。
  g_vd.gpsCourseValid = false;
  if (splitField(line, 8, f, sizeof(f)) && f[0] && g_vd.gpsSpeed > 2.0f) {
    float c = atof(f);
    if (c >= 0.0f && c < 360.0f) { g_vd.gpsCourse = c; g_vd.gpsCourseValid = true; }
  }
  g_vd.gpsLastMs = millis();
  // R2 里程窗口 (审查⑦): 只有经纬度字段都实际解析到才刷新最后定位时间;
  // RMC-A 但经纬度空字段时坐标并未更新, 不得让 main.cpp 误判定位有效
  // 而停掉 OBD 积分 (否则该时段里程丢数)。gpsLastMs 不变 (仍为"收到有效句")。
  if (hasLat && hasLon) s_lastGpsFixMs = millis();  // P1-42: RMC-A = 有效定位, 刷新最后定位时间
}

static void parseGga(const char* line) {
  char f[16];
  // GPS-2: RMC 为定位结论唯一来源, GGA 不再置 gpsFix=true。
  // 旧代码: GGA 质量>0 即置 fix=true; 同一秒内 GGA 在 RMC-V 之后到达就把
  // fix 翻回 true, 最终状态取决于 ATGM336H 发句顺序, 定位结论打架。
  // 新口径: GGA 只刷新 sats/alt; fix 只由 RMC-A 置真、RMC-V 与 5 秒超时清零。
  if (splitField(line, 7, f, sizeof(f)) && f[0]) g_vd.gpsSats = atoi(f);
  if (splitField(line, 9, f, sizeof(f)) && f[0]) g_vd.gpsAlt = atof(f);
  // fix25: HDOP (字段 8)。只在定位质量 >0 且数值合理时有效;
  // 无定位时模块常给 99.99, 不得当精度显示。
  {
    int quality = 0;
    if (splitField(line, 6, f, sizeof(f)) && f[0]) quality = atoi(f);
    float hdop = 0;
    bool hasHdop = splitField(line, 8, f, sizeof(f)) && f[0];
    if (hasHdop) hdop = atof(f);
    if (quality > 0 && hasHdop && hdop > 0.0f && hdop < 50.0f) {
      g_vd.gpsHdop = hdop;
      g_vd.gpsHdopValid = true;
      s_hdopLastMs = millis();
    } else {
      g_vd.gpsHdop = 0;
      g_vd.gpsHdopValid = false;
      s_hdopLastMs = 0;
    }
  }
  // GPS-FIX 2026-12-08: 任何校验通过的 GGA 句都刷新 gpsLastMs (数据在流)。
  // 旧代码只在质量>0 时刷新, 室内无定位时 5 秒超时持续触发, 刚解析到的
  // 卫星数立刻被 gpsClearStale() 清掉, GPS 页永远全 --。
  // R2 里程窗口 (审查⑦): GGA 不带经纬度 (本实现不解析 GGA 坐标), 只刷新
  // gpsLastMs (5 秒丢星超时用), 不再刷新 s_lastGpsFixMs; 否则 RMC 丢失、
  // GGA 独活时 main.cpp 会误判定位有效而停掉 OBD 积分, 里程丢数。
  g_vd.gpsLastMs = millis();
}

// fix25: GSA 解析 (2D/3D + 分星座用星)。字段 2=定位类型 (1/2/3),
// 字段 3..14=用星 PRN, 字段 18=系统 ID (NMEA 4.1: 1=GPS 4=北斗)。
// talker GP=GPS、GB/BD=北斗; GN 混合句优先按系统 ID, 无系统 ID 时
// 按 PRN 段分 (1..32 GPS、201..237 北斗), 分不清的不计数不猜。
// 多句 (GP/GB 分开) 各更新各星座, 5 秒未刷新清零 (gpsTask)。
static void parseGsa(const char* line) {
  char f[16];
  int type = 0;
  if (splitField(line, 2, f, sizeof(f)) && f[0]) type = atoi(f);
  if (type >= 1 && type <= 3) {
    // 多句时取最高类型 (一星座 3D 即整体 3D); 同秒内后句 1 不拉低,
    // 靠 5 秒超时与 RMC 定位结论兜底, 显示层只在 gpsFix 时显 2D/3D。
    if (!g_vd.gpsFixTypeValid || type > g_vd.gpsFixType ||
        (uint32_t)(millis() - s_gsaLastMs) > 1500)
      g_vd.gpsFixType = (uint8_t)type;
    g_vd.gpsFixTypeValid = true;
    s_gsaLastMs = millis();
  }
  int sysId = 0;
  if (splitField(line, 18, f, sizeof(f)) && f[0]) sysId = atoi(f);
  bool isGpsTalker = (line[1] == 'G' && line[2] == 'P');
  bool isBdsTalker = (line[1] == 'G' && line[2] == 'B') ||
                     (line[1] == 'B' && line[2] == 'D');
  bool isGn = (line[1] == 'G' && line[2] == 'N');
  int cntGps = 0, cntBds = 0;
  for (int i = 3; i <= 14; i++) {
    if (!splitField(line, i, f, sizeof(f)) || !f[0]) continue;
    int prn = atoi(f);
    if (prn <= 0) continue;
    if (isGpsTalker || sysId == 1) cntGps++;
    else if (isBdsTalker || sysId == 4) cntBds++;
    else if (isGn) {
      if (prn >= 1 && prn <= 32) cntGps++;
      else if (prn >= 201 && prn <= 237) cntBds++;
    }
    // GL/GA 等其他星座: 只更新定位类型, 不进 GPS/北斗计数
  }
  uint32_t now = millis();
  if (isGpsTalker || sysId == 1 || isGn) {
    g_vd.gpsUsedGps = (uint8_t)cntGps;
    s_usedGpsMs = now;
  }
  if (isBdsTalker || sysId == 4 || isGn) {
    g_vd.gpsUsedBds = (uint8_t)cntBds;
    s_usedBdsMs = now;
  }
  if (isGpsTalker || isBdsTalker || isGn || sysId == 1 || sysId == 4)
    g_vd.gpsUsedConstValid = true;
  g_vd.gpsLastMs = now;
}

// GPS-FIX 2026-12-08: GSV 卫星视图解析 (旧代码完全不解析 GSV)。
// fix15: 按 talker 分别存可见总数求和 (不再取最后一句总数跳数),
// 并解析每颗星 SNR (字段 7/11/15/19) 取最强发布到 gpsSnrMax,
// GPS 页显示信号强弱 (无信号显 --)。接受任意 talker
// ($GPGSV/$GNGSV/$GBGSV/$GLGSV/$GAGSV, 分发时按 "GSV" 后缀匹配)。
// 任何校验通过的 GSV 句都刷新 gpsLastMs。
static void parseGsv(const char* line) {
  char f[16];
  // 找/建该 talker 的槽 (line[1..2], 如 "GP"/"GB")
  GsvTalker* slot = nullptr;
  for (auto& t : s_gsv)
    if (t.used && t.id[0] == line[1] && t.id[1] == line[2]) { slot = &t; break; }
  if (!slot) {
    for (auto& t : s_gsv)
      if (!t.used) {
        t = GsvTalker();
        t.id[0] = line[1]; t.id[1] = line[2]; t.id[2] = 0;
        t.used = true;
        slot = &t;
        break;
      }
  }
  if (slot) {
    int totalMsgs = 1, msgNum = 1;
    if (splitField(line, 1, f, sizeof(f)) && f[0]) totalMsgs = atoi(f);
    if (splitField(line, 2, f, sizeof(f)) && f[0]) msgNum = atoi(f);
    if (splitField(line, 3, f, sizeof(f)) && f[0]) {
      int n = atoi(f);
      if (n >= 0 && n <= 99) slot->total = (uint8_t)n;
    }
    if (msgNum <= 1) {  // 新一组开始, 重新累积
      slot->snrCycle = 0;
      slot->snrCycleN = 0;
    }
    for (int k = 0; k < 4; k++) {
      if (splitField(line, 7 + k * 4, f, sizeof(f)) && f[0]) {
        int s = atoi(f);
        if (s > slot->snrCycle && s <= 99) slot->snrCycle = (uint8_t)s;
        if (s > 0 && s <= 99 && slot->snrCycleN < 32)
          slot->snrCycleList[slot->snrCycleN++] = (uint8_t)s;
      }
    }
    if (msgNum >= totalMsgs) {  // 组末发布
      slot->snrMax = slot->snrCycle;
      memcpy(slot->snrList, slot->snrCycleList, sizeof slot->snrList);
      slot->snrN = slot->snrCycleN;
    }
    slot->lastMs = millis();
    gpsPublishGsv();
  }
  g_vd.gpsLastMs = millis();
}

static double haversineKm(double lat1, double lon1, double lat2, double lon2) {
  const double R = 6371.0;
  double dLat = (lat2 - lat1) * M_PI / 180.0;
  double dLon = (lon2 - lon1) * M_PI / 180.0;
  double a = sin(dLat / 2) * sin(dLat / 2) +
             cos(lat1 * M_PI / 180.0) * cos(lat2 * M_PI / 180.0) *
             sin(dLon / 2) * sin(dLon / 2);
  return 2 * R * asin(sqrt(a));
}

// fix29 A组: 单步位移是否合理 (时间间隔 x 合理最高速 + 余量)。
static bool gpsStepPlausible(double distM, uint32_t dtMs) {
  return distM <= GPS_STEP_MAX_SPEED_MPS * ((double)dtMs / 1000.0) +
                      GPS_STEP_MARGIN_M;
}
// fix29 A组: 把一笔被拒定位喂给候选轨迹。与候选末点衔接合理则延续
// (起始时刻不变), 不衔接则以本笔重启候选; 候选持续合理满
// GPS_JUMP_REANCHOR_MS 判锚点已错/定位整体偏移, 以当前定位重建
// 锚点与 prev 并返回 true —— 只重建, 跳跃距离永不补计入 tripKm。
// 候选存在期间, 即使锚点时间间隔变长使速度门控"追上"跳点距离,
// 也不得把跳点当真实位移计入 (由调用方先走候选分支保证)。
static bool gpsJumpCandFeed(uint32_t nowMs) {
  if (s_candActive) {
    double dCandM = haversineKm(s_candLat, s_candLon, g_vd.gpsLat,
                                g_vd.gpsLon) * 1000.0;
    if (gpsStepPlausible(dCandM, nowMs - s_candMs)) {
      s_candLat = g_vd.gpsLat; s_candLon = g_vd.gpsLon; s_candMs = nowMs;
      if ((uint32_t)(nowMs - s_candSinceMs) >= GPS_JUMP_REANCHOR_MS) {
        s_lastLat = g_vd.gpsLat; s_lastLon = g_vd.gpsLon;
        s_haveLastFix = true;
        s_prevLat = g_vd.gpsLat; s_prevLon = g_vd.gpsLon; s_prevMs = nowMs;
        gpsClearJumpCand();
        return true;
      }
      return false;
    }
  }
  s_candLat = g_vd.gpsLat; s_candLon = g_vd.gpsLon;
  s_candMs = nowMs; s_candSinceMs = nowMs; s_candActive = true;
  return false;
}

// P1-23: NMEA 校验和校验: '$' 与 '*' 之间全部字节异或, 与 '*' 后两位十六进制比较。
// 无 '*'、校验和字段不足两位或含非十六进制字符均判不通过, 整句丢弃。
// ATGM336H 发出的 RMC/GGA 句恒带校验和, 无校验和的句视为残句/噪声。
static bool nmeaChecksumOk(const char* line) {
  if (line[0] != '$') return false;
  const char* star = strchr(line, '*');
  if (!star || strlen(star) < 3) return false;
  uint8_t x = 0;
  for (const char* p = line + 1; p < star; p++) x ^= (uint8_t)*p;
  auto hexVal = [](char c) -> int {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    return -1;
  };
  int hi = hexVal(star[1]), lo = hexVal(star[2]);
  if (hi < 0 || lo < 0) return false;
  return x == (uint8_t)((hi << 4) | lo);
}

void gpsTask() {
  // A1: 监听进出边沿 (与 main.cpp derivedTask 的 s_wasListen 对偶, 各管各的锚点)。
  // 进入监听只保存锚点, 不碰定位/时间状态; 退出监听 live 锚点失效, 首笔定位
  // 只建新基准。本检测在串口解析之前, 无 NMEA 数据时也能在进出当轮触发。
  // R6 (2026-12-06 阶段 A 修订版第二轮返工 W6, GPT 接受现状、只须注明):
  // 监听退出后的首个有效定位用于重建 live 锚点, 但轨迹点记录仍遵守全局
  // 5 秒节流 (s_lastTrackMs 全局, 不因子场景/进出监听复位, 见 :251
  // if (moved && millis() - s_lastTrackMs > 5000)), 因此可能没有立即出现
  // 恢复点; 里程累计不受节流影响, 第二笔起恢复正常累计。
  bool listening = (g_mode == MODE_CAN_LISTEN);
  if (listening && !s_wasListenGps) {
    s_savedLat = s_lastLat; s_savedLon = s_lastLon; s_savedHaveFix = s_haveLastFix;
    s_wasListenGps = true;
  } else if (!listening && s_wasListenGps) {
    s_wasListenGps = false;
    s_haveLastFix = false;  // 退出监听: live 锚点失效, 首笔定位只建新基准
    gpsClearJumpCand();     // fix29: 监听前候选轨迹随锚点一并作废
    gpsClearPend();         // fix30: 尖峰扣住点一并作废
  }
  while (Serial0.available()) {
    char c = (char)Serial0.read();
    s_nmeaBytes++;  // GPS-FIX: 串口总字节数 (GPSSTAT 用)
    if (c == '\n') {
      s_nmea[s_nmeaLen] = 0;
      // fix17: GPSRAW 限时转发原始行 (含校验失败/截断标记), 默认关、到时自关。
      if (gpsRawForwardActive() && s_nmeaLen > 0) {
        Serial.print("[GPSRAW] ");
        Serial.print(s_nmea);
        if (s_nmeaDrop) Serial.print(" <truncated>");
        Serial.println();
      } else if (s_gpsRawUntilMs != 0 && !gpsRawForwardActive()) {
        s_gpsRawUntilMs = 0;
        Serial.println("[GPSRAW] 转发结束 (限时到)");
      }
      // P2-28 + P1-23: 只解析以 \n 正常结束、且校验和通过的句;
      // 行缓冲满截断的句 (s_nmeaDrop) 直接丢弃, 不解析
      if (!s_nmeaDrop && s_nmeaLen > 6 && nmeaChecksumOk(s_nmea)) {
        s_nmeaOk++;  // GPS-FIX: 校验通过句数 (GPSSTAT 用)
        bool isRmc = strncmp(s_nmea, "$GPRMC", 6) == 0 ||
                     strncmp(s_nmea, "$GNRMC", 6) == 0;
        if (isRmc)
          parseRmc(s_nmea);
        else if (strncmp(s_nmea, "$GPGGA", 6) == 0 || strncmp(s_nmea, "$GNGGA", 6) == 0)
          parseGga(s_nmea);
        else if (s_nmea[0] == '$' && strncmp(s_nmea + 3, "GSV", 3) == 0)
          parseGsv(s_nmea);  // GPS-FIX: 任意 talker 的 GSV (GP/GN/GB/GL/GA)
        else if (s_nmea[0] == '$' && strncmp(s_nmea + 3, "GSA", 3) == 0)
          parseGsa(s_nmea);  // fix25: 任意 talker 的 GSA (2D/3D + 分星座用星)
        // 里程累计 + 轨迹点 (有定位且移动严格大于 5m 才累计, 最多 5 秒一个点)
        // P1-35: 监听模式不累计 GPS 里程/轨迹 (OBD 值冻结, 监听期里程不属本趟)
        // fix29 A组: 只在 RMC 后评估 (坐标只由 RMC 更新; 原每句都评估会让
        // GGA/GSV 用旧坐标重复计数/让跳点候选靠重复句变老/HDOP 恢复时
        // 拿旧坐标补计)。HDOP 若在本周期 RMC 之后才由 GGA 更新, 下一笔
        // RMC 生效, 滞后 <=1 秒。
        if (isRmc && g_mode != MODE_CAN_LISTEN && g_vd.gpsFix &&
            g_vd.gpsLat != 0) {
          bool moved = false;
          // R2 静止门 (审查④): 与 main.cpp derivedTask 的 stopped 定义一致
          // (OBD 车速 <1 且 GPS 速度 <2)。静止时锚点跟随当前位置漂移, 但不累计
          // 里程、不记轨迹点, 停车漂移不再持续累积虚假里程; 起步后首笔按跟随
          // 后的锚点计真实位移。蠕行 (<1km/h) 与 main.cpp 口径一致, 同样不计。
          bool stopped = (g_vd.speed < 1.0f) && (g_vd.gpsSpeed < 2.0f);
          // fix29 A组 跳点门控: 原逻辑只有 >5m 下限, 单笔跳点 (几百米~几公里)
          // 直接计入 tripKm 且锚点被污染、跳回时再计一遍。现加两道门:
          // (1) HDOP 门: 已解析的 HDOP 有效且 >5 时本笔不计里程、不更新
          //     锚点/prev/候选 (HDOP 无效时不否决, 只靠速度门);
          // (2) 速度门: 与上一笔接受定位的单步位移须 <= 间隔 x 60m/s + 30m。
          // 被拒定位不更新锚点, 后续真实定位仍按原锚点计; 跳点持续自成
          // 合理轨迹满 4 秒才重建锚点且不补计 (gpsJumpCandFeed)。
          uint32_t nowMs = millis();
          bool hdopBad = g_vd.gpsHdopValid &&
                         g_vd.gpsHdop > GPS_HDOP_MAX_FOR_TRIP;
          if (hdopBad) {
            // 精度差: 整笔跳过。恢复后按原锚点弦长计入 (弯道少计, 不编造)。
          } else if (!s_haveLastFix) {
            s_lastLat = g_vd.gpsLat; s_lastLon = g_vd.gpsLon;
            s_haveLastFix = true;
            s_prevLat = g_vd.gpsLat; s_prevLon = g_vd.gpsLon;
            s_prevMs = nowMs;
            gpsClearJumpCand();
            gpsClearPend();
            moved = true;  // 首个定位点: 记一个轨迹起点
          } else {
            double d = haversineKm(s_lastLat, s_lastLon, g_vd.gpsLat,
                                   g_vd.gpsLon);
            if (stopped) {
              // 静止只跟随小漂移 (<=余量 30m); 大偏移是跳点, 不跟随污染
              // 锚点, 持续满 4 秒才重建锚点 (停车定位整体偏移), 不计里程。
              if (d * 1000.0 <= GPS_STEP_MARGIN_M) {
                s_lastLat = g_vd.gpsLat; s_lastLon = g_vd.gpsLon;
                s_prevLat = g_vd.gpsLat; s_prevLon = g_vd.gpsLon;
                s_prevMs = nowMs;
                gpsClearJumpCand();
                gpsClearPend();  // fix30: 静止回锚, 尖峰扣住点作废
              } else {
                gpsJumpCandFeed(nowMs);
              }
            } else if (d <= 0.005) {
              // R6 (2026-12-06 阶段 A 修订版第二轮返工 W6, GPT 接受现状、只须注明):
              // 位移必须严格大于 5m 才累计, 即 d > 0.005km (恰 5.000m 不计); 不改 >=。
              // 边界证据见 regression/va2-sensors-test.cpp gpsbound 组
              // (4.99988m 不计、5.00007m 计; 另以 NMEA 线格式 4 位小数分量化对
              // 4.818m / 5.004m 佐证)。锚点不动, prev 跟随本笔合理定位;
              // 回到锚点附近说明跳点已结束, 候选作废。
              s_prevLat = g_vd.gpsLat; s_prevLon = g_vd.gpsLon;
              s_prevMs = nowMs;
              gpsClearJumpCand();
              gpsClearPend();  // fix30: 回锚点附近, 尖峰已结束
            } else {
              double dPrevM = haversineKm(s_prevLat, s_prevLon, g_vd.gpsLat,
                                          g_vd.gpsLon) * 1000.0;
              bool plausible =
                  gpsStepPlausible(dPrevM, nowMs - s_prevMs);
              bool accept = false;
              // fix30 尖峰门 (见 sensors.h): 步长远超车速预期先扣一笔。
              double vmaxMps = (g_vd.speed > g_vd.gpsSpeed ? g_vd.speed
                                                            : g_vd.gpsSpeed) /
                               3.6;
              double expectM = vmaxMps * ((nowMs - s_prevMs) / 1000.0) +
                               GPS_SPIKE_MARGIN_M;
              bool spikeSuspect = dPrevM > GPS_SPIKE_MIN_M && dPrevM > expectM;
              if (s_pendActive) {
                double dPendM = haversineKm(s_pendLat, s_pendLon,
                                            g_vd.gpsLat, g_vd.gpsLon) *
                                1000.0;
                double expectPendM =
                    vmaxMps * ((nowMs - s_pendMs) / 1000.0) +
                    GPS_SPIKE_MARGIN_M;
                if (!spikeSuspect) {
                  accept = true;  // 回到原轨迹: 尖峰丢弃, 按锚点弦长计
                  gpsClearPend();
                } else if (dPendM <= expectPendM ||
                           dPendM <= GPS_SPIKE_MIN_M) {
                  accept = true;  // 与扣住点衔接: 真位移, 弦长计
                  gpsClearPend();
                } else {
                  // 又跳一处: 换扣本笔继续等裁决, 不计。
                  s_pendLat = g_vd.gpsLat; s_pendLon = g_vd.gpsLon;
                  s_pendMs = nowMs;
                }
              } else if (spikeSuspect && !s_candActive && plausible) {
                s_pendLat = g_vd.gpsLat; s_pendLon = g_vd.gpsLon;
                s_pendMs = nowMs; s_pendActive = true;
                // 扣住: 不计里程、不动锚点/prev, 下一笔裁决。
              } else if (s_candActive) {
                // 候选存在时先分流: 与候选不衔接、且对 prev 合理 = 已回到
                // 真实轨迹, 正常计; 与候选衔接 = 跳点在持续, 继续候选
                // (哪怕间隔变长后速度门已"追上"跳距, 也不计跳跃距离)。
                double dCandM = haversineKm(s_candLat, s_candLon,
                                            g_vd.gpsLat, g_vd.gpsLon) *
                                1000.0;
                if (!gpsStepPlausible(dCandM, nowMs - s_candMs) && plausible)
                  accept = true;
                else if (gpsJumpCandFeed(nowMs))
                  moved = true;  // 重建锚点: 轨迹从新锚点继续记
              } else if (plausible) {
                accept = true;
              } else {
                gpsJumpCandFeed(nowMs);  // 跳点首笔: 不计、不更新锚点
              }
              if (accept) {
                g_vd.tripKm += (float)d;
                s_lastLat = g_vd.gpsLat; s_lastLon = g_vd.gpsLon;
                s_prevLat = g_vd.gpsLat; s_prevLon = g_vd.gpsLon;
                s_prevMs = nowMs;
                gpsClearJumpCand();
                gpsClearPend();
                moved = true;
              }
            }
          }
          // P2-27 (方案一: 复用里程分支的移动判断): 位移 <5m 不记点
          // (原每 5 秒无条件记点, 停车时轨迹里攒一堆重合点;
          // 未选方案二"静止 60 秒记一个点", 停车轨迹不断点也无信息量)
          if (moved && millis() - s_lastTrackMs > 5000) {
            s_lastTrackMs = millis();
            trackAdd((float)g_vd.gpsLat, (float)g_vd.gpsLon, (uint8_t)g_vd.gpsSpeed);
          }
        }
      } else if (!s_nmeaDrop && s_nmeaLen > 6) {
        s_nmeaBad++;  // GPS-FIX: 行完整但校验失败 (GPSSTAT 用)
      }
      s_nmeaLen = 0;
      s_nmeaDrop = false;
    } else if (s_nmeaDrop) {
      // P2-28: 截断句的剩余字符直接丢弃, 直到下一个 \n
    } else if (c == '\r') {
      // 忽略
    } else if (s_nmeaLen >= (int)sizeof(s_nmea) - 1) {
      // P2-28: 行缓冲满, 本句截断: 置标志丢弃整句及后续剩余字符, 不解析
      s_nmeaDrop = true;
      s_nmeaLen = 0;
    } else {
      s_nmea[s_nmeaLen++] = c;
    }
  }
  // B3 2026-12-05 数据审计修: 5 秒超时丢星时同时清 gpsTimeValid (原只清 gpsFix, 时间会永久冻结在旧值)
  // GPS-1: 超时同步清全部残留字段 (与 RMC-V 同款 gpsClearStale)。
  if (millis() - g_vd.gpsLastMs > 5000) { gpsClearStale(); }
  // fix25: GSA/HDOP 单句停发 >5 秒清 valid (其他句还在流时也不留旧值)
  {
    uint32_t nowMs = millis();
    if (g_vd.gpsFixTypeValid && (uint32_t)(nowMs - s_gsaLastMs) > 5000) {
      g_vd.gpsFixType = 0;
      g_vd.gpsFixTypeValid = false;
    }
    if (g_vd.gpsHdopValid && (uint32_t)(nowMs - s_hdopLastMs) > 5000) {
      g_vd.gpsHdop = 0;
      g_vd.gpsHdopValid = false;
    }
    bool usedGpsFresh = s_usedGpsMs != 0 &&
                        (uint32_t)(nowMs - s_usedGpsMs) <= 5000;
    bool usedBdsFresh = s_usedBdsMs != 0 &&
                        (uint32_t)(nowMs - s_usedBdsMs) <= 5000;
    if (!usedGpsFresh) g_vd.gpsUsedGps = 0;
    if (!usedBdsFresh) g_vd.gpsUsedBds = 0;
    if (!usedGpsFresh && !usedBdsFresh) g_vd.gpsUsedConstValid = false;
  }
  // R2 里程锚点失效 (审查③⑥): 定位流 (RMC 带经纬度) 静默超过 2.5 秒即判锚点
  // 过期, 恢复后的第一笔定位只建基准, 不计失效期间的坐标跳跃 (隧道/丢星/
  // RMC-V/GGA 独活/空经纬度 RMC 后恢复, 均走同一路径)。
  // 2.5s = main.cpp GPS 有效窗口 2s + 0.5s 容限 (正常 1Hz RMC 每 1s 刷新,
  // 单句丢失约 2s 不误触发); 本分支在解析之后执行, 真机 gpsTask 持续轮询,
  // 静默期每次空转都会走到这里, 锚点在失效后约 2.5 秒被清除, 恢复句到时已是新锚点。
  if (s_haveLastFix && s_lastGpsFixMs != 0 &&
      (int32_t)(millis() - s_lastGpsFixMs) > 2500) {
    s_haveLastFix = false;
    gpsClearJumpCand();  // fix29: 锚点过期, 候选轨迹一并作废
  }
}

void trackAdd(float lat, float lon, uint8_t spd) {
  if (!g_track) {
    g_trackCap = 600;
    g_track = (TrackPt*)ps_malloc(g_trackCap * sizeof(TrackPt));
    if (!g_track) { g_trackCap = 0; return; }
    g_trackN = 0;
  }
  if (g_trackCap == 0) return;
  if (g_trackN >= g_trackCap) {
    // fix29 A组: 满后不再停记。隔点抽稀 (保留偶数下标: 起点与全程
    // 形状都在, 旧段分辨率减半), 腾出一半空间, 最近轨迹继续按原
    // 5 秒间隔记录; 长途多次抽稀后旧段越来越疏、近段始终最细。
    uint16_t w = 0;
    for (uint16_t r = 0; r < g_trackN; r += 2) g_track[w++] = g_track[r];
    g_trackN = w;
    if (g_trackN >= g_trackCap) {  // cap==1 等极端: 丢最旧点保最近
      memmove(&g_track[0], &g_track[1],
              (g_trackN - 1) * sizeof(TrackPt));
      g_trackN--;
    }
  }
  g_track[g_trackN].lat = lat;
  g_track[g_trackN].lon = lon;
  g_track[g_trackN].spd = spd;
  g_trackN++;
}

void trackClear() {
  g_trackN = 0;
  s_haveLastFix = false;
  s_savedHaveFix = false;  // A1: 新一趟, 保存的监听前锚点随之失效
  gpsClearJumpCand();      // fix29: 跳点候选随新一趟作废
}

// ---------------- DS18B20 (1-Wire 位 bang, IO2) ----------------
// P1-26 临界区说明 (只包单个位时隙, 不包整包 9 字节, 更不包 owReset):
// 1-Wire 位时序对中断抖动敏感: 中断若打断拉低/采样窗口会读错位, 故每个位时隙
// (约 60-70µs) 用 noInterrupts()/interrupts() 包住。最长关中断时间约 70µs 写 0 时隙
// (60+10) / 读时隙 (3+8+50)。
// 影响分析: I2S 音频 DMA 由硬件继续搬运, 不受 CPU 关中断影响; TWAI/CAN 有 64 帧
// 硬件接收 FIFO (500kbps 下约 8ms 缓冲); UART0 有 128 字节硬件 FIFO (9600 波特下
// 约 130ms 缓冲); FreeRTOS 时钟中断只是延迟触发、不会丢失。约 100µs 的延迟
// 不会丢帧。owReset() 不包临界区: 存在脉冲 60-240µs, 从端最迟 60µs 后才拉低、
// 最短维持 60µs, 即最早 75µs 后结束, 70µs 处采样仅余约 5µs 裕量 (D5 只改注释:
// 原"约 170µs"是用最长脉冲 240µs 减 70µs 算的, 未计最短脉冲与 15-60µs 起始延迟);
// 但包住 480+70+410≈960µs 得不偿失。
// 调用约束: 仅在任务上下文调用 (dsTask, 中断已开、无嵌套), 无中断内调用。
// H1 (审查): 开漏 + 直接电平翻转。原 pinMode() 每次走 gpio_config(), 位时隙内调 2 次,
// 写1的低电平与读位采样点会越过 15us 上限 -> 命令发不对/读回全 FF。(推断, 须上板验证)
static inline void owLow()  { gpio_set_level((gpio_num_t)DS_PIN, 0); }
static inline void owHigh() { gpio_set_level((gpio_num_t)DS_PIN, 1); }  // 释放总线, 靠外部上拉
static void owPinInit() {
  gpio_reset_pin((gpio_num_t)DS_PIN);
  gpio_set_direction((gpio_num_t)DS_PIN, GPIO_MODE_INPUT_OUTPUT_OD);
  gpio_set_level((gpio_num_t)DS_PIN, 1);
}

static void owWriteBit(bool b) {
  noInterrupts();
  owLow();
  if (b) { delayMicroseconds(6);  owHigh(); delayMicroseconds(64); }
  else   { delayMicroseconds(60); owHigh(); delayMicroseconds(10); }
  interrupts();
}
static bool owReadBit() {
  // H1: 拉低 3us -> 释放 -> 8us 后采样 (约 11us, 在 DS18B20 要求的 15us 内)
  noInterrupts();
  owLow();  delayMicroseconds(3);
  owHigh(); delayMicroseconds(8);
  bool b = gpio_get_level((gpio_num_t)DS_PIN);
  delayMicroseconds(50);
  interrupts();
  return b;
}
static void owWrite(uint8_t v) { for (int i = 0; i < 8; i++) owWriteBit((v >> i) & 1); }
static uint8_t owRead() {
  uint8_t v = 0;
  for (int i = 0; i < 8; i++) if (owReadBit()) v |= (1 << i);
  return v;
}
static bool owReset() {
  owLow();  delayMicroseconds(480);
  owHigh(); delayMicroseconds(70);
  bool present = !gpio_get_level((gpio_num_t)DS_PIN);
  delayMicroseconds(410);
  return present;
}

// DS18B20 Scratchpad CRC-8 (Dallas/Maxim, 多项式 0x31, 初值 0x00)。
// Scratchpad 共 9 字节: 字节 0-1 为温度, 字节 8 为前 8 字节的 CRC。
// 只有 CRC 通过的读数才是可信的; 0x0000 全零与 0x0550 上电默认值在 CRC 失效时必被挡下。
static uint8_t dsCrc8(const uint8_t* data, int len) {
  uint8_t crc = 0;
  for (int i = 0; i < len; i++) {
    uint8_t b = data[i];
    for (int j = 0; j < 8; j++) {
      uint8_t mix = (crc ^ b) & 0x01;
      crc >>= 1;
      if (mix) crc ^= 0x8C;
      b >>= 1;
    }
  }
  return crc;
}

static uint32_t s_dsConvStart = 0;
static bool s_dsConverting = false;

// TMP-3: DS18B20 故障原因码 (枚举见 sensors.h)。最近一次失败原因 +
// 分原因累计计数 (自上电累计, 成功不清除计数, 只把当前原因回 NONE)。
// 只记录原因, 不改温度读取时序与 CRC 逻辑。
static DsError s_dsLastErr = DS_ERR_NONE;
static uint32_t s_dsErrCnt[DS_ERR_N] = {};
static uint8_t s_dsFail = 0;  // DS18B20 连续失败计数 (F-3: 供诊断页 E1 行保持标记读; 计数逻辑仍在 dsTask 内, 本行只是提升作用域)
static void dsSetErr(DsError e) {
  s_dsLastErr = e;
  if (e != DS_ERR_NONE) s_dsErrCnt[e]++;
}
DsError dsLastError(void) { return s_dsLastErr; }
uint32_t dsErrorCount(DsError e) {
  return (e > DS_ERR_NONE && e < DS_ERR_N) ? s_dsErrCnt[e] : 0;
}
uint8_t dsFailCount(void) { return s_dsFail; }

void dsBegin() {
  owPinInit();  // H1
  if (owReset()) { owWrite(0xCC); owWrite(0x44); s_dsConverting = true; s_dsConvStart = millis(); }
}

void dsTask() {
  uint32_t now = millis();
  // 连续失败计数: 感应器拔掉/损坏/读数异常后清掉 cabinValid, 不再锁死旧值
  // (旧代码 cabinValid 只置真不置假, 一次误读 0°C 就永久锁死, 拔了感应器仍显 0°C)
  // (s_dsFail 已提升至文件作用域, 见 dsErrorCount 上方; 计数逻辑仍在此函数内)
  if (s_dsConverting) {
    if (now - s_dsConvStart >= 800) {
      bool ok = false;
      if (owReset()) {
        owWrite(0xCC); owWrite(0xBE);
        // 读满 9 字节 Scratchpad, 字节 8 为 CRC; 只接受 CRC 通过的读数
        uint8_t sp[9];
        for (int i = 0; i < 9; i++) sp[i] = owRead();
        // 全零检测: 总线短路时 9 字节全读 0x00, 其 CRC-8 也是 0x00 会"通过",
        // 须整包判全零 (不是只判温度字段), 否则合法的 0°C 会被误杀
        bool allZero = true;
        for (int i = 0; i < 9; i++) {
          if (sp[i] != 0x00) { allZero = false; break; }
        }
        if (dsCrc8(sp, 8) == sp[8] && !allZero) {
          int16_t raw = (int16_t)((sp[1] << 8) | sp[0]);
          // 0x0550 是上电复位值 (85°C), 拒收; 0x0000 是真实 0°C, CRC 通过且非全零即接受
          if (raw != 0x0550) {
            float t = raw / 16.0f;
            // P1-27: 范围门改为 DS18B20 满量程 -55~+125°C (原 t<85 会拒收真实高温,
            // 如夏天暴晒车内 >85°C); 只保留 0x0550 拒收作上电假值防护 (见上)
            if (t > -55 && t < 125) { g_vd.cabinTemp = t; g_vd.cabinValid = true; ok = true; }
            else dsSetErr(DS_ERR_OUT_OF_RANGE);  // TMP-3: 超量程
          } else dsSetErr(DS_ERR_POWER_ON);  // TMP-3: 0x0550 上电假值
        } else if (dsCrc8(sp, 8) != sp[8]) {
          dsSetErr(DS_ERR_CRC);  // TMP-3: CRC-8 失败
        } else {
          dsSetErr(DS_ERR_ALL_ZERO);  // TMP-3: CRC 通过但整包全零
        }
      } else {
        dsSetErr(DS_ERR_READ_NO_DEVICE);  // TMP-3: 读数时复位无应答
      }
      if (ok) { s_dsFail = 0; s_dsLastErr = DS_ERR_NONE; }  // TMP-3: 成功后原因回 NONE
      else if (++s_dsFail >= 3) { g_vd.cabinValid = false; s_dsFail = 0; }
      s_dsConverting = false;
    }
    return;
  }
  // 每 2 秒启动一次转换
  static uint32_t lastStart = 0;
  if (now - lastStart > 2000) {
    lastStart = now;
    if (owReset()) { owWrite(0xCC); owWrite(0x44); s_dsConverting = true; s_dsConvStart = now; }
    else { dsSetErr(DS_ERR_NO_DEVICE);  // TMP-3: 启动转换时复位无应答
           if (++s_dsFail >= 3) { g_vd.cabinValid = false; s_dsFail = 0; } }
  }
}

// Copyright (c) 2026 抖音搜索啊赛 (Douyin search Asai) / rossi9380 - Qashqai OBD Gauge (see NOTICE / LICENSE)
// ============================================================
// 逍客 OBD 仪表 - 二期合一固件（IDF 6.1 + 小智 v2.6.0）
// 板子: LCDWiki ES3N28P (ESP32-S3 N16R8, ILI9341 320x240, ES8311)
// 接线 (docs/接线图.md): CAN TX->IO14 RX->IO21 (3.3V/GND 走 IIC 口)
//   GPS TX->IO44(RXD0) RX->IO43(TXD0) (VCC/GND 走 IIC 口 3.3V); DS18B20 DQ->IO2
//   (2026-12-02 审查 P0-1：GPIO43=TX0、GPIO44=RX0，旧注释写反了)
//   换页按钮->IO3; 背光 IO45 PWM
// 12 页: 公路之王 / 机车风 / V-B 弧形/弧形新页/转速页/健康/GPS / GT7 GT3/Retro / 简表 / 小智 / 系统诊断 (fix10 删 HUD)// 串口 (USB CDC, 115200): CANLISTEN/CANNORMAL/CANLOG/CANEXPORT/CANLS/
//   CANSTATUS/CANMODE RAW|DEC/PAGE n/CLEARDTC/HELP
// 二期改动（相对阶段 5）：
//  - setup()/loop() 改为 FreeRTOS 任务 gaugeTask（小智主任务之外独立跑），
//    不改 main.cc（小智的 app_main）；板子启动时调 gaugeStartTask()。
//  - derivedTask 末尾调桥 Tick()（快照/报警/熄火行程总结/20s 回落，200ms 一次）。
//  - 每 loop 取桥的 pending 页（语音/MCP 切页跨任务经它）。
//  - PAGE 命令 0-11（9=简表页，10=小智页，11=诊断页；fix10 删 HUD 主页）。
// ============================================================
#include <Arduino.h>
#include "data.h"
#include "obd.h"
#include "canbus.h"
#include "sensors.h"
#include "store.h"
#include "ui.h"
#include "input.h"   // 单按钮 IO3 导航状态机
#include "rgbled.h"  // 背面 WS2812B RGB 灯联动
#include "gauge_bridge.h"  // 二期桥
#include "netfetch.h"  // 32 号报告: 联网取数任务 (天气 + 家里服务)
#include "clocksrc.h"  // fix21b: GPS/网络统一时钟
#include "deepsleep.h"  // fix23: 深度休眠 (熄火后睡, 按钮/CAN/定时唤醒)
#include "canbus.h"     // fix23: canbusLastFrameMs 活动判定
#include <sys/time.h>  // settimeofday 校准系统时钟
#include "heap_probe.h"  // B-14 临时测试打点（测试用，用后删除）
#include "gauge_task.h"  // 仪表任务/WDT 故障态标志声明

#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <esp_log.h>
#include <esp_task_wdt.h>  // fix22 gauge任务看门狗     // SHOT 传输期间 esp_log_level_set 屏蔽 ESP_LOG
#include <esp_err.h>       // esp_err_to_name (WDT 失败日志)
#include <ssid_manager.h>  // P2：WIFISAVE 命令保存 WiFi 凭据到 NVS
#include "audio.h"   // ES8311 暖车报警喇叭 (B13, 2026-12-05 数据审计修)

// B-14 临时测试打点（测试用，用后删除）：仪表任务句柄，供 heapProbe() 读栈高水位。
// 创建时由 gaugeStartTask() 回填（原传 nullptr，见 07-q6-q9-evidence.md §8.1）。
TaskHandle_t g_heapGaugeTaskHandle = nullptr;

// 仪表任务/WDT 故障态 (声明见 gauge_task.h)。创建失败时仪表任务没跑,
// Serial.begin() 与诊断页都在该任务里, 只能靠 ESP_LOGE + 本标志识别,
// 不能只打一行 Serial 就当报过警 (Serial 未 begin 时那行大概率丢失)。
volatile bool g_gaugeTaskCreateFailed = false;
volatile bool g_gaugeWdtSubscribed = false;
volatile int32_t g_gaugeWdtLastErr = 0;
volatile uint32_t g_gaugeWdtResetFailures = 0;

static uint32_t s_lastSerialCmdMs = 0;  // fix23: 串口命令活动 (推迟休眠)
void doClearDtc();  // 三重保险清码 (定义在下)
static const char* dtcNoCodeMsg();  // B9 三态文案 (定义见派生量段)
static BirthdaySaveStatus applyBirthday(uint8_t m, uint8_t d);  // A11/W3 生日写入回滚 (定义见派生量段)
static const char* birthdayFailMsg(BirthdaySaveStatus st, bool clearing);  // W3 生日失败文案 (定义见派生量段)

// 跨模块接口 (obdLastRpmOkMs 等) 由 obd.h / ui.h 声明

// ---------------- 串口命令 ----------------
static void printHelp() {
  Serial.println("[CMD] PAGE n        换页 (0-11, 9=简表页, 10=小智页, 11=诊断页)");
  Serial.println("[CMD] CANLISTEN     进 CAN 监听模式 (只收不发)");
  Serial.println("[CMD] CANNORMAL     回正常仪表模式");
  Serial.println("[CMD] CANLOG        开始/停止录制 (监听模式)");
  Serial.println("[CMD] CANEXPORT [名] 导出录制文件 (空=最新)");
  Serial.println("[CMD] CANLS         列出录制文件");
  Serial.println("[CMD] CANSTATUS     监听状态");
  Serial.println("[CMD] CANMODE RAW|DEC  原始帧/解码模式");
  Serial.println("[CMD] CLEARDTC      清故障码 (仅车速 0 + 熄火通电)");
  Serial.println("[CMD] SETBIRTHDAY 月 日 生日写入 NVS (如 SETBIRTHDAY 1 1; 0 0 清除)");
  Serial.println("[CMD] GETBIRTHDAY     读取已保存的生日 (只读, 不写 NVS)");
  Serial.println("[CMD] CLEANUP       手动清理存储 (用量≥15/16 时自动清理)");
  Serial.println("[CMD] SHOT          导出当前帧缓冲截图 (RGB565 320x240, 见 i3 ~/shot/shot.py)");
  Serial.println("[CMD] FBCRC [x y w h] 帧缓冲 CRC32 (整帧+四象限, 或指定区域)");
  Serial.println("[CMD] FULLFLUSH    强制整屏刷新 (诊断混页/黑块用)");
  Serial.println("[CMD] WIFICFG      用户主动进配网模式 (开配网 AP，手机连 Xiaozhi-XXXX 配网)");
  Serial.println("[CMD] WIFISAVE <SSID> <密码> 保存 WiFi 到 NVS (均不含空格，重启后自动连接)");
  Serial.println("[CMD] GPSSTAT       GPS 接收统计 (NMEA 句数/校验错/末句年龄/定位/卫星/时间)");
  Serial.println("[CMD] GPSRAW [秒]   限时转发原始 NMEA (默认 30 秒, 上限 120; GPSRAW 0 关闭)");
  Serial.println("[CMD] USBPROBE      发一行带序号/时间戳的探针 (R-03 诊断)");
  Serial.println("[CMD] USBSTAT       打印 USB TX/RX 诊断统计快照 (R-03 诊断)");
  Serial.println("[CMD] SLEEP [秒]    强制深度休眠 (默认30分定时唤醒; NOSLEEP 禁用自动睡; SLEEPSTAT 状态)");
  Serial.println("[CMD] HELP          本列表");
}

// ---------------- 帧缓冲截图 (SHOT) ----------------
// 把当前帧缓冲以原始 RGB565 经 USB CDC 一次性发出来，供 i3 ~/shot/shot.py 抓图转 PNG。
// 格式：
//   [SHOT] BEGIN w=320 h=240 len=153600 crc32=XXXXXXXX
//   <153600 字节原始 RGB565：每像素大端序，先高字节后低字节>
//   [SHOT] END
// 字节序：帧缓冲存 bswap16 后的 uint16_t，小端机上内存字节序即 [高,低]，
// 故直接按字节流发就是大端 RGB565；接收端 v=(b0<<8)|b1 即标准 RGB565 值。
// 注意（汇报必写）：这是帧缓冲内容，不是物理屏实拍。MADCTL/扫描方向等
// 面板级问题在截图里永远是正的，仍须用户实拍照片确认；截图只用于 UI 内容
// 迭代（字体/布局/颜色/缺字/弧线），不用等拍照。
// R-03：USB CDC 静置数分钟后重开会零输出，抓图脚本须在一次会话内发完、读完。
// 防插行：ESP_LOG（小智各任务的 I/W/E 行）与 Arduino Serial 共用同一路 USB CDC，
// 传输期间先 esp_log_level_set("*", NONE)，发完恢复 INFO；仪表任务自身的
// Serial 打印是同一任务顺序执行，不会插进二进制流。快照取自 uiTft() 的主帧
// 缓冲（不是 Sprite 离屏缓冲）；serialTask 在 gaugeTaskLoop 里先于 uiTask
// 执行，故快照是上一帧完整画完的内容，不会撕裂。
static uint32_t shotCrc32(const uint8_t* p, size_t len) {
  static uint32_t table[256];
  static bool init = false;
  if (!init) {
    for (uint32_t i = 0; i < 256; i++) {
      uint32_t c = i;
      for (int k = 0; k < 8; k++) c = (c & 1) ? (0xEDB88320u ^ (c >> 1)) : (c >> 1);
      table[i] = c;
    }
    init = true;
  }
  uint32_t crc = 0xFFFFFFFFu;
  for (size_t i = 0; i < len; i++) crc = table[(crc ^ p[i]) & 0xFF] ^ (crc >> 8);
  return crc ^ 0xFFFFFFFFu;
}

// ---------------- GPT 诊断：帧缓冲 CRC32 ----------------
// 整帧 + 四象限 + 任意区域 CRC，用于切页混页/黑块定因（不改显示逻辑）。
// 帧缓冲存 bswap16 后的 uint16_t；CRC 直接对内存字节算（指纹比较用，不解颜色）。
static uint32_t fbCrc32Update(uint32_t crc, const uint8_t* p, size_t len) {
  static uint32_t table[256];
  static bool init = false;
  if (!init) {
    for (uint32_t i = 0; i < 256; i++) {
      uint32_t c = i;
      for (int k = 0; k < 8; k++) c = (c & 1) ? (0xEDB88320u ^ (c >> 1)) : (c >> 1);
      table[i] = c;
    }
    init = true;
  }
  for (size_t i = 0; i < len; i++) crc = table[(crc ^ p[i]) & 0xFF] ^ (crc >> 8);
  return crc;
}

// 区域 CRC：逐行累加（区域非连续内存时按行算）。越界裁剪到屏内。
static uint32_t fbRegionCrc32(int x, int y, int w, int h) {
  const uint16_t* fb = uiTft().framebuffer();
  if (!fb) return 0;
  if (x < 0) { w += x; x = 0; }
  if (y < 0) { h += y; y = 0; }
  if (x + w > GAUGE_LCD_WIDTH) w = GAUGE_LCD_WIDTH - x;
  if (y + h > GAUGE_LCD_HEIGHT) h = GAUGE_LCD_HEIGHT - y;
  if (w <= 0 || h <= 0) return 0;
  uint32_t crc = 0xFFFFFFFFu;
  for (int yy = 0; yy < h; yy++) {
    const uint8_t* row = (const uint8_t*)(fb + (y + yy) * GAUGE_LCD_WIDTH + x);
    crc = fbCrc32Update(crc, row, (size_t)w * sizeof(uint16_t));
  }
  return crc ^ 0xFFFFFFFFu;
}

// FBCRC：无参打印整帧 + 四象限；FBCRC x y w h 打印指定区域。
static void doFbCrc(const char* arg) {
  int x = 0, y = 0, w = 0, h = 0;
  if (arg && sscanf(arg, "%d %d %d %d", &x, &y, &w, &h) == 4) {
    Serial.printf("[FBCRC] region x=%d y=%d w=%d h=%d crc32=%08X\n", x, y, w, h,
                  (unsigned)fbRegionCrc32(x, y, w, h));
    return;
  }
  Serial.printf("[FBCRC] full=%08X Q1(0,0,160,120)=%08X Q2(160,0,160,120)=%08X "
                "Q3(0,120,160,120)=%08X Q4(160,120,160,120)=%08X\n",
                (unsigned)fbRegionCrc32(0, 0, GAUGE_LCD_WIDTH, GAUGE_LCD_HEIGHT),
                (unsigned)fbRegionCrc32(0, 0, 160, 120),
                (unsigned)fbRegionCrc32(160, 0, 160, 120),
                (unsigned)fbRegionCrc32(0, 120, 160, 120),
                (unsigned)fbRegionCrc32(160, 120, 160, 120));
}

// FULLFLUSH：强制整屏刷新（GPT 诊断）。不改帧缓冲内容，只把脏区标全屏并推整帧
// 到 LCD，用于判断混页/黑块是脏区覆盖问题（刷后消失）还是帧缓冲内容问题（仍在）。
static void doFullFlush() {
  uiTft().debugForceFullFlush();
  Serial.println("[FULLFLUSH] done (full-screen dirty pushed)");
}

// ---------------- 帧缓冲截图 v3 (SHOT v3 单向流 + 最终确认，替代 v2 逐块 ACK) ----------------
// 背景：第一档（doShot 内 1024 字节块 + Serial.availableForWrite()）卡在编译——
// SHOT v3：单向流 + 帧尾 CRC32 + 一次最终确认（GPT P1，2026-12-08）。
// v2 的教训：逐块 ACK 在本机 USB CDC 上每块恰好晚到约 2000ms（28 块撞上
// 60 秒整体超时，中止于 seq=28）；shotWaitAck 里加 esp_usb_console_poll_interrupts()
// 重烧后毫无变化；GPT 纠正：没有足够证据证明 ROM CDC-ACM 的 OUT 端点必须
// 等 TX 完成才重装备，不能把该猜测当已确认根因；也不要把 ACK 超时放宽到
// 4000ms 来掩盖根因。v3 直接取消逐块 ACK，消除 2000ms 停等开销：
//   单向流：BEGIN → DATA 001～300（每块 512 字节，不等 ACK）→ END，主机
//   收完验整帧 CRC32 后只回一次最终确认；缺块由主机在最终响应里报告，
//   固件只重发缺的块 + END，最多 3 轮。
// 本工程 Serial 是自定义 ArduinoSerial 类（Arduino.h:165），没有 availableForWrite()，
// write() 走 fwrite(stdout) → IDF USB CDC 控制台，VFS cdcacm_write 恒返回请求长度，
// 从不报短写；flush() 在主机不读时可能长时间不返回。
// GPT 结论：不要强行补 availableForWrite()，也不要把 esp_usb_console_write_available()
// 的 bool 映射成字节数；“按 write() 返回值检测部分写入”在这条路径上无效。
// 改做独立 USB TX 任务 + 最终确认（本实现）。
//
// 架构：
//   - gaugeTask 只负责生成稳定的 SHOT 快照并提交发送请求，不等待 USB 发送。
//     收到 SHOT 命令时在 gaugeTask 内把 framebuffer 拷到 shot_snapshot
//     （153600 字节），置 busy，通知 usbTxTask。
//   - usbTxTask：单向流发送 BEGIN → 300 块 → END，然后等主机最终响应
//     （最终 ACK 或 NAK 缺块清单），按需重发缺块。即使 USB CDC 内部阻塞，
//     阻塞的也只是 usbTxTask，不是 gaugeTask（仪表照常跑，见检查 11）。
//   - 发送期间暂停其他 stdout 日志：ESP_LOG 由 esp_log_level_set(NONE) 屏蔽；
//     其他任务的 ArduinoSerial 输出由 arduino_compat.cc 的门控丢弃
//     （只放行 usbTxTask），防日志混入二进制数据。
//   - 统一 RX 解析器（GPT P1 设计修正）：serialReaderTask 是唯一 stdin 读者，
//     字节经 rxParserFeed() 分流——传输期进 SHOT 响应解析器（最终 ACK / NAK），
//     平时进命令解析器（整行进命令队列，serialTask 在 gaugeTask 内执行）。
//     v2 让 serialTask 在传输期停读是设计缺陷：ACK 正是在传输期到达，停读
//     等于把 ACK 挡在门外；且 usbTxTask 直接读 STDIN 与 serialTask 抢同一
//     输入流。v3 取消停读逻辑，不再有两个任务读同一输入流。
//   - 控制台行尾已由 ArduinoSerial::begin() 改为双向 LF：sdkconfig 默认 TX=CRLF、
//     RX=CR 会改写二进制（0x0A 扩成 0x0D 0x0A；入向 0x0D 改成 0x0A），
//     2026-12-07 第一次 SHOT 抓图多 9 字节、CRC 对不上就是 CRLF 扩写所致。
//     改 LF 后双向字节透明；文本日志仍以 \n 断行，工具不受影响。
//
// 协议 v3（小端格式，PC 端按小端解析；接收端 i3 ~/shot/shot.py v3）：
//   ShotBegin（23 字节）：magic[4]="SHOT"、version u16=3、width u16=320、
//     height u16=240、format u8=0（RGB565）、total_length u32=153600、
//     frame_crc32 u32、chunk_size u16=512、chunk_count u16=300。
//   Chunk（524 字节）：seq u16、offset u32、len u16（=512）、data[512]、
//     chunk_crc32 u32（只对 data 算 CRC32，与整帧同款 IEEE CRC32）。
//   END（文本行）："[SHOT] END v=3"；失败时 "[SHOT] ERR <原因> seq=<n>"。
//   最终 ACK（6 字节，PC→固件）：magic[2]="AK"、sequence u16=0xFFFF、
//     status u8（0=成功）、crc8 u8（= seq_lo ^ seq_hi ^ status）。
//   NAK（5 + 2×count 字节，PC→固件）：magic[2]="NK"、count u16（缺块数，
//     1..300）、seq[count] u16、crc8 u8（= count_lo ^ count_hi ^ 各 seq
//     字节异或）。固件收到 NAK 后只重发清单里的块 + END，最多 3 轮；3 轮
//     后仍不完整即中止报 ERR。
//   PC 必须支持重复块：同序号、同 offset、同 CRC 接受、不重复追加；
//   同序号但 CRC 不同报协议错误；固件只按顺序发 0–299，PC 按序号落位。
//
// 计数器（区分停滞位置；tx_requested 与 tx_accepted 必须分开统计，
//   每次传输结束打在 [SHOT] 汇总行）：
//     tx_requested：应用请求发送字节数（传给 fwrite 的字节）
//     tx_accepted：VFS 接受字节数（fwrite 返回的字节；本路径恒等于请求数，
//       若两者出现差值即说明底层行为与预期不符）
//     tx_flush_count：fflush 次数（每块 1 次 + BEGIN 1 次 + 每次 END 1 次）
//     tx_ack_bytes：已被主机确认的数据字节（最终 ACK 后 = 153600）
//     rx_bytes：收到的 SHOT 响应帧字节（最终 ACK 6 / NAK 5+2×count）
//     rx_crc_errors：响应帧校验失败次数（magic/CRC 不符，解析器丢弃）
//     rx_sequence_errors：NAK 报告的缺块总数（重发块数依据）
//   汇总行另带：nak_rounds（NAK 重发轮数）、final_ack_ms（END 发出到最终
//   ACK 到达的等待毫秒；v2 每块 2000ms 延迟的对照口径——v3 只剩这一次等待，
//   若它也到 2000ms 级，说明入向延迟仍在，但已不影响传输本身）。
//
// 技术边界（诚实口径）：只要底层 fwrite/flush 仍可能无限阻塞，就不能宣称
//   SHOT 发送任务具有真正的 5 秒硬超时；要实现硬超时须进一步改底层传输接口，
//   不是上层加计时器。本实现的 10 秒最终等待与 60 秒整体超时只约束
//   “等最终响应”这一段；若某次 fwrite/flush 本身在底层阻塞，usbTxTask 会停在
//   那里（仪表任务不受影响，见检查 11；恢复主机读取后传输继续，见检查 12）。
//   最终等待不掩盖根因：它不等逐块 ACK，超时只表示主机没回最终确认。
//   另：canWriteNow()（Arduino.h）只是 esp_usb_console_write_available() 的
//   bool 透传，不作可靠反压依据，本传输不依赖它。
// 快照取自 uiTft() 的主帧缓冲（不是 Sprite 离屏缓冲）；serialTask 在 gaugeTaskLoop
// 里先于 uiTask 执行，故快照是上一帧完整画完的内容，不会撕裂。
// 字节序：帧缓冲存 bswap16 后的 uint16_t，小端机上内存字节序即 [高,低]，
// 故直接按字节流发就是大端 RGB565；接收端 v=(b0<<8)|b1 即标准 RGB565 值。
// 注意（汇报必写）：这是帧缓冲内容，不是物理屏实拍。MADCTL/扫描方向等
// 面板级问题在截图里永远是正的，仍须实拍照片确认（但按 2026-12-08 用户新规则，
// 实拍只用于方向确认与“SHOT 正常但实屏异常”的对照，常规界面检查一律 SHOT 自看）。
// R-03：USB CDC 静置数分钟后重开会零输出，抓图脚本须在一次会话内发完、读完。
#define SHOT_W 320
#define SHOT_H 240
#define SHOT_LEN ((size_t)SHOT_W * SHOT_H * sizeof(uint16_t))  // 153600
#define SHOT_CHUNK_SIZE 512
#define SHOT_CHUNK_COUNT (SHOT_LEN / SHOT_CHUNK_SIZE)  // 300（整除，无尾块特例）
#define SHOT_VERSION 3
#define SHOT_FINAL_WAIT_MS 10000  // END 发出后等最终响应（ACK/NAK）的空闲超时
#define SHOT_MAX_NAK_ROUNDS 3     // NAK 重发最多轮数
#define SHOT_OVERALL_TIMEOUT_MS 60000  // 整次传输整体超时

// SHOT v3 共享状态（定义见 Arduino.h 的 extern 声明：g_shotTxActive / g_shotTxTask）。
volatile bool g_shotTxActive = false;
TaskHandle_t g_shotTxTask = nullptr;
static TaskHandle_t s_usbTxTaskHandle = nullptr;  // 与 g_shotTxTask 同一任务（通知用）
static uint8_t* s_shotSnapshot = nullptr;   // 153600 字节快照（首次分配后复用）
static bool s_shotSnapshotInPsram = false;  // 诊断用：快照是否在 PSRAM
static volatile bool s_shotBusy = false;    // 传输进行中（doShot 与 usbTxTask 之间）
static uint32_t s_shotFrameCrc = 0;         // 本次快照整帧 CRC32
static uint32_t s_shotReqMs = 0;            // 本次请求时刻（整体超时基准）
static const char* s_shotFailReason = nullptr;  // 本次失败原因（汇总行用）
static uint32_t s_shotNakRounds = 0;        // 本次 NAK 重发轮数（汇总行用）
static uint32_t s_shotFinalAckMs = 0;       // END 发出到最终 ACK 到达的等待毫秒

struct ShotCounters {
  uint32_t tx_requested;       // 应用请求发送字节数
  uint32_t tx_accepted;        // VFS 接受字节数（fwrite 返回）
  uint32_t tx_flush_count;     // fflush 次数
  uint32_t tx_ack_bytes;       // 已被主机确认的数据字节（最终 ACK 后 = 153600）
  uint32_t rx_bytes;           // 收到的 SHOT 响应帧字节
  uint32_t rx_crc_errors;      // 响应帧校验失败次数（magic/CRC 不符，解析器丢弃）
  uint32_t rx_sequence_errors;  // NAK 报告的缺块总数
};
static ShotCounters s_shotCounters = {};
// SHOT 响应队列丢弃累计 (xQueueSend 失败/队列未建): 不随 s_shotCounters
// 每轮清零, USBSTAT 以 qdrop 暴露。队列满丢 ACK 会让本轮等到超时,
// 丢 NAK 项会让重发清单缺块, 以前返回值被忽略、事后无从查起。
// 唯一写者是 serialReaderTask (rxParserFeed 路径), 读侧 USBSTAT 在
// gaugeTask; uint32 对齐读写在 ESP32 上原子, 不另加锁。
static volatile uint32_t s_shotRxQueueDropped = 0;

// ---------------- SHOT v3 统一 RX 解析器（GPT P1） ----------------
// serialReaderTask 是唯一 stdin 读者，字节经 rxParserFeed() 分流：
//   - 平时：逐字节攒命令航（64 字节行缓冲），'\n'/'\r' 结行 → 推 s_cmdLineQueue，
//     serialTask 在 gaugeTask 内取行执行。v2 让 serialTask 在传输期停读是设计
//     缺陷（ACK 正是在传输期到达）；v3 不停读，命令解析全程在线。
//   - 传输期（g_shotTxActive）：逐字节解析主机最终响应帧：
//       最终 ACK：'A' 'K' + seq u16 (=0xFFFF) + status u8 + crc8
//         （crc8 = seq_lo ^ seq_hi ^ status）。
//       NAK：'N' 'K' + count u16（1..300）+ count×seq u16 + crc8
//         （crc8 = count_lo ^ count_hi ^ 各 seq 字节异或）。
//     校验通过后推 s_shotRxQueue（NAK 展开成每 seq 一项）；校验失败逐字节
//     滑窗重同步。usbTxTask 不再直接读 STDIN，不与 serialTask 抢同一输入流。
//   - 迟到响应：传输结束后才到的 ACK/NAK 字节，行缓冲为空且以 "AK"/"NK" 开头
//     时同样按 SHOT 帧解析、校验后丢弃（不产生“未知命令”垃圾行）；行缓冲
//     非空时按普通行字节处理。命令航永不以 "AK"/"NK" 开头，故无误判。
//   - 模式切换时丢弃半帧/半行（与旧行为一致：传输期半行命令丢弃）。
struct ShotRxItem {
  uint8_t kind;   // 0=最终 ACK，1=NAK（重发该 seq）
  uint16_t seq;   // NAK 时为缺块序号；最终 ACK 时为 0xFFFF
};
static QueueHandle_t s_shotRxQueue = nullptr;  // 解析器 → usbTxTask（最终响应）
static QueueHandle_t s_cmdLineQueue = nullptr;  // 解析器 → serialTask（整行命令）

// 前向声明：小端读写 helper 定义在下方（SHOT 发送段，约 489 行）；解析器
// 在其之前使用 shotGetU16LE，先声明后定义。
static uint16_t shotGetU16LE(const uint8_t* p);

static void shotRxEmitFinalAck() {
  ShotRxItem it = {0, 0xFFFF};
  if (!s_shotRxQueue || xQueueSend(s_shotRxQueue, &it, 0) != pdTRUE)
    s_shotRxQueueDropped = s_shotRxQueueDropped + 1;
}
static void shotRxEmitNak(uint16_t seq) {
  ShotRxItem it = {1, seq};
  if (!s_shotRxQueue || xQueueSend(s_shotRxQueue, &it, 0) != pdTRUE)
    s_shotRxQueueDropped = s_shotRxQueueDropped + 1;
}

// SHOT 响应帧解析状态机（在 serialReaderTask 内逐字节驱动）。
enum ShotRxState : uint8_t {
  SHOT_RX_MAGIC0,  // 等 'A' 或 'N'
  SHOT_RX_MAGIC1,  // 等 'K'
  SHOT_RX_FIXED,   // 最终 ACK：等 seq(2) + status(1) + crc8(1) = 4 字节
  SHOT_RX_COUNT,   // NAK：等 count(2)
  SHOT_RX_SEQS,    // NAK：等 count×seq(2)
  SHOT_RX_CRC      // NAK：等 crc8(1)
};
static ShotRxState s_shotRxState = SHOT_RX_MAGIC0;
static uint8_t s_shotRxBuf[2 + 2 + 2 * SHOT_CHUNK_COUNT + 1];  // 最长 NAK 帧 605 字节
static size_t s_shotRxLen = 0;    // 已收字节数
static size_t s_shotRxNeed = 0;   // 本状态还需字节数（FIXED/COUNT/SEQS 用）
static uint16_t s_shotRxCount = 0;  // NAK 缺块数

static void shotRxReset() {
  s_shotRxState = SHOT_RX_MAGIC0;
  s_shotRxLen = 0;
  s_shotRxNeed = 0;
  s_shotRxCount = 0;
}

// 校验并分发一帧已收满的 SHOT 响应帧。返回 true=已消费（有效帧）。
static bool shotRxDispatchFrame() {
  // s_shotRxBuf[0..1] = magic；其余按帧类型解析。
  if (s_shotRxBuf[0] == 'A') {
    // 最终 ACK：seq(2) + status(1) + crc8(1)，共 6 字节。
    uint16_t seq = shotGetU16LE(s_shotRxBuf + 2);
    uint8_t status = s_shotRxBuf[4];
    uint8_t ck = s_shotRxBuf[5];
    if (seq != 0xFFFF || status != 0 ||
        ck != (uint8_t)(s_shotRxBuf[2] ^ s_shotRxBuf[3] ^ status)) {
      s_shotCounters.rx_crc_errors++;
      return false;
    }
    s_shotCounters.rx_bytes += 6;
    shotRxEmitFinalAck();
    return true;
  }
  // NAK：count(2) + count×seq(2) + crc8(1)。
  uint16_t count = shotGetU16LE(s_shotRxBuf + 2);
  if (count == 0 || count > SHOT_CHUNK_COUNT) {
    s_shotCounters.rx_crc_errors++;
    return false;
  }
  uint8_t ck = (uint8_t)(s_shotRxBuf[2] ^ s_shotRxBuf[3]);
  for (uint16_t i = 0; i < count; i++) {
    uint16_t seq = shotGetU16LE(s_shotRxBuf + 4 + (size_t)i * 2);
    if (seq >= SHOT_CHUNK_COUNT) {
      s_shotCounters.rx_crc_errors++;
      return false;
    }
    ck = (uint8_t)(ck ^ s_shotRxBuf[4 + (size_t)i * 2] ^ s_shotRxBuf[5 + (size_t)i * 2]);
  }
  if (ck != s_shotRxBuf[4 + (size_t)count * 2]) {
    s_shotCounters.rx_crc_errors++;
    return false;
  }
  s_shotCounters.rx_bytes += (uint32_t)(5 + (size_t)count * 2);
  s_shotCounters.rx_sequence_errors += count;
  for (uint16_t i = 0; i < count; i++) {
    shotRxEmitNak(shotGetU16LE(s_shotRxBuf + 4 + (size_t)i * 2));
  }
  return true;
}

// SHOT 响应帧逐字节输入（传输期由 rxParserFeed 调；行缓冲为空时迟到响应也走这里）。
static void shotRxFeed(uint8_t b) {
  switch (s_shotRxState) {
    case SHOT_RX_MAGIC0:
      if (b == 'A' || b == 'N') {
        s_shotRxBuf[0] = b;
        s_shotRxLen = 1;
        s_shotRxState = SHOT_RX_MAGIC1;
      }
      // 其他字节丢弃（滑窗重同步：等下一帧 magic）。
      break;
    case SHOT_RX_MAGIC1:
      if (b == 'K') {
        s_shotRxBuf[1] = b;
        s_shotRxLen = 2;
        if (s_shotRxBuf[0] == 'A') {
          s_shotRxNeed = 4;  // seq(2) + status(1) + crc8(1)
          s_shotRxState = SHOT_RX_FIXED;
        } else {
          s_shotRxNeed = 2;  // count(2)
          s_shotRxState = SHOT_RX_COUNT;
        }
      } else if (b == 'A' || b == 'N') {
        // 本字节可能是下一帧 magic 首字节，重新同步。
        s_shotRxBuf[0] = b;
        s_shotRxLen = 1;
        // 保持 SHOT_RX_MAGIC1
      } else {
        shotRxReset();
      }
      break;
    case SHOT_RX_FIXED:
      s_shotRxBuf[s_shotRxLen++] = b;
      if (s_shotRxLen >= 2 + s_shotRxNeed) {
        shotRxDispatchFrame();  // 失败也复位（坏帧丢弃，滑窗等下一帧）
        shotRxReset();
      }
      break;
    case SHOT_RX_COUNT:
      s_shotRxBuf[s_shotRxLen++] = b;
      if (s_shotRxLen >= 2 + s_shotRxNeed) {
        s_shotRxCount = shotGetU16LE(s_shotRxBuf + 2);
        if (s_shotRxCount == 0 || s_shotRxCount > SHOT_CHUNK_COUNT) {
          s_shotCounters.rx_crc_errors++;
          shotRxReset();
        } else {
          s_shotRxNeed = (size_t)s_shotRxCount * 2;
          s_shotRxState = SHOT_RX_SEQS;
        }
      }
      break;
    case SHOT_RX_SEQS:
      s_shotRxBuf[s_shotRxLen++] = b;
      if (s_shotRxLen >= 4 + s_shotRxNeed) {
        s_shotRxNeed = 1;  // crc8(1)
        s_shotRxState = SHOT_RX_CRC;
      }
      break;
    case SHOT_RX_CRC:
      s_shotRxBuf[s_shotRxLen++] = b;
      shotRxDispatchFrame();
      shotRxReset();
      break;
  }
}

// 命令行解析状态（行缓冲 64 字节，与旧 serialTask 同款上限）。
static char s_rxLineBuf[64];
static size_t s_rxLineLen = 0;

static void rxLineReset() {
  s_rxLineLen = 0;
}

// 统一 RX 入口：serialReaderTask 收到每个字节即调。唯一 stdin 消费点。
void rxParserFeed(uint8_t b) {
  usbDiagAdd(&g_usbDiagStats.rx_parsed_bytes, 1);  // R-03 诊断
  if (g_shotTxActive) {
    // 传输期：一切入向字节都是 SHOT 响应帧；半行命令丢弃。
    if (s_rxLineLen != 0) rxLineReset();
    usbDiagAdd(&g_usbDiagStats.rx_shot_bytes, 1);  // R-03 诊断
    shotRxFeed(b);
    return;
  }
  // 平时：若正在收迟到 SHOT 帧，继续喂帧解析；否则看行首字节。
  if (s_shotRxState != SHOT_RX_MAGIC0) {
    usbDiagAdd(&g_usbDiagStats.rx_shot_bytes, 1);  // R-03 诊断
    shotRxFeed(b);
    return;
  }
  if (s_rxLineLen == 0 && (b == 'A' || b == 'N')) {
    // 行首 'A'/'N'：可能是迟到 SHOT 响应帧头（命令航永不以 "AK"/"NK" 开头）。
    // 若下一字节不是 'K'，帧解析会自动复位并丢弃该字节，行解析继续。
    usbDiagAdd(&g_usbDiagStats.rx_shot_bytes, 1);  // R-03 诊断
    shotRxFeed(b);
    return;
  }
  // 行解析：与旧 serialTask 同款语义（'\n'/'\r' 结行，超长截断）。
  if (b == '\n' || b == '\r') {
    if (s_rxLineLen == 0) return;
    s_rxLineBuf[s_rxLineLen] = 0;
    if (s_cmdLineQueue) {
      char line[64];
      size_t n = s_rxLineLen < sizeof(line) - 1 ? s_rxLineLen : sizeof(line) - 1;
      memcpy(line, s_rxLineBuf, n);
      line[n] = 0;
      // R-03 诊断：只计成功入队的命令行（满时丢弃的不计；返回值原先被忽略，
      // 现在只用于统计，不改行为）。
      if (xQueueSend(s_cmdLineQueue, line, 0) == pdTRUE) {
        usbDiagAdd(&g_usbDiagStats.rx_cmd_lines, 1);
      }
    }
    rxLineReset();
    return;
  }
  if (s_rxLineLen < sizeof(s_rxLineBuf) - 1) {
    s_rxLineBuf[s_rxLineLen++] = (char)b;
  }
  // 超长行：丢弃多余字节（旧行为：n < sizeof(line)-1 才收）。
}

static void shotPutU16LE(uint8_t* p, uint16_t v) {
  p[0] = (uint8_t)v;
  p[1] = (uint8_t)(v >> 8);
}
static void shotPutU32LE(uint8_t* p, uint32_t v) {
  p[0] = (uint8_t)v;
  p[1] = (uint8_t)(v >> 8);
  p[2] = (uint8_t)(v >> 16);
  p[3] = (uint8_t)(v >> 24);
}
static uint16_t shotGetU16LE(const uint8_t* p) {
  return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}

// 发一块 DATA 帧（524 字节：头 8 + 数据 512 + 尾 4），不等确认。
// 返回实际写出字节（fwrite 返回；本路径恒等于 524）。
static size_t shotSendChunk(uint16_t seq) {
  size_t off = (size_t)seq * SHOT_CHUNK_SIZE;
  uint8_t hdr[8];
  shotPutU16LE(hdr, seq);
  shotPutU32LE(hdr + 2, (uint32_t)off);
  shotPutU16LE(hdr + 6, SHOT_CHUNK_SIZE);
  uint32_t chunkCrc = shotCrc32(s_shotSnapshot + off, SHOT_CHUNK_SIZE);
  uint8_t tail[4];
  shotPutU32LE(tail, chunkCrc);
  size_t w1 = Serial.write(hdr, sizeof(hdr));
  size_t w2 = Serial.write(s_shotSnapshot + off, SHOT_CHUNK_SIZE);
  size_t w3 = Serial.write(tail, sizeof(tail));
  s_shotCounters.tx_requested += sizeof(hdr) + SHOT_CHUNK_SIZE + sizeof(tail);
  s_shotCounters.tx_accepted += w1 + w2 + w3;
  fflush(stdout);
  usbDiagAdd(&g_usbDiagStats.tx_flush_calls, 1);  // R-03 诊断
  s_shotCounters.tx_flush_count++;
  return w1 + w2 + w3;
}

// 等最终响应：从 s_shotRxQueue 取项。
// 返回值：0=最终 ACK（完成）；1=收到 NAK（outSeqs/outCount 填重发清单，
//   300ms 静默后认为清单收齐）；2=整体超时；3=10 秒空闲超时（无任何响应项）。
// waitMsOut：END 发出到收到首个响应项的毫秒（最终 ACK 时即 final_ack_ms）。
static int shotWaitFinal(uint16_t* outSeqs, size_t maxSeqs, size_t* outCount,
                         uint32_t overallDeadlineMs, uint32_t* waitMsOut) {
  uint32_t waitStart = millis();
  uint32_t firstItemMs = 0;
  uint32_t lastItemMs = 0;
  size_t n = 0;
  *outCount = 0;
  for (;;) {
    uint32_t now = millis();
    if ((int32_t)(now - overallDeadlineMs) >= 0) return 2;
    if (firstItemMs == 0 && (now - waitStart) >= SHOT_FINAL_WAIT_MS) return 3;
    if (firstItemMs != 0 && n > 0 && (now - lastItemMs) >= 300) {
      // NAK 清单收齐（300ms 内无新项）。
      *outCount = n;
      return 1;
    }
    ShotRxItem it;
    if (xQueueReceive(s_shotRxQueue, &it, pdMS_TO_TICKS(10)) == pdTRUE) {
      if (firstItemMs == 0) {
        firstItemMs = millis();
        if (waitMsOut) *waitMsOut = firstItemMs - waitStart;
      }
      lastItemMs = millis();
      if (it.kind == 0) return 0;  // 最终 ACK
      if (n < maxSeqs) outSeqs[n++] = it.seq;  // NAK 项
    }
  }
}

// usbTxTask 的一次传输（SHOT v3）：单向流 BEGIN → 300 块 → END → 等最终响应
// （NAK 重发，最多 3 轮）→ 汇总。只在本任务内阻塞（fwrite/flush 可能在主机
// 不读时阻塞），仪表任务不受影响。
static void shotTxRun() {
  // 防御：doShot 置标志与旧传输收尾清标志之间有微秒级竞态窗口
  // （旧收尾可能清掉新传输刚置的标志）；本任务在发首字节前重申标志，
  // 保证整个二进制流期间门控关闭。新传输总是在旧收尾完成后才开始跑，
  // 故重申不会被旧收尾覆盖。
  s_shotBusy = true;
  g_shotTxActive = true;
  // 沉降 10ms：doShot 置 ESP_LOG NONE 前已在途的一行 ESP_LOG（门控管不到
  // ESP_LOG，只管 Serial）可能还在写；等它写完再发首字节，避免残行与
  // BEGIN 拼在一起。2026-12-08 漏流根因是 heapProbe 直写 stdout（已改走
  // Serial），此处只防边界竞态。
  vTaskDelay(pdMS_TO_TICKS(10));
  const uint32_t frameCrc = s_shotFrameCrc;
  const uint32_t overallDeadlineMs = s_shotReqMs + SHOT_OVERALL_TIMEOUT_MS;
  bool ok = false;
  s_shotFailReason = nullptr;
  s_shotNakRounds = 0;
  s_shotFinalAckMs = 0;
  // 排空上轮残留的响应项（迟到 ACK/NAK 不得污染本轮）。
  if (s_shotRxQueue) {
    ShotRxItem drain;
    while (xQueueReceive(s_shotRxQueue, &drain, 0) == pdTRUE) {
    }
  }

  // BEGIN：23 字节二进制头（小端）。
  uint8_t begin[23];
  memcpy(begin, "SHOT", 4);
  shotPutU16LE(begin + 4, SHOT_VERSION);
  shotPutU16LE(begin + 6, SHOT_W);
  shotPutU16LE(begin + 8, SHOT_H);
  begin[10] = 0;  // format: 0 = RGB565
  shotPutU32LE(begin + 11, (uint32_t)SHOT_LEN);
  shotPutU32LE(begin + 15, frameCrc);
  shotPutU16LE(begin + 19, SHOT_CHUNK_SIZE);
  shotPutU16LE(begin + 21, (uint16_t)SHOT_CHUNK_COUNT);
  size_t w = Serial.write(begin, sizeof(begin));
  s_shotCounters.tx_requested += sizeof(begin);
  s_shotCounters.tx_accepted += w;
  fflush(stdout);  // BEGIN 立即推出 stdio 缓冲，主机尽快看到
  usbDiagAdd(&g_usbDiagStats.tx_flush_calls, 1);  // R-03 诊断
  s_shotCounters.tx_flush_count++;

  // DATA：单向流发 300 块，不等 ACK（v3 取消逐块 ACK，消除 2000ms 停等）。
  for (uint16_t seq = 0; seq < SHOT_CHUNK_COUNT; seq++) {
    shotSendChunk(seq);
  }

  // END + 等最终响应：最终 ACK 即完成；NAK 则重发清单里的块 + END，最多 3 轮。
  // END 行先于最终确认发出——主机靠 END 知道流已结束，再验整帧 CRC 回确认。
  for (;;) {
    Serial.println();
    Serial.println("[SHOT] END v=3");
    fflush(stdout);
    usbDiagAdd(&g_usbDiagStats.tx_flush_calls, 1);  // R-03 诊断
    s_shotCounters.tx_flush_count++;
    uint16_t nakSeqs[SHOT_CHUNK_COUNT];
    size_t nakCount = 0;
    uint32_t waitMs = 0;
    int r = shotWaitFinal(nakSeqs, SHOT_CHUNK_COUNT, &nakCount, overallDeadlineMs, &waitMs);
    if (r == 0) {
      s_shotCounters.tx_ack_bytes = (uint32_t)SHOT_LEN;
      s_shotFinalAckMs = waitMs;
      ok = true;
      break;
    }
    if (r == 1 && s_shotNakRounds < SHOT_MAX_NAK_ROUNDS) {
      s_shotNakRounds++;
      for (size_t i = 0; i < nakCount; i++) {
        shotSendChunk(nakSeqs[i]);  // 主机按序号去重，同块重发无害
      }
      continue;  // 再发 END，等下一轮响应
    }
    ok = false;
    if (r == 2) s_shotFailReason = "overall timeout";
    else if (r == 3) s_shotFailReason = "final response timeout";
    else s_shotFailReason = "nak rounds exhausted";
    break;
  }

  if (!ok) {
    Serial.println();
    Serial.printf("[SHOT] ERR %s seq=%u\n", s_shotFailReason ? s_shotFailReason : "?",
                  (unsigned)0);
  }
  // 汇总：计数器区分停滞位置（requested/accepted 分开；ack_bytes 是主机已确认的）。
  // nak_rounds / final_ack_ms 是 v3 新增口径（v2 每块 2000ms 延迟的对照：v3 只剩
  // 这一次最终等待，若它也到 2000ms 级，说明入向延迟仍在，但已不影响传输本身）。
  Serial.printf("[SHOT] %s sent=%u acked=%u req=%u acc=%u flush=%u rx=%u "
                "rx_crc_err=%u rx_seq_err=%u crc32=%08X snap=%s nak_rounds=%u final_ack_ms=%u\n",
                ok ? "done" : "aborted",
                (unsigned)s_shotCounters.tx_accepted,
                (unsigned)s_shotCounters.tx_ack_bytes,
                (unsigned)s_shotCounters.tx_requested,
                (unsigned)s_shotCounters.tx_accepted,
                (unsigned)s_shotCounters.tx_flush_count,
                (unsigned)s_shotCounters.rx_bytes,
                (unsigned)s_shotCounters.rx_crc_errors,
                (unsigned)s_shotCounters.rx_sequence_errors,
                (unsigned)frameCrc,
                s_shotSnapshotInPsram ? "psram" : "internal",
                (unsigned)s_shotNakRounds, (unsigned)s_shotFinalAckMs);
  fflush(stdout);
  usbDiagAdd(&g_usbDiagStats.tx_flush_calls, 1);  // R-03 诊断
  esp_log_level_set("*", ESP_LOG_INFO);  // 恢复默认 INFO（见 sdkconfig）
  s_shotBusy = false;
  g_shotTxActive = false;  // 最后清标志：此后其他任务的 Serial 输出恢复正常
}

// 独立 USB 发送任务：平时阻塞在任务通知上，只负责 SHOT v3 的二进制发送与最终响应等待。
static void usbTxTask(void* arg) {
  (void)arg;
  for (;;) {
    ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
    shotTxRun();
  }
}

static void doShot() {
  if (s_shotBusy) {
    // 传输进行中：此行会被 Serial 门控丢弃（防混入二进制流），主机侧等 BEGIN
    // 超时即知“可能有另一路传输在进行”，重试即可。
    Serial.println("[SHOT] ERR busy");
    return;
  }
  if (!s_usbTxTaskHandle) {
    Serial.println("[SHOT] ERR no tx task");
    return;
  }
  const uint16_t* fb = uiTft().framebuffer();
  if (!fb) {
    Serial.println("[SHOT] ERR no framebuffer");
    return;
  }
  // 快照内存：首次分配，之后复用。PSRAM 优先；PSRAM 不足时先查内部剩余 RAM，
  // 够（153600 + 8K 余量）才在内部 RAM 分配；不够直接报错，绝不盲目再分配
  // 153600 字节（内部 RAM 满额分配会饿死其他任务）。
  if (!s_shotSnapshot) {
    s_shotSnapshot = (uint8_t*)heap_caps_malloc(SHOT_LEN, MALLOC_CAP_SPIRAM);
    if (s_shotSnapshot) s_shotSnapshotInPsram = true;
    if (!s_shotSnapshot) {
      size_t freeInternal = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
      if (freeInternal >= SHOT_LEN + 8192) {
        s_shotSnapshot = (uint8_t*)heap_caps_malloc(SHOT_LEN, MALLOC_CAP_INTERNAL);
      }
    }
    if (!s_shotSnapshot) {
      Serial.println("[SHOT] ERR no memory for snapshot");
      return;
    }
  }
  // 拷贝快照（gaugeTask 内，serialTask 先于 uiTask 执行，快照是上一帧完整内容）。
  memcpy(s_shotSnapshot, fb, SHOT_LEN);
  s_shotFrameCrc = shotCrc32(s_shotSnapshot, SHOT_LEN);
  memset(&s_shotCounters, 0, sizeof(s_shotCounters));
  s_shotReqMs = millis();
  s_shotFailReason = nullptr;
  s_shotBusy = true;
  g_shotTxActive = true;  // 先置标志，再通知发送任务（门控与串口读保护立即生效）
  esp_log_level_set("*", ESP_LOG_NONE);  // 传输期间禁 ESP_LOG，防其他任务日志插行
  xTaskNotifyGive(s_usbTxTaskHandle);
}

// ---------------- USB CDC 诊断（R-03 第一阶段，GPT 第六节第二步） ----------------
// USBPROBE：发一行带递增序号/时间戳的短行（主机用 pyserial 按单调时钟收，
// 序号断了即 TX 在该段停过）。注意：探针本身走 TX；TX 已死时主机收不到探针，
// 这本身就是诊断信号（探针已发计数仍在增长，见 USBSTAT）。
// USBSTAT：打印一次统计快照。快照逐字段原子读；VFS/缓冲/IN 端点层在 IDF/ROM
// 内部、本工程不改 components/ 且无源码，如实标 n/a，不伪造。
// 统计更新不依赖 TX：计数器在写/读/解析路径上直接累加，TX 死时仍在增长；
// 取回靠 i3 侧定期轮询 USBSTAT 并记日志（TX 死前最后一次快照即复现证据），
// 或复位前由其他通道读。不要在统计函数里 printf（防递归）。
static uint32_t s_usbProbeSeq = 0;
static void doUsbProbe() {
  s_usbProbeSeq++;
  usbDiagAdd(&g_usbDiagStats.usbprobe_sent, 1);
  usbDiagSet(&g_usbDiagStats.usbprobe_last_ms, millis());
  Serial.printf("USBPROBE,seq=%04lu,ms=%lu\n", (unsigned long)s_usbProbeSeq,
                (unsigned long)millis());
}

static void doUsbStat() {
  UsbDiagStats s;
  usbDiagSnapshot(&s);
  uint32_t now = millis();
  uint32_t txGap = s.app_tx_requested_bytes - s.app_tx_accepted_bytes;
  uint32_t zeroStreakMs = s.rx_zero_streak == 0
      ? 0 : (now - s.rx_zero_streak_start_ms);
  Serial.println("[USBSTAT] R-03 USB CDC 诊断快照 (只观测, 不改底层)");
  Serial.printf("[USBSTAT] uptime_ms=%lu tx_avail_now=%d\n",
                (unsigned long)now, Serial.canWriteNow() ? 1 : 0);
  Serial.printf("[USBSTAT] app_tx: calls=%lu dropped_calls=%lu requested=%lu "
                "accepted=%lu gap=%lu dropped_bytes=%lu\n",
                (unsigned long)s.app_tx_calls,
                (unsigned long)s.app_tx_dropped_calls,
                (unsigned long)s.app_tx_requested_bytes,
                (unsigned long)s.app_tx_accepted_bytes,
                (unsigned long)txGap,
                (unsigned long)s.app_tx_dropped_bytes);
  Serial.printf("[USBSTAT] flush: explicit_fflush_calls=%lu\n",
                (unsigned long)s.tx_flush_calls);
  Serial.printf("[USBSTAT] rx: read_calls=%lu bytes=%lu zero=%lu errors=%lu "
                "last_errno=%lu zero_streak=%lu zero_streak_ms=%lu last_byte_ms=%lu\n",
                (unsigned long)s.rx_read_calls,
                (unsigned long)s.rx_bytes,
                (unsigned long)s.rx_zero_count,
                (unsigned long)s.rx_error_count,
                (unsigned long)s.rx_last_errno,
                (unsigned long)s.rx_zero_streak,
                (unsigned long)zeroStreakMs,
                (unsigned long)s.rx_last_byte_ms);
  Serial.printf("[USBSTAT] parse: parsed_bytes=%lu cmd_lines=%lu shot_bytes=%lu\n",
                (unsigned long)s.rx_parsed_bytes,
                (unsigned long)s.rx_cmd_lines,
                (unsigned long)s.rx_shot_bytes);
  Serial.printf("[USBSTAT] probe: sent=%lu last_ms=%lu\n",
                (unsigned long)s.usbprobe_sent,
                (unsigned long)s.usbprobe_last_ms);
  Serial.printf("[USBSTAT] shot: req=%lu acc=%lu flush=%lu acked=%lu rx=%lu "
                "qdrop=%lu\n",
                (unsigned long)s_shotCounters.tx_requested,
                (unsigned long)s_shotCounters.tx_accepted,
                (unsigned long)s_shotCounters.tx_flush_count,
                (unsigned long)s_shotCounters.tx_ack_bytes,
                (unsigned long)s_shotCounters.rx_bytes,
                (unsigned long)s_shotRxQueueDropped);
  Serial.printf("[USBSTAT] gauge: task_create_failed=%d wdt_subscribed=%d "
                "wdt_last_err=%ld wdt_reset_failures=%lu\n",
                g_gaugeTaskCreateFailed ? 1 : 0,
                g_gaugeWdtSubscribed ? 1 : 0,
                (long)g_gaugeWdtLastErr,
                (unsigned long)g_gaugeWdtResetFailures);
  Serial.println("[USBSTAT] vfs_cdcacm_write: n/a (IDF components/vfs 内部, 本工程不改)");
  Serial.println("[USBSTAT] console_buf_accepted: n/a (esp_usb_console_write_buf 内部, 无公开计数)");
  Serial.println("[USBSTAT] usb_in_submit/complete: n/a (ROM CDC 内部, 无源码, 须主机 USB 抓包)");
  Serial.println("[USBSTAT] end");
}

static void serialTask() {
  // SHOT v3 统一 RX 解析器（GPT P1）：命令航由 rxParserFeed() 在 serialReaderTask
  // 内攒好、整行推入 s_cmdLineQueue；本任务只取行执行，不再直接读 STDIN，
  // 传输期也不停读（分流在解析器，不在消费侧；v2 的停读是设计缺陷，ACK 正是
  // 在传输期到达）。命令分发逻辑与 v2 完全相同。
  if (!s_cmdLineQueue) return;
  char line[64];
  while (xQueueReceive(s_cmdLineQueue, line, 0) == pdTRUE) {
      s_lastSerialCmdMs = millis();  // fix23: 串口活动推迟自动休眠
      if (!strncasecmp(line, "PAGE ", 5)) {
        int p = atoi(line + 5);
        if (p >= 0 && p < PAGE_COUNT) {
          if (p == PAGE_XIAOZHI) uiEnterXiaozhiPage();  // 二期: 串口进小智页须记当前仪表页, 退出时回该页
          else uiSetPage((uint8_t)p);
          storeSavePage((uint8_t)p);
          Serial.printf("[CMD] 切到第 %d 页\n", p + 1);
        }
      } else if (!strcasecmp(line, "CANLISTEN")) {
        canListenBegin();
        g_mode = MODE_CAN_LISTEN;
        Serial.println("[CMD] 已进 CAN 监听模式 (只收不发)");
      } else if (!strcasecmp(line, "CANNORMAL")) {
        canListenEnd();
        g_mode = MODE_NORMAL;
        Serial.println("[CMD] 已回正常仪表模式");
      } else if (!strcasecmp(line, "CANLOG")) {
        if (g_mode == MODE_CAN_LISTEN) canToggleRecord();
        else Serial.println("[CMD] 先 CANLISTEN 再录制");
      } else if (!strncasecmp(line, "CANEXPORT", 9)) {
        const char* arg = line + 9;
        while (*arg == ' ') arg++;
        canExportLog(*arg ? arg : nullptr);
      } else if (!strcasecmp(line, "CANLS")) {
        canListLogs();
      } else if (!strcasecmp(line, "CANSTATUS")) {
        canStatus();
      } else if (!strncasecmp(line, "CANMODE ", 8)) {
        const char* arg = line + 8;
        if (!strcasecmp(arg, "RAW")) { canbusSetRawMode(true); Serial.println("[CMD] RAW 原始帧"); }
        else if (!strcasecmp(arg, "DEC")) { canbusSetRawMode(false); Serial.println("[CMD] DEC 解码"); }
        else Serial.println("[CMD] CANMODE RAW|DEC");
      } else if (!strcasecmp(line, "CLEARDTC")) {
        doClearDtc();
      } else if (!strcasecmp(line, "CLEANUP")) {
        storageCleanupForce();
      } else if (!strncasecmp(line, "SETBIRTHDAY ", 12)) {
        // P2-46: 生日写入入口 (串口命令, 不硬编码进源码); 默认 0=未设置
        int m = 0, d = 0;
        if (sscanf(line + 12, "%d %d", &m, &d) == 2) {
          static const uint8_t dimB[12] = {31,29,31,30,31,30,31,31,30,31,30,31};
          if (m == 0 && d == 0) {
            // W3: 按 applyBirthday 返回的状态打不同文案; RESTORE_FAILED 时明说
            // NVS 状态可能异常 (旧值未确认保留), 不再笼统说"读回不一致"。
            BirthdaySaveStatus st = applyBirthday(0, 0);
            if (st == BirthdaySaveStatus::OK) Serial.println("[CMD] 生日已清除 (未设置)");
            else Serial.println(birthdayFailMsg(st, true));
          } else if (m >= 1 && m <= 12 && d >= 1 && d <= dimB[m - 1]) {
            BirthdaySaveStatus st = applyBirthday((uint8_t)m, (uint8_t)d);
            if (st == BirthdaySaveStatus::OK)
              Serial.printf("[CMD] 生日已保存: %d 月 %d 日 (已读回校验)\n", m, d);
            else
              // W3: 普通失败 (SAVE_FAILED/INVALID_INPUT) 旧值已确认保留才说"旧值已保留";
              // RESTORE_FAILED 时 birthdayFailMsg 明说 NVS 状态可能异常。
              Serial.println(birthdayFailMsg(st, false));
          } else {
            Serial.println("[CMD] SETBIRTHDAY 月 日: 月 1-12, 日按月校验 (如 SETBIRTHDAY 1 1)");
          }
        } else {
          Serial.println("[CMD] 用法: SETBIRTHDAY <月> <日>, 如 SETBIRTHDAY 1 1; 清除用 SETBIRTHDAY 0 0");
        }
      } else if (!strcasecmp(line, "GETBIRTHDAY")) {
        // P2-46: 只读回显已保存的生日。只读 RAM 镜像 g_persist.birthMonth/birthDay,
        // 不直接读 NVS, 不调任何写调用 (storeSaveBirthday/storeRemoveBirthday/
        // storeLoadBirthday 均不在此分支调用链上)。
        int m = g_persist.birthMonth, d = g_persist.birthDay;
        static const uint8_t dimB[12] = {31,29,31,30,31,30,31,31,30,31,30,31};
        if (m == 0 || d == 0) {
          Serial.println("[CMD] 生日: 未设置");
        } else if (m >= 1 && m <= 12 && d >= 1 && d <= dimB[m - 1]) {
          Serial.printf("[CMD] 生日: %d 月 %d 日 (%d)\n", m, d, m * 100 + d);
        } else {
          Serial.printf("[CMD] 生日数据异常: %d 月 %d 日, 请重新设置 (SETBIRTHDAY 月 日)\n", m, d);
        }
      } else if (!strcasecmp(line, "SHOT")) {
        doShot();
      } else if (!strncasecmp(line, "FBCRC", 5)) {
        const char* arg = line + 5;
        while (*arg == ' ') arg++;
        doFbCrc(*arg ? arg : nullptr);
      } else if (!strcasecmp(line, "FULLFLUSH")) {
        doFullFlush();
      } else if (!strcasecmp(line, "WIFICFG")) {
        // P2：用户主动要求配网（本板无配网按钮，这是唯一用户主动入口）。
        // 只进配网、不碰 NVS 已存 SSID/密码；语音提示受 P2 一次性锁约束。
        Serial.println("[CMD] 进入配网模式 (手机连 Xiaozhi-XXXX 热点，浏览器开 192.168.4.1 配网)");
        GaugeBridge::GetInstance().EnterWifiConfigMode();
      } else if (!strncasecmp(line, "WIFISAVE", 8)) {
        // P2：保存 WiFi 凭据到 NVS（SsidManager，命名空间 wifi）。
        // 格式：WIFISAVE <SSID> <密码>（均不含空格）；同 SSID 覆盖、不同 SSID 追加；
        // 只保存不重启、不清除已有凭据，重启后自动连接。用于首次配网或换随身 WiFi。
        const char* arg = line + 8;
        while (*arg == ' ') arg++;
        char ssid[33] = {0};
        char pass[65] = {0};
        if (sscanf(arg, "%32s %64s", ssid, pass) != 2) {
          Serial.println("[CMD] 用法: WIFISAVE <SSID> <密码> (均不含空格)");
        } else {
          SsidManager::GetInstance().AddSsid(ssid, pass);
          Serial.printf("[CMD] WiFi 已保存: %s (共 %d 个已存网络, 重启后自动连接)\n",
                        ssid, (int)SsidManager::GetInstance().GetSsidList().size());
        }
      } else if (!strcasecmp(line, "GPSSTAT")) {
        // GPS-FIX 2026-12-08: GPS 接收统计。rxOk==0 = 模块没接/没数据;
        // rxOk 在涨但 fix=0 = 有数据没定位 (室内正常); last_age_ms 是距
        // 上次有效句的毫秒数 (>5000 即 5 秒超时已清数据)。
        GpsStats st = gpsStats();
        uint32_t age = (g_vd.gpsLastMs == 0) ? 0xFFFFFFFFu : (uint32_t)(millis() - g_vd.gpsLastMs);
        Serial.printf("[GPS] rx_ok=%lu rx_bad=%lu rx_bytes=%lu last_age_ms=%lu fix=%d sats=%u/%u time_valid=%d %02u:%02u:%02u\n",
                      (unsigned long)st.rxOk, (unsigned long)st.rxBad,
                      (unsigned long)st.rxBytes, (unsigned long)age,
                      g_vd.gpsFix ? 1 : 0, g_vd.gpsSats, g_vd.gpsSatsInView,
                      g_vd.gpsTimeValid ? 1 : 0, g_vd.gpsHour, g_vd.gpsMin, g_vd.gpsSec);
      } else if (!strncasecmp(line, "GPSRAW", 6)) {
        // fix17: 限时转发原始 NMEA 定性天线 (默认 30 秒, 上限 120, 0=关)。
        const char* arg = line + 6;
        while (*arg == ' ') arg++;
        uint32_t secs = *arg ? (uint32_t)atoi(arg) : 30;
        gpsRawForward(secs);
        if (secs == 0) Serial.println("[GPSRAW] 转发已关闭");
        else Serial.printf("[GPSRAW] 转发原始 NMEA %lu 秒 (上限 120, 到时自动关)\n",
                           (unsigned long)(secs > 120 ? 120 : secs));
      } else if (!strcasecmp(line, "USBPROBE")) {
        doUsbProbe();
      } else if (!strcasecmp(line, "USBSTAT")) {
        doUsbStat();
      } else if (!strncasecmp(line, "SLEEP", 5) &&
                 (line[5] == 0 || line[5] == ' ')) {
        // fix23 台架验证/手动睡: SLEEP [定时唤醒秒数] (默认 1800)。
        // 睡前存页/累计与自动路径同口径; 按钮/CAN/定时唤醒后重启。
        const char* arg = line + 5;
        while (*arg == ' ') arg++;
        uint32_t secs = *arg ? (uint32_t)atoi(arg) : 0;
        storeSaveTotals();
        storeSavePage(g_page);
        Serial.println("[CMD] 强制深度休眠 (按钮/CAN/定时唤醒)");
        deepSleepEnter(secs);
      } else if (!strcasecmp(line, "NOSLEEP")) {
        deepSleepSetInhibited(!deepSleepInhibited());
        Serial.printf("[CMD] 自动深度休眠%s (本次开机)\n",
                      deepSleepInhibited() ? "已禁用" : "已恢复");
      } else if (!strcasecmp(line, "SLEEPSTAT")) {
        deepSleepPrintStat();
      } else if (!strcasecmp(line, "HELP")) {
        printHelp();
      } else {
        Serial.printf("[CMD] 未知命令: %s (HELP 看列表)\n", line);
      }
  }
}

// ---------------- 清码 (三重保险) ----------------
void doClearDtc() {
  // P2-39: 监听模式拒绝 (监听只收不发, 须先 CANNORMAL 回正常模式)
  if (g_mode == MODE_CAN_LISTEN) {
    Serial.println("[DTC] 清码被拒: 监听模式, 请先 CANNORMAL 回正常模式");
    uiShowAlert("清码被拒: 监听模式", C_AMBER);  // fix22 结果上屏
    return;
  }
  // 仅车速 0 + 熄火通电 (转速 0) 开放, 且要求 OBD 链路在线
  if (!g_vd.linked) {
    Serial.println("[DTC] 清码被拒: OBD 未连接");
    uiShowAlert("清码被拒: OBD未连接", C_AMBER);
    return;
  }
  if (g_vd.speed > 0.5f || g_vd.rpm > 50) {
    Serial.println("[DTC] 清码被拒: 需车速 0 + 熄火通电 (当前车速/转速不为 0)");
    uiShowAlert("清码被拒: 需熄火停车", C_AMBER);
    return;
  }
  // DTC-N6: 门控须验 PID 有效位: 车速/转速值冻结在 0 时 (PID 连续失败后
  // valid=false), 仅看原始值会误判为停车而放行行车中清码。只收紧、不放宽。
  if (!obdPidValid(P_SPEED) || !obdPidValid(P_RPM)) {
    Serial.println("[DTC] 清码被拒: 车速/转速读数无效");
    uiShowAlert("清码被拒: 读数无效", C_AMBER);
    return;
  }
  // B9: "无故障码"三态文案 (dtcNoCodeMsg, 定义见派生量段): 成功读到 0 码 /
  // 读取不完整 / 从未成功读取或读取超时, 三态各一文案; 只改文案, 拒绝方向不变
  // (R2 旧逻辑仍在: 不完整时 dtcCount==0 不代表无码, 须先重读确认 —— 仍拒绝清码)。
  const char* noCodeMsg = dtcNoCodeMsg();
  if (noCodeMsg) {
    Serial.print("[DTC] ");
    Serial.println(noCodeMsg);
    uiShowAlert(noCodeMsg, C_AMBER);  // fix22
    return;
  }
  // 2026-12-10 fix1: DTC 数据新鲜度 (GPT 27 段第二轮补证)。dtcReadMs 只在
  // obdReadDtc 成功时刷新; dtcThrottleTick 每 30 秒空闲重读一次, 60 秒 =
  // 2 个重读周期 + 余量。超过 60 秒未成功重读, dtcCount 可能是旧码
  // (故障已消除但未重读、或车辆已换), 拒绝清码, 等下一次重读刷新。
  // 阈值与 GT7 故障图标 60 秒新鲜度 (gt7themes.cpp) 同口径。
  if (millis() - g_vd.dtcReadMs >= 60000) {
    Serial.println("[DTC] 清码被拒: 故障码数据过期 (>60 秒未成功重读), 请等待重读");
    uiShowAlert("清码被拒: 数据过期等重读", C_AMBER);
    return;
  }
  // P2-39: 先快照故障码, 成功后才写日志。obdClearDtc() 成功后会复读验证
  // (obdReadDtc), 复读会把 g_vd.dtcCount 清零, 所以码必须在清之前快照,
  // 否则"成功后写日志"将无码可记, 清前存码 (审查 P2-1) 的目的就丢了。
  // 失败不写任何日志 (码还在车上, 下次清码/读码时再记)。
  char snapCodes[6][6];
  int snapN = g_vd.dtcCount;
  if (snapN > 6) snapN = 6;
  for (int i = 0; i < snapN; i++) memcpy(snapCodes[i], g_vd.dtcCodes[i], 6);
  Serial.printf("[DTC] 清码中 (共 %d 个)...\n", g_vd.dtcCount);
  ObdDtcClearResult clearRes = obdClearDtcEx();
  if (clearRes == ObdDtcClearResult::BUSY) {
    Serial.println("[DTC] 正在读码, 清码未发送, 稍后重试");
    uiShowAlert("正在读码, 稍后重试", C_AMBER);
  } else if (clearRes == ObdDtcClearResult::OK) {
    tripLogDtcCodes(snapCodes, snapN);  // 清前快照的码 (冻结帧待 Mode 02 实现, 只存码)
    tripLogSummary();  // 成功后写本趟汇总
    // DTC-N11 (D2: 只改文案, 不新增 Mode 0A 读取): "清码成功"只表示复读回 0 码,
    // 不是故障根除; 永久码 (Mode 0A) 不受 Mode 04 清除, 本固件未读永久码。
    Serial.println("[DTC] 清码成功 (复读回 0 码；永久码未读)");
    uiShowAlert("清码成功, 存码已清", 0x07E0);  // fix22 绿
  } else {
    Serial.println("[DTC] 清码失败或复读仍有码, 请检查");
    uiShowAlert("清码失败, 复读仍有码", 0xF800);  // fix22 红
  }
}

// 故障码节流读取 (每 30 秒, 仅怠速/熄火通电时; loop() 调)。
// 从 loop() 抽出为独立函数, 便于主机测试直接驱动 (与 UDS 轮询分支抽出为
// udsPollOnce 同款做法); 行为与原 loop() 内联分支一致。
// DTC-N8: 用有效性门控后的车速判断: 车速 PID 无效时冻结值不得放行读码
// (冻结 0 会在行车中误读, 冻结 >=1 会让 DTC 永久停在旧值)。
static void dtcThrottleTick(uint32_t now) {
  static uint32_t s_lastDtcMs = 0;
  if (now - s_lastDtcMs > 30000) {
    s_lastDtcMs = now;
    if (obdPidValid(P_SPEED) && g_vd.speed < 1) obdReadDtc();
  }
}

// B9: 清码"无故障码"三态文案 (doClearDtc 调; 只定文案, 不改安全门控)。
// 返回 nullptr = 有码可清, 继续走清码流程; 否则返回应显示的文案并拒绝清码。
// (dtcReadOk = 本次读取收到过有效 0x43 帧; 超时/从未读取时为 false, 见 obd.cpp)
static const char* dtcNoCodeMsg() {
  if (g_vd.dtcIncomplete) return "读取不完整，无法确认";
  if (g_vd.dtcCount != 0) return nullptr;
  return g_vd.dtcReadOk ? "无故障码" : "尚未取得有效故障码数据";
}

// A11 (P2-46 续) / W3: 生日写入 (SETBIRTHDAY 调; store 侧约定: storeSaveBirthday(m,d)
// 返回 BirthdaySaveStatus, 非 OK 时 NVS 状态见各状态定义)。
// 先保存旧值, 调 storeSaveBirthday(m,d); 返回非 OK 时把 RAM 恢复为旧值并原样返回状态;
// 只有返回 OK 才把新值写入 RAM (调用方不得先改 g_persist 再调保存,
// 旧代码先改 RAM 再保存, 保存失败 RAM 仍留新生日)。
static BirthdaySaveStatus applyBirthday(uint8_t m, uint8_t d) {
  uint8_t oldM = g_persist.birthMonth, oldD = g_persist.birthDay;
  BirthdaySaveStatus st = storeSaveBirthday(m, d);
  if (st != BirthdaySaveStatus::OK) {
    g_persist.birthMonth = oldM;
    g_persist.birthDay = oldD;
    return st;
  }
  g_persist.birthMonth = m;
  g_persist.birthDay = d;
  return BirthdaySaveStatus::OK;
}

// W3: 生日保存/清除失败文案 (SETBIRTHDAY 两分支共用; 按状态区分, 保证文案与 NVS
// 实际状态一致, 不误导)。OK 不应调本函数; SAVE_FAILED/INVALID_INPUT -> 旧值已确认
// 保留; RESTORE_FAILED -> NVS 状态可能异常, 旧值未确认保留。
static const char* birthdayFailMsg(BirthdaySaveStatus st, bool clearing) {
  if (st == BirthdaySaveStatus::RESTORE_FAILED)
    return clearing ? "[CMD] 生日清除失败, NVS 状态可能异常, 旧值未确认保留, 请检查后重试"
                    : "[CMD] 生日保存失败, NVS 状态可能异常, 旧值未确认保留, 请检查后重试";
  if (st == BirthdaySaveStatus::INVALID_INPUT)
    return clearing ? "[CMD] 生日清除失败, 输入非法, 旧值已保留"
                    : "[CMD] 生日保存失败, 输入非法, 旧值已保留";
  return clearing ? "[CMD] 生日清除失败, 读回不一致, 旧值已保留"
                  : "[CMD] 生日保存失败, 旧值已保留";
}

// fix21b: gpsEpochNow 已删, epoch 换算统一走 clocksrc (clockBeijingToUtc)。

// ---------------- 派生量 (每 200ms) ----------------
static uint32_t s_lastDerivMs = 0;
static uint32_t s_lastTripLogMs = 0;
static uint32_t s_lastHistMs = 0;
static bool s_warmDoneShown = false;
static float s_fuelAccL = 0;      // 本趟累计耗油 L (点火时清零)
static uint32_t s_lastFuelMs = 0;
static float s_lastTripKm = 0;    // 审查 P2-2：上次采样时的本趟里程（算 odoKm 增量用）
static float s_lastTripKmOdo = 0; // fix30: odo 同步基准 (与 trip 同口径, 见 derivedTask)
static uint32_t s_lastOdoMs = 0;
static uint32_t s_lastGpsSaveMs = 0;  // 审查 P2-3：上次保存 GPS 时间

// P1-32 熄火检测状态机 + P1-01 置信度四态:
// OFF(熄火已确认/从未运转) / RUNNING(新鲜转速>50) /
// CANDIDATE(新鲜转速为0但熄火证据未齐) / UNKNOWN(无新鲜转速
// 证据: 通信丢失/过渡转速)。旧候选 candCond 把样本超时当熄火
// 证据, 运行中拔 OBD 10 秒即误结算+误睡, 已删除: 超时只进
// UNKNOWN, 不结算、不睡 (见 deepsleep.h P1-01 注)。
enum EngState : uint8_t { ENG_OFF = 0, ENG_RUNNING, ENG_CANDIDATE, ENG_UNKNOWN };
static EngState s_engState = ENG_OFF;
static deepsleep::EngineConfidence s_confidence =
    deepsleep::EngineConfidence::UNKNOWN;
static bool s_stopEvidenceLatched = false;  // 新鲜熄火证据曾齐并锁存
static bool s_ranSinceStopConfirmed = false;  // 自上次确认熄火后运转过
static uint32_t s_rpmZeroAccMs = 0; // B24: 新鲜 rpm=0 样本累计确认时长 ms (只按新样本推进)
static uint32_t s_rpmZeroRpmMs = 0; // B24: 上次计入零转速计时的转速时间戳 (与 A2 同口径)
static uint8_t  s_startSamples = 0; // 连续采样到 rpm>50 且新鲜的次数 (P2-40: 需连续两次)
static uint32_t s_startRpmMs = 0;    // A2: 上次计入启动采样的转速时间戳 (防旧样本重复计数)
// fix21 电压辅助熄火路径 (实车: 板子亮着、无结束页, 非断电, 是判定未达):
// 熄火后 ECU 仍应答一段时间 (休眠延迟) 时 linked=true 挡住旧候选三条件,
// 结束页拖到 ECU 休眠 + 候选 10 秒才出, 用户已下车。fix21 新增新鲜证据
// 路径, P1-01 将其升为唯一熄火确认路径并收紧车速一项: 新鲜 rpm=0 累计
// >=3 秒 + 新鲜车速 <1 (旧版"车速超时也算"已删) + 电压 PID 新鲜且
// <13.0V (发电机停转: 运行约 14.2V、熄火约 12.6V) 低压累计 >=2 秒,
// 三项齐才确认熄火 (deepsleep::freshStopEvidence, 阈值在 deepsleep.h)。
// ECU 若在证据累满前就休眠停答, 状态进 UNKNOWN: 不出结束页、不自动
// 休眠 (宁可耗电不误判; ECU 应答窗口长度待实车确认)。
static uint32_t s_voltLowAccMs = 0;  // fix21: 新鲜低压样本累计确认时长 ms (只按新样本推进)
static uint32_t s_voltLowVoltMs = 0; // fix21: 上次计入低压计时的电压时间戳
static bool s_warmDecided = false;  // P2-38: 暖车结论是否已定 (水温有效, 或 30 秒兜底)
static uint32_t s_lastTotalsMs = 0; // P1-33: 上次行车中保存累计的时刻
static float s_lastTotalsKm = 0;    // P1-33: 上次保存累计时的累计里程
static uint32_t s_lastSavedEpoch = 0; // P2-44: 上次写入 NVS 的 GPS epoch (变化检测用)
static float s_prevAccelSpeed = 0;  // P2-37: 上一周期车速 (0-100 边沿触发用)
static bool s_wasListen = false;    // P1-35: 上一周期是否在监听模式
static uint32_t s_bootMs = 0;       // fix23: 本次开机时刻 (深度休眠判定)
static uint32_t s_engOffEdgeMs = 0; // fix23: 熄火边沿时刻 (0=本次开机未熄火)

// 发动机启动边沿: 新一趟 (P1-21: 熄火变运转时取消告别屏)
static void engineStartEdge(uint32_t now) {
  s_engOffEdgeMs = 0;  // fix23: 重新运转取消休眠倒计时
  g_vd.engineStartMs = now;
  s_engState = ENG_RUNNING;
  g_vd.engineOn = true;
  uiCancelFarewell();  // P1-21 (ui.cpp 提供, 见文件头前行声明)
  // 冷启动判定 (P2-38: 水温有效才定结论; 无效时先不定, 等首次有效或 30 秒兜底)
  if (obdPidValid(P_COOLANT)) {
    g_vd.warmActive = g_vd.coolant < 60;
    s_warmDecided = true;
  } else {
    g_vd.warmActive = false;
    s_warmDecided = false;
  }
  s_warmDoneShown = false;
  // 新一趟: 轨迹清空 (只留最近一趟); trackClear 同时复位 GPS 里程状态
  // (sensors.cpp 的 s_haveLastFix, 下次定位重取 s_lastLat/Lon)
  trackClear();
  g_vd.tripKm = 0; g_vd.tripSec = 0;
  g_vd.tripMaxSpeed = 0; g_vd.tripMaxRpm = 0; g_vd.tripMaxCoolant = 0;
  g_vd.tripFuelL = 0; g_vd.harshAccel = 0; g_vd.harshBrake = 0;
  g_vd.accelResult = 0; g_vd.accelBest = 0; g_vd.accelDone = false; g_vd.accelTiming = false;
  g_vd.tripMaxObdSpeed = 0;
  g_vd.avgFuel = 0; g_vd.instFuel = 0;  // P0-2: 启动边沿补清
  s_fuelAccL = 0; s_lastFuelMs = 0;
  s_lastOdoMs = 0; s_lastTripKm = 0; s_lastTripKmOdo = 0;  // P0-2/fix30: 积分与 odo 基准清零
  s_lastTotalsMs = now; s_lastTotalsKm = g_persist.odoKm;  // P1-33 基准
  s_rpmZeroAccMs = 0; s_rpmZeroRpmMs = 0; s_startSamples = 0; s_startRpmMs = 0;
  s_voltLowAccMs = 0; s_voltLowVoltMs = 0;
  s_ranSinceStopConfirmed = true;   // P1-01: 本趟运转过, 通信丢失禁睡
  s_stopEvidenceLatched = false;    // P1-01: 旧熄火证据作废
  s_confidence = deepsleep::EngineConfidence::RUNNING;
  Serial.println("[TRIP] 发动机启动, 新一趟");
}

// 发动机熄火边沿: 告别屏 8 秒 (fix21: 5 秒易错过) + 存日志 + 存累计
static void engineOffEdge(uint32_t now) {
  s_engOffEdgeMs = now;  // fix23: 深度休眠倒计时起点 (多条件持续 5 分钟才睡)
  s_engState = ENG_OFF;
  g_vd.engineOn = false;
  g_vd.warmActive = false;
  s_rpmZeroAccMs = 0; s_rpmZeroRpmMs = 0; s_startSamples = 0; s_startRpmMs = 0;
  s_voltLowAccMs = 0; s_voltLowVoltMs = 0;
  s_stopEvidenceLatched = true;     // P1-01: 证据锁存, ECU 休眠后仍可睡
  s_ranSinceStopConfirmed = false;  // P1-01: 本趟已确认熄火结算
  s_confidence = deepsleep::EngineConfidence::STOP_CONFIRMED;
  // P2-40: 行程 <5 秒直接丢弃, 不写汇总、不累计本趟油耗
  // (累计里程仍保存: odoKm 是累计表, 不是本趟作用域)
  int32_t tripMs = (int32_t)(now - g_vd.engineStartMs);
  if (tripMs < 0) tripMs = 0;
  if (tripMs < 5000) {
    Serial.println("[TRIP] 熄火, 行程 <5 秒丢弃 (不写汇总)");
  } else {
    g_persist.totalFuelL += s_fuelAccL;  // 审查 P2-2：累计油耗按趟累加
    tripLogSummary();
  }
  // P2-44: 熄火边沿存一次时间 (fix21b: 统一时钟校准时存, 变化才写)
  if (g_vd.clkValid && g_vd.clkCalibrated) {
    uint32_t ep = g_vd.clkEpoch;
    if (ep > 0 && ep != s_lastSavedEpoch) {
      s_lastSavedEpoch = ep;
      s_lastGpsSaveMs = now;
      storeSaveGpsTime(ep);
    }
  }
  storeSaveTotals();
  storeSavePage(g_page);
  uiShowFarewell();
  Serial.println("[TRIP] 熄火, 本趟汇总已存");
}

// P1-32 熄火检测状态机 (derivedTask 每 200ms 调一次) + P1-01 置信度
// 本板无独立点火信号, 仅凭通信中断无法区分"发动机熄火"与"通信
// 断开" —— P1-01 的裁决是: 分不清就不猜。旧候选路径
// (rpmGone&&spdGone&&!linked 持续 10 秒, gone 含样本超时) 已删除:
// 运行中拔 OBD/CAN 中断/TWAI 停都会误触发结束页结算并开启休眠
// 倒计时。现唯一熄火确认路径是三项新鲜证据同时齐
// (deepsleep::freshStopEvidence): 新鲜 rpm=0 累计 >=3 秒 + 新鲜
// 车速 <1 + 新鲜电压 <13.0V 低压累计 >=2 秒。真熄火时 ECU 仍
// 应答一段时间 (fix21 实车), 证据在应答期内累满, 结束页约熄火
// 后 3 秒出; 证据锁存后 ECU 休眠、样本陈旧, 5 分钟静默照常睡。
// 防误判: 红灯怠速 rpm>0 不触发; 滑行熄火车速>0 不触发; 电压
// 无效/陈旧不确认; 启动马达 rpm>50 清零转速累计并走启动/恢复。
// 通信丢失 (无新鲜转速) 只进 ENG_UNKNOWN: 暂停积分, 不结算、
// 不睡, 等任意久不变; 恢复后新鲜 rpm>50 回 RUNNING 同趟继续,
// 恢复后证据齐 (已真熄火) 才结算出结束页。钥匙 ON 发动机 off
// 长时间停车: 证据齐即确认熄火结算 (用户要的结束页), ENG_OFF
// 后不重复触发; 通电未启动 (从未运转) 证据齐只锁存资格, 不弹
// 结束页、不结算。
static void engineStateTask(uint32_t now) {
  uint32_t lastRpmOk = obdLastRpmOkMs();
  uint32_t lastSpdOk = obdLastSpeedOkMs();
  // P1-01 新鲜窗 2 秒 (转速/车速轮询间隔 150ms, 健康样本年龄
  // 远小于此; 旧 5 秒窗会让停更的车速样本在 5 秒内仍凑齐熄火
  // 证据)。电压轮询 500ms, 新鲜窗 3 秒 (见下 voltFresh)。
  bool rpmFresh = (lastRpmOk != 0) && ((int32_t)(now - lastRpmOk) < 2000);
  bool spdFresh = (lastSpdOk != 0) && ((int32_t)(now - lastSpdOk) < 2000);

  // B24 转速 0 去抖 (P2-40: 成功读到 0 须持续 2 秒才算"转速为 0"):
  // 只按时间戳推进过的新鲜 rpm<=0.5 样本累计确认时长, 不按墙钟累计。
  // 旧代码用 now - s_rpmZeroMs: 一份冻结的 rpm=0 样本在 5 秒新鲜窗口内重复
  // 进循环, 墙钟照常走满即误算零转速确认。
  // 冻结与清零的取舍: 样本陈旧/重复只表示"未证实仍为 0", 不是"转速已 >0",
  // 故冻结 (保持累计值与锚点, 不累计也不清零); 陈旧后状态进 UNKNOWN
  // (P1-01: 超时不是熄火证据), 累计保留待通信恢复后继续。只有新鲜
  // rpm>0.5 到达 (证据被推翻)
  // 才清零。另设节律断裂: 连续两次计入样本的时间戳间隔 >1000ms (P_RPM
  // 轮询间隔 150ms, 健康时连续样本间隔约 150-300ms; >1000ms 意味着至少
  // 6 次轮询未答, 零值证据链已断), 该缺口不计入累计, 只重定锚点。
  if (rpmFresh && g_vd.rpm <= 0.5f) {
    if (lastRpmOk != s_rpmZeroRpmMs) {
      if (s_rpmZeroRpmMs != 0) {
        uint32_t gap = lastRpmOk - s_rpmZeroRpmMs;
        if (gap <= 1000) s_rpmZeroAccMs += gap;  // 健康节律: 计入该段
        // else: 节律断裂: 缺口不计入, 只重定锚点 (冻结, 不清零)
      }
      s_rpmZeroRpmMs = lastRpmOk;
    }
    // else: 同一份旧样本重复进循环: 计时冻结, 不累计不清零
  } else if (rpmFresh && g_vd.rpm > 0.5f) {
    s_rpmZeroAccMs = 0; s_rpmZeroRpmMs = 0;  // 新鲜转速 >0.5: 证据被推翻, 清零
  }
  // else (样本陈旧): 冻结, 保持累计值与锚点

  // fix21 电压低压去抖 (与 B24 同口径): 只按时间戳推进过的新鲜低压样本
  // 累计确认时长。电压 PID 轮询间隔 500ms, 健康样本间隔约 500-1000ms;
  // 间隔 >2000ms 视为证据链断裂, 缺口不计入、只重定锚点 (冻结不清零)。
  // 新鲜高压样本 (>=13.0V, 发电机在转) 推翻证据, 清零。电压无效但样本
  // 仍新 (linked 闪断/failCnt) 时冻结; 样本陈旧 >=3 秒 (ECU 已休眠) 证据
  // 过期清零, 不确认熄火 (P1-01: 无旧链路丢失路径可回落)。
  uint32_t lastVoltOk = obdPidLastOkMs(P_VOLT);
  bool voltFresh = obdPidValid(P_VOLT) && (lastVoltOk != 0) &&
                   ((int32_t)(now - lastVoltOk) < 3000);
  if (voltFresh && g_vd.voltage < deepsleep::kChargeVoltMinV) {
    if (lastVoltOk != s_voltLowVoltMs) {
      if (s_voltLowVoltMs != 0) {
        uint32_t gap = lastVoltOk - s_voltLowVoltMs;
        if (gap <= 2000) s_voltLowAccMs += gap;  // 健康节律: 计入该段
        // else: 节律断裂: 缺口不计入, 只重定锚点 (冻结, 不清零)
      }
      s_voltLowVoltMs = lastVoltOk;
    }
    // else: 同一份旧样本重复进循环: 计时冻结, 不累计不清零
  } else if (voltFresh) {
    s_voltLowAccMs = 0; s_voltLowVoltMs = 0;  // 新鲜电压 >=13.0V: 证据被推翻, 清零
  } else if (lastVoltOk == 0 || (int32_t)(now - lastVoltOk) >= 3000) {
    s_voltLowAccMs = 0; s_voltLowVoltMs = 0;  // 电压证据过期 (ECU 休眠): 清零, 不确认熄火
  }
  // else (电压无效但样本仍新): 冻结, 保持累计值与锚点

  // P1-01: 组装本拍证据并分类。超时/无样本只得 UNKNOWN。
  deepsleep::EngineEvidence ev;
  ev.rpmFresh = rpmFresh;
  ev.rpm = g_vd.rpm;
  ev.speedFresh = spdFresh;
  ev.speed = g_vd.speed;
  ev.voltFresh = voltFresh;
  ev.voltage = g_vd.voltage;
  ev.linked = g_vd.linked;
  ev.rpmZeroAccMs = s_rpmZeroAccMs;
  ev.voltLowAccMs = s_voltLowAccMs;
  s_confidence = deepsleep::classifyEngine(ev);

  // 新鲜运转证据: OFF 须连续两笔新样本才启动 (P2-40/A2, 防毛刺);
  // CANDIDATE/UNKNOWN 一笔新鲜 rpm>50 即恢复 RUNNING 同趟继续
  // (通信恢复且发动机在转, 证据确凿, 不拆趟不结算)。
  if (s_confidence == deepsleep::EngineConfidence::RUNNING) {
    if (s_engState == ENG_OFF) {
      if (lastRpmOk != s_startRpmMs) {
        s_startRpmMs = lastRpmOk;
        if (++s_startSamples >= 2) { engineStartEdge(now); }
      }
    } else if (s_engState != ENG_RUNNING) {
      s_engState = ENG_RUNNING;
      g_vd.engineOn = true;
      Serial.println("[TRIP] 通信/转速恢复, 继续本趟 (未结算)");
    }
    return;
  }
  s_startSamples = 0;
  s_startRpmMs = 0;

  // 熄火确认: 三项新鲜证据齐。运转过 (RUNNING/CANDIDATE/UNKNOWN)
  // 才结算出结束页; 从未运转 (ENG_OFF 通电未启动/已结算) 只锁存
  // 休眠资格, 不弹结束页、不重复结算。
  if (s_confidence == deepsleep::EngineConfidence::STOP_CONFIRMED) {
    if (s_engState != ENG_OFF) {
      Serial.printf("[TRIP] 熄火确认 (新鲜证据齐: rpm0 %lums, 车速 %.0f, 电压 %.1fV 低压 %lums)\n",
                    (unsigned long)s_rpmZeroAccMs, g_vd.speed, g_vd.voltage,
                    (unsigned long)s_voltLowAccMs);
      engineOffEdge(now);
    } else {
      s_stopEvidenceLatched = true;
    }
    return;
  }

  if (s_engState == ENG_OFF) return;  // 通电未启动/已结算: 无边沿

  // 证据未齐: 新鲜零转速 -> CANDIDATE (等车速/电压/时长补齐);
  // 无新鲜转速 (通信丢失) 或过渡转速 (0.5<rpm<=50, 打火/熄火
  // 瞬间) -> UNKNOWN。两者都暂停积分, 都不结算、不开启休眠
  // 倒计时, 等任意久不变 (P1-01 核心: 超时 != 熄火)。
  EngState next = (s_confidence == deepsleep::EngineConfidence::STOP_CANDIDATE)
                      ? ENG_CANDIDATE
                      : ENG_UNKNOWN;
  if (next != s_engState) {
    Serial.println(next == ENG_CANDIDATE
                       ? "[TRIP] 熄火候选 (新鲜转速为0, 证据未齐, 不结算)"
                       : "[TRIP] 发动机状态未知 (通信丢失/无新鲜转速, 不结算不休眠)");
    s_engState = next;
  }
  g_vd.engineOn = false;  // 候选/未知期间暂停积分 (值已冻结, 不再可信)
}

// P1-35: 出监听后按当前转速/链路状态重新评估, 不补算监听期间的状态变化
// (积分时间基准已在调用处重置; 监听期间的油耗/里程不补算)
// R2 修正 + P1-01: 无新鲜转速证据时不触发熄火边沿, 也不进候选
// 计时 (旧候选 10 秒确认已删)。监听期间 obdTask 停跑, 转速时间戳
// 停在进监听前, 出监听时样本多半已陈旧 —— 这只证明"不知道",
// 进 ENG_UNKNOWN 交 engineStateTask 按新鲜证据裁决: rpm 新鲜 >50
// 回 RUNNING 同趟继续; 三项新鲜证据齐才确认熄火结算; 一直无
// 证据就一直 UNKNOWN, 不结算不休眠。证据累计清零不与监听前拼接。
static void listenExitReeval(uint32_t now) {
  s_rpmZeroAccMs = 0; s_rpmZeroRpmMs = 0; s_startSamples = 0; s_startRpmMs = 0;
  s_voltLowAccMs = 0; s_voltLowVoltMs = 0;
  uint32_t lastRpmOk = obdLastRpmOkMs();
  bool rpmRun = (lastRpmOk != 0) && ((int32_t)(now - lastRpmOk) < 2000) &&
                (g_vd.rpm > 50);
  if (rpmRun) {
    if (s_engState == ENG_OFF) {
      // A2 (P1-32/P2-40): 单次新鲜采样只记为第 1 次, 不直接启动; 第 2 次须是
      // 时间戳推进过的新样本, 由 engineStateTask 确认后才调 engineStartEdge
      // (见 engineStateTask 的 s_startRpmMs 门控)。单次毛刺到此为止。
      s_startSamples = 1;
      s_startRpmMs = lastRpmOk;
    } else {
      if (s_engState != ENG_RUNNING)
        Serial.println("[TRIP] 出监听: 转速已恢复, 继续本趟");
      s_engState = ENG_RUNNING;
      g_vd.engineOn = true;
      s_confidence = deepsleep::EngineConfidence::RUNNING;
    }
  } else if (s_engState == ENG_OFF) {
    g_vd.engineOn = false;
  } else {
    if (s_engState != ENG_UNKNOWN)
      Serial.println("[TRIP] 出监听: 无新鲜转速, 状态未知 (不结算不休眠)");
    s_engState = ENG_UNKNOWN;
    s_confidence = deepsleep::EngineConfidence::UNKNOWN;
    g_vd.engineOn = false;
  }
}

// P1-01: 静默核查退出转正常开机。面板唤醒+背光按昼夜渐变拉起+
// GPS 唤醒+功放使能 (deepSleepExitSilent 内)+自检 (与正常开机
// 一致, 约 6 秒)+放行板级等待者启动小智核心。
static void exitSilentCheck(bool failsafe) {
  deepSleepExitSilent();
  uiPanelWakeNow();
  gpsWake();
  uiSetBrightness(g_night ? 204 : 255);
  uiSetSelfTest(true);
  Serial.printf("[SLEEP] 静默核查%s, 正常开机 (自检开始)\n",
                failsafe ? "到期未见车(台架兜底)" : "见活动");
}

static void derivedTask() {
  uint32_t now = millis();
  if (now - s_lastDerivMs < 200) return;
  s_lastDerivMs = now;

  // fix21b 统一时钟: GPS 时间新鲜 (RMC 5 秒内) 就喂 GPS 源 (有定位
  // 质量最高); 网络源由 netfetch (SNTP/HTTP Date) 喂。谁新鲜用谁,
  // 都断自由运行标记未校准, 从未校准 clkValid=false 显 --。
  if (g_vd.gpsTimeValid && (uint32_t)(now - g_vd.gpsLastMs) <= 5000) {
    int64_t ep = clockBeijingToUtc(g_vd.gpsYear, g_vd.gpsMon, g_vd.gpsDay,
                                   g_vd.gpsHour, g_vd.gpsMin, g_vd.gpsSec);
    if (ep > 0) clockGlobalOfferGps(ep, now, g_vd.gpsFix);
  }
  {
    uint8_t src = 0; bool calib = false;
    int64_t ep = clockGlobalNow(now, &src, &calib);
    g_vd.clkValid = ep > 0;
    g_vd.clkCalibrated = calib;
    g_vd.clkSource = src;
    g_vd.clkEpoch = ep > 0 ? (uint32_t)ep : 0;
    if (ep > 0) {
      unsigned y, mo, d, hh, mm, ss;
      clockUtcToBeijing(ep, y, mo, d, hh, mm, ss);
      g_vd.clkYear = (uint16_t)y; g_vd.clkMon = (uint8_t)mo;
      g_vd.clkDay = (uint8_t)d; g_vd.clkHour = (uint8_t)hh;
      g_vd.clkMin = (uint8_t)mm; g_vd.clkSec = (uint8_t)ss;
      // 校准系统时钟 (TLS 证书校验/日志时间戳受益); 差 >2 秒才步进。
      if (calib) {
        time_t sysNow = time(nullptr);
        int64_t dsec = ep - (int64_t)sysNow;
        if (dsec > 2 || dsec < -2) {
          struct timeval tv = {(time_t)ep, 0};
          settimeofday(&tv, nullptr);
        }
      }
    }
  }

  // B30 (R5): canListenEnd 置位的一次性监听退出标志, 在此消费。
  // <200ms 短监听: derivedTask 在 200ms 门控处直接返回, 从未观测到监听态
  // (s_wasListen 未立起), 出监听分支与 listenExitReeval 全被跳过, 监听前
  // 启动样本计数 (s_startSamples=1) 留存, 出监听后第 1 笔新鲜采样会与旧
  // 样本拼成两次而误启动。消费点在 200ms 门控通过之后、engineStateTask
  // 之前: 门控返回期间到达的 RPM 样本不会在消费前被计入——A2 计数只发生在
  // engineStateTask 内, 门控返回的那拍 engineStateTask 根本不执行; 消费后
  // 同一拍的 engineStateTask 才是第一次可能计数的执行, 此时锚点已指向旧
  // 样本时间戳, 旧样本不计数, 出监听后须重新取得两笔时间戳推进过的新鲜
  // 样本才启动 (A2)。注意: canListenEnd 与下一次 derivedTask 执行之间
  // obdTask 若已轮询到一笔监听后新鲜样本, 其时间戳同样被记为"已见过"
  // (不计入), 启动最多因此多等一个轮询周期, 绝不误启动。
  // 熄火侧同清 (s_rpmZeroAccMs/s_rpmZeroRpmMs): 监听前零转速累计时长同样
  // 不得与监听后样本拼接 (B24 计时只按时间戳推进过的新鲜 rpm=0 样本累计);
  // 锚点置 0 与 listenExitReeval 首行同口径——退出当拍重定锚点不计时间,
  // 首笔监听后样本的缺口仍受 B24 ≤1000ms 节律规则约束 (>1000ms 的监听跨
  // 缺口不计入, 只重定锚点)。启动侧锚点则须记为"已见过" (置为当前
  // lastRpmOk, 而非 0): A2 按样本计数, 锚点为 0 会让退出当拍的
  // engineStateTask 把监听前样本计为第 1 次, 仍拼成两次。
  // P1-01: 无候选时钟可重计 (旧 10 秒候选已删), 出监听状态由
  // listenExitReeval/后续新鲜证据裁决。
  if (obdTakeListenExitPending()) {
    s_startSamples = 0;
    s_startRpmMs = obdLastRpmOkMs();  // 监听前样本已见过, 不计入下次启动
    s_rpmZeroAccMs = 0;
    s_rpmZeroRpmMs = 0;               // 熄火侧同清 (见上); 退出当拍重定锚点不计时间
    s_voltLowAccMs = 0;               // fix21: 电压低压累计同清, 不与监听前样本拼接
    s_voltLowVoltMs = 0;
  }

  // P1-35 监听模式: 只暂停油耗/里程积分与启停边沿, 其余派生照常 (禁止整函数 return)
  bool listening = (g_mode == MODE_CAN_LISTEN);
  if (listening && !s_wasListen) {
    s_wasListen = true;
    Serial.println("[TRIP] 进监听模式, 积分与边沿冻结");
  } else if (!listening && s_wasListen) {
    s_wasListen = false;
    // 出监听: 只重置积分时间基准, 不补算监听期间的时间差/状态变化
    s_lastFuelMs = 0;
    s_lastOdoMs = 0;
    s_lastTripKm = g_vd.tripKm;
    s_lastTripKmOdo = g_vd.tripKm;  // fix30: 监听期位移不补算 odo
    listenExitReeval(now);
    Serial.println("[TRIP] 出监听模式, 积分基准已重置");
  }

  // 发动机状态机 (P1-32)。自检期间演示值已改写影子变量 (ui.cpp s_demo),
  // g_vd 不再被污染, 故自检期间状态机照常运行; 监听期间冻结。
  if (!listening) {
    engineStateTask(now);
  }

  // 扭矩: 优先 UDS 真扭矩 (ECU 扭矩模型输出), 否则负荷 x 200 估算
  // 2026-12-10 fix1: 源头用统一新鲜度 realTorqueFresh(now) (GPT 27 段第二轮)。
  // 真扭矩过期即回落到负荷估算, 下游 (s_disp.torque、uiSampleHistory)
  // 不再消费冻结的真扭矩。s_disp.torque 的门控同步改用
  // realTorqueFresh (同口径), 否则真扭矩过期且负荷无效时仍会放行
  // 负荷估算的冻结旧值。
  // 2026-12-10 fix3 (GPT 29 段 O9): powerKw 已删除——全树无任何读取者
  // (字段与 derivedTask 赋值一并删, 功率不再派生)。
  g_vd.torqueEst = g_vd.load * 2.0f;
  g_vd.torque = realTorqueFresh(now) ? g_vd.realTorque : g_vd.torqueEst;

  // 瞬时油耗 (MAF 估算): 燃油 L/h = MAF(g/s) / 14.7(空燃比) * 3600 / 720(汽油密度 g/L)
  // P1-36: MAF 须有效 (obdPidValid) 才用; P1-35: 监听期间暂停, 值保持冻结
  if (!listening) {
    if (g_vd.speed > 5 && obdPidValid(P_MAF) && g_vd.maf > 0.1f) {
      float lh = g_vd.maf * 3600.0f / 720.0f / 14.7f;
      g_vd.instFuel = lh / g_vd.speed * 100.0f;
    } else {
      g_vd.instFuel = 0;
    }
  }
  // 平均油耗 (本趟累计: 燃油消耗率积分, 无 0x5E 时用 MAF 估算)
  // P1-36: MAF 分支加 obdPidValid(P_MAF) 门控; lh==0 时本周期不积分, dtH 照常更新
  // P1-35: 监听期间暂停积分
  if (!listening) {
    if (s_lastFuelMs == 0) s_lastFuelMs = now;
    int32_t dtMs = (int32_t)(now - s_lastFuelMs);
    float dtH = dtMs > 0 ? dtMs / 3600000.0f : 0;
    s_lastFuelMs = now;
    float lh = 0;
    if (obdPidValid(P_FUEL_RATE)) lh = g_vd.fuelRate;
    else if (obdPidValid(P_MAF) && g_vd.maf > 0.1f) lh = g_vd.maf * 3600.0f / 720.0f / 14.7f;
    if (g_vd.engineOn && lh > 0) {
      s_fuelAccL += lh * dtH;
      g_vd.tripFuelL = s_fuelAccL;
      if (g_vd.tripKm > 0.1f) g_vd.avgFuel = s_fuelAccL / g_vd.tripKm * 100.0f;
    }
  }

  // 本趟最高值 (P1-37: 自检期间且发动机未运转时跳过, 防演示值污染;
  //   演示值不再写 g_vd 后此防线仍保留, 无害)
  if (!(g_selfTest && !g_vd.engineOn)) {
    if (g_vd.gpsSpeed > g_vd.tripMaxSpeed) g_vd.tripMaxSpeed = g_vd.gpsSpeed;
    if (g_vd.speed > g_vd.tripMaxObdSpeed) g_vd.tripMaxObdSpeed = g_vd.speed;  // GPS 无信号时兜底
    if (g_vd.rpm > g_vd.tripMaxRpm) g_vd.tripMaxRpm = g_vd.rpm;
    if (g_vd.coolant > g_vd.tripMaxCoolant) g_vd.tripMaxCoolant = g_vd.coolant;
  }
  if (g_vd.engineOn) {
    int32_t tripMs = (int32_t)(now - g_vd.engineStartMs);
    g_vd.tripSec = tripMs > 0 ? (uint32_t)(tripMs / 1000) : 0;
  }

  // 累计里程 (P1-42, 审查 P2-2): 发动机运转时累加; GPS 与 OBD 共用同一个 tripKm
  // 累加器, 同一时段只由一种来源累计, 切换时不把两边各自的累计值相加。
  // GPS 有效窗口: 最后一次有效定位在 2 秒以内 (gpsLastFixMs, sensors.cpp 提供);
  // 窗口内只用 GPS 累计, 超出窗口才切 OBD 车速积分, GPS 恢复有效后切回 GPS。
  // P1-35: 监听期间暂停 (出监听时 s_lastOdoMs/s_lastTripKm 已重置, 不补算)。
  if (g_vd.engineOn && !listening) {
    int32_t dtMs = (int32_t)(now - s_lastOdoMs);
    // 单次积分间隔上限 5 秒: 超了重置基准, 本周期不积分 (dtH 按 0 计)
    float dtH = (s_lastOdoMs != 0 && dtMs > 0 && dtMs <= 5000)
                ? dtMs / 3600000.0f : 0;
    s_lastOdoMs = now;
    uint32_t lastFix = gpsLastFixMs();
    bool gpsOk = (lastFix != 0) && ((int32_t)(now - lastFix) < 2000) && g_vd.gpsFix;
    if (!gpsOk) {
      // GPS 失效: OBD 车速积分补 tripKm。边界: 须 P_SPEED 有效、链路在线、
      // 车速新鲜 (2 秒内成功更新过)、车速 >1km/h, 且 dtH>0 才积分。
      uint32_t lastSpdOk = obdPidLastOkMs(P_SPEED);
      bool spdFresh = (lastSpdOk != 0) && ((int32_t)(now - lastSpdOk) < 2000);
      if (g_vd.linked && spdFresh && obdPidValid(P_SPEED) && g_vd.speed > 1 && dtH > 0) {
        g_vd.tripKm += g_vd.speed * dtH;  // Δd = v × Δt / 3600
      }
    }
    s_lastTripKm = g_vd.tripKm;
  } else if (!g_vd.engineOn) {
    // 发动机未运转: 重置 OBD 积分基准 (见启动边沿 trackClear)。
    // s_lastTripKm 不在此重置: fix30 口径统一后 odo 增量在下方
    // 独立累计, 熄火拖行/GPS 位移 trip 与 odo 同步增长。
    s_lastOdoMs = 0;
  }
  // fix30 tripKm/odoKm 口径统一: 旧实现 tripKm 在 sensors 按
  // GPS 门控 (速度/HDOP/尖峰/静止) 累计, odoKm 在此再过一遍
  // jumpMax+stopped+engineOn 三重二次门控, 两表长期分叉 (高速
  // GPS 步长被 jumpMax 丢、熄火位移只进 trip)。现单一口径:
  // tripKm 的每一笔增量 (已在源头过门控) 同步进 odoKm, 不再
  // 二次过滤; 监听期冻结基准不补算 (出监听已重置 s_lastTripKm)。
  if (!listening) {
    float dTrip = g_vd.tripKm - s_lastTripKmOdo;
    if (dTrip > 0) g_persist.odoKm += dTrip;
    s_lastTripKmOdo = g_vd.tripKm;
  }
  // (listening 时两个基准都冻结, 出监听时统一重置, 不补算监听期间的时间差)

  // P1-33: 累计只在熄火边沿保存; 行车中每 60 秒或每累计 1km 存一次
  // (断电丢数窗口从"整趟"收窄到 60 秒/1km; 写 NVS 频率仍低, 磨损可忽略)
  if (g_vd.engineOn && !listening) {
    if ((int32_t)(now - s_lastTotalsMs) > 60000 ||
        (g_persist.odoKm - s_lastTotalsKm) >= 1.0f) {
      s_lastTotalsMs = now;
      s_lastTotalsKm = g_persist.odoKm;
      storeSaveTotals();
    }
  }

  // 急加速 / 急刹 (车速变化率, 阈值 3 m/s²)
  // 审查 P1-4：只在车速值变化时更新基准，用“车速值上次变化的时间”算 dt；
  // 原来每 200ms 无条件更新，车速 PID 约 0.5Hz 才变一次，1–2 秒攒的 Δv 除以 0.2s 高估 5–10 倍
  // P1-37: 自检期间且发动机未运转时跳过 (防演示值污染); 基准也冻结, 不拿演示值更新
  if (!(g_selfTest && !g_vd.engineOn)) {
    float spdMs = g_vd.speed / 3.6f;
    if (spdMs != g_vd.lastSpeedMs) {
      if (g_vd.lastSpeedMsAt != 0) {
        float dt = (int32_t)(now - g_vd.lastSpeedMsAt) / 1000.0f;
        if (dt > 0.2f && dt < 10.0f) {
          float a = (spdMs - g_vd.lastSpeedMs) / dt;
          if (a > 3.0f) g_vd.harshAccel++;
          else if (a < -3.0f) g_vd.harshBrake++;
        }
      }
      g_vd.lastSpeedMs = spdMs;
      g_vd.lastSpeedMsAt = now;
    }
  }

  // 0-100 计时 (P2-37: 边沿触发; P1-37: 自检期间且发动机未运转时跳过)
  // 启动条件: 车速从 <1 上升穿越 1km/h (边沿, 非 1-5km/h 电平窗口), 且要求 engineOn。
  // 注: 计时精度约等于车速刷新周期 (OBD 车速 PID 约 0.5Hz, 另有启动确认延迟)。
  // (0.5-1km/h 之间的采样也算"静止", 否则一次采样落在该区间会漏掉整个起步边沿。)
  // B1-0: 只冻结触发 —— 监听期间不启动新的 0-100 计时 (监听时的旧车速数据
  // 不得形成虚假记录); 进行中的计时/取消/完成判定不动, 不扩大 P1-35 冻结范围。
  float prevSpd = s_prevAccelSpeed;
  s_prevAccelSpeed = g_vd.speed;
  if (!(g_selfTest && !g_vd.engineOn)) {
    if (!listening && !g_vd.accelTiming && !g_vd.accelDone && g_vd.engineOn &&
        prevSpd < 1.0f && g_vd.speed >= 1.0f) {
      g_vd.accelTiming = true;
      g_vd.accelStartMs = now;
    }
    if (g_vd.accelTiming && g_vd.speed >= 100) {
      int32_t accMs = (int32_t)(now - g_vd.accelStartMs);
      g_vd.accelResult = accMs > 0 ? accMs / 1000.0f : 0;
      if (g_vd.accelBest == 0 || g_vd.accelResult < g_vd.accelBest)
        g_vd.accelBest = g_vd.accelResult;
      g_vd.accelTiming = false;
      g_vd.accelDone = true;
      Serial.printf("[ACCEL] 0-100: %.1f s\n", g_vd.accelResult);
    }
    if (g_vd.accelTiming && g_vd.speed < 0.5f) g_vd.accelTiming = false;
  }

  // P2-38: 水温未决时不做暖车结论。启动边沿水温无效则 warmActive=false、
  // s_warmDecided=false; 此处等水温首次有效到达, 或启动 30 秒后按冷启动兜底。
  // (30 秒兜底只定 warmActive, 不改 audio.cpp 的"启动后 60 秒"暖车报警规则。)
  if (g_vd.engineOn && !s_warmDecided) {
    if (obdPidValid(P_COOLANT)) {
      g_vd.warmActive = g_vd.coolant < 60;
      s_warmDecided = true;
    } else if ((int32_t)(now - g_vd.engineStartMs) > 30000) {
      g_vd.warmActive = true;
      s_warmDecided = true;
      Serial.println("[WARM] 水温 30s 未到, 按冷启动处理");
    }
  }
  // fix31 暖车成功 OR: 运行满 2 分钟 或 水温到 60, 满一个即成功
  // (横幅由 ui 闪 3 秒; 不语音播报不切页, 见 drive_ext)
  if (g_vd.warmActive && !s_warmDoneShown &&
      ((obdPidValid(P_COOLANT) && g_vd.coolant >= 60) ||
       (g_vd.engineStartMs != 0 && (int32_t)(now - g_vd.engineStartMs) >= 120000))) {
    g_vd.warmActive = false;
    s_warmDoneShown = true;
    Serial.println("[WARM] 暖车完成");
  }

  // 电瓶监测: 静置电压 + 打火最低电压
  // 审查 P1-5：静置电压只在“通电、转速为 0”时段采样（原来 gate 是 engineOn，
  // 采到的是打火跌落电压或充电电压）；打火最低电压用轮询峰值法（每 200ms 取最小值）
  if (!g_vd.engineOn && g_vd.voltage > 5.0f) {
    g_vd.battRestV = g_vd.voltage;  // 通电未启动 = 静置电压，打火前最后一次即为准
    g_vd.battCrankMinV = 0;         // 重新开始打火峰值跟踪
  }
  if (g_vd.engineOn && !g_vd.battSampledToday) {
    if (g_vd.battCrankMinV < 0.1f || g_vd.voltage < g_vd.battCrankMinV)
      g_vd.battCrankMinV = g_vd.voltage;
    if (g_vd.rpm > 500) {
      g_vd.battSampledToday = true;
      if (g_vd.battRestV > 5.0f)
        Serial.printf("[BATT] 静置 %.1fV 打火最低 %.1fV\n", g_vd.battRestV, g_vd.battCrankMinV);
      else
        Serial.printf("[BATT] 打火最低 %.1fV（上电时发动机已运转，无静置电压）\n", g_vd.battCrankMinV);
    }
  }

  // 夜间亮度: GPS 时钟判昼夜, 夜间 80%、白天 100%, 渐变 (uiTask 做 PWM)
  // 2026-12-02 17:07 用户定：夜间 60% -> 80%（153 -> 204）
  bool night = false;
  if (g_vd.clkValid) {
    night = (g_vd.clkHour >= 18 || g_vd.clkHour < 6);
  } else if (g_persist.lastGpsEpoch > 0) {
    uint32_t h = ((g_persist.lastGpsEpoch + 28800) / 3600) % 24;  // UTC epoch -> 北京时间 (B1)
    night = (h >= 18 || h < 6);
  }
  g_night = night;
  // 二期：只在昼夜切换时改背光目标（不每 200ms 写），避免覆盖框架
  // GetBacklight()（MCP 亮度工具）的人工设置；昼夜仍是主控。
  static bool s_lastNight = false;
  static bool s_blInit = false;
  if (!s_blInit || night != s_lastNight) {
    s_blInit = true;
    s_lastNight = night;
    uiSetBrightness(night ? 204 : 255);  // 夜间 80% = 204，白天 100% = 255
  }

  // GPS 时间持久化 (P2-44, 审查 P2-3): 有效时每 10 分钟存一次, 且时间变化才写,
  // 供无 GPS 时昼夜 fallback 用 (减闪存磨损; 熄火边沿另存一次, 见 engineOffEdge)
  if (g_vd.clkValid && g_vd.clkCalibrated &&
      (int32_t)(now - s_lastGpsSaveMs) > 600000) {
    s_lastGpsSaveMs = now;
    uint32_t ep = g_vd.clkEpoch;
    if (ep > 0 && ep != s_lastSavedEpoch) {
      s_lastSavedEpoch = ep;
      storeSaveGpsTime(ep);
    }
  }

  // 行车日志分钟采样 (P1-35: 监听期间暂停, 否则会记冻结的 OBD 值)
  if (!listening && g_vd.engineOn && (int32_t)(now - s_lastTripLogMs) > 60000) {
    s_lastTripLogMs = now;
    tripLogSample();
  }

  // fix23 深度休眠判定 (200ms 同频) + P1-01 置信度资格/静默核查:
  // 见 deepsleep.h 三路径与硬门控。见过 CAN 帧即标记 carSeen
  // (台架未见车永不自动睡, 防烧录失联)。
  if (canbusLastFrameMs() != 0 || g_vd.linked) deepSleepMarkCarSeen();
  {
    deepsleep::SleepInputs in;
    in.nowMs = now;
    in.bootMs = s_bootMs;
    in.carSeen = deepSleepCarSeen();
    in.inhibited = deepSleepInhibited();
    in.engineOn = g_vd.engineOn;
    // 硬门禁只认新鲜值: 有效且样本 <2 秒 (陈旧值不证明运转,
    // 也不证明停止; 停止资格走下方锁存证据)。
    in.rpmValid = obdPidValid(P_RPM) &&
                  (int32_t)(now - obdLastRpmOkMs()) < 2000;
    in.rpm = g_vd.rpm;
    in.speedValid = obdPidValid(P_SPEED) &&
                    (int32_t)(now - obdLastSpeedOkMs()) < 2000;
    in.speed = g_vd.speed;
    in.voltValid = obdPidValid(P_VOLT) &&
                   (int32_t)(now - obdPidLastOkMs(P_VOLT)) < 3000;
    in.voltage = g_vd.voltage;
    // fix30 P1: GPS 新鲜车速硬门控 + 语音活动计活动。
    {
      uint32_t lastFix = gpsLastFixMs();
      in.gpsSpeedValid = g_vd.gpsFix && lastFix != 0 &&
                         (int32_t)(now - lastFix) < 2000;
      in.gpsSpeedKmh = g_vd.gpsSpeed;
      GaugeChatState chat = GaugeBridge::GetInstance().GetChatState();
      in.voiceActive = chat == GaugeChatState::Listening ||
                       chat == GaugeChatState::Speaking ||
                       chat == GaugeChatState::Thinking ||
                       chat == GaugeChatState::Connecting;
      // 聊天期间持续刷新活动时刻: 聊完还要静默满 5 分钟才睡,
      // 不会一结束对话就满足静默条件立即睡。
      static uint32_t s_lastVoiceMs = 0;
      if (in.voiceActive) s_lastVoiceMs = now;
      if (s_lastVoiceMs > s_lastSerialCmdMs) s_lastSerialCmdMs = s_lastVoiceMs;
    }
    in.listening = (g_mode == MODE_CAN_LISTEN);
    in.selfTest = g_selfTest;
    in.farewellActive = uiFarewellActive();
    in.engOffEdgeMs = s_engOffEdgeMs;
    in.lastCanMs = canbusLastFrameMs();
    uint32_t actBtn = inputLastActivityMs();
    in.lastActivityMs = actBtn > s_lastSerialCmdMs ? actBtn : s_lastSerialCmdMs;
    in.timerWake = deepSleepTimerWake();
    in.confidence = s_confidence;
    in.stopEvidenceLatched = s_stopEvidenceLatched;
    in.ranSinceStopConfirmed = s_ranSinceStopConfirmed;

    if (deepSleepSilentActive()) {
      // 定时唤醒静默核查: 不亮屏/不自检/不出声, 只看活动。
      deepsleep::SilentInputs si;
      si.nowMs = now;
      si.bootMs = s_bootMs;
      si.carSeen = in.carSeen;
      si.canSeen = in.lastCanMs != 0;
      si.linked = g_vd.linked;
      si.voltFresh = in.voltValid;
      si.activity = in.lastActivityMs != 0;
      si.gpsMoving = in.gpsSpeedValid &&
                     in.gpsSpeedKmh > deepsleep::kGpsMovingKmh;
      si.confidence = s_confidence;
      deepsleep::SilentOutcome outcome = deepsleep::decideSilentCheck(si);
      if (outcome == deepsleep::SilentOutcome::EXIT_ACTIVITY) {
        exitSilentCheck(false);
      } else if (outcome == deepsleep::SilentOutcome::EXIT_FAILSAFE) {
        exitSilentCheck(true);
      } else if (outcome == deepsleep::SilentOutcome::RESLEEP) {
        Serial.println("[SLEEP] 静默核查无活动, 快速再睡");
        storeSaveTotals();
        storeSavePage(g_page);
        deepSleepEnter(0);  // 默认 30 分钟定时唤醒; 不返回
      }
      // CONTINUE: 继续静默, 本拍不走常规休眠判定。
    } else {
      deepsleep::SleepReason reason = deepsleep::decideSleep(in);
      if (reason != deepsleep::SleepReason::NONE) {
        Serial.printf("[SLEEP] 自动深度休眠 reason=%d (熄火%lu秒 CAN静默%lu秒)\n",
                      (int)reason,
                      (unsigned long)(s_engOffEdgeMs ? (now - s_engOffEdgeMs) / 1000 : 0),
                      (unsigned long)(in.lastCanMs ? (now - in.lastCanMs) / 1000 : 0));
        // 睡前存状态: 页/累计 (生日/行程汇总已在 NVS/熄火边沿存过)。
        storeSaveTotals();
        storeSavePage(g_page);
        deepSleepEnter(0);  // 默认 30 分钟定时唤醒; 不返回
      }
    }
  }
  // 二期：桥 Tick（快照更新 / 报警检测 / 熄火行程总结 / 小智页 20s 回落），与 derivedTask 同频 200ms
  GaugeBridge::GetInstance().Tick();
}

// ---------------- 仪表任务（二期：setup/loop 改 FreeRTOS 任务） ----------------
static void gaugeTaskSetup() {
  bootDiagInit();  // R-03 第二版诊断补丁：启动时记录复位原因 + 启动计数（RTC 内存）
  // SHOT v3 统一 RX 解析器队列（GPT P1）：须在 Serial.begin() 创建
  // serialReaderTask 之前建好，否则解析器收到字节时队列为空、命令/响应丢失。
  // s_shotRxQueue：解析器 → usbTxTask（最终 ACK / NAK，每项 3 字节，320 项：
  // NAK 一帧最多 300 项、解析器在帧尾一次性全推入，队列必须一次装下整单，
  // 否则满后丢弃会导致重发清单缺块；usbTxTask 边收边消费，不会积压）。
  // s_cmdLineQueue：解析器 → serialTask（整行命令 64 字节，16 行足够：人工输入低速）。
  if (!s_shotRxQueue) s_shotRxQueue = xQueueCreate(320, sizeof(ShotRxItem));
  if (!s_cmdLineQueue) s_cmdLineQueue = xQueueCreate(16, 64);
  Serial.begin(115200);
  delay(500);
  Serial.println();
  Serial.println("========================================");
  Serial.println("逍客 OBD 仪表 v2.0 (ES3N28P + 小智合一)");
  Serial.println("12 页: 公路之王/机车风/弧形/弧形新页/转速页/健康/GPS/GT3/Retro/简表/小智/系统诊断");
  Serial.println("串口 HELP 看命令列表");
  Serial.println("========================================");
  // R-03 第二版诊断补丁：启动时打印复位原因 + 启动计数（与诊断页 PAGE 13 同源，
  // 串口日志来不及读时以 LCD 为准；纯日志行，不改通信逻辑）。
  Serial.printf("[BOOT] #%lu RST %s\n", (unsigned long)bootDiagCount(),
                bootDiagResetReasonName());
  s_bootMs = millis();  // fix23
  deepSleepInit();      // fix23: 唤醒原因/RTC 计数 (Serial 已起)
  inputBegin();  // 单按钮 IO3 + BOOT 调试 (见 input.cpp)
  storeBegin();
  // N2: storeBegin() 保持 void 接口; 调用方经 storeNvsOk() 检查初始化结果
  // (begin 失败时 storeBegin 内已跳过迁移与读取, 此处只打日志告警)。
  if (!storeNvsOk())
    Serial.println("[SETUP] NVS 初始化失败, 持久化不可用 (本次开机只用 RAM 默认值, 换页/里程不保存)");
  storageCleanupIfNeeded();  // 开机检查一次存储用量
  rgbLedBegin();  // 背面 WS2812B RGB 灯（GPIO42; 静默核查期保持灭, loop 不跑 rgbLedTask）
  audioBegin();   // ES8311 暖车报警喇叭 (B13; ES8311 无应答时只打日志, 不影响其他功能)
  // P1-01: 定时唤醒静默核查暗启动 (背光 0+面板睡眠), GPS 保持
  // 待机不唤醒; 有活动退出静默时再唤醒面板/GPS 并跑自检。
  uiBegin(deepSleepSilentActive());
  obdBegin();
  gpsBegin(!deepSleepSilentActive());
  dsBegin();
  // 恢复上次页面 (F1: NVS lastPage==12 是小智页, 启动不恢复进小智页,
  // 回落 King 并把 NVS 同步修正为 King, 不能只改 RAM; 0-11 正常恢复,
  // 13 恢复诊断页, 非法页码仍按原规则回 King。storeBegin() 已执行,
  // NVS 可写; PAGE_KING==0, 故 `: PAGE_KING` 与原 `: 0` 等价, 按 GPT
  // 写法统一用 PAGE_KING。(uint8_t) 强制转换只为消除 -Wextra 的枚举与非枚举
  // 条件表达式警告, 值不变; 不加会新增一条本次引入的警告。
  // F2 由此一并解决, 不加启动语音/StartListening。)
  g_page = g_persist.lastPage < PAGE_COUNT ? g_persist.lastPage : (uint8_t)PAGE_KING;
  if (g_page == PAGE_XIAOZHI) {
    g_page = PAGE_KING;
    storeSavePage(PAGE_KING);
  }
  // 开机自检 (约 6 秒, 按换页键跳过)。P1-01: 静默核查期不自检,
  // 退出静默转正常开机时由 exitSilentCheck 补跑。
  if (!deepSleepSilentActive()) uiSetSelfTest(true);
  Serial.printf("[SETUP] 恢复页面 %d, %s\n", g_page + 1,
                deepSleepSilentActive() ? "静默核查中" : "自检开始");
  printHelp();
  heapProbe("P1");  // B-14 临时测试打点（测试用，用后删除）：gaugeTaskSetup 完成，帧缓冲已建
}

static void gaugeTaskLoop() {
  serialTask();
  // fix23 唤醒反馈: 唤醒词/长按命中 -> 滴一声 + 切小智页 (覆盖层
  // 由小智页绘制)。已在小智页只滴一声。wakeEntry 由桥侧状态迁移
  // 后的 20 秒空闲回落同口径: 切页走 uiEnterXiaozhiPage 记回落页。
  // P1-01: 静默核查期不滴声不切页 (小智核心亦未启动, 正常不会有
  // 唤醒反馈; 此处防御性吞掉)。
  if (GaugeBridge::GetInstance().TakeWakeFeedbackPending() &&
      !deepSleepSilentActive()) {
    audioPageBeep();
    // fix31: 按钮触发只滴一声+横幅反馈, 不切小智页
    GaugeBridge::GetInstance().OnChatActivity();
  }
  inputTask();       // 单按钮 IO3 状态机 (短按/长按 1 秒/长按 3 秒)
  inputBootTask();   // BOOT 键调试切页
  // 二期：语音/MCP 切页（跨任务经 pending 页）
  uint8_t pending = GaugeBridge::GetInstance().TakePendingPage();
  if (pending != 0xFF) {
    if (pending == PAGE_XIAOZHI) {
      GaugeBridge::GetInstance().WakeXiaozhi();
    } else {
      uiSetPage(pending);
      storeSavePage(pending);
    }
  }
  if (g_mode == MODE_CAN_LISTEN) {
    canListenTask();
  } else {
    obdTask();
    dtcThrottleTick(millis());  // 故障码节流读取 (每 30 秒, 仅怠速/熄火通电时)
  }
  canbusTick();  // P1-11: CAN 信号超时清理 (每 loop)
  gpsTask();
  dsTask();
  derivedTask();
  // P1-01: 静默核查期不跑 RGB/报警声/历史采样/UI 绘制 (面板已
  // 睡眠、背光关、功放禁用); OBD/CAN/GPS 监听与 derivedTask 的
  // 活动裁决照常。退出静默后下一拍自动恢复。
  if (!deepSleepSilentActive()) {
    rgbLedTask();  // 背面 RGB 灯联动（约 21ms 一次，P2-32）
    audioBeepTask();  // 暖车报警喇叭 (B13; 条件不满足时不发声)
    // 曲线历史采样 (每 100ms)
    if (millis() - s_lastHistMs > 100) {
      s_lastHistMs = millis();
      uiSampleHistory();
    }
    uiTask();
  }
  // B-14 临时测试打点 P6（测试用，用后删除）：自 gaugeTaskSetup 完成起每 60 秒打一次、
  // 共 10 次（10 分钟），随后做一次堆完整性检查；只读观测，不分配。
  {
    static bool s_heapP6Init = false;
    static uint32_t s_heapP6LastMs = 0;
    static uint8_t s_heapP6Count = 0;
    uint32_t now = millis();
    if (!s_heapP6Init) { s_heapP6Init = true; s_heapP6LastMs = now; }
    if (s_heapP6Count < 10 && (uint32_t)(now - s_heapP6LastMs) >= 60000) {
      s_heapP6LastMs = now;
      s_heapP6Count++;
      heapProbe("P6");
      if (s_heapP6Count == 10) heapProbeIntegrity();
    }
  }
}

static void gaugeTask(void* arg) {
  (void)arg;
  // 初始化阶段保护策略: gaugeTaskSetup() 期间本任务尚未订阅 Task WDT,
  // setup 卡死不会被 WDT 复位 (只有 idle 任务的 WDT 检查还在, 它查的
  // 不是本任务)。这是刻意的取舍: setup 含 delay(500)/NVS/自检初始化
  // 等不可预知时长的阻塞, 若 setup 前就订阅, 正常慢启动可能误触发
  // 10 秒 PANIC 复位、进复位循环; 代价是 setup 期卡死只能靠人工断电
  // 或串口日志定位。setup 返回后立即订阅, 运行期死锁/饿死才由 WDT
  // 兜底。不要把订阅挪到 setup 之前, 除非先给 setup 每段加喂狗并
  // 实测最慢启动时长。
  gaugeTaskSetup();
  // fix22: gauge任务订阅Task WDT (10s, config.json开PANIC)。死锁/饿死冻屏
  // 变自动复位+留复位原因。每轮loop喂狗, loop正常节拍毫秒级,
  // 长阻塞段 (清码复读/串口) 远小于10s。
  // 订阅失败必须可识别: 置标志+打日志, 之后不喂狗 (未订阅喂狗只会
  // 每轮刷 ESP_ERR_NOT_FOUND), 仪表照常跑但明确处于无 WDT 保护状态。
  esp_err_t wdtErr = esp_task_wdt_add(nullptr);
  g_gaugeWdtLastErr = (int32_t)wdtErr;
  g_gaugeWdtSubscribed = (wdtErr == ESP_OK);
  if (wdtErr != ESP_OK) {
    ESP_LOGE("gauge", "esp_task_wdt_add failed: %s, gauge runs WITHOUT WDT",
             esp_err_to_name(wdtErr));
    Serial.printf("[GAUGE] WDT 订阅失败 err=%ld, 仪表无看门狗保护\n",
                  (long)wdtErr);
  }
  bool wdtResetFailLogged = false;
  for (;;) {
    gaugeTaskLoop();
    if (g_gaugeWdtSubscribed) {
      esp_err_t resetErr = esp_task_wdt_reset();
      if (resetErr != ESP_OK) {
        g_gaugeWdtLastErr = (int32_t)resetErr;
        g_gaugeWdtResetFailures = g_gaugeWdtResetFailures + 1;
        if (!wdtResetFailLogged) {  // 只打首例, 计数走 USBSTAT, 防刷屏
          wdtResetFailLogged = true;
          ESP_LOGE("gauge", "esp_task_wdt_reset failed: %s",
                   esp_err_to_name(resetErr));
          Serial.printf("[GAUGE] WDT 喂狗失败 err=%ld (后续只计数)\n",
                        (long)resetErr);
        }
      }
    }
    // fix29 C2: CONFIG_FREERTOS_HZ=100 时 pdMS_TO_TICKS(2)=0,
    // vTaskDelay(0) 不让出 CPU, 本任务 (优先级 5) 忙等空转抢占
    // 低优先级任务。保底 1 tick: HZ=100 时让出到下一 tick 边界
    // (0-10ms), HZ 提高后仍为 2ms。循环职责是串口/按键/OBD/GPS
    // 轮询 + uiTask (自身 33ms 门控 30fps), 多等 <=10ms 不降帧率;
    // 按键已改边沿锁存 (input.cpp fix29 C1), 轮询变疏不丢短按。
    TickType_t loopDelay = pdMS_TO_TICKS(2);
    if (loopDelay == 0) loopDelay = 1;
    vTaskDelay(loopDelay);
  }
}

// 板子启动时调一次（es3n28p_gauge_board.cc）
void gaugeStartTask() {
  // 栈 16KB：仪表任务跑 UI 绘制（GT7 调用链深）+ OBD + GPS + 桥 Tick，
  // Arduino 默认 loop 任务栈 8KB，二期合一后留足余量防栈溢出。
  BaseType_t ret = xTaskCreate(gaugeTask, "gauge", 16384, nullptr, 5, &g_heapGaugeTaskHandle);  // B-14：留句柄测栈高水位
  if (ret != pdPASS) {
    // 可识别故障态: 置标志 + ESP_LOGE。不能只打 Serial——Serial.begin()
    // 在 gaugeTaskSetup() 里, 任务没建起来时那行大概率丢失, 诊断页
    // 同样由仪表任务绘制也指望不上; 小智侧仍活着, 靠日志/标志定位。
    g_gaugeTaskCreateFailed = true;
    g_heapGaugeTaskHandle = nullptr;
    ESP_LOGE("gauge", "gauge task create FAILED (stack 16384), gauge UI dead");
    Serial.println("[GAUGE] 仪表任务创建失败");
  }
  // D-05 SHOT v3：独立 USB 发送任务（usbTxTask）。只负责 SHOT 二进制发送与
  // 主机最终响应等待；即使 USB CDC 内部阻塞，阻塞的也只是本任务，仪表任务不受影响。
  // 栈 4096：块头/响应小缓冲 + Serial 调用链；平时阻塞在任务通知上，不占 CPU。
  // 与 gaugeTask 同优先级 5：发送是突发式（每块 512 字节单向流），不饿死仪表。
  ret = xTaskCreate(usbTxTask, "shot_tx", 4096, nullptr, 5, &g_shotTxTask);
  if (ret != pdPASS) {
    Serial.println("[GAUGE] SHOT 发送任务创建失败");
  } else {
    s_usbTxTaskHandle = g_shotTxTask;
  }
  // 32 号报告第 4/5 项: 联网取数任务 (天气 Open-Meteo + 家里服务公开接口),
  // 在线时每 30 分钟取一次; 独立低优先级任务, 不挡仪表 UI。
  netfetchStartTask();
}

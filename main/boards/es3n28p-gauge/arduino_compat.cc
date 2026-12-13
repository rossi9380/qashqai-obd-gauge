// Copyright (c) 2026 抖音搜索啊赛 (Douyin search Asai) / rossi9380 - Qashqai OBD Gauge (see NOTICE / LICENSE)
// ============================================================
// Arduino 兼容垫片实现（只供 es3n28p-gauge 板的仪表代码使用）
// Serial：USB CDC 控制台；Serial0：GPS UART0；旧 LEDC API；attachInterrupt。
// ============================================================
#include "Arduino.h"

#include <unistd.h>
#include <errno.h>  // R-03 诊断：serialReaderTask 记录 read() errno
#include <freertos/queue.h>
#include <driver/uart.h>
#include <driver/ledc.h>
#include <esp_log.h>
#include "esp_vfs_cdcacm.h"              // D-05 SHOT v2：行尾模式设置（公开 API）
#include "esp_private/usb_console.h"     // D-05 SHOT v2：canWriteNow()（只读 bool）
#include <esp_attr.h>                    // R-03 第二版诊断补丁：RTC_NOINIT_ATTR（启动计数存 RTC noinit 内存，跨复位保留）

static const char* TAG = "arduino_compat";

// noInterrupts()/interrupts() 共用的临界区 mux（Arduino.h 里声明，只定义一次）。
portMUX_TYPE arduino_irq_mux = portMUX_INITIALIZER_UNLOCKED;

// ESP 对象实例（Arduino.h 里声明，只定义一次）。
EspClass ESP;

// ---------------- attachInterrupt ----------------
static bool s_isrServiceInstalled = false;
void arduino_attachInterrupt(uint8_t pin, void (*isr)(), int mode) {
  if (!s_isrServiceInstalled) {
    gpio_install_isr_service(0);
    s_isrServiceInstalled = true;
  }
  gpio_set_intr_type((gpio_num_t)pin,
                     mode == FALLING ? GPIO_INTR_NEGEDGE
                     : mode == RISING ? GPIO_INTR_POSEDGE
                                      : GPIO_INTR_ANYEDGE);
  gpio_isr_handler_add((gpio_num_t)pin, (gpio_isr_t)isr, nullptr);
}

// ---------------- USB CDC 诊断统计（R-03 第一阶段，Arduino.h 声明） ----------------
// 实例零初始化；所有更新走 usbDiagAdd/usbDiagSet（原子内建），统计函数内禁 printf。
UsbDiagStats g_usbDiagStats = {};
void usbDiagSnapshot(UsbDiagStats* out) {
  if (!out) return;
  out->app_tx_calls = usbDiagGet(&g_usbDiagStats.app_tx_calls);
  out->app_tx_dropped_calls = usbDiagGet(&g_usbDiagStats.app_tx_dropped_calls);
  out->app_tx_requested_bytes = usbDiagGet(&g_usbDiagStats.app_tx_requested_bytes);
  out->app_tx_accepted_bytes = usbDiagGet(&g_usbDiagStats.app_tx_accepted_bytes);
  out->app_tx_dropped_bytes = usbDiagGet(&g_usbDiagStats.app_tx_dropped_bytes);
  out->app_tx_last_ms = usbDiagGet(&g_usbDiagStats.app_tx_last_ms);
  out->app_tx_nonempty_calls = usbDiagGet(&g_usbDiagStats.app_tx_nonempty_calls);
  out->app_tx_nonempty_bytes = usbDiagGet(&g_usbDiagStats.app_tx_nonempty_bytes);
  out->tx_flush_calls = usbDiagGet(&g_usbDiagStats.tx_flush_calls);
  out->rx_read_calls = usbDiagGet(&g_usbDiagStats.rx_read_calls);
  out->rx_bytes = usbDiagGet(&g_usbDiagStats.rx_bytes);
  out->rx_zero_count = usbDiagGet(&g_usbDiagStats.rx_zero_count);
  out->rx_error_count = usbDiagGet(&g_usbDiagStats.rx_error_count);
  out->rx_last_errno = usbDiagGet(&g_usbDiagStats.rx_last_errno);
  out->rx_zero_streak = usbDiagGet(&g_usbDiagStats.rx_zero_streak);
  out->rx_zero_streak_start_ms = usbDiagGet(&g_usbDiagStats.rx_zero_streak_start_ms);
  out->rx_last_byte_ms = usbDiagGet(&g_usbDiagStats.rx_last_byte_ms);
  out->rx_parsed_bytes = usbDiagGet(&g_usbDiagStats.rx_parsed_bytes);
  out->rx_cmd_lines = usbDiagGet(&g_usbDiagStats.rx_cmd_lines);
  out->rx_shot_bytes = usbDiagGet(&g_usbDiagStats.rx_shot_bytes);
  out->usbprobe_sent = usbDiagGet(&g_usbDiagStats.usbprobe_sent);
  out->usbprobe_last_ms = usbDiagGet(&g_usbDiagStats.usbprobe_last_ms);
}

// ---------------- 启动诊断（R-03 第二版诊断补丁，GPT 建议） ----------------
// 启动时记录复位原因 + 启动计数。只读诊断，不改通信逻辑，不碰 USB。
// RTC noinit 内存（.rtc_noinit）：复位后保留（软件/看门狗/EN 引脚复位都保留），
// 断电后内容不定——magic 校验，不对就从 1 重新计。注意：RTC_DATA_ATTR 只在
// 深睡眠唤醒后保留，芯片复位会重初始化（IDF 6.1 esp_attr.h），不能用于跨复位
// 计数，故用 RTC_NOINIT_ATTR。esp_reset_reason() 读的是启动时锁存的复位原因寄存器，
// 启动后随时可读，值不变；此处只在启动时读一次存下来。
// 语义：boot count 是“本次启动是第几次启动”（1 起）；复位原因短名 ≤9 字，
// 行宽核算见 diagpage.cpp 的 SRC_SYS_BOOT（最长 "BOOT 99999 RST BROWNOUT"=24 字）。
#define BOOT_DIAG_MAGIC 0xB007D1A6u
RTC_NOINIT_ATTR static uint32_t s_bootCountRtc = 0;
RTC_NOINIT_ATTR static uint32_t s_bootMagicRtc = 0;
static esp_reset_reason_t s_bootResetReason = ESP_RST_UNKNOWN;
static uint32_t s_bootCount = 0;
static bool s_bootDiagInitDone = false;

void bootDiagInit() {
  if (s_bootDiagInitDone) return;  // 只记一次（gaugeTaskSetup 只调一次，防重入多计）
  s_bootDiagInitDone = true;
  s_bootResetReason = esp_reset_reason();
  if (s_bootMagicRtc != BOOT_DIAG_MAGIC) {
    s_bootMagicRtc = BOOT_DIAG_MAGIC;
    s_bootCountRtc = 0;
  }
  s_bootCountRtc++;
  s_bootCount = s_bootCountRtc;
}

uint32_t bootDiagCount() { return s_bootCount; }

const char* bootDiagResetReasonName() {
  switch (s_bootResetReason) {
    case ESP_RST_UNKNOWN: return "UNKNOWN";
    case ESP_RST_POWERON: return "PWRON";
    case ESP_RST_EXT: return "EXT";
    case ESP_RST_SW: return "SW";
    case ESP_RST_PANIC: return "PANIC";
    case ESP_RST_INT_WDT: return "INTWDT";
    case ESP_RST_TASK_WDT: return "TSKWDT";
    case ESP_RST_WDT: return "WDT";
    case ESP_RST_DEEPSLEEP: return "SLEEP";
    case ESP_RST_BROWNOUT: return "BROWNOUT";
    case ESP_RST_SDIO: return "SDIO";
    case ESP_RST_USB: return "USB";
    case ESP_RST_JTAG: return "JTAG";
    case ESP_RST_EFUSE: return "EFUSE";
    case ESP_RST_PWR_GLITCH: return "PWRGLITCH";
    case ESP_RST_CPU_LOCKUP: return "LOCKUP";
    default: return "?";
  }
}

bool bootDiagResetReasonAbnormal() {
  // 只有干净上电是预期内；其他任何复位原因在 R-03 诊断期间都值得看一眼。
  // USB=USB 外设复位芯片（ROM 的 DTR/RTS 处理疑似路径），EXT=外部 EN 引脚
  // （硬件自动下载电路疑似路径），WDT/PANIC/掉电/锁死同理。
  return s_bootResetReason != ESP_RST_POWERON;
}

// ---------------- SHOT v2 传输门控（gauge/main.cpp 定义标志与任务句柄） ----------------
// 传输期间只放行 usbTxTask 的 Serial 输出，其他任务的输出直接丢弃
// （调用方收到“假装写出”的长度，不会因此重试或报错），防止日志字节混入二进制流。
// ESP_LOG 不走 ArduinoSerial，另由传输期间 esp_log_level_set(NONE) 屏蔽。
static bool shotTxGateAllow() {
  if (!g_shotTxActive) return true;
  return xTaskGetCurrentTaskHandle() == g_shotTxTask;
}

// ---------------- Serial（USB CDC） ----------------
// SHOT v3（GPT P1）：读任务是唯一 stdin 读者，字节直接喂统一 RX 解析器
// rxParserFeed()（gauge/main.cpp 定义），不再经过共享 FreeRTOS 队列。
// v2 的共享 RX 队列 + serialTask 传输期停读是设计缺陷：ACK 正是在传输期
// 到达，停读等于把 ACK 挡在门外；且 usbTxTask 直接读 STDIN 与 serialTask
// 抢同一输入流。v3 只有一个消费点（解析器），再无两个任务抢输入流。

static bool s_serialReaderStarted = false;

static void serialReaderTask(void* arg) {
  (void)arg;
  uint8_t buf[64];
  for (;;) {
    ssize_t n = read(STDIN_FILENO, buf, sizeof(buf));
    usbDiagAdd(&g_usbDiagStats.rx_read_calls, 1);  // R-03 诊断
    if (n > 0) {
      usbDiagAdd(&g_usbDiagStats.rx_bytes, (uint32_t)n);  // R-03 诊断
      usbDiagSet(&g_usbDiagStats.rx_last_byte_ms, millis());  // R-03 诊断
      usbDiagSet(&g_usbDiagStats.rx_zero_streak, 0);  // R-03 诊断：收到字节，连续 0 清零
      for (ssize_t i = 0; i < n; i++) {
        rxParserFeed(buf[i]);  // 统一 RX 解析器：SHOT 响应 / 命令行分流
      }
    } else if (n < 0) {
      // R-03 诊断：记录错误次数与 errno（read()==0 不等同于 USB 断开，须结合看）。
      usbDiagAdd(&g_usbDiagStats.rx_error_count, 1);
      usbDiagSet(&g_usbDiagStats.rx_last_errno, (uint32_t)errno);
      // stdin 读错：等一会再试，避免空转
      vTaskDelay(pdMS_TO_TICKS(50));
    }
    // n == 0：EOF，短暂让出
    if (n == 0) {
      // R-03 诊断：连续返回 0 的次数与起始时刻（判决“TX 停时 RX 是否还在读”）。
      if (usbDiagGet(&g_usbDiagStats.rx_zero_streak) == 0) {
        usbDiagSet(&g_usbDiagStats.rx_zero_streak_start_ms, millis());
      }
      usbDiagAdd(&g_usbDiagStats.rx_zero_count, 1);
      usbDiagAdd(&g_usbDiagStats.rx_zero_streak, 1);
      vTaskDelay(pdMS_TO_TICKS(10));
    }
  }
}

void ArduinoSerial::begin(unsigned long baud) {
  (void)baud;  // USB CDC 无波特率概念；控制台已由 IDF 在启动时初始化
  if (!s_serialReaderStarted) {
    // D-05 SHOT v2：控制台行尾改 LF（双向），二进制传输不再被 VFS 改写。
    // 实测依据：sdkconfig 默认 TX=CRLF、RX=CR；vfs_cdcacm.c 的 cdcacm_write 会把
    // 二进制里的 0x0A 扩成 0x0D 0x0A，cdcacm_read 会把入向 0x0D 改成 0x0A。
    // 2026-12-07 第一次 SHOT 抓图正好多 9 字节、CRC 对不上，就是 CRLF 扩写所致
    // （9 个值为 0x0A 的像素字节各被扩成 2 字节；旧脚本的“删 9 连续字节”暴力验证
    // 覆盖不到散落的 9 个插入点，故无一对上）。改 LF 后双向字节透明；
    // 文本日志仍以 \n 断行，shot.py、HELP 探活等工具不受影响。
    esp_vfs_dev_cdcacm_set_tx_line_endings(ESP_LINE_ENDINGS_LF);
    esp_vfs_dev_cdcacm_set_rx_line_endings(ESP_LINE_ENDINGS_LF);
    xTaskCreate(serialReaderTask, "serial_rx", 2048, nullptr, 5, nullptr);
    s_serialReaderStarted = true;
  }
}

int ArduinoSerial::available() {
  // SHOT v3：读方向已改走统一 RX 解析器（rxParserFeed），不再有共享 RX 队列；
  // 本接口保留仅为兼容，恒返回 0（无任何代码再用它消费输入）。
  return 0;
}

int ArduinoSerial::read() {
  // SHOT v3：同 available()，恒返回 -1（输入只由解析器消费）。
  return -1;
}

// R-03 诊断补丁（LCD 诊断页显示用）：记录一次进入 stdio 的写操作。
// 只在非门控丢弃路径调用；requested==0（空写）时不更新 LAST TX、不计
// NONEMPTY，避免空写让统计看起来仍活跃。accepted 是 stdio 接受字节。
// 注意：print(int/long/float) 委托给 printf()，由 printf() 处统一记录，
// 这里不另行记录（防重复计）；println(s/v) 的字符串/数字部分由 print() 计，
// 这里只记录其直接 fputc('\n') 的 1 字节。
static inline void usbDiagNoteTx(uint32_t requested, uint32_t accepted) {
  if (requested == 0) return;
  usbDiagSet(&g_usbDiagStats.app_tx_last_ms, millis());
  usbDiagAdd(&g_usbDiagStats.app_tx_nonempty_calls, 1);
  usbDiagAdd(&g_usbDiagStats.app_tx_nonempty_bytes, accepted);
}

size_t ArduinoSerial::write(uint8_t b) {
  // R-03 诊断：只计数，不改行为（返回值与门控语义与原来完全一致）。
  if (!shotTxGateAllow()) {
    usbDiagAdd(&g_usbDiagStats.app_tx_dropped_calls, 1);
    usbDiagAdd(&g_usbDiagStats.app_tx_dropped_bytes, 1);
    return 1;  // SHOT v2 传输中：非发送任务输出丢弃
  }
  usbDiagAdd(&g_usbDiagStats.app_tx_calls, 1);
  usbDiagAdd(&g_usbDiagStats.app_tx_requested_bytes, 1);
  size_t ret = (size_t)fwrite(&b, 1, 1, stdout);
  usbDiagAdd(&g_usbDiagStats.app_tx_accepted_bytes, (uint32_t)ret);
  usbDiagNoteTx(1, (uint32_t)ret);  // R-03 LCD 诊断补丁：非空写记 LAST TX/NONEMPTY
  return ret;
}

size_t ArduinoSerial::write(const uint8_t* buf, size_t len) {
  if (!buf || len == 0) return 0;
  // R-03 诊断：只计数，不改行为。
  if (!shotTxGateAllow()) {
    usbDiagAdd(&g_usbDiagStats.app_tx_dropped_calls, 1);
    usbDiagAdd(&g_usbDiagStats.app_tx_dropped_bytes, (uint32_t)len);
    return len;  // SHOT v2 传输中：非发送任务输出丢弃
  }
  usbDiagAdd(&g_usbDiagStats.app_tx_calls, 1);
  usbDiagAdd(&g_usbDiagStats.app_tx_requested_bytes, (uint32_t)len);
  size_t ret = fwrite(buf, 1, len, stdout);
  usbDiagAdd(&g_usbDiagStats.app_tx_accepted_bytes, (uint32_t)ret);
  usbDiagNoteTx((uint32_t)len, (uint32_t)ret);  // R-03 LCD 诊断补丁
  return ret;
}

// D-05 SHOT v2：只读提示（不作可靠反压依据）。true = 当前可无阻塞写入
// （基于 cdc_acm_irq_tx_ready 的 bool）；false 只表示此刻可能阻塞。
// 不映射成字节数、不替代 ACK 流控。VFS 写恒返回请求长度，字节数无意义。
bool ArduinoSerial::canWriteNow() {
  return esp_usb_console_write_available();
}

size_t ArduinoSerial::print(const char* s) {
  if (!s) return 0;
  // R-03 诊断：只计数，不改行为。fputs 返回值不是字节数（成功为非负、失败为
  // EOF），故成功时 accepted 按请求字节计、失败计 0，并在头文件里如实注明。
  if (!shotTxGateAllow()) {
    usbDiagAdd(&g_usbDiagStats.app_tx_dropped_calls, 1);
    usbDiagAdd(&g_usbDiagStats.app_tx_dropped_bytes, (uint32_t)strlen(s));
    return strlen(s);  // SHOT v2 传输中：非发送任务输出丢弃
  }
  usbDiagAdd(&g_usbDiagStats.app_tx_calls, 1);
  size_t len = strlen(s);
  usbDiagAdd(&g_usbDiagStats.app_tx_requested_bytes, (uint32_t)len);
  int r = fputs(s, stdout);
  if (r != EOF) usbDiagAdd(&g_usbDiagStats.app_tx_accepted_bytes, (uint32_t)len);
  usbDiagNoteTx((uint32_t)len, r != EOF ? (uint32_t)len : 0);  // R-03 LCD 诊断补丁
  return (size_t)r;
}

size_t ArduinoSerial::print(int v) {
  // R-03 诊断：本方法原来就没有门控检查（与 print(const char*) 不一致，旧行为，
  // 本轮只加统计不改）；vprintf 返回值是字符数，可直接当字节计。
  usbDiagAdd(&g_usbDiagStats.app_tx_calls, 1);
  int r = printf("%d", v);
  if (r >= 0) {
    usbDiagAdd(&g_usbDiagStats.app_tx_requested_bytes, (uint32_t)r);
    usbDiagAdd(&g_usbDiagStats.app_tx_accepted_bytes, (uint32_t)r);
  }
  return (size_t)r;
}

size_t ArduinoSerial::print(long v) {
  // R-03 诊断：同 print(int)，只计数不改行为。
  usbDiagAdd(&g_usbDiagStats.app_tx_calls, 1);
  int r = printf("%ld", v);
  if (r >= 0) {
    usbDiagAdd(&g_usbDiagStats.app_tx_requested_bytes, (uint32_t)r);
    usbDiagAdd(&g_usbDiagStats.app_tx_accepted_bytes, (uint32_t)r);
  }
  return (size_t)r;
}

size_t ArduinoSerial::print(float v, int decimals) {
  // R-03 诊断：同 print(int)，只计数不改行为。
  usbDiagAdd(&g_usbDiagStats.app_tx_calls, 1);
  int r = printf("%.*f", decimals, (double)v);
  if (r >= 0) {
    usbDiagAdd(&g_usbDiagStats.app_tx_requested_bytes, (uint32_t)r);
    usbDiagAdd(&g_usbDiagStats.app_tx_accepted_bytes, (uint32_t)r);
  }
  return (size_t)r;
}

size_t ArduinoSerial::println() {
  // R-03 诊断：只计数，不改行为。
  if (!shotTxGateAllow()) {
    usbDiagAdd(&g_usbDiagStats.app_tx_dropped_calls, 1);
    usbDiagAdd(&g_usbDiagStats.app_tx_dropped_bytes, 1);
    return 1;  // SHOT v2 传输中：非发送任务输出丢弃
  }
  usbDiagAdd(&g_usbDiagStats.app_tx_calls, 1);
  usbDiagAdd(&g_usbDiagStats.app_tx_requested_bytes, 1);
  int r = fputc('\n', stdout);
  if (r != EOF) usbDiagAdd(&g_usbDiagStats.app_tx_accepted_bytes, 1);
  usbDiagNoteTx(1, r != EOF ? 1 : 0);  // R-03 LCD 诊断补丁
  return (size_t)r;
}

size_t ArduinoSerial::println(const char* s) {
  // R-03 诊断：只计数，不改行为。字符串部分由内部 print(s) 计；这里只计 '\n'。
  if (!shotTxGateAllow()) {
    usbDiagAdd(&g_usbDiagStats.app_tx_dropped_calls, 1);
    usbDiagAdd(&g_usbDiagStats.app_tx_dropped_bytes, (uint32_t)(s ? strlen(s) + 1 : 1));
    return s ? strlen(s) + 1 : 1;  // SHOT v2 传输中：丢弃
  }
  size_t n = print(s);
  usbDiagAdd(&g_usbDiagStats.app_tx_requested_bytes, 1);
  int r = fputc('\n', stdout);
  if (r != EOF) usbDiagAdd(&g_usbDiagStats.app_tx_accepted_bytes, 1);
  usbDiagNoteTx(1, r != EOF ? 1 : 0);  // R-03 LCD 诊断补丁：只记 '\n'，字符串部分已由 print(s) 记
  n += (size_t)r;
  return n;
}

size_t ArduinoSerial::println(int v) {
  // R-03 诊断：只计数，不改行为。数字部分由内部 print(v) 计；这里只计 '\n'。
  // 门控丢弃时字节长度未知（返回占位 1），dropped_bytes 不计该次。
  if (!shotTxGateAllow()) {
    usbDiagAdd(&g_usbDiagStats.app_tx_dropped_calls, 1);
    return 1;  // SHOT v2 传输中：丢弃（长度未知，返回占位 1）
  }
  size_t n = print(v);
  usbDiagAdd(&g_usbDiagStats.app_tx_requested_bytes, 1);
  int r = fputc('\n', stdout);
  if (r != EOF) usbDiagAdd(&g_usbDiagStats.app_tx_accepted_bytes, 1);
  usbDiagNoteTx(1, r != EOF ? 1 : 0);  // R-03 LCD 诊断补丁：只记 '\n'，数字部分已由 print(v) 经 printf() 记
  n += (size_t)r;
  return n;
}

int ArduinoSerial::printf(const char* fmt, ...) {
  // R-03 诊断：只计数，不改行为。vprintf 返回值是字符数，可直接当字节计；
  // 门控丢弃时展开长度未知，dropped_bytes 不计该次。
  if (!shotTxGateAllow()) {
    usbDiagAdd(&g_usbDiagStats.app_tx_dropped_calls, 1);
    return 0;  // SHOT v2 传输中：非发送任务输出丢弃
  }
  usbDiagAdd(&g_usbDiagStats.app_tx_calls, 1);
  va_list ap;
  va_start(ap, fmt);
  int n = vprintf(fmt, ap);
  va_end(ap);
  if (n >= 0) {
    usbDiagAdd(&g_usbDiagStats.app_tx_requested_bytes, (uint32_t)n);
    usbDiagAdd(&g_usbDiagStats.app_tx_accepted_bytes, (uint32_t)n);
    usbDiagNoteTx((uint32_t)n, (uint32_t)n);  // R-03 LCD 诊断补丁（n==0 时 helper 内返回，不记）
  }
  return n;
}

ArduinoSerial Serial;

// ---------------- Serial0（GPS，UART0） ----------------
static bool s_uart0Installed = false;

void HardwareSerial::begin(unsigned long baud, uint32_t config, int rxPin, int txPin) {
  (void)config;  // 只支持 8N1
  if (s_uart0Installed) return;
  uart_config_t cfg = {};
  cfg.baud_rate = (int)baud;
  cfg.data_bits = UART_DATA_8_BITS;
  cfg.parity = UART_PARITY_DISABLE;
  cfg.stop_bits = UART_STOP_BITS_1;
  cfg.flow_ctrl = UART_HW_FLOWCTRL_DISABLE;
  cfg.source_clk = UART_SCLK_DEFAULT;
  ESP_ERROR_CHECK(uart_param_config(UART_NUM_0, &cfg));
  ESP_ERROR_CHECK(uart_set_pin(UART_NUM_0, txPin, rxPin, UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE));
  ESP_ERROR_CHECK(uart_driver_install(UART_NUM_0, 1024, 256, 0, nullptr, 0));
  s_uart0Installed = true;
  ESP_LOGI(TAG, "UART0 (GPS) ready: %lu baud, RX=%d TX=%d", baud, rxPin, txPin);
}

int HardwareSerial::available() {
  if (!s_uart0Installed) return 0;
  size_t len = 0;
  if (uart_get_buffered_data_len(UART_NUM_0, &len) != ESP_OK) return 0;
  return (int)len;
}

int HardwareSerial::read() {
  if (!s_uart0Installed) return -1;
  uint8_t b = 0;
  int n = uart_read_bytes(UART_NUM_0, &b, 1, 0);
  return n > 0 ? b : -1;
}

size_t HardwareSerial::write(uint8_t b) {
  if (!s_uart0Installed) return 0;
  return (size_t)uart_write_bytes(UART_NUM_0, (const char*)&b, 1);
}

size_t HardwareSerial::write(const uint8_t* buf, size_t len) {
  if (!s_uart0Installed || !buf) return 0;
  return (size_t)uart_write_bytes(UART_NUM_0, (const char*)buf, len);
}

size_t HardwareSerial::print(const char* s) {
  if (!s) return 0;
  return write((const uint8_t*)s, strlen(s));
}

size_t HardwareSerial::println(const char* s) {
  size_t n = print(s);
  n += write((const uint8_t*)"\r\n", 2);
  return n;
}

HardwareSerial Serial0;

// ---------------- 旧 LEDC API（背光，通道 0） ----------------
static double s_ledcFreq[LEDC_CHANNEL_MAX] = {0};
static uint8_t s_ledcBits[LEDC_CHANNEL_MAX] = {0};
static int s_ledcPin[LEDC_CHANNEL_MAX] = {-1, -1, -1, -1, -1, -1, -1, -1};
static bool s_ledcConfigured[LEDC_CHANNEL_MAX] = {false};

static ledc_timer_bit_t bitsToResolution(uint8_t bits) {
  switch (bits) {
    case 1: return LEDC_TIMER_1_BIT;
    case 2: return LEDC_TIMER_2_BIT;
    case 3: return LEDC_TIMER_3_BIT;
    case 4: return LEDC_TIMER_4_BIT;
    case 5: return LEDC_TIMER_5_BIT;
    case 6: return LEDC_TIMER_6_BIT;
    case 7: return LEDC_TIMER_7_BIT;
    case 8: return LEDC_TIMER_8_BIT;
    case 9: return LEDC_TIMER_9_BIT;
    case 10: return LEDC_TIMER_10_BIT;
    case 11: return LEDC_TIMER_11_BIT;
    case 12: return LEDC_TIMER_12_BIT;
    case 13: return LEDC_TIMER_13_BIT;
    case 14: return LEDC_TIMER_14_BIT;
    default: return LEDC_TIMER_8_BIT;
  }
}

void ledcSetup(uint8_t channel, double freq, uint8_t bit_num) {
  if (channel >= LEDC_CHANNEL_MAX) return;
  s_ledcFreq[channel] = freq;
  s_ledcBits[channel] = bit_num;
}

void ledcAttachPin(uint8_t pin, uint8_t channel) {
  if (channel >= LEDC_CHANNEL_MAX) return;
  s_ledcPin[channel] = pin;
  if (s_ledcFreq[channel] <= 0) s_ledcFreq[channel] = 1000;
  if (s_ledcBits[channel] == 0) s_ledcBits[channel] = 8;
  ledc_timer_config_t timer = {};
  timer.speed_mode = LEDC_LOW_SPEED_MODE;
  timer.duty_resolution = bitsToResolution(s_ledcBits[channel]);
  timer.timer_num = (ledc_timer_t)channel;
  timer.freq_hz = (uint32_t)s_ledcFreq[channel];
  timer.clk_cfg = LEDC_AUTO_CLK;
  ledc_timer_config(&timer);
  ledc_channel_config_t ch = {};
  ch.gpio_num = pin;
  ch.speed_mode = LEDC_LOW_SPEED_MODE;
  ch.channel = (ledc_channel_t)channel;
  ch.timer_sel = (ledc_timer_t)channel;
  ch.duty = (1u << s_ledcBits[channel]) - 1;
  ch.hpoint = 0;
  ledc_channel_config(&ch);
  s_ledcConfigured[channel] = true;
}

void ledcWrite(uint8_t channel, uint32_t duty) {
  if (channel >= LEDC_CHANNEL_MAX) return;
  if (!s_ledcConfigured[channel]) {
    // 未 attach 就写：若已有 pin 则先配（防御性，仪表正常流程不会走到）
    if (s_ledcPin[channel] >= 0) ledcAttachPin((uint8_t)s_ledcPin[channel], channel);
    else return;
  }
  uint32_t maxDuty = (1u << s_ledcBits[channel]) - 1;
  if (duty > maxDuty) duty = maxDuty;
  ledc_set_duty(LEDC_LOW_SPEED_MODE, (ledc_channel_t)channel, duty);
  ledc_update_duty(LEDC_LOW_SPEED_MODE, (ledc_channel_t)channel);
}

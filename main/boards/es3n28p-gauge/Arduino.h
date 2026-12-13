// Copyright (c) 2026 抖音搜索啊赛 (Douyin search Asai) / rossi9380 - Qashqai OBD Gauge (see NOTICE / LICENSE)
// ============================================================
// Arduino.h —— 二期合一固件的 Arduino 兼容垫片
// 让阶段 5 仪表源码（Arduino 2.0.17 / IDF 4.4.7）在 IDF 6.1 下编译，
// 仪表 .cpp 文件本身不改 Arduino API 调用，只换底层实现。
// 覆盖：millis/delay/GPIO/Serial/Serial0/String/PROGMEM/ps_malloc/旧 LEDC API。
// 注意：本文件只供 es3n28p-gauge 板的仪表代码使用，不进小智核心。
// ============================================================
#pragma once

#include <cstdint>
#include <cstddef>
#include <cstring>
#include <cstdio>
#include <cstdarg>
#include <string>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <freertos/semphr.h>
#include <driver/gpio.h>
#include <esp_timer.h>
#include <esp_rom_sys.h>
#include <esp_heap_caps.h>
#include <esp_system.h>

// ---------------- 常量 ----------------
#ifndef PI
#define PI 3.14159265358979323846
#endif
#ifndef M_PI
#define M_PI PI
#endif

#define LOW  0
#define HIGH 1
#define INPUT 0
#define OUTPUT 1
#define INPUT_PULLUP 2
#define FALLING 0
#define RISING 1
#define CHANGE 2

// Serial0.begin(9600, SERIAL_8N1, rx, tx) 里的配置字（本垫片只认 8N1）
#define SERIAL_8N1 0x06

// ---------------- PROGMEM（ESP32 上是空宏，直接读 flash） ----------------
#define PROGMEM
#define pgm_read_byte(addr) (*(const uint8_t*)(addr))
#define pgm_read_word(addr) (*(const uint16_t*)(addr))
#define pgm_read_dword(addr) (*(const uint32_t*)(addr))
#define pgm_read_ptr(addr) (*(const void* const*)(addr))

// 注意：不在这里定义 min/max/constrain 宏——宏会污染 C++ 标准库头文件
// （<limits> 里的 std::min/std::max 会被展开报错）。Arduino 代码里用到的
// min() 已在调用处改成 std::min（见 gt7themes.cpp）。
// constrain 用模板函数而不用宏（同理防污染；V-B 的 Moto 曲线用它钳制 Y 坐标）。
template <typename T>
static inline T constrain(T x, T a, T b) { return x < a ? a : (x > b ? b : x); }

// noInterrupts()/interrupts()：1-Wire 位时序用（sensors.cpp，仅任务上下文调用，
// 最长关中断约 70µs）。FreeRTOS 临界区，与 Arduino-ESP32 的行为等价；
// mux 实例在 arduino_compat.cc 里只定义一份（头文件 static 会导致每 TU 一份，
// 临界区就互斥不住了）。
extern portMUX_TYPE arduino_irq_mux;
static inline void noInterrupts() { taskENTER_CRITICAL(&arduino_irq_mux); }
static inline void interrupts() { taskEXIT_CRITICAL(&arduino_irq_mux); }

// ESP 对象：Arduino-ESP32 的 ESP.getFreeHeap()/getFreePsram() 最小子集
// （ui.cpp 内存日志 / diagpage 用；实例在 arduino_compat.cc 里定义）。
class EspClass {
 public:
  uint32_t getFreeHeap() { return esp_get_free_heap_size(); }
  uint32_t getFreePsram() { return heap_caps_get_free_size(MALLOC_CAP_SPIRAM); }
  uint32_t getPsramSize() { return heap_caps_get_total_size(MALLOC_CAP_SPIRAM); }
};
extern EspClass ESP;
static inline bool psramFound() {
  return heap_caps_get_total_size(MALLOC_CAP_SPIRAM) > 0;
}

// ---------------- 时间 ----------------
static inline uint32_t millis() {
  return (uint32_t)(esp_timer_get_time() / 1000);
}
static inline unsigned long micros() {
  return (unsigned long)esp_timer_get_time();
}
static inline void delay(uint32_t ms) {
  if (ms == 0) { taskYIELD(); return; }
  vTaskDelay(pdMS_TO_TICKS(ms));
}
static inline void delayMicroseconds(uint32_t us) {
  esp_rom_delay_us(us);
}
static inline void yield() { taskYIELD(); }

// ---------------- GPIO ----------------
static inline void pinMode(uint8_t pin, uint8_t mode) {
  gpio_config_t cfg = {};
  cfg.pin_bit_mask = (1ULL << pin);
  cfg.mode = (mode == OUTPUT) ? GPIO_MODE_OUTPUT : GPIO_MODE_INPUT;
  cfg.pull_up_en = (mode == INPUT_PULLUP) ? GPIO_PULLUP_ENABLE : GPIO_PULLUP_DISABLE;
  cfg.pull_down_en = GPIO_PULLDOWN_DISABLE;
  cfg.intr_type = GPIO_INTR_DISABLE;
  gpio_config(&cfg);
}
static inline int digitalRead(uint8_t pin) {
  return gpio_get_level((gpio_num_t)pin);
}
static inline void digitalWrite(uint8_t pin, uint8_t val) {
  gpio_set_level((gpio_num_t)pin, val ? 1 : 0);
}
static inline int digitalPinToInterrupt(uint8_t pin) { return pin; }

// attachInterrupt：BOOT 键（FALLING）用。ISR 须在 IRAM（调用方已标 IRAM_ATTR）。
void arduino_attachInterrupt(uint8_t pin, void (*isr)(), int mode);
static inline void attachInterrupt(int pin, void (*isr)(), int mode) {
  arduino_attachInterrupt((uint8_t)pin, isr, mode);
}

// ---------------- PSRAM 分配 ----------------
static inline void* ps_malloc(size_t size) {
  return heap_caps_malloc(size, MALLOC_CAP_SPIRAM);
}
static inline void* ps_calloc(size_t n, size_t size) {
  return heap_caps_calloc(n, size, MALLOC_CAP_SPIRAM);
}
static inline void* ps_realloc(void* ptr, size_t size) {
  return heap_caps_realloc(ptr, size, MALLOC_CAP_SPIRAM);
}

// ---------------- 最小 String（只覆盖仪表实际用到的构造与方法） ----------------
class String {
 public:
  String() = default;
  String(const char* s) : s_(s ? s : "") {}
  String(char c) : s_(1, c) {}
  String(int v) : s_(std::to_string(v)) {}
  String(unsigned int v) : s_(std::to_string(v)) {}
  String(long v) : s_(std::to_string(v)) {}
  String(float v, int decimals = 2) { char b[32]; snprintf(b, sizeof(b), "%.*f", decimals, (double)v); s_ = b; }
  String(double v, int decimals = 2) { char b[32]; snprintf(b, sizeof(b), "%.*f", decimals, v); s_ = b; }
  String(const std::string& s) : s_(s) {}
  const char* c_str() const { return s_.c_str(); }
  operator const char*() const { return s_.c_str(); }
  size_t length() const { return s_.size(); }
  bool isEmpty() const { return s_.empty(); }
  // 二期：trim()（Arduino String API；备忘文件按行读时去首尾空白用）
  void trim() {
    size_t a = 0, b = s_.size();
    while (a < b && (s_[a] == ' ' || s_[a] == '\t' || s_[a] == '\n' || s_[a] == '\r')) a++;
    while (b > a && (s_[b - 1] == ' ' || s_[b - 1] == '\t' || s_[b - 1] == '\n' || s_[b - 1] == '\r')) b--;
    if (a > 0 || b < s_.size()) s_ = s_.substr(a, b - a);
  }
  String& operator+=(const String& o) { s_ += o.s_; return *this; }
  String& operator+=(const char* o) { s_ += o; return *this; }
  bool operator==(const char* o) const { return s_ == (o ? o : ""); }
  bool operator==(const String& o) const { return s_ == o.s_; }
 private:
  std::string s_;
};

// ---------------- Serial（USB CDC 控制台） ----------------
// 读方向：专用任务阻塞读 stdin，字节经统一 RX 解析器 rxParserFeed() 分流
// （gauge/main.cpp）：传输期进 SHOT 响应解析器，平时进命令解析器。
// available()/read() 不再是消费路径（v3 取消共享 RX 队列，GPT P1：不让两个
// 任务抢同一输入流）；保留接口仅为兼容，恒返回 0/-1。
// 写方向：直通 stdout（IDF 控制台已设为 USB CDC，见 config.json）。
class ArduinoSerial {
 public:
  void begin(unsigned long baud);
  int available();
  int read();
  size_t write(uint8_t b);
  size_t write(const uint8_t* buf, size_t len);
  // D-05 SHOT v2：只读提示（不作可靠反压依据）：当前是否可无阻塞写入。
  // 基于 esp_usb_console_write_available() 的 bool，不映射成字节数；
  // 不可替代 ACK 流控。Arduino 原生 Serial 有 availableForWrite() 返回字节数，
  // 本垫片不伪造该接口（VFS 写恒返回请求长度，字节数无意义）。
  bool canWriteNow();
  size_t print(const char* s);
  size_t print(int v);
  size_t print(long v);
  size_t print(float v, int decimals = 2);
  size_t print(const String& s) { return print(s.c_str()); }
  size_t println();
  size_t println(const char* s);
  size_t println(int v);
  size_t println(const String& s) { return println(s.c_str()); }
  int printf(const char* fmt, ...);
};
extern ArduinoSerial Serial;

// ---------------- SHOT v3 传输门控与统一 RX 解析器（gauge/main.cpp 定义） ----------------
// g_shotTxActive：SHOT v3 二进制传输进行中。置位期间：
//   - 入向字节由统一 RX 解析器 rxParserFeed() 分流进 SHOT 响应解析器
//     （最终 ACK / NAK），命令解析继续攒行但不执行到传输结束（半行丢弃）；
//     serialTask 不再停读（v2 的停读是设计缺陷，ACK 正是在传输期到达）。
//   - 非发送任务的 ArduinoSerial 输出直接丢弃（返回假装写出的长度），
//     防止日志字节混入二进制流；ESP_LOG 另由 esp_log_level_set(NONE) 屏蔽。
// g_shotTxTask：SHOT v3 发送任务句柄（门控的唯一放行任务）。
extern volatile bool g_shotTxActive;
extern TaskHandle_t g_shotTxTask;
// rxParserFeed：统一 RX 入口（serialReaderTask 收到每个字节即调，唯一 stdin 消费点）。
void rxParserFeed(uint8_t b);

// ---------------- USB CDC 诊断统计（R-03 第一阶段：只观测，不改底层行为） ----------------
// GPT R-03 回复第六节第一步：只加统计，不改 USB 底层。统计分层与 GPT 第五节
// 判决表对应——应用层 / RX / 解析层可测；VFS cdcacm_write、esp_usb_console_write_buf、
// USB IN 提交/完成在 IDF/ROM 内部，本工程不改 components/ 且无源码，不伪造计数，
// USBSTAT 里如实标 n/a（只给主机抓包/协议分析仪留口）。
// 语义（诚实口径）：
//   app_tx_requested_bytes：应用请求发送字节（write: len；print: strlen；
//     println: strlen+1；printf: vprintf 返回字符数——事后计量，调用前不可知）。
//   app_tx_accepted_bytes：stdio 接受字节（write: fwrite 返回；print/println:
//     无 EOF 时计请求字节（fputs/fputc 返回值不是字节数，不可当字节数用），
//     EOF 时计 0；printf: vprintf 返回值，负值计 0）。
//     fwrite()==请求长度只说明 VFS 接受，不能证明 USB 已发出、主机已收到。
//   app_tx_dropped_*：SHOT 传输门控丢弃的调用/字节（未进 fwrite，与停滞无关，
//     须单独计，否则 requested/accepted 差值会被门控丢弃污染）。
//   app_tx_last_ms / app_tx_nonempty_*（R-03 第二阶段 LCD 诊断补丁，GPT 建议）：
//     只在非门控丢弃、请求字节>0 的 stdio 写操作后更新（arduino_compat.cc 的
//     usbDiagNoteTx）；空写（print("")、printf 空输出）不更新 LAST TX、不计
//     NONEMPTY，避免只有空写调用时统计看起来仍活跃。LAST TX 是应用层最近一次
//     真实写入的时刻，只能证明应用层写过，不能证明 USB 已发出、主机已收到。
//   tx_flush_calls：本工程显式 fflush(stdout) 次数（SHOT 路径 4 处）；文本路径
//     靠控制台 '\n' 触发 flush，不经此处。
//   RX 字段只由 serialReaderTask 写；解析字段只由 rxParserFeed 写；TX 字段可被
//     多任务并发写。所有更新走 usbDiagAdd/usbDiagSet（GCC 原子内建，防多核撕裂）；
//     统计函数内禁 printf（防递归）；快照逐字段原子读，跨字段一致性尽力而为
//     （计数器单调递增，撕裂读不影响判决表定位）。
struct UsbDiagStats {
  // TX 应用层（ArduinoSerial 各输出路径）
  uint32_t app_tx_calls;           // write/print/println/printf 调用次数
  uint32_t app_tx_dropped_calls;   // SHOT 门控丢弃的调用次数
  uint32_t app_tx_requested_bytes; // 应用请求发送字节总数
  uint32_t app_tx_accepted_bytes;  // stdio 接受字节总数
  uint32_t app_tx_dropped_bytes;   // 门控丢弃的请求字节总数
  uint32_t app_tx_last_ms;         // 最近一次非空写进入 stdio 的时刻（millis；0=从未写）
  uint32_t app_tx_nonempty_calls;  // 请求字节>0 的 stdio 写操作次数（fwrite/fputs/fputc/vprintf 各计一次）
  uint32_t app_tx_nonempty_bytes;  // 非空写中 stdio 接受的字节总数
  uint32_t tx_flush_calls;         // 本工程显式 fflush(stdout) 次数
  // RX（serialReaderTask，唯一写者）
  uint32_t rx_read_calls;          // read() 调用次数
  uint32_t rx_bytes;               // 读到的字节总数
  uint32_t rx_zero_count;          // read()==0 次数（≠USB 断开，须结合 errno/连续时长看）
  uint32_t rx_error_count;         // read()<0 次数
  uint32_t rx_last_errno;          // 最近一次 read() 错误的 errno（0=无错误）
  uint32_t rx_zero_streak;         // 连续 read()==0 次数
  uint32_t rx_zero_streak_start_ms; // 本轮连续 0 起始时刻（millis；streak 为 0 时无效）
  uint32_t rx_last_byte_ms;        // 最近收到字节的时刻（millis；0=从未收到）
  // 解析层（rxParserFeed，唯一写者）
  uint32_t rx_parsed_bytes;        // 喂入解析器的字节总数
  uint32_t rx_cmd_lines;           // 完成并成功入队的命令行数
  uint32_t rx_shot_bytes;          // 喂入 SHOT 响应解析器的字节数
  // 探针（USBPROBE 命令）
  uint32_t usbprobe_sent;          // USBPROBE 已发次数
  uint32_t usbprobe_last_ms;       // 最近一次 USBPROBE 时刻（millis）
};
extern UsbDiagStats g_usbDiagStats;  // 定义在 arduino_compat.cc
// 原子更新/读取（多任务写路径共用；统计函数内禁 printf）。
static inline void usbDiagAdd(uint32_t* p, uint32_t v) {
  __atomic_add_fetch(p, v, __ATOMIC_RELAXED);
}
static inline void usbDiagSet(uint32_t* p, uint32_t v) {
  __atomic_store_n(p, v, __ATOMIC_RELAXED);
}
static inline uint32_t usbDiagGet(const uint32_t* p) {
  return __atomic_load_n(p, __ATOMIC_RELAXED);
}
// 快照：逐字段原子读一份副本（定义在 arduino_compat.cc）。
void usbDiagSnapshot(UsbDiagStats* out);

// ---------------- 启动诊断（R-03 第二版诊断补丁，GPT 建议） ----------------
// 启动时记录复位原因 + 启动计数（只读诊断，不改通信逻辑）。
//   bootDiagInit()：gaugeTaskSetup() 开头调一次；读 esp_reset_reason()，
//     RTC noinit 内存计数 +1（跨复位保留；magic 校验：断电后 RTC 内存内容不定，magic
//     不对就从 1 重新计）。
//   bootDiagCount()：本次启动是第几次启动（1 起；0=未初始化）。
//   bootDiagResetReasonName()：最近一次复位原因短名（≤9 字）。
//   bootDiagResetReasonAbnormal()：复位原因是否异常——只有干净上电是预期内，
//     其余复位原因在 R-03 诊断期间都值得看一眼（USB=USB 外设复位芯片，
//     EXT=外部 EN 引脚——DTR/RTS 复位分支的关键判据；WDT/PANIC/掉电同理）。
void bootDiagInit();
uint32_t bootDiagCount();
const char* bootDiagResetReasonName();
bool bootDiagResetReasonAbnormal();

// ---------------- Serial0（GPS，UART0，9600 8N1，RX44/TX43） ----------------
class HardwareSerial {
 public:
  void begin(unsigned long baud, uint32_t config, int rxPin, int txPin);
  int available();
  int read();
  size_t write(uint8_t b);
  size_t write(const uint8_t* buf, size_t len);
  size_t println(const char* s);
  size_t print(const char* s);
};
extern HardwareSerial Serial0;

// ---------------- 旧 LEDC API（ui.cpp 背光用，通道 0，8 位，1000Hz） ----------------
// 底层走 IDF 新 ledc 驱动；setup 存参，attachPin 配 timer+channel，write 改占空比。
void ledcSetup(uint8_t channel, double freq, uint8_t bit_num);
void ledcAttachPin(uint8_t pin, uint8_t channel);
void ledcWrite(uint8_t channel, uint32_t duty);

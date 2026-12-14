// Copyright (c) 2026 抖音搜索啊赛 (Douyin search Asai) / rossi9380 - Qashqai OBD Gauge (see NOTICE / LICENSE)
// ============================================================
// TFT_eSPI 兼容垫片实现（二期合一固件）
// 底层：esp_lcd（ILI9341，SPI2 40MHz，同款触屏同款面板与初始化序列）
//      + PSRAM 帧缓冲（320x240 RGB565）+ 脏矩形回刷。
// 字体：TFT_eSPI 同款字模（gfx_fonts/）：GLCD 5x7、Font16、Font32rle、
//      Font64rle、Font7srle、Font72rle、FreeSans 9/12/18pt7b。
// 渲染语义与 TFT_eSPI 逐项对齐（datum、textsize、textcolor==textbgcolor
// 时背景透明、RLE 前景/背景 run、GFX 基线调整），见 TFT_eSPI.cpp。
// ============================================================
#include "TFT_eSPI.h"

#include <cmath>
#include <cstring>
#include <cstdlib>
#include <driver/spi_master.h>
#include <esp_heap_caps.h>
#include <esp_lcd_panel_io.h>
#include <esp_timer.h>
#include <esp_lcd_panel_ops.h>
#include <esp_lcd_ili9341.h>
#include <esp_log.h>
#include <esp_err.h>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
#include <freertos/task.h>

#include "config.h"

static const char* TAG = "tft_shim";

// ILI9341 厂家自定义初始化序列（与同款触屏 quandong-s3-dev 板完全一致）
static const ili9341_lcd_init_cmd_t kVendorInit[] = {
    {0xCF, (uint8_t[]){0x00, 0xC1, 0x30}, 3, 0},
    {0xED, (uint8_t[]){0x64, 0x03, 0x12, 0x81}, 4, 0},
    {0xE8, (uint8_t[]){0x85, 0x00, 0x78}, 3, 0},
    {0xCB, (uint8_t[]){0x39, 0x2C, 0x00, 0x34, 0x02}, 5, 0},
    {0xF7, (uint8_t[]){0x20}, 1, 0},
    {0xEA, (uint8_t[]){0x00, 0x00}, 2, 0},
    {0xC0, (uint8_t[]){0x13}, 1, 0},
    {0xC1, (uint8_t[]){0x13}, 1, 0},
    {0xC5, (uint8_t[]){0x22, 0x35}, 2, 0},
    {0xC7, (uint8_t[]){0xBD}, 1, 0},
    {0, (uint8_t[]){0}, 0x11, 0},
    {0x36, (uint8_t[]){0x08}, 1, 0},
    // 0xB6 只改 SS 一位：{0x0A, 0xA2} → {0x0A, 0x82}（2 字节，2026-12-08）：
    // ILI9341 手册 §8.3.7：SS 在第 2 参数 D5 位（源极扫描方向，1=S720→S1，0=S1→S720）。
    // TFT_eSPI ILI9341_Init.h 用 3 字节 {0x08, 0x82, 0x27}（SS=0）；vendor {0x0A, 0xA2}
    // 第 2 字节 0xA2=1010_0010（SS=1），与 MV=1（MADCTL 0x28）叠加成上下翻转。
    // 实屏照片证实是上下翻转（瓦片仍在左、表盘仍在右，内容倒置），非 180° 旋转。
    // 只改 SS 一位：第 1 字节 0x0A 不动（PT 只影响部分模式非显示区），不加第 3 字节
    // 0x27（vendor 不发则留复位默认值 0x27；3 字节版曾出横带/卡顿）。字节数保持 2。
    {0xB6, (uint8_t[]){0x0A, 0x82}, 2, 0},
    {0x3A, (uint8_t[]){0x55}, 1, 0},
    {0xF6, (uint8_t[]){0x01, 0x30}, 2, 0},
    {0xB1, (uint8_t[]){0x00, 0x1B}, 2, 0},
    {0xF2, (uint8_t[]){0x00}, 1, 0},
    {0x26, (uint8_t[]){0x01}, 1, 0},
    {0xE0, (uint8_t[]){0x0F, 0x35, 0x31, 0x0B, 0x0E, 0x06, 0x49, 0xA7, 0x33, 0x07, 0x0F, 0x03, 0x0C, 0x0A, 0x00}, 15, 0},
    {0xE1, (uint8_t[]){0x00, 0x0A, 0x0F, 0x04, 0x11, 0x08, 0x36, 0x58, 0x4D, 0x07, 0x10, 0x0C, 0x32, 0x34, 0x0F}, 15, 0},
    {0, (uint8_t[]){0}, 0x11, 0},
    {0, (uint8_t[]){0}, 0x29, 0},
};

// ---------------- 字体数据 ----------------
// GLCD 5x7（font 1）：把数组名改掉，避免与通用名 font 冲突
#define font glcd_font
#include "glcdfont.c"
#undef font
#include "Font16.h"
#include "Font32rle.h"
#include "Font64rle.h"
#include "Font7srle.h"
#include "Font72rle.h"
#include "FreeSans9pt7b.h"
#include "FreeSans12pt7b.h"
#include "FreeSans18pt7b.h"

// 面板按 [高字节,低字节] 收 16 位像素；帧缓冲存 bswap16 后的值。
static inline uint16_t toPanel(uint16_t c) {
  return (uint16_t)__builtin_bswap16(c);
}

// 回刷临时缓冲：32KB（PSRAM），分条拷贝脏矩形用
static constexpr size_t kBlitBufBytes = 32 * 1024;

// ---------------- D-01：DMA 完成同步（2026-12-08 同步屏障版，GPT P0 第一步） ----------------
// esp_lcd_panel_draw_bitmap() 只把像素数据排队就返回，真正的 DMA 传输在后台
// 进行；复用源缓冲（fb_/blitBuf_）前必须等 DMA 读完，否则下一笔 memcpy/绘图
// 会覆盖在途传输的数据（黑块/混页根因，见 15 号审计报告）。
//
// 2026-12-08 板级实测：上一版的信号量等待方案失效——on_color_trans_done
// 回调从未到达，每帧都在 waitPrevDmaDone 100ms 超时放弃，屏幕冻结在首帧
// （白屏：上黑条、下全白；PERF 仍有 fps=10，仪表任务本身在跑）。
// IDF 6.1 源码已核对（components/esp_lcd/spi/esp_lcd_panel_io_spi.c）：
//   - tx_color 只排队、不等待；完成通知本应由 SPI post_cb
//     lcd_spi_post_trans_color_cb 在最后一块 chunk 完成时调
//     on_color_trans_done 发出；回调注册本身已成功（注册失败时 init 会
//     提前返回、ready_ 保持 false，而实测 flush 正常进入等待，说明已注册）。
//   - 同一驱动的 tx_param 在发轮询事务前，必先以
//     spi_device_get_trans_result(portMAX_DELAY) 排空所有在途事务
//     （"before issue a polling transaction, need to wait queued
//     transactions finished"）。cbe1b421 每帧正是靠 draw_bitmap 内
//     CASET/RASET（tx_param）的这条隐式同步路径跑出 20-24fps——证明
//     DMA 本身能完成，坏的是回调通知链，不是 DMA 传输。
// 故本版改走同步屏障：每次 draw_bitmap 后发一条 ILI9341 NOP（0x00，
// 无参数）作屏障——tx_param 先等在途 DMA 完成再发 NOP，返回时像素已上屏、
// 缓冲可安全复用。回调仍注册（仅作诊断计数，不再作为复用的唯一依据）。
// 同步机制：提交 → NOP 屏障等 DMA 完成 → 确认完成 → 复用缓冲 → 下一笔。
// s_lcdDmaDone：二值信号量，回调给信号（诊断用）；flush 不再等它。
// s_lcdDmaInFlight：true 表示有一笔 DMA 已提交、屏障尚未确认完成。
// 计数器（GPT 要求，每秒打一次）：lcd_submit_count（draw_bitmap 成功
// 提交数）/ lcd_callback_count（回调到达数）/ lcd_barrier_count、
// lcd_barrier_fail_count、lcd_barrier_last_us/max_us（屏障耗时，
// 满屏 153600 字节 @40MHz 理论约 31ms）。
// 注意：s_lcdDmaDone 与 s_lcdDmaInFlight 是文件级对象，init() 与 flush() 共用
//   同一个实例；禁止把信号量定义成 init() 内部局部静态变量后在别处引用。
static SemaphoreHandle_t s_lcdDmaDone = nullptr;
static volatile bool s_lcdDmaInFlight = false;
// D-01：回调注册守卫。init() 失败重试时不重复注册（重复注册本身无害，
// 但明确守卫可避免信号量 user_ctx 被意外覆盖）。
static bool s_lcdDmaCbRegistered = false;
// D-01 同步屏障诊断计数器（GPT 要求：submit/callback/timeout 每秒输出）。
static volatile uint32_t s_lcdSubmitCount = 0;     // draw_bitmap 成功提交数
static volatile uint32_t s_lcdCallbackCount = 0;   // on_color_trans_done 到达数
static volatile uint32_t s_lcdBarrierCount = 0;    // NOP 屏障执行数
static volatile uint32_t s_lcdBarrierFailCount = 0;  // NOP 屏障失败数
static volatile uint32_t s_lcdBarrierLastUs = 0;   // 最近一次屏障耗时（微秒）
static volatile uint32_t s_lcdBarrierMaxUs = 0;    // 屏障耗时最大值（微秒）
static int64_t s_lcdLogLastMs = 0;                 // 上次 1 秒统计日志时间（毫秒）

// D-01 回调：DMA 完成时由 SPI 中断上下文调用。先清在途标志，再 give 信号量。
// 返回 true 表示唤醒了高优先级任务（FreeRTOS ISR 惯例）。
// 同步屏障版：回调只作诊断计数（s_lcdCallbackCount），flush 的复用同步
// 由 NOP 屏障保证，不再等此信号量。计数用于判断回调链是否恢复。
static bool lcdDmaDoneCb(esp_lcd_panel_io_handle_t io,
                         esp_lcd_panel_io_event_data_t* edata, void* user_ctx) {
  (void)io;
  (void)edata;
  s_lcdDmaInFlight = false;
  s_lcdCallbackCount = (uint32_t)(s_lcdCallbackCount + 1);
  BaseType_t woken = pdFALSE;
  xSemaphoreGiveFromISR((SemaphoreHandle_t)user_ctx, &woken);
  return woken == pdTRUE;
}

// D-01 同步屏障：发 ILI9341 NOP（0x00，无参数）。驱动的 tx_param 在发轮询
// 事务前必先排空所有在途 DMA（spi_device_get_trans_result），故本调用返回
// 时上一笔 draw_bitmap 的像素 DMA 已完成、源缓冲可安全复用。失败则返回
// false（buffer ownership retained：脏区保留，下帧重试；不复用缓冲）。
// 注意：排空用 portMAX_DELAY；cbe1b421 每帧走同一条排空路径跑 20-24fps，
// 已证实 DMA 能完成、排空会返回。若某天排空真卡死，故障表现为仪表任务
// 停在此处（而非静默撕裂），与“DMA 卡死”根因直接对应。
static bool lcdSyncBarrier(esp_lcd_panel_io_handle_t io) {
  int64_t t0 = esp_timer_get_time();
  esp_err_t err = esp_lcd_panel_io_tx_param(io, 0x00, nullptr, 0);
  int64_t dt = esp_timer_get_time() - t0;
  s_lcdBarrierLastUs = (uint32_t)dt;
  if ((uint32_t)dt > s_lcdBarrierMaxUs) s_lcdBarrierMaxUs = (uint32_t)dt;
  s_lcdBarrierCount = (uint32_t)(s_lcdBarrierCount + 1);
  if (err != ESP_OK) {
    s_lcdBarrierFailCount = (uint32_t)(s_lcdBarrierFailCount + 1);
    ESP_LOGE(TAG, "flush: sync barrier (NOP) failed: %s (buffer ownership retained)",
             esp_err_to_name(err));
    return false;
  }
  return true;
}

// D-01：每秒一次同步统计日志（只在 flush 有推送时打，避免空闲刷屏）。
// submit=100 callback=0 即确认问题在提交到回调这一段；callback 与 submit
// 同步增长即回调链已恢复。
static void lcdLogSyncStats() {
  int64_t nowMs = esp_timer_get_time() / 1000;
  if (nowMs - s_lcdLogLastMs < 1000) return;
  s_lcdLogLastMs = nowMs;
  ESP_LOGI(TAG, "lcd sync: submit=%u cb=%u barrier=%u fail=%u lastUs=%u maxUs=%u inFlight=%d",
           (unsigned)s_lcdSubmitCount, (unsigned)s_lcdCallbackCount,
           (unsigned)s_lcdBarrierCount, (unsigned)s_lcdBarrierFailCount,
           (unsigned)s_lcdBarrierLastUs, (unsigned)s_lcdBarrierMaxUs,
           (int)s_lcdDmaInFlight);
}

TFT_eSPI::TFT_eSPI() = default;

TFT_eSPI::~TFT_eSPI() {
  if (fb_) heap_caps_free(fb_);
  if (blitBuf_) heap_caps_free(blitBuf_);
}

void TFT_eSPI::init() {
  if (ready_) return;

  // SPI2 总线（显示专用；MISO 不用，写屏只走 MOSI）
  spi_bus_config_t buscfg = {};
  buscfg.mosi_io_num = DISPLAY_SPI_MOSI_PIN;
  buscfg.miso_io_num = GPIO_NUM_NC;
  buscfg.sclk_io_num = DISPLAY_SPI_SCK_PIN;
  buscfg.quadwp_io_num = GPIO_NUM_NC;
  buscfg.quadhd_io_num = GPIO_NUM_NC;
  buscfg.max_transfer_sz = GAUGE_LCD_WIDTH * GAUGE_LCD_HEIGHT * sizeof(uint16_t);
  ESP_ERROR_CHECK(spi_bus_initialize(SPI2_HOST, &buscfg, SPI_DMA_CH_AUTO));

  esp_lcd_panel_io_spi_config_t io_config = {};
  io_config.cs_gpio_num = DISPLAY_SPI_CS_PIN;
  io_config.dc_gpio_num = DISPLAY_DC_PIN;
  io_config.spi_mode = 0;
  io_config.pclk_hz = 40 * 1000 * 1000;
  io_config.trans_queue_depth = 10;
  // R-02（2026-12-08）：帧缓冲 fb_/blitBuf_ 在 PSRAM；不置此位时每笔
  // draw_bitmap 都要在内部 RAM 里另分配一块等大的 DMA bounce 缓冲并拷贝，
  // 整帧 153600 字节常因内部堆不足而分配失败 → tx_color 报
  // "spi transmit (queue) color failed"（自检期密集、稳态偶发；ili9341 的
  // draw_bitmap 吞掉返回值恒返 ESP_OK，故上层无 "draw_bitmap failed" 日志，
  // 只能从 lcd sync 统计 submit/cb 缺口看出来）。置位后 PSRAM 直接作 DMA
  // 源，不再 bounce；S3 的 GDMA 支持 PSRAM（SOC_PSRAM_DMA_CAPABLE=1），
  // 40MHz SPI 的 5MB/s 远低于 PSRAM DMA 速率，无实际降速。
  io_config.flags.psram_dma_direct = 1;
  io_config.lcd_cmd_bits = 8;
  io_config.lcd_param_bits = 8;
  esp_lcd_panel_io_handle_t panel_io = nullptr;
  ESP_ERROR_CHECK(esp_lcd_new_panel_io_spi(SPI2_HOST, &io_config, &panel_io));
  panelIo_ = panel_io;

  // D-01：创建 DMA 完成信号量并注册 on_color_trans_done 回调。
  // 必须在任何 draw_bitmap 调用之前完成；创建/注册失败则初始化失败——
  // 不带同步机制上屏会损坏在途 DMA 数据，故直接返回（ready_ 保持 false）。
  if (!s_lcdDmaDone) {
    s_lcdDmaDone = xSemaphoreCreateBinary();
    if (!s_lcdDmaDone) {
      ESP_LOGE(TAG, "D-01: create DMA-done semaphore failed");
      return;
    }
  }
  if (!s_lcdDmaCbRegistered) {
    esp_lcd_panel_io_callbacks_t cbs = {};
    cbs.on_color_trans_done = lcdDmaDoneCb;
    esp_err_t cbErr = esp_lcd_panel_io_register_event_callbacks(panel_io, &cbs, s_lcdDmaDone);
    if (cbErr != ESP_OK) {
      ESP_LOGE(TAG, "D-01: register on_color_trans_done failed: %s", esp_err_to_name(cbErr));
      return;
    }
    s_lcdDmaCbRegistered = true;
  }

  const ili9341_vendor_config_t vendor_config = {
      .init_cmds = &kVendorInit[0],
      .init_cmds_size = sizeof(kVendorInit) / sizeof(ili9341_lcd_init_cmd_t),
  };
  esp_lcd_panel_dev_config_t panel_config = {};
  panel_config.reset_gpio_num = GPIO_NUM_NC;
  panel_config.flags.reset_active_high = 1;
  panel_config.rgb_ele_order = LCD_RGB_ELEMENT_ORDER_RGB;
  panel_config.bits_per_pixel = 16;
  panel_config.vendor_config = (void*)&vendor_config;
  esp_lcd_panel_handle_t panel = nullptr;
  ESP_ERROR_CHECK(esp_lcd_new_panel_ili9341(panel_io, &panel_config, &panel));
  panel_ = panel;

  esp_lcd_panel_reset(panel);
  esp_lcd_panel_init(panel);
  esp_lcd_panel_invert_color(panel, true);  // ES3N28P 面板默认反色，翻回正常
  esp_lcd_panel_swap_xy(panel, DISPLAY_SWAP_XY);
  esp_lcd_panel_mirror(panel, DISPLAY_MIRROR_X, DISPLAY_MIRROR_Y);
  esp_lcd_panel_disp_on_off(panel, true);

  // 帧缓冲：PSRAM 优先（153,600 字节），失败则退内部 RAM
  fb_ = (uint16_t*)heap_caps_malloc(GAUGE_LCD_WIDTH * GAUGE_LCD_HEIGHT * sizeof(uint16_t),
                                    MALLOC_CAP_SPIRAM);
  if (!fb_) {
    fb_ = (uint16_t*)heap_caps_malloc(GAUGE_LCD_WIDTH * GAUGE_LCD_HEIGHT * sizeof(uint16_t),
                                      MALLOC_CAP_INTERNAL);
  }
  if (!fb_) {
    ESP_LOGE(TAG, "framebuffer alloc failed");
    return;
  }
  blitBuf_ = (uint16_t*)heap_caps_malloc(kBlitBufBytes, MALLOC_CAP_SPIRAM);
  if (!blitBuf_) {
    blitBuf_ = (uint16_t*)heap_caps_malloc(kBlitBufBytes, MALLOC_CAP_INTERNAL);
  }
  if (!blitBuf_) {
    ESP_LOGE(TAG, "blit buffer alloc failed");
    return;
  }
  memset(fb_, 0, GAUGE_LCD_WIDTH * GAUGE_LCD_HEIGHT * sizeof(uint16_t));
  ready_ = true;
  // 全屏脏一次，把黑底推出去
  dirty_ = true;
  dx0_ = 0; dy0_ = 0;
  dx1_ = GAUGE_LCD_WIDTH - 1; dy1_ = GAUGE_LCD_HEIGHT - 1;
  flush();
  ESP_LOGI(TAG, "ILI9341 ready (320x240, framebuffer %s)",
           heap_caps_get_allocated_size(fb_) ? "ok" : "?");
}

void TFT_eSPI::setRotation(uint8_t r) {
  rotation_ = r;
  if (!ready_) return;
  // 仪表只用横屏 rotation 1；其他值按 TFT_eSPI 的 MADCTL 语义映射到 swap/mirror
  auto* panel = (esp_lcd_panel_handle_t)panel_;
  if (r == 1 || r == 3) {
    esp_lcd_panel_swap_xy(panel, true);
    esp_lcd_panel_mirror(panel, r == 1 ? DISPLAY_MIRROR_X : !DISPLAY_MIRROR_X,
                         r == 1 ? DISPLAY_MIRROR_Y : !DISPLAY_MIRROR_Y);
  } else {
    esp_lcd_panel_swap_xy(panel, false);
    esp_lcd_panel_mirror(panel, r == 2 ? true : false, r == 2 ? true : false);
  }
}

void TFT_eSPI::invertDisplay(bool i) {
  if (!ready_) return;
  esp_lcd_panel_invert_color((esp_lcd_panel_handle_t)panel_, i);
}

// P1-01: 面板睡眠/唤醒 (睡前关断 + 静默核查暗屏)。先等在途 DMA
// 落定再发命令, 避免命令插进像素流。SLPIN 后须等 120ms 才能
// SLPOUT (ILI9341 数据手册), 唤醒侧在此等满; 睡眠侧随即进
// ESP deep sleep 或静默核查 (>=45 秒), 不在此空等。
void TFT_eSPI::panelSleep(bool sleep) {
  if (!ready_ || !panelIo_) return;
  auto* io = (esp_lcd_panel_io_handle_t)panelIo_;
  lcdSyncBarrier(io);
  if (sleep) {
    esp_lcd_panel_io_tx_param(io, 0x28, nullptr, 0);  // DISPOFF
    esp_lcd_panel_io_tx_param(io, 0x10, nullptr, 0);  // SLPIN
  } else {
    esp_lcd_panel_io_tx_param(io, 0x11, nullptr, 0);  // SLPOUT
    vTaskDelay(pdMS_TO_TICKS(120));
    esp_lcd_panel_io_tx_param(io, 0x29, nullptr, 0);  // DISPON
    // 面板睡眠期间帧缓冲未推 (静默期 uiTask 停跑), 醒后整屏重推。
    dirty_ = true;
    dx0_ = 0; dy0_ = 0;
    dx1_ = GAUGE_LCD_WIDTH - 1; dy1_ = GAUGE_LCD_HEIGHT - 1;
  }
}

// ---------------- 帧缓冲写 + 脏矩形 ----------------
void TFT_eSPI::markDirty(int32_t x, int32_t y, int32_t w, int32_t h) {
  if (w <= 0 || h <= 0) return;
  int32_t x0 = x < 0 ? 0 : x;
  int32_t y0 = y < 0 ? 0 : y;
  int32_t x1 = x + w - 1;
  int32_t y1 = y + h - 1;
  if (x1 >= GAUGE_LCD_WIDTH) x1 = GAUGE_LCD_WIDTH - 1;
  if (y1 >= GAUGE_LCD_HEIGHT) y1 = GAUGE_LCD_HEIGHT - 1;
  if (x0 > x1 || y0 > y1) return;
  if (!dirty_) {
    dx0_ = x0; dy0_ = y0; dx1_ = x1; dy1_ = y1;
    dirty_ = true;
  } else {
    if (x0 < dx0_) dx0_ = x0;
    if (y0 < dy0_) dy0_ = y0;
    if (x1 > dx1_) dx1_ = x1;
    if (y1 > dy1_) dy1_ = y1;
  }
}

void TFT_eSPI::setPixel(int32_t x, int32_t y, uint16_t color) {
  if (!fb_) return;
  if (x < 0 || x >= GAUGE_LCD_WIDTH || y < 0 || y >= GAUGE_LCD_HEIGHT) return;
  fb_[y * GAUGE_LCD_WIDTH + x] = toPanel(color);
  markDirty(x, y, 1, 1);
}

void TFT_eSPI::fillRectClipped(int32_t x, int32_t y, int32_t w, int32_t h, uint16_t color) {
  if (!fb_ || w <= 0 || h <= 0) return;
  int32_t x0 = x < 0 ? 0 : x;
  int32_t y0 = y < 0 ? 0 : y;
  int32_t x1 = x + w;
  int32_t y1 = y + h;
  if (x1 > GAUGE_LCD_WIDTH) x1 = GAUGE_LCD_WIDTH;
  if (y1 > GAUGE_LCD_HEIGHT) y1 = GAUGE_LCD_HEIGHT;
  if (x0 >= x1 || y0 >= y1) return;
  uint16_t pc = toPanel(color);
  for (int32_t yy = y0; yy < y1; yy++) {
    uint16_t* row = fb_ + yy * GAUGE_LCD_WIDTH + x0;
    for (int32_t xx = x0; xx < x1; xx++) row[xx - x0] = pc;
  }
  markDirty(x0, y0, x1 - x0, y1 - y0);
}

// ---------------- 图元 ----------------
void TFT_eSPI::fillScreen(uint32_t color) {
  fillRect(0, 0, GAUGE_LCD_WIDTH, GAUGE_LCD_HEIGHT, color);
}

void TFT_eSPI::fillRect(int32_t x, int32_t y, int32_t w, int32_t h, uint32_t color) {
  fillRectClipped(x, y, w, h, (uint16_t)color);
}

void TFT_eSPI::drawRect(int32_t x, int32_t y, int32_t w, int32_t h, uint32_t color) {
  drawFastHLine(x, y, w, color);
  drawFastHLine(x, y + h - 1, w, color);
  drawFastVLine(x, y, h, color);
  drawFastVLine(x + w - 1, y, h, color);
}

void TFT_eSPI::fillRoundRect(int32_t x, int32_t y, int32_t w, int32_t h, int32_t r, uint32_t color) {
  if (r <= 0) { fillRect(x, y, w, h, color); return; }
  if (r > w / 2) r = w / 2;
  if (r > h / 2) r = h / 2;
  fillRect(x + r, y, w - 2 * r, h, color);
  fillRect(x, y + r, r, h - 2 * r, color);
  fillRect(x + w - r, y + r, r, h - 2 * r, color);
  // 四角：用 fillCircle 的四分之一拼（逐行算弦长）
  for (int32_t dy = 0; dy < r; dy++) {
    int32_t dx = (int32_t)sqrt((double)(r * r - (r - dy) * (r - dy)));
    fillRect(x + r - dx, y + dy, dx, 1, color);
    fillRect(x + w - r, y + dy, dx, 1, color);
    fillRect(x + r - dx, y + h - 1 - dy, dx, 1, color);
    fillRect(x + w - r, y + h - 1 - dy, dx, 1, color);
  }
}

void TFT_eSPI::drawRoundRect(int32_t x, int32_t y, int32_t w, int32_t h, int32_t r, uint32_t color) {
  if (r <= 0) { drawRect(x, y, w, h, color); return; }
  if (r > w / 2) r = w / 2;
  if (r > h / 2) r = h / 2;
  drawFastHLine(x + r, y, w - 2 * r, color);
  drawFastHLine(x + r, y + h - 1, w - 2 * r, color);
  drawFastVLine(x, y + r, h - 2 * r, color);
  drawFastVLine(x + w - 1, y + r, h - 2 * r, color);
  // 四角弧：中点圆算法，每角只取本象限的两个点
  // 角心：左上 (x+r, y+r) / 右上 (x+w-1-r, y+r) / 左下 (x+r, y+h-1-r) / 右下 (x+w-1-r, y+h-1-r)
  int32_t cx[4] = {x + r, x + w - 1 - r, x + r, x + w - 1 - r};
  int32_t cy[4] = {y + r, y + r, y + h - 1 - r, y + h - 1 - r};
  int32_t sx[4] = {-1, 1, -1, 1};  // x 方向符号
  int32_t sy[4] = {-1, -1, 1, 1};  // y 方向符号
  for (int q = 0; q < 4; q++) {
    int32_t dx = 0, dy = r;
    int32_t d = 3 - 2 * r;
    while (dx <= dy) {
      setPixel(cx[q] + sx[q] * dx, cy[q] + sy[q] * dy, (uint16_t)color);
      setPixel(cx[q] + sx[q] * dy, cy[q] + sy[q] * dx, (uint16_t)color);
      if (d < 0) d += 4 * dx + 6;
      else { d += 4 * (dx - dy) + 10; dy--; }
      dx++;
    }
  }
}

void TFT_eSPI::drawFastHLine(int32_t x, int32_t y, int32_t w, uint32_t color) {
  fillRectClipped(x, y, w, 1, (uint16_t)color);
}

void TFT_eSPI::drawFastVLine(int32_t x, int32_t y, int32_t h, uint32_t color) {
  fillRectClipped(x, y, 1, h, (uint16_t)color);
}

void TFT_eSPI::drawLine(int32_t x0, int32_t y0, int32_t x1, int32_t y1, uint32_t color) {
  // Bresenham
  int32_t dx = abs(x1 - x0), sx = x0 < x1 ? 1 : -1;
  int32_t dy = -abs(y1 - y0), sy = y0 < y1 ? 1 : -1;
  int32_t err = dx + dy;
  for (;;) {
    setPixel(x0, y0, (uint16_t)color);
    if (x0 == x1 && y0 == y1) break;
    int32_t e2 = 2 * err;
    if (e2 >= dy) { err += dy; x0 += sx; }
    if (e2 <= dx) { err += dx; y0 += sy; }
  }
}

void TFT_eSPI::drawWideLine(float x0, float y0, float x1, float y1, float width, uint32_t color) {
  // TFT_eSPI 的画法：沿中心线每步画一个直径=线宽的实心圆（圆帽）
  float len = sqrtf((x1 - x0) * (x1 - x0) + (y1 - y0) * (y1 - y0));
  if (len < 0.5f) {
    fillCircle((int32_t)lrintf(x0), (int32_t)lrintf(y0), (int32_t)(width / 2), color);
    return;
  }
  int steps = (int)(len * 2) + 1;
  int32_t r = (int32_t)(width / 2);
  if (r < 1) r = 1;
  for (int i = 0; i <= steps; i++) {
    float t = (float)i / (float)steps;
    int32_t px = (int32_t)lrintf(x0 + (x1 - x0) * t);
    int32_t py = (int32_t)lrintf(y0 + (y1 - y0) * t);
    fillCircle(px, py, r, color);
  }
}

void TFT_eSPI::drawCircle(int32_t x, int32_t y, int32_t r, uint32_t color) {
  if (r <= 0) { setPixel(x, y, (uint16_t)color); return; }
  int32_t dx = 0, dy = r;
  int32_t d = 3 - 2 * r;
  while (dx <= dy) {
    setPixel(x + dx, y + dy, (uint16_t)color);
    setPixel(x - dx, y + dy, (uint16_t)color);
    setPixel(x + dx, y - dy, (uint16_t)color);
    setPixel(x - dx, y - dy, (uint16_t)color);
    setPixel(x + dy, y + dx, (uint16_t)color);
    setPixel(x - dy, y + dx, (uint16_t)color);
    setPixel(x + dy, y - dx, (uint16_t)color);
    setPixel(x - dy, y - dx, (uint16_t)color);
    if (d < 0) d += 4 * dx + 6;
    else { d += 4 * (dx - dy) + 10; dy--; }
    dx++;
  }
}

void TFT_eSPI::fillCircle(int32_t x, int32_t y, int32_t r, uint32_t color) {
  if (r <= 0) { setPixel(x, y, (uint16_t)color); return; }
  for (int32_t dy = -r; dy <= r; dy++) {
    int32_t dx = (int32_t)sqrt((double)(r * r - dy * dy));
    fillRectClipped(x - dx, y + dy, 2 * dx + 1, 1, (uint16_t)color);
  }
}

// 椭圆轮廓（1px）：行列双向扫描线描点。vbpages 的装饰椭圆都很小
//（温度计球茎 4x4、罗盘点 10x10/10x2、5x5），双向扫描的并集是连续闭合
//轮廓；大半径下行向在两端会略稀疏，但本固件没有大椭圆调用。
void TFT_eSPI::drawEllipse(int32_t cx, int32_t cy, int32_t rx, int32_t ry, uint32_t color) {
  if (rx <= 0 || ry <= 0) return;
  uint16_t c = (uint16_t)color;
  for (int32_t dy = -ry; dy <= ry; dy++) {
    float t = 1.0f - (float)(dy * dy) / (float)(ry * ry);
    if (t < 0) t = 0;
    int32_t dx = (int32_t)(rx * sqrtf(t) + 0.5f);
    setPixel(cx + dx, cy + dy, c);
    setPixel(cx - dx, cy + dy, c);
  }
  for (int32_t dx = -rx; dx <= rx; dx++) {
    float t = 1.0f - (float)(dx * dx) / (float)(rx * rx);
    if (t < 0) t = 0;
    int32_t dy = (int32_t)(ry * sqrtf(t) + 0.5f);
    setPixel(cx + dx, cy + dy, c);
    setPixel(cx + dx, cy - dy, c);
  }
}

void TFT_eSPI::fillTriangle(int32_t x0, int32_t y0, int32_t x1, int32_t y1,
                            int32_t x2, int32_t y2, uint32_t color) {
  // 按 y 排序后扫描线填充
  if (y0 > y1) { std::swap(y0, y1); std::swap(x0, x1); }
  if (y1 > y2) { std::swap(y1, y2); std::swap(x1, x2); }
  if (y0 > y1) { std::swap(y0, y1); std::swap(x0, x1); }
  auto edgeX = [](int32_t xa, int32_t ya, int32_t xb, int32_t yb, int32_t y) -> float {
    if (ya == yb) return (float)xa;
    return xa + (float)(xb - xa) * (float)(y - ya) / (float)(yb - ya);
  };
  for (int32_t y = y0; y <= y2; y++) {
    float xa, xb;
    if (y < y1) {
      xa = edgeX(x0, y0, x1, y1, y);
      xb = edgeX(x0, y0, x2, y2, y);
    } else {
      xa = edgeX(x1, y1, x2, y2, y);
      xb = edgeX(x0, y0, x2, y2, y);
    }
    if (xa > xb) std::swap(xa, xb);
    int32_t xs = (int32_t)ceilf(xa);
    int32_t xe = (int32_t)floorf(xb);
    if (xe >= xs) fillRectClipped(xs, y, xe - xs + 1, 1, (uint16_t)color);
  }
}

void TFT_eSPI::drawPixel(int32_t x, int32_t y, uint32_t color) {
  setPixel(x, y, (uint16_t)color);
}

// ---------------- 文字 ----------------
void TFT_eSPI::setCursor(int32_t x, int32_t y) {
  cursorX_ = x;
  cursorY_ = y;
}

void TFT_eSPI::setTextFont(uint8_t font) {
  textfont_ = (font == 0) ? 1 : (font > 8 ? 1 : font);
  gfxFont_ = nullptr;  // 与 TFT_eSPI 一致：换内置字体即清 GFX 字模
}

void TFT_eSPI::setTextSize(uint8_t size) {
  textsize_ = size == 0 ? 1 : size;
}

void TFT_eSPI::setTextDatum(uint8_t datum) {
  textdatum_ = datum;
}

void TFT_eSPI::setTextColor(uint32_t fg, uint32_t bg) {
  textcolor_ = fg;
  // bg 省略时 TFT_eSPI 保持旧背景色；显式传 0xFFFFFFFF 表示“不改背景”
  if (bg != 0xFFFFFFFF) textbgcolor_ = bg;
}

void TFT_eSPI::setFreeFont(const GFXfont* font) {
  if (font == nullptr) {
    setTextFont(1);
    return;
  }
  textfont_ = 1;
  gfxFont_ = font;
  glyph_ab_ = 0;
  glyph_bb_ = 0;
  uint16_t numChars = (uint16_t)(font->last - font->first);
  for (uint16_t c = 0; c < numChars; c++) {
    const GFXglyph* g = &font->glyph[c];
    int8_t ab = (int8_t)-g->yOffset;
    if (ab > glyph_ab_) glyph_ab_ = ab;
    int8_t bb = (int8_t)(g->height - ab);
    if (bb > glyph_bb_) glyph_bb_ = bb;
  }
}

int16_t TFT_eSPI::fontHeight() {
  if (gfxFont_) return (int16_t)(gfxFont_->yAdvance * textsize_);
  switch (textfont_) {
    case 1: return 8 * textsize_;
    case 2: return chr_hgt_f16 * textsize_;
    case 4: return chr_hgt_f32 * textsize_;
    case 6: return chr_hgt_f64 * textsize_;
    case 7: return chr_hgt_f7s * textsize_;
    case 8: return chr_hgt_f72 * textsize_;
    default: return 8 * textsize_;
  }
}

static int16_t glyphWidthBuiltin(uint8_t font, uint16_t c) {
  if (c < 32 || c > 127) return 0;
  int idx = c - 32;
  switch (font) {
    case 1: return 6;
    case 2: return widtbl_f16[idx];
    case 4: return widtbl_f32[idx];
    case 6: return widtbl_f64[idx];
    case 7: return widtbl_f7s[idx];
    case 8: return widtbl_f72[idx];
    default: return 6;
  }
}

int16_t TFT_eSPI::charAdvance(uint16_t c) {
  if (gfxFont_) {
    if (c >= gfxFont_->first && c <= gfxFont_->last) {
      const GFXglyph* g = &gfxFont_->glyph[c - gfxFont_->first];
      return (int16_t)(g->xAdvance * textsize_);
    }
    return 0;
  }
  return (int16_t)(glyphWidthBuiltin(textfont_, c) * textsize_);
}

int16_t TFT_eSPI::textWidth(const char* str) {
  if (!str) return 0;
  int32_t w = 0;
  // 与 TFT_eSPI 一致：GFX 字模末字符用 xOffset+width（非数字时）
  size_t len = strlen(str);
  for (size_t i = 0; i < len; i++) {
    uint16_t c = (uint8_t)str[i];
    if (gfxFont_) {
      if (c >= gfxFont_->first && c <= gfxFont_->last) {
        const GFXglyph* g = &gfxFont_->glyph[c - gfxFont_->first];
        bool last = (i == len - 1);
        bool digit = (c >= '0' && c <= '9');
        if (!last || digit) w += g->xAdvance;
        else w += (int8_t)g->xOffset + g->width;
      }
    } else {
      w += glyphWidthBuiltin(textfont_, c);
    }
  }
  return (int16_t)(w * textsize_);
}

void TFT_eSPI::drawCharGLCD(int32_t x, int32_t y, uint16_t c) {
  if (c > 255) return;
  bool fillbg = (textcolor_ != textbgcolor_);
  for (int8_t i = 0; i < 6; i++) {
    uint8_t line = (i == 5) ? 0x00 : glcd_font[c * 5 + i];
    for (int8_t j = 0; j < 8; j++) {
      bool on = (line & 0x01) != 0;
      if (on) {
        if (textsize_ == 1) setPixel(x + i, y + j, (uint16_t)textcolor_);
        else fillRectClipped(x + i * textsize_, y + j * textsize_, textsize_, textsize_, (uint16_t)textcolor_);
      } else if (fillbg) {
        if (textsize_ == 1) setPixel(x + i, y + j, (uint16_t)textbgcolor_);
        else fillRectClipped(x + i * textsize_, y + j * textsize_, textsize_, textsize_, (uint16_t)textbgcolor_);
      }
      line >>= 1;
    }
  }
}

void TFT_eSPI::drawCharFont2(int32_t x, int32_t y, uint16_t c) {
  if (c < 32 || c > 127) return;
  int idx = c - 32;
  int width = widtbl_f16[idx];
  const uint8_t* p = chrtbl_f16[idx];
  int height = chr_hgt_f16;
  int w = (width + 6) / 8;  // 每行字节数（与 TFT_eSPI 一致）
  bool fillbg = (textcolor_ != textbgcolor_);
  for (int32_t i = 0; i < height; i++) {
    if (fillbg) fillRectClipped(x, y + i * textsize_, width * textsize_, textsize_, (uint16_t)textbgcolor_);
    for (int32_t k = 0; k < w; k++) {
      uint8_t line = p[w * i + k];
      if (!line) continue;
      for (int bit = 0; bit < 8; bit++) {
        if (line & (0x80 >> bit)) {
          int px = k * 8 + bit;
          if (textsize_ == 1) setPixel(x + px, y + i, (uint16_t)textcolor_);
          else fillRectClipped(x + px * textsize_, y + i * textsize_, textsize_, textsize_, (uint16_t)textcolor_);
        }
      }
    }
  }
}

void TFT_eSPI::drawCharRLE(int32_t x, int32_t y, uint16_t c, uint8_t font) {
  if (c < 32 || c > 127) return;
  int idx = c - 32;
  const uint8_t* widtbl = nullptr;
  const uint8_t* const* chrtbl = nullptr;
  int height = 0;
  switch (font) {
    case 4: widtbl = widtbl_f32; chrtbl = chrtbl_f32; height = chr_hgt_f32; break;
    case 6: widtbl = widtbl_f64; chrtbl = chrtbl_f64; height = chr_hgt_f64; break;
    case 7: widtbl = widtbl_f7s; chrtbl = chrtbl_f7s; height = chr_hgt_f7s; break;
    case 8: widtbl = widtbl_f72; chrtbl = chrtbl_f72; height = chr_hgt_f72; break;
    default: return;
  }
  int width = widtbl[idx];
  const uint8_t* p = chrtbl[idx];
  int total = width * height;
  bool fillbg = (textcolor_ != textbgcolor_);
  int pc = 0;
  while (pc < total) {
    uint8_t line = *p++;
    bool fg = (line & 0x80) != 0;
    int run = (line & 0x7F) + 1;
    if (run > total - pc) run = total - pc;
    if (fg || fillbg) {
      uint32_t col = fg ? textcolor_ : textbgcolor_;
      int rem = run;
      while (rem > 0) {
        int px = pc % width;
        int py = pc / width;
        int seg = width - px;
        if (seg > rem) seg = rem;
        if (textsize_ == 1) {
          fillRectClipped(x + px, y + py, seg, 1, (uint16_t)col);
        } else {
          fillRectClipped(x + px * textsize_, y + py * textsize_, seg * textsize_, textsize_, (uint16_t)col);
        }
        pc += seg;
        rem -= seg;
      }
    } else {
      pc += run;
    }
  }
}

void TFT_eSPI::drawCharGFX(int32_t x, int32_t y, uint16_t c) {
  // x,y 是基线原点（drawString 已按 glyph_ab 调整过 poY）
  if (!gfxFont_) return;
  if (c < gfxFont_->first || c > gfxFont_->last) return;
  const GFXglyph* glyph = &gfxFont_->glyph[c - gfxFont_->first];
  const uint8_t* bitmap = gfxFont_->bitmap;
  uint32_t bo = glyph->bitmapOffset;
  uint8_t w = glyph->width, h = glyph->height;
  int8_t xo = glyph->xOffset, yo = glyph->yOffset;
  uint8_t bits = 0, bit = 0;
  uint16_t hpc = 0;  // 连续前景像素计数（成段画横线）
  for (uint8_t yy = 0; yy < h; yy++) {
    for (uint8_t xx = 0; xx < w; xx++) {
      if (bit == 0) {
        bits = bitmap[bo++];
        bit = 0x80;
      }
      if (bits & bit) {
        hpc++;
      } else if (hpc) {
        if (textsize_ == 1) {
          fillRectClipped(x + xo + xx - hpc, y + yo + yy, hpc, 1, (uint16_t)textcolor_);
        } else {
          fillRectClipped(x + (xo + xx - hpc) * textsize_, y + (yo + yy) * textsize_,
                          hpc * textsize_, textsize_, (uint16_t)textcolor_);
        }
        hpc = 0;
      }
      bit >>= 1;
    }
    if (hpc) {
      if (textsize_ == 1) {
        fillRectClipped(x + xo + w - hpc, y + yo + yy, hpc, 1, (uint16_t)textcolor_);
      } else {
        fillRectClipped(x + (xo + w - hpc) * textsize_, y + (yo + yy) * textsize_,
                        hpc * textsize_, textsize_, (uint16_t)textcolor_);
      }
      hpc = 0;
    }
  }
}

int16_t TFT_eSPI::drawChar(int32_t x, int32_t y, uint16_t c) {
  if (!c) return 0;
  if (gfxFont_) {
    drawCharGFX(x, y, c);
    return charAdvance(c);
  }
  switch (textfont_) {
    case 1: drawCharGLCD(x, y, c); break;
    case 2: drawCharFont2(x, y, c); break;
    case 4:
    case 6:
    case 7:
    case 8: drawCharRLE(x, y, c, textfont_); break;
    default: drawCharGLCD(x, y, c); break;
  }
  return charAdvance(c);
}

int16_t TFT_eSPI::drawString(const char* str, int32_t poX, int32_t poY) {
  if (!str) return 0;
  int16_t cwidth = textWidth(str);
  int16_t cheight = 8 * textsize_;
  if (gfxFont_) {
    cheight = glyph_ab_ * textsize_;
    poY += cheight;  // GFX 字模按基线定位
    if (textdatum_ == BL_DATUM || textdatum_ == BC_DATUM || textdatum_ == BR_DATUM) {
      cheight += glyph_bb_ * textsize_;
    }
  } else if (textfont_ != 1) {
    cheight = fontHeight();
  }

  // datum 定位（只实现仪表用到的 TL/TC/MC，其余按 TFT_eSPI 同款）
  switch (textdatum_) {
    case TC_DATUM: poX -= cwidth / 2; break;
    case TR_DATUM: poX -= cwidth; break;
    case ML_DATUM: poY -= cheight / 2; break;
    case MC_DATUM: poX -= cwidth / 2; poY -= cheight / 2; break;
    case MR_DATUM: poX -= cwidth; poY -= cheight / 2; break;
    case BL_DATUM: poY -= cheight; break;
    case BC_DATUM: poX -= cwidth / 2; poY -= cheight; break;
    case BR_DATUM: poX -= cwidth; poY -= cheight; break;
    default: break;  // TL_DATUM
  }

  // GFX 字模且背景不透明时，先清背景块（与 TFT_eSPI 一致）
  if (gfxFont_ && textcolor_ != textbgcolor_) {
    int16_t bh = (glyph_ab_ + glyph_bb_) * textsize_;
    size_t len = strlen(str);
    int16_t xo = 0;
    if (len > 0) {
      uint16_t c2 = (uint8_t)str[0];
      if (c2 >= gfxFont_->first && c2 <= gfxFont_->last) {
        const GFXglyph* g = &gfxFont_->glyph[c2 - gfxFont_->first];
        xo = (int16_t)((int8_t)g->xOffset * textsize_);
        if (xo > 0) xo = 0;
      }
    }
    fillRect(poX + xo, poY - glyph_ab_ * textsize_, cwidth, bh, textbgcolor_);
  }

  int16_t sumX = 0;
  for (const char* p = str; *p; p++) {
    uint16_t c = (uint8_t)*p;
    sumX += drawChar(poX + sumX, poY, c);
  }
  return sumX;
}

size_t TFT_eSPI::print(const char* s) {
  if (!s) return 0;
  int16_t w = drawString(s, cursorX_, cursorY_);
  cursorX_ += w;
  return strlen(s);
}

size_t TFT_eSPI::print(int v) {
  char buf[16];
  snprintf(buf, sizeof(buf), "%d", v);
  return print(buf);
}

// ---------------- 块写（drawRle 用） ----------------
void TFT_eSPI::setAddrWindow(int32_t x, int32_t y, int32_t w, int32_t h) {
  awX0_ = x;
  awY0_ = y;
  awX1_ = x + w - 1;
  awY1_ = y + h - 1;
  awX_ = x;
  awY_ = y;
  awSet_ = true;
}

void TFT_eSPI::pushColors(uint16_t* colors, uint32_t len, bool swap) {
  if (!fb_ || !colors || len == 0 || !awSet_) return;
  // TFT_eSPI 语义：swap=true 时面板显示 data[i] 本身（字节已在总线上换好）；
  // 帧缓冲存 bswap16 后的值，故 swap=true 存 bswap16(data[i])，否则存 data[i]。
  for (uint32_t i = 0; i < len; i++) {
    if (awY_ > awY1_) break;
    uint16_t v = swap ? toPanel(colors[i]) : colors[i];
    if (awX_ >= 0 && awX_ < GAUGE_LCD_WIDTH && awY_ >= 0 && awY_ < GAUGE_LCD_HEIGHT) {
      fb_[awY_ * GAUGE_LCD_WIDTH + awX_] = v;
    }
    markDirty(awX_, awY_, 1, 1);
    awX_++;
    if (awX_ > awX1_) {
      awX_ = awX0_;
      awY_++;
    }
  }
}

// ---------------- 帧回刷 ----------------
// D-01/D-02（2026-12-08 同步屏障版）：
//  - 每次 draw_bitmap 提交后发 NOP 屏障等对应 DMA 完成（驱动 tx_param
//    先排空在途事务再发轮询 NOP），才复用源缓冲；屏障失败不释放缓冲
//    所有权（在途标志保持 true，脏区保留，下帧重试）。
//  - 脏区快照：进入时保存本次待推送脏区；只有全部传输成功且 DMA 完成后，
//    且快照区仍是当前脏区（推送期间无新脏区）时才清除 dirty_；失败保留待重试。
//  - 任务模型（已用源码核实）：markDirty 与 flush 严格在 gaugeTask 内串行执行
//    （uiTask ← gaugeTaskLoop ← gaugeTask；drawXiaozhiPage 亦只在 uiTask 内调），
//    故推送期间正常无新脏区；但清理逻辑仍按快照比对处理，不默认假设。
//  - flush() 只在任务上下文执行（uiTask/init，均在 gaugeTask 内），允许阻塞等待。
//  - 回调 on_color_trans_done 仍注册，仅作诊断计数（见 lcdLogSyncStats
//    每秒日志 submit/cb 对照）；不再用信号量等待作复用同步（上一版信号量
//    等待板级实测回调从未到达，见文件头 D-01 说明）。
void TFT_eSPI::flush() {
  if (!ready_ || !dirty_ || !fb_) return;
  auto* panel = (esp_lcd_panel_handle_t)panel_;
  auto* panel_io = (esp_lcd_panel_io_handle_t)panelIo_;
  // D-02：保存本次待推送脏区快照。dirty_ 不在此处清除，待全部成功后再提交清理。
  int32_t x0 = dx0_, y0 = dy0_, x1 = dx1_, y1 = dy1_;
  // D-01：每秒一次同步统计（submit/cb/barrier 对照）。
  lcdLogSyncStats();

  // 全宽脏区：帧缓冲行连续，直接推
  if (x0 == 0 && x1 == GAUGE_LCD_WIDTH - 1) {
    s_lcdDmaInFlight = true;
    esp_err_t err = esp_lcd_panel_draw_bitmap(panel, 0, y0, GAUGE_LCD_WIDTH, y1 + 1,
                                              fb_ + y0 * GAUGE_LCD_WIDTH);
    if (err != ESP_OK) {
      // 未排队、无 DMA 在途；清除在途标志，保留脏区，下帧重试。
      s_lcdDmaInFlight = false;
      ESP_LOGE(TAG, "flush: draw_bitmap failed: %s", esp_err_to_name(err));
      return;
    }
    s_lcdSubmitCount = (uint32_t)(s_lcdSubmitCount + 1);
    if (!lcdSyncBarrier(panel_io)) {
      // 屏障失败：DMA 可能仍在读 fb_；不清除 dirty_，不复用缓冲（在途标志保持 true）。
      // 下一帧 draw_bitmap 内 CASET/RASET（tx_param）会先排空在途事务再提交，
      // 故不会在旧 DMA 未完成时覆盖源缓冲。
      return;
    }
    s_lcdDmaInFlight = false;
    // DMA 已完成；只有快照区仍是当前脏区（推送期间无新脏区）时才清除。
    if (dirty_ && dx0_ == x0 && dy0_ == y0 && dx1_ == x1 && dy1_ == y1) {
      dirty_ = false;
    }
    // 若脏区已扩大（推送期间产生新脏区），保留 dirty_=true，下帧再推扩大后的区域。
    return;
  }
  // 局部脏区：分条拷贝到连续缓冲再推（ILI9341 不支持 draw_bitmap_2d）
  int32_t w = x1 - x0 + 1;
  int32_t h = y1 - y0 + 1;
  size_t rowBytes = (size_t)w * sizeof(uint16_t);
  size_t rowsPerStrip = kBlitBufBytes / rowBytes;
  if (rowsPerStrip == 0) rowsPerStrip = 1;  // 防御性；rowBytes 最大 640，不可达
  if (!blitBuf_) return;
  for (int32_t y = y0; y <= y1;) {
    int32_t strip = (int32_t)rowsPerStrip;
    if (y + strip - 1 > y1) strip = y1 - y + 1;
    for (int32_t r = 0; r < strip; r++) {
      memcpy(blitBuf_ + r * w, fb_ + (y + r) * GAUGE_LCD_WIDTH + x0, rowBytes);
    }
    s_lcdDmaInFlight = true;
    esp_err_t err = esp_lcd_panel_draw_bitmap(panel, x0, y, x1 + 1, y + strip, blitBuf_);
    if (err != ESP_OK) {
      s_lcdDmaInFlight = false;
      ESP_LOGE(TAG, "flush: draw_bitmap failed at y=%d: %s", (int)y, esp_err_to_name(err));
      // D-02：保留未成功区域——本条及以下（y..y1）尚未上屏。若推送期间无新脏区
      // （当前脏区仍等于快照），把 dy0_ 收紧到 y，只重推未成功的 strip；
      // 若有新脏区（脏区已扩大），保留扩大后的当前脏区，不动。
      if (dx0_ == x0 && dy0_ == y0 && dx1_ == x1 && dy1_ == y1) {
        dy0_ = y;
      }
      dirty_ = true;
      return;
    }
    s_lcdSubmitCount = (uint32_t)(s_lcdSubmitCount + 1);
    if (!lcdSyncBarrier(panel_io)) {
      // 屏障失败：DMA 可能仍在读 blitBuf_；保留本条及以下区域，不复用缓冲。
      if (dx0_ == x0 && dy0_ == y0 && dx1_ == x1 && dy1_ == y1) {
        dy0_ = y;
      }
      dirty_ = true;
      return;
    }
    s_lcdDmaInFlight = false;
    y += strip;
  }
  // 全部 strip 成功且 DMA 完成；只有快照区仍是当前脏区时才清除。
  if (dirty_ && dx0_ == x0 && dy0_ == y0 && dx1_ == x1 && dy1_ == y1) {
    dirty_ = false;
  }
}

// GPT 诊断：强制整屏刷新（debug_force_full_flush）。不改帧缓冲内容，只把脏区
// 标全屏并推整帧到 LCD。供串口 FULLFLUSH 命令调用。
void TFT_eSPI::debugForceFullFlush() {
  markDirty(0, 0, GAUGE_LCD_WIDTH, GAUGE_LCD_HEIGHT);
  flush();
}

// ---------------- TFT_eSprite（真实现，V-B 7-B 离屏过渡用） ----------------
// 绘图目标是自有 PSRAM 缓冲（bswap16 格式，与帧缓冲一致）；基类全部绘图
// 方法经 fb_ 操作，createSprite 后 fb_ 指向本缓冲，g_draw 指过来即离屏绘制。
// pushSprite() 经主屏 setAddrWindow + pushColors 一次性推回（swap=false，
// 两边存的都是 bswap16 后的值）。

void* TFT_eSprite::createSprite(int32_t w, int32_t h) {
  deleteSprite();
  if (w <= 0 || h <= 0) return nullptr;
  size_t bytes = (size_t)w * (size_t)h * sizeof(uint16_t);
  uint16_t* buf = (uint16_t*)heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM);
  if (!buf) return nullptr;
  spriteFb_ = buf;
  sw_ = w;
  sh_ = h;
  setBufferTarget(spriteFb_);
  return spriteFb_;
}

void TFT_eSprite::deleteSprite() {
  if (spriteFb_) {
    heap_caps_free(spriteFb_);
    spriteFb_ = nullptr;
  }
  sw_ = 0;
  sh_ = 0;
  setBufferTarget(nullptr);
}

void TFT_eSprite::pushSprite(int32_t x, int32_t y) {
  if (!tft_ || !spriteFb_ || sw_ <= 0 || sh_ <= 0) return;
  tft_->setAddrWindow(x, y, sw_, sh_);
  tft_->pushColors(spriteFb_, (uint32_t)(sw_ * sh_), false);
}

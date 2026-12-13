// Copyright (c) 2026 抖音搜索啊赛 (Douyin search Asai) / rossi9380 - Qashqai OBD Gauge (see NOTICE / LICENSE)
// ============================================================
// B-14 临时测试打点（堆内存 P0–P6，测试用，用后删除）
// 只读观测：只读堆统计与任务栈高水位，不分配任何堆内存、不改业务逻辑、
// 不改变任何分配行为。测试完成后是否保留，由 GPT 裁定；默认用后删除。
// 打印走 Serial.write/Serial.printf → USB CDC（与 Serial 同一输出：
// arduino_compat.cc:80-86 的 Serial::write 调 fwrite(stdout)，
// 且 sdkconfig 有 CONFIG_ESP_CONSOLE_USB_CDC=y），与 [SPR7] 日志同一串口流。
// 2026-12-08 SHOT v2 修复：此前直接 fwrite(stdout)/printf，绕过了 SHOT 传输期
// 的 Serial 门控（arduino_compat.cc shotTxGateAllow）与 ESP_LOG 屏蔽，P6 打点
// （每 60 秒一次）会在传输中途把 "[HEAP] phase=..." 行插进二进制流，导致主机
// 块头解析错位（实测 chunk 28 处 seq=18523 即 "[HEAP] p" 的 ASCII）。改走
// Serial 后，传输期间门控会把非 usbTxTask 的输出丢弃（假装成功），不再漏流。
// 本文件 header-only：main/CMakeLists.txt:203-204 已把
// boards/es3n28p-gauge 与 boards/es3n28p-gauge/gauge 列入 INCLUDE_DIRS，
// 各调用点只需 #include "heap_probe.h"，无需改 CMake。
// 测点定义、字段格式与筛查线见 docs/gpt-review-supplement/10-heap-probe-spec.md。
// ============================================================
#pragma once

#include <cstddef>
#include <cstdint>
#include <cstdio>

#include <esp_heap_caps.h>
#include <esp_system.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

#include "Arduino.h"  // Serial：打点走 Serial.write/printf，受 SHOT 传输门控保护

// 由任务创建点回填的句柄（定义见 main.cc / gauge/main.cpp）。
// 句柄为空时对应栈字段打 0（任务尚未创建），不阻塞其他字段。
extern TaskHandle_t g_heapMainTaskHandle;
extern TaskHandle_t g_heapGaugeTaskHandle;

// M4: 总开关。台架测试期间 1; 测完改 0 (全部打点变空函数, 不改调用点)。
#ifndef GAUGE_HEAP_PROBE
#define GAUGE_HEAP_PROBE 1
#endif
#if GAUGE_HEAP_PROBE
// 栈高水位：ESP-IDF 的 uxTaskGetStackHighWaterMark() 返回单位是字节，
// 不是原生 FreeRTOS 的字（ESP-IDF v6.1.1《Minimizing RAM Usage》：
// "returns the value in bytes (not words as stated in the standard
// FreeRTOS documentation)"；xTaskCreate 的栈深参数同样是字节）。
// 本函数直接返回字节数，不做 ×4 换算；512 字节预警线直接对照返回值。
static inline uint32_t heapProbeStackBytes(TaskHandle_t h) {
  if (h == nullptr) return 0;
  return (uint32_t)uxTaskGetStackHighWaterMark(h);
}

// 按名取任务句柄（音频任务与壁纸任务的句柄在 AudioService /
// gaugeStartWallpaperDownload 内部，未导出，只能按名取）。
// INCLUDE_xTaskGetHandle 在 IDF >= v4.4 的 FreeRTOSConfig.h 里为 1；
// 未开启或未找到时返回 nullptr，对应栈字段打 0。
static inline TaskHandle_t heapProbeTaskByName(const char* name) {
#if defined(INCLUDE_xTaskGetHandle) && (INCLUDE_xTaskGetHandle == 1)
  return xTaskGetHandle(name);
#else
  (void)name;
  return nullptr;
#endif
}

// 打一条 [HEAP] 行。字段顺序与 07-q6-q9-evidence.md §8.2 建议格式一致，
// 末尾追加音频任务三栈与 tMs（见 10-heap-probe-spec.md §3）。
// 全程只用栈上缓冲（char buf[320]），不分配堆。
// minFreeHeap / minFreePsram 是自启动以来的累计最低水位（单调只减），
// 即“整个初始化过程中的最低值”，不是本测点的瞬时值。
static inline void heapProbe(const char* phase) {
  char buf[320];
  int n = snprintf(
      buf, sizeof buf,
      "[HEAP] phase=%s tMs=%lu freeHeap=%u freePsram=%u largestInternal=%u "
      "largestPsram=%u minFreeHeap=%u minFreePsram=%u stackGauge=%u stackMain=%u "
      "stackWallpaper=%u stackAudioIn=%u stackAudioOut=%u stackOpus=%u\n",
      phase, (unsigned long)(xTaskGetTickCount() * portTICK_PERIOD_MS),
      (unsigned)esp_get_free_heap_size(),
      (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM),
      (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT),
      (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM),
      (unsigned)esp_get_minimum_free_heap_size(),
      (unsigned)heap_caps_get_minimum_free_size(MALLOC_CAP_SPIRAM),
      (unsigned)heapProbeStackBytes(g_heapGaugeTaskHandle),
      (unsigned)heapProbeStackBytes(g_heapMainTaskHandle),
      (unsigned)heapProbeStackBytes(heapProbeTaskByName("wallpaper_dl")),
      (unsigned)heapProbeStackBytes(heapProbeTaskByName("audio_input")),
      (unsigned)heapProbeStackBytes(heapProbeTaskByName("audio_output")),
      (unsigned)heapProbeStackBytes(heapProbeTaskByName("opus_codec")));
  if (n > 0) {
    size_t m = (size_t)n < sizeof buf ? (size_t)n : sizeof buf - 1;
    // 经 Serial（受 SHOT 门控保护），不用 fwrite(stdout)，见文件头注释。
    Serial.write((const uint8_t*)buf, m);
  }
}

// 关键分配打点：申请大小、成功与否、分配后剩余空间。
// detailBytes：与本次分配相关的实际字节数（0 表示无；jpg_download 一行用它记实下字节数）。
static inline void heapProbeAlloc(const char* phase, const char* what, size_t reqBytes,
                                  bool ok, size_t detailBytes) {
  char buf[256];
  int n = snprintf(buf, sizeof buf,
                   "[HEAP-ALLOC] phase=%s what=%s reqBytes=%u ok=%d detailBytes=%u "
                   "freeHeapAfter=%u freePsramAfter=%u largestInternalAfter=%u "
                   "largestPsramAfter=%u\n",
                   phase, what, (unsigned)reqBytes, ok ? 1 : 0, (unsigned)detailBytes,
                   (unsigned)esp_get_free_heap_size(),
                   (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM),
                   (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL |
                                                              MALLOC_CAP_8BIT),
                   (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM));
  if (n > 0) {
    size_t m = (size_t)n < sizeof buf ? (size_t)n : sizeof buf - 1;
    // 经 Serial（受 SHOT 门控保护），不用 fwrite(stdout)，见文件头注释。
    Serial.write((const uint8_t*)buf, m);
  }
}

// 收尾堆完整性检查。注意：本固件 sdkconfig 为 CONFIG_HEAP_POISONING_DISABLED=y，
// 该检查只校验堆结构，不查 poison 字节（见 spec §6）。
static inline void heapProbeIntegrity() {
  bool ok = heap_caps_check_integrity_all(true);
  // 经 Serial（受 SHOT 门控保护），不用 printf，见文件头注释。
  Serial.printf("[HEAP-CHECK] integrity=%s\n", ok ? "PASS" : "FAIL");
}
#else
static inline void heapProbe(const char*) {}
static inline void heapProbeAlloc(const char*, const char*, size_t, bool, size_t) {}
static inline void heapProbeIntegrity() {}
#endif

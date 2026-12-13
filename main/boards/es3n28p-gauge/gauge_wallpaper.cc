// Copyright (c) 2026 抖音搜索啊赛 (Douyin search Asai) / rossi9380 - Qashqai OBD Gauge (see NOTICE / LICENSE)
// ============================================================
// 自定义壁纸实现（二期）
// 流程：esp_http_client 下载整图到 PSRAM（上限 2MB）→ esp_new_jpeg 解码
// → 双线性缩放到 320×240 RGB565 → LittleFS /wallpaper.bin。
// 全部在后台任务里做，不阻塞主任务与仪表任务。
// ============================================================
#include "gauge_wallpaper.h"
#include "heap_probe.h"  // B-14 临时测试打点（测试用，用后删除）

#include <cstring>

#include <LittleFS.h>
#include <esp_http_client.h>
#include <esp_crt_bundle.h>  // M1: https 证书校验 (需 CONFIG_MBEDTLS_CERTIFICATE_BUNDLE=y)
#include <esp_jpeg_dec.h>
#include <esp_log.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <esp_heap_caps.h>  // 二期：IDF 6.1 里 heap_caps.h 已改名 esp_heap_caps.h

static const char* TAG = "gauge_wallpaper";
static const char* kWallpaperPath = "/wallpaper.bin";
static const size_t kMaxDownloadBytes = 2 * 1024 * 1024;  // 图片下载上限 2MB
static const int kTargetW = 320;
static const int kTargetH = 240;

static volatile bool s_downloading = false;

bool gaugeHasWallpaper() {
  File f = LittleFS.open(kWallpaperPath, "r");
  if (!f) return false;
  bool ok = (f.size() == (size_t)kTargetW * kTargetH * 2);
  f.close();
  return ok;
}

bool gaugeReadWallpaper(uint16_t* out) {
  if (!out) return false;
  File f = LittleFS.open(kWallpaperPath, "r");
  if (!f) return false;
  if (f.size() != (size_t)kTargetW * kTargetH * 2) {
    f.close();
    return false;
  }
  size_t got = f.read((uint8_t*)out, kTargetW * kTargetH * 2);
  f.close();
  return got == (size_t)kTargetW * kTargetH * 2;
}

// 双线性缩放 RGB565 → 目标尺寸（源与目标行宽已知）
static void scaleRgb565(const uint16_t* src, int sw, int sh, uint16_t* dst, int dw, int dh) {
  for (int y = 0; y < dh; y++) {
    int sy = y * sh / dh;
    int sy2 = (sy + 1 < sh) ? sy + 1 : sy;
    int fy = (y * sh % dh) * 256 / dh;
    for (int x = 0; x < dw; x++) {
      int sx = x * sw / dw;
      int sx2 = (sx + 1 < sw) ? sx + 1 : sx;
      int fx = (x * sw % dw) * 256 / dw;
      auto px = [&](int xx, int yy) -> uint32_t {
        uint16_t p = src[yy * sw + xx];
        return (uint32_t)p;
      };
      // 在 RGB565 分量上做双线性插值（5/6/5 位分别插值）
      uint32_t p00 = px(sx, sy), p10 = px(sx2, sy), p01 = px(sx, sy2), p11 = px(sx2, sy2);
      auto mix = [&](int shift, int mask) -> uint32_t {
        int v00 = (p00 >> shift) & mask, v10 = (p10 >> shift) & mask;
        int v01 = (p01 >> shift) & mask, v11 = (p11 >> shift) & mask;
        int top = v00 + ((v10 - v00) * fx >> 8);
        int bot = v01 + ((v11 - v01) * fx >> 8);
        return (uint32_t)(top + ((bot - top) * fy >> 8));
      };
      uint32_t r = mix(11, 0x1F), g = mix(5, 0x3F), b = mix(0, 0x1F);
      dst[y * dw + x] = (uint16_t)((r << 11) | (g << 5) | b);
    }
  }
}

// JPEG 解码回调：esp_new_jpeg 非 block 模式一次解整图，不用回调。

static void wallpaperTask(void* arg) {
  std::string* url = static_cast<std::string*>(arg);
  ESP_LOGI(TAG, "Download wallpaper: %s", url->c_str());

  uint8_t* jpg = (uint8_t*)heap_caps_malloc(kMaxDownloadBytes, MALLOC_CAP_SPIRAM);
  if (!jpg) {
    ESP_LOGE(TAG, "No PSRAM for download buffer");
    heapProbeAlloc("P5a", "jpg_download", kMaxDownloadBytes, false, 0);  // B-14：2MB 下载缓冲申请失败
    delete url;
    s_downloading = false;
    vTaskDelete(nullptr);
    return;
  }
  heapProbeAlloc("P5a", "jpg_download", kMaxDownloadBytes, true, 0);  // B-14：2MB 下载缓冲申请

  // 1. 下载（open → fetch_headers → read 循环；perform() 会内部消费 body，不能再 read）
  esp_http_client_config_t cfg = {};
  cfg.url = url->c_str();
  cfg.timeout_ms = 30000;
  cfg.buffer_size = 4096;
  cfg.crt_bundle_attach = esp_crt_bundle_attach;  // M1
  esp_http_client_handle_t client = esp_http_client_init(&cfg);
  size_t total = 0;
  bool ok = false;
  if (client) {
    esp_err_t err = esp_http_client_open(client, 0);
    if (err == ESP_OK) {
      err = esp_http_client_fetch_headers(client);
      if (err == ESP_OK) {
        int status = esp_http_client_get_status_code(client);
        int len = esp_http_client_get_content_length(client);
        if (status == 200 && len > 0 && (size_t)len <= kMaxDownloadBytes) {
          int got = 0;
          while (got < len) {
            int n = esp_http_client_read(client, (char*)jpg + got, len - got);
            if (n <= 0) break;
            got += n;
          }
          if (got == len) {
            total = (size_t)len;
            ok = true;
          } else {
            ESP_LOGE(TAG, "Download incomplete: %d/%d", got, len);
          }
        } else {
          ESP_LOGE(TAG, "Bad status %d or content length %d", status, len);
        }
      } else {
        ESP_LOGE(TAG, "fetch_headers failed: %s", esp_err_to_name(err));
      }
      esp_http_client_close(client);
    } else {
      ESP_LOGE(TAG, "HTTP open failed: %s", esp_err_to_name(err));
    }
    esp_http_client_cleanup(client);
  }
  delete url;

  if (!ok) {
    heap_caps_free(jpg);
    s_downloading = false;
    vTaskDelete(nullptr);
    return;
  }
  heapProbeAlloc("P5a", "jpg_downloaded", total, true, total);  // B-14：实际下载字节数（申请 2MB、实占 total）
  heapProbe("P5a");  // B-14：下载完成（jpg 缓冲持有 total 字节）

  // 2. JPEG 解码（esp_new_jpeg，非 block 模式一次解整图，输出 RGB565_LE）
  jpeg_dec_config_t decCfg = {};
  decCfg.output_type = JPEG_PIXEL_FORMAT_RGB565_LE;
  decCfg.rotate = JPEG_ROTATE_0D;
  decCfg.block_enable = false;
  jpeg_dec_handle_t dec = nullptr;
  jpeg_error_t jerr = jpeg_dec_open(&decCfg, &dec);
  if (jerr != JPEG_ERR_OK || !dec) {
    ESP_LOGE(TAG, "jpeg_dec_open failed: %d", (int)jerr);
    heap_caps_free(jpg);
    s_downloading = false;
    vTaskDelete(nullptr);
    return;
  }

  jpeg_dec_io_t io = {};
  io.inbuf = jpg;
  io.inbuf_len = (int)total;
  jpeg_dec_header_info_t info = {};
  jerr = jpeg_dec_parse_header(dec, &io, &info);
  if (jerr != JPEG_ERR_OK) {
    ESP_LOGE(TAG, "jpeg parse header failed: %d", (int)jerr);
    jpeg_dec_close(dec);
    heap_caps_free(jpg);
    s_downloading = false;
    vTaskDelete(nullptr);
    return;
  }
  ESP_LOGI(TAG, "JPEG %dx%d", info.width, info.height);
  // M1: 解码尺寸上限 200 万像素 (输出 <=4MB), 防大图吃光 PSRAM。
  // fix17: 单边再限 4096, 防极端长宽比 (如 100000x20) 像素数过关但
  // 行缓冲/缩放索引异常。
  if (info.width <= 0 || info.height <= 0 || info.width > 4096 ||
      info.height > 4096 ||
      (size_t)info.width * (size_t)info.height > 2u * 1000u * 1000u) {
    ESP_LOGE(TAG, "JPEG too large: %dx%d", info.width, info.height);
    jpeg_dec_close(dec);
    heap_caps_free(jpg);
    s_downloading = false;
    vTaskDelete(nullptr);
    return;
  }

  // 输出缓冲须 16 字节对齐（jpeg_calloc_align 要求）；大小以库返回为准
  int outLen = 0;
  jerr = jpeg_dec_get_outbuf_len(dec, &outLen);
  // fix17: 输出缓冲上限与像素上限同口径 (200 万像素 RGB565 = 4MB, 留对齐余量),
  // 库返回异常大值时拒绝, 不盲目申请。
  if (jerr != JPEG_ERR_OK || outLen <= 0 || outLen > 4 * 1024 * 1024 + 4096) {
    ESP_LOGE(TAG, "jpeg get outbuf len failed: %d", (int)jerr);
    jpeg_dec_close(dec);
    heap_caps_free(jpg);
    s_downloading = false;
    vTaskDelete(nullptr);
    return;
  }
  uint16_t* srcBuf = (uint16_t*)heap_caps_aligned_alloc(16, (size_t)outLen, MALLOC_CAP_SPIRAM);
  if (!srcBuf) {
    ESP_LOGE(TAG, "No PSRAM for decode buffer");
    heapProbeAlloc("P5b", "jpeg_decode", (size_t)outLen, false, 0);  // B-14：解码缓冲申请失败
    jpeg_dec_close(dec);
    heap_caps_free(jpg);
    s_downloading = false;
    vTaskDelete(nullptr);
    return;
  }
  heapProbeAlloc("P5b", "jpeg_decode", (size_t)outLen, true, 0);  // B-14：解码输出缓冲申请（16 字节对齐）
  io.outbuf = (uint8_t*)srcBuf;
  io.out_size = outLen;
  jerr = jpeg_dec_process(dec, &io);
  jpeg_dec_close(dec);
  heapProbe("P5b");  // B-14：解码完成峰值（jpg 2MB + 解码缓冲同时存在，尚未释放）
  heap_caps_free(jpg);
  if (jerr != JPEG_ERR_OK) {
    ESP_LOGE(TAG, "jpeg decode failed: %d", (int)jerr);
    heap_caps_free(srcBuf);
    s_downloading = false;
    vTaskDelete(nullptr);
    return;
  }

  // 3. 缩放到 320×240
  uint16_t* dstBuf = (uint16_t*)heap_caps_malloc((size_t)kTargetW * kTargetH * 2,
                                                 MALLOC_CAP_SPIRAM);
  if (!dstBuf) {
    ESP_LOGE(TAG, "No PSRAM for scaled buffer");
    heapProbeAlloc("P5c", "wallpaper_scaled", (size_t)kTargetW * kTargetH * 2, false, 0);  // B-14：缩放缓冲申请失败
    heap_caps_free(srcBuf);
    s_downloading = false;
    vTaskDelete(nullptr);
    return;
  }
  heapProbeAlloc("P5c", "wallpaper_scaled", (size_t)kTargetW * kTargetH * 2, true, 0);  // B-14：缩放输出缓冲申请（150KB）
  scaleRgb565(srcBuf, info.width, info.height, dstBuf, kTargetW, kTargetH);
  heapProbe("P5c");  // B-14：缩放完成（解码缓冲 + 缩放缓冲同时存在，尚未释放）
  heap_caps_free(srcBuf);

  // 4. 存 LittleFS
  File f = LittleFS.open("/wallpaper.tmp", "w");  // M1: 先写临时文件, 成功后 rename, 失败不动旧壁纸
  if (!f) {
    ESP_LOGE(TAG, "Cannot open wallpaper file for write");
    heap_caps_free(dstBuf);
    s_downloading = false;
    vTaskDelete(nullptr);
    return;
  }
  size_t written = f.write((uint8_t*)dstBuf, (size_t)kTargetW * kTargetH * 2);
  f.close();
  heap_caps_free(dstBuf);
  heapProbe("P5d");  // B-14：写盘完成（三缓冲均已释放，本任务稳态）
  if (written != (size_t)kTargetW * kTargetH * 2) {
    ESP_LOGE(TAG, "Wallpaper write incomplete: %u (old wallpaper kept)", (unsigned)written);
    LittleFS.remove("/wallpaper.tmp");
  } else if (!LittleFS.rename("/wallpaper.tmp", kWallpaperPath)) {
    // fix17: rename 失败保留旧壁纸, 不再误报 saved。
    ESP_LOGE(TAG, "Wallpaper rename failed (old wallpaper kept)");
    LittleFS.remove("/wallpaper.tmp");
  } else {
    ESP_LOGI(TAG, "Wallpaper saved (%u bytes)", (unsigned)written);
  }
  s_downloading = false;
  vTaskDelete(nullptr);
}

bool gaugeStartWallpaperDownload(const std::string& url) {
  if (s_downloading) return false;
  if (url.empty() || url.size() > 512) return false;
  if (url.rfind("http://", 0) != 0 && url.rfind("https://", 0) != 0) return false;
  s_downloading = true;
  std::string* u = new std::string(url);
  // M1: 任务栈 8192 对 TLS 偏小, 改 12288 (用 B-14 的 stackWallpaper 高水位定最终值)
  BaseType_t ret = xTaskCreate(wallpaperTask, "wallpaper_dl", 12288, u, 2, nullptr);
  if (ret != pdPASS) {
    delete u;
    s_downloading = false;
    return false;
  }
  return true;
}

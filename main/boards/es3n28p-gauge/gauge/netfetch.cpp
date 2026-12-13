// Copyright (c) 2026 抖音搜索啊赛 (Douyin search Asai) / rossi9380 - Qashqai OBD Gauge (see NOTICE / LICENSE)
// ============================================================
// 联网取数任务 (32 号报告第 4/5 项; 2026-12-08)
// 见 netfetch.h。取数失败不碰快照、不编数、不阻塞 UI。
// ============================================================
#include "netfetch.h"

#include <Arduino.h>

#include <cJSON.h>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <esp_crt_bundle.h>
#include <esp_heap_caps.h>
#include <esp_http_client.h>
#include <esp_log.h>
#include <esp_netif_sntp.h>  // fix21b 网络对时
#include "clocksrc.h"
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

#include "data.h"
#include "gauge_bridge.h"
#include "gauge_page_xiaozhi.h"

static const char* TAG = "netfetch";

// 默认位置 (GPS 无定位时用；缺省为北京，使用者按手册改成自己所在的城市)。
static const double kDefaultLat = 39.90;
static const double kDefaultLon = 116.40;
// fix21: 家里/天气拆间隔。旧逻辑两者同绑 30 分钟一轮且家里排在天气
// 后面, 一轮失败家里卡空白到下一轮 (最长 30 分钟), 是"有时候不显示
// 灯光"主因。现: 家里 60 秒一轮 (灯光会变)、失败 15 秒重试且保留上次
// 快照不空白; 天气 30 分钟一轮、失败 5 分钟重试 (天气卡 45 分钟内算
// 新鲜, 见 gauge_page_xiaozhi.cc)。
static const uint32_t kHomeIntervalMs = 60UL * 1000;
static const uint32_t kHomeRetryMs = 15UL * 1000;
static const uint32_t kWeatherIntervalMs = 30UL * 60 * 1000;
static const uint32_t kWeatherRetryMs = 5UL * 60 * 1000;
// fix23: 天气从未成功时 30 秒重试 (旧逻辑首次失败等 5 分钟, 车上
// 在线却长时间无天气); 成功过之后失败仍 5 分钟 (快照保留不空白)。
static const uint32_t kWeatherFirstRetryMs = 30UL * 1000;
// fix21 进小智页立即拉: kick 标志 (ui 任务置位, netfetch 任务消费)。
static volatile bool s_kick = false;
static volatile bool s_kickWeather = false;  // fix23
void netfetchKick() { s_kick = true; s_kickWeather = true; }  // fix23: 进小智页 kick 时天气无数据一并拉
// 单次 GET 缓冲 (天气 JSON 约 3KB、家里 JSON, 留足余量)。
static const size_t kBufCap = 16384;

// ---------------- HTTP GET (壁纸下载同款: esp_http_client + crt_bundle) ----------------
// 成功返回 HTTP 状态码 (200) 且 buf 为 NUL 结尾的 body; 失败返回 -1。
static int httpGet(const char* url, char* buf, size_t cap, int timeoutMs) {
  if (!url || !buf || cap < 2) return -1;
  esp_http_client_config_t cfg = {};
  cfg.url = url;
  cfg.timeout_ms = timeoutMs;
  cfg.buffer_size = 4096;
  cfg.crt_bundle_attach = esp_crt_bundle_attach;
  esp_http_client_handle_t client = esp_http_client_init(&cfg);
  if (!client) return -1;
  int status = -1;
  size_t got = 0;
  buf[0] = 0;
  if (esp_http_client_open(client, 0) == ESP_OK) {
    if (esp_http_client_fetch_headers(client) == ESP_OK) {
      status = esp_http_client_get_status_code(client);
      // fix21b: HTTP Date 头作网络时间样本 (SNTP UDP 被挡时兜底;
      // hub 每 60 秒一轮, 精度秒级足够显示)。只喂统一时钟, 不编数。
      char* dateHdr = nullptr;
      if (esp_http_client_get_header(client, "Date", &dateHdr) == ESP_OK &&
          dateHdr) {
        int64_t ep = clockParseHttpDate(dateHdr);
        if (ep > 0) clockGlobalOfferNet(ep, millis());
      }
      if (status == 200) {
        while (got + 1 < cap) {
          int n = esp_http_client_read(client, buf + got, (int)(cap - got - 1));
          if (n <= 0) break;
          got += (size_t)n;
        }
        buf[got] = 0;
      }
    } else {
      ESP_LOGW(TAG, "fetch_headers failed: %s", url);
    }
    esp_http_client_close(client);
  } else {
    ESP_LOGW(TAG, "HTTP open failed: %s", url);
  }
  esp_http_client_cleanup(client);
  if (status != 200) return -1;
  return status;
}

// ---------------- 映射 (与主机测试 test_uidetail.cc 同款逻辑, 须对账) ----------------
// WMO 天气码 -> 小智页状况码 (0 晴 1 多云 2 阴 3 雨 4 雷阵雨 5 雪 6 雾)。
static int wmoToCond(int code) {
  if (code == 0) return 0;
  if (code == 1 || code == 2) return 1;
  if (code == 3) return 2;
  if (code == 45 || code == 48) return 6;
  if (code == 51 || code == 53 || code == 55 || code == 56 || code == 57 ||
      code == 61 || code == 63 || code == 65 || code == 66 || code == 67 ||
      code == 80 || code == 81 || code == 82)
    return 3;
  if (code == 71 || code == 73 || code == 75 || code == 77 || code == 85 || code == 86)
    return 5;
  if (code == 95 || code == 96 || code == 99) return 4;
  return 1;  // 未知码按多云 (不编晴/雨)。
}

// 风速 km/h -> 蒲福风级。
static int kmhToBeaufort(float kmh) {
  if (kmh < 1) return 0;
  if (kmh < 6) return 1;
  if (kmh < 12) return 2;
  if (kmh < 20) return 3;
  if (kmh < 29) return 4;
  if (kmh < 39) return 5;
  if (kmh < 50) return 6;
  if (kmh < 62) return 7;
  if (kmh < 75) return 8;
  if (kmh < 89) return 9;
  if (kmh < 103) return 10;
  if (kmh < 118) return 11;
  return 12;
}

// 风向度数 -> 八方位中文 (北/东北/东/东南/南/西南/西/西北)。
static const char* degToCompass(float deg) {
  static const char* kDirs[8] = {"北", "东北", "东", "东南", "南", "西南", "西", "西北"};
  while (deg < 0) deg += 360.0f;
  while (deg >= 360.0f) deg -= 360.0f;
  int idx = (int)((deg + 22.5f) / 45.0f) % 8;
  return kDirs[idx];
}

// UV 指数 -> 中文强度。
static const char* uvToText(float uv) {
  if (uv < 3) return "弱";
  if (uv < 6) return "中等";
  if (uv < 8) return "强";
  if (uv < 11) return "很强";
  return "极强";
}

// 美国 AQI -> 中文空气质量。
static const char* aqiToText(int aqi) {
  if (aqi <= 50) return "优";
  if (aqi <= 100) return "良好";
  if (aqi <= 150) return "轻度污染";
  if (aqi <= 200) return "中度污染";
  if (aqi <= 300) return "重度污染";
  return "严重污染";
}

// cJSON 取数/取串 (缺失或类型不对返回 false, 不崩)。
static bool jsonGetNum(cJSON* obj, const char* key, double* out) {
  if (!obj || !key || !out) return false;
  cJSON* it = cJSON_GetObjectItem(obj, key);
  if (!cJSON_IsNumber(it)) return false;
  *out = it->valuedouble;
  return true;
}
static bool jsonGetStr(cJSON* obj, const char* key, const char** out) {
  if (!obj || !key || !out) return false;
  cJSON* it = cJSON_GetObjectItem(obj, key);
  if (!cJSON_IsString(it) || !it->valuestring) return false;
  *out = it->valuestring;
  return true;
}

// ---------------- 天气 (Open-Meteo, 免 key) ----------------
// 预报: 当前 + 今日/明日高低 + 逐时。空气质量另调一个接口 (尽力, 失败填 "--")。
static bool fetchWeather(double lat, double lon, const char* city, WeatherSnapshot* out) {
  char url[512];
  snprintf(url, sizeof url,
           "https://api.open-meteo.com/v1/forecast?latitude=%.4f&longitude=%.4f"
           "&current=temperature_2m,relative_humidity_2m,weather_code,wind_speed_10m,"
           "wind_direction_10m&hourly=temperature_2m,weather_code"
           "&daily=temperature_2m_max,temperature_2m_min,weather_code,uv_index_max"
           "&timezone=Asia%%2FShanghai&forecast_days=2",
           lat, lon);
  char* buf = (char*)heap_caps_malloc(kBufCap, MALLOC_CAP_SPIRAM);
  if (!buf) {
    ESP_LOGE(TAG, "no PSRAM for weather buffer");
    return false;
  }
  bool ok = false;
  if (httpGet(url, buf, kBufCap, 20000) == 200) {
    cJSON* root = cJSON_Parse(buf);
    if (root) {
      WeatherSnapshot w;
      double d = 0;
      const char* s = nullptr;
      cJSON* cur = cJSON_GetObjectItem(root, "current");
      cJSON* daily = cJSON_GetObjectItem(root, "daily");
      cJSON* hourly = cJSON_GetObjectItem(root, "hourly");
      bool hasCur = cur && jsonGetNum(cur, "temperature_2m", &d);
      if (hasCur) {
        w.tempC = (int)lrint(d);
        if (jsonGetNum(cur, "relative_humidity_2m", &d)) w.humidity = (int)lrint(d);
        if (jsonGetNum(cur, "weather_code", &d)) w.cond = wmoToCond((int)lrint(d));
        if (jsonGetNum(cur, "wind_speed_10m", &d)) w.windLevel = kmhToBeaufort((float)d);
        if (jsonGetNum(cur, "wind_direction_10m", &d))
          snprintf(w.windDir, sizeof w.windDir, "%s", degToCompass((float)d));
        const char* curTime = nullptr;
        jsonGetStr(cur, "time", &curTime);
        if (daily) {
          cJSON* mx = cJSON_GetObjectItem(daily, "temperature_2m_max");
          cJSON* mn = cJSON_GetObjectItem(daily, "temperature_2m_min");
          cJSON* dc = cJSON_GetObjectItem(daily, "weather_code");
          cJSON* uv = cJSON_GetObjectItem(daily, "uv_index_max");
          if (cJSON_IsArray(mx) && cJSON_GetArraySize(mx) >= 2) {
            w.todayHigh = (int)lrint(cJSON_GetArrayItem(mx, 0)->valuedouble);
            w.tomorrowHigh = (int)lrint(cJSON_GetArrayItem(mx, 1)->valuedouble);
          }
          if (cJSON_IsArray(mn) && cJSON_GetArraySize(mn) >= 2) {
            w.todayLow = (int)lrint(cJSON_GetArrayItem(mn, 0)->valuedouble);
            w.tomorrowLow = (int)lrint(cJSON_GetArrayItem(mn, 1)->valuedouble);
          }
          if (cJSON_IsArray(dc) && cJSON_GetArraySize(dc) >= 2)
            w.tomorrowCond = wmoToCond((int)lrint(cJSON_GetArrayItem(dc, 1)->valuedouble));
          if (cJSON_IsArray(uv) && cJSON_GetArraySize(uv) >= 1)
            snprintf(w.uv, sizeof w.uv, "%s", uvToText((float)cJSON_GetArrayItem(uv, 0)->valuedouble));
          else
            snprintf(w.uv, sizeof w.uv, "--");
        }
        // 逐时 4 格: [0] 现在 (当前值) + [1..3] 之后 3 小时。
        snprintf(w.hours[0].label, sizeof w.hours[0].label, "现在");
        w.hours[0].cond = w.cond;
        w.hours[0].tempC = w.tempC;
        if (hourly && curTime) {
          cJSON* ht = cJSON_GetObjectItem(hourly, "time");
          cJSON* htemp = cJSON_GetObjectItem(hourly, "temperature_2m");
          cJSON* hcode = cJSON_GetObjectItem(hourly, "weather_code");
          int n = (cJSON_IsArray(ht) ? cJSON_GetArraySize(ht) : 0);
          int nextIdx = -1;
          for (int i = 0; i < n; i++) {
            cJSON* t = cJSON_GetArrayItem(ht, i);
            if (cJSON_IsString(t) && t->valuestring && strcmp(t->valuestring, curTime) > 0) {
              nextIdx = i;
              break;
            }
          }
          for (int k = 1; k <= 3; k++) {
            int idx = (nextIdx >= 0) ? nextIdx + k - 1 : -1;
            if (idx >= 0 && idx < n && cJSON_IsArray(htemp) && cJSON_IsArray(hcode)) {
              cJSON* t = cJSON_GetArrayItem(ht, idx);
              if (cJSON_IsString(t) && t->valuestring && strlen(t->valuestring) >= 13) {
                char hh[3] = {t->valuestring[11], t->valuestring[12], 0};
                snprintf(w.hours[k].label, sizeof w.hours[k].label, "%s时", hh);
              } else {
                snprintf(w.hours[k].label, sizeof w.hours[k].label, "--时");
              }
              w.hours[k].tempC = (int)lrint(cJSON_GetArrayItem(htemp, idx)->valuedouble);
              w.hours[k].cond = wmoToCond((int)lrint(cJSON_GetArrayItem(hcode, idx)->valuedouble));
            } else {
              // 逐时取不到: 该格显 "--", 不编数。
              snprintf(w.hours[k].label, sizeof w.hours[k].label, "--时");
              w.hours[k].tempC = 0;
              w.hours[k].cond = 0;
            }
          }
        } else {
          for (int k = 1; k <= 3; k++) {
            snprintf(w.hours[k].label, sizeof w.hours[k].label, "--时");
            w.hours[k].tempC = 0;
            w.hours[k].cond = 0;
          }
        }
        snprintf(w.city, sizeof w.city, "%s", city ? city : "北京");
        w.hasData = true;
        w.updatedMs = millis();
        *out = w;
        ok = true;
      } else {
        ESP_LOGW(TAG, "weather JSON missing current.temperature_2m");
      }
      cJSON_Delete(root);
    } else {
      ESP_LOGW(TAG, "weather JSON parse failed");
    }
  }
  heap_caps_free(buf);
  return ok;
}

// 空气质量 (Open-Meteo air-quality, 免 key; 尽力, 失败 air 填 "--")。
static void fetchAir(double lat, double lon, WeatherSnapshot* w) {
  snprintf(w->air, sizeof w->air, "--");
  char url[256];
  snprintf(url, sizeof url,
           "https://air-quality-api.open-meteo.com/v1/air-quality?latitude=%.4f"
           "&longitude=%.4f&current=us_aqi",
           lat, lon);
  char* buf = (char*)heap_caps_malloc(kBufCap, MALLOC_CAP_SPIRAM);
  if (!buf) return;
  if (httpGet(url, buf, kBufCap, 15000) == 200) {
    cJSON* root = cJSON_Parse(buf);
    if (root) {
      cJSON* cur = cJSON_GetObjectItem(root, "current");
      double d = 0;
      if (cur && jsonGetNum(cur, "us_aqi", &d))
        snprintf(w->air, sizeof w->air, "%s", aqiToText((int)lrint(d)));
      cJSON_Delete(root);
    }
  }
  heap_caps_free(buf);
}

// GPS 定位时的城市名 (bigdatacloud 免 key 逆地理; 尽力, 失败回 "GPS定位")。
static void fetchCity(double lat, double lon, char* city, size_t n) {
  snprintf(city, n, "GPS定位");
  char url[256];
  snprintf(url, sizeof url,
           "https://api.bigdatacloud.net/data/reverse-geocode-client?latitude=%.4f"
           "&longitude=%.4f&localityLanguage=zh",
           lat, lon);
  char* buf = (char*)heap_caps_malloc(kBufCap, MALLOC_CAP_SPIRAM);
  if (!buf) return;
  if (httpGet(url, buf, kBufCap, 10000) == 200) {
    cJSON* root = cJSON_Parse(buf);
    if (root) {
      const char* s = nullptr;
      if (jsonGetStr(root, "city", &s) && s && s[0]) snprintf(city, n, "%s", s);
      cJSON_Delete(root);
    }
  }
  heap_caps_free(buf);
}

// ---------------- 家里 (公开版默认未配置) ----------------
// 公开版本不连任何私人服务, 家里卡显示「未配置」。想接自己的服务时,
// 在 fetchHome 里取数填 HomeSnapshot 并返回 true (字段见
// gauge_page_xiaozhi.h); 失败返回 false 时保留上次快照、不空白。
// 刷新节奏: 60 秒一轮, 失败 15 秒重试, 进小智页 netfetchKick() 立即拉。
static bool fetchHome(HomeSnapshot* out) {
  (void)out;
  return false;  // 未配置
}

// ---------------- 任务 ----------------
static void netfetchTask(void* arg) {
  (void)arg;
  uint32_t nextWeatherMs = 0;      // 0 = 立即到期 (首轮)
  bool weatherEverOk = false;      // fix23: 天气是否成功过 (重试间隔/kick 门控)
  uint32_t lastHomeAttemptMs = 0;   // fix21: kick 限流 (10 秒内刚拉过忽略)
  for (;;) {
    // 等在线 (小智已连服务器才有网; 离线时不取、不重试刷屏)。
    // fix21: 离线期间不碰快照, 家里卡保留上次值; kick 请求保留,
    // 联网恢复后第一轮立即拉。
    while (!GaugeBridge::GetInstance().IsOnline()) {
      vTaskDelay(pdMS_TO_TICKS(5000));
    }
    // 上线后等 5 秒让网络稳定, 再取 (MiFi 恢复同此路径)。
    vTaskDelay(pdMS_TO_TICKS(5000));
    // fix21b: SNTP 网络对时 (只启一次; smooth 模式不跳变系统时钟,
    // 同步回调喂统一时钟作网络源, 与 GPS 互兜底)。
    {
      static bool s_sntpStarted = false;
      if (!s_sntpStarted) {
        s_sntpStarted = true;
        // CONFIG_LWIP_SNTP_MAX_SERVERS=1, 只配一个 (阿里云 NTP 国内快)。
        esp_sntp_config_t cfg = ESP_NETIF_SNTP_DEFAULT_CONFIG("ntp.aliyun.com");
        cfg.smooth_sync = true;
        cfg.sync_cb = [](struct timeval* tv) {
          if (tv && tv->tv_sec > 0)
            clockGlobalOfferNet((int64_t)tv->tv_sec, millis());
        };
        if (esp_netif_sntp_init(&cfg) != ESP_OK)
          ESP_LOGW(TAG, "SNTP init failed, HTTP Date still feeds clock");
      }
    }
    if (!GaugeBridge::GetInstance().IsOnline()) continue;

    // 在线会话: 家里 60 秒一轮 (失败 15 秒重试), 天气到期才取且排在
    // 家里之后 (旧逻辑天气排前面, 最坏堵家里 45 秒)。
    while (GaugeBridge::GetInstance().IsOnline()) {
      lastHomeAttemptMs = millis();
      HomeSnapshot h;
      uint32_t homeDelayMs;
      if (fetchHome(&h)) {
        xiaozhiPageSetHome(h);
        GaugeBridge::GetInstance().SetHomeSnapshot(h);  // 二期 A 组：回填给 gauge.home_status 工具读
        ESP_LOGI(TAG, "home ok: lights %d/%d services %d/%d",
                 h.lightsOn, h.lightsOff, h.hubOk, h.hubTotal);
        homeDelayMs = kHomeIntervalMs;
      } else {
        // fix21: 失败保留上次快照 (页面+桥都不覆盖), 不空白; 15 秒重试。
        // 从未成功过时快照保持初始 offline, 页面显 --。
        ESP_LOGD(TAG, "home not configured or fetch failed, keep last snapshot");
        homeDelayMs = kHomeIntervalMs;  // 未配置时不密重试; 接了服务可改回 kHomeRetryMs
      }
      s_kick = false;  // 本轮已拉, 消费 kick (取数期间新到的 kick 同样已覆盖)

      // fix23: 进小智页 kick 且天气从未成功 -> 本轮一并拉天气,
      // 不等重试到期 (kick 在等待段消费并 break 到本轮)。
      if (!weatherEverOk && s_kickWeather) nextWeatherMs = 0;
      s_kickWeather = false;
      if (nextWeatherMs == 0 ||
          (int32_t)(millis() - nextWeatherMs) >= 0) {
        // 位置: GPS 有定位用 GPS 坐标 (城市名尽力反查), 否则默认北京。
        double lat = kDefaultLat, lon = kDefaultLon;
        char city[16] = "北京";
        if (g_vd.gpsFix) {
          lat = g_vd.gpsLat;
          lon = g_vd.gpsLon;
          fetchCity(lat, lon, city, sizeof city);
        }
        WeatherSnapshot w;
        if (fetchWeather(lat, lon, city, &w)) {
          fetchAir(lat, lon, &w);
          xiaozhiPageSetWeather(w);
          ESP_LOGI(TAG, "weather ok: %s %dC cond %d hum %d%% wind L%d",
                   w.city, w.tempC, w.cond, w.humidity, w.windLevel);
          weatherEverOk = true;  // fix23
          nextWeatherMs = millis() + kWeatherIntervalMs;
        } else {
          ESP_LOGW(TAG, "weather fetch failed, keep old snapshot");
          // fix23: 从未成功 30 秒重试, 成功过 5 分钟; 快照保留。
          nextWeatherMs = millis() +
              (weatherEverOk ? kWeatherRetryMs : kWeatherFirstRetryMs);
        }
      }

      // 等下一轮家里取数 (1 秒一段): 离线早醒回外层等恢复; 进小智页
      // kick 早醒立即重拉 (距上次尝试 <10 秒则忽略, 防切页刷接口)。
      for (uint32_t waited = 0; waited < homeDelayMs; waited += 1000) {
        vTaskDelay(pdMS_TO_TICKS(1000));
        if (!GaugeBridge::GetInstance().IsOnline()) break;
        if (s_kick) {
          s_kick = false;
          if ((uint32_t)(millis() - lastHomeAttemptMs) >= 10000) break;
        }
      }
    }
  }
}

void netfetchStartTask() {
  // 栈 12KB (壁纸下载同款: HTTPS + cJSON 调用链深)、优先级 2 (低于仪表 5)。
  BaseType_t ret = xTaskCreate(netfetchTask, "netfetch", 12288, nullptr, 2, nullptr);
  if (ret != pdPASS) {
    ESP_LOGE(TAG, "netfetch task create failed");
  }
}

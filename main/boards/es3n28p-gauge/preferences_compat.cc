// Copyright (c) 2026 抖音搜索啊赛 (Douyin search Asai) / rossi9380 - Qashqai OBD Gauge (see NOTICE / LICENSE)
// ============================================================
// Preferences 兼容垫片实现（NVS）
// 编码与 Arduino-ESP32 2.0.17 Preferences.cpp 逐项一致：
//   UChar->u8；UInt->u32；Float/Double/Bytes->blob；每次 put 后 commit。
// ============================================================
#include "Preferences.h"

#include <cstring>
#include <nvs.h>
#include <nvs_flash.h>

Preferences::~Preferences() { end(); }

bool Preferences::begin(const char* name, bool readOnly) {
  if (handle_) end();
  nvs_handle_t h = 0;
  esp_err_t err = nvs_open(name, readOnly ? NVS_READONLY : NVS_READWRITE, &h);
  if (err != ESP_OK) return false;
  handle_ = (void*)(uintptr_t)h;
  readOnly_ = readOnly;
  return true;
}

void Preferences::end() {
  if (!handle_) return;
  nvs_close((nvs_handle_t)(uintptr_t)handle_);
  handle_ = nullptr;
}

void Preferences::clear() {
  if (!handle_ || readOnly_) return;
  if (nvs_erase_all((nvs_handle_t)(uintptr_t)handle_) == ESP_OK)
    nvs_commit((nvs_handle_t)(uintptr_t)handle_);
}

bool Preferences::remove(const char* key) {
  if (!handle_ || readOnly_ || !key) return false;
  if (nvs_erase_key((nvs_handle_t)(uintptr_t)handle_, key) != ESP_OK) return false;
  return nvs_commit((nvs_handle_t)(uintptr_t)handle_) == ESP_OK;
}

// 2026-12-10 fix1: 键存在性检查 (见 Preferences.h 注释)。nvs_find_key 返回
// ESP_OK = 键存在 (任意类型), ESP_ERR_NVS_NOT_FOUND = 不存在; 其他错误亦判不存在。
// 2026-12-10 fix2 (GPT 28 段): 上述"其他错误亦判不存在"会把 NVS 查询失败
// 静默当成键不存在。拆为三态 keyStatus(): 仅 ESP_OK=存在、仅
// ESP_ERR_NVS_NOT_FOUND=不存在, 其余错误 (句柄无效/参数异常/NVS 内部错误)
// 一律 QUERY_ERROR, 由调用方记日志并跳过本次清理/迁移, 下次启动重试。
// isKey() 保留 bool 语义 (仅 EXISTS 返回 true), 供老调用方用。
Preferences::KeyStatus Preferences::keyStatus(const char* key) {
  if (!handle_ || !key) return KeyStatus::QUERY_ERROR;
  nvs_type_t type;
  esp_err_t err = nvs_find_key((nvs_handle_t)(uintptr_t)handle_, key, &type);
  if (err == ESP_OK) return KeyStatus::EXISTS;
  if (err == ESP_ERR_NVS_NOT_FOUND) return KeyStatus::NOT_FOUND;
  return KeyStatus::QUERY_ERROR;
}

bool Preferences::isKey(const char* key) {
  return keyStatus(key) == KeyStatus::EXISTS;
}

// 2026-12-10 fix3 (GPT 29 段 O10 补证): 带状态的 u8 读取 (见
// Preferences.h 注释)。nvs_get_u8 返回 ESP_OK=读到值；
// ESP_ERR_NVS_NOT_FOUND=键不存在；ESP_ERR_NVS_TYPE_MISMATCH
// (键是其他类型) 与其他错误一律 QUERY_ERROR——调用方不得把默认值
// 当成真实标记值，须整轮跳过、下次重试。
Preferences::KeyStatus Preferences::getUCharStatus(const char* key, uint8_t& out) {
  if (!handle_ || !key) return KeyStatus::QUERY_ERROR;
  uint8_t v = 0;
  esp_err_t err = nvs_get_u8((nvs_handle_t)(uintptr_t)handle_, key, &v);
  if (err == ESP_OK) { out = v; return KeyStatus::EXISTS; }
  if (err == ESP_ERR_NVS_NOT_FOUND) return KeyStatus::NOT_FOUND;
  return KeyStatus::QUERY_ERROR;
}

uint8_t Preferences::getUChar(const char* key, uint8_t defaultValue) {
  if (!handle_ || !key) return defaultValue;
  uint8_t v = defaultValue;
  if (nvs_get_u8((nvs_handle_t)(uintptr_t)handle_, key, &v) != ESP_OK)
    return defaultValue;
  return v;
}

uint32_t Preferences::getUInt(const char* key, uint32_t defaultValue) {
  if (!handle_ || !key) return defaultValue;
  uint32_t v = defaultValue;
  if (nvs_get_u32((nvs_handle_t)(uintptr_t)handle_, key, &v) != ESP_OK)
    return defaultValue;
  return v;
}

float Preferences::getFloat(const char* key, float defaultValue) {
  if (!handle_ || !key) return defaultValue;
  float v = defaultValue;
  // Arduino 存 float 为 blob(4 字节)；先按 blob 读
  size_t len = sizeof(float);
  if (nvs_get_blob((nvs_handle_t)(uintptr_t)handle_, key, &v, &len) == ESP_OK &&
      len == sizeof(float))
    return v;
  // 防御：若某写入方存成 u32，按位 reinterpret
  uint32_t bits = 0;
  if (nvs_get_u32((nvs_handle_t)(uintptr_t)handle_, key, &bits) == ESP_OK) {
    memcpy(&v, &bits, sizeof(v));
    return v;
  }
  return defaultValue;
}

size_t Preferences::getBytes(const char* key, void* buf, size_t maxLen) {
  if (!handle_ || !key || !buf || maxLen == 0) return 0;
  size_t len = maxLen;
  if (nvs_get_blob((nvs_handle_t)(uintptr_t)handle_, key, buf, &len) != ESP_OK)
    return 0;
  return len;
}

size_t Preferences::putUChar(const char* key, uint8_t value) {
  if (!handle_ || readOnly_ || !key) return 0;
  if (nvs_set_u8((nvs_handle_t)(uintptr_t)handle_, key, value) != ESP_OK) return 0;
  if (nvs_commit((nvs_handle_t)(uintptr_t)handle_) != ESP_OK) return 0;
  return 1;
}

size_t Preferences::putUInt(const char* key, uint32_t value) {
  if (!handle_ || readOnly_ || !key) return 0;
  if (nvs_set_u32((nvs_handle_t)(uintptr_t)handle_, key, value) != ESP_OK) return 0;
  if (nvs_commit((nvs_handle_t)(uintptr_t)handle_) != ESP_OK) return 0;
  return 4;
}

size_t Preferences::putFloat(const char* key, float value) {
  return putBytes(key, &value, sizeof(float));
}

size_t Preferences::putBytes(const char* key, const void* value, size_t len) {
  if (!handle_ || readOnly_ || !key || !value || len == 0) return 0;
  if (nvs_set_blob((nvs_handle_t)(uintptr_t)handle_, key, value, len) != ESP_OK)
    return 0;
  if (nvs_commit((nvs_handle_t)(uintptr_t)handle_) != ESP_OK) return 0;
  return len;
}

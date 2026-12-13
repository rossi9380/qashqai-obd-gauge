// Copyright (c) 2026 抖音搜索啊赛 (Douyin search Asai) / rossi9380 - Qashqai OBD Gauge (see NOTICE / LICENSE)
// ============================================================
// Preferences.h —— Arduino Preferences 兼容垫片（二期合一固件）
// 底层走 IDF NVS，命名空间与键名与阶段 5 完全一致（"gauge" / lastPage /
// odoKm / totalFuelL / birthM / birthD /
// lastGps / battRestV / battCrankMinV / corner / gauge）。
// 存储编码与 Arduino-ESP32 2.0.17 的 Preferences.cpp 逐项一致：
//   UChar -> nvs u8；UInt -> nvs u32；Float -> nvs blob(4 字节)；
//   Bytes -> nvs blob。V-A.5 写下的 NVS 数据可直接读回（生日等不丢）。
// ============================================================
#pragma once

#include <cstdint>
#include <cstddef>

class Preferences {
 public:
  Preferences() = default;
  ~Preferences();
  Preferences(const Preferences&) = delete;
  Preferences& operator=(const Preferences&) = delete;

  bool begin(const char* name, bool readOnly = false);
  void end();
  void clear();
  bool remove(const char* key);
  // 2026-12-10 fix1: 键存在性检查 (Arduino Preferences 的 isKey, 本垫片原先未提供)。
  // store.cpp NVS 旧键清理用它区分"键不存在 (正常)"与"删除失败 (须记日志)";
  // remove() 本身对两种情形都返回 false, 无法区分。
  // 2026-12-10 fix2 (GPT 28 段): isKey() 的 bool 无法区分"键不存在"与
  // "查询本身失败" (如句柄无效、NVS 内部错误), 调用方会把查询失败误当成
  // 键不存在而静默跳过清理/迁移。keyStatus() 区分三种状态; isKey() 保留
  // (仅 ESP_OK 返回 true), 供不需要区分错误的老调用方用。
  enum class KeyStatus { EXISTS, NOT_FOUND, QUERY_ERROR };
  KeyStatus keyStatus(const char* key);
  // 2026-12-10 fix3 (GPT 29 段 O10 补证): 带状态的 u8 读取。
  // keyStatus() 只能判断键是否存在，不能判断读值是否成功；旧
  // getUChar(key, 默认值) 在键存在但读值失败时把默认值当成真实数据
  // (如 mig2done 读失败得 0 被当成"未完成"，mig2src 读失败得 0xFF
  // 被当成损坏标记)。本函数区分三种状态，与 keyStatus 同口径：
  // EXISTS=读到值写出 out；NOT_FOUND=键不存在 (out 不动)；
  // QUERY_ERROR=键存在但读值失败 (类型不匹配/底层错误，out 不动)。
  // 迁移标记读取必须用本函数，禁止用 getUChar 默认值猜测。
  KeyStatus getUCharStatus(const char* key, uint8_t& out);
  bool isKey(const char* key);

  uint8_t getUChar(const char* key, uint8_t defaultValue = 0);
  uint32_t getUInt(const char* key, uint32_t defaultValue = 0);
  float getFloat(const char* key, float defaultValue = 0);
  size_t getBytes(const char* key, void* buf, size_t maxLen);

  size_t putUChar(const char* key, uint8_t value);
  size_t putUInt(const char* key, uint32_t value);
  size_t putFloat(const char* key, float value);
  size_t putBytes(const char* key, const void* value, size_t len);

 private:
  void* handle_ = nullptr;  // nvs_handle_t
  bool readOnly_ = false;
};

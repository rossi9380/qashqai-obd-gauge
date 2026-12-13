// Copyright (c) 2026 抖音搜索啊赛 (Douyin search Asai) / rossi9380 - Qashqai OBD Gauge (see NOTICE / LICENSE)
// ============================================================
// LittleFS.h —— Arduino LittleFS 兼容垫片（二期合一固件）
// 底层走 IDF esp_littlefs（分区 label "littlefs"，挂载点 /littlefs）+ stdio。
// 只覆盖仪表 store.cpp / canbus.cpp 实际用到的 API：
//   begin / open / remove / rename / totalBytes / usedBytes，
//   File：bool/size/printf/print/println/close/openNextFile/name/
//   getLastWrite/seek/available/read/write。
// 路径映射："/triplog.txt" -> "/littlefs/triplog.txt"。
// ============================================================
#pragma once

#include <cstdint>
#include <cstddef>
#include <cstdio>
#include <ctime>
#include <string>

#include "Arduino.h"  // String（readStringUntil 返回值）

class File {
 public:
  File() = default;
  File(FILE* fp, const std::string& name, bool isDir);
  ~File();
  File(const File&) = delete;
  File& operator=(const File&) = delete;
  File(File&& other) noexcept;
  File& operator=(File&& other) noexcept;

  explicit operator bool() const { return fp_ != nullptr || dir_ != nullptr; }
  bool operator!() const { return fp_ == nullptr && dir_ == nullptr; }

  size_t size();
  size_t printf(const char* fmt, ...);
  size_t print(const char* s);
  size_t println(const char* s);
  void close();
  File openNextFile();
  const char* name() const { return name_.c_str(); }
  time_t getLastWrite();
  bool seek(size_t pos);
  int available();
  int read();
  size_t read(uint8_t* buf, size_t len);
  // 二期：readStringUntil()（Arduino File/Stream API；备忘文件按行读用）
  String readStringUntil(char terminator);
  size_t write(const uint8_t* buf, size_t len);
  size_t write(uint8_t b) { return write(&b, 1); }

 private:
  FILE* fp_ = nullptr;
  void* dir_ = nullptr;  // DIR*
  std::string name_;
  std::string dirPath_;
  bool isDir_ = false;
  friend class LittleFSClass;
};

class LittleFSClass {
 public:
  bool begin(bool formatOnFail = false);
  void end();
  File open(const char* path, const char* mode = "r");
  bool remove(const char* path);
  bool rename(const char* from, const char* to);
  size_t totalBytes();
  size_t usedBytes();
};

extern LittleFSClass LittleFS;

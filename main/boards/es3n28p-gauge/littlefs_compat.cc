// Copyright (c) 2026 抖音搜索啊赛 (Douyin search Asai) / rossi9380 - Qashqai OBD Gauge (see NOTICE / LICENSE)
// ============================================================
// LittleFS 兼容垫片实现（esp_littlefs + stdio）
// ============================================================
#include "LittleFS.h"

#include <cstdarg>
#include <cstring>
#include <ctime>
#include <dirent.h>
#include <sys/stat.h>
#include <unistd.h>
#include <esp_littlefs.h>
#include <esp_log.h>

static const char* TAG = "LittleFS";
static const char* kMountPoint = "/littlefs";
static const char* kPartitionLabel = "littlefs";
static bool s_mounted = false;

static std::string mapPath(const char* path) {
  if (!path || !path[0]) return kMountPoint;
  if (strcmp(path, "/") == 0) return kMountPoint;
  std::string p = path;
  if (p[0] != '/') p = "/" + p;
  return std::string(kMountPoint) + p;
}

static std::string baseName(const std::string& path) {
  size_t pos = path.find_last_of('/');
  if (pos == std::string::npos) return path;
  return path.substr(pos + 1);
}

// ---------------- File ----------------
File::File(FILE* fp, const std::string& name, bool isDir)
    : fp_(fp), name_(name), isDir_(isDir) {}

File::~File() { close(); }

File::File(File&& other) noexcept
    : fp_(other.fp_), dir_(other.dir_), name_(std::move(other.name_)),
      dirPath_(std::move(other.dirPath_)), isDir_(other.isDir_) {
  other.fp_ = nullptr;
  other.dir_ = nullptr;
}

File& File::operator=(File&& other) noexcept {
  if (this != &other) {
    close();
    fp_ = other.fp_;
    dir_ = other.dir_;
    name_ = std::move(other.name_);
    dirPath_ = std::move(other.dirPath_);
    isDir_ = other.isDir_;
    other.fp_ = nullptr;
    other.dir_ = nullptr;
  }
  return *this;
}

void File::close() {
  if (fp_) { fclose(fp_); fp_ = nullptr; }
  if (dir_) { closedir((DIR*)dir_); dir_ = nullptr; }
}

size_t File::size() {
  if (!fp_) return 0;
  long cur = ftell(fp_);
  fseek(fp_, 0, SEEK_END);
  long sz = ftell(fp_);
  fseek(fp_, cur, SEEK_SET);
  return sz > 0 ? (size_t)sz : 0;
}

size_t File::printf(const char* fmt, ...) {
  if (!fp_) return 0;
  va_list ap;
  va_start(ap, fmt);
  int n = vfprintf(fp_, fmt, ap);
  va_end(ap);
  return n > 0 ? (size_t)n : 0;
}

size_t File::print(const char* s) {
  if (!fp_ || !s) return 0;
  return fwrite(s, 1, strlen(s), fp_);
}

size_t File::println(const char* s) {
  size_t n = print(s);
  if (fp_) n += fwrite("\n", 1, 1, fp_);
  return n;
}

int File::available() {
  if (!fp_) return 0;
  long sz = (long)size();
  long pos = ftell(fp_);
  long rem = sz - pos;
  return rem > 0 ? (int)rem : 0;
}

int File::read() {
  if (!fp_) return -1;
  return fgetc(fp_);
}

size_t File::read(uint8_t* buf, size_t len) {
  if (!fp_ || !buf) return 0;
  return fread(buf, 1, len, fp_);
}

// 二期：读到 terminator（不含）或 EOF，返回 String
String File::readStringUntil(char terminator) {
  std::string out;
  if (!fp_) return String(out);
  int c;
  while ((c = fgetc(fp_)) != EOF) {
    if (c == (unsigned char)terminator) break;
    out += (char)c;
    if (out.size() >= 512) break;  // 单行上限，防超长行撑爆内存
  }
  return String(out);
}

size_t File::write(const uint8_t* buf, size_t len) {
  if (!fp_ || !buf) return 0;
  return fwrite(buf, 1, len, fp_);
}

bool File::seek(size_t pos) {
  if (!fp_) return false;
  return fseek(fp_, (long)pos, SEEK_SET) == 0;
}

time_t File::getLastWrite() {
  if (name_.empty()) return 0;
  std::string full = dirPath_.empty() ? mapPath(name_.c_str())
                                      : dirPath_ + "/" + name_;
  struct stat st {};
  if (stat(full.c_str(), &st) != 0) return 0;
  return st.st_mtime;
}

File File::openNextFile() {
  if (!dir_) return File();
  struct dirent* ent = nullptr;
  while ((ent = readdir((DIR*)dir_)) != nullptr) {
    if (strcmp(ent->d_name, ".") == 0 || strcmp(ent->d_name, "..") == 0) continue;
    std::string full = dirPath_ + "/" + ent->d_name;
    struct stat st {};
    if (stat(full.c_str(), &st) != 0) continue;
    if (S_ISDIR(st.st_mode)) {
      DIR* sub = opendir(full.c_str());
      File f(nullptr, ent->d_name, true);
      f.dir_ = sub;
      f.dirPath_ = full;
      return f;
    }
    FILE* fp = fopen(full.c_str(), "rb");
    if (!fp) continue;
    File f(fp, ent->d_name, false);
    f.dirPath_ = dirPath_;
    return f;
  }
  return File();
}

// ---------------- LittleFSClass ----------------
bool LittleFSClass::begin(bool formatOnFail) {
  if (s_mounted) return true;
  esp_vfs_littlefs_conf_t conf = {};
  conf.base_path = kMountPoint;
  conf.partition_label = kPartitionLabel;
  conf.format_if_mount_failed = formatOnFail;
  conf.dont_mount = false;
  esp_err_t err = esp_vfs_littlefs_register(&conf);
  if (err != ESP_OK) {
    ESP_LOGE(TAG, "mount failed: %s", esp_err_to_name(err));
    return false;
  }
  s_mounted = true;
  ESP_LOGI(TAG, "mounted %s (partition %s)", kMountPoint, kPartitionLabel);
  return true;
}

void LittleFSClass::end() {
  if (!s_mounted) return;
  esp_vfs_littlefs_unregister(kPartitionLabel);
  s_mounted = false;
}

File LittleFSClass::open(const char* path, const char* mode) {
  if (!s_mounted) begin(true);
  if (!path) return File();
  if (strcmp(path, "/") == 0) {
    DIR* d = opendir(kMountPoint);
    if (!d) return File();
    File f(nullptr, "", true);
    f.dir_ = d;
    f.dirPath_ = kMountPoint;
    return f;
  }
  std::string full = mapPath(path);
  const char* m = mode ? mode : "r";
  std::string cmode;
  if (strcmp(m, "r") == 0) cmode = "rb";
  else if (strcmp(m, "w") == 0) cmode = "wb";
  else if (strcmp(m, "a") == 0) cmode = "ab";
  else if (strcmp(m, "r+") == 0) cmode = "rb+";
  else if (strcmp(m, "w+") == 0) cmode = "wb+";
  else if (strcmp(m, "a+") == 0) cmode = "ab+";
  else cmode = m;
  FILE* fp = fopen(full.c_str(), cmode.c_str());
  if (!fp) return File();
  return File(fp, baseName(full), false);
}

bool LittleFSClass::remove(const char* path) {
  if (!path) return false;
  return ::remove(mapPath(path).c_str()) == 0;
}

bool LittleFSClass::rename(const char* from, const char* to) {
  if (!from || !to) return false;
  return ::rename(mapPath(from).c_str(), mapPath(to).c_str()) == 0;
}

size_t LittleFSClass::totalBytes() {
  size_t total = 0, used = 0;
  if (esp_littlefs_info(kPartitionLabel, &total, &used) != ESP_OK) return 0;
  return total;
}

size_t LittleFSClass::usedBytes() {
  size_t total = 0, used = 0;
  if (esp_littlefs_info(kPartitionLabel, &total, &used) != ESP_OK) return 0;
  return used;
}

LittleFSClass LittleFS;

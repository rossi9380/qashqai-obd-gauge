// fix17 小修打包主机测试 (2026-12-11)
// 镜像逻辑: OTA 门禁新鲜度 / 播报队列 / GPSRAW 限时 / 消息清除时序 /
// 壁纸尺寸上限; 真实源码检查防镜像漂移。
// 用法: g++ -std=c++17 test_fix17.cc -o test_fix17 && ./test_fix17 [gauge目录] [board目录] [xiaozhi目录]
#include <cstdio>
#include <cstdint>
#include <cstring>
#include <deque>
#include <fstream>
#include <sstream>
#include <string>

static int g_pass = 0, g_fail = 0;
#define CHECK(cond, msg) do { \
  if (cond) { g_pass++; } \
  else { g_fail++; printf("FAIL: %s (line %d)\n", msg, __LINE__); } \
} while (0)

static std::string readFile(const std::string& p) {
  std::ifstream f(p); std::ostringstream ss; ss << f.rdbuf(); return ss.str();
}
static bool contains(const std::string& h, const std::string& n) {
  return h.find(n) != std::string::npos;
}

// ---- 镜像 OTA 门禁 (gauge_bridge.cc CanUpgradeFirmware) ----
struct Snap {
  bool linked = false, engineOn = false, everLinked = false, hasGps = false;
  float rpm = 0, speedKmh = 0, gpsSpeedKmh = 0;
  uint32_t rpmAgeMs = 0xFFFFFFFFu, speedAgeMs = 0xFFFFFFFFu, gpsAgeMs = 0xFFFFFFFFu;
};
static bool canUpgrade(const Snap& s) {
  if (s.linked) {
    return !s.engineOn && s.rpm <= 50 && s.speedKmh == 0 &&
           s.rpmAgeMs <= 5000 && s.speedAgeMs <= 5000;
  }
  if (!s.hasGps || s.gpsAgeMs > 5000 || s.gpsSpeedKmh >= 1.0f) return false;
  if (s.everLinked && s.rpmAgeMs <= 15000) return false;
  return true;
}

// ---- 镜像播报队列 (上限 4 丢最旧, Idle 才派发, 派发间隔 3 秒) ----
struct SpeakQ {
  std::deque<std::string> q;
  uint32_t dispatchMs = 0;
  void speak(const char* t) {
    if (q.size() >= 4) q.pop_front();
    q.emplace_back(t);
  }
  // 返回派发的文本, 空=本轮不派发
  std::string process(bool idle, uint32_t now) {
    if (q.empty()) return "";
    if (dispatchMs != 0 && now - dispatchMs < 3000) return "";
    if (!idle) return "";
    std::string m = q.front(); q.pop_front(); dispatchMs = now;
    return m;
  }
};

// ---- 镜像 GPSRAW 限时 (默认关, 上限 120 秒) ----
struct GpsRaw {
  uint32_t until = 0;
  void start(uint32_t secs, uint32_t now) {
    if (secs == 0) { until = 0; return; }
    if (secs > 120) secs = 120;
    until = now + secs * 1000;
  }
  bool active(uint32_t now) const {
    return until != 0 && (int32_t)(now - until) < 0;
  }
};

// ---- 镜像消息清除时序 (Idle 无 msg 只清 >=2 秒旧消息) ----
static bool idleClears(uint32_t msgMs, uint32_t now) {
  return (int32_t)(now - msgMs) >= 2000;
}

// ---- 镜像壁纸尺寸上限 ----
static bool jpegSizeOk(int w, int h, int outLen) {
  if (w <= 0 || h <= 0 || w > 4096 || h > 4096) return false;
  if ((size_t)w * (size_t)h > 2000000u) return false;
  if (outLen <= 0 || outLen > 4 * 1024 * 1024 + 4096) return false;
  return true;
}

int main(int argc, char** argv) {
  std::string gauge = argc > 1 ? argv[1] : "../main/boards/es3n28p-gauge/gauge";
  std::string board = argc > 2 ? argv[2] : "../main/boards/es3n28p-gauge";
  std::string xz = argc > 3 ? argv[3] : "../xiaozhi";

  // OTA 门禁
  { Snap s; s.linked = true; s.rpmAgeMs = 100; s.speedAgeMs = 100;
    CHECK(canUpgrade(s), "ota: linked fresh stopped passes"); }
  { Snap s; s.linked = true; s.engineOn = true; s.rpm = 800;
    s.rpmAgeMs = 100; s.speedAgeMs = 100;
    CHECK(!canUpgrade(s), "ota: engine running rejected"); }
  { Snap s; s.linked = true; s.rpmAgeMs = 6000; s.speedAgeMs = 100;
    CHECK(!canUpgrade(s), "ota: stale rpm rejected"); }
  { Snap s; s.linked = true; s.speedKmh = 3; s.rpmAgeMs = 100; s.speedAgeMs = 100;
    CHECK(!canUpgrade(s), "ota: moving rejected"); }
  { Snap s; s.hasGps = true; s.gpsAgeMs = 1000; s.gpsSpeedKmh = 0;
    CHECK(canUpgrade(s), "ota: never linked + gps stopped passes"); }
  { Snap s; s.hasGps = true; s.gpsAgeMs = 1000; s.everLinked = true; s.rpmAgeMs = 8000;
    CHECK(!canUpgrade(s), "ota: just unlinked within confirm window rejected"); }
  { Snap s; s.hasGps = true; s.gpsAgeMs = 1000; s.everLinked = true; s.rpmAgeMs = 20000;
    CHECK(canUpgrade(s), "ota: unlinked long + gps stopped passes"); }
  { Snap s; s.hasGps = true; s.gpsAgeMs = 9000;
    CHECK(!canUpgrade(s), "ota: stale gps rejected"); }
  { Snap s; CHECK(!canUpgrade(s), "ota: no ecu no gps rejected"); }

  // 播报队列
  { SpeakQ q; q.speak("a"); q.speak("b");
    CHECK(q.process(false, 1000).empty(), "speak: non-idle queued not lost");
    CHECK(q.process(true, 1000) == "a", "speak: idle dispatch first");
    CHECK(q.process(true, 2000).empty(), "speak: 3s gap prevents double dispatch");
    CHECK(q.process(true, 4001) == "b", "speak: second after gap"); }
  { SpeakQ q; for (int i = 0; i < 6; i++) q.speak(std::to_string(i).c_str());
    CHECK(q.q.size() == 4 && q.q.front() == "2", "speak: cap 4 drop oldest"); }

  // GPSRAW
  { GpsRaw g; CHECK(!g.active(0), "gpsraw: default off");
    g.start(30, 1000); CHECK(g.active(2000) && !g.active(31001), "gpsraw: 30s window");
    g.start(999, 0); CHECK(g.active(119000) && !g.active(120001), "gpsraw: cap 120s");
    g.start(0, 5000); CHECK(!g.active(5000), "gpsraw: 0 closes"); }

  // 消息清除时序
  CHECK(!idleClears(10000, 10500), "msg: fresh message survives idle clear");
  CHECK(idleClears(10000, 12000), "msg: old message cleared on idle");

  // 壁纸上限
  CHECK(jpegSizeOk(320, 240, 153600), "wallpaper: normal ok");
  CHECK(!jpegSizeOk(100000, 20, 4000000), "wallpaper: extreme aspect rejected");
  CHECK(!jpegSizeOk(2000, 2000, 8000000), "wallpaper: too many pixels rejected");
  CHECK(!jpegSizeOk(320, 240, 9000000), "wallpaper: outbuf cap rejected");

  // 真实源码检查
  std::string sensors = readFile(gauge + "/sensors.cpp");
  std::string mainCpp = readFile(gauge + "/main.cpp");
  std::string bridge = readFile(board + "/gauge_bridge.cc");
  std::string ota = readFile(gauge + "/ota_gauge.cpp");
  std::string wp = readFile(board + "/gauge_wallpaper.cc");
  std::string app = readFile(xz + "/main/application.cc");
  CHECK(contains(sensors, "gpsRawForward") && contains(sensors, "[GPSRAW] "),
        "src: GPSRAW forward in sensors");
  CHECK(contains(mainCpp, "\"GPSRAW\"") && contains(mainCpp, "[CMD] GPSRAW"),
        "src: GPSRAW command + HELP line");
  CHECK(contains(mainCpp, "PAGE n        换页 (0-11"),
        "src: HELP page range 0-11 (12 pages)");
  CHECK(contains(bridge, "speakQueue_") && contains(bridge, "ProcessSpeakQueue"),
        "src: speak queue in bridge");
  CHECK(contains(bridge, "rpmAgeMs <= 5000") && contains(bridge, "rpmAgeMs <= 15000"),
        "src: ota gate freshness in bridge");
  CHECK(contains(ota, "rpmAgeMs > 5000"), "src: ota reason freshness mirror");
  CHECK(contains(app, "CONFIG_BOARD_TYPE_ES3N28P_GAUGE") &&
        contains(app, "ota_->MarkCurrentVersionValid();"),
        "src: early mark valid guarded to gauge board");
  CHECK(contains(wp, "info.width > 4096") && contains(wp, "old wallpaper kept"),
        "src: wallpaper caps + keep old on failure");
  CHECK(contains(bridge, "chatMessageMs_") && contains(bridge, ">= 2000"),
        "src: message clear timing guard");

  printf("fix17: %d passed, %d failed\n", g_pass, g_fail);
  return g_fail ? 1 : 0;
}

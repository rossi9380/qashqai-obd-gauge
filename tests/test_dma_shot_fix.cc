// ============================================================
// D-01/D-02/D-05 修复主机测试（DMA 同步 + 脏区快照 + SHOT 分块 + CRC 诊断）
// 测：D-02 脏区快照清理镜像（成功且无新脏区才清、失败保留、strip 中途失败
// 只保留未成功区）、CRC32 已知向量与区域 CRC 行累加正确性，以及各修复在
// 真实源码中的落点断言（防漂移，与 test_claude_fixes.cc 同款做法：
// 镜像逻辑 + 源码文本）。
// D-05 第一档镜像已删除（见“镜像 1”注）：v2 覆盖在 test_shot_v2_sound.cc。
// 说明：gauge 源码是 IDF 耦合的，不能直接在主机编；逻辑部分按固件同款
// 实现镜像，源码部分直接读真实文件断言。
// 用法：g++ -std=c++17 test_dma_shot_fix.cc -o test_dma_shot_fix
//      ./test_dma_shot_fix [gauge 源码目录，默认../main/boards/es3n28p-gauge/gauge]
//      （第 2 个可选参数：板目录，默认../main/boards/es3n28p-gauge）
// ============================================================
#include <cstdio>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

static int g_pass = 0, g_fail = 0;
#define CHECK(cond, msg) do { \
if (cond) { g_pass++;} \
else { g_fail++; printf("FAIL: %s (line %d)\n", msg, __LINE__);} \
} while (0)

static std::string readFile(const std::string& path) {
  std::ifstream f(path);
  if (!f) return std::string();
  std::ostringstream ss;
  ss << f.rdbuf();
  return ss.str();
}
static bool contains(const std::string& hay, const std::string& needle) {
  return hay.find(needle) != std::string::npos;
}

// ================= 镜像 0：CRC32（与固件 shotCrc32 / fbCrc32Update 同款） =================
static uint32_t crc32Update(uint32_t crc, const uint8_t* p, size_t len) {
  static uint32_t table[256];
  static bool init = false;
  if (!init) {
    for (uint32_t i = 0; i < 256; i++) {
      uint32_t c = i;
      for (int k = 0; k < 8; k++) c = (c & 1) ? (0xEDB88320u ^ (c >> 1)) : (c >> 1);
      table[i] = c;
    }
    init = true;
  }
  for (size_t i = 0; i < len; i++) crc = table[(crc ^ p[i]) & 0xFF] ^ (crc >> 8);
  return crc;
}
static uint32_t crc32Of(const uint8_t* p, size_t len) {
  return crc32Update(0xFFFFFFFFu, p, len) ^ 0xFFFFFFFFu;
}

// 区域 CRC 行累加镜像：与固件 fbRegionCrc32 同款（逐行累加）。
static uint32_t regionCrcMirror(const uint8_t* fb, int W, int x, int y, int w, int h) {
  if (x < 0) { w += x; x = 0; }
  if (y < 0) { h += y; y = 0; }
  if (x + w > W) w = W - x;
  if (y + h > 240) h = 240 - y;
  if (w <= 0 || h <= 0) return 0;
  uint32_t crc = 0xFFFFFFFFu;
  for (int yy = 0; yy < h; yy++) {
    crc = crc32Update(crc, fb + (size_t)(y + yy) * W * 2 + (size_t)x * 2, (size_t)w * 2);
  }
  return crc ^ 0xFFFFFFFFu;
}

// ================= 镜像 1：D-05 SHOT v2（已移出） =================
// 第一档镜像（FakeSerial/shotMirror，1024 字节块 + availableForWrite）已删除：
// 该算法按 GPT 建议由 SHOT v2（独立 usbTxTask + 主机 ACK）替代，镜像见
// tests/test_shot_v2_sound.cc（BEGIN/CHUNK/ACK/重试/计数器/快照内存）。
// 本文件保留镜像 0（CRC32/区域 CRC）与镜像 2（D-02 脏区快照）。

// ================= 镜像 2：D-02 脏区快照（与固件 flush() 同款语义） =================
struct DirtyMirror {
  int dx0 = 0, dy0 = 0, dx1 = 0, dy1 = 0;
  bool dirty = false;
  // mark：脏区并入当前盒（并集），置 dirty。
  void mark(int x0, int y0, int x1, int y1) {
    if (!dirty) { dx0 = x0; dy0 = y0; dx1 = x1; dy1 = y1; dirty = true; return; }
    if (x0 < dx0) dx0 = x0;
    if (y0 < dy0) dy0 = y0;
    if (x1 > dx1) dx1 = x1;
    if (y1 > dy1) dy1 = y1;
  }
  // 全宽提交：快照 (x0,y0,x1,y1) 与当前盒一致且绘制成功才清 dirty；
  // 失败或盒已扩大（推送期间有新脏区）则保留。
  bool commitFullWidth(int x0, int y0, int x1, int y1, bool drawOk) {
    if (!drawOk) return false;
    if (dx0 != x0 || dy0 != y0 || dx1 != x1 || dy1 != y1) return false;  // 有新脏区，保留
    dirty = false;
    return true;
  }
  // strip 失败：保留未成功区。无新脏区时 dy0 收紧到 yFail；有新脏区时保留扩大后的当前区。
  void retainFrom(int yFail, int sx0, int sy0, int sx1, int sy1) {
    if (dx0 == sx0 && dy0 == sy0 && dx1 == sx1 && dy1 == sy1) {
      dy0 = yFail;
    }
    dirty = true;
  }
};

int main(int argc, char** argv) {
  std::string gaugeDir = argc > 1 ? argv[1] : "../main/boards/es3n28p-gauge/gauge";
  std::string boardDir = argc > 2 ? argv[2] : "../main/boards/es3n28p-gauge";
  std::string shim = readFile(boardDir + "/tft_shim.cc");
  std::string mainCpp = readFile(gaugeDir + "/main.cpp");
  CHECK(!shim.empty(), "read tft_shim.cc");
  CHECK(!mainCpp.empty(), "read main.cpp");

  // ---------- CRC32 已知向量 ----------
  {
    const char* s = "123456789";
    CHECK(crc32Of((const uint8_t*)s, 9) == 0xCBF43926u, "CRC32('123456789')==0xCBF43926");
    CHECK(crc32Of((const uint8_t*)"", 0) == 0x00000000u, "CRC32('')==0");
  }
  // ---------- 区域 CRC 行累加：全宽区域 == 连续缓冲 CRC ----------
  {
    static uint8_t fb[320 * 240 * 2];
    for (size_t i = 0; i < sizeof(fb); i++) fb[i] = (uint8_t)(i * 7 + 3);
    uint32_t whole = crc32Of(fb, sizeof(fb));
    uint32_t byRows = regionCrcMirror(fb, 320, 0, 0, 320, 240);
    CHECK(whole == byRows, "region CRC full-width == contiguous CRC");
    uint32_t q1 = regionCrcMirror(fb, 320, 0, 0, 160, 120);
    uint32_t q1b = regionCrcMirror(fb, 320, 0, 0, 160, 120);
    CHECK(q1 == q1b && q1 != 0, "region CRC deterministic, quadrant non-zero");
    CHECK(regionCrcMirror(fb, 320, 0, 0, 320, 240) != regionCrcMirror(fb, 320, 0, 0, 160, 120),
          "full CRC != quadrant CRC");
    CHECK(regionCrcMirror(fb, 320, -10, -5, 50, 50) == regionCrcMirror(fb, 320, 0, 0, 40, 45),
          "region CRC clips out-of-range origin");
    CHECK(regionCrcMirror(fb, 320, 0, 0, 0, 10) == 0, "region CRC zero width == 0");
  }

  // ---------- D-05 SHOT v2（替代第一档） ----------
  // 第一档（1024 字节块 + availableForWrite）已按 GPT 建议删除，见 test_shot_v2_sound.cc；
  // 本文件只保留 D-01/D-02/CRC/诊断的断言。v2 块大小语义在此只验算术：
  const size_t kLen = 153600;
  CHECK(kLen % 512 == 0, "SHOT v2 len 153600 is multiple of 512");
  CHECK(kLen / 512 == 300, "SHOT v2 len == 300 chunks of 512");
  CHECK(kLen / 512 != 150, "SHOT v2 chunk count is 300, not v1 150");


  // ---------- D-02 脏区快照镜像 ----------
  {
    DirtyMirror d;
    d.mark(0, 0, 319, 239);  // 全屏脏
    CHECK(d.commitFullWidth(0, 0, 319, 239, true), "D-02 full-width success, no new marks: dirty cleared");
    CHECK(!d.dirty, "D-02 dirty==false after clean commit");
  }
  {
    DirtyMirror d;
    d.mark(0, 0, 319, 239);
    CHECK(!d.commitFullWidth(0, 0, 319, 239, false), "D-02 full-width failure: not cleared");
    CHECK(d.dirty, "D-02 dirty stays true after failure");
  }
  {
    DirtyMirror d;
    d.mark(0, 0, 319, 239);
    d.mark(0, 240 - 1, 319, 239);  // 推送期间新脏区（盒子扩大到同一盒，改用另一维模拟）
    // 更直接的新脏区：快照 (0,0,319,100)，推送期间新 mark 扩到 (0,0,319,120)
    DirtyMirror e;
    e.mark(0, 0, 319, 100);
    e.mark(0, 0, 319, 120);  // 新脏区扩大
    CHECK(!e.commitFullWidth(0, 0, 319, 100, true), "D-02 success but box expanded: dirty NOT cleared");
    CHECK(e.dirty && e.dy1 == 120, "D-02 expanded box retained (dy1==120)");
    (void)d;
  }
  {
    // strip 中途失败：第 3 条（y=80）失败，前两条（0..79）已成功，无新脏区
    DirtyMirror d;
    d.mark(10, 0, 100, 239);
    d.retainFrom(80, 10, 0, 100, 239);
    CHECK(d.dirty && d.dy0 == 80 && d.dy1 == 239 && d.dx0 == 10 && d.dx1 == 100,
          "D-02 strip fail at y=80: retained only (10,80,100,239)");
  }
  {
    // strip 失败且有新脏区：快照 (10,0,100,239)，新 mark 扩到 (5,0,100,239)，失败在 y=80
    DirtyMirror d;
    d.mark(10, 0, 100, 239);
    d.mark(5, 0, 100, 239);  // 新脏区
    d.retainFrom(80, 10, 0, 100, 239);
    CHECK(d.dirty && d.dx0 == 5 && d.dy0 == 0 && d.dx1 == 100 && d.dy1 == 239,
          "D-02 strip fail + new marks: expanded box retained, not shrunk");
  }
  {
    // 首条 strip 即失败：yFail==y0，保留整区
    DirtyMirror d;
    d.mark(10, 0, 100, 239);
    d.retainFrom(0, 10, 0, 100, 239);
    CHECK(d.dirty && d.dy0 == 0 && d.dy1 == 239, "D-02 first strip fail: whole region retained");
  }

  // ---------- 源码落点断言（D-01/D-02/D-05/FBCRC/FULLFLUSH） ----------
  CHECK(contains(shim, "on_color_trans_done"), "src D-01: tft_shim registers on_color_trans_done");
  CHECK(contains(shim, "xSemaphoreCreateBinary"), "src D-01: binary semaphore created");
  CHECK(contains(shim, "xSemaphoreGiveFromISR"), "src D-01: ISR-safe give from callback");
  CHECK(contains(shim, "s_lcdDmaInFlight"), "src D-01: in-flight flag exists");
  // 同步屏障版（2026-12-08，GPT P0 第一步）：信号量等待已废弃，改走 NOP 屏障。
  CHECK(!contains(shim, "waitPrevDmaDone()"), "src D-01 sync: no semaphore waitPrevDmaDone call");
  CHECK(!contains(shim, "waitCurDmaDone()"), "src D-01 sync: no semaphore waitCurDmaDone call");
  CHECK(contains(shim, "lcdSyncBarrier"), "src D-01 sync: NOP barrier helper exists");
  CHECK(contains(shim, "esp_lcd_panel_io_tx_param(io, 0x00, nullptr, 0)"),
        "src D-01 sync: barrier sends ILI9341 NOP (0x00)");
  CHECK(contains(shim, "s_lcdSubmitCount"), "src D-01 sync: submit counter exists");
  CHECK(contains(shim, "s_lcdCallbackCount"), "src D-01 sync: callback counter exists");
  CHECK(contains(shim, "lcd sync: submit="), "src D-01 sync: 1s stats log exists");
  // R-02（2026-12-08）：PSRAM 帧缓冲直接 DMA，不再每笔 bounce 分配内部缓冲
  CHECK(contains(shim, "io_config.flags.psram_dma_direct = 1;"),
        "src R-02: psram_dma_direct enabled (no bounce buffer for PSRAM fb)");
  CHECK(contains(shim, "esp_lcd_panel_io_register_event_callbacks"),
        "src D-01: register_event_callbacks called");
  CHECK(contains(shim, "s_lcdDmaCbRegistered"), "src D-01: duplicate-registration guard");
  CHECK(contains(shim, "buffer ownership retained"), "src D-01: timeout retains buffer ownership");
  CHECK(contains(shim, "dx0_ == x0 && dy0_ == y0"), "src D-02: snapshot comparison before clearing dirty");
  CHECK(contains(shim, "draw_bitmap failed"), "src D-02: draw_bitmap return checked + logged");
  // D-05 v3 落点（GPT P1：逐块 ACK 已取消，改单向流 + 最终 ACK/NAK；第一档已删除：doShot 内不得再有 availableForWrite 调用）。
  CHECK(contains(mainCpp, "SHOT_CHUNK_SIZE 512"), "src D-05 v3: chunk is 512");
  CHECK(contains(mainCpp, "SHOT_CHUNK_COUNT"), "src D-05 v3: 300 chunks defined");
  CHECK(contains(mainCpp, "static void usbTxTask(void* arg)"), "src D-05 v3: independent usbTxTask exists (King 58 SHOT sender task)");
  CHECK(contains(mainCpp, "shotTxRun"), "src D-05 v3: shotTxRun exists");
  CHECK(contains(mainCpp, "SHOT_VERSION 3"), "src D-05 v3: protocol version 3");
  CHECK(contains(mainCpp, "SHOT_FINAL_WAIT_MS 10000"), "src D-05 v3: final response wait 10s");
  CHECK(contains(mainCpp, "SHOT_MAX_NAK_ROUNDS 3"), "src D-05 v3: max 3 NAK rounds");
  CHECK(contains(mainCpp, "SHOT_OVERALL_TIMEOUT_MS 60000"), "src D-05 v3: overall 60s timeout");
  CHECK(!contains(mainCpp, "SHOT_ACK_TIMEOUT_MS"), "src D-05 v3: no per-chunk ACK timeout");
  CHECK(!contains(mainCpp, "SHOT_MAX_RETRIES"), "src D-05 v3: no per-chunk retry constant");
  CHECK(contains(mainCpp, "tx_requested"), "src D-05 v2: tx_requested counter");
  CHECK(contains(mainCpp, "tx_accepted"), "src D-05 v2: tx_accepted counter (separate)");
  CHECK(contains(mainCpp, "tx_ack_bytes"), "src D-05 v2: tx_ack_bytes counter");
  CHECK(contains(mainCpp, "rx_crc_errors"), "src D-05 v2: rx_crc_errors counter");
  CHECK(contains(mainCpp, "rx_sequence_errors"), "src D-05 v2: rx_sequence_errors counter");
  CHECK(!contains(mainCpp, "Serial.availableForWrite();"), "src D-05 v2: no availableForWrite() call in doShot");
  CHECK(contains(mainCpp, "g_shotTxActive = true"), "src D-05 v2: gaugeTask sets active flag before notify");
  CHECK(contains(mainCpp, "xTaskNotifyGive(s_usbTxTaskHandle)"), "src D-05 v2: gaugeTask notifies usbTxTask");
  CHECK(contains(mainCpp, "SHOT_LEN + 8192"), "src D-05 v2: internal-RAM snapshot needs 8K margin");
  CHECK(contains(mainCpp, "fbRegionCrc32"), "src diag: fbRegionCrc32 exists");
  CHECK(contains(mainCpp, "doFullFlush"), "src diag: doFullFlush exists");
  CHECK(contains(mainCpp, "FULLFLUSH"), "src diag: FULLFLUSH command registered");
  CHECK(contains(mainCpp, "FBCRC"), "src diag: FBCRC command registered");
  // D-03/D-04 本轮不动：确认未改 pushColors 逐像素标记与 0xB6 数值
  CHECK(contains(shim, "markDirty(awX_, awY_, 1, 1)"), "scope: D-03 untouched (per-pixel markDirty kept)");
  CHECK(contains(shim, "{0xB6, (uint8_t[]){0x0A, 0x82}, 2, 0}"), "scope: D-04 untouched (0xB6 value kept)");

  printf("test_dma_shot_fix: %d pass, %d fail\n", g_pass, g_fail);
  return g_fail ? 1 : 0;
}

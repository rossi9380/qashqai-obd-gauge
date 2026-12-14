// ============================================================
// SHOT v3 + 声音功能主机测试（SHOT v3 单向流 + 最终 ACK/NAK，GPT P1 改造；
// 2026-12-08 切页音效/转速报警）
// 测：SHOT v3 协议镜像（BEGIN 23 字节 / Chunk 524 字节 / 最终 ACK 6 字节 / NAK 5+2×count 字节、
//   小端编解码、块 CRC32/整帧 CRC32、NAK 重发最多 3 轮、最终响应 10 秒空闲超时、
//   整体 60 秒超时、PC 端重复块去重与协议错误 + 缺块清单、快照内存选择、
//   计数器 requested/accepted 分离），
// 以及声音状态机镜像（暖车 3 声组 / 转速 4 声组 / 迟滞 4000/3900 /
//   优先级 转速>暖车 / 单状态机互斥 / 自检与熄火抑制 / 60 秒窗口 / 切页单声），
// 以及各功能在真实源码中的落点断言（防漂移，与 test_claude_fixes.cc 同款做法）。
// 说明：gauge 源码是 IDF 耦合的，不能直接在主机编；逻辑部分按固件同款
// 实现镜像，源码部分直接读真实文件断言。
// 用法：g++ -std=c++17 test_shot_v2_sound.cc -o test_shot_v2_sound
//      ./test_shot_v2_sound [gauge 源码目录，默认../main/boards/es3n28p-gauge/gauge]
//      （第 2 个可选参数：板目录，默认../main/boards/es3n28p-gauge）
// ============================================================
#include <cstdio>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <map>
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
static size_t countSub(const std::string& hay, const std::string& needle) {
  size_t n = 0, pos = 0;
  while ((pos = hay.find(needle, pos)) != std::string::npos) { n++; pos += needle.size(); }
  return n;
}

// ================= 镜像 0：CRC32（与固件 shotCrc32 同款） =================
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

// ================= 镜像 A：SHOT v3 协议编解码（与固件同款布局，小端） =================
static void putU16(uint8_t* p, uint16_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static void putU32(uint8_t* p, uint32_t v) {
  p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);
}
static uint16_t getU16(const uint8_t* p) { return (uint16_t)p[0] | ((uint16_t)p[1] << 8); }
static uint32_t getU32(const uint8_t* p) {
  return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

// BEGIN：23 字节：magic[4]="SHOT" + version u16 + w u16 + h u16 + format u8
//   + total_length u32 + frame_crc32 u32 + chunk_size u16 + chunk_count u16。
static void buildBegin(uint8_t* b, uint32_t frameCrc) {
  memcpy(b, "SHOT", 4);
  putU16(b + 4, 3); putU16(b + 6, 320); putU16(b + 8, 240);
  b[10] = 0;  // format: 0 = RGB565
  putU32(b + 11, 153600); putU32(b + 15, frameCrc);
  putU16(b + 19, 512); putU16(b + 21, 300);
}
// Chunk：524 字节：seq u16 + offset u32 + len u16 + data[512] + chunk_crc32 u32。
// （v3 帧格式与 v2 相同，改的是流控：单向流，不等逐块 ACK。）
static void buildChunk(uint8_t* f, uint16_t seq, const uint8_t* data) {
  putU16(f, seq);
  putU32(f + 2, (uint32_t)seq * 512);
  putU16(f + 6, 512);
  memcpy(f + 8, data, 512);
  putU32(f + 8 + 512, crc32Of(data, 512));
}
// 最终 ACK：6 字节：'A' 'K' + seq u16 (=0xFFFF) + status u8 + crc8(= seq_lo ^ seq_hi ^ status)。
static void buildFinalAck(uint8_t* a, uint8_t status) {
  a[0] = 'A'; a[1] = 'K';
  putU16(a + 2, 0xFFFF);
  a[4] = status;
  a[5] = (uint8_t)(a[2] ^ a[3] ^ status);
}
// 校验一帧最终 ACK：返回 0=正确，1=magic/CRC 错，2=序号不是 0xFFFF，3=主机协议错误（status!=0）。
static int finalAckCheck(const uint8_t* a, uint8_t* statusOut) {
  if (a[0] != 'A' || a[1] != 'K') return 1;
  uint8_t ck = (uint8_t)(a[2] ^ a[3] ^ a[4]);
  if (ck != a[5]) return 1;
  if (getU16(a + 2) != 0xFFFF) return 2;
  if (statusOut) *statusOut = a[4];
  if (a[4] != 0) return 3;
  return 0;
}
// NAK：5 + 2×count 字节：'N' 'K' + count u16 + seq[count] u16 + crc8。
// crc8 = count_lo ^ count_hi ^ 各 seq 字节异或。
static size_t buildNak(uint8_t* n, const uint16_t* seqs, uint16_t count) {
  n[0] = 'N'; n[1] = 'K';
  putU16(n + 2, count);
  uint8_t ck = (uint8_t)(n[2] ^ n[3]);
  for (uint16_t i = 0; i < count; i++) {
    putU16(n + 4 + (size_t)i * 2, seqs[i]);
    ck = (uint8_t)(ck ^ n[4 + (size_t)i * 2] ^ n[5 + (size_t)i * 2]);
  }
  n[4 + (size_t)count * 2] = ck;
  return (size_t)5 + (size_t)count * 2;
}
// 校验一帧 NAK：返回 0=正确（outSeqs/outCount 填清单），1=magic/CRC/长度错，
// 2=count 越界（0 或 >300）或某 seq >= 300。
static int nakCheck(const uint8_t* n, size_t len, uint16_t* outSeqs, uint16_t* outCount) {
  if (len < 5 || n[0] != 'N' || n[1] != 'K') return 1;
  uint16_t count = getU16(n + 2);
  if (count == 0 || count > 300) return 2;
  if (len != (size_t)5 + (size_t)count * 2) return 1;
  uint8_t ck = (uint8_t)(n[2] ^ n[3]);
  for (uint16_t i = 0; i < count; i++) {
    uint16_t seq = getU16(n + 4 + (size_t)i * 2);
    if (seq >= 300) return 2;
    ck = (uint8_t)(ck ^ n[4 + (size_t)i * 2] ^ n[5 + (size_t)i * 2]);
  }
  if (ck != n[4 + (size_t)count * 2]) return 1;
  for (uint16_t i = 0; i < count; i++) outSeqs[i] = getU16(n + 4 + (size_t)i * 2);
  *outCount = count;
  return 0;
}

// ================= 镜像 B：v3 发送循环（单向流 + 最终响应，与固件 shotTxRun 同款） =================
// 最终响应通道：mode 0=立即最终 ACK；1=首轮 NAK{5,150}、次轮 ACK；2=永不响应；
// 3=每轮都 NAK{7}；4=每轮 NAK 且主机处理慢（每轮 +25000ms，撞整体 60 秒）。
struct FinalChannel {
  int mode = 0;
  int round = 0;
  uint32_t clockMs = 0;  // 虚拟时钟
  uint32_t startMs = 0;  // 传输开始时刻（整体超时基准）
  // 等最终响应：返回 0=最终 ACK；1=NAK（outSeqs/outCount 填清单）；2=整体超时；3=10 秒空闲超时。
  // waitMsOut：END 发出到首个响应项的毫秒。
  int waitFinal(uint16_t* outSeqs, size_t maxSeqs, size_t* outCount, uint32_t* waitMsOut) {
    (void)maxSeqs;
    uint32_t deadline = startMs + 60000;
    uint32_t waitStart = clockMs;
    if (mode == 2) {  // 永不响应：10 秒空闲超时（若整体截止更近则整体超时）
      if ((int32_t)(deadline - clockMs) <= 10000) { clockMs = deadline; return 2; }
      clockMs += 10000;
      return 3;
    }
    if (mode == 4) {  // 每轮 NAK 但主机慢：先推进 25000ms 再看整体截止
      clockMs += 25000;
    } else {
      clockMs += 5;  // 响应约 5ms 后到
    }
    if ((int32_t)(clockMs - deadline) >= 0) return 2;
    if (waitMsOut) *waitMsOut = clockMs - waitStart;
    round++;
    if (mode == 0) return 0;
    if (mode == 1 && round == 1) {
      outSeqs[0] = 5; outSeqs[1] = 150; *outCount = 2;
      return 1;
    }
    if (mode == 1) return 0;  // 次轮 ACK
    if (mode == 3) { outSeqs[0] = 7; *outCount = 1; return 1; }
    if (mode == 4) { outSeqs[0] = 9; *outCount = 1; return 1; }
    return 0;
  }
};
struct SendResult {
  bool ok = false;
  int failKind = 0;  // 0=ok，2=整体超时，3=最终响应超时，4=NAK 轮数耗尽
  int nakRounds = 0;
  int chunksSent = 0;   // 含重发
  uint32_t ackedBytes = 0;
  uint32_t requested = 0;  // BEGIN 23 + 每块 524（含重发）
  uint32_t accepted = 0;   // 本路径恒等于 requested
  uint32_t finalAckMs = 0;
};
static SendResult sendMirrorV3(FinalChannel& ch) {
  SendResult r;
  r.requested += 23; r.accepted += 23;  // BEGIN
  for (int seq = 0; seq < 300; seq++) { r.chunksSent++; r.requested += 524; r.accepted += 524; }
  for (;;) {
    uint16_t nakSeqs[300];
    size_t nakCount = 0;
    uint32_t waitMs = 0;
    int res = ch.waitFinal(nakSeqs, 300, &nakCount, &waitMs);
    if (res == 0) { r.ok = true; r.ackedBytes = 153600; r.finalAckMs = waitMs; return r; }
    if (res == 1 && r.nakRounds < 3) {
      r.nakRounds++;
      for (size_t i = 0; i < nakCount; i++) {
        (void)nakSeqs[i];
        r.chunksSent++; r.requested += 524; r.accepted += 524;
      }
      continue;
    }
    r.ok = false;
    r.failKind = (res == 2) ? 2 : (res == 3) ? 3 : 4;
    return r;
  }
}

// ================= 镜像 C：PC 端接收（重复块去重 + 协议错误 + 缺块清单） =================
struct PcReceiver {
  std::map<uint16_t, std::vector<uint8_t>> chunks;
  std::map<uint16_t, uint32_t> chunkCrc;
  int dups = 0, protoErrors = 0;
  // 收一块：返回 true=已接受（或重复块重 ACK），false=协议错误。
  bool receive(uint16_t seq, uint32_t offset, const uint8_t* data, size_t len, uint32_t crc) {
    if (seq >= 300 || offset != (uint32_t)seq * 512 || len != 512) { protoErrors++; return false; }
    if (crc != crc32Of(data, 512)) { protoErrors++; return false; }
    auto it = chunks.find(seq);
    if (it != chunks.end()) {
      if (chunkCrc[seq] == crc && it->second == std::vector<uint8_t>(data, data + 512)) {
        dups++; return true;  // 重复块：重 ACK，不重复追加
      }
      protoErrors++; return false;  // 同序号不同 CRC/内容：协议错误
    }
    chunks[seq] = std::vector<uint8_t>(data, data + 512);
    chunkCrc[seq] = crc;
    return true;
  }
  bool complete() const { return chunks.size() == 300; }
  // 缺块清单（NAK 用）：按序号升序。
  std::vector<uint16_t> missingSeqs() const {
    std::vector<uint16_t> m;
    for (uint16_t s = 0; s < 300; s++) {
      if (chunks.find(s) == chunks.end()) m.push_back(s);
    }
    return m;
  }
};
// ================= 镜像 D：快照内存选择（与固件 doShot 同款） =================
static const char* chooseSnapshot(bool psramOk, size_t freeInternal) {
  if (psramOk) return "psram";
  if (freeInternal >= 153600 + 8192) return "internal";
  return "none";
}

// ================= 镜像 E：计数器分离（FakeWriter） =================
struct FakeWriter {
  int mode = 0;  // 0=全写，1=半写（返回 want/2）
  uint32_t requested = 0, accepted = 0;
  size_t write(const uint8_t*, size_t want) {
    requested += (uint32_t)want;
    size_t got = (mode == 0) ? want : want / 2;
    accepted += (uint32_t)got;
    return got;
  }
};

// ================= 镜像 F：报警状态机（与固件 audioBeepTask 同款） =================
struct AlarmMirror {
  int kind_ = 0;      // 0 NONE，1 WARM，2 RPM，3 SAFETY（水温/电压，一次请求 2 声组）
  int phase_ = 0;     // 0 IDLE，1 TONE，2 GAP，3 PAUSE
  uint32_t phaseStart_ = 0;
  int beepCnt_ = 0;
  bool rpmOn_ = false;
  bool safetyReq_ = false;  // 安全报警一次请求（FireAlarm 置位，组播完清零）
  int beeps_ = 0;
  std::vector<int> groups_;  // 进入 PAUSE 时记录的组内声数
  int kindNow_ = 0;
  void requestSafety() { safetyReq_ = true; }
  // tick：返回本拍播放的声数（0 或 1）。now/startMs 为 uint32_t 毫秒（与固件同款无符号比较）。
  int tick(uint32_t now, bool engineOn, bool selfTest, float rpm, uint32_t startMs) {
    int played = 0;
    if (!engineOn || selfTest) rpmOn_ = false;
    else if (!rpmOn_ && rpm > 4000.0f) rpmOn_ = true;
    else if (rpmOn_ && rpm < 3900.0f) rpmOn_ = false;
    bool warmCond = engineOn && !selfTest && ((now - startMs) < 60000) && rpm > 3000.0f;
    int kind = 0;
    if (rpmOn_) kind = 2;
    else if (safetyReq_) kind = 3;
    else if (warmCond) kind = 1;
    kindNow_ = kind;
    if (kind == 0) { phase_ = 0; beepCnt_ = 0; kind_ = 0; return 0; }
    if (kind != kind_) { kind_ = kind; phase_ = 0; beepCnt_ = 0; }
    int groupBeeps = (kind_ == 2) ? 4 : (kind_ == 3) ? 2 : 3;
    switch (phase_) {
      case 0: played = 1; beeps_++; beepCnt_ = 1; phase_ = 1; phaseStart_ = now; break;
      case 1: if (now - phaseStart_ >= 150) { phase_ = 2; phaseStart_ = now; } break;
      case 2:
        if (now - phaseStart_ >= 150) {
          if (beepCnt_ < groupBeeps) { played = 1; beeps_++; beepCnt_++; phase_ = 1; }
          else { groups_.push_back(beepCnt_); if (kind_ == 3) safetyReq_ = false; phase_ = 3; }
          phaseStart_ = now;
        }
        break;
      case 3: if (now - phaseStart_ >= 600) phase_ = 0; break;
    }
    return played;
  }
};

// 切页音效镜像：每次调用调度恰好一声。
struct PageBeepMirror {
  int scheduled = 0;
  void pageBeep() { scheduled++; }
};

int main(int argc, char** argv) {
  std::string gaugeDir = argc > 1 ? argv[1] : "../main/boards/es3n28p-gauge/gauge";
  std::string boardDir = argc > 2 ? argv[2] : "../main/boards/es3n28p-gauge";
  std::string mainCpp = readFile(gaugeDir + "/main.cpp");
  std::string arduinoH = readFile(boardDir + "/Arduino.h");
  std::string compatCc = readFile(boardDir + "/arduino_compat.cc");
  std::string audioH = readFile(gaugeDir + "/audio.h");
  std::string audioCpp = readFile(gaugeDir + "/audio.cpp");
  std::string inputCpp = readFile(gaugeDir + "/input.cpp");
  std::string wifiBoardCc = readFile(boardDir + "/../common/wifi_board.cc");
  std::string wifiBoardH = readFile(boardDir + "/../common/wifi_board.h");
  std::string bridgeH = readFile(boardDir + "/gauge_bridge.h");
  std::string bridgeCc = readFile(boardDir + "/gauge_bridge.cc");
  CHECK(!mainCpp.empty(), "read main.cpp");
  CHECK(!arduinoH.empty(), "read Arduino.h");
  CHECK(!compatCc.empty(), "read arduino_compat.cc");
  CHECK(!audioH.empty(), "read audio.h");
  CHECK(!audioCpp.empty(), "read audio.cpp");
  CHECK(!inputCpp.empty(), "read input.cpp");
  CHECK(!wifiBoardCc.empty(), "read wifi_board.cc");
  CHECK(!wifiBoardH.empty(), "read wifi_board.h");
  CHECK(!bridgeH.empty(), "read gauge_bridge.h");
  CHECK(!bridgeCc.empty(), "read gauge_bridge.cc");

  // ---------- CRC32 已知向量 ----------
  CHECK(crc32Of((const uint8_t*)"123456789", 9) == 0xCBF43926u, "CRC32('123456789')==0xCBF43926");
  CHECK(crc32Of((const uint8_t*)"", 0) == 0x00000000u, "CRC32('')==0");

  // ---------- A. BEGIN 编解码 ----------
  {
    static uint8_t frame[153600];
    for (size_t i = 0; i < sizeof(frame); i++) frame[i] = (uint8_t)(i * 7 + 3);
    uint32_t fcrc = crc32Of(frame, sizeof(frame));
    uint8_t b[23];
    buildBegin(b, fcrc);
    CHECK(memcmp(b, "SHOT", 4) == 0, "BEGIN magic SHOT");
    CHECK(getU16(b + 4) == 3, "BEGIN version==3");
    CHECK(getU16(b + 6) == 320 && getU16(b + 8) == 240, "BEGIN 320x240");
    CHECK(b[10] == 0, "BEGIN format==0 (RGB565)");
    CHECK(getU32(b + 11) == 153600, "BEGIN total_length==153600");
    CHECK(getU32(b + 15) == fcrc, "BEGIN frame_crc32 round-trips");
    CHECK(getU16(b + 19) == 512, "BEGIN chunk_size==512");
    CHECK(getU16(b + 21) == 300, "BEGIN chunk_count==300");
    CHECK(sizeof(b) == 23, "BEGIN size==23");
    // format 字节改动会被发现：version/尺寸错一位即解析失败（改 magic 的反例）
    uint8_t bad[23];
    memcpy(bad, b, 23); bad[0] = 'X';
    CHECK(memcmp(bad, "SHOT", 4) != 0, "BEGIN bad magic detected");
  }

  // ---------- B. Chunk 编解码 ----------
  {
    static uint8_t data[512];
    for (int i = 0; i < 512; i++) data[i] = (uint8_t)(i * 3 + 1);
    uint8_t f[524];
    buildChunk(f, 150, data);
    CHECK(getU16(f) == 150, "CHUNK seq==150");
    CHECK(getU32(f + 2) == 150u * 512, "CHUNK offset==seq*512");
    CHECK(getU16(f + 6) == 512, "CHUNK len==512");
    CHECK(memcmp(f + 8, data, 512) == 0, "CHUNK data round-trips");
    CHECK(getU32(f + 520) == crc32Of(data, 512), "CHUNK crc32==CRC32(data)");
    CHECK(sizeof(f) == 524, "CHUNK frame size==524");
    // 边界块：seq 0 与 seq 299
    uint8_t f0[524], f299[524];
    buildChunk(f0, 0, data);
    buildChunk(f299, 299, data);
    CHECK(getU32(f0 + 2) == 0, "CHUNK seq 0 offset==0");
    CHECK(getU32(f299 + 2) == 299u * 512, "CHUNK seq 299 offset==153088");
    CHECK(299u * 512 + 512 == 153600, "CHUNK last block ends exactly at 153600");
  }

  // ---------- C. 最终 ACK 与 NAK 编解码与校验 ----------
  {
    uint8_t a[6];
    uint8_t st = 0xFF;
    buildFinalAck(a, 0);
    CHECK(a[0] == 'A' && a[1] == 'K', "FINAL ACK magic AK");
    CHECK(getU16(a + 2) == 0xFFFF, "FINAL ACK seq==0xFFFF");
    CHECK(finalAckCheck(a, &st) == 0 && st == 0, "FINAL ACK valid, status 0");
    // seq 不是 0xFFFF（如逐块 ACK 的旧帧）→ 拒绝
    uint8_t oldAck[6] = {'A', 'K', 0x07, 0x00, 0x00, 0x07};
    CHECK(finalAckCheck(oldAck, &st) == 2, "FINAL ACK seq!=0xFFFF detected (per-chunk ACK rejected)");
    buildFinalAck(a, 0); a[5] ^= 0x01;  // 坏 CRC8
    CHECK(finalAckCheck(a, &st) == 1, "FINAL ACK bad crc8 detected");
    buildFinalAck(a, 0); a[0] = 'X';  // 坏 magic
    CHECK(finalAckCheck(a, &st) == 1, "FINAL ACK bad magic detected");
    buildFinalAck(a, 2);  // 主机协议错误
    CHECK(finalAckCheck(a, &st) == 3 && st == 2, "FINAL ACK status!=0 is host protocol error");
    // 0xFFFF 含 0xFF 字节也须原样通过：最终 ACK 是二进制帧，不经行尾转换
    // （固件侧已把控制台行尾改 LF；此处只验编解码本身不依赖行尾）。
    buildFinalAck(a, 0);
    CHECK(finalAckCheck(a, &st) == 0, "FINAL ACK seq 0xFFFF round-trips");
  }
  {
    // NAK：3 个缺块
    uint16_t seqs[3] = {5, 150, 299};
    uint8_t n[5 + 2 * 3];
    CHECK(buildNak(n, seqs, 3) == 11, "NAK size==5+2*3==11");
    CHECK(n[0] == 'N' && n[1] == 'K', "NAK magic NK");
    CHECK(getU16(n + 2) == 3, "NAK count==3");
    uint16_t out[300]; uint16_t outCount = 0;
    CHECK(nakCheck(n, sizeof(n), out, &outCount) == 0, "NAK valid");
    CHECK(outCount == 3 && out[0] == 5 && out[1] == 150 && out[2] == 299, "NAK seqs round-trip");
    // 坏 CRC8 / 坏 magic / count 0 / seq 越界 / 长度不符
    uint8_t bad[11];
    memcpy(bad, n, 11); bad[10] ^= 0x01;
    CHECK(nakCheck(bad, 11, out, &outCount) == 1, "NAK bad crc8 detected");
    memcpy(bad, n, 11); bad[0] = 'X';
    CHECK(nakCheck(bad, 11, out, &outCount) == 1, "NAK bad magic detected");
    uint16_t one[1] = {7};
    uint8_t n1[7];
    CHECK(buildNak(n1, one, 1) == 7, "NAK 1 seq size==7");
    CHECK(nakCheck(n1, 7, out, &outCount) == 0 && outCount == 1 && out[0] == 7, "NAK 1 seq round-trips");
    CHECK(nakCheck(n1, 6, out, &outCount) == 1, "NAK truncated length detected");
    uint8_t n0[5];
    buildNak(n0, one, 0);
    CHECK(nakCheck(n0, 5, out, &outCount) == 2, "NAK count==0 rejected");
    uint16_t badSeq[1] = {300};
    uint8_t nB[7];
    buildNak(nB, badSeq, 1);
    CHECK(nakCheck(nB, 7, out, &outCount) == 2, "NAK seq 300 out of range rejected");
    // seq 含 0x0D 字节（如 13）也须原样通过
    uint16_t s13[1] = {13};
    uint8_t n13[7];
    buildNak(n13, s13, 1);
    CHECK(nakCheck(n13, 7, out, &outCount) == 0 && out[0] == 13, "NAK seq 13 (contains 0x0D byte) round-trips");
    // 满 300 缺块：帧长 605，校验通过
    static uint16_t all[300];
    static uint8_t nAll[605];
    for (int i = 0; i < 300; i++) all[i] = (uint16_t)i;
    CHECK(buildNak(nAll, all, 300) == 605, "NAK 300 seqs size==605");
    CHECK(nakCheck(nAll, 605, out, &outCount) == 0 && outCount == 300, "NAK 300 seqs round-trips");
  }

  // ---------- D. v3 发送循环：NAK 重发、最终响应超时、整体超时 ----------
  {
    FinalChannel ch; ch.mode = 0; ch.startMs = 0; ch.clockMs = 0;
    SendResult r = sendMirrorV3(ch);
    CHECK(r.ok, "SEND v3 no drops: ok");
    CHECK(r.nakRounds == 0, "SEND v3 no drops: 0 NAK rounds");
    CHECK(r.chunksSent == 300, "SEND v3 no drops: 300 chunks sent");
    CHECK(r.ackedBytes == 153600, "SEND v3 no drops: acked 153600");
    CHECK(r.requested == 23 + 300u * 524, "SEND v3 no drops: requested == 23+300*524");
    CHECK(r.accepted == r.requested, "SEND v3 no drops: accepted == requested (VFS full-write path)");
    CHECK(r.finalAckMs == 5, "SEND v3 no drops: final_ack_ms==5");
  }
  {
    FinalChannel ch; ch.mode = 1; ch.startMs = 0; ch.clockMs = 0;
    SendResult r = sendMirrorV3(ch);
    CHECK(r.ok, "SEND v3 NAK{5,150} once: ok after resend");
    CHECK(r.nakRounds == 1, "SEND v3 NAK{5,150} once: 1 NAK round");
    CHECK(r.chunksSent == 302, "SEND v3 NAK{5,150} once: 302 chunks sent (2 resent)");
    CHECK(r.ackedBytes == 153600, "SEND v3 NAK{5,150} once: acked 153600");
    CHECK(r.requested == 23 + 302u * 524, "SEND v3 NAK{5,150} once: requested == 23+302*524");
  }
  {
    FinalChannel ch; ch.mode = 2; ch.startMs = 0; ch.clockMs = 0;
    SendResult r = sendMirrorV3(ch);
    CHECK(!r.ok && r.failKind == 3, "SEND v3 no response: fails with final-response timeout (10s idle)");
    CHECK(r.nakRounds == 0, "SEND v3 no response: 0 NAK rounds");
    CHECK(r.chunksSent == 300, "SEND v3 no response: 300 chunks sent, none resent");
    CHECK(r.ackedBytes == 0, "SEND v3 no response: acked 0");
  }
  {
    FinalChannel ch; ch.mode = 3; ch.startMs = 0; ch.clockMs = 0;
    SendResult r = sendMirrorV3(ch);
    CHECK(!r.ok && r.failKind == 4, "SEND v3 NAK every round: fails with NAK rounds exhausted");
    CHECK(r.nakRounds == 3, "SEND v3 NAK every round: 3 NAK rounds then abort");
    CHECK(r.chunksSent == 303, "SEND v3 NAK every round: 303 chunks sent (300+3 resent)");
    CHECK(r.ackedBytes == 0, "SEND v3 NAK every round: acked 0");
  }
  {
    FinalChannel ch; ch.mode = 4; ch.startMs = 0; ch.clockMs = 0;
    SendResult r = sendMirrorV3(ch);
    CHECK(!r.ok && r.failKind == 2, "SEND v3 slow host: fails with overall 60s timeout");
    CHECK(r.nakRounds == 2, "SEND v3 slow host: 2 NAK rounds before overall deadline");
    CHECK(r.chunksSent == 302, "SEND v3 slow host: 302 chunks sent");
  }
  // ---------- E. PC 端接收：重复块与协议错误 ----------
  {
    static uint8_t frame[153600];
    for (size_t i = 0; i < sizeof(frame); i++) frame[i] = (uint8_t)(i * 11 + 5);
    uint32_t fcrc = crc32Of(frame, sizeof(frame));
    PcReceiver pc2;
    bool allOk = true;
    for (uint16_t seq = 0; seq < 300; seq++) {
      const uint8_t* d = frame + (size_t)seq * 512;
      if (!pc2.receive(seq, (uint32_t)seq * 512, d, 512, crc32Of(d, 512))) allOk = false;
    }
    CHECK(allOk && pc2.complete(), "PC 300 chunks in order: complete");
    // 组装后整帧 CRC 与 BEGIN 的 frame_crc32 一致
    std::vector<uint8_t> assembled;
    for (uint16_t seq = 0; seq < 300; seq++)
      assembled.insert(assembled.end(), pc2.chunks[seq].begin(), pc2.chunks[seq].end());
    CHECK(assembled.size() == 153600, "PC assembled size==153600");
    CHECK(crc32Of(assembled.data(), assembled.size()) == fcrc, "PC assembled frame CRC == BEGIN frame_crc32");
    // 重复块：同序号同内容 → 重 ACK，不重复追加
    const uint8_t* d150 = frame + 150u * 512;
    CHECK(pc2.receive(150, 150u * 512, d150, 512, crc32Of(d150, 512)), "PC duplicate chunk re-ACKed");
    CHECK(pc2.dups == 1 && pc2.chunks.size() == 300, "PC duplicate: no double-append");
    // 同序号不同内容（CRC 对新内容正确，但与已存不同）→ 协议错误
    static uint8_t other[512];
    memset(other, 0x5A, sizeof(other));
    CHECK(!pc2.receive(150, 150u * 512, other, 512, crc32Of(other, 512)), "PC same seq different data: protocol error");
    CHECK(pc2.protoErrors == 1, "PC same seq different data: protoErrors==1");
    CHECK(pc2.chunks[150] == std::vector<uint8_t>(d150, d150 + 512), "PC same seq different data: stored chunk untouched");
    // 序号越界 / 偏移错 / 块 CRC 错
    CHECK(!pc2.receive(300, 300u * 512, d150, 512, crc32Of(d150, 512)), "PC seq 300 out of range: protocol error");
    CHECK(!pc2.receive(5, 9999, d150, 512, crc32Of(d150, 512)), "PC wrong offset: protocol error");
    CHECK(!pc2.receive(5, 5u * 512, d150, 512, crc32Of(d150, 512) ^ 1), "PC bad chunk CRC: protocol error");
  }
  {
    // 缺块清单（NAK 用）：只收 298 块，缺 5 与 150；补收后完整
    static uint8_t frame[153600];
    for (size_t i = 0; i < sizeof(frame); i++) frame[i] = (uint8_t)(i * 11 + 5);
    PcReceiver pc3;
    for (uint16_t seq = 0; seq < 300; seq++) {
      if (seq == 5 || seq == 150) continue;
      const uint8_t* d = frame + (size_t)seq * 512;
      pc3.receive(seq, (uint32_t)seq * 512, d, 512, crc32Of(d, 512));
    }
    CHECK(!pc3.complete(), "PC missing 2 chunks: not complete");
    std::vector<uint16_t> miss = pc3.missingSeqs();
    CHECK(miss == std::vector<uint16_t>({5, 150}), "PC missing list == {5, 150}");
    const uint8_t* d5 = frame + 5u * 512;
    const uint8_t* d150 = frame + 150u * 512;
    CHECK(pc3.receive(5, 5u * 512, d5, 512, crc32Of(d5, 512)), "PC resend seq 5 accepted");
    CHECK(pc3.receive(150, 150u * 512, d150, 512, crc32Of(d150, 512)), "PC resend seq 150 accepted");
    CHECK(pc3.complete() && pc3.missingSeqs().empty(), "PC after resend: complete, missing empty");
  }

  // ---------- F. 快照内存选择 ----------
  CHECK(std::string(chooseSnapshot(true, 0)) == "psram", "SNAP PSRAM available: use PSRAM");
  CHECK(std::string(chooseSnapshot(true, 999999)) == "psram", "SNAP PSRAM preferred even when internal ample");
  CHECK(std::string(chooseSnapshot(false, 153600 + 8192)) == "internal", "SNAP no PSRAM + internal enough: internal");
  CHECK(std::string(chooseSnapshot(false, 153600 + 8191)) == "none", "SNAP internal 1 byte short of margin: refuse");
  CHECK(std::string(chooseSnapshot(false, 0)) == "none", "SNAP no PSRAM + no internal: refuse, never blind-alloc");

  // ---------- G. 计数器分离 ----------
  {
    FakeWriter w; w.mode = 0;
    static uint8_t buf[524];
    for (int i = 0; i < 300; i++) w.write(buf, 524);
    w.write(buf, 23);
    CHECK(w.requested == 300u * 524 + 23, "CNT full-write: requested==23+300*524");
    CHECK(w.accepted == w.requested, "CNT full-write: accepted==requested");
  }
  {
    FakeWriter w; w.mode = 1;  // 半写：VFS 路径上不应发生，但计数器必须分开记
    static uint8_t buf[524];
    w.write(buf, 524);
    CHECK(w.requested == 524, "CNT half-write: requested==524");
    CHECK(w.accepted == 262, "CNT half-write: accepted==262 (separate from requested)");
    CHECK(w.requested != w.accepted, "CNT half-write: requested != accepted (counters separate)");
  }

  // ---------- H. 报警状态机 ----------
  {
    // H1：暖车 3 声组（启动后 5 秒，转速 3500，4000ms 窗口内 3 组 × 3 声）
    AlarmMirror m;
    for (uint32_t t = 10000; t <= 14000; t += 50) m.tick(t, true, false, 3500.0f, 5000);
    CHECK(m.groups_ == std::vector<int>({3, 3, 3}), "ALARM warm: groups are 3,3,3 in 4s window");
    CHECK(m.beeps_ == 9, "ALARM warm: 9 beeps in 4s window");
  }
  {
    // H2：转速 4 声组（转速 4500，暖车窗口内也满足，但转速优先）
    AlarmMirror m;
    for (uint32_t t = 10000; t <= 14000; t += 50) m.tick(t, true, false, 4500.0f, 5000);
    CHECK(m.groups_ == std::vector<int>({4, 4}), "ALARM rpm: groups are 4,4 in 4s window");
    CHECK(m.beeps_ == 10, "ALARM rpm: 10 beeps in 4s window");
    CHECK(m.kindNow_ == 2, "ALARM rpm: kind is RPM when both conditions hold");
  }
  {
    // H3：迟滞 4000/3900（严格大于/小于；3900–4000 之间保持上一状态）
    AlarmMirror m;
    m.tick(100000, true, false, 3999.0f, 0);
    CHECK(m.kindNow_ == 0, "ALARM hysteresis: 3999 does not arm");
    m.tick(100000, true, false, 4000.0f, 0);
    CHECK(m.kindNow_ == 0, "ALARM hysteresis: exactly 4000 does not arm (strict >)");
    m.tick(100000, true, false, 4001.0f, 0);
    CHECK(m.kindNow_ == 2, "ALARM hysteresis: 4001 arms RPM");
    m.tick(100000, true, false, 3950.0f, 0);
    CHECK(m.kindNow_ == 2, "ALARM hysteresis: 3950 stays on (latched)");
    m.tick(100000, true, false, 3900.0f, 0);
    CHECK(m.kindNow_ == 2, "ALARM hysteresis: exactly 3900 stays on (strict <)");
    m.tick(100000, true, false, 3899.0f, 0);
    CHECK(m.kindNow_ == 0, "ALARM hysteresis: 3899 disarms");
    m.tick(100000, true, false, 3950.0f, 0);
    CHECK(m.kindNow_ == 0, "ALARM hysteresis: 3950 does not re-arm");
    m.tick(100000, true, false, 4001.0f, 0);
    CHECK(m.kindNow_ == 2, "ALARM hysteresis: 4001 re-arms");
  }
  {
    // H4：暖车组中途切转速（组作废、从新种类第 1 声起；不出现残缺 3 声组）
    AlarmMirror m;
    for (uint32_t t = 10000; t < 10400; t += 50) m.tick(t, true, false, 3500.0f, 5000);
    CHECK(m.beeps_ == 2, "ALARM switch: 2 warm beeps before switch");
    for (uint32_t t = 10400; t <= 14000; t += 50) m.tick(t, true, false, 4500.0f, 5000);
    CHECK(m.groups_ == std::vector<int>({4, 4}), "ALARM switch: only 4-beep groups recorded after switch");
    CHECK(m.beeps_ == 10, "ALARM switch: 2 warm + 8 rpm beeps");
  }
  {
    // H5：转速回落后切回暖车（窗口内，3 声组恢复）
    AlarmMirror m;
    for (uint32_t t = 10000; t < 12000; t += 50) m.tick(t, true, false, 4500.0f, 5000);
    for (uint32_t t = 12000; t <= 15000; t += 50) m.tick(t, true, false, 3500.0f, 5000);
    CHECK(m.groups_ == std::vector<int>({4, 3, 3}), "ALARM fallback: 4 then 3,3 after rpm drops");
    CHECK(m.beeps_ == 11, "ALARM fallback: 11 beeps total");
  }
  {
    // H6：自检抑制（演示转速 8000 也不响）
    AlarmMirror m;
    for (uint32_t t = 10000; t <= 11000; t += 50) m.tick(t, true, true, 8000.0f, 5000);
    CHECK(m.beeps_ == 0 && m.kindNow_ == 0, "ALARM self-test: no beep at rpm 8000 during self-test");
  }
  {
    // H7：熄火清锁存（再启动后 3950 不直接响）
    AlarmMirror m;
    m.tick(100000, true, false, 4500.0f, 0);
    CHECK(m.kindNow_ == 2, "ALARM engine-off: RPM on while running");
    m.tick(100000, false, false, 4500.0f, 0);
    CHECK(m.kindNow_ == 0, "ALARM engine-off: silent when engine off");
    m.tick(100000, true, false, 3950.0f, 0);
    CHECK(m.kindNow_ == 0, "ALARM engine-off: latch cleared, 3950 does not re-arm");
  }
  {
    // H8：暖车窗口边界（启动后 60 秒整失效；转速 3000 整不触发）
    AlarmMirror m;
    m.tick(64999, true, false, 3500.0f, 5000);
    CHECK(m.kindNow_ == 1, "ALARM window: 59999ms after start still warm");
    m.tick(65000, true, false, 3500.0f, 5000);
    CHECK(m.kindNow_ == 0, "ALARM window: exactly 60000ms after start, warm ends");
    m.tick(10000, true, false, 3000.0f, 5000);
    CHECK(m.kindNow_ == 0, "ALARM warm: exactly 3000 does not trigger (strict >)");
    m.tick(10000, true, false, 3001.0f, 5000);
    CHECK(m.kindNow_ == 1, "ALARM warm: 3001 triggers");
  }
  {
    // H9：安全报警一次请求只响一组 2 声，之后不再循环（4 秒内只有 2 声）
    AlarmMirror m;
    m.requestSafety();
    for (uint32_t t = 10000; t <= 14000; t += 50) m.tick(t, true, false, 1000.0f, 5000);
    CHECK(m.groups_ == std::vector<int>({2}), "ALARM safety: exactly one 2-beep group");
    CHECK(m.beeps_ == 2, "ALARM safety: 2 beeps total, no repeat");
    CHECK(!m.safetyReq_, "ALARM safety: request consumed after group");
  }
  {
    // H10：转速优先于安全（转速组先响，安全请求保留、转速回落后补播）
    AlarmMirror m;
    m.requestSafety();
    for (uint32_t t = 10000; t < 12000; t += 50) m.tick(t, true, false, 4500.0f, 5000);
    CHECK(m.groups_ == std::vector<int>({4}), "ALARM safety vs rpm: rpm group first");
    CHECK(m.safetyReq_, "ALARM safety vs rpm: request still pending during rpm");
    for (uint32_t t = 12000; t <= 14000; t += 50) m.tick(t, true, false, 1000.0f, 5000);
    CHECK(m.groups_ == std::vector<int>({4, 2}), "ALARM safety vs rpm: safety group after rpm clears");
    CHECK(m.beeps_ == 7, "ALARM safety vs rpm: 5 rpm + 2 safety beeps (2nd rpm group cut by switch)");
  }
  {
    // H11：安全优先于暖车（安全组先响，之后暖车组恢复）
    AlarmMirror m;
    m.requestSafety();
    for (uint32_t t = 10000; t < 12000; t += 50) m.tick(t, true, false, 3500.0f, 5000);
    CHECK(m.groups_ == std::vector<int>({2, 3}), "ALARM safety vs warm: safety 2 then warm 3");
  }

  // ---------- I. 切页音效：单声 ----------
  {
    PageBeepMirror p;
    p.pageBeep();
    CHECK(p.scheduled == 1, "PAGEBEEP one press schedules exactly one sound");
    p.pageBeep(); p.pageBeep();
    CHECK(p.scheduled == 3, "PAGEBEEP three presses schedule three sounds (no double-fire per press)");
  }

  // ---------- 源码落点断言 ----------
  // ---------- 源码落点断言（SHOT v3，GPT P1） ----------
  // King 58：SHOT 发送任务叫 usbTxTask（FreeRTOS 名 shot_tx，栈 4096），
  // 直接写 stdio，无 worker/队列；句柄 g_shotTxTask。
  CHECK(contains(mainCpp, "static void usbTxTask(void* arg)"), "src SHOTv3: usbTxTask exists (King 58 SHOT sender task)");
  CHECK(contains(mainCpp, "xTaskCreate(usbTxTask, \"shot_tx\", 4096, nullptr, 5, &g_shotTxTask)"),
        "src SHOTv3: usbTxTask created as shot_tx, stack 4096 (King 58)");
  CHECK(!contains(mainCpp, "shotProducerTask"), "src SHOTv3: no shotProducerTask rename (King 58)");
  CHECK(!contains(compatCc, "usbTxWorkerTask"), "src SHOTv3: no usbTxWorkerTask (King 58)");
  CHECK(!contains(compatCc, "serialTxSubmit"), "src SHOTv3: no unified TX submit entry (King 58)");
  CHECK(contains(mainCpp, "shotTxRun"), "src SHOTv3: shotTxRun exists");
  CHECK(contains(mainCpp, "SHOT_CHUNK_SIZE 512"), "src SHOTv3: chunk 512");
  CHECK(contains(mainCpp, "SHOT_CHUNK_COUNT"), "src SHOTv3: 300 chunks");
  CHECK(contains(mainCpp, "SHOT_VERSION 3"), "src SHOTv3: version 3");
  CHECK(contains(mainCpp, "SHOT_FINAL_WAIT_MS 10000"), "src SHOTv3: final wait 10s");
  CHECK(contains(mainCpp, "SHOT_MAX_NAK_ROUNDS 3"), "src SHOTv3: max 3 NAK rounds");
  CHECK(contains(mainCpp, "SHOT_OVERALL_TIMEOUT_MS 60000"), "src SHOTv3: overall 60s");
  CHECK(contains(mainCpp, "tx_requested"), "src SHOTv3: tx_requested");
  CHECK(contains(mainCpp, "tx_accepted"), "src SHOTv3: tx_accepted");
  CHECK(contains(mainCpp, "tx_ack_bytes"), "src SHOTv3: tx_ack_bytes");
  CHECK(contains(mainCpp, "rx_bytes"), "src SHOTv3: rx_bytes");
  CHECK(contains(mainCpp, "rx_crc_errors"), "src SHOTv3: rx_crc_errors");
  CHECK(contains(mainCpp, "rx_sequence_errors"), "src SHOTv3: rx_sequence_errors");
  CHECK(contains(mainCpp, "heap_caps_malloc(SHOT_LEN, MALLOC_CAP_SPIRAM)"), "src SHOTv3: snapshot PSRAM first");
  CHECK(contains(mainCpp, "SHOT_LEN + 8192"), "src SHOTv3: internal snapshot needs 8K margin");
  CHECK(contains(mainCpp, "s_shotSnapshotInPsram"), "src SHOTv3: snapshot location tracked");
  CHECK(contains(mainCpp, "[SHOT] END v=3"), "src SHOTv3: END line v3");
  CHECK(contains(mainCpp, "rxParserFeed"), "src SHOTv3: unified RX parser exists");
  CHECK(contains(mainCpp, "s_shotRxQueue"), "src SHOTv3: SHOT response queue exists");
  CHECK(contains(mainCpp, "s_cmdLineQueue"), "src SHOTv3: command line queue exists");
  CHECK(contains(mainCpp, "shotWaitFinal"), "src SHOTv3: shotWaitFinal exists");
  CHECK(contains(mainCpp, "shotSendChunk"), "src SHOTv3: shotSendChunk exists");
  CHECK(contains(mainCpp, "shotRxFeed"), "src SHOTv3: SHOT response frame parser exists");
  CHECK(contains(mainCpp, "shotRxEmitFinalAck"), "src SHOTv3: final ACK emitter exists");
  CHECK(contains(mainCpp, "shotRxEmitNak"), "src SHOTv3: NAK emitter exists");
  CHECK(contains(mainCpp, "nak_rounds"), "src SHOTv3: summary has nak_rounds");
  CHECK(contains(mainCpp, "final_ack_ms"), "src SHOTv3: summary has final_ack_ms");
  CHECK(contains(mainCpp, "g_shotTxActive = true"), "src SHOTv3: flag set before notify");
  CHECK(contains(mainCpp, "s_shotBusy = true;\n  g_shotTxActive = true;"),
        "src SHOTv3: shotTxRun re-asserts flags before first byte (race guard)");
  CHECK(contains(mainCpp, "xTaskNotifyGive(s_usbTxTaskHandle)"), "src SHOTv3: notify usbTxTask");
  CHECK(contains(mainCpp, "esp_log_level_set(\"*\", ESP_LOG_NONE)"), "src SHOTv3: ESP_LOG silenced during transfer");
  CHECK(contains(mainCpp, "SHOT v3"), "src SHOTv3: v3 design comment present");
  // v2 已删除的机制不得残留（函数定义/常量/调用点；历史叙述注释不算）
  CHECK(!contains(mainCpp, "static int shotWaitAck("), "src SHOTv3: no shotWaitAck() definition");
  CHECK(!contains(mainCpp, "SHOT_ACK_TIMEOUT_MS"), "src SHOTv3: no per-chunk ACK timeout constant");
  CHECK(!contains(mainCpp, "SHOT_MAX_RETRIES"), "src SHOTv3: no per-chunk retry constant");
  CHECK(!contains(mainCpp, "if (g_shotTxActive) { n = 0; return; }"), "src SHOTv3: serialTask no longer stops reading during transfer");
  CHECK(!contains(mainCpp, "Serial.available()"), "src SHOTv3: no Serial.available() in command path");
  CHECK(!contains(mainCpp, "Serial.read()"), "src SHOTv3: no Serial.read() in command path");
  CHECK(!contains(mainCpp, "Serial.availableForWrite();"), "src SHOTv3: no availableForWrite() call");
  // HELP 为 21 行（此前 16 行；P2 新增 WIFICFG、WIFISAVE 两行；GPS-FIX 新增 GPSSTAT 一行；R-03 诊断新增 USBPROBE、USBSTAT 两行；v3 测量的 BOOTDIAG、MEASURE 两行已随源码恢复而消失）
  {
    size_t a = mainCpp.find("static void printHelp()");
    size_t b = mainCpp.find("\n}\n", a);
    std::string help = (a != std::string::npos && b != std::string::npos)
                       ? mainCpp.substr(a, b - a) : std::string();
    CHECK(countSub(help, "Serial.println") == 23, "src HELP is 23 lines (22 + fix23 SLEEP)");
    CHECK(contains(help, "WIFICFG"), "src HELP lists WIFICFG");
    CHECK(contains(help, "WIFISAVE"), "src HELP lists WIFISAVE");
    CHECK(contains(help, "GPSSTAT"), "src HELP lists GPSSTAT");
    CHECK(contains(help, "USBPROBE"), "src HELP lists USBPROBE");
    CHECK(contains(help, "USBSTAT"), "src HELP lists USBSTAT");
  }
  CHECK(contains(arduinoH, "canWriteNow"), "src Arduino.h: canWriteNow declared");
  CHECK(contains(arduinoH, "g_shotTxActive"), "src Arduino.h: g_shotTxActive declared");
  CHECK(contains(arduinoH, "g_shotTxTask"), "src Arduino.h: g_shotTxTask declared");
  CHECK(contains(compatCc, "canWriteNow"), "src compat: canWriteNow implemented");
  CHECK(contains(compatCc, "esp_usb_console_write_available"), "src compat: canWriteNow uses write_available bool");
  CHECK(contains(compatCc, "esp_vfs_dev_cdcacm_set_tx_line_endings(ESP_LINE_ENDINGS_LF)"),
        "src compat: TX line endings set to LF (binary-safe)");
  CHECK(contains(compatCc, "esp_vfs_dev_cdcacm_set_rx_line_endings(ESP_LINE_ENDINGS_LF)"),
        "src compat: RX line endings set to LF (binary-safe)");
  CHECK(contains(compatCc, "shotTxGateAllow"), "src compat: Serial output gate exists");
  CHECK(contains(audioH, "audioPageBeep"), "src audio.h: audioPageBeep declared");
  CHECK(contains(audioCpp, "RPM_ALARM_ON_RPM  4000.0f"), "src audio: RPM on threshold 4000");
  CHECK(contains(audioCpp, "RPM_ALARM_OFF_RPM 3900.0f"), "src audio: RPM off threshold 3900");
  CHECK(contains(audioCpp, "RPM_BEEPS_PER_GROUP  4"), "src audio: RPM 4 beeps per group");
  CHECK(contains(audioCpp, "WARM_BEEPS_PER_GROUP 3"), "src audio: warm 3 beeps per group");
  CHECK(contains(audioCpp, "OGG_POPUP"), "src audio: page beep uses OGG_POPUP");
  CHECK(contains(audioCpp, "OGG_EXCLAMATION"), "src audio: alarms use OGG_EXCLAMATION");
  CHECK(contains(audioCpp, "s_rpmAlarmOn"), "src audio: RPM hysteresis latch exists");
  CHECK(contains(audioCpp, "ALARM_RPM"), "src audio: RPM alarm kind exists");
  CHECK(contains(audioCpp, "audioPageBeep"), "src audio: audioPageBeep implemented");
  // 二期准备 2026-12-10（C 组功能 11）：input.cpp 现有两处 audioPageBeep 调用——
  // 12mm 按钮短按（actNextPage 后）与 BOOT 短按（inputNextPage 内），各一次。
  // 旧断言“恰好一次”在 BOOT 补响后已过时；测量任务未动本文件（与测量备份 diff 为空）。
  CHECK(countSub(inputCpp, "audioPageBeep();") == 2, "src input: audioPageBeep called exactly twice (12mm + BOOT)");
  CHECK(contains(inputCpp, "BOOT 短按切页也响一声"), "src input: BOOT short-press beep (phase2 #11)");
  CHECK(contains(inputCpp, "actNextPage();\n  audioPageBeep();"),
        "src input: page beep right after short-press page change");
  CHECK(contains(inputCpp, "#include \"audio.h\""), "src input: includes audio.h");

  // 2026-12-08 漏流修复：heapProbe 直写 stdout 绕过 SHOT 门控，P6 每 60 秒
  // 把 "[HEAP] phase=..." 行插进二进制流（实测 chunk 28 处块头变成 "[HEAP] p"）。
  // 打点必须走 Serial（受门控保护），文件内不得再有直写 stdout 的调用。
  {
    std::string heapProbeH = readFile(gaugeDir + "/heap_probe.h");
    CHECK(!contains(heapProbeH, "fwrite(buf, 1, m, stdout)"),
          "src heap_probe: no direct fwrite(stdout) (SHOT leak)");
    CHECK(!contains(heapProbeH, "\n  printf(\"[HEAP-CHECK]"),
          "src heap_probe: no direct printf (SHOT leak)");
    CHECK(contains(heapProbeH, "Serial.write((const uint8_t*)buf, m)"),
          "src heap_probe: heapProbe/Alloc route via Serial.write");
    CHECK(contains(heapProbeH, "Serial.printf(\"[HEAP-CHECK]"),
          "src heap_probe: heapProbeIntegrity routes via Serial.printf");
    CHECK(contains(heapProbeH, "#include \"Arduino.h\""),
          "src heap_probe: includes Arduino.h for Serial");
  }
  CHECK(contains(mainCpp, "vTaskDelay(pdMS_TO_TICKS(10));"),
        "src SHOTv2: settle delay before BEGIN (in-flight log line)");
  // v3（GPT P1）：逐块 ACK 已取消，poll_interrupts() 实测无效且已删除；
  // esp_private/usb_console.h include 一并删除（shotWaitAck 随之删除）。
  CHECK(!contains(mainCpp, "esp_usb_console_poll_interrupts();"),
        "src SHOTv3: no poll_interrupts() in ACK path");
  CHECK(!contains(mainCpp, "#include \"esp_private/usb_console.h\""),
        "src SHOTv3: no usb_console.h include");

  // ---------- P2 网络状态机落点断言（GPT P2：WiFi 失败静默重试，不进配网） ----------
  CHECK(contains(wifiBoardH, "WifiTimerPhase"), "src P2: WifiTimerPhase enum exists");
  CHECK(contains(wifiBoardH, "wifi_retry_count_"), "src P2: retry counter exists");
  CHECK(contains(wifiBoardH, "wifi_timer_phase_"), "src P2: timer phase exists");
  CHECK(contains(wifiBoardCc, "wifi_timer_phase_ = WifiTimerPhase::kConnecting"),
        "src P2: TryWifiConnect marks timer as connecting-timeout");
  CHECK(contains(wifiBoardCc, "WiFi retry in %d seconds"), "src P2: silent retry scheduled with backoff");
  CHECK(contains(wifiBoardCc, "board->TryWifiConnect();"), "src P2: backoff expiry retries connect");
  CHECK(contains(wifiBoardCc, "wifi_retry_count_ = 0;"), "src P2: retry counter reset on connect/user config");
  CHECK(contains(wifiBoardCc, "s_config_prompt_played"), "src P2: voice prompt lock (once per run)");
  CHECK(!contains(wifiBoardCc, "WiFi connection timeout, entering config mode"),
        "src P2: timeout no longer enters config mode");
  CHECK(contains(wifiBoardCc, "StartWifiConfigMode();"),
        "src P2: config mode still reachable (no-SSID boot / user-initiated)");
  CHECK(contains(bridgeH, "void EnterWifiConfigMode();"), "src P2: bridge exposes EnterWifiConfigMode");
  CHECK(contains(mainCpp, "WIFICFG"), "src P2: WIFICFG serial command exists");
  CHECK(contains(mainCpp, "EnterWifiConfigMode();"), "src P2: WIFICFG calls bridge EnterWifiConfigMode");
  CHECK(contains(mainCpp, "WIFISAVE"), "src P2: WIFISAVE serial command exists");
  CHECK(contains(mainCpp, "SsidManager::GetInstance().AddSsid"),
        "src P2: WIFISAVE saves via SsidManager::AddSsid");
  CHECK(contains(mainCpp, "#include <ssid_manager.h>"), "src P2: main.cpp includes ssid_manager.h");

  // ---------- 安全报警本地提示音落点断言（2026-12-08 GPT 建议补全） ----------
  CHECK(contains(audioH, "void audioSafetyBeep(const char* bannerTxt);"), "src ALARM safety: audioSafetyBeep declared (fix21 banner txt)");
  CHECK(contains(audioCpp, "SAFETY_BEEPS_PER_GROUP 2"), "src ALARM safety: 2 beeps per group");
  CHECK(contains(audioCpp, "s_safetyReq"), "src ALARM safety: one-shot request flag exists");
  CHECK(contains(audioCpp, "else if (s_safetyReq) kind = AUDIO_ALARM_SAFETY;"),
        "src ALARM safety: priority RPM > SAFETY > WARM");
  CHECK(contains(audioCpp, "if (s_kind == AUDIO_ALARM_SAFETY) s_safetyReq = false;"),
        "src ALARM safety: request consumed after group");
  CHECK(contains(bridgeCc, "audioSafetyBeep(banner);"),
        "src ALARM safety: FireAlarm beeps for water/voltage only");

  printf("test_shot_v2_sound: %d pass, %d fail\n", g_pass, g_fail);
  return g_fail ? 1 : 0;
}



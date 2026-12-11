// ============================================================
// R-03 USB CDC 诊断统计主机测试（GPT 第六节第一步：只加统计，不改 USB 底层）
// 测：USB 诊断统计镜像（TX 请求/接受分离、门控丢弃分离、RX 零读 streak、
//   解析计数、探针序号/格式、GPT 第五节判决表分类、n/a 层不伪造），
// 以及各功能在真实源码中的落点断言（防漂移，与 test_shot_v2_sound.cc 同款做法）。
// 说明：gauge 源码是 IDF 耦合的，不能直接在主机编；逻辑部分按固件同款
// 实现镜像，源码部分直接读真实文件断言。
// 用法：g++ -std=c++17 test_usb_diag.cc -o test_usb_diag
//      ./test_usb_diag [gauge 源码目录，默认../main/boards/es3n28p-gauge/gauge]
//      （第 2 个可选参数：板目录，默认../main/boards/es3n28p-gauge）
// ============================================================
#include <cstdio>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <sstream>
#include <string>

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

// ================= 镜像 0：UsbDiagStats（与 Arduino.h 同款字段） =================
struct UsbDiagStats {
  uint32_t app_tx_calls = 0;
  uint32_t app_tx_dropped_calls = 0;
  uint32_t app_tx_requested_bytes = 0;
  uint32_t app_tx_accepted_bytes = 0;
  uint32_t app_tx_dropped_bytes = 0;
  uint32_t app_tx_last_ms = 0;         // R-03 LCD 诊断补丁：最近一次非空写时刻
  uint32_t app_tx_nonempty_calls = 0;  // R-03 LCD 诊断补丁：非空写操作次数
  uint32_t app_tx_nonempty_bytes = 0;  // R-03 LCD 诊断补丁：非空写接受字节
  uint32_t tx_flush_calls = 0;
  uint32_t rx_read_calls = 0;
  uint32_t rx_bytes = 0;
  uint32_t rx_zero_count = 0;
  uint32_t rx_error_count = 0;
  uint32_t rx_last_errno = 0;
  uint32_t rx_zero_streak = 0;
  uint32_t rx_zero_streak_start_ms = 0;
  uint32_t rx_last_byte_ms = 0;
  uint32_t rx_parsed_bytes = 0;
  uint32_t rx_cmd_lines = 0;
  uint32_t rx_shot_bytes = 0;
  uint32_t usbprobe_sent = 0;
  uint32_t usbprobe_last_ms = 0;
};

// 镜像 write(buf,len) 的统计语义（固件同款：门控丢弃单计；fwrite 返回计 accepted）。
// King 58 口径：accepted 是 fwrite 返回字节（直接写 stdio，无队列/worker）。
static size_t mirrorWrite(UsbDiagStats& s, const uint8_t* buf, size_t len,
                          bool gateAllow, size_t fwriteRet) {
  if (!buf || len == 0) return 0;
  if (!gateAllow) {
    s.app_tx_dropped_calls++;
    s.app_tx_dropped_bytes += (uint32_t)len;
    return len;
  }
  s.app_tx_calls++;
  s.app_tx_requested_bytes += (uint32_t)len;
  s.app_tx_accepted_bytes += (uint32_t)fwriteRet;
  return fwriteRet;
}

// 镜像 print(s) 的统计语义（fputs 返回值不是字节数：成功计请求字节，EOF 计 0）。
static size_t mirrorPrint(UsbDiagStats& s, const char* str, bool gateAllow, bool eof) {
  if (!str) return 0;
  size_t len = strlen(str);
  if (!gateAllow) {
    s.app_tx_dropped_calls++;
    s.app_tx_dropped_bytes += (uint32_t)len;
    return len;
  }
  s.app_tx_calls++;
  s.app_tx_requested_bytes += (uint32_t)len;
  if (!eof) s.app_tx_accepted_bytes += (uint32_t)len;
  return len;
}

// 镜像 serialReaderTask 的 RX 统计语义（n>0 / n==0 / n<0 三路）。
static void mirrorRxRead(UsbDiagStats& s, long n, uint32_t nowMs, int errNo) {
  s.rx_read_calls++;
  if (n > 0) {
    s.rx_bytes += (uint32_t)n;
    s.rx_last_byte_ms = nowMs;
    s.rx_zero_streak = 0;
  } else if (n < 0) {
    s.rx_error_count++;
    s.rx_last_errno = (uint32_t)errNo;
  } else {
    if (s.rx_zero_streak == 0) s.rx_zero_streak_start_ms = nowMs;
    s.rx_zero_count++;
    s.rx_zero_streak++;
  }
}

// 镜像 usbDiagNoteTx（固件同款：只在非门控、请求>0 时更新 LAST TX 与 NONEMPTY）。
static void mirrorNoteTx(UsbDiagStats& s, uint32_t requested, uint32_t accepted,
                         uint32_t nowMs) {
  if (requested == 0) return;
  s.app_tx_last_ms = nowMs;
  s.app_tx_nonempty_calls++;
  s.app_tx_nonempty_bytes += accepted;
}

// 镜像 bootDiagInit 的 RTC magic + 计数语义（固件同款：magic 不对从 1 重计；
// 只记一次，第二次调用不重复计；断电后 RTC 内存内容不定靠 magic 兜底；
// 固件用 RTC_NOINIT_ATTR 存计数/magic，跨复位保留——RTC_DATA_ATTR 只在深睡后保留）。
static void mirrorBootInit(uint32_t& magicRtc, uint32_t& countRtc,
                           uint32_t& count, bool& done) {
  if (done) return;
  done = true;
  if (magicRtc != 0xB007D1A6u) {
    magicRtc = 0xB007D1A6u;
    countRtc = 0;
  }
  countRtc++;
  count = countRtc;
}

// 镜像复位原因短名映射（固件同款：esp_reset_reason_t → ≤9 字短名）。
// 枚举值按 IDF 6.1 esp_system.h 顺序：0=UNKNOWN 1=POWERON 2=EXT 3=SW 4=PANIC
// 5=INT_WDT 6=TASK_WDT 7=WDT 8=DEEPSLEEP 9=BROWNOUT 10=SDIO 11=USB 12=JTAG
// 13=EFUSE 14=PWR_GLITCH 15=CPU_LOCKUP。
static const char* mirrorResetReasonName(int reason) {
  switch (reason) {
    case 0: return "UNKNOWN";
    case 1: return "PWRON";
    case 2: return "EXT";
    case 3: return "SW";
    case 4: return "PANIC";
    case 5: return "INTWDT";
    case 6: return "TSKWDT";
    case 7: return "WDT";
    case 8: return "SLEEP";
    case 9: return "BROWNOUT";
    case 10: return "SDIO";
    case 11: return "USB";
    case 12: return "JTAG";
    case 13: return "EFUSE";
    case 14: return "PWRGLITCH";
    case 15: return "LOCKUP";
    default: return "?";
  }
}

// 镜像异常判定（固件同款：只有干净上电 POWERON=1 不异常）。
static bool mirrorResetReasonAbnormal(int reason) { return reason != 1; }

// 镜像 rxParserFeed 的解析统计语义（每字节计 parsed；SHOT 路计 shot；成行入队计 cmd）。
static void mirrorParseByte(UsbDiagStats& s, bool toShot) {
  s.rx_parsed_bytes++;
  if (toShot) s.rx_shot_bytes++;
}
static void mirrorCmdLineQueued(UsbDiagStats& s, bool queued) {
  if (queued) s.rx_cmd_lines++;
}

// GPT 第五节判决表镜像：输入各层“复现前后是否增长”，输出定位结论。
// 层：0=app 请求 1=fwrite 返回 2=console_buf 3=flush 4=IN 提交 5=IN 完成 6=主机收到。
// 返回：定位字符串；n/a 层（本工程为 2/4/5）不可据以定位，须返回 "need-more-evidence"。
static const char* classifyStall(bool appReq, bool fwriteRet, bool consoleBuf,
                                 bool flush, bool inSubmit, bool inComplete,
                                 bool hostRx, bool consoleBufNa,
                                 bool inSubmitNa, bool inCompleteNa) {
  if (appReq && !fwriteRet) return "fwrite-blocked";
  if (fwriteRet && !consoleBuf) {
    if (consoleBufNa) return "need-more-evidence";
    return "vfs-console-chain";
  }
  if (consoleBuf && !flush) return "buffer-flush-trigger";
  if (flush && !inSubmit) {
    if (inSubmitNa) return "need-more-evidence";
    return "cdc-tx-submit-path";
  }
  if (inSubmit && !inComplete) {
    if (inCompleteNa) return "need-more-evidence";
    return "endpoint-interrupt-complete";
  }
  if (inComplete && !hostRx) return "host-driver-read-path";
  if (!appReq) return "no-app-tx";
  return "no-stall-or-unknown";
}

int main(int argc, char** argv) {
  std::string gaugeDir = argc > 1 ? argv[1] : "../main/boards/es3n28p-gauge/gauge";
  std::string boardDir = argc > 2 ? argv[2] : "../main/boards/es3n28p-gauge";

  // ================= 镜像 A：TX 请求/接受分离 =================
  {
    UsbDiagStats s;
    uint8_t buf[512] = {0};
    // 正常写 512 字节，fwrite 全收。
    mirrorWrite(s, buf, 512, true, 512);
    CHECK(s.app_tx_calls == 1, "A1: write counts one call");
    CHECK(s.app_tx_requested_bytes == 512, "A1: requested 512");
    CHECK(s.app_tx_accepted_bytes == 512, "A1: accepted 512");
    CHECK(s.app_tx_requested_bytes - s.app_tx_accepted_bytes == 0, "A1: gap 0");
    // fwrite 短收（假设只收 100）：gap 应为 412，定位到 fwrite 层。
    mirrorWrite(s, buf, 512, true, 100);
    CHECK(s.app_tx_requested_bytes == 1024, "A2: requested accumulates");
    CHECK(s.app_tx_accepted_bytes == 612, "A2: accepted accumulates");
    CHECK(s.app_tx_requested_bytes - s.app_tx_accepted_bytes == 412,
          "A2: gap 412 points at fwrite layer");
    // 门控丢弃：requested/accepted 不动，dropped 单计。
    mirrorWrite(s, buf, 512, false, 0);
    CHECK(s.app_tx_requested_bytes == 1024, "A3: gate drop does not touch requested");
    CHECK(s.app_tx_accepted_bytes == 612, "A3: gate drop does not touch accepted");
    CHECK(s.app_tx_dropped_calls == 1, "A3: dropped call counted");
    CHECK(s.app_tx_dropped_bytes == 512, "A3: dropped bytes counted");
    // 空写不计。
    mirrorWrite(s, buf, 0, true, 0);
    mirrorWrite(s, nullptr, 10, true, 0);
    CHECK(s.app_tx_calls == 2, "A4: empty/null write not counted");
  }

  // ================= 镜像 B：print/println 的 fputs 语义 =================
  {
    UsbDiagStats s;
    mirrorPrint(s, "HELP", true, false);
    CHECK(s.app_tx_requested_bytes == 4, "B1: print requested strlen");
    CHECK(s.app_tx_accepted_bytes == 4, "B1: print accepted strlen on success");
    // EOF：accepted 不增长，requested 增长（差值即 stdio 失败信号）。
    mirrorPrint(s, "HELLO", true, true);
    CHECK(s.app_tx_requested_bytes == 9, "B2: print requested grows on EOF");
    CHECK(s.app_tx_accepted_bytes == 4, "B2: print accepted frozen on EOF");
    CHECK(s.app_tx_requested_bytes - s.app_tx_accepted_bytes == 5,
          "B2: gap 5 signals stdio failure");
    // 门控丢弃 print：dropped 单计。
    mirrorPrint(s, "ABC", false, false);
    CHECK(s.app_tx_dropped_bytes == 3, "B3: print gate drop counted");
    CHECK(s.app_tx_requested_bytes == 9, "B3: print gate drop does not touch requested");
  }

  // ================= 镜像 C：RX 零读 streak =================
  {
    UsbDiagStats s;
    mirrorRxRead(s, 5, 1000, 0);   // 收到 5 字节
    CHECK(s.rx_bytes == 5, "C1: rx bytes counted");
    CHECK(s.rx_last_byte_ms == 1000, "C1: last byte ms recorded");
    CHECK(s.rx_zero_streak == 0, "C1: streak zero after bytes");
    mirrorRxRead(s, 0, 2000, 0);   // 第 1 个 0
    mirrorRxRead(s, 0, 2010, 0);   // 第 2 个 0
    CHECK(s.rx_zero_count == 2, "C2: zero count accumulates");
    CHECK(s.rx_zero_streak == 2, "C2: streak accumulates");
    CHECK(s.rx_zero_streak_start_ms == 2000, "C2: streak start is first zero");
    mirrorRxRead(s, 3, 3000, 0);   // 又收到字节，streak 清零
    CHECK(s.rx_zero_streak == 0, "C3: streak resets on bytes");
    CHECK(s.rx_zero_count == 2, "C3: zero count keeps history");
    CHECK(s.rx_last_byte_ms == 3000, "C3: last byte ms updated");
    mirrorRxRead(s, -1, 4000, 11);  // 读错，errno 11
    CHECK(s.rx_error_count == 1, "C4: error counted");
    CHECK(s.rx_last_errno == 11, "C4: errno recorded");
    // 连续 0 的时长 = now - streak_start（USBSTAT 同款算式）。
    mirrorRxRead(s, 0, 5000, 0);
    uint32_t streakMs = 6000 - s.rx_zero_streak_start_ms;
    CHECK(streakMs == 1000, "C5: zero streak duration = now - start");
  }

  // ================= 镜像 D：解析计数 =================
  {
    UsbDiagStats s;
    // "HELP\n" 5 字节：4 字节进命令航 + '\n' 成行入队。
    mirrorParseByte(s, false);
    mirrorParseByte(s, false);
    mirrorParseByte(s, false);
    mirrorParseByte(s, false);
    mirrorParseByte(s, false);
    mirrorCmdLineQueued(s, true);
    CHECK(s.rx_parsed_bytes == 5, "D1: parsed bytes counted");
    CHECK(s.rx_cmd_lines == 1, "D1: completed line counted");
    CHECK(s.rx_shot_bytes == 0, "D1: no shot bytes in normal mode");
    // 传输期 3 字节进 SHOT 解析。
    mirrorParseByte(s, true);
    mirrorParseByte(s, true);
    mirrorParseByte(s, true);
    CHECK(s.rx_parsed_bytes == 8, "D2: parsed bytes accumulate");
    CHECK(s.rx_shot_bytes == 3, "D2: shot bytes counted separately");
    // 队列满丢弃的行不计 cmd_lines。
    mirrorCmdLineQueued(s, false);
    CHECK(s.rx_cmd_lines == 1, "D3: dropped line not counted");
  }

  // ================= 镜像 E：探针格式 =================
  {
    char line[64];
    snprintf(line, sizeof(line), "USBPROBE,seq=%04lu,ms=%lu",
             (unsigned long)12, (unsigned long)12345678);
    CHECK(strcmp(line, "USBPROBE,seq=0012,ms=12345678") == 0,
          "E1: probe format matches GPT example");
    snprintf(line, sizeof(line), "USBPROBE,seq=%04lu,ms=%lu",
             (unsigned long)12345, (unsigned long)999);
    CHECK(strcmp(line, "USBPROBE,seq=12345,ms=999") == 0,
          "E2: probe seq beyond 4 digits not truncated");
    // 探针计数单调递增。
    UsbDiagStats s;
    s.usbprobe_sent++;
    s.usbprobe_last_ms = 12345678;
    CHECK(s.usbprobe_sent == 1, "E3: probe sent counted");
    CHECK(s.usbprobe_last_ms == 12345678, "E3: probe last ms recorded");
  }

  // ================= 镜像 F：GPT 第五节判决表 =================
  {
    const bool NA = true;   // 本工程 console_buf / IN 提交 / IN 完成均 n/a
    // 请求增长、fwrite 不增长 → fwrite 阻塞层（可直接定位，不依赖 n/a 层）。
    CHECK(strcmp(classifyStall(true, false, false, false, false, false, false,
                               NA, NA, NA),
                 "fwrite-blocked") == 0,
          "F1: requested grows, fwrite frozen -> fwrite-blocked");
    // fwrite 增长、console_buf 不增长，但 console_buf n/a → 证据不足。
    CHECK(strcmp(classifyStall(true, true, false, false, false, false, false,
                               NA, NA, NA),
                 "need-more-evidence") == 0,
          "F2: console_buf n/a -> need-more-evidence, never fabricate");
    // flush 增长、IN 提交不增长，但 IN 提交 n/a → 证据不足。
    CHECK(strcmp(classifyStall(true, true, true, true, false, false, false,
                               NA, NA, NA),
                 "need-more-evidence") == 0,
          "F3: in-submit n/a -> need-more-evidence");
    // IN 完成增长、主机收不到 → 主机侧（不依赖 n/a 层）。
    CHECK(strcmp(classifyStall(true, true, true, true, true, true, false,
                               NA, NA, NA),
                 "host-driver-read-path") == 0,
          "F4: IN complete grows, host silent -> host-driver-read-path");
    // 应用根本没发 → 不是 TX 停滞。
    CHECK(strcmp(classifyStall(false, false, false, false, false, false, false,
                               NA, NA, NA),
                 "no-app-tx") == 0,
          "F5: no app requests -> no-app-tx");
    // 全部增长且主机收到 → 无停滞。
    CHECK(strcmp(classifyStall(true, true, true, true, true, true, true,
                               NA, NA, NA),
                 "no-stall-or-unknown") == 0,
          "F6: all layers grow and host receives -> no stall");
    // 假设 console_buf 可测时：fwrite 增长、console_buf 不增长 → VFS/调用链。
    CHECK(strcmp(classifyStall(true, true, false, false, false, false, false,
                               false, NA, NA),
                 "vfs-console-chain") == 0,
          "F7: measurable console_buf frozen -> vfs-console-chain");
  }

  // ================= 镜像 G：R-03 LCD 诊断补丁——LAST TX / NONEMPTY 语义 =================
  {
    UsbDiagStats s;
    uint8_t buf512[512] = {0};
    // 非空写 512 字节：LAST TX 更新，NONEMPTY 计数。
    mirrorWrite(s, buf512, 512, true, 512);
    mirrorNoteTx(s, 512, 512, 1000);
    CHECK(s.app_tx_last_ms == 1000, "G1: last tx ms set on non-empty write");
    CHECK(s.app_tx_nonempty_calls == 1, "G1: nonempty call counted");
    CHECK(s.app_tx_nonempty_bytes == 512, "G1: nonempty bytes counted");
    // fwrite 短收：NONEMPTY 按接受字节计，不按请求字节计。
    mirrorWrite(s, buf512, 512, true, 100);
    mirrorNoteTx(s, 512, 100, 2000);
    CHECK(s.app_tx_last_ms == 2000, "G2: last tx ms advances on later write");
    CHECK(s.app_tx_nonempty_calls == 2, "G2: nonempty calls accumulate");
    CHECK(s.app_tx_nonempty_bytes == 612, "G2: nonempty bytes use accepted, not requested");
    // 空写（requested 0）：LAST TX 与 NONEMPTY 都不动。
    mirrorNoteTx(s, 0, 0, 3000);
    CHECK(s.app_tx_last_ms == 2000, "G3: empty write does not move last tx");
    CHECK(s.app_tx_nonempty_calls == 2, "G3: empty write not counted as nonempty");
    CHECK(s.app_tx_nonempty_bytes == 612, "G3: empty write adds no bytes");
    // 门控丢弃：不调 NoteTx，LAST TX 与 NONEMPTY 都不动。
    mirrorWrite(s, buf512, 512, false, 0);
    CHECK(s.app_tx_last_ms == 2000, "G4: gate drop does not move last tx");
    CHECK(s.app_tx_nonempty_calls == 2, "G4: gate drop not counted as nonempty");
    CHECK(s.app_tx_dropped_calls == 1, "G4: gate drop still counted separately");
    // print("") 空串：requested 0，不记 NONEMPTY。
    mirrorPrint(s, "", true, false);
    mirrorNoteTx(s, 0, 0, 4000);
    CHECK(s.app_tx_last_ms == 2000, "G5: empty print does not move last tx");
    CHECK(s.app_tx_nonempty_calls == 2, "G5: empty print not counted as nonempty");
    // println '\n'（1 字节）：是非空写，记。
    mirrorNoteTx(s, 1, 1, 5000);
    CHECK(s.app_tx_last_ms == 5000, "G6: newline counts as non-empty write");
    CHECK(s.app_tx_nonempty_calls == 3, "G6: newline counted once");
    CHECK(s.app_tx_nonempty_bytes == 613, "G6: newline adds 1 byte");
  }

  // ================= 镜像 H：诊断页三行 USB 行格式（行宽 ≤26 字） =================
  {
    char line[64];
    // 典型值：TX 行 24 字、NE 行 24 字、RX 行 26 字，均在 26 字上限内
    // （RX 行 26 字恰在上限；实际 fmtCount 会把 ≥10000 的数缩写成 K/M，
    // 真实行比字面量更短，留有余量；putLine 另有 26 字硬截断兜底）。
    snprintf(line, sizeof(line), "USB TX C%u A%uK D%u", 12345u, 12345u, 0u);
    CHECK(strlen(line) == 24 && strcmp(line, "USB TX C12345 A12345K D0") == 0,
          "H1: USB TX row format and width");
    snprintf(line, sizeof(line), "USB NE C%u B%uK W%u", 12345u, 12345u, 1u);
    CHECK(strlen(line) == 24 && strcmp(line, "USB NE C12345 B12345K W1") == 0,
          "H2: USB NE row format and width (with CANWRITE W1)");
    snprintf(line, sizeof(line), "USB RX B%uK T%s R%s", 12345u, "0.5s", "0.3s");
    CHECK(strlen(line) == 26 && strcmp(line, "USB RX B12345K T0.5s R0.3s") == 0,
          "H3: USB RX row format and width");
    // fmtAge t==0 显 "--"：从未写/从未收到时行内仍是 "--"，不编时间。
    snprintf(line, sizeof(line), "USB RX B%uK T%s R%s", 0u, "--", "--");
    CHECK(strcmp(line, "USB RX B0K T-- R--") == 0,
          "H4: never-written shows -- not fabricated time");
  }

  // ================= 镜像 I：R-03 第二版诊断补丁——启动计数 + 复位原因 =================
  {
    uint32_t magicRtc = 0, countRtc = 0xDEADBEEF, count = 0;
    bool done = false;
    // 全新上电（magic 不对、RTC 内容不定）：从 1 计。
    mirrorBootInit(magicRtc, countRtc, count, done);
    CHECK(magicRtc == 0xB007D1A6u, "I1: magic set on first boot");
    CHECK(countRtc == 1 && count == 1, "I1: fresh boot counts 1");
    // 第二次启动（magic 对、计数保留）：2；第三次：3。
    done = false;
    mirrorBootInit(magicRtc, countRtc, count, done);
    CHECK(count == 2, "I2: second boot counts 2");
    done = false;
    mirrorBootInit(magicRtc, countRtc, count, done);
    CHECK(count == 3, "I2: third boot counts 3");
    // 同一次启动内重复调 init：不重复计。
    mirrorBootInit(magicRtc, countRtc, count, done);
    CHECK(count == 3, "I3: double init in one boot does not double count");
    // 断电后 magic 被破坏：从 1 重计（不沿用垃圾值）。
    magicRtc = 0x12345678;
    countRtc = 0xABCDEF01;
    done = false;
    mirrorBootInit(magicRtc, countRtc, count, done);
    CHECK(count == 1, "I4: corrupted magic after power loss recounts from 1");
    // 短名映射：16 个原因全有短名，全部 ≤9 字；关键判据名正确。
    const char* names[16];
    for (int r = 0; r < 16; r++) {
      names[r] = mirrorResetReasonName(r);
      CHECK(strlen(names[r]) <= 9, "I5: reason short name fits 9 chars");
    }
    CHECK(strcmp(names[1], "PWRON") == 0, "I5: POWERON -> PWRON");
    CHECK(strcmp(names[11], "USB") == 0, "I5: USB reset -> USB (DTR branch key)");
    CHECK(strcmp(names[2], "EXT") == 0, "I5: EXT reset -> EXT (EN pin key)");
    CHECK(strcmp(names[6], "TSKWDT") == 0, "I5: TASK_WDT -> TSKWDT");
    CHECK(strcmp(names[9], "BROWNOUT") == 0, "I5: BROWNOUT kept full (8 chars)");
    CHECK(strcmp(names[14], "PWRGLITCH") == 0, "I5: PWR_GLITCH -> PWRGLITCH");
    CHECK(strcmp(mirrorResetReasonName(99), "?") == 0, "I5: out-of-range reason -> ?");
    // 异常判定：只有干净上电不异常。
    CHECK(!mirrorResetReasonAbnormal(1), "I6: POWERON is not abnormal");
    for (int r = 0; r < 16; r++) {
      if (r == 1) continue;
      CHECK(mirrorResetReasonAbnormal(r), "I6: non-poweron reason is abnormal");
    }
  }

  // ================= 镜像 J：诊断页启动行格式（行宽 ≤26 字） =================
  {
    char line[64];
    snprintf(line, sizeof(line), "BOOT %lu RST %s", (unsigned long)12, "PWRON");
    CHECK(strlen(line) == 17 && strcmp(line, "BOOT 12 RST PWRON") == 0,
          "J1: boot row format and width");
    // 最坏情况：5 位计数 + 最长短名 BROWNOUT(8 字) = 23 字。
    snprintf(line, sizeof(line), "BOOT %lu RST %s", (unsigned long)99999, "BROWNOUT");
    CHECK(strlen(line) == 23 && strcmp(line, "BOOT 99999 RST BROWNOUT") == 0,
          "J2: worst-case boot row is 23 chars, within 26");
    // 极限：7 位计数 + PWRGLITCH(9 字) = 26 字，恰在上限（putLine 另有硬截断兜底）。
    snprintf(line, sizeof(line), "BOOT %lu RST %s", (unsigned long)1234567, "PWRGLITCH");
    CHECK(strlen(line) == 26, "J3: extreme boot row is exactly 26 chars");
    // 未初始化（count 0，不应出现但显示安全）：不编造。
    snprintf(line, sizeof(line), "BOOT %lu RST %s", (unsigned long)0, "UNKNOWN");
    CHECK(strcmp(line, "BOOT 0 RST UNKNOWN") == 0,
          "J4: uninitialized count shows 0, not fabricated");
  }

  // ================= 源码落点断言 =================
  std::string arduinoH = readFile(boardDir + "/Arduino.h");
  std::string compatCc = readFile(boardDir + "/arduino_compat.cc");
  std::string mainCpp = readFile(gaugeDir + "/main.cpp");
  CHECK(!arduinoH.empty(), "src: Arduino.h readable");
  CHECK(!compatCc.empty(), "src: arduino_compat.cc readable");
  CHECK(!mainCpp.empty(), "src: gauge/main.cpp readable");

  // 统计结构与原子保护（Arduino.h）。
  CHECK(contains(arduinoH, "struct UsbDiagStats"), "src H: UsbDiagStats struct exists");
  CHECK(contains(arduinoH, "app_tx_calls"), "src H: app_tx_calls field");
  CHECK(contains(arduinoH, "app_tx_requested_bytes"), "src H: app_tx_requested_bytes field");
  CHECK(contains(arduinoH, "app_tx_accepted_bytes"), "src H: app_tx_accepted_bytes field");
  CHECK(contains(arduinoH, "app_tx_dropped_calls"), "src H: dropped calls field");
  CHECK(contains(arduinoH, "rx_zero_streak"), "src H: rx_zero_streak field");
  CHECK(contains(arduinoH, "rx_last_errno"), "src H: rx_last_errno field");
  CHECK(contains(arduinoH, "rx_parsed_bytes"), "src H: rx_parsed_bytes field");
  CHECK(contains(arduinoH, "rx_cmd_lines"), "src H: rx_cmd_lines field");
  CHECK(contains(arduinoH, "usbprobe_sent"), "src H: usbprobe_sent field");
  CHECK(contains(arduinoH, "app_tx_last_ms"), "src H: app_tx_last_ms field (LCD diag patch)");
  CHECK(contains(arduinoH, "app_tx_nonempty_calls"), "src H: app_tx_nonempty_calls field");
  CHECK(contains(arduinoH, "app_tx_nonempty_bytes"), "src H: app_tx_nonempty_bytes field");
  CHECK(contains(arduinoH, "extern UsbDiagStats g_usbDiagStats"),
        "src H: g_usbDiagStats extern");
  CHECK(contains(arduinoH, "__atomic_add_fetch"), "src H: atomic add for multi-task writes");
  CHECK(contains(arduinoH, "__atomic_load_n"), "src H: atomic load for snapshot reads");
  CHECK(contains(arduinoH, "void usbDiagSnapshot(UsbDiagStats* out)"),
        "src H: usbDiagSnapshot declared");
  CHECK(contains(arduinoH, "R-03"), "src H: R-03 diag comment present");

  // 写路径与读任务统计（arduino_compat.cc）。
  CHECK(contains(compatCc, "UsbDiagStats g_usbDiagStats = {}"),
        "src CC: stats instance defined");
  CHECK(contains(compatCc, "void usbDiagSnapshot(UsbDiagStats* out)"),
        "src CC: usbDiagSnapshot defined");
  CHECK(contains(compatCc, "#include <errno.h>"), "src CC: errno.h for RX errno");
  CHECK(contains(compatCc, "rx_last_errno"), "src CC: RX errno recorded");
  CHECK(contains(compatCc, "rx_zero_streak_start_ms"), "src CC: zero streak start tracked");
  CHECK(contains(compatCc, "rx_last_byte_ms"), "src CC: last byte ms tracked");
  CHECK(countSub(compatCc, "usbDiagAdd(&g_usbDiagStats.app_tx_requested_bytes") >= 4,
        "src CC: requested counted on write/print/printf paths");
  CHECK(countSub(compatCc, "usbDiagAdd(&g_usbDiagStats.app_tx_accepted_bytes") >= 4,
        "src CC: accepted counted on write/print/printf paths");
  // King 58：门控丢弃由各输出方法各自计数（write x2、print、println x3、
  // printf，共 7 处）+ 快照 1 处；无统一提交入口。
  CHECK(countSub(compatCc, "app_tx_dropped_calls") >= 8,
        "src CC: gate drops counted per output method (7 sites + snapshot)");
  // King 58：TX 直写 stdio，无队列。print 用 fputs，printf 用 vprintf。
  CHECK(contains(compatCc, "fputs(s, stdout)"), "src CC: print writes via fputs (King 58 direct stdio)");
  CHECK(contains(compatCc, "vprintf(fmt, ap)"), "src CC: printf writes via vprintf (King 58 direct stdio)");

  // 解析统计与命令（main.cpp）。
  CHECK(contains(mainCpp, "usbDiagAdd(&g_usbDiagStats.rx_parsed_bytes, 1)"),
        "src MAIN: rxParserFeed counts parsed bytes");
  CHECK(contains(mainCpp, "usbDiagAdd(&g_usbDiagStats.rx_shot_bytes, 1)"),
        "src MAIN: rxParserFeed counts shot bytes");
  CHECK(contains(mainCpp, "usbDiagAdd(&g_usbDiagStats.rx_cmd_lines, 1)"),
        "src MAIN: rxParserFeed counts queued command lines");
  CHECK(contains(mainCpp, "doUsbProbe"), "src MAIN: doUsbProbe exists");
  CHECK(contains(mainCpp, "doUsbStat"), "src MAIN: doUsbStat exists");
  CHECK(contains(mainCpp, "USBPROBE,seq=%04lu,ms=%lu"),
        "src MAIN: probe format matches GPT example");
  CHECK(contains(mainCpp, "\"USBPROBE\""), "src MAIN: USBPROBE dispatch exists");
  CHECK(contains(mainCpp, "\"USBSTAT\""), "src MAIN: USBSTAT dispatch exists");
  CHECK(contains(mainCpp, "[CMD] USBPROBE"), "src MAIN: USBPROBE in HELP");
  CHECK(contains(mainCpp, "[CMD] USBSTAT"), "src MAIN: USBSTAT in HELP");
  CHECK(contains(mainCpp, "usbDiagSnapshot(&s)"), "src MAIN: USBSTAT uses snapshot");
  CHECK(contains(mainCpp, "tx_avail_now"), "src MAIN: USBSTAT samples tx avail bool");
  // King 58：USBSTAT 三层如实标 n/a（VFS / Console 缓冲 / IN 提交完成），不伪造。
  CHECK(contains(mainCpp, "vfs_cdcacm_write: n/a (IDF"),
        "src MAIN: VFS layer honestly n/a (King 58)");
  CHECK(contains(mainCpp, "console_buf_accepted: n/a"),
        "src MAIN: Console buffer layer honestly n/a (King 58)");
  CHECK(contains(mainCpp, "n/a (ROM CDC"), "src MAIN: IN submit/complete marked n/a honestly");
  // King 58：SHOT 路径 4 处 fflush(stdout)（BEGIN 1 + 每块 1 + END 1，
  // main.cpp :538/:619/:633/:682），每处各计 1 次 tx_flush_calls。
  CHECK(countSub(mainCpp, "usbDiagAdd(&g_usbDiagStats.tx_flush_calls, 1)") == 4,
        "src MAIN: flush counter counted at 4 SHOT fflush sites (King 58)");
  CHECK(countSub(mainCpp, "fflush(stdout);") == 4,
        "src MAIN: 4 fflush(stdout) sites in SHOT path (King 58)");

  // King 58：TX 直写 stdio，无队列、无 worker、无屏障、无 shotGateBegin/End
  // 辅助函数。以下断言钉住这一结构：直写点只有 write/print/printf 的
  // fwrite/fputs/vprintf；v1/v2 的 TxQueueStats/serialTxSubmit/worker/
  // barrier 均不存在。
  CHECK(contains(compatCc, "fwrite(buf, 1, len, stdout)"),
        "src CC: write(buf) calls fwrite directly (King 58)");
  CHECK(contains(compatCc, "fwrite(&b, 1, 1, stdout)"),
        "src CC: write(u8) calls fwrite directly (King 58)");
  CHECK(!contains(arduinoH, "struct TxQueueStats"), "src H: no TxQueueStats (King 58)");
  CHECK(!contains(arduinoH, "serialTxSubmit"), "src H: no serialTxSubmit (King 58)");
  CHECK(!contains(arduinoH, "serialTxSubmitBarrier"), "src H: no serialTxSubmitBarrier (King 58)");
  CHECK(!contains(compatCc, "usbTxWorkerTask"), "src CC: no usbTxWorkerTask (King 58)");
  CHECK(!contains(compatCc, "serialTxSubmit"), "src CC: no serialTxSubmit (King 58)");
  CHECK(!contains(mainCpp, "serialTxSubmitBarrier"), "src MAIN: no barrier at SHOT end (King 58)");
  CHECK(!contains(mainCpp, "shotGateBegin"), "src MAIN: no shotGateBegin helper (King 58)");
  CHECK(!contains(mainCpp, "shotGateEnd"), "src MAIN: no shotGateEnd helper (King 58)");
  CHECK(!contains(mainCpp, "[USBSTAT] txq: "), "src MAIN: no txq block in USBSTAT (King 58)");
  CHECK(!contains(mainCpp, "[USBSTAT] txworker: "), "src MAIN: no txworker block in USBSTAT (King 58)");
  CHECK(!contains(mainCpp, "[USBSTAT] barrier: "), "src MAIN: no barrier block in USBSTAT (King 58)");

  // 禁止项（GPT 第七节 + 本轮只观测）：不改底层、不伪造、不动 SHOT/LCD/TWAI/SPI。
  CHECK(!contains(mainCpp, "tud_cdc_"), "src NEG: no TinyUSB API in main.cpp");
  CHECK(!contains(compatCc, "tud_cdc_"), "src NEG: no TinyUSB API in arduino_compat.cc");
  CHECK(contains(mainCpp, "SHOT_VERSION 3"), "src NEG: SHOT v3 untouched");
  CHECK(contains(mainCpp, "tx_avail_now=%d"),
        "src MAIN: USBSTAT prints tx avail as 0/1 bool, never as byte count");
  CHECK(contains(mainCpp, "Serial.canWriteNow() ? 1 : 0"),
        "src MAIN: USBSTAT samples canWriteNow() bool (not a byte count)");
  CHECK(contains(compatCc, "esp_usb_console_write_available()"),
        "src CC: canWriteNow still only exposes bool (unchanged semantics)");
  // R-03 LCD 诊断补丁：usbDiagNoteTx 与快照新字段（只加计数，不改写路径）。
  CHECK(contains(compatCc, "usbDiagNoteTx"),
        "src CC: usbDiagNoteTx helper exists");
  CHECK(contains(compatCc, "out->app_tx_last_ms = usbDiagGet(&g_usbDiagStats.app_tx_last_ms)"),
        "src CC: snapshot copies app_tx_last_ms");
  CHECK(contains(compatCc, "out->app_tx_nonempty_calls = usbDiagGet(&g_usbDiagStats.app_tx_nonempty_calls)"),
        "src CC: snapshot copies app_tx_nonempty_calls");
  CHECK(contains(compatCc, "out->app_tx_nonempty_bytes = usbDiagGet(&g_usbDiagStats.app_tx_nonempty_bytes)"),
        "src CC: snapshot copies app_tx_nonempty_bytes");
  CHECK(countSub(compatCc, "usbDiagNoteTx(") >= 8,
        "src CC: NoteTx called at helper def + 7 stdio sites (write x2, print, println x3, printf)");
  CHECK(countSub(compatCc, "fflush(stdout)") == 0,
        "src CC: no fflush in compat layer (4 SHOT sites live in main.cpp, asserted above)");

  // 诊断页三行 USB 行（diagpage.cpp）：只读显示，不改其他 33 行与六区结构。
  std::string diagCpp = readFile(gaugeDir + "/diagpage.cpp");
  std::string diagH = readFile(gaugeDir + "/diagpage.h");
  std::string uiCpp = readFile(gaugeDir + "/ui.cpp");
  CHECK(!diagCpp.empty(), "src DIAG: diagpage.cpp readable");
  CHECK(!diagH.empty(), "src DIAG: diagpage.h readable");
  CHECK(!uiCpp.empty(), "src DIAG: ui.cpp readable");
  CHECK(contains(diagCpp, "SRC_USB_TX"), "src DIAG: SRC_USB_TX exists");
  CHECK(contains(diagCpp, "SRC_USB_NE"), "src DIAG: SRC_USB_NE exists");
  CHECK(contains(diagCpp, "SRC_USB_RX"), "src DIAG: SRC_USB_RX exists");
  CHECK(contains(diagCpp, "\"USB TX C%s A%s D%s\""), "src DIAG: USB TX row format");
  CHECK(contains(diagCpp, "\"USB NE C%s B%s W%u\""), "src DIAG: USB NE row format (with CANWRITE)");
  CHECK(contains(diagCpp, "Serial.canWriteNow() ? 1 : 0"), "src DIAG: CANWRITE sampled read-only");
  CHECK(contains(diagCpp, "\"USB RX B%s T%s R%s\""), "src DIAG: USB RX row format");
  CHECK(contains(diagCpp, "usbDiagSnapshot(&s)"), "src DIAG: rows read snapshot (read-only)");
  CHECK(!contains(diagCpp, "{0, SRC_NA, 0, \"ERR N/A Q N/A BELT BIT N/A\""),
        "src DIAG: A6 placeholder row replaced by USB TX row (documented)");
  CHECK(!contains(diagCpp, "{1, SRC_NA, 0, \"FALLBACK brk/lamp/esp N/A\""),
        "src DIAG: B6 placeholder row replaced by USB NE row (documented)");
  CHECK(!contains(diagCpp, "{5, SRC_NA, 0, \"TASK ERR ENG FS PERF N/A\""),
        "src DIAG: F6 placeholder row replaced by USB RX row (documented)");
  CHECK(!contains(diagCpp, "{2, SRC_NA, 0, \"FAIL SEG UDS RAW RX SW N/A\""),
        "src DIAG: C6 placeholder row replaced by SYS_BOOT row (documented)");
  CHECK(contains(diagCpp, "SRC_SYS_BOOT"), "src DIAG: SRC_SYS_BOOT exists");
  CHECK(contains(diagCpp, "\"BOOT %lu RST %s\""), "src DIAG: boot row format");
  CHECK(contains(diagCpp, "bootDiagCount()"), "src DIAG: boot row reads boot count");
  CHECK(contains(diagCpp, "bootDiagResetReasonName()"), "src DIAG: boot row reads reason name");
  CHECK(contains(diagCpp, "bootDiagResetReasonAbnormal()"), "src DIAG: boot row status uses abnormal flag");
  CHECK(contains(diagCpp, "R-03 第二版诊断补丁"), "src DIAG: second patch documented in header");

  // R-03 第二版诊断补丁：启动记录（Arduino.h 声明 + arduino_compat.cc 实现 +
  // main.cpp 在 gaugeTaskSetup 开头调用 + 启动打印）。
  CHECK(contains(arduinoH, "void bootDiagInit();"), "src H: bootDiagInit declared");
  CHECK(contains(arduinoH, "uint32_t bootDiagCount();"), "src H: bootDiagCount declared");
  CHECK(contains(arduinoH, "const char* bootDiagResetReasonName();"),
        "src H: bootDiagResetReasonName declared");
  CHECK(contains(arduinoH, "bool bootDiagResetReasonAbnormal();"),
        "src H: bootDiagResetReasonAbnormal declared");
  CHECK(contains(compatCc, "RTC_NOINIT_ATTR"), "src CC: boot count lives in RTC noinit memory (survives reset)");
  CHECK(!contains(compatCc, "RTC_DATA_ATTR static uint32_t s_boot"), "src CC: RTC_DATA_ATTR not used for boot count vars (only survives deep sleep)");
  CHECK(contains(compatCc, "BOOT_DIAG_MAGIC"), "src CC: boot magic guards power-loss garbage");
  CHECK(contains(compatCc, "esp_reset_reason()"), "src CC: reset reason read at boot");
  CHECK(contains(compatCc, "s_bootCountRtc++"), "src CC: boot count increments once per boot");
  CHECK(contains(compatCc, "void bootDiagInit()"), "src CC: bootDiagInit defined");
  CHECK(contains(compatCc, "ESP_RST_USB"), "src CC: USB reset reason mapped (DTR branch key)");
  CHECK(contains(compatCc, "ESP_RST_EXT"), "src CC: EXT reset reason mapped (EN pin key)");
  CHECK(contains(compatCc, "\"PWRGLITCH\""), "src CC: PWR_GLITCH short name present");
  CHECK(contains(compatCc, "\"BROWNOUT\""), "src CC: BROWNOUT short name present");
  CHECK(contains(compatCc, "#include <esp_attr.h>"), "src CC: esp_attr.h for RTC_NOINIT_ATTR");
  CHECK(contains(mainCpp, "bootDiagInit();"), "src MAIN: bootDiagInit called in gaugeTaskSetup");
  CHECK(contains(mainCpp, "[BOOT] #%lu RST %s"), "src MAIN: boot reason printed at startup");
  CHECK(countSub(mainCpp, "bootDiagInit();") == 1,
        "src MAIN: bootDiagInit called exactly once (no double count)");
  CHECK(contains(diagCpp, "\"N/A\""), "src DIAG: other N/A placeholders still present");

  // 药丸残留修复 (2026-12-08, 报告 29): 药丸过期除标脏 F 区第 5、6 行外,
  // 补标脏 E 区第 5、6 行 (行号 29、30; 2026-12-11 诊断追加 A 区加两行后顺延),
  // 并直接恢复行擦覆盖不到的列间缝与底边。
  // (a) 行重绘先整行擦底再画字 (背景完整恢复, 非只画文字)。
  // 2026-12-11 诊断追加: 行擦高按区取 (A 区 8px、其余 9px), 见 diagRowPitch。
  CHECK(contains(diagCpp, "tft.fillRect(x0 + 2, y, 156, diagRowPitch(sec), C_BG);"),
        "src PILL: tick redraw erases full row rect before text (bg restored)");
  // (b) ui.cpp 药丸过期处: 补 E 区 29、30 行 + 调缝隙恢复 (告别期间不画)。
  CHECK(contains(uiCpp, "diagInvalidateRows(29, 2)"),
        "src PILL: pill expiry also invalidates E rows 29-30");
  CHECK(contains(uiCpp, "diagRestorePillSeam(s_restorePillX, s_pillY, s_restorePillW, s_pillH)"),
        "src PILL: pill expiry calls diagRestorePillSeam with pill rect");
  CHECK(contains(uiCpp, "if (!s_farewell) diagRestorePillSeam("),
        "src PILL: seam restore skipped during farewell (full redraw covers it)");
  CHECK(contains(uiCpp, "s_pillX = x; s_pillW = w; s_pillY = y; s_pillH = 16;"),
        "src PILL: drawPagePill records pill y/h alongside x/w");
  // (c) diagpage 实现: 缝隙几何 (列间缝 158..161、底边止于末行带 235、E/F 边线 159/160)。
  CHECK(contains(diagH, "void diagRestorePillSeam(int pillX, int pillY, int pillW, int pillH);"),
        "src PILL: diagRestorePillSeam declared in diagpage.h");
  CHECK(contains(diagCpp, "void diagRestorePillSeam(int pillX, int pillY, int pillW, int pillH)"),
        "src PILL: diagRestorePillSeam defined in diagpage.cpp");
  CHECK(contains(diagCpp, "const int kSeamX0 = 158;"),
        "src PILL: seam left edge 158 (E row erase ends at 157)");
  CHECK(contains(diagCpp, "const int kSeamX1 = 162;"),
        "src PILL: seam right edge 162 (F row erase starts at 162)");
  CHECK(contains(diagCpp, "const int kRowEraseBot = 235;"),
        "src PILL: row erase bottom 235 (last row y=226 + 9)");
  CHECK(contains(diagCpp, "tft.fillRect(kSeamX0, pillY, kSeamX1 - kSeamX0, pillH, C_BG);"),
        "src PILL: seam column restored to C_BG over full pill height");
  CHECK(contains(diagCpp, "tft.fillRect(kEdgeL, pillY, 1, pillH, C_EDGE);"),
        "src PILL: E section right edge (x=159) repainted");
  CHECK(contains(diagCpp, "tft.fillRect(kEdgeR, pillY, 1, pillH, C_EDGE);"),
        "src PILL: F section left edge (x=160) repainted");
  CHECK(contains(diagCpp, "tft.fillRect(pillX, kRowEraseBot, kSeamX0 - pillX, pillY1 - kRowEraseBot, C_BG);"),
        "src PILL: pill bottom edge restored left of seam");
  CHECK(contains(diagCpp, "tft.fillRect(kSeamX1, kRowEraseBot, pillX1 - kSeamX1, pillY1 - kRowEraseBot, C_BG);"),
        "src PILL: pill bottom edge restored right of seam");

  printf("test_usb_diag: %d pass, %d fail\n", g_pass, g_fail);
  return g_fail ? 1 : 0;
}

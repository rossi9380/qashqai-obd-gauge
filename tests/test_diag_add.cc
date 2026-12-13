// ============================================================
// 诊断追加主机测试 (2026-12-11 实车 07:00 后)
// 任务: (a) 诊断页 A 区加 0x41F 收听状态 + 挡位 + 原始 2 字节;
//       (b) 0x454 原始帧 8 字节 (P2-24a 实现, 1Hz 刷新) + 0x41F 原始字节;
//       (c) MIL (Mode 01 PID 0x01 bit7) 追加到诊断页 DTC 行;
//       (d) 六宫格页 "15:41" 定性: 居中是运行时间 MM:SS (obdPidValid 门控),
//           左侧才是 GPS 时钟 (drawGpsTime, gpsTimeValid 门控)——
//           代码本就正确, 本测试锁定该结论, 防止后人误把运行时间按 GPS 门控。
// 测: 镜像格式化逻辑 (41F 行 / RAW 1Hz 门控 / MIL 后缀 26 字规则) +
//     真实源码检查 (防镜像漂移) + 行号/行距几何断言。
// 用法: g++ -std=c++17 test_diag_add.cc -o test_diag_add
//       ./test_diag_add [gauge 源码目录]
// ============================================================
#include <cstdio>
#include <cstdint>
#include <cstring>
#include <cstdlib>
#include <fstream>
#include <sstream>
#include <string>

static int g_pass = 0, g_fail = 0;
#define CHECK(cond, msg) do { \
  if (cond) { g_pass++; } \
  else { g_fail++; printf("FAIL: %s (line %d)\n", msg, __LINE__); } \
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

// ---- 镜像 fmtAge (diagpage.cpp 原样) ----
static void fmtAge(uint32_t t, uint32_t now, char* buf, size_t n) {
  if (t == 0) { snprintf(buf, n, "--"); return; }
  uint32_t ageMs = now - t;
  if (ageMs < 10000) {
    snprintf(buf, n, "%lu.%lus", (unsigned long)(ageMs / 1000),
             (unsigned long)((ageMs % 1000) / 100));
  } else {
    uint32_t s = ageMs / 1000;
    if (s < 100000) snprintf(buf, n, "%lus", (unsigned long)s);
    else if (s / 60 < 100000) snprintf(buf, n, "%lum", (unsigned long)(s / 60));
    else snprintf(buf, n, "%luh", (unsigned long)(s / 3600));
  }
}

// ---- 镜像 canbusGearStr (canbus.cpp 原样) ----
static const char* gearStr(int8_t g) {
  switch (g) {
    case 1: return "P";
    case 2: return "R";
    case 3: return "N";
    case 4: return "D";
    case 6: return "L";
    default: return "--";
  }
}

// ---- 镜像 0x41F 挡位解码 (canbus.cpp 原样, 2026-12-11 实车标定) ----
// 挡位 = 第一字节 bits 3-5: (byte0>>3)&0x07。P2-11 门控: 只接受 1/2/3/4/6。
static int8_t gearDecode41F(uint8_t byte0) {
  return (int8_t)((byte0 >> 3) & 0x07);
}
static bool gearAccepted(int8_t g) {
  return g == 1 || g == 2 || g == 3 || g == 4 || g == 6;
}

// ---- 镜像 0x454 车门解码 (canbus.cpp 原样, 2026-12-11 实车标定) ----
// byte5 每 2 位一扇门 (01=关、10=开): bits7-6 左前、bits5-4 右前、
// bits3-2 左后、bits1-0 右后; byte6 bit7 尾门; byte4 bit7 任一门开。
struct DoorState { bool door[4]; bool boot; bool any; };
static DoorState doorDecode454(const uint8_t d[8]) {
  DoorState s;
  s.door[0] = (((d[5] >> 6) & 0x03) == 0x02);  // 左前
  s.door[1] = (((d[5] >> 4) & 0x03) == 0x02);  // 右前
  s.door[2] = (((d[5] >> 2) & 0x03) == 0x02);  // 左后
  s.door[3] = (((d[5] >> 0) & 0x03) == 0x02);  // 右后
  s.boot = ((d[6] >> 7) & 0x01) != 0;          // 尾门
  s.any = s.boot;
  for (int i = 0; i < 4; i++) if (s.door[i]) s.any = true;
  return s;
}
static bool doorAnyFromByte4(const uint8_t d[8]) {
  return ((d[4] >> 7) & 0x01) != 0;  // byte4 bit7: 任一门开 (总开关)
}

// ---- 镜像 MIL 门控 (obd.cpp obdMilOn + ui.cpp checkAlerts DTC 段 + vbpages 健康页) ----
// MIL 灯亮 = P_MIL 有效且值>0.5 (PID 0x01 byte A bit7)。
static bool milOn(bool milValid, float milVal) {
  return milValid && milVal > 0.5f;
}
// DTC 横幅 (cond 3) 只在 MIL 亮时弹: 新码锁存或读不全, 且 MIL 亮。
static bool dtcBanner(bool milValid, float milVal, bool latched, bool incomplete) {
  return milOn(milValid, milVal) && (latched || incomplete);
}
// 健康页 DTC 卡文字: MIL 亮且有码 -> "N 个故障"红; MIL 熄有码 -> "有存码"白;
// 无码 -> "无故障"白; 读失败/不全 -> "未知"琥珀。
static const char* healthDtcText(bool milValid, float milVal, bool readOk,
                                 bool incomplete, uint8_t count, char* buf, size_t n) {
  if (readOk && !incomplete) {
    if (count == 0) return "无故障";
    if (milOn(milValid, milVal)) {
      snprintf(buf, n, "%u 个故障", count);
      return buf;
    }
    return "有存码";
  }
  return "未知";
}

// ---- 镜像 41F 行 (diagpage.cpp SRC_CAN_41F 原样) ----
// live: "41F OK <age> <gear> <2 字节 hex>"; 曾听到但掉线: "41F TIMEOUT <age>";
// 从未听到: "41F --"。挡位与原始字节只在 live 时显示。
static void fmt41F(char* buf, size_t n, bool live, uint32_t t41F, uint32_t now,
                   int8_t gear, const uint8_t raw41F[2]) {
  char a[16];
  fmtAge(t41F, now, a, sizeof a);
  if (live) {
    snprintf(buf, n, "41F OK %s %s %02X%02X", a, gearStr(gear),
             raw41F[0], raw41F[1]);
  } else if (t41F != 0) {
    snprintf(buf, n, "41F TIMEOUT %s", a);
  } else {
    snprintf(buf, n, "41F --");
  }
}

// ---- 镜像 454 RAW 行 1Hz 门控 (diagpage.cpp SRC_CAN_RAW 原样) ----
struct Raw454Gate {
  uint8_t shown[8] = {0};
  uint32_t shownMs = 0;
  bool init = false;
  // 返回显示文本; st: 0=OFF(从未听到) 1=OK(live) 2=WARN(掉线, 显旧快照)。
  void resolve(char* buf, size_t n, const uint8_t raw[8], uint32_t t454,
               uint32_t now, bool live, int& st) {
    if (t454 == 0) {
      st = 0;
      snprintf(buf, n, "454 RAW --");
      init = false;
      return;
    }
    if (!init || (memcmp(raw, shown, 8) != 0 &&
                  (uint32_t)(now - shownMs) >= 1000)) {
      memcpy(shown, raw, 8);
      shownMs = now;
      init = true;
    }
    st = live ? 1 : 2;
    snprintf(buf, n, "454 RAW %02X%02X%02X%02X%02X%02X%02X%02X",
             shown[0], shown[1], shown[2], shown[3],
             shown[4], shown[5], shown[6], shown[7]);
  }
};

// ---- 镜像 MIL 后缀 (diagpage.cpp appendMilSuffix 原样) ----
// 完整形 " MIL ON"/" MIL OFF"/" MIL --"; 基行 + 完整形 >26 字时退紧凑形。
static void appendMilSuffix(char* buf, size_t n, bool milValid, bool milOn) {
  const char* full = nullptr;
  const char* compact = nullptr;
  if (milValid) {
    if (milOn) { full = " MIL ON"; compact = " M1"; }
    else { full = " MIL OFF"; compact = " M0"; }
  } else {
    full = " MIL --"; compact = " M?";
  }
  size_t len = strlen(buf);
  if (len + 1 >= n) return;
  if (len + strlen(full) <= 26) strncat(buf, full, n - len - 1);
  else strncat(buf, compact, n - len - 1);
}

int main(int argc, char** argv) {
  std::string dir = argc > 1 ? argv[1] : ".";
  char buf[64];

  // ---- 1. 41F 行格式 ----
  {
    uint8_t raw[2] = {0x01, 0x02};
    fmt41F(buf, sizeof buf, true, 9700, 10000, 4, raw);
    CHECK(strcmp(buf, "41F OK 0.3s D 0102") == 0, "41F live: OK + age + gear + raw");
    CHECK(strlen(buf) <= 26, "41F live fits 26 chars");
    fmt41F(buf, sizeof buf, true, 1000, 10000, 1, raw);
    CHECK(strcmp(buf, "41F OK 9.0s P 0102") == 0, "41F live gear P");
    fmt41F(buf, sizeof buf, true, 1000, 10000, 2, raw);
    CHECK(strstr(buf, " R ") != nullptr, "41F live gear R");
    fmt41F(buf, sizeof buf, true, 1000, 10000, 3, raw);
    CHECK(strstr(buf, " N ") != nullptr, "41F live gear N");
    fmt41F(buf, sizeof buf, true, 1000, 10000, 6, raw);
    CHECK(strstr(buf, " L ") != nullptr, "41F live gear L");
    uint8_t raw2[2] = {0xAB, 0xCD};
    fmt41F(buf, sizeof buf, true, 1000, 10000, 4, raw2);
    CHECK(strstr(buf, "ABCD") != nullptr, "41F raw bytes hex uppercase");
    // 掉线: 只显 TIMEOUT + age, 不显挡位与原始字节 (旧值不可信)。
    fmt41F(buf, sizeof buf, false, 5000, 10000, 4, raw);
    CHECK(strcmp(buf, "41F TIMEOUT 5.0s") == 0, "41F timeout hides gear/raw");
    CHECK(strstr(buf, "0102") == nullptr, "41F timeout has no raw bytes");
    // 从未听到。
    fmt41F(buf, sizeof buf, false, 0, 10000, -1, raw);
    CHECK(strcmp(buf, "41F --") == 0, "41F never heard shows --");
    // 未知挡位值 (非法值/未标定) 显 "--", 不编造。
    fmt41F(buf, sizeof buf, true, 9700, 10000, 5, raw);
    CHECK(strstr(buf, " -- ") != nullptr, "41F unknown gear shows --");
    // 长 age 仍在 26 字内。
    fmt41F(buf, sizeof buf, true, 0 + 1, 100000 + 1, 4, raw);
    CHECK(strlen(buf) <= 26, "41F long age fits 26 chars");
  }

  // ---- 1b. 41F 挡位解码 (2026-12-11 13:08 用户挂挡实测原始字节) ----
  // P 原始 0800、R 1000、N 1800、D 2000, 第二字节恒 00。
  // 旧 DBC `5|3@0+` (sigBE(d,5,3)) 在这四组上全解出 0, 故一直显 --。
  {
    struct Case { uint8_t b0; const char* want; };
    static const Case kCases[] = {
        {0x08, "P"}, {0x10, "R"}, {0x18, "N"}, {0x20, "D"},
    };
    for (auto& c : kCases) {
      int8_t g = gearDecode41F(c.b0);
      CHECK(gearAccepted(g), "41F decode: raw byte accepted");
      CHECK(strcmp(gearStr(g), c.want) == 0, "41F decode: raw byte -> gear");
    }
    // L 未实测: DBC 值 6 按此位号应为 0x30, 先按 6=L 写上, 待验。
    CHECK(strcmp(gearStr(gearDecode41F(0x30)), "L") == 0,
          "41F decode: 0x30 -> L (predicted, unverified)");
    // 无效值不更新挡位 (P2-11 门控): 0x00 -> 0, 0x28 -> 5, 均显 --。
    CHECK(!gearAccepted(gearDecode41F(0x00)), "41F decode: 0x00 -> 0 rejected");
    CHECK(!gearAccepted(gearDecode41F(0x28)), "41F decode: 0x28 -> 5 rejected");
    CHECK(strcmp(gearStr(gearDecode41F(0x00)), "--") == 0,
          "41F decode: invalid gear shows --");
    // 第二字节不参与解码 (恒 00, 但即使非 00 也不影响挡位)。
    CHECK(gearDecode41F(0x08) == 1, "41F decode: only byte0 matters");
  }

  // ---- 1c. 454 车门解码 (2026-12-11 13:12 用户逐门实测原始帧, 全关作基准) ----
  // 旧 DBC (OPEN: FL 45/FR 47/RL 43/RR 41, boot 55) 在全关帧上全解出 1, 车门提醒常亮误报。
  {
    struct Case {
      uint8_t raw[8];
      bool door[4];  // FL/FR/RL/RR
      bool boot;
    };
    static const Case kCases[] = {
        // 全关 EA C4 20 00 00 55 34 10
        {{0xEA, 0xC4, 0x20, 0x00, 0x00, 0x55, 0x34, 0x10},
         {false, false, false, false}, false},
        // 左前开 ..80 95..
        {{0xEA, 0xC4, 0x20, 0x00, 0x80, 0x95, 0x34, 0x10},
         {true, false, false, false}, false},
        // 右前开 ..80 65..
        {{0xEA, 0xC4, 0x20, 0x00, 0x80, 0x65, 0x34, 0x10},
         {false, true, false, false}, false},
        // 右后开 ..80 56..
        {{0xEA, 0xC4, 0x20, 0x00, 0x80, 0x56, 0x34, 0x10},
         {false, false, false, true}, false},
        // 左后开 ..80 59..
        {{0xEA, 0xC4, 0x20, 0x00, 0x80, 0x59, 0x34, 0x10},
         {false, false, true, false}, false},
        // 尾门开 ..80 55 B4..
        {{0xEA, 0xC4, 0x20, 0x00, 0x80, 0x55, 0xB4, 0x10},
         {false, false, false, false}, true},
    };
    for (auto& c : kCases) {
      DoorState s = doorDecode454(c.raw);
      for (int i = 0; i < 4; i++)
        CHECK(s.door[i] == c.door[i], "454 decode: per-door bit");
      CHECK(s.boot == c.boot, "454 decode: tailgate bit");
      // byte4 bit7 (任一门开总开关) 与五扇门开/关的或一致。
      CHECK(doorAnyFromByte4(c.raw) == s.any,
            "454 decode: byte4 bit7 matches any-door OR");
    }
    // 全关: 任一门开为 false (旧解码误报常亮); 任一门开时为 true。
    CHECK(!doorDecode454(kCases[0].raw).any, "454 decode: all closed -> any=false");
    CHECK(doorDecode454(kCases[1].raw).any, "454 decode: LF open -> any=true");
    CHECK(doorDecode454(kCases[5].raw).any, "454 decode: tailgate open -> any=true");
  }

  // ---- 1d. MIL 门控 (2026-12-11 fix3: 车仪表盘无故障灯, 板子却报 MIL ON/DTC 2 个) ----
  // 故障报警只按 PID 0x01 byte A bit7: MIL 位 0 不报横幅、不亮红字;
  // MIL 位 1 才报。DTC 计数仍按 Mode 03 (诊断页仍显示存码数)。
  {
    char hb[16];
    // MIL 熄 (位 0), 有 2 个存码: 不弹横幅, 健康页显"有存码"白字。
    CHECK(!dtcBanner(true, 0.0f, true, false),
          "MIL gate: MIL=0, latched new code -> no banner");
    CHECK(!dtcBanner(true, 0.0f, false, true),
          "MIL gate: MIL=0, incomplete read -> no banner");
    CHECK(strcmp(healthDtcText(true, 0.0f, true, false, 2, hb, sizeof hb),
                 "有存码") == 0,
          "MIL gate: MIL=0, 2 codes -> health '有存码'");
    // MIL 亮 (位 1), 有 2 个存码: 弹横幅, 健康页显"2 个故障"红字。
    CHECK(dtcBanner(true, 1.0f, true, false),
          "MIL gate: MIL=1, latched new code -> banner");
    CHECK(dtcBanner(true, 1.0f, false, true),
          "MIL gate: MIL=1, incomplete read -> banner");
    CHECK(strcmp(healthDtcText(true, 1.0f, true, false, 2, hb, sizeof hb),
                 "2 个故障") == 0,
          "MIL gate: MIL=1, 2 codes -> health '2 个故障'");
    // P_MIL 无效 (未读到/链路断开): 不报警 (不猜), 健康页仍显"有存码"。
    CHECK(!dtcBanner(false, 0.0f, true, false),
          "MIL gate: P_MIL invalid -> no banner");
    CHECK(strcmp(healthDtcText(false, 0.0f, true, false, 2, hb, sizeof hb),
                 "有存码") == 0,
          "MIL gate: P_MIL invalid, 2 codes -> health '有存码'");
    // 无码: 无论 MIL 如何都显"无故障", 不弹横幅。
    CHECK(strcmp(healthDtcText(true, 1.0f, true, false, 0, hb, sizeof hb),
                 "无故障") == 0,
          "MIL gate: 0 codes -> health '无故障'");
    CHECK(!dtcBanner(true, 1.0f, false, false),
          "MIL gate: MIL=1, no latch, complete -> no banner");
    // 读失败/不全: 健康页显"未知" (与 MIL 无关)。
    CHECK(strcmp(healthDtcText(true, 0.0f, false, false, 0, hb, sizeof hb),
                 "未知") == 0,
          "MIL gate: read failed -> health '未知'");
  }

  // ---- 2. 454 RAW 行 1Hz 门控 ----
  {
    Raw454Gate g;
    int st = -1;
    uint8_t r1[8] = {0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08};
    uint8_t r2[8] = {0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88};
    g.resolve(buf, sizeof buf, r1, 1000, 1000, true, st);
    CHECK(strcmp(buf, "454 RAW 0102030405060708") == 0, "454 RAW first frame shown");
    CHECK(strlen(buf) == 24 && strlen(buf) <= 26, "454 RAW fits 26 chars");
    CHECK(st == 1, "454 RAW live status OK");
    // 500ms 后字节变了: 门控未满 1 秒, 仍显旧快照。
    g.resolve(buf, sizeof buf, r2, 1500, 1500, true, st);
    CHECK(strcmp(buf, "454 RAW 0102030405060708") == 0,
          "454 RAW gate holds snapshot within 1s");
    // 1000ms 后字节变了: 更新快照。
    g.resolve(buf, sizeof buf, r2, 2000, 2000, true, st);
    CHECK(strcmp(buf, "454 RAW 1122334455667788") == 0,
          "454 RAW gate updates snapshot at 1s");
    // 同字节重复: 不刷新时间戳 (下次变帧仍按旧时间戳算 1 秒)。
    g.resolve(buf, sizeof buf, r2, 2500, 2500, true, st);
    CHECK(strcmp(buf, "454 RAW 1122334455667788") == 0,
          "454 RAW same bytes no refresh");
    // 掉线 (t454 被 canbusTick 清零): 立即回 "--", 不经 1 秒门控。
    g.resolve(buf, sizeof buf, r2, 0, 3000, false, st);
    CHECK(strcmp(buf, "454 RAW --") == 0, "454 RAW timeout returns -- immediately");
    CHECK(st == 0, "454 RAW never-heard status OFF");
    // 恢复后立即显新帧 (init 已清)。
    g.resolve(buf, sizeof buf, r2, 4000, 4000, true, st);
    CHECK(strcmp(buf, "454 RAW 1122334455667788") == 0,
          "454 RAW shows new frame immediately after recovery");
  }

  // ---- 3. MIL 后缀 26 字规则 ----
  {
    char b[64];
    snprintf(b, sizeof b, "DTC 2 P0461 OK 24s");
    appendMilSuffix(b, sizeof b, true, true);
    CHECK(strcmp(b, "DTC 2 P0461 OK 24s MIL ON") == 0, "MIL ON full suffix fits");
    CHECK(strlen(b) == 25 && strlen(b) <= 26, "MIL ON row fits 26 chars");
    snprintf(b, sizeof b, "DTC 2 P0461 OK 24s");
    appendMilSuffix(b, sizeof b, true, false);
    CHECK(strcmp(b, "DTC 2 P0461 OK 24s MIL OFF") == 0, "MIL OFF full suffix fits");
    CHECK(strlen(b) == 26, "MIL OFF row exactly 26 chars");
    snprintf(b, sizeof b, "DTC 2 P0461 OK 24s");
    appendMilSuffix(b, sizeof b, false, false);
    CHECK(strcmp(b, "DTC 2 P0461 OK 24s MIL --") == 0, "MIL unknown suffix fits");
    // 最坏基行 (INC + 长 age): 22 字 + 完整形 8 字 = 30 > 26, 退紧凑形。
    snprintf(b, sizeof b, "DTC 2 P0461 INC 99999s");
    CHECK(strlen(b) == 22, "worst DTC base is 22 chars");
    appendMilSuffix(b, sizeof b, true, false);
    CHECK(strcmp(b, "DTC 2 P0461 INC 99999s M0") == 0,
          "MIL compact suffix when full form overflows");
    CHECK(strlen(b) == 25, "MIL compact row fits 26 chars");
    snprintf(b, sizeof b, "DTC 0 NONE OK 24s");
    appendMilSuffix(b, sizeof b, true, true);
    CHECK(strcmp(b, "DTC 0 NONE OK 24s MIL ON") == 0, "MIL suffix on zero-DTC row");
    snprintf(b, sizeof b, "DTC -- READ FAIL");
    appendMilSuffix(b, sizeof b, false, false);
    CHECK(strcmp(b, "DTC -- READ FAIL MIL --") == 0, "MIL suffix on read-fail row");
  }

  // ---- 4. 真实源码检查 (防镜像漂移) ----
  std::string datah = readFile(dir + "/data.h");
  std::string obd = readFile(dir + "/obd.cpp");
  std::string obdH = readFile(dir + "/obd.h");
  std::string canbus = readFile(dir + "/canbus.cpp");
  std::string diag = readFile(dir + "/diagpage.cpp");
  std::string diagH = readFile(dir + "/diagpage.h");
  std::string ui = readFile(dir + "/ui.cpp");
  std::string vb = readFile(dir + "/vbpages.cpp");

  // (a) P_MIL: 追加在 PidIdx 末尾, 已有索引不动。
  CHECK(contains(datah, "P_RUNTIME, P_MIL,"), "data.h: P_MIL appended after P_RUNTIME");
  CHECK(contains(datah, "PID_N  // 23"), "data.h: PID_N is 23");
  // (a) raw 快照字段。
  CHECK(contains(datah, "uint8_t raw454[8] = {0};"), "data.h: raw454 snapshot field");
  CHECK(contains(datah, "uint8_t raw41F[2] = {0};"), "data.h: raw41F snapshot field");
  // (c) MIL 转换 + 轮询: 4 字节响应走 obdQuery 已有路径, 不改 PidDef2。
  CHECK(contains(obd, "static float cvMil(uint8_t A, uint8_t B)"),
        "obd.cpp: cvMil converter exists");
  CHECK(contains(obd, "(A & 0x80) ? 1.0f : 0.0f"), "obd.cpp: cvMil takes bit7 of byte A");
  CHECK(contains(obd, "{0x01, cvMil,     5000, nullptr, 4},"),
        "obd.cpp: MIL polled every 5s, expLen 4, dest null");
  CHECK(!contains(obd, "powerKw"), "obd.cpp: no powerKw resurrection (O9 deleted)");
  // (b) 原始帧快照: 只在解码 switch 内 memcpy, 不改接收逻辑。
  CHECK(contains(canbus, "g_bc.raw454[i] = d[i];"), "canbus.cpp: raw454 snapshot in 0x454 case");
  CHECK(contains(canbus, "g_bc.raw41F[0] = d[0]; g_bc.raw41F[1] = d[1];"),
        "canbus.cpp: raw41F snapshot in 0x41F case");
  // 挡位解码 (2026-12-11 实车标定): (byte0>>3)&0x07, 旧 DBC sigBE(d,5,3) 已删。
  CHECK(contains(canbus, "(d[0] >> 3) & 0x07"),
        "canbus.cpp: 41F gear = (byte0>>3)&0x07 (real-car calibration)");
  CHECK(!contains(canbus, "sigBE(d, 5, 3)"),
        "canbus.cpp: old DBC gear decode sigBE(d,5,3) removed");
  // SPORTS 位不动 (仍是 sigBE(d,13,1), 与本次修无关)。
  CHECK(contains(canbus, "g_bc.sports = sigBE(d, 13, 1);"),
        "canbus.cpp: SPORTS bit unchanged");
  // 车门解码 (2026-12-11 实车标定): byte5 每 2 位一扇门, byte6 bit7 尾门。
  CHECK(contains(canbus, "(((d[5] >> 6) & 0x03) == 0x02)"),
        "canbus.cpp: 454 LF = byte5 bits7-6 == 10");
  CHECK(contains(canbus, "(((d[5] >> 4) & 0x03) == 0x02)"),
        "canbus.cpp: 454 RF = byte5 bits5-4 == 10");
  CHECK(contains(canbus, "(((d[5] >> 2) & 0x03) == 0x02)"),
        "canbus.cpp: 454 LR = byte5 bits3-2 == 10");
  CHECK(contains(canbus, "(((d[5] >> 0) & 0x03) == 0x02)"),
        "canbus.cpp: 454 RR = byte5 bits1-0 == 10");
  CHECK(contains(canbus, "((d[6] >> 7) & 0x01) != 0"),
        "canbus.cpp: 454 tailgate = byte6 bit7");
  CHECK(!contains(canbus, "sigBE(d, 45, 1)"),
        "canbus.cpp: old DBC door decode sigBE(d,45,1) removed");
  CHECK(!contains(canbus, "sigBE(d, 55, 1)"),
        "canbus.cpp: old DBC tailgate decode sigBE(d,55,1) removed");
  // 刹车灯/刹车踏板位号不动 (无实测数据, 不在此修)。
  CHECK(contains(canbus, "g_bc.brakeLight = sigBE(d, 54, 1);"),
        "canbus.cpp: brakeLight bit unchanged");
  CHECK(contains(canbus, "g_bc.brakePedal = sigBE(d, 23, 1);"),
        "canbus.cpp: brakePedal bit unchanged");
  // MIL 门控 (2026-12-11 fix3): obdMilOn() + 横幅/健康页门控。
  CHECK(contains(obdH, "bool obdMilOn();"),
        "obd.h: obdMilOn() declared");
  CHECK(contains(obd, "bool obdMilOn()"),
        "obd.cpp: obdMilOn() defined");
  CHECK(contains(obd, "obdPidValid(P_MIL) && obdPidValue(P_MIL) > 0.5f"),
        "obd.cpp: obdMilOn() = P_MIL valid && >0.5");
  CHECK(contains(ui, "if (cond == 0 && obdMilOn()) cond = 3;"),
        "ui.cpp: DTC incomplete banner gated on obdMilOn()");
  CHECK(contains(ui, "if (s_dtcLatched && cond == 0 && obdMilOn()) cond = 3;"),
        "ui.cpp: DTC latched banner gated on obdMilOn()");
  CHECK(contains(vb, "else if (obdMilOn()) {"),
        "vbpages.cpp: health DTC red text gated on obdMilOn()");
  CHECK(contains(vb, "vbHealthStatusText(0, xs[0], y3, \"有存码\", TFT_WHITE);"),
        "vbpages.cpp: health DTC '有存码' when MIL off");
  // (a)/(b) 诊断页: 新源 + A 区 7 行 + 行数 + 行距。
  CHECK(contains(diag, "SRC_CAN_41F,"), "diagpage.cpp: SRC_CAN_41F source");
  CHECK(contains(diag, "SRC_CAN_RAW,"), "diagpage.cpp: SRC_CAN_RAW source");
  CHECK(!contains(diag, "\"TWAI UP N/A RAW FRM N/A\""),
        "diagpage.cpp: fixed N/A row removed (P2-24a implemented)");
  CHECK(contains(diag, "static const uint8_t kDiagRowN = 37;"),
        "diagpage.cpp: kDiagRowN is 37");
  CHECK(contains(diag, "static int diagRowPitch(uint8_t sec) { return (sec == 0) ? 8 : 9; }"),
        "diagpage.cpp: A section 8px pitch, others 9px");
  CHECK(contains(diag, "\"41F OK %s %s %02X%02X\""),
        "diagpage.cpp: 41F live format OK + age + gear + raw");
  CHECK(contains(diag, "\"41F TIMEOUT %s\""), "diagpage.cpp: 41F timeout format");
  CHECK(contains(diag, "\"454 RAW %02X%02X%02X%02X%02X%02X%02X%02X\""),
        "diagpage.cpp: 454 RAW 8-byte hex format");
  CHECK(contains(diag, "(uint32_t)(now - s_shown454Ms) >= 1000"),
        "diagpage.cpp: RAW 1Hz gate");
  // (c) MIL 后缀只追加文本, 不改状态色/报警/横幅。
  CHECK(contains(diag, "static void appendMilSuffix(char* buf, size_t n)"),
        "diagpage.cpp: appendMilSuffix defined");
  CHECK(contains(diag, "appendMilSuffix(buf, n);"),
        "diagpage.cpp: DTC row appends MIL suffix");
  CHECK(contains(diag, "0x01,  // P_MIL (2026-12-11"),
        "diagpage.cpp: kDiagPidBytes has 0x01 as 23rd entry");
  // 行号顺延: E/F 区 + 药丸缝几何不动。
  CHECK(contains(diagH, "行号 0-36"), "diagpage.h: row range 0-36");
  CHECK(contains(diagH, "diagInvalidateRows(29, 2)/(35, 2)"),
        "diagpage.h: pill rows 29/30 + 35/36");
  CHECK(contains(ui, "diagInvalidateRows(35, 2);"),
        "ui.cpp: pill expiry invalidates F rows 35-36");
  CHECK(contains(ui, "diagInvalidateRows(29, 2);"),
        "ui.cpp: pill expiry invalidates E rows 29-30");
  CHECK(contains(diag, "const int kRowEraseBot = 235;"),
        "diagpage.cpp: pill seam bottom 235 unchanged (F pitch still 9)");
  // 41F 未标定: 只读显示, 不接线 vbGearStr (注释里提及不算, 只查调用)。
  CHECK(!contains(diag, "vbGearStr("), "diagpage.cpp: no vbGearStr call (0x41F uncalibrated)");
  CHECK(contains(diag, "canbusGearStr(g_bc.gear)"),
        "diagpage.cpp: 41F row reads g_bc.gear via canbusGearStr only");

  // ---- 5. (d) 回归锁定: 六宫格页顶栏三段分工 ----
  // 左: GPS 时钟 (drawGpsTime, gpsTimeValid 门控, 无效 "--:--")。
  CHECK(contains(ui, "static void drawGpsTime(char* buf, size_t n)"),
        "ui.cpp: drawGpsTime exists");
  // fix21b: 顶栏时钟改统一时钟门控 (GPS/网络互兜底), 不再只认 GPS。
  CHECK(contains(ui, "if (g_vd.clkValid) {"),
        "ui.cpp: clock gated by clkValid (fix21b unified clock)");
  // 中: 运行时间 MM:SS/H:MM (obdPidValid(P_RUNTIME) 门控, 与 GPS 无关)。
  CHECK(contains(ui, "static void updateSimpleTopBar(bool force)"),
        "ui.cpp: updateSimpleTopBar exists (six-grid top bar)");
  CHECK(contains(ui, "if (g_selfTest || obdPidValid(P_RUNTIME)) {"),
        "ui.cpp: top-bar centre is runtime gated by P_RUNTIME, not GPS");
  // fix20: 简表外部版顶栏 运行在左 (时间后), 不再居中
  CHECK(contains(ui, "// 运行时间: >=1 小时 H:MM, 否则 MM:SS; obdPidValid(P_RUNTIME) 门控。"),
        "ui.cpp: top-bar runtime documented as MM:SS/H:MM");
  // "15:41" 是运行时间 15 分 41 秒, 不是时钟错: 顶栏左侧时间走 drawGpsTime。
  CHECK(contains(ui, "drawGpsTime(timeBuf, sizeof timeBuf);"),
        "ui.cpp: top-bar left time uses drawGpsTime");

  printf("test_diag_add: %d passed, %d failed\n", g_pass, g_fail);
  return g_fail ? 1 : 0;
}

// ============================================================
// 二期纯逻辑主机测试
// 测报警阈值/冷却、行程总结格式、切页规则、备忘 FIFO。
// 说明：gauge_bridge.cc 是 IDF 耦合的（Application/LittleFS/FreeRTOS），
// 不能直接在主机编。这里按固件同款常量与逻辑镜像验证边界条件；
// 固件侧逻辑与本文件逐项对账（见 test_pure_logic.md 对照表）。
// 编译：g++ -std=c++17 test_pure_logic.cc -o test_pure_logic
// ============================================================
#include <cstdio>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

static int g_pass = 0, g_fail = 0;
#define CHECK(cond, msg) do { \
  if (cond) { g_pass++; } \
  else { g_fail++; printf("FAIL: %s (line %d)\n", msg, __LINE__); } \
} while (0)

// ---- 与 gauge_bridge.cc 同款常量 ----
static const float kAlarmCoolantC = 110.0f;
static const float kAlarmVoltLow = 12.2f;
static const float kAlarmVoltHigh = 15.5f;
static const uint32_t kAlarmCooldownMs = 5 * 60 * 1000;
static const uint32_t kIdleReturnMs = 20 * 1000;
static const int kMemoMaxLines = 20;

// 报警判定（镜像 CheckAlarms 的条件部分）
static bool alarmCoolant(bool linked, bool engineOn, float coolant) {
  return linked && engineOn && coolant >= kAlarmCoolantC;
}
static bool alarmVoltage(bool linked, float v) {
  return linked && (v < kAlarmVoltLow || v > kAlarmVoltHigh);
}
static bool cooldownOk(uint32_t now, uint32_t last) {
  return now - last >= kAlarmCooldownMs;
}

// 行程总结格式（镜像 GetTripSummary）
static std::string tripSummary(float tripKm, uint32_t tripSec, float avgFuel,
                               float maxCoolant, float maxRpm, float maxSpeed) {
  char buf[256];
  uint32_t min = tripSec / 60, sec = tripSec % 60;
  char fuelBuf[32], coolantBuf[32];
  if (avgFuel > 0.01f) snprintf(fuelBuf, sizeof fuelBuf, "平均油耗 %.1f 升", avgFuel);
  else snprintf(fuelBuf, sizeof fuelBuf, "平均油耗 --");
  if (maxCoolant > 0.01f) snprintf(coolantBuf, sizeof coolantBuf, "最高水温 %.0f 度", maxCoolant);
  else snprintf(coolantBuf, sizeof coolantBuf, "最高水温 --");
  snprintf(buf, sizeof buf,
           "这趟开了 %.1f 公里，用时 %u 分 %u 秒，%s，%s，最高转速 %.0f，最高速度 %.0f",
           tripKm, (unsigned)min, (unsigned)sec, fuelBuf, coolantBuf, maxRpm, maxSpeed);
  return std::string(buf);
}

// 切页规则（镜像 uiNextPage / SwitchPage，二期移植后 14 页）
// 0 King / 1 King 变体 / 2 Moto / 3 弧形 / 4 圆形 / 5 弧形新页 / 6 健康 / 7 GPS /
// 8 GT3 / 9 Retro / 10 Radar / 11 简表 / 12 小智 / 13 诊断；2026-12-11 起短按 0..13 全循环。
static const int PAGE_KING = 0, PAGE_XIAOZHI = 12, PAGE_DIAG = 13, PAGE_SIMPLE = 11, PAGE_COUNT = 14;
static int uiNextPage(int cur) {
  int next = cur + 1;
  if (next >= PAGE_COUNT) next = PAGE_KING;
  return next;
}
static bool switchPageValid(int p) { return p >= 0 && p < PAGE_COUNT; }

// 备忘 FIFO（镜像 AddMemo 的 20 条上限）
static void memoAdd(std::vector<std::string>& m, const std::string& t) {
  if ((int)m.size() >= kMemoMaxLines) m.erase(m.begin());
  m.push_back(t);
}

int main() {
  // ---- 报警阈值边界 ----
  CHECK(alarmCoolant(true, true, 110.0f), "coolant 110 fires");
  CHECK(!alarmCoolant(true, true, 109.9f), "coolant 109.9 no fire");
  CHECK(!alarmCoolant(true, false, 115.0f), "coolant engine off no fire");
  CHECK(!alarmCoolant(false, true, 115.0f), "coolant not linked no fire");
  CHECK(alarmVoltage(true, 12.19f), "volt 12.19 fires low");
  CHECK(!alarmVoltage(true, 12.2f), "volt 12.2 no fire");
  CHECK(!alarmVoltage(true, 15.5f), "volt 15.5 no fire");
  CHECK(alarmVoltage(true, 15.51f), "volt 15.51 fires high");
  CHECK(alarmVoltage(true, 11.0f), "volt 11.0 fires low");
  CHECK(!alarmVoltage(false, 11.0f), "volt not linked no fire");
  // 冷却：5 分钟内不重复，5 分钟后可再报
  CHECK(!cooldownOk(1000, 1000), "cooldown 0s no");
  CHECK(!cooldownOk(299999, 0), "cooldown 299.999s no");
  CHECK(cooldownOk(300000, 0), "cooldown 300s ok");
  CHECK(cooldownOk(600000, 1000), "cooldown long ok");

  // ---- 行程总结格式 ----
  std::string s = tripSummary(12.3f, 1500, 8.1f, 96.0f, 4500.0f, 110.0f);
  CHECK(s.find("12.3 公里") != std::string::npos, "trip km");
  CHECK(s.find("25 分 0 秒") != std::string::npos, "trip time 25:00");
  CHECK(s.find("平均油耗 8.1 升") != std::string::npos, "trip avg fuel");
  CHECK(s.find("最高水温 96 度") != std::string::npos, "trip max coolant");
  CHECK(s.find("最高转速 4500") != std::string::npos, "trip max rpm");
  CHECK(s.find("最高速度 110") != std::string::npos, "trip max speed");
  // 无数据时显示 --（真实数据铁律）
  std::string s2 = tripSummary(0.0f, 0, 0.0f, 0.0f, 0.0f, 0.0f);
  CHECK(s2.find("平均油耗 --") != std::string::npos, "trip avg fuel --");
  CHECK(s2.find("最高水温 --") != std::string::npos, "trip max coolant --");
  CHECK(s2.find("0.0 公里") != std::string::npos, "trip 0 km");

  // ---- 切页规则 (14 页，2026-12-11 起短按 0..13 全循环) ----
  CHECK(uiNextPage(0) == 1, "next 0->1");
  CHECK(uiNextPage(1) == 2, "next 1->2");
  CHECK(uiNextPage(7) == 8, "next 7->8");
  CHECK(uiNextPage(8) == 9, "next 8->9 simple in cycle");
  CHECK(uiNextPage(11) == 12, "next 11->12 xiaozhi after simple");
  CHECK(uiNextPage(12) == 13, "next 12->13 diag after xiaozhi");
  CHECK(uiNextPage(13) == 0, "next 13->0");
  CHECK(switchPageValid(0) && switchPageValid(11) && switchPageValid(12) && switchPageValid(13), "switch 0..13 valid");
  CHECK(!switchPageValid(14) && !switchPageValid(-1), "switch 14/-1 invalid");
  CHECK(PAGE_COUNT == 14, "page count 14");
  CHECK(PAGE_SIMPLE == 11, "simple page 11");
  CHECK(PAGE_XIAOZHI == 12, "xiaozhi page 12");
  CHECK(PAGE_DIAG == 13, "diag page 13");

  // ---- 备忘 FIFO ----
  std::vector<std::string> m;
  for (int i = 0; i < 25; i++) memoAdd(m, "memo" + std::to_string(i));
  CHECK(m.size() == 20, "memo capped at 20");
  CHECK(m.front() == "memo5", "memo FIFO drops oldest (memo0-4 gone)");
  CHECK(m.back() == "memo24", "memo newest kept");

  // ---- 20s 回落 ----
  CHECK(kIdleReturnMs == 20000, "idle return 20s");

  printf("test_pure_logic: %d pass, %d fail\n", g_pass, g_fail);
  return g_fail ? 1 : 0;
}

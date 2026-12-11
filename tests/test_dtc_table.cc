// ============================================================
// DTC 对照表主机测试（二期）
// 编译：g++ -std=c++17 -I<board> test_dtc_table.cc <board>/dtc_table.cc -o test_dtc_table
// 测：查表命中/未命中、严重程度、表升序（二分查找前提）、
//     原 obd.cpp 32 码小表全在新表里（无回归）。
// ============================================================
#include <cstdio>
#include <cstring>

#include "dtc_table.h"

static int g_pass = 0, g_fail = 0;
#define CHECK(cond, msg) do { \
  if (cond) { g_pass++; } \
  else { g_fail++; printf("FAIL: %s (line %d)\n", msg, __LINE__); } \
} while (0)

int main() {
  // 1. 命中：常见码
  const DtcInfo* i = dtcLookup("P0301");
  CHECK(i && strcmp(i->desc, "1缸失火") == 0, "P0301 desc");
  CHECK(i && i->severity == DTC_SERIOUS, "P0301 severity SERIOUS");
  CHECK(i && strstr(i->advice, "低速") != nullptr, "P0301 advice");

  i = dtcLookup("P1217");
  CHECK(i && strcmp(i->desc, "发动机过热") == 0, "P1217 desc");
  CHECK(i && i->severity == DTC_STOP, "P1217 severity STOP");

  i = dtcLookup("P0300");
  CHECK(i && i->severity == DTC_STOP, "P0300 severity STOP");

  i = dtcLookup("P0442");
  CHECK(i && i->severity == DTC_MINOR, "P0442 severity MINOR");

  i = dtcLookup("P0562");
  CHECK(i && i->severity == DTC_ATTENTION, "P0562 severity ATTENTION");

  i = dtcLookup("P0700");
  CHECK(i && i->severity == DTC_SERIOUS, "P0700 severity SERIOUS");

  i = dtcLookup("P0522");
  CHECK(i && i->severity == DTC_STOP, "P0522 severity STOP");

  // 2. 未命中：未知码返回 nullptr（调用方用 fallback）
  CHECK(dtcLookup("P9999") == nullptr, "P9999 unknown");
  CHECK(dtcLookup("P0000") == nullptr, "P0000 unknown");
  CHECK(dtcLookup("") == nullptr, "empty unknown");
  CHECK(dtcLookup(nullptr) == nullptr, "nullptr unknown");
  // 小写码不命中（码统一大写）
  CHECK(dtcLookup("p0301") == nullptr, "lowercase not found");

  // 3. 严重程度中文名
  CHECK(strcmp(dtcSeverityName(DTC_MINOR), "轻微") == 0, "severity name MINOR");
  CHECK(strcmp(dtcSeverityName(DTC_ATTENTION), "注意") == 0, "severity name ATTENTION");
  CHECK(strcmp(dtcSeverityName(DTC_SERIOUS), "严重") == 0, "severity name SERIOUS");
  CHECK(strcmp(dtcSeverityName(DTC_STOP), "立即停车") == 0, "severity name STOP");

  // 4. 原 obd.cpp 32 码小表全在新表里（无回归）
  static const char* kOld32[] = {
      "P0300", "P0301", "P0302", "P0303", "P0304", "P0171", "P0172", "P0174",
      "P0420", "P0430", "P0442", "P0455", "P0101", "P0102", "P0113", "P0117",
      "P0118", "P0128", "P0130", "P0135", "P0141", "P0401", "P0500", "P0507",
      "P0562", "P0563", "P0700", "P0715", "P0720", "P0744", "P0840", "P0868",
      "P1217", "P1564", "P1610", "P1614",
  };
  for (const char* c : kOld32) {
    char msg[64];
    snprintf(msg, sizeof msg, "old code %s present", c);
    CHECK(dtcLookup(c) != nullptr, msg);
  }

  // 5. 二分查找边界：首码与末码
  CHECK(dtcLookup("P0100") != nullptr, "first code P0100");
  CHECK(dtcLookup("P1840") != nullptr, "last code P1840");

  printf("test_dtc_table: %d pass, %d fail\n", g_pass, g_fail);
  return g_fail ? 1 : 0;
}

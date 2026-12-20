// fix22 主机测试: 审计小修包源码断言 (存码措辞/清码确认/看门狗/WiFi盲窗/
// 语音新鲜门控/美化A包/诊断堆水位/死副本删除)。Abort A 断言在子报告后补齐时
// 由 fix22-abort-a 报告核对, 本套只锁本任务改动点。
// 用法: ./test_fix22 <gauge目录> <board目录> <xiaozhi目录>
#include <cstdio>
#include <string>
#include <sys/stat.h>

static int g_pass = 0, g_fail = 0;
#define CHECK(cond, name) do { \
  if (cond) { g_pass++; } else { g_fail++; printf("FAIL: %s (line %d)\n", name, __LINE__); } \
} while (0)

static std::string readFile(const std::string& p) {
  FILE* f = fopen(p.c_str(), "rb");
  if (!f) return "";
  std::string s; char buf[4096]; size_t n;
  while ((n = fread(buf, 1, sizeof buf, f)) > 0) s.append(buf, n);
  fclose(f); return s;
}
static bool contains(const std::string& s, const char* sub) {
  return s.find(sub) != std::string::npos;
}
static bool exists(const std::string& p) { struct stat st; return stat(p.c_str(), &st) == 0; }

int main(int argc, char** argv) {
  std::string gauge = argc > 1 ? argv[1] : ".";
  std::string board = argc > 2 ? argv[2] : ".";
  std::string xz = argc > 3 ? argv[3] : "../xiaozhi";
  std::string bridge = readFile(board + "/gauge_bridge.cc");
  std::string bridgeH = readFile(board + "/gauge_bridge.h");
  std::string xzpage = readFile(board + "/gauge_page_xiaozhi.cc");
  std::string input = readFile(gauge + "/input.cpp");
  std::string main = readFile(gauge + "/main.cpp");
  std::string vb = readFile(gauge + "/vbpages.cpp");
  std::string diag = readFile(gauge + "/diagpage.cpp");
  std::string wifi = readFile(xz + "/main/boards/common/wifi_board.cc");
  std::string cfg = readFile(board + "/config.json");

  // 存码措辞
  CHECK(contains(bridgeH, "milState"), "snapshot milState");
  CHECK(contains(bridge, "存码 %d 个，故障灯未亮"), "read_data 存码灯未亮");
  CHECK(contains(bridge, "故障灯已亮，存码如下"), "explain_dtc 灯亮前缀");
  CHECK(contains(xzpage, "存码%u个·灯未亮"), "xiaozhi card 存码");
  CHECK(contains(xzpage, "故障灯亮·%u个"), "xiaozhi card 灯亮");
  CHECK(!contains(xzpage, "\"故障码 %u 个\""), "xiaozhi no old wording");
  // 语音新鲜门控
  CHECK(contains(bridge, "addLive"), "get_status addLive null gate");
  CHECK(contains(bridge, "cJSON_AddNullToObject"), "get_status nulls");
  CHECK(contains(bridge, "估算值"), "fuel estimate noted");
  // 清码确认/结果
  CHECK(contains(input, "再长按3秒确认"), "clear two-stage confirm");
  CHECK(contains(input, "10000"), "clear confirm window 10s");
  CHECK(contains(main, "清码成功, 存码已清"), "clear success on screen");
  CHECK(contains(main, "清码失败, 复读仍有码"), "clear fail on screen");
  CHECK(contains(main, "清码被拒: 需熄火停车"), "clear reject on screen");
  // 看门狗
  CHECK(contains(main, "esp_task_wdt_add"), "gauge wdt subscribe");
  CHECK(contains(main, "esp_task_wdt_reset"), "gauge wdt feed");
  CHECK(contains(cfg, "CONFIG_ESP_TASK_WDT_PANIC=y"), "wdt panic config");
  // WiFi 盲窗
  CHECK(contains(wifi, "CONNECT_TIMEOUT_SEC = 30"), "wifi connect timeout 30");
  CHECK(contains(wifi, "backoff_sec = 30"), "wifi backoff cap 30");
  // 美化 A 包
  CHECK(contains(xzpage, "\"星期--\""), "weekday placeholder");
  CHECK(contains(vb, "fix22 无数据灰"), "arc2 nodata gray");
  CHECK(contains(vb, "无数据整条灰"), "coolbar gray track");
  // 诊断堆水位
  CHECK(contains(diag, "HEAP %s MIN %luK LARG %s"), "diag heap row");
  CHECK(contains(diag, "heap_caps_get_minimum_free_size"), "diag heap min");
  // 死副本删除
  CHECK(!exists(board + "/main.cpp"), "board root dead main.cpp gone");
  CHECK(!exists(gauge + "/main.cpp.orig"), "main.cpp.orig gone");

  printf("test_fix22: %d pass, %d fail\n", g_pass, g_fail);
  return g_fail ? 1 : 0;
}

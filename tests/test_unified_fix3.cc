// ============================================================
// 统一整合补修 fix3 主机测试 (GPT 29 段复核 2026-12-10)
// 必须修 3 项 + 补证 2 类，真实源码检查（防漂移）。
//  必须修 1 (O10)：pageVer==2 迁移未完成期间用户切页接管——
//          storeSavePage() 显式存页时写 mig2cancel=1 使迁移事务失效；
//          下次启动见取消标记只升 pageVer，不再改写 lastPage。
//          故障注入行为见 test_nvs_fix.cc §7p-7u（7j2 改为通过用例），
//          本套件只做源码防漂移断言。
//          2026-12-10 fix4 (GPT 30 段)：接管改名 storeMig2CloseOnUserSave，
//          存页改“页先行”+ 取消与 pageVer=3 关闭两道保护；重试路径
//          （mig2src 已存）绝不重写 lastPage。本节 O10 断言已随之同步。
//  必须修 2：迁移标记读值失败处理——mig2src/mig2done/mig2cancel/pageVer
//          一律用 getUCharStatus 带状态读，键存在但读值失败时整轮跳过。
//  必须修 3 (O9)：删除 powerKw——data.h 字段 + derivedTask 赋值一并删，
//          全树（除陈旧未编译副本与 main.cpp 一条删除说明注释外）零引用；
//          VehicleData 无序列化/二进制布局传输/结构体整体拷贝。
//  补证 4：inputBootTask() 与 inputTask() 交接——两个物理按钮、同一任务
//          内顺序执行、inputNextPage 唯一调用点、300ms 守卫。
//  补证 5：dtcNoCodeMsg() 完整实现——启动未成功读取状态始终被拒绝，
//          60 秒新鲜度门的启动直通不可达。
// 用法: g++ -std=c++17 test_unified_fix3.cc -o test_unified_fix3
//       ./test_unified_fix3 [gauge 源码目录] [board 目录] [xiaozhi 根目录]
// ============================================================
#include <cstdio>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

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
static size_t countOccurrences(const std::string& hay, const std::string& needle) {
  if (needle.empty()) return 0;
  size_t n = 0, pos = 0;
  while ((pos = hay.find(needle, pos)) != std::string::npos) { n++; pos += needle.size(); }
  return n;
}
// 取函数体：从 startMarker 起，到其后第一个 "\n}\n" 为止（不含结尾大括号）。
static std::string functionBody(const std::string& src, const std::string& startMarker) {
  size_t s = src.find(startMarker);
  if (s == std::string::npos) return std::string();
  size_t e = src.find("\n}\n", s + startMarker.size());
  if (e == std::string::npos) return std::string();
  return src.substr(s, e - s);
}

int main(int argc, char** argv) {
  std::string gauge = argc > 1 ? argv[1] : "../main/boards/es3n28p-gauge/gauge";
  std::string board = argc > 2 ? argv[2] : "../main/boards/es3n28p-gauge";
  std::string xiaozhi = argc > 3 ? argv[3] : "../xiaozhi";
  std::string storecpp = readFile(gauge + "/store.cpp");
  std::string maincpp = readFile(gauge + "/main.cpp");
  std::string datah = readFile(gauge + "/data.h");
  std::string inputcpp = readFile(gauge + "/input.cpp");
  std::string obdcpp = readFile(gauge + "/obd.cpp");
  std::string prefH = readFile(board + "/Preferences.h");
  std::string prefCc = readFile(board + "/preferences_compat.cc");
  std::string bridge = readFile(board + "/gauge_bridge.cc");
  CHECK(!storecpp.empty(), "read store.cpp");
  CHECK(!maincpp.empty(), "read main.cpp");
  CHECK(!datah.empty(), "read data.h");
  CHECK(!inputcpp.empty(), "read input.cpp");
  CHECK(!obdcpp.empty(), "read obd.cpp");
  CHECK(!prefH.empty(), "read Preferences.h");
  CHECK(!prefCc.empty(), "read preferences_compat.cc");
  CHECK(!bridge.empty(), "read gauge_bridge.cc");

  // ================= 必须修 1 (O10)：用户切页接管 =================
  // 2026-12-10 fix4 (GPT 30 段)：接管函数改名 storeMig2CloseOnUserSave，
  // storeSavePage 改“页先行”顺序（先写 lastPage 并校验，再接管关闭），
  // 取消标记读回校验统一用带状态的 getUCharStatus。本节断言随之同步。
  {
    // storeSavePage 是全部 lastPage 显式存页的唯一入口，接管关闭挂在这里。
    std::string savePage = functionBody(storecpp, "void storeSavePage(uint8_t page) {");
    CHECK(!savePage.empty(), "fix3 O10: storeSavePage body found");
    CHECK(contains(savePage, "storeMig2CloseOnUserSave();"),
          "fix4 O10: storeSavePage calls takeover close after writing lastPage");
    // 2026-12-10 fix5：写与读回分开处理（put 结果以 putRes 捕获，读回以
    // 带状态的 getUCharStatus 校验），旧的组合 if 断言随之同步。
    CHECK(contains(savePage, "bool noWrite = (putRes == 0)"),
          "fix5 O10: storeSavePage splits put result from readback (only put-fail + confirmed old value counts as not saved)");
    // 接管关闭本体：只在 pageVer==2 且 mig2done 未置时写取消标记 + 关闭迁移。
    std::string cancel = functionBody(storecpp, "static void storeMig2CloseOnUserSave() {");
    CHECK(!cancel.empty(), "fix4 O10: storeMig2CloseOnUserSave body found");
    // 2026-12-10 fix5：pageVer 读值失败不再直接 return（仍写取消标记），
    // 旧的“读不到即跳过”断言随之同步。
    CHECK(contains(cancel, "if (pvSt == Preferences::KeyStatus::QUERY_ERROR) {"),
          "fix5 O10: takeover close still writes cancel marker when pageVer read fails (no silent skip)");
    CHECK(contains(cancel, "if (pv != 2) return;"),
          "fix3 O10: takeover check only applies while pageVer==2 migration pending");
    CHECK(contains(cancel, "if (doneSt == Preferences::KeyStatus::EXISTS && done == 1) return;"),
          "fix3 O10: takeover check does NOT cancel when mig2done already set (only version lift left)");
    CHECK(contains(cancel, "if (s_pref.putUChar(\"mig2cancel\", 1) != 1 ||"),
          "fix3 O10: takeover check writes mig2cancel=1 with write+readback verification");
    CHECK(contains(cancel, "s_pref.getUCharStatus(\"mig2cancel\", rb)"),
          "fix4 O10: takeover check verifies mig2cancel readback with status read (no default guess)");
    CHECK(contains(cancel, "if (s_pref.putUChar(\"pageVer\", 3) == 1 &&"),
          "fix4 O10: takeover close writes pageVer=3 to close the migration directly");
    // 迁移分支取消路径：只升 pageVer，不动 lastPage，成功后清三标记。
    CHECK(contains(storecpp, "} else if (cancelled) {"),
          "fix3 O10: migration branch has cancel path");
    CHECK(contains(storecpp, "\"mig2cancel\""),
          "fix3 O10: store.cpp uses mig2cancel cancel marker");
    // 取消路径不写 lastPage：取消分支内无 lastPage 写入（只升版+清标记）。
    size_t cb = storecpp.find("} else if (cancelled) {");
    CHECK(cb != std::string::npos, "fix3 O10: cancel branch found");
    if (cb != std::string::npos) {
      std::string branch = storecpp.substr(cb, 600);
      CHECK(branch.find("putUChar(\"lastPage\"") == std::string::npos,
            "fix3 O10: cancel branch never writes lastPage");
      CHECK(contains(branch, "s_pref.remove(\"mig2cancel\");"),
            "fix3 O10: cancel branch cleans mig2cancel on success");
    }
    // 故障注入行为在 test_nvs_fix §7p-7u；此处只锚定镜像与生产同源。
    CHECK(contains(storecpp, "Preferences::KeyStatus cancelSt = s_pref.keyStatus(\"mig2cancel\");"),
          "fix3 O10: migration queries mig2cancel with three-state status");
  }

  // ================= 必须修 2：迁移标记带状态读值 =================
  {
    CHECK(contains(prefH, "KeyStatus getUCharStatus(const char* key, uint8_t& out);"),
          "fix3 marker: Preferences.h declares getUCharStatus");
    std::string impl = functionBody(prefCc, "Preferences::KeyStatus Preferences::getUCharStatus(const char* key, uint8_t& out) {");
    CHECK(!impl.empty(), "fix3 marker: getUCharStatus implementation found");
    CHECK(contains(impl, "nvs_get_u8((nvs_handle_t)(uintptr_t)handle_, key, &v)"),
          "fix3 marker: getUCharStatus reads via nvs_get_u8");
    CHECK(contains(impl, "if (err == ESP_ERR_NVS_NOT_FOUND) return KeyStatus::NOT_FOUND;"),
          "fix3 marker: getUCharStatus maps NOT_FOUND only to missing key");
    CHECK(contains(impl, "return KeyStatus::QUERY_ERROR;"),
          "fix3 marker: getUCharStatus maps other errors (incl. type mismatch) to QUERY_ERROR");
    // store.cpp 迁移分支与接管检查一律用带状态读，禁用 getUChar 默认值读标记。
    CHECK(contains(storecpp, "getUCharStatus(\"mig2src\""),
          "fix3 marker: migration reads mig2src with status");
    CHECK(contains(storecpp, "getUCharStatus(\"mig2done\""),
          "fix3 marker: migration/takeover reads mig2done with status");
    CHECK(contains(storecpp, "getUCharStatus(\"mig2cancel\""),
          "fix3 marker: migration/takeover reads mig2cancel with status");
    CHECK(contains(storecpp, "getUCharStatus(\"pageVer\""),
          "fix3 marker: takeover check reads pageVer with status");
    // 2026-12-10 fix5：迁移分支新增 mig2take 接管标记读值，跳过条件随之扩展。
    // 2026-12-10 fix6：新增第二证据槽 mig2prev，跳过条件再扩展一项。
    CHECK(contains(storecpp, "if (!readOk || !cancelReadOk || !takeReadOk || !prevReadOk) {"),
          "fix6 marker: migration skips whole round on marker read failure (incl. mig2take and mig2prev)");
  }

  // ================= 必须修 3 (O9)：删除 powerKw =================
  {
    CHECK(!contains(datah, "powerKw"),
          "fix3 O9: data.h has no powerKw field");
    CHECK(!contains(maincpp, "g_vd.powerKw"),
          "fix3 O9: main.cpp has no g_vd.powerKw assignment or reader");
    // main.cpp 只剩一条删除说明注释含 powerKw 字样（不含 g_vd. 前缀）。
    CHECK(countOccurrences(maincpp, "powerKw") == 1,
          "fix3 O9: main.cpp mentions powerKw exactly once (the deletion note comment)");
    // 其余 gauge/board 源码零引用（逐文件扫）。
    const char* files[] = {
      "store.cpp", "store.h", "obd.cpp", "obd.h", "ui.cpp", "ui.h",
      "input.cpp", "input.h", "drive_ext.cpp", "drive_ext.h",
      "diagpage.cpp", "diagpage.h", "vbpages.cpp", "vbpages.h",
      "gt7themes.cpp", "gt7themes.h", "pagedraw.cpp", "pagedraw.h",
      "audio.cpp", "audio.h", "canbus.cpp", "canbus.h",
      "sensors.cpp", "sensors.h", "netfetch.cpp", "netfetch.h",
      "ota_gauge.cpp", "ota_gauge.h", "rgbled.cpp", "rgbled.h",
      "globals.cpp", "assets.h", "heap_probe.h"
    };
    for (const char* f : files) {
      std::string c = readFile(gauge + "/" + f);
      CHECK(!c.empty(), (std::string("fix3 O9: read ") + f).c_str());
      CHECK(!contains(c, "powerKw"), (std::string("fix3 O9: no powerKw in ") + f).c_str());
    }
    CHECK(!contains(bridge, "powerKw"), "fix3 O9: no powerKw in gauge_bridge.cc");
    CHECK(!contains(prefH, "powerKw"), "fix3 O9: no powerKw in Preferences.h");
    CHECK(!contains(prefCc, "powerKw"), "fix3 O9: no powerKw in preferences_compat.cc");
    // VehicleData 无序列化/二进制布局传输/结构体整体拷贝：全树无
    // sizeof(VehicleData)/sizeof(g_vd)；唯一碰 g_vd 成员的 memcpy 是
    // DTC 码数组快照（成员拷贝，非结构体整体拷贝）。
    CHECK(countOccurrences(maincpp, "sizeof(VehicleData)") == 0,
          "fix3 O9: main.cpp has no sizeof(VehicleData)");
    CHECK(countOccurrences(maincpp, "sizeof(g_vd)") == 0,
          "fix3 O9: main.cpp has no sizeof(g_vd)");
    CHECK(countOccurrences(storecpp, "sizeof(VehicleData)") == 0,
          "fix3 O9: store.cpp has no sizeof(VehicleData)");
    CHECK(countOccurrences(storecpp, "sizeof(g_vd)") == 0,
          "fix3 O9: store.cpp has no sizeof(g_vd)");
    CHECK(countOccurrences(bridge, "sizeof(VehicleData)") == 0,
          "fix3 O9: gauge_bridge.cc has no sizeof(VehicleData)");
    CHECK(countOccurrences(bridge, "sizeof(g_vd)") == 0,
          "fix3 O9: gauge_bridge.cc has no sizeof(g_vd)");
    CHECK(countOccurrences(maincpp, "memcpy(snapCodes[i], g_vd.dtcCodes[i], 6)") == 1,
          "fix3 O9: main.cpp only memcpy of g_vd members is the DTC code snapshot");
  }

  // ================= 补证 4：inputBootTask() 与 inputTask() 交接 =================
  {
    // inputTask 只读 IO3 换页按钮；BOOT_PIN 不出现在其函数体内。
    std::string task = functionBody(inputcpp, "void inputTask() {");
    CHECK(!task.empty(), "fix3 input: inputTask body found");
    CHECK(contains(task, "bool pressed = digitalRead(BTN_PIN) == LOW;"),
          "fix3 input: inputTask reads only BTN_PIN (IO3 page button)");
    CHECK(task.find("BOOT_PIN") == std::string::npos,
          "fix3 input: inputTask never touches BOOT_PIN");
    CHECK(contains(task, "if (dur >= 50 && dur < inputLong1Ms) actShort();"),
          "fix3 input: inputTask dispatches on release duration (<1s short)");
    // BOOT 键只有中断通路：ISR 置标志，任务侧消费；轮询通路已删。
    std::string isr = functionBody(inputcpp, "static void IRAM_ATTR bootIsr() {");
    CHECK(!isr.empty(), "fix3 input: bootIsr body found");
    CHECK(contains(isr, "s_bootIsrFired = true;"),
          "fix3 input: bootIsr only sets flag (no page switch in ISR)");
    CHECK(contains(inputcpp, "attachInterrupt(digitalPinToInterrupt(BOOT_PIN), bootIsr, FALLING);"),
          "fix3 input: bootIsr attached to BOOT_PIN FALLING only");
    // inputBootTask：消费标志 + 300ms 守卫，唯一调用 inputNextPage 的地方。
    std::string bootTask = functionBody(inputcpp, "void inputBootTask() {");
    CHECK(!bootTask.empty(), "fix3 input: inputBootTask body found");
    CHECK(contains(bootTask, "if (!s_bootIsrFired) return;"),
          "fix3 input: inputBootTask returns when no ISR flag");
    CHECK(contains(bootTask, "if ((int32_t)(now - s_bootLastSwitchMs) >= 300) {"),
          "fix3 input: inputBootTask has 300ms switch guard (one page per press)");
    CHECK(contains(bootTask, "inputNextPage();"),
          "fix3 input: inputBootTask calls inputNextPage");
    CHECK(countOccurrences(inputcpp, "inputNextPage();") == 1,
          "fix3 input: inputNextPage has exactly one call site (inputBootTask)");
    CHECK(!contains(maincpp, "inputNextPage"), "fix3 input: main.cpp never calls inputNextPage");
    CHECK(!contains(obdcpp, "inputNextPage"), "fix3 input: obd.cpp never calls inputNextPage");
    // 调用点：同一 gauge 任务内顺序执行——gaugeTaskLoop 每轮先 inputTask
    // 再 inputBootTask；obdReadDtc 的 300ms TWAI 等待切片内只补调
    // inputTask（BOOT 是中断标志，不丢；inputBootTask 不进等待循环）。
    std::string loop = functionBody(maincpp, "static void gaugeTaskLoop() {");
    CHECK(!loop.empty(), "fix3 input: gaugeTaskLoop body found");
    CHECK(contains(loop, "inputTask();"),
          "fix3 input: gaugeTaskLoop calls inputTask once per iteration");
    CHECK(contains(loop, "inputBootTask();"),
          "fix3 input: gaugeTaskLoop calls inputBootTask once per iteration");
    CHECK(loop.find("inputTask();") < loop.find("inputBootTask();"),
          "fix3 input: gaugeTaskLoop runs inputTask before inputBootTask");
    CHECK(countOccurrences(maincpp, "inputTask();") == 1,
          "fix3 input: main.cpp calls inputTask exactly once (in gaugeTaskLoop)");
    CHECK(countOccurrences(maincpp, "inputBootTask();") == 1,
          "fix3 input: main.cpp calls inputBootTask exactly once (in gaugeTaskLoop)");
    CHECK(countOccurrences(obdcpp, "inputTask();") == 2,
          "fix3 input: obd.cpp calls inputTask exactly twice (two TWAI wait slices)");
    CHECK(!contains(obdcpp, "inputBootTask()"),
          "fix3 input: obd.cpp never calls inputBootTask (BOOT flag waits for loop)");
    CHECK(countOccurrences(maincpp, "inputBegin();") == 1,
          "fix3 input: inputBegin called exactly once (gaugeTaskSetup, before loop)");
    CHECK(contains(inputcpp, "void inputBegin() {"),
          "fix3 input: inputBegin exists (pinMode + attachInterrupt)");
  }

  // ================= 补证 5：dtcNoCodeMsg() 完整实现 =================
  {
    std::string msg = functionBody(maincpp, "static const char* dtcNoCodeMsg() {");
    CHECK(!msg.empty(), "fix3 dtc: dtcNoCodeMsg body found");
    CHECK(contains(msg, "if (g_vd.dtcIncomplete) return \"读取不完整，无法确认\";"),
          "fix3 dtc: incomplete read refuses with '读取不完整，无法确认'");
    CHECK(contains(msg, "if (g_vd.dtcCount != 0) return nullptr;"),
          "fix3 dtc: non-zero count returns nullptr (codes exist, clear may proceed)");
    CHECK(contains(msg, "return g_vd.dtcReadOk ? \"无故障码\" : \"尚未取得有效故障码数据\";"),
          "fix3 dtc: zero count distinguishes read-ok from never-read");
    // 启动初始状态：dtcCount=0、dtcIncomplete=false、dtcReadOk=false、
    // dtcReadMs=0（data.h 默认值）——dtcNoCodeMsg 返回非空文案，拒绝清码。
    CHECK(contains(datah, "uint8_t dtcCount = 0;"),
          "fix3 dtc: data.h dtcCount initial 0");
    CHECK(contains(datah, "uint32_t dtcReadMs = 0;"),
          "fix3 dtc: data.h dtcReadMs initial 0");
    CHECK(contains(datah, "bool dtcReadOk = false;"),
          "fix3 dtc: data.h dtcReadOk initial false");
    CHECK(contains(datah, "bool dtcIncomplete = false;"),
          "fix3 dtc: data.h dtcIncomplete initial false");
    // obd.cpp：dtcReadOk 只在收到有效 0x43 帧时置 true；入口先清 false；
    // dtcReadMs 只在成功后刷新；返回值要求 dtcReadOk 且不 incomplete。
    CHECK(contains(obdcpp, "g_vd.dtcReadOk = true;  // 收到有效 0x43 帧"),
          "fix3 dtc: dtcReadOk set true only on valid 0x43 frame");
    CHECK(contains(obdcpp, "g_vd.dtcReadOk = false;"),
          "fix3 dtc: obdReadDtc resets dtcReadOk at entry");
    CHECK(contains(obdcpp, "if (g_vd.dtcReadOk) g_vd.dtcReadMs = millis();"),
          "fix3 dtc: dtcReadMs refreshes only after successful read");
    CHECK(contains(obdcpp, "return g_vd.dtcReadOk && !g_vd.dtcIncomplete;"),
          "fix3 dtc: obdReadDtc returns true only when read-ok and complete");
    // doClearDtc 内顺序：无码文案检查在 60 秒新鲜度检查之前——启动未读
    // 状态在文案门即被拒绝，60 秒门“millis()-0 < 60000 直通”不可达。
    std::string doClear = functionBody(maincpp, "void doClearDtc() {");
    CHECK(!doClear.empty(), "fix3 dtc: doClearDtc body found");
    CHECK(contains(doClear, "const char* noCodeMsg = dtcNoCodeMsg();"),
          "fix3 dtc: doClearDtc checks no-code message");
    CHECK(contains(doClear, "if (millis() - g_vd.dtcReadMs >= 60000) {"),
          "fix3 dtc: doClearDtc has 60s freshness gate");
    size_t pMsg = doClear.find("const char* noCodeMsg = dtcNoCodeMsg();");
    size_t pFresh = doClear.find("if (millis() - g_vd.dtcReadMs >= 60000) {");
    CHECK(pMsg != std::string::npos && pFresh != std::string::npos && pMsg < pFresh,
          "fix3 dtc: no-code message check comes before 60s freshness gate");
  }

  printf("test_unified_fix3: %d pass, %d fail\n", g_pass, g_fail);
  return g_fail ? 1 : 0;
}

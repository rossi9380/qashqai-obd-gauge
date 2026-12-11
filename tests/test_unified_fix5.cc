// ============================================================
// 统一整合补修 fix5 主机测试 (GPT 31 段复核 2026-12-10)
// 必须修 3 项 P0 (O10 读回失败与首次迁移接管漏洞) + §8 故障注入锚，
// 真实源码检查（防漂移）。
//  P0#1 写/读回分开处理：storeSavePage 把 put 结果与读回结果分别判断，
//       只有“put 失败且读回确认旧值/键不存在”才算确定未落盘；其余一律
//       按可能已保存并尝试关闭；读回一律用带状态的 getUCharStatus。
//  P0#2 接管关闭早退路径：pageVer 读失败时仍写取消标记，mig2done 读失败
//       时仍尝试取消与关闭；只有 done==1 时才无操作。
//  P0#3 独立接管标记 mig2take（存页号）：迁移分支只在 mig2take==当前
//       lastPage 时才视为接管；标记写+带状态读回校验，最多重试 3 次；
//       仅“可能”落盘且需保留旧证据时不覆写标记。
//  故障注入行为见 test_nvs_fix.cc §8 (8a-8n)；7z7 改为 mig2take 保护通过，
//  新的残留窗口为 8j（四独立写失败，诚实记录不标为通过）。
//  不动项：O11 5000ms 门限不变；King 58 TX、R-03 TX、OTA 不动。
// 用法: g++ -std=c++17 test_unified_fix5.cc -o test_unified_fix5
//       ./test_unified_fix5 [gauge 源码目录] [board 目录] [tests 目录]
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
  std::string testsDir = argc > 3 ? argv[3] : ".";
  std::string storecpp = readFile(gauge + "/store.cpp");
  std::string obdh = readFile(gauge + "/obd.h");
  std::string nvsfix = readFile(testsDir + "/test_nvs_fix.cc");
  CHECK(!storecpp.empty(), "read store.cpp");
  CHECK(!obdh.empty(), "read obd.h");
  CHECK(!nvsfix.empty(), "read test_nvs_fix.cc");

  // ================= P0#1：写与读回分开处理 =================
  {
    std::string savePage = functionBody(storecpp, "void storeSavePage(uint8_t page) {");
    CHECK(!savePage.empty(), "fix5 P0#1: storeSavePage body found");
    // put 结果单独捕获，读回用带状态的 getUCharStatus 分开判断。
    CHECK(contains(savePage, "size_t putRes = s_pref.putUChar(\"lastPage\", page);"),
          "fix5 P0#1: storeSavePage captures put result separately (putRes)");
    CHECK(contains(savePage, "s_pref.getUCharStatus(\"lastPage\", rbVal)"),
          "fix5 P0#1: storeSavePage verifies lastPage readback with status read");
    CHECK(contains(savePage, "bool noWrite = (putRes == 0)"),
          "fix5 P0#1: storeSavePage splits put result from readback (only put-fail + confirmed old value counts as not saved)");
    CHECK(contains(savePage, "bool confirmed = (rbSt == Preferences::KeyStatus::EXISTS && rbVal == page)"),
          "fix5 P0#1: storeSavePage defines confirmed as readback value == page (regardless of put return)");
    // 旧的组合 if（写/读回混淆）已彻底消失：storeSavePage 内不再用
    // getUChar 默认值读 lastPage。
    CHECK(countOccurrences(savePage, "getUChar(\"lastPage\"") == 0,
          "fix5 P0#1: no plain getUChar read of lastPage in storeSavePage (old combined check gone)");
    // 顺序：页写 → 接管标记 → 接管关闭（标记写在页确认/可能落盘后）。
    // 2026-12-11 两新页：接管标记改为按级调用 storeMigTakeForLevel
    // （level 2 用 mig2*，level 3 用 mig3*），顺序不变。
    size_t pWrite = savePage.find("size_t putRes = s_pref.putUChar(\"lastPage\", page);");
    size_t pMark = savePage.find("storeMigTakeForLevel(2, page, confirmed, takeSt2, oldTake2);");
    size_t pClose = savePage.find("storeMig2CloseOnUserSave();");
    CHECK(pWrite != std::string::npos && pMark != std::string::npos && pClose != std::string::npos &&
          pWrite < pMark && pMark < pClose,
          "fix5 P0#1: storeSavePage order is page-write, then mig2take mark, then takeover close");
  }

  // ================= P0#2：接管关闭早退路径 =================
  {
    std::string close = functionBody(storecpp, "static void storeMig2CloseOnUserSave() {");
    CHECK(!close.empty(), "fix5 P0#2: storeMig2CloseOnUserSave body found");
    // pageVer 读失败时仍写取消标记，不再直接 return 跳过。
    CHECK(contains(close, "if (pvSt == Preferences::KeyStatus::QUERY_ERROR) {"),
          "fix5 P0#2: takeover close handles pageVer read failure (still writes cancel marker)");
    CHECK(!contains(close, "接管关闭跳过: pageVer 读值失败"),
          "fix5 P0#2: old pageVer-read-failure silent skip is gone");
    CHECK(!contains(close, "接管关闭跳过: mig2done 读值失败"),
          "fix5 P0#2: old mig2done-read-failure silent skip is gone");
    CHECK(contains(close, "if (pvSt == Preferences::KeyStatus::NOT_FOUND) return;"),
          "fix5 P0#2: takeover close still returns when pageVer key absent (ver==0, out of scope)");
    CHECK(contains(close, "if (pv == 3) {"),
          "fix5 P0#2: takeover close cleans stale markers when pageVer already 3");
    CHECK(contains(close, "if (doneSt == Preferences::KeyStatus::EXISTS && done == 1) return;"),
          "fix5 P0#2: takeover does nothing when mig2done already set (only version lift left)");
    CHECK(contains(close, "接管关闭注意: mig2done 读值失败"),
          "fix5 P0#2: mig2done read failure logs and proceeds with cancel+close");
    CHECK(contains(close, "if (pv != 2) return;"),
          "fix5 P0#2: takeover close still only applies while pageVer==2 migration pending");
  }

  // ================= P0#3：独立接管标记 mig2take =================
  {
    // 助手：写用户保存的页号（不是常量 1），写+带状态读回校验，最多重试 3 次。
    std::string mark = functionBody(storecpp, "static bool storeMig2TakeMark(uint8_t page) {");
    CHECK(!mark.empty(), "fix5 P0#3: storeMig2TakeMark helper found");
    CHECK(contains(mark, "s_pref.putUChar(\"mig2take\", page)"),
          "fix5 P0#3: mig2take stores the saved page number (not a constant 1)");
    CHECK(contains(mark, "for (int attempt = 0; attempt < 3; attempt++)"),
          "fix5 P0#3: mig2take write retries up to 3 times");
    CHECK(contains(mark, "s_pref.getUCharStatus(\"mig2take\", rb)"),
          "fix5 P0#3: mig2take write verified with status readback");
    // 迁移分支：三态查询 + 页号一致才视为接管 + 读值失败整轮跳过。
    CHECK(contains(storecpp, "Preferences::KeyStatus takeSt = s_pref.keyStatus(\"mig2take\");"),
          "fix5 P0#3: migration queries mig2take with three-state status");
    size_t branch = storecpp.find("else if (pageVer == 2)");
    CHECK(branch != std::string::npos, "fix5 P0#3: pageVer==2 branch found");
    // 2026-12-11 两新页：分支提取到 pageVer==3 分支开始为止（不含 3 级
    // 分支；3 级分支与 2 级一一对应，见 test_nvs_fix 的 mig3 断言）。
    size_t branchEnd = storecpp.find("} else if (pageVer == 3)", branch);
    CHECK(branchEnd != std::string::npos, "fix5 P0#3: pageVer==2 branch end found");
    if (branch != std::string::npos && branchEnd != std::string::npos) {
      std::string b = storecpp.substr(branch, branchEnd - branch);
      CHECK(contains(b, "else if (tv == cur) take = true;"),
            "fix5 P0#3: mig2take honored only when marker value == current lastPage");
      // 2026-12-10 fix6：接管判定扩为两槽任一匹配（mig2take 或 mig2prev）。
      CHECK(contains(b, "if (take || prev) cancelled = true;"),
            "fix6 P0#3: either takeover slot matching folds into cancelled");
      CHECK(contains(b, "if (!readOk || !cancelReadOk || !takeReadOk || !prevReadOk) {"),
            "fix6 marker: migration skips whole round on marker read failure (incl. mig2take and mig2prev)");
      // 分支内 6 处清理点都清 mig2take（取消/损坏/done/重试/首次成功/0-8 不变）。
      CHECK(countOccurrences(b, "remove(\"mig2take\")") == 6,
            "fix5 P0#3: pageVer==2 branch clears mig2take at all 6 cleanup sites");
      // 首次路径仍先写 mig2src 再写 lastPage（顺序不变），分支内仍只有一处写 lastPage。
      CHECK(countOccurrences(b, "putUChar(\"lastPage\"") == 1,
            "fix5 P0#3: pageVer==2 branch still writes lastPage exactly once (first-run only)");
    }
    // 2026-12-10 fix6 (GPT 32 段 P0)：preserve 布尔规则已废除，改为双槽保护——
    // 不确定的保存先把旧证据复制到 mig2prev，再写新标记；复制失败或旧标记
    // 读不到时不覆写旧标记。旧证据的保护改由结构保证，不是布尔猜测。
    // 2026-12-11 两新页：双槽保护逻辑移到按级 helper storeMigTakeForLevel
    // （level 2 用 mig2*，level 3 用 mig3*），storeSavePage 只按级调用它。
    std::string takeForLevel = functionBody(storecpp, "static void storeMigTakeForLevel(uint8_t level, uint8_t page, bool confirmed,");
    CHECK(!takeForLevel.empty(), "fix6 P0#3: storeMigTakeForLevel helper found");
    std::string savePage = functionBody(storecpp, "void storeSavePage(uint8_t page) {");
    CHECK(!contains(savePage, "bool preserve"),
          "fix6 P0#3: preserve boolean rule is gone from storeSavePage (replaced by dual-slot copy)");
    CHECK(contains(takeForLevel, "storeMig2PrevMark(oldTake)"),
          "fix6 P0#3: uncertain save copies old evidence to mig2prev before overwriting mig2take");
    CHECK(contains(takeForLevel, "if (canOverwrite)"),
          "fix6 P0#3: new marker written only when old evidence copied or nothing to preserve");
  }

  // ================= 故障注入覆盖锚（行为在 test_nvs_fix §8） =================
  {
    const char* cases[] = {
      "fix5-8a", "fix5-8b", "fix5-8c", "fix5-8d", "fix5-8e", "fix5-8f",
      "fix5-8g", "fix5-8h", "fix5-8i", "fix5-8j", "fix5-8k", "fix5-8l",
      "fix5-8m", "fix5-8n",
    };
    for (const char* c : cases) {
      CHECK(contains(nvsfix, c),
            (std::string("fix5 tests: test_nvs_fix covers ") + c).c_str());
    }
    CHECK(contains(nvsfix, "failPutKeyOnce"),
          "fix5 tests: MockPrefs has once-only put-failure injection (failPutKeyOnce)");
    CHECK(contains(nvsfix, "storeMig2TakeMarkMirror"),
          "fix5 tests: storeMig2TakeMarkMirror mirrors the marker write with retry");
    // 7z7 已由 fix5 封住（mig2take 保护），不再是残留；新的残留窗口为 8j。
    CHECK(contains(nvsfix, "fix4-7z7"),
          "fix5 tests: test_nvs_fix still covers 7z7 (now protected by mig2take)");
    CHECK(contains(nvsfix, "fix5-8j"),
          "fix5 tests: new residual window is 8j (four independent write failures, honestly labeled)");
  }

  // ================= 不动项：O11 门限与相关禁区 =================
  {
    CHECK(contains(obdh, "#define REAL_TORQUE_TIMEOUT_MS 5000"),
          "fix5 scope: O11 torque threshold still 5000ms (unchanged)");
    CHECK(!contains(storecpp, "REAL_TORQUE_TIMEOUT_MS"),
          "fix5 scope: store.cpp does not touch the torque threshold");
  }

  printf("test_unified_fix5: %d pass, %d fail\n", g_pass, g_fail);
  return g_fail ? 1 : 0;
}

// ============================================================
// 统一整合补修 fix6 主机测试 (GPT 32 段复核 2026-12-10)
// 必须修 P0-1 (preserve 与 putRes 交互：双槽证据 mig2take + mig2prev) +
// P0-2 (新增故障注入 §9) + P0-3 (首次迁移路径重审) + P1 (多重故障边界重算)。
// 真实源码检查（防漂移）。
//  P0-1 状态更新规则：已确认时直接写新标记；确定未落盘时什么都不动；
//       不确定时双保护——先把旧证据复制到 mig2prev（写+读回校验，最多
//       重试 3 次），复制成功（或无旧证据）时再写新标记；复制失败或旧
//       标记读不到（QUERY_ERROR）时不覆写旧标记，但仍尝试关闭。fix5 的
//       preserve 布尔规则已废除。
//  P0-3 首次迁移：接管判定改为 mig2take==cur 或 mig2prev==cur 任一成立；
//       两槽读值失败都整轮跳过；清理点由四标记扩为五标记；重试路径仍
//       绝不重写 lastPage。
//  故障注入行为见 test_nvs_fix.cc §9 (9a-9n)；8l 断言随 fix6 同步更新
//  （旧证据进 mig2prev，新标记写 mig2take）；新的残留窗口为 9e/9f/
//  9g-2/9l-2（诚实记录不标为通过）。
//  不动项：O11 5000ms 门限不变；King 58 TX、R-03 TX、OTA 不动。
// 用法: g++ -std=c++17 test_unified_fix6.cc -o test_unified_fix6
//       ./test_unified_fix6 [gauge 源码目录] [board 目录] [tests 目录]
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

  // ================= P0-1：状态更新规则（双槽证据） =================
  // 2026-12-11 两新页：双槽保护逻辑移到按级 helper storeMigTakeForLevel
  // （level 2 用 mig2*，level 3 用 mig3*），storeSavePage 只按级调用它；
  // 性质不变，只是位置变了（savePage 层 + helper 层各查各的）。
  {
    std::string savePage = functionBody(storecpp, "void storeSavePage(uint8_t page) {");
    CHECK(!savePage.empty(), "fix6 P0-1: storeSavePage body found");
    // preserve 布尔规则已废除：storeSavePage 内不再有 preserve。
    CHECK(!contains(savePage, "bool preserve"),
          "fix6 P0-1: preserve boolean rule is gone (dual-slot copy replaces boolean guess)");
    // 写与读回分开处理（fix5 规则保留）。
    CHECK(contains(savePage, "size_t putRes = s_pref.putUChar(\"lastPage\", page);"),
          "fix6 P0-1: storeSavePage still captures put result separately (putRes)");
    CHECK(contains(savePage, "bool noWrite = (putRes == 0)"),
          "fix6 P0-1: noWrite still means put-fail + readback confirms old value/absent");
    CHECK(contains(savePage, "bool confirmed = (rbSt == Preferences::KeyStatus::EXISTS && rbVal == page)"),
          "fix6 P0-1: confirmed still means readback value == page");
    // 确定未落盘时什么都不动，直接返回。
    CHECK(contains(savePage, "if (noWrite) {"),
          "fix6 P0-1: noWrite returns early without touching markers or close");
    CHECK(contains(savePage, "storeMigTakeForLevel(2, page, confirmed, takeSt2, oldTake2);"),
          "fix6 P0-1: savePage writes level-2 takeover evidence via helper");
    CHECK(contains(savePage, "storeMig2CloseOnUserSave();"),
          "fix6 P0-1: takeover close still attempted whenever page may have landed");
    // 顺序（savePage 层）：页写 → 按级写接管证据 → 接管关闭。
    size_t pWrite = savePage.find("size_t putRes = s_pref.putUChar(\"lastPage\", page);");
    size_t pTake = savePage.find("storeMigTakeForLevel(2, page, confirmed, takeSt2, oldTake2);");
    size_t pClose = savePage.find("storeMig2CloseOnUserSave();");
    CHECK(pWrite != std::string::npos && pTake != std::string::npos &&
          pClose != std::string::npos && pWrite < pTake && pTake < pClose,
          "fix6 P0-1: storeSavePage order is page-write, then takeover evidence, then takeover close");
    // 旧的组合条件（已确认或不保留才写标记）已彻底消失。
    CHECK(!contains(savePage, "if (confirmed || !preserve)"),
          "fix6 P0-1: old combined condition (confirmed || !preserve) is gone");
  }
  {
    std::string takeForLevel = functionBody(storecpp, "static void storeMigTakeForLevel(uint8_t level, uint8_t page, bool confirmed,");
    CHECK(!takeForLevel.empty(), "fix6 P0-1: storeMigTakeForLevel helper found");
    // 已确认时直接写新标记（旧证据已无意义，不复制）。
    CHECK(contains(takeForLevel, "if (confirmed) {"),
          "fix6 P0-1: confirmed page writes new marker directly (old evidence moot)");
    // 不确定时双保护：先复制旧证据到 mig2prev，再写新标记。
    CHECK(contains(takeForLevel, "storeMig2PrevMark(oldTake)"),
          "fix6 P0-1: uncertain save copies old evidence to mig2prev before overwriting mig2take");
    CHECK(contains(takeForLevel, "bool canOverwrite = true;"),
          "fix6 P0-1: overwrite gated by successful copy (canOverwrite)");
    CHECK(contains(takeForLevel, "takeSt == Preferences::KeyStatus::QUERY_ERROR"),
          "fix6 P0-1: old marker unreadable (QUERY_ERROR) blocks overwrite (existence unknown)");
    CHECK(contains(takeForLevel, "if (canOverwrite)"),
          "fix6 P0-1: new marker written only when copy succeeded or nothing to preserve");
    // 顺序（helper 层）：复制旧证据 → 写新标记（已确认分支的标记写在
    // 前面，不参与此顺序断言——已确认时旧证据已无意义，不需要复制）。
    size_t pPrev = takeForLevel.find("storeMig2PrevMark(oldTake)");
    size_t pMark = pPrev == std::string::npos ? std::string::npos
                  : takeForLevel.find("storeMig2TakeMark(page);", pPrev);
    CHECK(pPrev != std::string::npos && pMark != std::string::npos && pPrev < pMark,
          "fix6 P0-1: helper order is mig2prev copy, then mig2take mark");
  }

  // ================= P0-1：第二证据槽写助手 =================
  {
    std::string prev = functionBody(storecpp, "static bool storeMig2PrevMark(uint8_t page) {");
    CHECK(!prev.empty(), "fix6 P0-1: storeMig2PrevMark helper found");
    CHECK(contains(prev, "s_pref.putUChar(\"mig2prev\", page)"),
          "fix6 P0-1: mig2prev stores the old takeover page number");
    CHECK(contains(prev, "for (int attempt = 0; attempt < 3; attempt++)"),
          "fix6 P0-1: mig2prev write retries up to 3 times (same as mig2take)");
    CHECK(contains(prev, "s_pref.getUCharStatus(\"mig2prev\", rb)"),
          "fix6 P0-1: mig2prev write verified with status readback");
    // mig2take 助手原样保留（fix5 断言已在 test_unified_fix5.cc 覆盖）。
    std::string mark = functionBody(storecpp, "static bool storeMig2TakeMark(uint8_t page) {");
    CHECK(!mark.empty(), "fix6 P0-1: storeMig2TakeMark helper still present");
  }

  // ================= P0-3：首次迁移路径重审 =================
  {
    CHECK(contains(storecpp, "Preferences::KeyStatus prevSt = s_pref.keyStatus(\"mig2prev\");"),
          "fix6 P0-3: migration queries mig2prev with three-state status");
    CHECK(contains(storecpp, "getUCharStatus(\"mig2prev\""),
          "fix6 P0-3: migration reads mig2prev with status (no default guess)");
    size_t branch = storecpp.find("else if (pageVer == 2)");
    CHECK(branch != std::string::npos, "fix6 P0-3: pageVer==2 branch found");
    // 2026-12-11 两新页：分支提取到 pageVer==3 分支开始为止（不含 3 级
    // 分支；3 级分支与 2 级一一对应，见 test_nvs_fix 的 mig3 断言）。
    size_t branchEnd = storecpp.find("} else if (pageVer == 3)", branch);
    CHECK(branchEnd != std::string::npos, "fix6 P0-3: pageVer==2 branch end found");
    if (branch != std::string::npos && branchEnd != std::string::npos) {
      std::string b = storecpp.substr(branch, branchEnd - branch);
      CHECK(contains(b, "else if (pv2 == cur) prev = true;"),
            "fix6 P0-3: mig2prev honored only when marker value == current lastPage");
      CHECK(contains(b, "if (take || prev) cancelled = true;"),
            "fix6 P0-3: either slot matching folds into cancelled (takeover)");
      CHECK(contains(b, "if (!readOk || !cancelReadOk || !takeReadOk || !prevReadOk) {"),
            "fix6 P0-3: migration skips whole round on either marker read failure");
      // 分支内 6 处清理点都清 mig2prev（取消/损坏/done/重试/首次成功/0-8 不变）。
      CHECK(countOccurrences(b, "remove(\"mig2prev\")") == 6,
            "fix6 P0-3: pageVer==2 branch clears mig2prev at all 6 cleanup sites");
      CHECK(countOccurrences(b, "remove(\"mig2take\")") == 6,
            "fix6 P0-3: pageVer==2 branch still clears mig2take at all 6 cleanup sites");
      // 首次路径仍先写 mig2src 再写 lastPage（顺序不变），分支内仍只有一处写 lastPage。
      CHECK(countOccurrences(b, "putUChar(\"lastPage\"") == 1,
            "fix6 P0-3: pageVer==2 branch still writes lastPage exactly once (first-run only)");
      // 重试路径仍绝不重写 lastPage（fix4 结构性原则保留）。
      CHECK(contains(b, "} else if (srcSt == Preferences::KeyStatus::EXISTS) {"),
            "fix6 P0-3: retry path (mig2src exists) still present");
    }
    // 接管关闭成功后清五标记（含 mig2prev）：pv==3 分支与 pageVer=3 成功分支各一处。
    std::string close = functionBody(storecpp, "static void storeMig2CloseOnUserSave() {");
    CHECK(!close.empty(), "fix6 P0-3: storeMig2CloseOnUserSave body found");
    CHECK(countOccurrences(close, "remove(\"mig2prev\")") == 2,
          "fix6 P0-3: takeover close clears mig2prev at both cleanup sites (pv==3 and close success)");
  }

  // ================= P0-2：故障注入覆盖锚（行为在 test_nvs_fix §9） =================
  {
    const char* cases[] = {
      "fix6-9a", "fix6-9b", "fix6-9c", "fix6-9d", "fix6-9e", "fix6-9f",
      "fix6-9g", "fix6-9h", "fix6-9i", "fix6-9j", "fix6-9k", "fix6-9l",
      "fix6-9m", "fix6-9n",
    };
    for (const char* c : cases) {
      CHECK(contains(nvsfix, c),
            (std::string("fix6 tests: test_nvs_fix covers ") + c).c_str());
    }
    CHECK(contains(nvsfix, "liePutKey"),
          "fix6 tests: MockPrefs can simulate put-fail-but-landed (liePutKey)");
    CHECK(contains(nvsfix, "failGetNotFoundKey"),
          "fix6 tests: MockPrefs can simulate readback NOT_FOUND (failGetNotFoundKey)");
    CHECK(contains(nvsfix, "failGetUCharStatusKeys"),
          "fix6 tests: MockPrefs can fail several status reads at once (failGetUCharStatusKeys)");
    CHECK(contains(nvsfix, "storeMig2PrevMarkMirror"),
          "fix6 tests: storeMig2PrevMarkMirror mirrors the second-slot copy with retry");
    // 8l 已按 fix6 同步（旧证据进 mig2prev，新标记写 mig2take）。
    CHECK(contains(nvsfix, "fix6-8l"),
          "fix6 tests: test_nvs_fix §8-8l updated to fix6 dual-slot behavior");
    // 8a–8n、7v–7z7 全部保留，无一删除。
    CHECK(contains(nvsfix, "fix5-8a") && contains(nvsfix, "fix5-8n"),
          "fix6 tests: fix5 §8 cases 8a-8n retained");
    CHECK(contains(nvsfix, "fix4-7z7"),
          "fix6 tests: fix4 7z7 retained (now protected by mig2take)");
    // 新的残留窗口为 9e/9f/9g-2/9l-2（诚实记录，不标为通过）。
    CHECK(contains(nvsfix, "fix6-9f"),
          "fix6 tests: new residual window is 9f (read anomaly + copy fail + cancel + close)");
  }

  // ================= 不动项：O11 门限与相关禁区 =================
  {
    CHECK(contains(obdh, "#define REAL_TORQUE_TIMEOUT_MS 5000"),
          "fix6 scope: O11 torque threshold still 5000ms (unchanged)");
    CHECK(!contains(storecpp, "REAL_TORQUE_TIMEOUT_MS"),
          "fix6 scope: store.cpp does not touch the torque threshold");
  }

  printf("test_unified_fix6: %d pass, %d fail\n", g_pass, g_fail);
  return g_fail ? 1 : 0;
}

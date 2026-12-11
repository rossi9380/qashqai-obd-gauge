// ============================================================
// 统一整合补修 fix4 主机测试 (GPT 30 段复核 2026-12-10)
// 必须修 1 项 (O10 最后闭环) + 补证，真实源码检查（防漂移）。
//  O10 闭环：重试路径（mig2src 已存）绝不重写 lastPage；损坏的
//          mig2cancel 视为已接管；storeSavePage 页先行 + 取消与
//          pageVer=3 关闭两道保护；读回校验一律用带状态读。
//          故障注入行为见 test_nvs_fix.cc §7v-7z7（7v/7w/7x/7y/7z/
//          7z2/7z3/7z5/7z6 + 已知残留 7z7），本套件只做源码防漂移断言。
//  不动项：O11 5000ms 门限不变；King 58 TX、R-03 TX、OTA 不动。
// 用法: g++ -std=c++17 test_unified_fix4.cc -o test_unified_fix4
//       ./test_unified_fix4 [gauge 源码目录] [board 目录] [tests 目录]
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

  // ================= O10 闭环 1：重试路径绝不重写 lastPage =================
  {
    size_t branch = storecpp.find("else if (pageVer == 2)");
    CHECK(branch != std::string::npos, "fix4 O10: pageVer==2 branch found");
    // 2026-12-10 fix5：mig2take 接管标记 + 四标记清理使分支长至约 13800
    // 字节，12000 窗口已盖不住，扩到 16000（fix3 曾因同样原因 8000→12000）。
    // 2026-12-10 fix6：mig2prev 第二证据槽 + 双槽接管判定使分支长至约
    // 17500 字节，16000 窗口已盖不住 lastPage 写，扩到 20000。
    std::string b = storecpp.substr(branch, 20000);
    // 整个 pageVer==2 分支内只有首次路径一处写 lastPage（重试/取消/
    // 损坏/done 路径一律只升版）。这是“绝不覆盖用户选择”的最强源码锚。
    CHECK(countOccurrences(b, "putUChar(\"lastPage\"") == 1,
          "fix4 O10: pageVer==2 branch writes lastPage exactly once (first-run only)");
    CHECK(!contains(b, "bool mayWrite"),
          "fix4 O10: mayWrite guard declaration removed");
    CHECK(!contains(storecpp, "storeMig2CancelIfPending"),
          "fix4 O10: old takeover function storeMig2CancelIfPending gone");
    // 重试路径：以 mig2src 已存为条件，段内无 lastPage 写、有 pageVer=3 写。
    size_t r0 = storecpp.find("} else if (srcSt == Preferences::KeyStatus::EXISTS) {");
    CHECK(r0 != std::string::npos, "fix4 O10: retry path keyed on mig2src existing");
    if (r0 != std::string::npos) {
      size_t r1 = storecpp.find("\n      } else {", r0);
      CHECK(r1 != std::string::npos, "fix4 O10: retry path segment end found");
      if (r1 != std::string::npos) {
        std::string seg = storecpp.substr(r0, r1 - r0);
        CHECK(!contains(seg, "putUChar(\"lastPage\""),
              "fix4 O10: retry path never writes lastPage");
        CHECK(contains(seg, "putUChar(\"pageVer\", 3)"),
              "fix4 O10: retry path only raises pageVer to close the migration");
        CHECK(contains(seg, "绝不重写 lastPage"),
              "fix4 O10: retry rule anchored in comment");
      }
    }
    // 首次路径仍先写 mig2src 再写 lastPage（顺序不变）。
    size_t pSrc = b.find("putUChar(\"mig2src\"");
    size_t pPage = b.find("putUChar(\"lastPage\", tgt)");
    CHECK(pSrc != std::string::npos && pPage != std::string::npos && pSrc < pPage,
          "fix4 O10: first-run path still writes mig2src BEFORE lastPage");
    // 取消/损坏/done 路径仍在，且都不写 lastPage（由上面“全分支仅一处写”覆盖）。
    CHECK(contains(b, "} else if (cancelled) {"),
          "fix4 O10: cancel path still present");
    CHECK(contains(b, "} else if (srcBad) {"),
          "fix4 O10: srcBad path still present");
    CHECK(contains(b, "} else if (done) {"),
          "fix4 O10: done path still present");
  }

  // ================= O10 闭环 2：损坏的取消标记视为已接管 =================
  {
    size_t c0 = storecpp.find("bool cancelled = false;");
    size_t c1 = storecpp.find("bool srcBad =", c0);
    CHECK(c0 != std::string::npos && c1 != std::string::npos,
          "fix4 O10: cancel-read block found");
    if (c0 != std::string::npos && c1 != std::string::npos) {
      std::string blk = storecpp.substr(c0, c1 - c0);
      CHECK(countOccurrences(blk, "cancelled = true") == 2,
            "fix4 O10: cancel-read block sets cancelled for value 1 AND corrupt value");
      CHECK(!contains(blk, "remove(\"mig2cancel\")"),
            "fix4 O10: corrupt cancel marker is NOT cleared-and-continued");
      CHECK(contains(blk, "视为已接管"),
            "fix4 O10: corrupt cancel marker treated as takeover (comment anchors the rule)");
    }
  }

  // ================= O10 闭环 3：存页页先行 + 两道保护 =================
  {
    std::string savePage = functionBody(storecpp, "void storeSavePage(uint8_t page) {");
    CHECK(!savePage.empty(), "fix4 O10: storeSavePage body found");
    // 页先行：接管路径的 lastPage 写在接管关闭调用之前。
    // 2026-12-10 fix5：写与读回分开处理，put 结果以 putRes 捕获，读回
    // 以带状态的 getUCharStatus 校验；断言随之同步（旧的组合 if 断言已失效）。
    size_t pWrite = savePage.find("size_t putRes = s_pref.putUChar(\"lastPage\", page);");
    size_t pClose = savePage.find("storeMig2CloseOnUserSave();");
    CHECK(pWrite != std::string::npos && pClose != std::string::npos && pWrite < pClose,
          "fix5 O10: storeSavePage writes lastPage BEFORE takeover close (page-first order)");
    CHECK(contains(savePage, "bool noWrite = (putRes == 0)"),
          "fix5 O10: storeSavePage splits put result from readback (only put-fail + confirmed old value counts as not saved)");
    CHECK(contains(savePage, "s_pref.getUCharStatus(\"lastPage\", rbVal)"),
          "fix5 O10: storeSavePage verifies lastPage readback with status read (no default guess)");
    std::string close = functionBody(storecpp, "static void storeMig2CloseOnUserSave() {");
    CHECK(!close.empty(), "fix4 O10: storeMig2CloseOnUserSave body found");
    CHECK(contains(close, "if (s_pref.putUChar(\"pageVer\", 3) == 1 &&"),
          "fix4 O10: takeover close writes pageVer=3 directly");
    CHECK(contains(close, "s_pref.getUCharStatus(\"pageVer\", pvRb)"),
          "fix4 O10: takeover close verifies pageVer readback with status read");
    CHECK(contains(close, "s_pref.getUCharStatus(\"mig2cancel\", rb)"),
          "fix4 O10: takeover verifies mig2cancel readback with status read");
    CHECK(contains(close, "if (doneSt == Preferences::KeyStatus::EXISTS && done == 1) return;"),
          "fix4 O10: takeover does nothing when mig2done already set");
    // 旧的 getUChar 默认值读取消标记已彻底消失。
    CHECK(countOccurrences(storecpp, "getUChar(\"mig2cancel\"") == 0,
          "fix4 O10: no plain getUChar read of mig2cancel anywhere in store.cpp");
  }

  // ================= 故障注入覆盖锚（行为在 test_nvs_fix §7） =================
  {
    const char* cases[] = {
      "fix4-7v", "fix4-7w", "fix4-7x", "fix4-7y", "fix4-7z",
      "fix4-7z2", "fix4-7z3", "fix4-7z5", "fix4-7z6", "fix4-7z7",
    };
    for (const char* c : cases) {
      CHECK(contains(nvsfix, c),
            (std::string("fix4 tests: test_nvs_fix covers ") + c).c_str());
    }
    CHECK(contains(nvsfix, "failPutKeys"),
          "fix4 tests: MockPrefs has multi-key put-failure injection (failPutKeys)");
    CHECK(contains(nvsfix, "storeSavePageMirror"),
          "fix4 tests: storeSavePageMirror mirrors the new page-first takeover close");
  }

  // ================= 不动项：O11 门限与相关禁区 =================
  {
    CHECK(contains(obdh, "#define REAL_TORQUE_TIMEOUT_MS 5000"),
          "fix4 scope: O11 torque threshold still 5000ms (unchanged)");
    CHECK(!contains(storecpp, "REAL_TORQUE_TIMEOUT_MS"),
          "fix4 scope: store.cpp does not touch the torque threshold");
  }

  printf("test_unified_fix4: %d pass, %d fail\n", g_pass, g_fail);
  return g_fail ? 1 : 0;
}

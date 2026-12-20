// fix29 B 组主机测试 (2026-12-14)
//  1) Mode 01 应答模块锁定: 只认 ECM 0x7E8, 非 7E8 累计 3 次无
//     7E8 才回退锁定, 回退后每 30s 全窗口复核 7E8。
//  2) DTC 快照: 读码暂存, 完整成功才提交; 超时/不完整保留上次
//     成功快照。读/清操作互斥, 重入返回 BUSY 且不发送。
// 真编译 obd.h 纯逻辑段 (OBD_PURE_ONLY, 不镜像) + obd.cpp 源码
// 防漂移断言 (接线顺序: BUSY 在发送前、暂存解析、bool 兼容版)。
// 用法: g++ -std=c++17 -I<gauge> test_fix29b.cc -o test_fix29b
//       ./test_fix29b [gauge 源码目录]
#include <cstdio>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <sstream>
#include <string>

#define OBD_PURE_ONLY
#include "obd.h"
using namespace obdlogic;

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

// 模拟一查: 依次喂合法应答帧 ID, 窗口到期结算。
// 返回采纳的 ID (0=本查无采纳)。
static uint16_t simQuery(Mode01Responder& s, uint32_t now,
                         const uint16_t* ids, int n) {
  Mode01QueryCtx ctx = mode01BeginQuery(s, now);
  uint16_t stash = 0;
  for (int i = 0; i < n; i++) {
    Mode01FrameAction act = mode01OnFrame(s, ctx, ids[i]);
    if (act == Mode01FrameAction::ACCEPT) return ids[i];
    if (act == Mode01FrameAction::STASH) stash = ids[i];
  }
  if (mode01OnTimeout(s, ctx, now + 150)) return stash;
  return 0;
}

static DtcSnapshot makeSnap(uint8_t count, const char* c0, const char* c1,
                            bool ok, bool inc, uint8_t neg, uint32_t ms) {
  DtcSnapshot s;
  s.count = count;
  if (c0) snprintf(s.codes[0], 6, "%s", c0);
  if (c1) snprintf(s.codes[1], 6, "%s", c1);
  s.readOk = ok;
  s.incomplete = inc;
  s.negNrc = neg;
  s.readMs = ms;
  return s;
}

int main(int argc, char** argv) {
  const std::string gauge = argc > 1 ? argv[1] : ".";
  const uint16_t kEcm = 0x7E8, kTcm = 0x7E9, kOther = 0x7EA;

  // ---------- 1a: ECM 在场, TCM 先到也不采纳 ----------
  {
    Mode01Responder s;
    uint16_t ids[] = {kTcm, kEcm};
    CHECK(simQuery(s, 1000, ids, 2) == kEcm, "1a TCM first, ECM adopted");
    CHECK(s.lockedId == kEcm, "1a locked ECM");
    uint16_t ids2[] = {kTcm};
    CHECK(simQuery(s, 2000, ids2, 1) == 0, "1a locked ECM ignores TCM");
    uint16_t ids3[] = {kTcm, kEcm};
    CHECK(simQuery(s, 3000, ids3, 2) == kEcm, "1a locked ECM still adopts ECM");
    CHECK(!mode01WaitFullWindow(s, 4000), "1a locked ECM no full-window wait");
  }
  // ECM 首帧即锁定 (正常实车路径, 无额外等待)
  {
    Mode01Responder s;
    uint16_t ids[] = {kEcm};
    CHECK(simQuery(s, 1000, ids, 1) == kEcm, "1a ECM first adopted");
    CHECK(s.lockedId == kEcm, "1a ECM first locked");
  }
  // 7E8 否定/短帧证据锁定 ECM, 候选证据清零
  {
    Mode01Responder s;
    uint16_t ids[] = {kTcm};
    CHECK(simQuery(s, 1000, ids, 1) == 0, "1a candidate sample not adopted");
    CHECK(s.candidateHits == 1 && s.lockedId == 0, "1a candidate hit 1");
    mode01NoteEcmPresent(s);  // 7E8 否定帧
    CHECK(s.lockedId == kEcm && s.candidateHits == 0,
          "1a ECM present note locks ECM, clears candidate");
  }

  // ---------- 1b: ECM 非 7E8 回退: 3 次无 7E8 才锁 ----------
  {
    Mode01Responder s;
    uint16_t ids[] = {kTcm};
    CHECK(simQuery(s, 1000, ids, 1) == 0, "1b hit1 sample not adopted");
    CHECK(s.lockedId == 0 && s.candidateHits == 1, "1b hit1 not locked");
    CHECK(simQuery(s, 2000, ids, 1) == 0, "1b hit2 sample not adopted");
    CHECK(s.lockedId == 0 && s.candidateHits == 2, "1b hit2 not locked");
    CHECK(simQuery(s, 3000, ids, 1) == 0, "1b locking query sample not adopted");
    CHECK(s.lockedId == kTcm, "1b locked fallback after 3 hits");
    CHECK(simQuery(s, 4000, ids, 1) == kTcm, "1b fallback adopted after lock");
    uint16_t other[] = {kOther};
    CHECK(simQuery(s, 5000, other, 1) == 0, "1b fallback ignores other module");
  }
  // 候选 ID 变化重新累计; 间隔 >10s 证据过期重新累计
  {
    Mode01Responder s;
    uint16_t tcm[] = {kTcm}, other[] = {kOther};
    simQuery(s, 1000, tcm, 1);
    simQuery(s, 2000, tcm, 1);
    simQuery(s, 3000, other, 1);
    CHECK(s.lockedId == 0 && s.candidateId == kOther && s.candidateHits == 1,
          "1b candidate switch restarts count");
    simQuery(s, 3000 + 10001, other, 1);
    CHECK(s.lockedId == 0 && s.candidateHits == 1,
          "1b stale candidate evidence expires");
    simQuery(s, 3000 + 11001, other, 1);
    simQuery(s, 3000 + 12001, other, 1);
    CHECK(s.lockedId == kOther, "1b relocks after fresh 3 hits");
  }
  // 无应答不累计候选 (ECU 未醒不误锁)
  {
    Mode01Responder s;
    CHECK(simQuery(s, 1000, nullptr, 0) == 0, "1b silence no adopt");
    CHECK(s.candidateHits == 0 && s.lockedId == 0, "1b silence no evidence");
  }
  // millis 回绕: 候选间隔与复核间隔用无符号差
  {
    Mode01Responder s;
    uint16_t ids[] = {kTcm};
    simQuery(s, 0xFFFFFF00u, ids, 1);
    simQuery(s, 0x00000100u, ids, 1);
    CHECK(s.candidateHits == 2, "1b candidate gap survives millis wrap");
  }

  // ---------- 1c: 回退锁定后 30s 复核 7E8 ----------
  {
    Mode01Responder s;
    uint16_t tcm[] = {kTcm};
    simQuery(s, 1000, tcm, 1);
    simQuery(s, 2000, tcm, 1);
    simQuery(s, 3000, tcm, 1);  // 锁定, lastRecheck=3150
    CHECK(s.lockedId == kTcm, "1c fallback locked");
    CHECK(!mode01WaitFullWindow(s, 20000), "1c no recheck before 30s");
    CHECK(mode01WaitFullWindow(s, 3150 + 30000), "1c recheck due at 30s");
    // 复核查 ECM 出现 (TCM 先到): 改锁 ECM 并采纳 ECM
    uint16_t both[] = {kTcm, kEcm};
    CHECK(simQuery(s, 3150 + 30000, both, 2) == kEcm,
          "1c recheck adopts ECM over stash");
    CHECK(s.lockedId == kEcm, "1c recheck relocks ECM");
  }
  {
    // 复核查无 ECM: 暂存帧到期采纳, 不丢数据, 下一复核再等 30s
    Mode01Responder s;
    uint16_t tcm[] = {kTcm};
    simQuery(s, 1000, tcm, 1);
    simQuery(s, 2000, tcm, 1);
    simQuery(s, 3000, tcm, 1);
    CHECK(simQuery(s, 3150 + 30000, tcm, 1) == kTcm,
          "1c recheck without ECM adopts stash at timeout");
    CHECK(s.lockedId == kTcm, "1c stays fallback");
    CHECK(!mode01WaitFullWindow(s, 3150 + 30000 + 1000),
          "1c next recheck 30s later");
  }
  // 复位 (换波特率/进出监听) 清锁定与证据
  {
    Mode01Responder s;
    uint16_t ids[] = {kEcm};
    simQuery(s, 1000, ids, 1);
    mode01Reset(s);
    CHECK(s.lockedId == 0 && s.candidateHits == 0, "1c reset clears lock");
  }

  // ---------- 2a: DTC 快照提交 ----------
  {
    DtcSnapshot pub = makeSnap(2, "P0461", "P0300", true, false, 0, 1000);
    // 超时 (暂存空): 保留快照, 只更新 incomplete/neg
    DtcSnapshot staging;
    CHECK(dtcCommitAttempt(pub, staging, 31000) == DtcReadResult::FAIL,
          "2a timeout returns FAIL");
    CHECK(pub.count == 2 && strcmp(pub.codes[0], "P0461") == 0 &&
              pub.readOk && pub.readMs == 1000,
          "2a timeout keeps last good snapshot");
    CHECK(!pub.incomplete && pub.negNrc == 0, "2a timeout attempt state");
    // 不完整 (部分码): 不覆盖, incomplete 置位供上层拒绝清码
    DtcSnapshot partial = makeSnap(1, "P9999", nullptr, true, true, 0, 0);
    CHECK(dtcCommitAttempt(pub, partial, 32000) == DtcReadResult::INCOMPLETE,
          "2a incomplete returns INCOMPLETE");
    CHECK(pub.count == 2 && strcmp(pub.codes[0], "P0461") == 0 &&
              pub.readMs == 1000 && pub.incomplete,
          "2a incomplete keeps snapshot, sets incomplete");
    // 否定响应: 保留快照, negNrc 记录
    DtcSnapshot neg = makeSnap(0, nullptr, nullptr, false, false, 0x31, 0);
    CHECK(dtcCommitAttempt(pub, neg, 33000) == DtcReadResult::FAIL,
          "2a neg returns FAIL");
    CHECK(pub.count == 2 && pub.negNrc == 0x31 && !pub.incomplete,
          "2a neg keeps snapshot, records NRC");
    // 完整成功 0 码 (清码复读): 整体提交, readMs 刷新
    DtcSnapshot zero = makeSnap(0, nullptr, nullptr, true, false, 0, 0);
    CHECK(dtcCommitAttempt(pub, zero, 34000) == DtcReadResult::OK,
          "2a complete zero returns OK");
    CHECK(pub.count == 0 && pub.readOk && !pub.incomplete &&
              pub.readMs == 34000,
          "2a complete zero commits");
    // 完整成功新码集提交
    DtcSnapshot fresh = makeSnap(1, "P0171", nullptr, true, false, 0, 0);
    CHECK(dtcCommitAttempt(pub, fresh, 35000) == DtcReadResult::OK,
          "2a complete new set OK");
    CHECK(pub.count == 1 && strcmp(pub.codes[0], "P0171") == 0 &&
              pub.readMs == 35000,
          "2a complete new set commits");
  }
  // 首次读取失败: 无快照可保留, readOk 保持 false (不冒充无码)
  {
    DtcSnapshot pub;
    DtcSnapshot staging;
    CHECK(dtcCommitAttempt(pub, staging, 1000) == DtcReadResult::FAIL,
          "2a first timeout FAIL");
    CHECK(!pub.readOk && pub.count == 0 && pub.readMs == 0,
          "2a first timeout no fake snapshot");
  }

  // ---------- 2b: 读/清互斥 ----------
  {
    DtcOpState st;
    CHECK(dtcOpTryBegin(st, DtcOp::READING), "2b read begins");
    CHECK(!dtcOpTryBegin(st, DtcOp::CLEARING),
          "2b clear during read rejected (BUSY)");
    CHECK(!dtcOpTryBegin(st, DtcOp::READING),
          "2b read during read rejected (BUSY)");
    dtcOpEnd(st, DtcOp::CLEARING);  // 错配结束不得释放
    CHECK(st.op == DtcOp::READING, "2b mismatched end does not release");
    dtcOpEnd(st, DtcOp::READING);
    CHECK(st.op == DtcOp::IDLE, "2b read end releases");
    CHECK(dtcOpTryBegin(st, DtcOp::CLEARING), "2b clear begins after read");
    CHECK(!dtcOpTryBegin(st, DtcOp::READING),
          "2b read during clear rejected (BUSY)");
    CHECK(!dtcOpTryBegin(st, DtcOp::CLEARING),
          "2b clear during clear rejected (BUSY)");
    dtcOpEnd(st, DtcOp::CLEARING);
    CHECK(dtcOpTryBegin(st, DtcOp::READING), "2b reusable after clear");
    dtcOpEnd(st, DtcOp::READING);
  }
  // BUSY 与 FAIL/OK 可区分 (枚举值互异)
  CHECK(DtcClearResult::BUSY != DtcClearResult::FAIL &&
            DtcClearResult::BUSY != DtcClearResult::OK,
        "2b clear BUSY distinguishable");
  CHECK(DtcReadResult::BUSY != DtcReadResult::FAIL &&
            DtcReadResult::INCOMPLETE != DtcReadResult::FAIL,
        "2b read BUSY/INCOMPLETE distinguishable");

  // ---------- 源码防漂移断言 ----------
  std::string obdCpp = readFile(gauge + "/obd.cpp");
  std::string obdH = readFile(gauge + "/obd.h");
  CHECK(!obdCpp.empty() && !obdH.empty(), "src obd.cpp/obd.h readable");
  // Mode01 接线
  CHECK(contains(obdCpp, "mode01OnFrame(s_mode01Responder, ctx"),
        "src obdQuery uses responder lock");
  CHECK(contains(obdCpp, "mode01OnTimeout(s_mode01Responder, ctx"),
        "src obdQuery settles stash at timeout");
  CHECK(contains(obdCpp, "mode01NoteEcmPresent(s_mode01Responder)"),
        "src 7E8 neg/short locks ECM");
  CHECK(contains(obdCpp, "mode01Reset(s_mode01Responder)"),
        "src session reset clears responder lock");
  CHECK(contains(obdCpp, "Mode01 responder locked"),
        "src lock transition logged for on-car verify");
  // DTC 暂存: 解析不直写 g_vd, 读开始不清零已发布快照
  CHECK(contains(obdCpp, "obdlogic::DtcSnapshot& staging"),
        "src parseDtcPayload writes staging");
  CHECK(!contains(obdCpp, "g_vd.dtcCount = 0;"),
        "src read start no longer zeroes published count");
  CHECK(contains(obdCpp, "dtcCommitAttempt(published, staging, millis())"),
        "src commit via dtcCommitAttempt");
  // BUSY 在发送前: 清码互斥判定位置须在 Mode 04 发送之前
  {
    size_t clearFn = obdCpp.find("ObdDtcClearResult obdClearDtcEx()");
    size_t guardPos = obdCpp.find("DtcOpGuard guard(obdlogic::DtcOp::CLEARING)",
                                  clearFn);
    size_t txPos = obdCpp.find("tx.data[1] = 0x04;", clearFn);
    CHECK(clearFn != std::string::npos && guardPos != std::string::npos &&
              txPos != std::string::npos && guardPos < txPos,
          "src clear BUSY decided before Mode 04 send");
    CHECK(contains(obdCpp, "return ObdDtcClearResult::BUSY;"),
          "src clear returns BUSY");
    CHECK(contains(obdCpp, "readDtcInternal() != ObdDtcReadResult::OK"),
          "src clear verify uses internal read (no reentry false-fail)");
  }
  // bool 兼容版仅 OK 为 true
  CHECK(contains(obdCpp, "bool obdReadDtc() { return obdReadDtcEx() == ObdDtcReadResult::OK; }"),
        "src bool obdReadDtc compat");
  CHECK(contains(obdCpp, "bool obdClearDtc() { return obdClearDtcEx() == ObdDtcClearResult::OK; }"),
        "src bool obdClearDtc compat");
  CHECK(contains(obdH, "ObdDtcClearResult obdClearDtcEx();"),
        "src header declares Ex clear");
  CHECK(contains(obdH, "ObdDtcReadResult obdReadDtcEx();"),
        "src header declares Ex read");

  printf("test_fix29b: %d pass, %d fail\n", g_pass, g_fail);
  return g_fail ? 1 : 0;
}

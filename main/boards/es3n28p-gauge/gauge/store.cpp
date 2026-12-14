// Copyright (c) 2026 抖音搜索啊赛 (Douyin search Asai) / rossi9380 - Qashqai OBD Gauge (see NOTICE / LICENSE)
// ============================================================
// NVS 持久化 + LittleFS 行车日志
// ============================================================
#include "store.h"
#include "obd.h"  // canIsRecording/canLogName: 清理时跳过录制中的文件
#include <Preferences.h>
#include <LittleFS.h>

static Preferences s_pref;
static bool s_nvsOk = false;  // N2: 本次开机 NVS 初始化是否成功 (storeNvsOk() 供上层查)
static uint32_t s_gpsEpochSavedMs = 0;         // P2-42: 本次开机内保存 GPS 时间的时刻
static bool s_gpsEpochSavedThisBoot = false;   // P2-42: 本次开机是否存过 GPS 时间

static void trimTriplog();  // M2 前置声明
static bool storeLoadBirthday();  // S4 前置声明: storeBegin() 调用, 定义在后

// N2: 报告本次开机 NVS 初始化结果 (storeBegin() 保持 void 接口)。
//   false = begin() 失败, storeBegin 已跳过迁移与全部持久化读取,
//   g_persist 为结构体默认值 (RAM 默认, 不是读回的持久化状态)。
bool storeNvsOk() { return s_nvsOk; }

void storeBegin() {
  // N2: 检查 begin() 返回值。失败时: 打印、不执行迁移、不把 get* 的默认值
  // 当成成功读取的持久化状态 (g_persist 保持结构体默认值), 由上层经
  // storeNvsOk() 知晓 (main.cpp gaugeTaskSetup 打日志)。s_pref 无有效句柄
  // 时后续 put* 均返回 0 (空操作), 不会写坏 NVS。
  if (!s_pref.begin("gauge", false)) {
    Serial.println("[NVS] 初始化失败: Preferences.begin() 返回 false, 跳过迁移与持久化读取");
    s_nvsOk = false;
    return;
  }
  s_nvsOk = true;
  s_gpsEpochSavedThisBoot = false;  // 重启后上次保存时刻未知, 推算禁用 (见 tripLogSample)
  g_persist.lastPage      = s_pref.getUChar("lastPage", 0);
  // 页序迁移 (只做一次, pageVer 键区分)。
  //   V-B 规则 (保留作兼容): 无 pageVer 键 = V-A.5 或更早存量, 旧值 2-5 一律 +4
  //     (2=GT3 3=Retro 4=Radar 5=Diag -> 6/7/8/9), 0/1 不变, 写 pageVer=1。
  //   二期新增一级: 迁移结果若为 9 (V-B 的诊断页) -> 11; pageVer==1 的板子
  //     (V-B) 若 lastPage==9 -> 11, 0-8 不变; 完成后先回写 lastPage 再写 pageVer=2
  //     (先写 lastPage: 单键写是原子的, 两写之间断电时 pageVer 仍为 0, 下次重跑迁移)。
  //   等价: V-A.5 lastPage 5 (诊断) -> 9 -> 11; V-A.5 lastPage 2 (GT3) -> 6 (不变);
  //     V-B lastPage 9 (诊断) -> 11; V-B lastPage 0-8 不变。
  //   二期阶段 5 版从未烧录, 不存在跑旧二期的板子, 无需处理旧二期 lastPage==5 (小智)。
  //   2026-12-08 简表前移一级 (pageVer==2 -> 3): 已跑过 50438429 版固件的板子,
  //     旧二期页号 9=小智 -> 10, 10=诊断 -> 11, 11=简表 -> 9, 0-8 不变;
  //     不做这级迁移时旧 lastPage=10 (诊断) 会被新固件读成小智页 (F1 虽会兜底回
  //     King, 但丢了用户原来的诊断页), 旧 lastPage=9 (小智) 会被读成简表页
  //     (F1 本应回落 King 却进了简表), 旧 lastPage=11 (简表) 会被读成诊断页。
  //     失败处理与 N1 同款: 任意一步写/读回校验失败时不置 pageVer=3, 下次开机重跑。
  uint8_t pageVer = s_pref.getUChar("pageVer", 0);
  // N1: 每步 putUChar 查返回值 + 读回核对 (putUChar 成功返回写入长度 1,
  // 失败返回 0, 见 preferences_compat.cc; 读回用 0xFF 哨兵默认, 键不
  // 存在即判不一致)。lastPage 写失败时不置 pageVer=2, 下次开机重跑迁移
  // (RAM 仍用迁移后值显示本趟, NVS 保持旧值)。
  if (pageVer == 0) {
    if (g_persist.lastPage >= 2 && g_persist.lastPage <= 5)
      g_persist.lastPage += 4;
    if (g_persist.lastPage == 9) g_persist.lastPage = 11;  // 二期: V-B 诊断 9 -> 11
    bool ok = s_pref.putUChar("lastPage", g_persist.lastPage) == 1 &&
              s_pref.getUChar("lastPage", 0xFF) == g_persist.lastPage;
    if (!ok) {
      Serial.printf("[NVS] 迁移失败: lastPage=%u 写/读回校验失败, pageVer 保持 0 (下次开机重试)\n",
                    g_persist.lastPage);
    } else if (s_pref.putUChar("pageVer", 2) != 1 ||
               s_pref.getUChar("pageVer", 0xFF) != 2) {
      Serial.printf("[NVS] 迁移失败: pageVer 写/读回校验失败, pageVer 保持 0 (下次开机重试)\n");
    }
  } else if (pageVer == 1) {
    // V-B 存量板: 只有诊断页 9 需要后移两位, 其余 0-8 不变。
    bool ok = true;
    if (g_persist.lastPage == 9) {
      g_persist.lastPage = 11;
      ok = s_pref.putUChar("lastPage", g_persist.lastPage) == 1 &&
           s_pref.getUChar("lastPage", 0xFF) == g_persist.lastPage;
      if (!ok)
        Serial.printf("[NVS] 迁移失败: lastPage=11 写/读回校验失败, pageVer 保持 1 (下次开机重试)\n");
    }
    if (ok && (s_pref.putUChar("pageVer", 2) != 1 ||
               s_pref.getUChar("pageVer", 0xFF) != 2))
      Serial.printf("[NVS] 迁移失败: pageVer 写/读回校验失败, pageVer 保持 1 (下次开机重试)\n");
  } else if (pageVer == 2) {
    // 2026-12-08 简表前移: 旧二期 9=小智 -> 10, 10=诊断 -> 11, 11=简表 -> 9;
    // 0-8 不变。旧 lastPage=11 (简表) -> 9 时 RAM 与 NVS 取值一致 (不触发 F1, 简表正常恢复)。
    // 2026-12-10 fix2 (GPT 28 段): 旧实现非幂等——9→10→11→9 是 3-循环置换,
    // lastPage 写成功而 pageVer 写失败时下次启动会再迁移一次 (9→10→11→9 循环)。
    // 重设计 (双标记, 任意单步失败均可安全重试, 不循环、不丢用户选择):
    //   mig2src  = 迁移源页号 (9/10/11), 动 lastPage 之前先写 + 读回校验;
    //   mig2done = 1 表示 lastPage 已按 mig2src 迁移完 (写 + 读回校验)。
    //   重试时: mig2done 已置 -> 不碰 lastPage (只升 pageVer; 迁移后用户换页
    //     的选择不受影响)。
    //   pageVer==3 成功后顺手清掉两标记 (删失败只记日志, 残留键无害:
    //   pageVer==3 不再读它们; 未来再加迁移级须另起键名, 不得复用)。
    //   残余风险 (fix2 原文，已由 fix3/fix4 修复，见下)：须 mig2done 与
    //   pageVer 两次写失败 + 其间用户换到源页才触发；重试可能把用户换到
    //   的源页再迁一次。fix2 曾称“后果只是一次恢复页不对，按一次键即回，
    //   且下次启动自愈”——GPT 29 段不接受：所谓自愈只是迁移状态收敛，不
    //   是用户选择恢复。fix3 见下一段。
    // 2026-12-10 fix4 (GPT 30 段 O10 闭环)：fix3 的取消标记仍有断电窗口——
    // 取消写失败/读值失败后用户只切一次页即断电，下次启动仍可能把源页
    // 迁走（7r 只覆盖“下次换页重试”）。根因：NVS 单键写是原子的，多键
    // 无事务，“迁移中断前未写 lastPage”与“用户事后主动切到源页”两种
    // 状态在 NVS 里完全相同，无法区分。因此 fix4 改规则本身，不再依赖
    // 取消标记作唯一保护：
    //   1) 重试路径 (mig2src 已存 = 迁移已尝试过)：绝不重写 lastPage，
    //      只升 pageVer 关迁移、清标记。首次路径 (mig2src 不存在 = 本次
    //      迁移从未写过 lastPage，先写源标记再写 lastPage 的顺序保证)
    //      仍可安全迁移。代价：mig2src 写后、lastPage 写前断电的亚毫秒
    //      窗口内 lastPage 仍是旧映射值，本次恢复页可能不对一次（用户按
    //      一次键即回，之后选择永久保留）；该窗口是唯一残留，且后果只是
    //      错一页。fix2 的 mayWrite 守卫随之删除（重试不再写 lastPage，
    //      首次路径 migSrc==cur 恒成立，守卫无意义）。
    //   2) 取消标记损坏 (非 1)：不再清除后继续迁移，视为已接管（只升
    //      pageVer，不动 lastPage）——损坏本身就是接管尝试或 NVS 异常的
    //      痕迹，用户接管优先。
    //   3) storeSavePage() 改“页先行”顺序：先写 lastPage 并读回校验，
    //      成功后再写 mig2cancel=1、另写 pageVer=3 直接关闭迁移（二者
    //      任一成功即可保护选择；读回校验一律用带状态的 getUCharStatus，
    //      异常返回不得被误认为取消成功）。mig2done 已置时不做任何操作。
    //   仍残留的理论窗口（三独立写失败，见 fix4 报告 §9）：首次迁移写
    //   mig2src 失败 + 用户换页时取消写失败 + 关闭写失败，且其间用户
    //   换页、下次启动首次路径重跑。单点或双点故障均不能覆盖用户选择；
    //   三点齐败等价于 NVS 持续写失败（此时 lastPage 持久化本身已坏）。
    // 2026-12-10 fix5 (GPT 31 段 P0)：fix4 仍有一条更直接的路径——
    // storeSavePage 把“读回校验失败”当成“页面没有落盘”：put 成功但读
    // 回失败时直接 return、不关闭迁移，下次启动首次路径可能覆盖刚保存
    // 的用户选择（只需一次读回异常，不需三重故障）；接管关闭在 pageVer/
    // mig2done 读值失败时直接 return，同样会跳过已保存页面的保护。
    // 补修：(1) 写与读回分开处理——只有“put 失败且读回确认旧值/键不
    // 存在”才算确定未落盘，其余一律按可能已保存并尝试关闭；(2) 接管
    // 关闭的读值失败不再整体跳过——pageVer 读失败时仍写取消标记，
    // mig2done 读失败时仍尝试取消与关闭；(3) 新增独立接管标记
    // mig2take，存用户保存的页号（写在页确认/可能落盘后，见
    // storeSavePage），迁移分支只在 mig2take==当前 lastPage 时才视为
    // 接管（页号一致才证明保存确实落盘；不一致时忽略，无假阳性）。
    // 残留见 fix5 报告 §5：须 mig2take 写失败（3 次重试均失败）+ 取消
    // 写失败 + 关闭写失败 + 首次 mig2src 写失败，下次启动首次路径才
    // 可能重跑；单点故障均不能覆盖用户选择。
    // 2026-12-10 fix6 (GPT 32 段 P0)：fix5 的 preserve 规则与 putRes 组合
    // 有漏洞——旧证据 mig2take=9/lastPage=9 已存在、用户切到 10、put
    // 成功但读回 QUERY_ERROR 时 preserve=true 拦住新标记不写；取消与
    // 关闭再失败，重启后旧标记与新页不一致，首次迁移可能再映射 10。
    // 该路径未经过 mig2take 三次写失败，不在 fix5 的四重故障残留里。
    // 根因：单个标记只能存一个页号，“新页可能已落盘”与“旧证据已验证”
    // 两种不确定状态无法用一个布尔值同时保护。fix6 改结构，不调布尔：
    // 新增第二证据槽 mig2prev（存旧接管页号）：不确定的保存先把旧证据
    // 复制到 mig2prev（写+读回校验，最多重试 3 次），再写新标记
    // mig2take=新页；复制失败或旧标记读不到时不覆写旧标记（已验证的旧
    // 证据不被无依据摧毁），但仍尝试关闭。迁移分支接管判定改为
    // mig2take==cur 或 mig2prev==cur 任一成立；清理点由四标记扩为五标记。
    // 残留见 fix6 报告 §5：新窗口仍须多重独立失败叠加（读回异常 +
    // 复制写失败 + 取消 + 关闭 + mig2src 不存在），单点故障不能覆盖选择。
    //   RAM 取值约定 (与旧分支一致): 只要本次判定要迁移, RAM 即取目标值,
    //   与 NVS 写成功与否无关 (本趟显示用); NVS 失败时下次启动按标记重试。
    //   (pageVer==0/==1 分支不受此缺陷影响: 两者的映射是幂等函数——输出值
    //   再套一次映射不变 (0 分支输出 0/1/6/7/8/10/11, 1 分支输出 11), 故
    //   lastPage 写成功而 pageVer 写失败时下次重跑不改变已迁移值; 见测试 §7o。)
    uint8_t cur = g_persist.lastPage;
    Preferences::KeyStatus srcSt = s_pref.keyStatus("mig2src");
    Preferences::KeyStatus doneSt = s_pref.keyStatus("mig2done");
    Preferences::KeyStatus cancelSt = s_pref.keyStatus("mig2cancel");
    Preferences::KeyStatus takeSt = s_pref.keyStatus("mig2take");  // fix5: 独立接管标记（存页号）
    Preferences::KeyStatus prevSt = s_pref.keyStatus("mig2prev");  // fix6: 第二证据槽（旧接管页号）
    if (srcSt == Preferences::KeyStatus::QUERY_ERROR ||
        doneSt == Preferences::KeyStatus::QUERY_ERROR ||
        cancelSt == Preferences::KeyStatus::QUERY_ERROR ||
        takeSt == Preferences::KeyStatus::QUERY_ERROR ||
        prevSt == Preferences::KeyStatus::QUERY_ERROR) {
      Serial.println("[NVS] 迁移跳过: 迁移标记查询失败, pageVer 保持 2 (下次开机重试)");
    } else {
      // fix3: 标记值一律用带状态的 getUCharStatus 读。旧 getUChar 默认值
      // 会把"读值失败"混成真实数据 (mig2done 读失败得 0 被当成未完成，
      // mig2src 读失败得 0xFF 被当成损坏标记)。任一标记读值失败时整轮
      // 跳过 (pageVer 保持 2，下次开机重试)，不猜、不写。
      uint8_t src = 0xFF;
      bool done = false;
      bool readOk = true;
      if (srcSt == Preferences::KeyStatus::EXISTS) {
        if (s_pref.getUCharStatus("mig2src", src) != Preferences::KeyStatus::EXISTS)
          readOk = false;
      }
      if (doneSt == Preferences::KeyStatus::EXISTS) {
        uint8_t d = 0;
        if (s_pref.getUCharStatus("mig2done", d) != Preferences::KeyStatus::EXISTS)
          readOk = false;
        else done = (d == 1);
      }
      // fix3 O10 + fix4 (GPT 30 段边界 B): 用户接管取消标记。mig2cancel=1
      // 表示迁移未完成期间用户已主动切页 (storeSavePage 写)，迁移事务
      // 失效：下次启动只升 pageVer，不再改写 lastPage。读值失败时整轮
      // 跳过；损坏值 (非 1) 不再清除后继续正常迁移——损坏本身就是接管
      // 尝试或 NVS 异常的痕迹，按“用户接管优先”视为已取消（只升版，
      // 不动 lastPage；标记由取消路径成功后统一清理）。
      bool cancelled = false;
      bool cancelReadOk = true;
      if (cancelSt == Preferences::KeyStatus::EXISTS) {
        uint8_t cv = 0;
        if (s_pref.getUCharStatus("mig2cancel", cv) != Preferences::KeyStatus::EXISTS)
          cancelReadOk = false;
        else if (cv == 1) cancelled = true;
        else {
          Serial.printf("[NVS] 迁移取消标记损坏: mig2cancel=%u, 视为已接管\n", cv);
          cancelled = true;
        }
      }
      bool srcBad = (srcSt == Preferences::KeyStatus::EXISTS) &&
                    !(src == 9 || src == 10 || src == 11);
      // fix5: 独立接管标记 mig2take（存用户保存的页号，见 storeSavePage）。
      // 只在标记值 == 当前 lastPage 时才视为接管——页号一致才证明保存
      // 确实落盘；不一致时忽略（页写失败/读回说谎时标记是旧的，页未落盘，
      // 此时 lastPage 仍是旧映射值，应正常迁移，无假阳性）。损坏值（非
      // 页号）同样因不一致而被忽略，不按 fix4 边界 B 视为接管——mig2take
      // 的有效性由“值==页”校验，不由“存在”推断。
      // fix6: 第二证据槽 mig2prev（存旧接管页号，见 storeSavePage 不确定
      // 保存的双保护）。与 mig2take 同款校验：只在值 == 当前 lastPage
      // 时才视为接管；不一致时忽略。两槽任一匹配即接管——新页落盘时
      // mig2take 匹配，旧页仍在时 mig2prev 匹配；两者都不匹配时才走
      // 首次/重试迁移。损坏值（非页号）同样因不一致而被忽略。
      bool take = false;
      bool takeReadOk = true;
      if (takeSt == Preferences::KeyStatus::EXISTS) {
        uint8_t tv = 0;
        if (s_pref.getUCharStatus("mig2take", tv) != Preferences::KeyStatus::EXISTS)
          takeReadOk = false;
        else if (tv == cur) take = true;
      }
      bool prev = false;
      bool prevReadOk = true;
      if (prevSt == Preferences::KeyStatus::EXISTS) {
        uint8_t pv2 = 0;
        if (s_pref.getUCharStatus("mig2prev", pv2) != Preferences::KeyStatus::EXISTS)
          prevReadOk = false;
        else if (pv2 == cur) prev = true;
      }
      if (take || prev) cancelled = true;
      if (!readOk || !cancelReadOk || !takeReadOk || !prevReadOk) {
        Serial.println("[NVS] 迁移跳过: 迁移标记读值失败, pageVer 保持 2 (下次开机重试)");
      } else if (cancelled) {
        // 用户已接管页面选择：只升 pageVer，不动 lastPage；成功后清五标记。
        if (s_pref.putUChar("pageVer", 3) == 1 &&
            s_pref.getUChar("pageVer", 0xFF) == 3) {
          s_pref.remove("mig2src");
          s_pref.remove("mig2done");
          s_pref.remove("mig2cancel");
          s_pref.remove("mig2take");
          s_pref.remove("mig2prev");
        } else {
          Serial.println("[NVS] 迁移失败: pageVer 写/读回校验失败, pageVer 保持 2 (下次开机重试)");
        }
      } else if (srcBad) {
        // 标记损坏 (写时已读回校验, 理论上不应出现): 源未知, 不动 lastPage,
        // 只升 pageVer 关迁移, 顺手清掉损坏标记。
        Serial.printf("[NVS] 迁移标记损坏: mig2src=%u, 跳过 lastPage 迁移\n", src);
        if (s_pref.putUChar("pageVer", 3) == 1 &&
            s_pref.getUChar("pageVer", 0xFF) == 3) {
          s_pref.remove("mig2src");
          s_pref.remove("mig2done");
          s_pref.remove("mig2cancel");
          s_pref.remove("mig2take");
          s_pref.remove("mig2prev");
        } else {
          Serial.println("[NVS] 迁移失败: pageVer 写/读回校验失败, pageVer 保持 2 (下次开机重试)");
        }
      } else if (done) {
        // 已迁移完 (上次 lastPage 与 mig2done 都写成功, 只差 pageVer): 不碰
        // lastPage, 只升 pageVer; 成功后清标记。
        if (s_pref.putUChar("pageVer", 3) == 1 &&
            s_pref.getUChar("pageVer", 0xFF) == 3) {
          s_pref.remove("mig2src");
          s_pref.remove("mig2done");
          s_pref.remove("mig2cancel");
          s_pref.remove("mig2take");
          s_pref.remove("mig2prev");
        } else {
          Serial.println("[NVS] 迁移失败: pageVer 写/读回校验失败, pageVer 保持 2 (下次开机重试)");
        }
      } else if (srcSt == Preferences::KeyStatus::EXISTS) {
        // fix4 (GPT 30 段 O10 闭环): 重试路径——迁移已尝试过 (mig2src 已
        // 落盘) 但未完成。此时 NVS 里的 lastPage 无法区分“迁移中断前未
        // 写”与“用户事后主动切到源页”，两者状态完全相同；任何重写都
        // 可能覆盖用户选择。因此重试时绝不重写 lastPage，只升 pageVer
        // 关迁移、清标记。代价见分支头注释：mig2src 写后、lastPage 写
        // 前断电的亚毫秒窗口内，本次恢复页可能不对一次（用户按一次键
        // 即回，之后选择永久保留）。fix2 的 mayWrite 守卫随之删除。
        if (s_pref.putUChar("pageVer", 3) == 1 &&
            s_pref.getUChar("pageVer", 0xFF) == 3) {
          s_pref.remove("mig2src");
          s_pref.remove("mig2done");
          s_pref.remove("mig2cancel");
          s_pref.remove("mig2take");
          s_pref.remove("mig2prev");
        } else {
          Serial.println("[NVS] 迁移失败: pageVer 写/读回校验失败, pageVer 保持 2 (下次开机重试)");
        }
      } else {
        // 首次路径: mig2src 不存在，证明本次迁移从未写过 lastPage
        // （先写源标记再写 lastPage 的顺序保证），cur 必是旧映射值，
        // 可安全迁移。
        uint8_t migSrc = cur;
        uint8_t tgt = migSrc;
        if (tgt == 9) tgt = 10;
        else if (tgt == 10) tgt = 11;
        else if (tgt == 11) tgt = 9;
        bool needMove = (migSrc == 9 || migSrc == 10 || migSrc == 11);
        if (!needMove) {
          // 0-8 不变: 只升 pageVer (原有行为, 本身幂等)。成功后清掉可能
          // 残留的接管标记 (fix5: mig2take 只在 ver==2 分支被读, pageVer==3 后无用)。
          if (s_pref.putUChar("pageVer", 3) != 1 ||
              s_pref.getUChar("pageVer", 0xFF) != 3)
            Serial.println("[NVS] 迁移失败: pageVer 写/读回校验失败, pageVer 保持 2 (下次开机重试)");
          else {
            s_pref.remove("mig2take");
            s_pref.remove("mig2prev");
          }
        } else {
          // RAM 先取目标值 (与旧分支一致, 写失败也不影响本趟显示)。
          g_persist.lastPage = tgt;
          bool ok = true;
          // 先存源标记 (写 + 读回校验); 失败则本轮跳过, lastPage 不动。
          if (s_pref.putUChar("mig2src", migSrc) != 1 ||
              s_pref.getUChar("mig2src", 0xFF) != migSrc) {
            Serial.println("[NVS] 迁移失败: mig2src 写/读回校验失败, pageVer 保持 2 (下次开机重试)");
            ok = false;
          }
          if (ok) {
            // 写 lastPage = 目标 (写 + 读回校验)。
            if (s_pref.putUChar("lastPage", tgt) != 1 ||
                s_pref.getUChar("lastPage", 0xFF) != tgt) {
              Serial.println("[NVS] 迁移失败: lastPage 写/读回校验失败, pageVer 保持 2 (下次开机重试)");
              ok = false;
            }
          }
          if (ok) {
            // 记完成标记 (写 + 读回校验); 即使这步失败仍继续升 pageVer——
            // pageVer 若成功, 迁移即关闭, 残留标记无害 (下次不再读)。
            if (s_pref.putUChar("mig2done", 1) != 1 ||
                s_pref.getUChar("mig2done", 0xFF) != 1)
              Serial.println("[NVS] 迁移告警: mig2done 写/读回校验失败, 仍尝试升 pageVer");
          }
          if (ok) {
            if (s_pref.putUChar("pageVer", 3) == 1 &&
                s_pref.getUChar("pageVer", 0xFF) == 3) {
              s_pref.remove("mig2src");
              s_pref.remove("mig2done");
              s_pref.remove("mig2cancel");
              s_pref.remove("mig2take");
              s_pref.remove("mig2prev");
            } else {
              Serial.println("[NVS] 迁移失败: pageVer 写/读回校验失败, pageVer 保持 2 (下次开机重试)");
            }
          }
        }
      }
    }
  } else if (pageVer == 3) {
    // fix10 2026-12-11 删变体/Radar/HUD + 新增转速页 (pageVer==3 -> 8): 12 页直达 12 页
    //   (直达, 跳过 fix4 的 13 页中间态)。0-7 不变 (King 0, Moto 1, Arc 2,
    //   Round 3->3 弧形新页, Health 4, GPS 5, GT3 6, Retro 7);
    //   Radar 8->7 Retro (折相邻); Simple 9->8, Xiaozhi 10->9, Diag 11->10。
    //   防御: 12/13 不应出现在 12 页板上; 若出现 (旧 3->4 已写过 14 页值),
    //   按 14->11 规则折回 (12->9 小智, 13->10 诊断), 不当成坏值丢弃。
    //   映射非幂等 (1->2->3...), 须与 pageVer==2 分支 (mig2) 同款五标记保护,
    //   结构与之一一对应 (mig3src/mig3done/mig3cancel/mig3take/mig3prev),
    //   仲裁 A 同款 (storeSavePage 把 pv==3 也当待处理, 见 storeSavePage)。
    //   标记语义与 mig2 完全相同, 详见 pageVer==2 分支头注释 (fix2-fix6);
    //   此处只写 mig3 的差异点, 不重复 fix 史。
    //   RAM 取值约定与旧分支一致: 只要本次判定要迁移, RAM 即取目标值。
    uint8_t cur = g_persist.lastPage;
    Preferences::KeyStatus srcSt = s_pref.keyStatus("mig3src");
    Preferences::KeyStatus doneSt = s_pref.keyStatus("mig3done");
    Preferences::KeyStatus cancelSt = s_pref.keyStatus("mig3cancel");
    Preferences::KeyStatus takeSt = s_pref.keyStatus("mig3take");
    Preferences::KeyStatus prevSt = s_pref.keyStatus("mig3prev");
    if (srcSt == Preferences::KeyStatus::QUERY_ERROR ||
        doneSt == Preferences::KeyStatus::QUERY_ERROR ||
        cancelSt == Preferences::KeyStatus::QUERY_ERROR ||
        takeSt == Preferences::KeyStatus::QUERY_ERROR ||
        prevSt == Preferences::KeyStatus::QUERY_ERROR) {
      Serial.println("[NVS] 迁移跳过: 迁移标记查询失败, pageVer 保持 3 (下次开机重试)");
    } else {
      uint8_t src = 0xFF;
      bool done = false;
      bool readOk = true;
      if (srcSt == Preferences::KeyStatus::EXISTS) {
        if (s_pref.getUCharStatus("mig3src", src) != Preferences::KeyStatus::EXISTS)
          readOk = false;
      }
      if (doneSt == Preferences::KeyStatus::EXISTS) {
        uint8_t d = 0;
        if (s_pref.getUCharStatus("mig3done", d) != Preferences::KeyStatus::EXISTS)
          readOk = false;
        else done = (d == 1);
      }
      bool cancelled = false;
      bool cancelReadOk = true;
      if (cancelSt == Preferences::KeyStatus::EXISTS) {
        uint8_t cv = 0;
        if (s_pref.getUCharStatus("mig3cancel", cv) != Preferences::KeyStatus::EXISTS)
          cancelReadOk = false;
        else if (cv == 1) cancelled = true;
        else {
          Serial.printf("[NVS] 迁移取消标记损坏: mig3cancel=%u, 视为已接管\n", cv);
          cancelled = true;
        }
      }
      bool srcBad = (srcSt == Preferences::KeyStatus::EXISTS) &&
                    !(src >= 1 && src <= 13);
      bool take = false;
      bool takeReadOk = true;
      if (takeSt == Preferences::KeyStatus::EXISTS) {
        uint8_t tv = 0;
        if (s_pref.getUCharStatus("mig3take", tv) != Preferences::KeyStatus::EXISTS)
          takeReadOk = false;
        else if (tv == cur) take = true;
      }
      bool prev = false;
      bool prevReadOk = true;
      if (prevSt == Preferences::KeyStatus::EXISTS) {
        uint8_t pv2 = 0;
        if (s_pref.getUCharStatus("mig3prev", pv2) != Preferences::KeyStatus::EXISTS)
          prevReadOk = false;
        else if (pv2 == cur) prev = true;
      }
      if (take || prev) cancelled = true;
      if (!readOk || !cancelReadOk || !takeReadOk || !prevReadOk) {
        Serial.println("[NVS] 迁移跳过: 迁移标记读值失败, pageVer 保持 3 (下次开机重试)");
      } else if (cancelled) {
        // 用户已接管页面选择: 只升 pageVer, 不动 lastPage; 成功后清五标记。
        if (s_pref.putUChar("pageVer", 8) == 1 &&
            s_pref.getUChar("pageVer", 0xFF) == 8) {
          s_pref.remove("mig3src");
          s_pref.remove("mig3done");
          s_pref.remove("mig3cancel");
          s_pref.remove("mig3take");
          s_pref.remove("mig3prev");
        } else {
          Serial.println("[NVS] 迁移失败: pageVer 写/读回校验失败, pageVer 保持 3 (下次开机重试)");
        }
      } else if (srcBad) {
        // 标记损坏 (写时已读回校验, 理论上不应出现): 源未知, 不动 lastPage,
        // 只升 pageVer 关迁移, 顺手清掉损坏标记。
        Serial.printf("[NVS] 迁移标记损坏: mig3src=%u, 跳过 lastPage 迁移\n", src);
        if (s_pref.putUChar("pageVer", 8) == 1 &&
            s_pref.getUChar("pageVer", 0xFF) == 8) {
          s_pref.remove("mig3src");
          s_pref.remove("mig3done");
          s_pref.remove("mig3cancel");
          s_pref.remove("mig3take");
          s_pref.remove("mig3prev");
        } else {
          Serial.println("[NVS] 迁移失败: pageVer 写/读回校验失败, pageVer 保持 3 (下次开机重试)");
        }
      } else if (done) {
        // 已迁移完 (上次 lastPage 与 mig3done 都写成功, 只差 pageVer): 不碰
        // lastPage, 只升 pageVer; 成功后清标记。
        if (s_pref.putUChar("pageVer", 8) == 1 &&
            s_pref.getUChar("pageVer", 0xFF) == 8) {
          s_pref.remove("mig3src");
          s_pref.remove("mig3done");
          s_pref.remove("mig3cancel");
          s_pref.remove("mig3take");
          s_pref.remove("mig3prev");
        } else {
          Serial.println("[NVS] 迁移失败: pageVer 写/读回校验失败, pageVer 保持 3 (下次开机重试)");
        }
      } else if (srcSt == Preferences::KeyStatus::EXISTS) {
        // 重试路径 (fix4 同款): 迁移已尝试过 (mig3src 已落盘) 但未完成。
        // 此时 NVS 里的 lastPage 无法区分“迁移中断前未写”与“用户事后主动
        // 切到源页”, 任何重写都可能覆盖用户选择。因此重试时绝不重写
        // lastPage, 只升 pageVer 关迁移、清标记。
        if (s_pref.putUChar("pageVer", 8) == 1 &&
            s_pref.getUChar("pageVer", 0xFF) == 8) {
          s_pref.remove("mig3src");
          s_pref.remove("mig3done");
          s_pref.remove("mig3cancel");
          s_pref.remove("mig3take");
          s_pref.remove("mig3prev");
        } else {
          Serial.println("[NVS] 迁移失败: pageVer 写/读回校验失败, pageVer 保持 3 (下次开机重试)");
        }
      } else {
        // 首次路径: mig3src 不存在, 证明本次迁移从未写过 lastPage
        // (先写源标记再写 lastPage 的顺序保证), cur 必是旧映射值, 可安全迁移。
        uint8_t migSrc = cur;
        uint8_t tgt = migSrc;
        // fix10 直达 12 页 (复合映射: 旧 12 页 -> fix8 11 页 -> fix9 13 页)
        if (tgt == 0) tgt = 0;
        else if (tgt <= 3) tgt = tgt + 1;  // Moto1->2 Arc2->3 Round3->4 弧形新页
        else if (tgt <= 7) tgt = tgt + 2;  // Health4->6 GPS5->7 GT3 6->8 Retro7->9
        else if (tgt == 8) tgt = 9;  // Radar 8 折到 Retro 9
        else if (tgt <= 11) tgt = tgt + 1;  // Simple9->10 Xiaozhi10->11 Diag11->12
        else if (tgt == 12) tgt = 11;  // 防御: 旧 14 页值 12=小智
        else if (tgt == 13) tgt = 12;  // 防御: 旧 14 页值 13=诊断
        // fix10 删 HUD 主页: fix9 目标页号 >=2 减 1 (HUD 1 不再产生)。
        if (tgt >= 2) tgt = tgt - 1;
        bool needMove = (tgt != migSrc);
        if (!needMove) {
          // 0 不变: 只升 pageVer。成功后清掉可能
          // 残留的接管标记 (mig3take 只在 ver==3 分支被读, pageVer==6 后无用)。
          if (s_pref.putUChar("pageVer", 8) != 1 ||
              s_pref.getUChar("pageVer", 0xFF) != 8)
            Serial.println("[NVS] 迁移失败: pageVer 写/读回校验失败, pageVer 保持 3 (下次开机重试)");
          else {
            s_pref.remove("mig3take");
            s_pref.remove("mig3prev");
          }
        } else {
          // RAM 先取目标值 (与旧分支一致, 写失败也不影响本趟显示)。
          g_persist.lastPage = tgt;
          bool ok = true;
          // 先存源标记 (写 + 读回校验); 失败则本轮跳过, lastPage 不动。
          if (s_pref.putUChar("mig3src", migSrc) != 1 ||
              s_pref.getUChar("mig3src", 0xFF) != migSrc) {
            Serial.println("[NVS] 迁移失败: mig3src 写/读回校验失败, pageVer 保持 3 (下次开机重试)");
            ok = false;
          }
          if (ok) {
            // 写 lastPage = 目标 (写 + 读回校验)。
            if (s_pref.putUChar("lastPage", tgt) != 1 ||
                s_pref.getUChar("lastPage", 0xFF) != tgt) {
              Serial.println("[NVS] 迁移失败: lastPage 写/读回校验失败, pageVer 保持 3 (下次开机重试)");
              ok = false;
            }
          }
          if (ok) {
            // 记完成标记 (写 + 读回校验); 即使这步失败仍继续升 pageVer——
            // pageVer 若成功, 迁移即关闭, 残留标记无害 (下次不再读)。
            if (s_pref.putUChar("mig3done", 1) != 1 ||
                s_pref.getUChar("mig3done", 0xFF) != 1)
              Serial.println("[NVS] 迁移告警: mig3done 写/读回校验失败, 仍尝试升 pageVer");
          }
          if (ok) {
            if (s_pref.putUChar("pageVer", 8) == 1 &&
                s_pref.getUChar("pageVer", 0xFF) == 8) {
              s_pref.remove("mig3src");
              s_pref.remove("mig3done");
              s_pref.remove("mig3cancel");
              s_pref.remove("mig3take");
              s_pref.remove("mig3prev");
            } else {
              Serial.println("[NVS] 迁移失败: pageVer 写/读回校验失败, pageVer 保持 3 (下次开机重试)");
            }
          }
        }
      }
    }
  } else if (pageVer == 4) {
    // fix10 2026-12-11 删变体/Radar/HUD + 新增转速页 (pageVer==4 -> 8): 14 页直达 12 页
    //   (直达, 跳过 fix4 的 13 页中间态)。
    //   King 0->0, 变体 1->0 King (折相邻), Moto 2->1, Arc 3->2,
    //   Round 4->3 / 弧形新页 5->3, Health 6->4, GPS 7->5, GT3 8->6,
    //   Retro 9->7, Radar 10->7 Retro (折相邻), Simple 11->8,
    //   Xiaozhi 12->9, Diag 13->10。
    //   映射非幂等, 须与 pageVer==2/3 分支同款五标记保护,
    //   结构与之一一对应 (mig4src/mig4done/mig4cancel/mig4take/mig4prev),
    //   仲裁 A 同款 (storeSavePage 把 pv==4 也当待处理, 见 storeSavePage)。
    //   标记语义与 mig2 完全相同, 详见 pageVer==2 分支头注释 (fix2-fix6);
    //   此处只写 mig4 的差异点, 不重复 fix 史。
    //   RAM 取值约定与旧分支一致: 只要本次判定要迁移, RAM 即取目标值。
    uint8_t cur = g_persist.lastPage;
    Preferences::KeyStatus srcSt = s_pref.keyStatus("mig4src");
    Preferences::KeyStatus doneSt = s_pref.keyStatus("mig4done");
    Preferences::KeyStatus cancelSt = s_pref.keyStatus("mig4cancel");
    Preferences::KeyStatus takeSt = s_pref.keyStatus("mig4take");
    Preferences::KeyStatus prevSt = s_pref.keyStatus("mig4prev");
    if (srcSt == Preferences::KeyStatus::QUERY_ERROR ||
        doneSt == Preferences::KeyStatus::QUERY_ERROR ||
        cancelSt == Preferences::KeyStatus::QUERY_ERROR ||
        takeSt == Preferences::KeyStatus::QUERY_ERROR ||
        prevSt == Preferences::KeyStatus::QUERY_ERROR) {
      Serial.println("[NVS] 迁移跳过: 迁移标记查询失败, pageVer 保持 4 (下次开机重试)");
    } else {
      uint8_t src = 0xFF;
      bool done = false;
      bool readOk = true;
      if (srcSt == Preferences::KeyStatus::EXISTS) {
        if (s_pref.getUCharStatus("mig4src", src) != Preferences::KeyStatus::EXISTS)
          readOk = false;
      }
      if (doneSt == Preferences::KeyStatus::EXISTS) {
        uint8_t d = 0;
        if (s_pref.getUCharStatus("mig4done", d) != Preferences::KeyStatus::EXISTS)
          readOk = false;
        else done = (d == 1);
      }
      bool cancelled = false;
      bool cancelReadOk = true;
      if (cancelSt == Preferences::KeyStatus::EXISTS) {
        uint8_t cv = 0;
        if (s_pref.getUCharStatus("mig4cancel", cv) != Preferences::KeyStatus::EXISTS)
          cancelReadOk = false;
        else if (cv == 1) cancelled = true;
        else {
          Serial.printf("[NVS] 迁移取消标记损坏: mig4cancel=%u, 视为已接管\n", cv);
          cancelled = true;
        }
      }
      bool srcBad = (srcSt == Preferences::KeyStatus::EXISTS) &&
                    !(src >= 5 && src <= 13);
      bool take = false;
      bool takeReadOk = true;
      if (takeSt == Preferences::KeyStatus::EXISTS) {
        uint8_t tv = 0;
        if (s_pref.getUCharStatus("mig4take", tv) != Preferences::KeyStatus::EXISTS)
          takeReadOk = false;
        else if (tv == cur) take = true;
      }
      bool prev = false;
      bool prevReadOk = true;
      if (prevSt == Preferences::KeyStatus::EXISTS) {
        uint8_t pv2 = 0;
        if (s_pref.getUCharStatus("mig4prev", pv2) != Preferences::KeyStatus::EXISTS)
          prevReadOk = false;
        else if (pv2 == cur) prev = true;
      }
      if (take || prev) cancelled = true;
      if (!readOk || !cancelReadOk || !takeReadOk || !prevReadOk) {
        Serial.println("[NVS] 迁移跳过: 迁移标记读值失败, pageVer 保持 4 (下次开机重试)");
      } else if (cancelled) {
        // 用户已接管页面选择: 只升 pageVer, 不动 lastPage; 成功后清五标记。
        if (s_pref.putUChar("pageVer", 8) == 1 &&
            s_pref.getUChar("pageVer", 0xFF) == 8) {
          s_pref.remove("mig4src");
          s_pref.remove("mig4done");
          s_pref.remove("mig4cancel");
          s_pref.remove("mig4take");
          s_pref.remove("mig4prev");
        } else {
          Serial.println("[NVS] 迁移失败: pageVer 写/读回校验失败, pageVer 保持 4 (下次开机重试)");
        }
      } else if (srcBad) {
        // 标记损坏 (写时已读回校验, 理论上不应出现): 源未知, 不动 lastPage,
        // 只升 pageVer 关迁移, 顺手清掉损坏标记。
        Serial.printf("[NVS] 迁移标记损坏: mig4src=%u, 跳过 lastPage 迁移\n", src);
        if (s_pref.putUChar("pageVer", 8) == 1 &&
            s_pref.getUChar("pageVer", 0xFF) == 8) {
          s_pref.remove("mig4src");
          s_pref.remove("mig4done");
          s_pref.remove("mig4cancel");
          s_pref.remove("mig4take");
          s_pref.remove("mig4prev");
        } else {
          Serial.println("[NVS] 迁移失败: pageVer 写/读回校验失败, pageVer 保持 4 (下次开机重试)");
        }
      } else if (done) {
        // 已迁移完 (上次 lastPage 与 mig4done 都写成功, 只差 pageVer): 不碰
        // lastPage, 只升 pageVer; 成功后清标记。
        if (s_pref.putUChar("pageVer", 8) == 1 &&
            s_pref.getUChar("pageVer", 0xFF) == 8) {
          s_pref.remove("mig4src");
          s_pref.remove("mig4done");
          s_pref.remove("mig4cancel");
          s_pref.remove("mig4take");
          s_pref.remove("mig4prev");
        } else {
          Serial.println("[NVS] 迁移失败: pageVer 写/读回校验失败, pageVer 保持 4 (下次开机重试)");
        }
      } else if (srcSt == Preferences::KeyStatus::EXISTS) {
        // 重试路径 (fix4 同款): 迁移已尝试过 (mig4src 已落盘) 但未完成。
        // 此时 NVS 里的 lastPage 无法区分“迁移中断前未写”与“用户事后主动
        // 切到源页”, 任何重写都可能覆盖用户选择。因此重试时绝不重写
        // lastPage, 只升 pageVer 关迁移、清标记。
        if (s_pref.putUChar("pageVer", 8) == 1 &&
            s_pref.getUChar("pageVer", 0xFF) == 8) {
          s_pref.remove("mig4src");
          s_pref.remove("mig4done");
          s_pref.remove("mig4cancel");
          s_pref.remove("mig4take");
          s_pref.remove("mig4prev");
        } else {
          Serial.println("[NVS] 迁移失败: pageVer 写/读回校验失败, pageVer 保持 4 (下次开机重试)");
        }
      } else {
        // 首次路径: mig4src 不存在, 证明本次迁移从未写过 lastPage
        // (先写源标记再写 lastPage 的顺序保证), cur 必是旧映射值, 可安全迁移。
        uint8_t migSrc = cur;
        uint8_t tgt = migSrc;
        // fix10 直达 12 页 (复合映射)
        if (tgt <= 1) tgt = 0;  // King 0 / 变体 1 折到 King 0
        else if (tgt <= 3) tgt = tgt;  // Moto 2 / Arc 3 不变
        else if (tgt <= 5) tgt = 4;  // Round 4 / 弧形新页 5 -> 弧形新页 4
        else if (tgt <= 9) tgt = tgt;  // Health6 GPS7 GT3 8 Retro9 不变
        else if (tgt == 10) tgt = 9;  // Radar 10 折到 Retro 9
        else if (tgt <= 13) tgt = tgt - 1;  // Simple11->10 Xiaozhi12->11 Diag13->12
        // fix10 删 HUD 主页: fix9 目标页号 >=2 减 1 (HUD 1 不再产生)。
        if (tgt >= 2) tgt = tgt - 1;
        bool needMove = (tgt != migSrc);
        if (!needMove) {
          // 0 不变: 只升 pageVer。成功后清掉可能
          // 残留的接管标记 (mig4take 只在 ver==4 分支被读, pageVer==6 后无用)。
          if (s_pref.putUChar("pageVer", 8) != 1 ||
              s_pref.getUChar("pageVer", 0xFF) != 8)
            Serial.println("[NVS] 迁移失败: pageVer 写/读回校验失败, pageVer 保持 4 (下次开机重试)");
          else {
            s_pref.remove("mig4take");
            s_pref.remove("mig4prev");
          }
        } else {
          // RAM 先取目标值 (与旧分支一致, 写失败也不影响本趟显示)。
          g_persist.lastPage = tgt;
          bool ok = true;
          // 先存源标记 (写 + 读回校验); 失败则本轮跳过, lastPage 不动。
          if (s_pref.putUChar("mig4src", migSrc) != 1 ||
              s_pref.getUChar("mig4src", 0xFF) != migSrc) {
            Serial.println("[NVS] 迁移失败: mig4src 写/读回校验失败, pageVer 保持 4 (下次开机重试)");
            ok = false;
          }
          if (ok) {
            // 写 lastPage = 目标 (写 + 读回校验)。
            if (s_pref.putUChar("lastPage", tgt) != 1 ||
                s_pref.getUChar("lastPage", 0xFF) != tgt) {
              Serial.println("[NVS] 迁移失败: lastPage 写/读回校验失败, pageVer 保持 4 (下次开机重试)");
              ok = false;
            }
          }
          if (ok) {
            // 记完成标记 (写 + 读回校验); 即使这步失败仍继续升 pageVer——
            // pageVer 若成功, 迁移即关闭, 残留标记无害 (下次不再读)。
            if (s_pref.putUChar("mig4done", 1) != 1 ||
                s_pref.getUChar("mig4done", 0xFF) != 1)
              Serial.println("[NVS] 迁移告警: mig4done 写/读回校验失败, 仍尝试升 pageVer");
          }
          if (ok) {
            if (s_pref.putUChar("pageVer", 8) == 1 &&
                s_pref.getUChar("pageVer", 0xFF) == 8) {
              s_pref.remove("mig4src");
              s_pref.remove("mig4done");
              s_pref.remove("mig4cancel");
              s_pref.remove("mig4take");
              s_pref.remove("mig4prev");
            } else {
              Serial.println("[NVS] 迁移失败: pageVer 写/读回校验失败, pageVer 保持 4 (下次开机重试)");
            }
          }
        }
      }
    }
  } else if (pageVer == 5) {
    // fix10 2026-12-11 删变体/Radar/HUD + 新增转速页 (pageVer==5 -> 8): fix4 13 页直达 12 页。
    //   fix4 板 (13 页) 的存量 lastPage 折回 11 页:
    //   King 0->0, 变体 1->0 King (折相邻), Moto 2->1, Arc 3->2,
    //   弧形新页 4->3, Health 5->4, GPS 6->5, GT3 7->6, Retro 8->7,
    //   Radar 9->7 Retro (折相邻), Simple 10->8, Xiaozhi 11->9, Diag 12->10。
    //   映射非幂等, 须与 pageVer==2/3 分支同款五标记保护,
    //   结构与之一一对应 (mig5src/mig5done/mig5cancel/mig5take/mig5prev),
    //   仲裁 A 同款 (storeSavePage 把 pv==5 也当待处理, 见 storeSavePage)。
    //   标记语义与 mig2 完全相同, 详见 pageVer==2 分支头注释 (fix2-fix6);
    //   此处只写 mig5 的差异点, 不重复 fix 史。
    //   RAM 取值约定与旧分支一致: 只要本次判定要迁移, RAM 即取目标值。
    uint8_t cur = g_persist.lastPage;
    Preferences::KeyStatus srcSt = s_pref.keyStatus("mig5src");
    Preferences::KeyStatus doneSt = s_pref.keyStatus("mig5done");
    Preferences::KeyStatus cancelSt = s_pref.keyStatus("mig5cancel");
    Preferences::KeyStatus takeSt = s_pref.keyStatus("mig5take");
    Preferences::KeyStatus prevSt = s_pref.keyStatus("mig5prev");
    if (srcSt == Preferences::KeyStatus::QUERY_ERROR ||
        doneSt == Preferences::KeyStatus::QUERY_ERROR ||
        cancelSt == Preferences::KeyStatus::QUERY_ERROR ||
        takeSt == Preferences::KeyStatus::QUERY_ERROR ||
        prevSt == Preferences::KeyStatus::QUERY_ERROR) {
      Serial.println("[NVS] 迁移跳过: 迁移标记查询失败, pageVer 保持 5 (下次开机重试)");
    } else {
      uint8_t src = 0xFF;
      bool done = false;
      bool readOk = true;
      if (srcSt == Preferences::KeyStatus::EXISTS) {
        if (s_pref.getUCharStatus("mig5src", src) != Preferences::KeyStatus::EXISTS)
          readOk = false;
      }
      if (doneSt == Preferences::KeyStatus::EXISTS) {
        uint8_t d = 0;
        if (s_pref.getUCharStatus("mig5done", d) != Preferences::KeyStatus::EXISTS)
          readOk = false;
        else done = (d == 1);
      }
      bool cancelled = false;
      bool cancelReadOk = true;
      if (cancelSt == Preferences::KeyStatus::EXISTS) {
        uint8_t cv = 0;
        if (s_pref.getUCharStatus("mig5cancel", cv) != Preferences::KeyStatus::EXISTS)
          cancelReadOk = false;
        else if (cv == 1) cancelled = true;
        else {
          Serial.printf("[NVS] 迁移取消标记损坏: mig5cancel=%u, 视为已接管\n", cv);
          cancelled = true;
        }
      }
      bool srcBad = (srcSt == Preferences::KeyStatus::EXISTS) &&
                    !(src >= 5 && src <= 13);
      bool take = false;
      bool takeReadOk = true;
      if (takeSt == Preferences::KeyStatus::EXISTS) {
        uint8_t tv = 0;
        if (s_pref.getUCharStatus("mig5take", tv) != Preferences::KeyStatus::EXISTS)
          takeReadOk = false;
        else if (tv == cur) take = true;
      }
      bool prev = false;
      bool prevReadOk = true;
      if (prevSt == Preferences::KeyStatus::EXISTS) {
        uint8_t pv2 = 0;
        if (s_pref.getUCharStatus("mig5prev", pv2) != Preferences::KeyStatus::EXISTS)
          prevReadOk = false;
        else if (pv2 == cur) prev = true;
      }
      if (take || prev) cancelled = true;
      if (!readOk || !cancelReadOk || !takeReadOk || !prevReadOk) {
        Serial.println("[NVS] 迁移跳过: 迁移标记读值失败, pageVer 保持 5 (下次开机重试)");
      } else if (cancelled) {
        // 用户已接管页面选择: 只升 pageVer, 不动 lastPage; 成功后清五标记。
        if (s_pref.putUChar("pageVer", 8) == 1 &&
            s_pref.getUChar("pageVer", 0xFF) == 8) {
          s_pref.remove("mig5src");
          s_pref.remove("mig5done");
          s_pref.remove("mig5cancel");
          s_pref.remove("mig5take");
          s_pref.remove("mig5prev");
        } else {
          Serial.println("[NVS] 迁移失败: pageVer 写/读回校验失败, pageVer 保持 5 (下次开机重试)");
        }
      } else if (srcBad) {
        // 标记损坏 (写时已读回校验, 理论上不应出现): 源未知, 不动 lastPage,
        // 只升 pageVer 关迁移, 顺手清掉损坏标记。
        Serial.printf("[NVS] 迁移标记损坏: mig5src=%u, 跳过 lastPage 迁移\n", src);
        if (s_pref.putUChar("pageVer", 8) == 1 &&
            s_pref.getUChar("pageVer", 0xFF) == 8) {
          s_pref.remove("mig5src");
          s_pref.remove("mig5done");
          s_pref.remove("mig5cancel");
          s_pref.remove("mig5take");
          s_pref.remove("mig5prev");
        } else {
          Serial.println("[NVS] 迁移失败: pageVer 写/读回校验失败, pageVer 保持 5 (下次开机重试)");
        }
      } else if (done) {
        // 已迁移完 (上次 lastPage 与 mig5done 都写成功, 只差 pageVer): 不碰
        // lastPage, 只升 pageVer; 成功后清标记。
        if (s_pref.putUChar("pageVer", 8) == 1 &&
            s_pref.getUChar("pageVer", 0xFF) == 8) {
          s_pref.remove("mig5src");
          s_pref.remove("mig5done");
          s_pref.remove("mig5cancel");
          s_pref.remove("mig5take");
          s_pref.remove("mig5prev");
        } else {
          Serial.println("[NVS] 迁移失败: pageVer 写/读回校验失败, pageVer 保持 5 (下次开机重试)");
        }
      } else if (srcSt == Preferences::KeyStatus::EXISTS) {
        // 重试路径 (fix4 同款): 迁移已尝试过 (mig5src 已落盘) 但未完成。
        // 此时 NVS 里的 lastPage 无法区分“迁移中断前未写”与“用户事后主动
        // 切到源页”, 任何重写都可能覆盖用户选择。因此重试时绝不重写
        // lastPage, 只升 pageVer 关迁移、清标记。
        if (s_pref.putUChar("pageVer", 8) == 1 &&
            s_pref.getUChar("pageVer", 0xFF) == 8) {
          s_pref.remove("mig5src");
          s_pref.remove("mig5done");
          s_pref.remove("mig5cancel");
          s_pref.remove("mig5take");
          s_pref.remove("mig5prev");
        } else {
          Serial.println("[NVS] 迁移失败: pageVer 写/读回校验失败, pageVer 保持 5 (下次开机重试)");
        }
      } else {
        // 首次路径: mig5src 不存在, 证明本次迁移从未写过 lastPage
        // (先写源标记再写 lastPage 的顺序保证), cur 必是旧映射值, 可安全迁移。
        uint8_t migSrc = cur;
        uint8_t tgt = migSrc;
        // fix10 直达 12 页 (复合映射, 板上 fix4 13 页存量)
        if (tgt <= 1) tgt = 0;  // King 0 / 变体 1 折到 King 0
        else if (tgt <= 4) tgt = tgt;  // Moto2 Arc3 弧形新页4 不变
        else if (tgt <= 8) tgt = tgt + 1;  // Health5->6 GPS6->7 GT3 7->8 Retro8->9
        else if (tgt == 9) tgt = 9;  // Radar 9 折到 Retro 9
        else if (tgt <= 12) tgt = tgt;  // Simple10 Xiaozhi11 Diag12 不变
        // fix10 删 HUD 主页: fix9 目标页号 >=2 减 1 (HUD 1 不再产生)。
        if (tgt >= 2) tgt = tgt - 1;
        bool needMove = (tgt != migSrc);
        if (!needMove) {
          // 0 不变: 只升 pageVer。成功后清掉可能
          // 残留的接管标记 (mig5take 只在 ver==4 分支被读, pageVer==6 后无用)。
          if (s_pref.putUChar("pageVer", 8) != 1 ||
              s_pref.getUChar("pageVer", 0xFF) != 8)
            Serial.println("[NVS] 迁移失败: pageVer 写/读回校验失败, pageVer 保持 5 (下次开机重试)");
          else {
            s_pref.remove("mig5take");
            s_pref.remove("mig5prev");
          }
        } else {
          // RAM 先取目标值 (与旧分支一致, 写失败也不影响本趟显示)。
          g_persist.lastPage = tgt;
          bool ok = true;
          // 先存源标记 (写 + 读回校验); 失败则本轮跳过, lastPage 不动。
          if (s_pref.putUChar("mig5src", migSrc) != 1 ||
              s_pref.getUChar("mig5src", 0xFF) != migSrc) {
            Serial.println("[NVS] 迁移失败: mig5src 写/读回校验失败, pageVer 保持 5 (下次开机重试)");
            ok = false;
          }
          if (ok) {
            // 写 lastPage = 目标 (写 + 读回校验)。
            if (s_pref.putUChar("lastPage", tgt) != 1 ||
                s_pref.getUChar("lastPage", 0xFF) != tgt) {
              Serial.println("[NVS] 迁移失败: lastPage 写/读回校验失败, pageVer 保持 5 (下次开机重试)");
              ok = false;
            }
          }
          if (ok) {
            // 记完成标记 (写 + 读回校验); 即使这步失败仍继续升 pageVer——
            // pageVer 若成功, 迁移即关闭, 残留标记无害 (下次不再读)。
            if (s_pref.putUChar("mig5done", 1) != 1 ||
                s_pref.getUChar("mig5done", 0xFF) != 1)
              Serial.println("[NVS] 迁移告警: mig5done 写/读回校验失败, 仍尝试升 pageVer");
          }
          if (ok) {
            if (s_pref.putUChar("pageVer", 8) == 1 &&
                s_pref.getUChar("pageVer", 0xFF) == 8) {
              s_pref.remove("mig5src");
              s_pref.remove("mig5done");
              s_pref.remove("mig5cancel");
              s_pref.remove("mig5take");
              s_pref.remove("mig5prev");
            } else {
              Serial.println("[NVS] 迁移失败: pageVer 写/读回校验失败, pageVer 保持 5 (下次开机重试)");
            }
          }
        }
      }
    }
  } else if (pageVer == 6) {
    // fix10 2026-12-11 新增转速页 (pageVer==6 -> 8): 11 页 -> 12 页 (HUD 已删)。
    //   King 0->0, Moto 1->2, Arc 2->3, 弧形新页 3->4, Health 4->6,
    //   GPS 5->7, GT3 6->8, Retro 7->9, Simple 8->10, Xiaozhi 9->11,
    //   Diag 10->12。新页 HUD(1)/转速页(5) 不抢恢复页。
    //   映射非幂等, 五标记保护同 mig5 (mig6src/done/cancel/take/prev),
    //   仲裁 A 同款 (storeSavePage 把 pv==6 也当待处理)。
    uint8_t cur = g_persist.lastPage;
    Preferences::KeyStatus srcSt = s_pref.keyStatus("mig6src");
    Preferences::KeyStatus doneSt = s_pref.keyStatus("mig6done");
    Preferences::KeyStatus cancelSt = s_pref.keyStatus("mig6cancel");
    Preferences::KeyStatus takeSt = s_pref.keyStatus("mig6take");
    Preferences::KeyStatus prevSt = s_pref.keyStatus("mig6prev");
    if (srcSt == Preferences::KeyStatus::QUERY_ERROR ||
        doneSt == Preferences::KeyStatus::QUERY_ERROR ||
        cancelSt == Preferences::KeyStatus::QUERY_ERROR ||
        takeSt == Preferences::KeyStatus::QUERY_ERROR ||
        prevSt == Preferences::KeyStatus::QUERY_ERROR) {
      Serial.println("[NVS] 迁移跳过: 迁移标记查询失败, pageVer 保持 6 (下次开机重试)");
    } else {
      uint8_t src = 0xFF;
      bool done = false;
      bool readOk = true;
      if (srcSt == Preferences::KeyStatus::EXISTS) {
        if (s_pref.getUCharStatus("mig6src", src) != Preferences::KeyStatus::EXISTS)
          readOk = false;
      }
      if (doneSt == Preferences::KeyStatus::EXISTS) {
        uint8_t d = 0;
        if (s_pref.getUCharStatus("mig6done", d) != Preferences::KeyStatus::EXISTS)
          readOk = false;
        else done = (d == 1);
      }
      bool cancelled = false;
      bool cancelReadOk = true;
      if (cancelSt == Preferences::KeyStatus::EXISTS) {
        uint8_t cv = 0;
        if (s_pref.getUCharStatus("mig6cancel", cv) != Preferences::KeyStatus::EXISTS)
          cancelReadOk = false;
        else if (cv == 1) cancelled = true;
        else {
          Serial.printf("[NVS] 迁移取消标记损坏: mig6cancel=%u, 视为已接管\n", cv);
          cancelled = true;
        }
      }
      bool srcBad = (srcSt == Preferences::KeyStatus::EXISTS) &&
                    !(src >= 5 && src <= 13);
      bool take = false;
      bool takeReadOk = true;
      if (takeSt == Preferences::KeyStatus::EXISTS) {
        uint8_t tv = 0;
        if (s_pref.getUCharStatus("mig6take", tv) != Preferences::KeyStatus::EXISTS)
          takeReadOk = false;
        else if (tv == cur) take = true;
      }
      bool prev = false;
      bool prevReadOk = true;
      if (prevSt == Preferences::KeyStatus::EXISTS) {
        uint8_t pv2 = 0;
        if (s_pref.getUCharStatus("mig6prev", pv2) != Preferences::KeyStatus::EXISTS)
          prevReadOk = false;
        else if (pv2 == cur) prev = true;
      }
      if (take || prev) cancelled = true;
      if (!readOk || !cancelReadOk || !takeReadOk || !prevReadOk) {
        Serial.println("[NVS] 迁移跳过: 迁移标记读值失败, pageVer 保持 6 (下次开机重试)");
      } else if (cancelled) {
        // 用户已接管页面选择: 只升 pageVer, 不动 lastPage; 成功后清五标记。
        if (s_pref.putUChar("pageVer", 8) == 1 &&
            s_pref.getUChar("pageVer", 0xFF) == 8) {
          s_pref.remove("mig6src");
          s_pref.remove("mig6done");
          s_pref.remove("mig6cancel");
          s_pref.remove("mig6take");
          s_pref.remove("mig6prev");
        } else {
          Serial.println("[NVS] 迁移失败: pageVer 写/读回校验失败, pageVer 保持 6 (下次开机重试)");
        }
      } else if (srcBad) {
        // 标记损坏 (写时已读回校验, 理论上不应出现): 源未知, 不动 lastPage,
        // 只升 pageVer 关迁移, 顺手清掉损坏标记。
        Serial.printf("[NVS] 迁移标记损坏: mig6src=%u, 跳过 lastPage 迁移\n", src);
        if (s_pref.putUChar("pageVer", 8) == 1 &&
            s_pref.getUChar("pageVer", 0xFF) == 8) {
          s_pref.remove("mig6src");
          s_pref.remove("mig6done");
          s_pref.remove("mig6cancel");
          s_pref.remove("mig6take");
          s_pref.remove("mig6prev");
        } else {
          Serial.println("[NVS] 迁移失败: pageVer 写/读回校验失败, pageVer 保持 6 (下次开机重试)");
        }
      } else if (done) {
        // 已迁移完 (上次 lastPage 与 mig6done 都写成功, 只差 pageVer): 不碰
        // lastPage, 只升 pageVer; 成功后清标记。
        if (s_pref.putUChar("pageVer", 8) == 1 &&
            s_pref.getUChar("pageVer", 0xFF) == 8) {
          s_pref.remove("mig6src");
          s_pref.remove("mig6done");
          s_pref.remove("mig6cancel");
          s_pref.remove("mig6take");
          s_pref.remove("mig6prev");
        } else {
          Serial.println("[NVS] 迁移失败: pageVer 写/读回校验失败, pageVer 保持 6 (下次开机重试)");
        }
      } else if (srcSt == Preferences::KeyStatus::EXISTS) {
        // 重试路径 (fix4 同款): 迁移已尝试过 (mig6src 已落盘) 但未完成。
        // 此时 NVS 里的 lastPage 无法区分“迁移中断前未写”与“用户事后主动
        // 切到源页”, 任何重写都可能覆盖用户选择。因此重试时绝不重写
        // lastPage, 只升 pageVer 关迁移、清标记。
        if (s_pref.putUChar("pageVer", 8) == 1 &&
            s_pref.getUChar("pageVer", 0xFF) == 8) {
          s_pref.remove("mig6src");
          s_pref.remove("mig6done");
          s_pref.remove("mig6cancel");
          s_pref.remove("mig6take");
          s_pref.remove("mig6prev");
        } else {
          Serial.println("[NVS] 迁移失败: pageVer 写/读回校验失败, pageVer 保持 6 (下次开机重试)");
        }
      } else {
        // 首次路径: mig6src 不存在, 证明本次迁移从未写过 lastPage
        // (先写源标记再写 lastPage 的顺序保证), cur 必是旧映射值, 可安全迁移。
        uint8_t migSrc = cur;
        uint8_t tgt = migSrc;
        if (tgt == 0) tgt = 0;  // King 不变
        else if (tgt <= 3) tgt = tgt + 1;  // Moto/Arc/弧形新页 +1 (HUD 插 1)
        else if (tgt <= 10) tgt = tgt + 2;  // Health 起 +2 (转速页插 5)
        // fix10 删 HUD 主页: fix9 目标页号 >=2 减 1 (HUD 1 不再产生)。
        if (tgt >= 2) tgt = tgt - 1;
        bool needMove = (tgt != migSrc);
        if (!needMove) {
          // 0 不变: 只升 pageVer。成功后清掉可能
          // 残留的接管标记 (mig6take 只在 ver==4 分支被读, pageVer==6 后无用)。
          if (s_pref.putUChar("pageVer", 8) != 1 ||
              s_pref.getUChar("pageVer", 0xFF) != 8)
            Serial.println("[NVS] 迁移失败: pageVer 写/读回校验失败, pageVer 保持 6 (下次开机重试)");
          else {
            s_pref.remove("mig6take");
            s_pref.remove("mig6prev");
          }
        } else {
          // RAM 先取目标值 (与旧分支一致, 写失败也不影响本趟显示)。
          g_persist.lastPage = tgt;
          bool ok = true;
          // 先存源标记 (写 + 读回校验); 失败则本轮跳过, lastPage 不动。
          if (s_pref.putUChar("mig6src", migSrc) != 1 ||
              s_pref.getUChar("mig6src", 0xFF) != migSrc) {
            Serial.println("[NVS] 迁移失败: mig6src 写/读回校验失败, pageVer 保持 6 (下次开机重试)");
            ok = false;
          }
          if (ok) {
            // 写 lastPage = 目标 (写 + 读回校验)。
            if (s_pref.putUChar("lastPage", tgt) != 1 ||
                s_pref.getUChar("lastPage", 0xFF) != tgt) {
              Serial.println("[NVS] 迁移失败: lastPage 写/读回校验失败, pageVer 保持 6 (下次开机重试)");
              ok = false;
            }
          }
          if (ok) {
            // 记完成标记 (写 + 读回校验); 即使这步失败仍继续升 pageVer——
            // pageVer 若成功, 迁移即关闭, 残留标记无害 (下次不再读)。
            if (s_pref.putUChar("mig6done", 1) != 1 ||
                s_pref.getUChar("mig6done", 0xFF) != 1)
              Serial.println("[NVS] 迁移告警: mig6done 写/读回校验失败, 仍尝试升 pageVer");
          }
          if (ok) {
            if (s_pref.putUChar("pageVer", 8) == 1 &&
                s_pref.getUChar("pageVer", 0xFF) == 8) {
              s_pref.remove("mig6src");
              s_pref.remove("mig6done");
              s_pref.remove("mig6cancel");
              s_pref.remove("mig6take");
              s_pref.remove("mig6prev");
            } else {
              Serial.println("[NVS] 迁移失败: pageVer 写/读回校验失败, pageVer 保持 6 (下次开机重试)");
            }
          }
        }
      }
    }
  } else if (pageVer == 7) {
    // fix10 2026-12-11 删 HUD 主页 (pageVer==7 -> 8): fix9 13 页 -> 12 页。
    //   King 0->0, HUD 1->0 King (折相邻), Moto 2->1, Arc 3->2, 弧形新页 4->3,
    //   转速页 5->4, Health 6->5, GPS 7->6, GT3 8->7, Retro 9->8,
    //   Simple 10->9, Xiaozhi 11->10, Diag 12->11。
    //   映射非幂等, 五标记保护同 mig6 (mig7src/done/cancel/take/prev),
    //   仲裁 A 同款 (storeSavePage 把 pv==7 也当待处理)。
    uint8_t cur = g_persist.lastPage;
    Preferences::KeyStatus srcSt = s_pref.keyStatus("mig7src");
    Preferences::KeyStatus doneSt = s_pref.keyStatus("mig7done");
    Preferences::KeyStatus cancelSt = s_pref.keyStatus("mig7cancel");
    Preferences::KeyStatus takeSt = s_pref.keyStatus("mig7take");
    Preferences::KeyStatus prevSt = s_pref.keyStatus("mig7prev");
    if (srcSt == Preferences::KeyStatus::QUERY_ERROR ||
        doneSt == Preferences::KeyStatus::QUERY_ERROR ||
        cancelSt == Preferences::KeyStatus::QUERY_ERROR ||
        takeSt == Preferences::KeyStatus::QUERY_ERROR ||
        prevSt == Preferences::KeyStatus::QUERY_ERROR) {
      Serial.println("[NVS] 迁移跳过: 迁移标记查询失败, pageVer 保持 7 (下次开机重试)");
    } else {
      uint8_t src = 0xFF;
      bool done = false;
      bool readOk = true;
      if (srcSt == Preferences::KeyStatus::EXISTS) {
        if (s_pref.getUCharStatus("mig7src", src) != Preferences::KeyStatus::EXISTS)
          readOk = false;
      }
      if (doneSt == Preferences::KeyStatus::EXISTS) {
        uint8_t d = 0;
        if (s_pref.getUCharStatus("mig7done", d) != Preferences::KeyStatus::EXISTS)
          readOk = false;
        else done = (d == 1);
      }
      bool cancelled = false;
      bool cancelReadOk = true;
      if (cancelSt == Preferences::KeyStatus::EXISTS) {
        uint8_t cv = 0;
        if (s_pref.getUCharStatus("mig7cancel", cv) != Preferences::KeyStatus::EXISTS)
          cancelReadOk = false;
        else if (cv == 1) cancelled = true;
        else {
          Serial.printf("[NVS] 迁移取消标记损坏: mig7cancel=%u, 视为已接管\n", cv);
          cancelled = true;
        }
      }
      bool srcBad = (srcSt == Preferences::KeyStatus::EXISTS) &&
                    !(src >= 5 && src <= 13);
      bool take = false;
      bool takeReadOk = true;
      if (takeSt == Preferences::KeyStatus::EXISTS) {
        uint8_t tv = 0;
        if (s_pref.getUCharStatus("mig7take", tv) != Preferences::KeyStatus::EXISTS)
          takeReadOk = false;
        else if (tv == cur) take = true;
      }
      bool prev = false;
      bool prevReadOk = true;
      if (prevSt == Preferences::KeyStatus::EXISTS) {
        uint8_t pv2 = 0;
        if (s_pref.getUCharStatus("mig7prev", pv2) != Preferences::KeyStatus::EXISTS)
          prevReadOk = false;
        else if (pv2 == cur) prev = true;
      }
      if (take || prev) cancelled = true;
      if (!readOk || !cancelReadOk || !takeReadOk || !prevReadOk) {
        Serial.println("[NVS] 迁移跳过: 迁移标记读值失败, pageVer 保持 7 (下次开机重试)");
      } else if (cancelled) {
        // 用户已接管页面选择: 只升 pageVer, 不动 lastPage; 成功后清五标记。
        if (s_pref.putUChar("pageVer", 8) == 1 &&
            s_pref.getUChar("pageVer", 0xFF) == 8) {
          s_pref.remove("mig7src");
          s_pref.remove("mig7done");
          s_pref.remove("mig7cancel");
          s_pref.remove("mig7take");
          s_pref.remove("mig7prev");
        } else {
          Serial.println("[NVS] 迁移失败: pageVer 写/读回校验失败, pageVer 保持 7 (下次开机重试)");
        }
      } else if (srcBad) {
        // 标记损坏 (写时已读回校验, 理论上不应出现): 源未知, 不动 lastPage,
        // 只升 pageVer 关迁移, 顺手清掉损坏标记。
        Serial.printf("[NVS] 迁移标记损坏: mig7src=%u, 跳过 lastPage 迁移\n", src);
        if (s_pref.putUChar("pageVer", 8) == 1 &&
            s_pref.getUChar("pageVer", 0xFF) == 8) {
          s_pref.remove("mig7src");
          s_pref.remove("mig7done");
          s_pref.remove("mig7cancel");
          s_pref.remove("mig7take");
          s_pref.remove("mig7prev");
        } else {
          Serial.println("[NVS] 迁移失败: pageVer 写/读回校验失败, pageVer 保持 7 (下次开机重试)");
        }
      } else if (done) {
        // 已迁移完 (上次 lastPage 与 mig7done 都写成功, 只差 pageVer): 不碰
        // lastPage, 只升 pageVer; 成功后清标记。
        if (s_pref.putUChar("pageVer", 8) == 1 &&
            s_pref.getUChar("pageVer", 0xFF) == 8) {
          s_pref.remove("mig7src");
          s_pref.remove("mig7done");
          s_pref.remove("mig7cancel");
          s_pref.remove("mig7take");
          s_pref.remove("mig7prev");
        } else {
          Serial.println("[NVS] 迁移失败: pageVer 写/读回校验失败, pageVer 保持 7 (下次开机重试)");
        }
      } else if (srcSt == Preferences::KeyStatus::EXISTS) {
        // 重试路径 (fix4 同款): 迁移已尝试过 (mig7src 已落盘) 但未完成。
        // 此时 NVS 里的 lastPage 无法区分“迁移中断前未写”与“用户事后主动
        // 切到源页”, 任何重写都可能覆盖用户选择。因此重试时绝不重写
        // lastPage, 只升 pageVer 关迁移、清标记。
        if (s_pref.putUChar("pageVer", 8) == 1 &&
            s_pref.getUChar("pageVer", 0xFF) == 8) {
          s_pref.remove("mig7src");
          s_pref.remove("mig7done");
          s_pref.remove("mig7cancel");
          s_pref.remove("mig7take");
          s_pref.remove("mig7prev");
        } else {
          Serial.println("[NVS] 迁移失败: pageVer 写/读回校验失败, pageVer 保持 7 (下次开机重试)");
        }
      } else {
        // 首次路径: mig7src 不存在, 证明本次迁移从未写过 lastPage
        // (先写源标记再写 lastPage 的顺序保证), cur 必是旧映射值, 可安全迁移。
        uint8_t migSrc = cur;
        uint8_t tgt = migSrc;
        if (tgt <= 1) tgt = 0;  // King 0 / HUD 1 折到 King 0
        else if (tgt <= 12) tgt = tgt - 1;  // Moto2..Diag12 减 1
        bool needMove = (tgt != migSrc);
        if (!needMove) {
          // 0 不变: 只升 pageVer。成功后清掉可能
          // 残留的接管标记 (mig7take 只在 ver==4 分支被读, pageVer==6 后无用)。
          if (s_pref.putUChar("pageVer", 8) != 1 ||
              s_pref.getUChar("pageVer", 0xFF) != 8)
            Serial.println("[NVS] 迁移失败: pageVer 写/读回校验失败, pageVer 保持 7 (下次开机重试)");
          else {
            s_pref.remove("mig7take");
            s_pref.remove("mig7prev");
          }
        } else {
          // RAM 先取目标值 (与旧分支一致, 写失败也不影响本趟显示)。
          g_persist.lastPage = tgt;
          bool ok = true;
          // 先存源标记 (写 + 读回校验); 失败则本轮跳过, lastPage 不动。
          if (s_pref.putUChar("mig7src", migSrc) != 1 ||
              s_pref.getUChar("mig7src", 0xFF) != migSrc) {
            Serial.println("[NVS] 迁移失败: mig7src 写/读回校验失败, pageVer 保持 7 (下次开机重试)");
            ok = false;
          }
          if (ok) {
            // 写 lastPage = 目标 (写 + 读回校验)。
            if (s_pref.putUChar("lastPage", tgt) != 1 ||
                s_pref.getUChar("lastPage", 0xFF) != tgt) {
              Serial.println("[NVS] 迁移失败: lastPage 写/读回校验失败, pageVer 保持 7 (下次开机重试)");
              ok = false;
            }
          }
          if (ok) {
            // 记完成标记 (写 + 读回校验); 即使这步失败仍继续升 pageVer——
            // pageVer 若成功, 迁移即关闭, 残留标记无害 (下次不再读)。
            if (s_pref.putUChar("mig7done", 1) != 1 ||
                s_pref.getUChar("mig7done", 0xFF) != 1)
              Serial.println("[NVS] 迁移告警: mig7done 写/读回校验失败, 仍尝试升 pageVer");
          }
          if (ok) {
            if (s_pref.putUChar("pageVer", 8) == 1 &&
                s_pref.getUChar("pageVer", 0xFF) == 8) {
              s_pref.remove("mig7src");
              s_pref.remove("mig7done");
              s_pref.remove("mig7cancel");
              s_pref.remove("mig7take");
              s_pref.remove("mig7prev");
            } else {
              Serial.println("[NVS] 迁移失败: pageVer 写/读回校验失败, pageVer 保持 7 (下次开机重试)");
            }
          }
        }
      }
    }
  }
  g_persist.odoKm         = s_pref.getFloat("odoKm", 0);
  g_persist.totalFuelL    = s_pref.getFloat("totalFuelL", 0);
  storeLoadBirthday();  // S4: 新键 "birth" 优先, 不存在时旧 birthM/birthD 迁移 (见 storeLoadBirthday)
  g_persist.lastGpsEpoch  = s_pref.getUInt("lastGps", 0);
  // 二期 B 组驾驶扩展 (新键, 缺键即默认值, 无迁移; 旧板首次读到 0/-1 = 无数据)。
  g_persist.accelBestMs   = s_pref.getUInt("accBest", 0);
  g_persist.accelLastMs   = s_pref.getUInt("accLast", 0);
  g_persist.battRestMean  = s_pref.getFloat("batMean", 0);
  g_persist.battRestCount = s_pref.getUInt("batCnt", 0);
  g_persist.battLastRestV = s_pref.getFloat("batRest", 0);
  g_persist.battLastCrankV = s_pref.getFloat("batCrank", 0);
  g_persist.fuelLastTank  = s_pref.getFloat("fuelLast", -1);
  // fix25b: 停车位置用户取消, 旧键 parkLat/parkLon 孤键清理 (见下方 remove)。
  // P2-45: battRestV/battCrankMinV 无任何读取方, 停止 NVS 读写并清掉孤键
  // (g_vd 里的运行时值仍由 main.cpp 采样并打 [BATT] 日志, 不受影响)。
  // P2-47: CarCYD 页已删, cornerSig/gaugeSig 无任何调用方, 停止读写并清掉孤键
  // (storeSaveCorner 已删除; data.h 里的结构体字段待 data.h 清理, 见汇报)。
  // 用户 2026-12-10 令保养提醒不要了: 孤键 maintBaseKm/maintIntKm/maintEp
  // 停止读写并清掉 (照 P2-45/P2-47 孤键清理先例; 旧板 NVS 里残留的键无害,
  // 此处顺手清除, 不写迁移)。
  // 2026-12-10 fix1 (GPT 27 段第二轮): 三个保养旧键删前先 isKey(), 存在而
  // 删除失败时记启动诊断日志 ([STORE] 旧键清理失败); 不存在是正常态
  // (已清理过的板子每次启动都走这里), 不记日志。重复启动清理幂等、无副
  // 作用。注: 本函数开头 Preferences.begin() 失败时已提前 return,
  // 到这里 begin 必然成功; 其他旧键沿用原无操作语义。
  // 2026-12-10 fix2 (GPT 28 段): 改用三态 keyStatus()——QUERY_ERROR 时
  // 记查询失败日志并跳过本键本次清理 (不把查询失败误当成"键不存在"而
  // 静默跳过, 也不盲目 remove); 存在而删除失败时记清理失败日志。
  const char* maintKeys[] = {"maintBaseKm", "maintIntKm", "maintEp"};
  for (int i = 0; i < 3; i++) {
    Preferences::KeyStatus st = s_pref.keyStatus(maintKeys[i]);
    if (st == Preferences::KeyStatus::QUERY_ERROR) {
      Serial.printf("[STORE] 旧键查询失败: %s (跳过本次清理, 下次启动重试)\n", maintKeys[i]);
      continue;
    }
    if (st == Preferences::KeyStatus::EXISTS && !s_pref.remove(maintKeys[i])) {
      Serial.printf("[STORE] 旧键清理失败: %s\n", maintKeys[i]);
    }
  }
  s_pref.remove("battRestV");
  s_pref.remove("battCrankMinV");
  s_pref.remove("corner");
  s_pref.remove("gauge");
  s_pref.remove("parkLat");  // fix25b 停车位置取消
  s_pref.remove("parkLon");
}

// 2026-12-10 fix5 (GPT 31 段 P0)：O10 剩余的读回失败与首次迁移接管漏洞。
// fix4 的问题（GPT 31 段原话）：storeSavePage 把“读回校验失败”当成
// “页面没有落盘”——put 成功但读回失败时直接 return、不关闭迁移，下次
// 启动首次路径可能覆盖刚保存的用户选择（只需一次读回异常）；接管关闭
// 在 pageVer/mig2done 读值失败时直接 return，同样会跳过已保存页面的保护。
// fix5 改三点（只动 store.cpp 本文件内）：
//   1) 写与读回分开处理（storeSavePage）：put 结果与读回结果分别判断。
//      只有“put 失败且读回确认旧值/键不存在”才算确定未落盘；其余（put
//      成功、读回失败/不一致、读回无法确认）一律按可能已保存并尝试关闭。
//      读回一律用带状态的 getUCharStatus，不再用 getUChar 默认值读。
//   2) 接管关闭的读值失败不再整体跳过：pageVer 读失败时仍写取消标记
//      （只在 ver==2 分支被读，盲写无害），mig2done 读失败时仍尝试取消
//      与关闭；只有 done==1（迁移只差升版）时才无操作。写 pageVer=3
//      仍以确认 pv==2 为前提（不能盲写，否则会跳过 ver 0/1 迁移）。
//   3) 新增独立接管标记 mig2take，存用户保存的页号（不是常量 1）：
//      storeSavePage 在页确认/可能落盘后写标记=page（写+带状态读回
//      校验，最多重试 3 次）；迁移分支只在 mig2take==当前 lastPage 时
//      才视为接管——页号一致才证明保存确实落盘，不一致时忽略（页写失
//      败/读回说谎时无假阳性）。仅“可能”落盘且需保留旧证据（标记存在
//      且 lastPage 读失败无法验证、或与标记一致）时不覆写标记，不摧毁
//      已验证的旧证据。
//   仍残留的理论窗口（见 fix5 报告 §5）：须 mig2take 写失败（3 次重试
//   均失败）+ 取消写失败 + 关闭写失败 + 首次 mig2src 写失败，下次启动
//   首次路径才可能重跑；单点故障均不能覆盖用户选择。
// 2026-12-10 fix6 (GPT 32 段 P0)：fix5 的 preserve 规则（仅“可能”落盘
//   且需保留旧证据时不覆写标记）与 putRes 组合有漏洞——旧证据
//   mig2take=9/lastPage=9 已存在、用户切到 10、put 成功但读回
//   QUERY_ERROR 时 preserve=true 拦住新标记不写；取消与关闭再失败，
//   重启后旧标记与新页不一致，首次迁移可能再映射 10。该路径未经过
//   mig2take 三次写失败，不在 fix5 的四重故障残留里。GPT 不接受“只调
//   preserve 布尔值”或“查询失败一律当无证据”两种捷径：前者保不住新页，
//   后者可能摧毁已验证的旧证据。fix6 改结构：
//   1) 新增第二证据槽 mig2prev（存旧接管页号，与 mig2take 同款写+
//      读回校验、最多重试 3 次，见 storeMig2PrevMark）。不确定的保存
//      一律走双保护：先把旧证据复制到 mig2prev，复制成功（或无旧证据
//      可复制）时再写新标记 mig2take=新页；复制失败或旧标记读不到
//      （QUERY_ERROR，存在性未知）时不覆写旧标记，但仍尝试关闭。
//      已确认落盘（读回值==新页）时旧证据已无意义（它等于旧页，不再
//      等于当前 lastPage），直接写新标记，不复制。确定未落盘时什么都
//      不动，旧证据原样保留。
//   2) 迁移分支接管判定改为 mig2take==cur 或 mig2prev==cur 任一成立；
//      两槽读值失败都整轮跳过；清理点由四标记扩为五标记。
//   3) preserve 布尔规则随之废除（storeSavePage 内不再有 preserve；
//      旧证据的保护改由“复制到第二槽”这一结构保证，不是布尔猜测）。
//   仍残留的理论窗口见 fix6 报告 §5（须读回异常 + 复制写失败 +
//   取消 + 关闭 + mig2src 不存在多重叠加；单点故障不能覆盖选择）。
// 注意：本函数只覆盖 pageVer==2；ver==0/==1 的同类理论风险见 fix3/fix4
// 报告 open 项，本次不扩范围。2026-12-11 新增两页：pageVer==3 的同款
// 保护见 storeMig3TakeMark/storeMig3PrevMark/storeMig3CloseOnUserSave
// 与 storeMigTakeForLevel（结构与 mig2 一一对应，只改级与键名）。
// 独立接管标记 mig2take：写用户保存的页号（写+带状态读回校验，最多
// 重试 3 次）。返回 true 表示已确认落盘；false 只表示未确认，不代表值
// 一定不在 NVS 里（put 成功但读回失败时值可能已在）。
static bool storeMig2TakeMark(uint8_t page) {
  if (!s_nvsOk) return false;
  for (int attempt = 0; attempt < 3; attempt++) {
    uint8_t rb = 0;
    if (s_pref.putUChar("mig2take", page) == 1 &&
        s_pref.getUCharStatus("mig2take", rb) == Preferences::KeyStatus::EXISTS &&
        rb == page)
      return true;
  }
  Serial.println("[NVS] 接管标记写失败: mig2take 未确认落盘 (3 次尝试)");
  return false;
}
// 第二证据槽 mig2prev：写旧接管页号（写+带状态读回校验，最多重试 3 次，
// 与 storeMig2TakeMark 同款）。只在不确定的保存里调用：先把旧证据复制
// 到这里，再覆写 mig2take。返回 true 表示已确认落盘；false 只表示未确认。
// 迁移分支只在 mig2prev==当前 lastPage 时才把它视为接管（与 mig2take
// 同款“值==页”校验；陈旧值因不一致而被忽略，无假阳性）。
static bool storeMig2PrevMark(uint8_t page) {
  if (!s_nvsOk) return false;
  for (int attempt = 0; attempt < 3; attempt++) {
    uint8_t rb = 0;
    if (s_pref.putUChar("mig2prev", page) == 1 &&
        s_pref.getUCharStatus("mig2prev", rb) == Preferences::KeyStatus::EXISTS &&
        rb == page)
      return true;
  }
  Serial.println("[NVS] 接管标记写失败: mig2prev 未确认落盘 (3 次尝试)");
  return false;
}
// 2026-12-11 新增两页 (pageVer==3 -> 4): mig3 接管标记, 与 mig2 同款。
// 独立接管标记 mig3take: 写用户保存的页号 (写+带状态读回校验, 最多重试
// 3 次)。返回 true 表示已确认落盘; false 只表示未确认, 不代表值一定不在
// NVS 里 (put 成功但读回失败时值可能已在)。
static bool storeMig3TakeMark(uint8_t page) {
  if (!s_nvsOk) return false;
  for (int attempt = 0; attempt < 3; attempt++) {
    uint8_t rb = 0;
    if (s_pref.putUChar("mig3take", page) == 1 &&
        s_pref.getUCharStatus("mig3take", rb) == Preferences::KeyStatus::EXISTS &&
        rb == page)
      return true;
  }
  Serial.println("[NVS] 接管标记写失败: mig3take 未确认落盘 (3 次尝试)");
  return false;
}
// 第二证据槽 mig3prev: 写旧接管页号 (写+带状态读回校验, 最多重试 3 次,
// 与 storeMig3TakeMark 同款)。只在不确定的保存里调用: 先把旧证据复制
// 到这里, 再覆写 mig3take。返回 true 表示已确认落盘; false 只表示未确认。
// 迁移分支只在 mig3prev==当前 lastPage 时才把它视为接管 (与 mig3take
// 同款“值==页”校验; 陈旧值因不一致而被忽略, 无假阳性)。
static bool storeMig3PrevMark(uint8_t page) {
  if (!s_nvsOk) return false;
  for (int attempt = 0; attempt < 3; attempt++) {
    uint8_t rb = 0;
    if (s_pref.putUChar("mig3prev", page) == 1 &&
        s_pref.getUCharStatus("mig3prev", rb) == Preferences::KeyStatus::EXISTS &&
        rb == page)
      return true;
  }
  Serial.println("[NVS] 接管标记写失败: mig3prev 未确认落盘 (3 次尝试)");
  return false;
}
// fix4 2026-12-11: mig4 接管证据 (与 mig3 同款, 只改级与键名)。
static bool storeMig4TakeMark(uint8_t page) {
  if (!s_nvsOk) return false;
  for (int attempt = 0; attempt < 3; attempt++) {
    uint8_t rb = 0;
    if (s_pref.putUChar("mig4take", page) == 1 &&
        s_pref.getUCharStatus("mig4take", rb) == Preferences::KeyStatus::EXISTS &&
        rb == page)
      return true;
  }
  Serial.println("[NVS] 接管标记写失败: mig4take 未确认落盘 (3 次尝试)");
  return false;
}
static bool storeMig4PrevMark(uint8_t page) {
  if (!s_nvsOk) return false;
  for (int attempt = 0; attempt < 3; attempt++) {
    uint8_t rb = 0;
    if (s_pref.putUChar("mig4prev", page) == 1 &&
        s_pref.getUCharStatus("mig4prev", rb) == Preferences::KeyStatus::EXISTS &&
        rb == page)
      return true;
  }
  Serial.println("[NVS] 接管标记写失败: mig4prev 未确认落盘 (3 次尝试)");
  return false;
}
// fix8 2026-12-11: mig5 接管证据 (与 mig3 同款, 只改级与键名)。
static bool storeMig5TakeMark(uint8_t page) {
  if (!s_nvsOk) return false;
  for (int attempt = 0; attempt < 3; attempt++) {
    uint8_t rb = 0;
    if (s_pref.putUChar("mig5take", page) == 1 &&
        s_pref.getUCharStatus("mig5take", rb) == Preferences::KeyStatus::EXISTS &&
        rb == page)
      return true;
  }
  Serial.println("[NVS] 接管标记写失败: mig5take 未确认落盘 (3 次尝试)");
  return false;
}
static bool storeMig5PrevMark(uint8_t page) {
  if (!s_nvsOk) return false;
  for (int attempt = 0; attempt < 3; attempt++) {
    uint8_t rb = 0;
    if (s_pref.putUChar("mig5prev", page) == 1 &&
        s_pref.getUCharStatus("mig5prev", rb) == Preferences::KeyStatus::EXISTS &&
        rb == page)
      return true;
  }
  Serial.println("[NVS] 接管标记写失败: mig5prev 未确认落盘 (3 次尝试)");
  return false;
}
static bool storeMig6TakeMark(uint8_t page) {
  if (!s_nvsOk) return false;
  for (int attempt = 0; attempt < 3; attempt++) {
    uint8_t rb = 0;
    if (s_pref.putUChar("mig6take", page) == 1 &&
        s_pref.getUCharStatus("mig6take", rb) == Preferences::KeyStatus::EXISTS &&
        rb == page)
      return true;
  }
  Serial.println("[NVS] 接管标记写失败: mig6take 未确认落盘 (3 次尝试)");
  return false;
}
static bool storeMig6PrevMark(uint8_t page) {
  if (!s_nvsOk) return false;
  for (int attempt = 0; attempt < 3; attempt++) {
    uint8_t rb = 0;
    if (s_pref.putUChar("mig6prev", page) == 1 &&
        s_pref.getUCharStatus("mig6prev", rb) == Preferences::KeyStatus::EXISTS &&
        rb == page)
      return true;
  }
  Serial.println("[NVS] 接管标记写失败: mig6prev 未确认落盘 (3 次尝试)");
  return false;
}
static bool storeMig7TakeMark(uint8_t page) {
  if (!s_nvsOk) return false;
  for (int attempt = 0; attempt < 3; attempt++) {
    uint8_t rb = 0;
    if (s_pref.putUChar("mig7take", page) == 1 &&
        s_pref.getUCharStatus("mig7take", rb) == Preferences::KeyStatus::EXISTS &&
        rb == page)
      return true;
  }
  Serial.println("[NVS] 接管标记写失败: mig7take 未确认落盘 (3 次尝试)");
  return false;
}
static bool storeMig7PrevMark(uint8_t page) {
  if (!s_nvsOk) return false;
  for (int attempt = 0; attempt < 3; attempt++) {
    uint8_t rb = 0;
    if (s_pref.putUChar("mig7prev", page) == 1 &&
        s_pref.getUCharStatus("mig7prev", rb) == Preferences::KeyStatus::EXISTS &&
        rb == page)
      return true;
  }
  Serial.println("[NVS] 接管标记写失败: mig7prev 未确认落盘 (3 次尝试)");
  return false;
}
static void storeMig2CloseOnUserSave() {
  if (!s_nvsOk) return;
  // fix5 (GPT 31 段 P0#2)：本函数被 storeSavePage 在页面已写入/可能已
  // 写入后调用。读值失败时不能整体跳过——页面可能已落盘，首次迁移下
  // 次启动可能覆盖它。规则：
  //   - pageVer 读失败 (QUERY_ERROR)：无法确认迁移是否待处理，不盲写
  //     pageVer=3（会跳过 ver 0/1 迁移）；但仍写 mig2cancel=1（只在
  //     ver==2 分支被读，盲写无害），mig2take 已是证据，返回。
  //   - pageVer 键不存在 (NOT_FOUND) = ver==0 状态，不在本次范围，返回。
  //   - pageVer==3：迁移已关闭，顺手清掉可能残留的接管标记后返回。
  //   - pageVer!=2：无事可做，返回。
  //   - mig2done 读失败：不跳过——done 未知时仍要保护已保存的页面；
  //     只有 done==1（迁移只差升版）时才无操作。
  //   - 写 mig2cancel=1 与 pageVer=3（各写+带状态读回校验），任一成功
  //     即可；pageVer=3 成功后清五标记。
  uint8_t pv = 0;
  Preferences::KeyStatus pvSt = s_pref.getUCharStatus("pageVer", pv);
  if (pvSt == Preferences::KeyStatus::QUERY_ERROR) {
    // 读值失败：仍写取消标记（不依赖 pv）；mig2take 已是证据。
    Serial.println("[NVS] 接管关闭注意: pageVer 读值失败, 仍尝试写取消标记");
    uint8_t rb = 0;
    if (s_pref.putUChar("mig2cancel", 1) != 1 ||
        s_pref.getUCharStatus("mig2cancel", rb) != Preferences::KeyStatus::EXISTS ||
        rb != 1)
      Serial.println("[NVS] 接管标记写失败: mig2cancel 未落盘");
    return;
  }
  if (pvSt == Preferences::KeyStatus::NOT_FOUND) return;  // 键不存在 = ver==0，不在本次范围
  if (pv == 3) {
    // 迁移已关闭：清掉可能残留的接管标记（storeSavePage 读 pv 失败时
    // 保守写下的），避免它将来被误读。
    s_pref.remove("mig2take");
    s_pref.remove("mig2prev");
    s_pref.remove("mig2cancel");
    return;
  }
  if (pv != 2) return;
  uint8_t done = 0;
  Preferences::KeyStatus doneSt = s_pref.getUCharStatus("mig2done", done);
  if (doneSt == Preferences::KeyStatus::EXISTS && done == 1) return;
  if (doneSt == Preferences::KeyStatus::QUERY_ERROR)
    Serial.println("[NVS] 接管关闭注意: mig2done 读值失败, 仍尝试取消与关闭");
  // 第一道保护：取消标记（已是 1 则不再重复写；否则写 1 + 带状态读回校验）。
  // 写失败只记日志、不阻塞（第二道保护仍会尝试）。
  uint8_t cv = 0;
  Preferences::KeyStatus cancelSt = s_pref.getUCharStatus("mig2cancel", cv);
  if (!(cancelSt == Preferences::KeyStatus::EXISTS && cv == 1)) {
    uint8_t rb = 0;
    if (s_pref.putUChar("mig2cancel", 1) != 1 ||
        s_pref.getUCharStatus("mig2cancel", rb) != Preferences::KeyStatus::EXISTS ||
        rb != 1)
      Serial.println("[NVS] 接管标记写失败: mig2cancel 未落盘");
  }
  // 第二道保护：直接关闭迁移（pageVer=3，写+带状态读回校验）。成功后
  // 顺手清五标记（清失败无害：pageVer==3 后不再读它们）。
  uint8_t pvRb = 0;
  if (s_pref.putUChar("pageVer", 3) == 1 &&
      s_pref.getUCharStatus("pageVer", pvRb) == Preferences::KeyStatus::EXISTS &&
      pvRb == 3) {
    s_pref.remove("mig2src");
    s_pref.remove("mig2done");
    s_pref.remove("mig2cancel");
    s_pref.remove("mig2take");
    s_pref.remove("mig2prev");
  } else {
    Serial.println("[NVS] 接管关闭失败: pageVer 写/读回校验失败, pageVer 保持 2");
  }
}
// 2026-12-11 新增两页 (pageVer==3 -> 4): mig3 接管关闭, 与 storeMig2CloseOnUserSave
// 同款, 只改级 (2->3、pageVer 3->4、mig3* 键)。
// 一处不对称 (有意, 非遗漏): pageVer 读失败 (QUERY_ERROR) 时不盲写 mig3cancel。
// mig2cancel 只在 ver==2 分支被读, 一旦 pv 到 3 即永不被读, 盲写无害; 而
// mig3cancel 在 ver==3 分支被读, 该分支在 ver==2 分支之后跑——pv 实际为 2
// 时盲写下的 mig3cancel 会在之后被 ver==3 分支读到并误当作用户接管, 跳过
// 应做的 3->4 迁移。QUERY_ERROR 时的 3 级保护改由 mig3take 证据承担
// (storeSavePage 已写下, 迁移分支以“值==当前 lastPage”校验, 见 storeBegin)。
static void storeMig3CloseOnUserSave() {
  if (!s_nvsOk) return;
  uint8_t pv = 0;
  Preferences::KeyStatus pvSt = s_pref.getUCharStatus("pageVer", pv);
  if (pvSt == Preferences::KeyStatus::QUERY_ERROR) {
    // 读值失败: 不盲写 mig3cancel (见上); mig3take 已是证据, 返回。
    Serial.println("[NVS] 接管关闭注意: pageVer 读值失败, 不写 mig3cancel (由 mig3take 证据保护)");
    return;
  }
  if (pvSt == Preferences::KeyStatus::NOT_FOUND) return;  // 键不存在 = ver==0, 不在本次范围
  if (pv == 4 || pv == 5 || pv == 6 || pv == 7 || pv == 8) {
    // 迁移已关闭 (pv==4: 旧版 mig3->4 已完成; pv==5: 新版 mig3->5 已完成):
    // 清掉可能残留的接管标记, 避免它将来被误读。
    s_pref.remove("mig3take");
    s_pref.remove("mig3prev");
    s_pref.remove("mig3cancel");
    return;
  }
  if (pv != 3) return;
  uint8_t done = 0;
  Preferences::KeyStatus doneSt = s_pref.getUCharStatus("mig3done", done);
  if (doneSt == Preferences::KeyStatus::EXISTS && done == 1) return;
  if (doneSt == Preferences::KeyStatus::QUERY_ERROR)
    Serial.println("[NVS] 接管关闭注意: mig3done 读值失败, 仍尝试取消与关闭");
  // 第一道保护: 取消标记 (已是 1 则不再重复写; 否则写 1 + 带状态读回校验)。
  // 写失败只记日志、不阻塞 (第二道保护仍会尝试)。
  uint8_t cv = 0;
  Preferences::KeyStatus cancelSt = s_pref.getUCharStatus("mig3cancel", cv);
  if (!(cancelSt == Preferences::KeyStatus::EXISTS && cv == 1)) {
    uint8_t rb = 0;
    if (s_pref.putUChar("mig3cancel", 1) != 1 ||
        s_pref.getUCharStatus("mig3cancel", rb) != Preferences::KeyStatus::EXISTS ||
        rb != 1)
      Serial.println("[NVS] 接管标记写失败: mig3cancel 未落盘");
  }
  // 第二道保护: 直接关闭迁移 (fix4: pageVer=6, 写+带状态读回校验)。成功后
  // 顺手清五标记 (清失败无害: pageVer==6 后不再读它们)。
  uint8_t pvRb = 0;
  if (s_pref.putUChar("pageVer", 8) == 1 &&
      s_pref.getUCharStatus("pageVer", pvRb) == Preferences::KeyStatus::EXISTS &&
      pvRb == 8) {
    s_pref.remove("mig3src");
    s_pref.remove("mig3done");
    s_pref.remove("mig3cancel");
    s_pref.remove("mig3take");
    s_pref.remove("mig3prev");
  } else {
    Serial.println("[NVS] 接管关闭失败: pageVer 写/读回校验失败, pageVer 保持 3");
  }
}
// fix4 2026-12-11: mig4 接管关闭 (pageVer==4 -> 5), 与 storeMig3CloseOnUserSave
// 同款, 只改级 (3->4、pageVer 5、mig4* 键)。一处不对称 (有意, 非遗漏):
// pageVer 读失败 (QUERY_ERROR) 时不盲写 mig4cancel。mig3cancel 只在 ver==3
// 分支被读, 一旦 pv 到 4 即永不被读, 盲写无害; 而 mig4cancel 在 ver==4 分支
// 被读, 该分支在 ver==3 分支之后跑——pv 实际为 3 时盲写下的 mig4cancel 会在
// 之后被 ver==4 分支读到并误当作用户接管, 跳过应做的 4->5 迁移。
// QUERY_ERROR 时的 4 级保护改由 mig4take 证据承担。
static void storeMig4CloseOnUserSave() {
  if (!s_nvsOk) return;
  uint8_t pv = 0;
  Preferences::KeyStatus pvSt = s_pref.getUCharStatus("pageVer", pv);
  if (pvSt == Preferences::KeyStatus::QUERY_ERROR) {
    // 读值失败: 不盲写 mig4cancel (见上); mig4take 已是证据, 返回。
    Serial.println("[NVS] 接管关闭注意: pageVer 读值失败, 不写 mig4cancel (由 mig4take 证据保护)");
    return;
  }
  if (pvSt == Preferences::KeyStatus::NOT_FOUND) return;  // 键不存在 = ver==0, 不在本次范围
  if (pv == 6 || pv == 7 || pv == 8) {
    // 迁移已关闭: 清掉可能残留的接管标记, 避免它将来被误读。
    s_pref.remove("mig4take");
    s_pref.remove("mig4prev");
    s_pref.remove("mig4cancel");
    return;
  }
  if (pv != 4) return;
  uint8_t done = 0;
  Preferences::KeyStatus doneSt = s_pref.getUCharStatus("mig4done", done);
  if (doneSt == Preferences::KeyStatus::EXISTS && done == 1) return;
  if (doneSt == Preferences::KeyStatus::QUERY_ERROR)
    Serial.println("[NVS] 接管关闭注意: mig4done 读值失败, 仍尝试取消与关闭");
  // 第一道保护: 取消标记 (已是 1 则不再重复写; 否则写 1 + 带状态读回校验)。
  // 写失败只记日志、不阻塞 (第二道保护仍会尝试)。
  uint8_t cv = 0;
  Preferences::KeyStatus cancelSt = s_pref.getUCharStatus("mig4cancel", cv);
  if (!(cancelSt == Preferences::KeyStatus::EXISTS && cv == 1)) {
    uint8_t rb = 0;
    if (s_pref.putUChar("mig4cancel", 1) != 1 ||
        s_pref.getUCharStatus("mig4cancel", rb) != Preferences::KeyStatus::EXISTS ||
        rb != 1)
      Serial.println("[NVS] 接管标记写失败: mig4cancel 未落盘");
  }
  // 第二道保护: 直接关闭迁移 (pageVer=6, 写+带状态读回校验)。成功后
  // 顺手清五标记 (清失败无害: pageVer==6 后不再读它们)。
  uint8_t pvRb = 0;
  if (s_pref.putUChar("pageVer", 8) == 1 &&
      s_pref.getUCharStatus("pageVer", pvRb) == Preferences::KeyStatus::EXISTS &&
      pvRb == 8) {
    s_pref.remove("mig4src");
    s_pref.remove("mig4done");
    s_pref.remove("mig4cancel");
    s_pref.remove("mig4take");
    s_pref.remove("mig4prev");
  } else {
    Serial.println("[NVS] 接管关闭失败: pageVer 写/读回校验失败, pageVer 保持 4");
  }
}
static void storeMig5CloseOnUserSave() {
  if (!s_nvsOk) return;
  uint8_t pv = 0;
  Preferences::KeyStatus pvSt = s_pref.getUCharStatus("pageVer", pv);
  if (pvSt == Preferences::KeyStatus::QUERY_ERROR) {
    // 读值失败: 不盲写 mig5cancel (见上); mig5take 已是证据, 返回。
    Serial.println("[NVS] 接管关闭注意: pageVer 读值失败, 不写 mig5cancel (由 mig5take 证据保护)");
    return;
  }
  if (pvSt == Preferences::KeyStatus::NOT_FOUND) return;  // 键不存在 = ver==0, 不在本次范围
  if (pv == 6 || pv == 7 || pv == 8) {
    // 迁移已关闭: 清掉可能残留的接管标记, 避免它将来被误读。
    s_pref.remove("mig5take");
    s_pref.remove("mig5prev");
    s_pref.remove("mig5cancel");
    return;
  }
  if (pv != 5) return;
  uint8_t done = 0;
  Preferences::KeyStatus doneSt = s_pref.getUCharStatus("mig5done", done);
  if (doneSt == Preferences::KeyStatus::EXISTS && done == 1) return;
  if (doneSt == Preferences::KeyStatus::QUERY_ERROR)
    Serial.println("[NVS] 接管关闭注意: mig5done 读值失败, 仍尝试取消与关闭");
  // 第一道保护: 取消标记 (已是 1 则不再重复写; 否则写 1 + 带状态读回校验)。
  // 写失败只记日志、不阻塞 (第二道保护仍会尝试)。
  uint8_t cv = 0;
  Preferences::KeyStatus cancelSt = s_pref.getUCharStatus("mig5cancel", cv);
  if (!(cancelSt == Preferences::KeyStatus::EXISTS && cv == 1)) {
    uint8_t rb = 0;
    if (s_pref.putUChar("mig5cancel", 1) != 1 ||
        s_pref.getUCharStatus("mig5cancel", rb) != Preferences::KeyStatus::EXISTS ||
        rb != 1)
      Serial.println("[NVS] 接管标记写失败: mig5cancel 未落盘");
  }
  // 第二道保护: 直接关闭迁移 (pageVer=6, 写+带状态读回校验)。成功后
  // 顺手清五标记 (清失败无害: pageVer==6 后不再读它们)。
  uint8_t pvRb = 0;
  if (s_pref.putUChar("pageVer", 8) == 1 &&
      s_pref.getUCharStatus("pageVer", pvRb) == Preferences::KeyStatus::EXISTS &&
      pvRb == 8) {
    s_pref.remove("mig5src");
    s_pref.remove("mig5done");
    s_pref.remove("mig5cancel");
    s_pref.remove("mig5take");
    s_pref.remove("mig5prev");
  } else {
    Serial.println("[NVS] 接管关闭失败: pageVer 写/读回校验失败, pageVer 保持 5");
  }
}
static void storeMig6CloseOnUserSave() {
  if (!s_nvsOk) return;
  uint8_t pv = 0;
  Preferences::KeyStatus pvSt = s_pref.getUCharStatus("pageVer", pv);
  if (pvSt == Preferences::KeyStatus::QUERY_ERROR) {
    // 读值失败: 不盲写 mig6cancel (见上); mig6take 已是证据, 返回。
    Serial.println("[NVS] 接管关闭注意: pageVer 读值失败, 不写 mig6cancel (由 mig6take 证据保护)");
    return;
  }
  if (pvSt == Preferences::KeyStatus::NOT_FOUND) return;  // 键不存在 = ver==0, 不在本次范围
  if (pv == 7 || pv == 8) {
    // 迁移已关闭: 清掉可能残留的接管标记, 避免它将来被误读。
    s_pref.remove("mig6take");
    s_pref.remove("mig6prev");
    s_pref.remove("mig6cancel");
    return;
  }
  if (pv != 6) return;
  uint8_t done = 0;
  Preferences::KeyStatus doneSt = s_pref.getUCharStatus("mig6done", done);
  if (doneSt == Preferences::KeyStatus::EXISTS && done == 1) return;
  if (doneSt == Preferences::KeyStatus::QUERY_ERROR)
    Serial.println("[NVS] 接管关闭注意: mig6done 读值失败, 仍尝试取消与关闭");
  // 第一道保护: 取消标记 (已是 1 则不再重复写; 否则写 1 + 带状态读回校验)。
  // 写失败只记日志、不阻塞 (第二道保护仍会尝试)。
  uint8_t cv = 0;
  Preferences::KeyStatus cancelSt = s_pref.getUCharStatus("mig6cancel", cv);
  if (!(cancelSt == Preferences::KeyStatus::EXISTS && cv == 1)) {
    uint8_t rb = 0;
    if (s_pref.putUChar("mig6cancel", 1) != 1 ||
        s_pref.getUCharStatus("mig6cancel", rb) != Preferences::KeyStatus::EXISTS ||
        rb != 1)
      Serial.println("[NVS] 接管标记写失败: mig6cancel 未落盘");
  }
  // 第二道保护: 直接关闭迁移 (pageVer=6, 写+带状态读回校验)。成功后
  // 顺手清五标记 (清失败无害: pageVer==7 后不再读它们)。
  uint8_t pvRb = 0;
  if (s_pref.putUChar("pageVer", 8) == 1 &&
      s_pref.getUCharStatus("pageVer", pvRb) == Preferences::KeyStatus::EXISTS &&
      pvRb == 8) {
    s_pref.remove("mig6src");
    s_pref.remove("mig6done");
    s_pref.remove("mig6cancel");
    s_pref.remove("mig6take");
    s_pref.remove("mig6prev");
  } else {
    Serial.println("[NVS] 接管关闭失败: pageVer 写/读回校验失败, pageVer 保持 6");
  }
}
static void storeMig7CloseOnUserSave() {
  if (!s_nvsOk) return;
  uint8_t pv = 0;
  Preferences::KeyStatus pvSt = s_pref.getUCharStatus("pageVer", pv);
  if (pvSt == Preferences::KeyStatus::QUERY_ERROR) {
    // 读值失败: 不盲写 mig7cancel (见上); mig7take 已是证据, 返回。
    Serial.println("[NVS] 接管关闭注意: pageVer 读值失败, 不写 mig7cancel (由 mig7take 证据保护)");
    return;
  }
  if (pvSt == Preferences::KeyStatus::NOT_FOUND) return;  // 键不存在 = ver==0, 不在本次范围
  if (pv == 8) {
    // 迁移已关闭: 清掉可能残留的接管标记, 避免它将来被误读。
    s_pref.remove("mig7take");
    s_pref.remove("mig7prev");
    s_pref.remove("mig7cancel");
    return;
  }
  if (pv != 7) return;
  uint8_t done = 0;
  Preferences::KeyStatus doneSt = s_pref.getUCharStatus("mig7done", done);
  if (doneSt == Preferences::KeyStatus::EXISTS && done == 1) return;
  if (doneSt == Preferences::KeyStatus::QUERY_ERROR)
    Serial.println("[NVS] 接管关闭注意: mig7done 读值失败, 仍尝试取消与关闭");
  // 第一道保护: 取消标记 (已是 1 则不再重复写; 否则写 1 + 带状态读回校验)。
  // 写失败只记日志、不阻塞 (第二道保护仍会尝试)。
  uint8_t cv = 0;
  Preferences::KeyStatus cancelSt = s_pref.getUCharStatus("mig7cancel", cv);
  if (!(cancelSt == Preferences::KeyStatus::EXISTS && cv == 1)) {
    uint8_t rb = 0;
    if (s_pref.putUChar("mig7cancel", 1) != 1 ||
        s_pref.getUCharStatus("mig7cancel", rb) != Preferences::KeyStatus::EXISTS ||
        rb != 1)
      Serial.println("[NVS] 接管标记写失败: mig7cancel 未落盘");
  }
  // 第二道保护: 直接关闭迁移 (pageVer=6, 写+带状态读回校验)。成功后
  // 顺手清五标记 (清失败无害: pageVer==8 后不再读它们)。
  uint8_t pvRb = 0;
  if (s_pref.putUChar("pageVer", 8) == 1 &&
      s_pref.getUCharStatus("pageVer", pvRb) == Preferences::KeyStatus::EXISTS &&
      pvRb == 8) {
    s_pref.remove("mig7src");
    s_pref.remove("mig7done");
    s_pref.remove("mig7cancel");
    s_pref.remove("mig7take");
    s_pref.remove("mig7prev");
  } else {
    Serial.println("[NVS] 接管关闭失败: pageVer 写/读回校验失败, pageVer 保持 7");
  }
}
// 为一迁移级写接管证据 (take/prev 双槽, fix6 结构)。level=2 用 mig2*,
// level=3 用 mig3*, level=4 用 mig4* (fix4)。confirmed: 页已确认落盘, 直接写 take 标记; 否则走
// 双保护 (先把旧证据复制到 prev 槽, 再写新标记; 复制失败或旧标记读不到
// 时不覆写旧标记, 但仍由调用方尝试关闭)。takeSt/oldTake: 写页前读到的
// 该级旧证据 (见 storeSavePage)。
static void storeMigTakeForLevel(uint8_t level, uint8_t page, bool confirmed,
                                 Preferences::KeyStatus takeSt, uint8_t oldTake) {
  if (confirmed) {
    // 页确定是新页: 旧证据已无意义, 直接写新标记。
    if (level == 7) storeMig7TakeMark(page);
    else if (level == 7) storeMig7TakeMark(page);
    else if (level == 6) storeMig6TakeMark(page);
    else if (level == 5) storeMig5TakeMark(page);
    else if (level == 4) storeMig4TakeMark(page);
    else if (level == 3) storeMig3TakeMark(page);
    else storeMig2TakeMark(page);
    return;
  }
  // 不确定: 页可能已落盘。双保护——先复制旧证据到第二槽, 再写新标记。
  // 复制失败或旧标记读不到时不覆写旧标记 (仍尝试关闭)。
  bool canOverwrite = true;
  if (takeSt == Preferences::KeyStatus::EXISTS) {
    // 旧证据存在: 先复制到 mig{2,3,4}prev; 复制成功后才可覆写 mig{2,3,4}take。
    canOverwrite = (level == 7)   ? storeMig7PrevMark(oldTake)
                   : (level == 6) ? storeMig6PrevMark(oldTake)
                   : (level == 5) ? storeMig5PrevMark(oldTake)
                   : (level == 4) ? storeMig4PrevMark(oldTake)
                   : (level == 3) ? storeMig3PrevMark(oldTake)
                                  : storeMig2PrevMark(oldTake);
  } else if (takeSt == Preferences::KeyStatus::QUERY_ERROR) {
    // 旧标记读不到: 存在性未知, 无法复制、无法证明无物可摧毁, 不覆写。
    canOverwrite = false;
  }
  // takeSt==NOT_FOUND: 无旧证据, 可直接写新标记。
  if (canOverwrite) {
    if (level == 7) storeMig7TakeMark(page);
    else if (level == 7) storeMig7TakeMark(page);
    else if (level == 6) storeMig6TakeMark(page);
    else if (level == 5) storeMig5TakeMark(page);
    else if (level == 4) storeMig4TakeMark(page);
    else if (level == 3) storeMig3TakeMark(page);
    else storeMig2TakeMark(page);
  } else {
    Serial.printf("[NVS] 接管标记保留: 旧证据无法复制, 不覆写 mig%utake\n", level);
  }
}

void storeSavePage(uint8_t page) {
  g_persist.lastPage = page;
  // fix6 (GPT 32 段 P0-1)：写与读回分开处理 + 双槽接管证据（mig2take +
  // mig2prev）。storeSavePage() 是全部 lastPage 显式存页的唯一入口
  // （换页按钮/BOOT/串口 PAGE/语音切页/小智退出/F1 回落），任何一次显
  // 式存页都表示用户或系统已选定恢复页。流程：
  //   1) 读 pageVer 定是否待处理：pv==2 或 pv==3 或 pv==4 或读失败（QUERY_ERROR，
  //      未知，保守走接管路径）时走接管路径；pv 明确为 0/1/5 时只写
  //      lastPage（键不存在 = ver==0 状态，不在本次范围；ver==5 时迁移已关闭）。
  //      2026-12-11 新增两页：仲裁 A 扩展到 pv==3（mig3 待处理时用户换页
  //      的选择同样须保护，否则下次启动 mig3 首次路径可能覆盖它）。
  //      fix4: 仲裁 A 再扩展到 pv==4（mig4 待处理时用户换页同样须保护）。
  //      待处理级：pv==2 只保 2 级；pv==3 只保 3 级；pv==4 只保 4 级；读失败（未知）三级都保。
  //   2) 接管路径先读旧证据（写页之前）：各保护级的 mig{2,3,4}take 是否存在
  //      及其值。fix5 的 preserve 布尔规则已废除——单个标记存不下新旧两份
  //      证据，“保留旧证据”和“记录新选择”无法用一个布尔值同时保证
  //      （GPT 32 段 P0 漏洞的根因）。改由结构保证：不确定的保存先把旧证据
  //      复制到第二槽 mig{2,3,4}prev，再写新标记（见第 4 步）。
  //   3) 写页：put 结果与读回结果分开处理（fix5 规则保留）。读回确认值
  //      ==page 即已确认（无论 put 返回值：值已在 NVS 里就是用户的选
  //      择）；只有“put 失败且读回确认旧值/键不存在”才算确定未落盘
  //      （noWrite）；其余（put 成功但读回失败/不一致、put 失败但读回
  //      无法确认）一律按可能已保存。QUERY_ERROR 绝不当成 NOT_FOUND。
  //   4) 写接管标记（fix6 状态更新规则，按 put/读回结果分四档，见
  //      storeMigTakeForLevel）：
  //      a) noWrite（确定未落盘）：什么都不动，旧证据原样保留，直接返回。
  //      b) confirmed（读回值==新页）：页确定是新页，旧证据已无意义
  //         （它等于旧页，不再等于当前 lastPage），直接写 mig{2,3,4}take=新页。
  //      c) 不确定（其余全部）：双保护——先把旧证据复制到 mig{2,3,4}prev
  //         （写+读回校验，最多重试 3 次）；复制成功、或无旧证据可复制
  //         （mig{2,3,4}take 键不存在）时，再写 mig{2,3,4}take=新页；复制失败、或
  //         旧标记读不到（QUERY_ERROR，存在性未知，无法复制也无法证明
  //         无物可摧毁）时，不覆写 mig{2,3,4}take（已验证的旧证据不被无依据摧
  //         毁），但仍尝试第 5 步的关闭。putRes==1（写 API 已报告成功）
  //         同样走本档：读回异常只说明读路径有问题，页仍可能已落盘，
  //         新标记必须写下——fix5 的漏洞正在于 preserve 在此档拦住了
  //         新标记写入；fix6 在此档必写（复制成功后），不再保留过期页号。
  //   5) 只要页面可能已落盘，就必须尝试接管关闭（不能因读回失败直接返回）。
  uint8_t pv = 0;
  Preferences::KeyStatus pvSt = s_pref.getUCharStatus("pageVer", pv);
  bool migPending;
  if (pvSt == Preferences::KeyStatus::QUERY_ERROR) migPending = true;
  else if (pvSt == Preferences::KeyStatus::NOT_FOUND) migPending = false;
  else migPending = (pv == 2 || pv == 3 || pv == 4 || pv == 5 || pv == 6 || pv == 7);
  if (!migPending) {
    // 非接管路径：只写 lastPage（读回失败只记日志，无迁移可关）。
    if (s_pref.putUChar("lastPage", page) != 1)
      Serial.println("[NVS] 存页失败: lastPage 写失败");
    return;
  }
  // 待处理级：pv==2 只保 2 级；pv==3 只保 3 级；pv==4 只保 4 级；读失败（未知）三级都保。
  bool prot2 = (pvSt == Preferences::KeyStatus::QUERY_ERROR) || (pv == 2);
  bool prot3 = (pvSt == Preferences::KeyStatus::QUERY_ERROR) || (pv == 3);
  bool prot4 = (pvSt == Preferences::KeyStatus::QUERY_ERROR) || (pv == 4);
  bool prot5 = (pvSt == Preferences::KeyStatus::QUERY_ERROR) || (pv == 5);  // fix8
  bool prot6 = (pvSt == Preferences::KeyStatus::QUERY_ERROR) || (pv == 6);  // fix9
  bool prot7 = (pvSt == Preferences::KeyStatus::QUERY_ERROR) || (pv == 7);  // fix10 删 HUD
  // 写页前先读各保护级的旧证据。
  uint8_t oldTake2 = 0xFF, oldTake3 = 0xFF, oldTake4 = 0xFF, oldTake5 = 0xFF, oldTake6 = 0xFF, oldTake7 = 0xFF;
  Preferences::KeyStatus takeSt2 = Preferences::KeyStatus::NOT_FOUND;
  Preferences::KeyStatus takeSt3 = Preferences::KeyStatus::NOT_FOUND;
  Preferences::KeyStatus takeSt4 = Preferences::KeyStatus::NOT_FOUND;
  Preferences::KeyStatus takeSt5 = Preferences::KeyStatus::NOT_FOUND;
  Preferences::KeyStatus takeSt6 = Preferences::KeyStatus::NOT_FOUND;
  Preferences::KeyStatus takeSt7 = Preferences::KeyStatus::NOT_FOUND;
  if (prot2) takeSt2 = s_pref.getUCharStatus("mig2take", oldTake2);
  if (prot3) takeSt3 = s_pref.getUCharStatus("mig3take", oldTake3);
  if (prot4) takeSt4 = s_pref.getUCharStatus("mig4take", oldTake4);
  if (prot5) takeSt5 = s_pref.getUCharStatus("mig5take", oldTake5);
  if (prot6) takeSt6 = s_pref.getUCharStatus("mig6take", oldTake6);
  if (prot7) takeSt7 = s_pref.getUCharStatus("mig7take", oldTake7);
  size_t putRes = s_pref.putUChar("lastPage", page);
  uint8_t rbVal = 0xFF;
  Preferences::KeyStatus rbSt = s_pref.getUCharStatus("lastPage", rbVal);
  bool confirmed = (rbSt == Preferences::KeyStatus::EXISTS && rbVal == page);
  bool noWrite = (putRes == 0) &&
                 ((rbSt == Preferences::KeyStatus::EXISTS && rbVal != page) ||
                  rbSt == Preferences::KeyStatus::NOT_FOUND);
  if (noWrite) {
    // 页确定未落盘：旧证据保持原样，不写标记、不关闭。
    Serial.println("[NVS] 存页失败: lastPage 确定未落盘");
    return;
  }
  // 为每保护级写接管证据 (确认直接写 take, 不确定走双保护, 见 storeMigTakeForLevel)。
  if (prot2) storeMigTakeForLevel(2, page, confirmed, takeSt2, oldTake2);
  if (prot3) storeMigTakeForLevel(3, page, confirmed, takeSt3, oldTake3);
  if (prot4) storeMigTakeForLevel(4, page, confirmed, takeSt4, oldTake4);
  if (prot5) storeMigTakeForLevel(5, page, confirmed, takeSt5, oldTake5);
  if (prot6) storeMigTakeForLevel(6, page, confirmed, takeSt6, oldTake6);
  if (prot7) storeMigTakeForLevel(7, page, confirmed, takeSt7, oldTake7);
  // fix6: 只要页面可能已落盘，就必须尝试关闭 (不能因读回失败直接返回)。
  if (prot2) storeMig2CloseOnUserSave();
  if (prot3) storeMig3CloseOnUserSave();
  if (prot4) storeMig4CloseOnUserSave();
  if (prot5) storeMig5CloseOnUserSave();
  if (prot6) storeMig6CloseOnUserSave();
  if (prot7) storeMig7CloseOnUserSave();
}

void storeSaveTotals() {
  s_pref.putFloat("odoKm", g_persist.odoKm);
  s_pref.putFloat("totalFuelL", g_persist.totalFuelL);
  // P2-45: battRestV/battCrankMinV 已删 (无读取方)
}

// 二期 B 组驾驶扩展: 保存 0-100 成绩/电瓶趋势/上一箱油耗。
// 只在事件时调 (成绩完成/采样锁存/加油), 不高频写。
void storeSaveDriveExt() {
  s_pref.putUInt("accBest", g_persist.accelBestMs);
  s_pref.putUInt("accLast", g_persist.accelLastMs);
  s_pref.putFloat("batMean", g_persist.battRestMean);
  s_pref.putUInt("batCnt", g_persist.battRestCount);
  s_pref.putFloat("batRest", g_persist.battLastRestV);
  s_pref.putFloat("batCrank", g_persist.battLastCrankV);
  s_pref.putFloat("fuelLast", g_persist.fuelLastTank);
}

void storeSaveGpsTime(uint32_t epochSec) {
  // A10: 先校验写入结果, 成功后再更新运行时状态; 写后读回校验,
  // 防止写入失败或数据不一致时运行时仍认为保存成功。
  if (s_pref.putUInt("lastGps", epochSec) != 4) return;
  if (s_pref.getUInt("lastGps", 0) != epochSec) return;
  g_persist.lastGpsEpoch = epochSec;
  s_gpsEpochSavedMs = millis();  // P2-42: 记下保存时刻, 供行车日志时间推算
  s_gpsEpochSavedThisBoot = true;
}

// P2-46: 生日写入 NVS (S4 修订版: 单键 "birth", uint32, 编码 month*100+day; 0=未设置/已清除)。
//   取代旧两键 birthM/birthD: 单次 putUInt + 读回校验, 失败时 NVS 与 RAM 均保持旧值,
//   不存在"新月旧日"的混合态; 旧两键回滚段 (A2-1 缺口: 回滚写不查返回值) 随之消除。
//   合法值: 月 1..12、日 1..31 (编码 101..1231, 但范围内仍有非法组合, 如 132=1月32日,
//   故以分解后的月/日双重校验为准, 不只验范围)。(0,0)=清除, 写 0; 其他非法输入返回
//   INVALID_INPUT, 不动 NVS/RAM (main.cpp SETBIRTHDAY 已先按月校验日数, 此处是第二道防线)。
//   返回状态 (W3, 取代 bool): OK=成功; SAVE_FAILED=写失败或读回不一致, 但恢复写后
//   读回确认旧值在位 (旧值确认保留); RESTORE_FAILED=恢复写失败或恢复后读回旧值不在位,
//   NVS 状态可能异常 (可能留错误新值), RAM 仍为旧值 (不谎报成功)。恢复后读回确认的
//   意义: 新键写本身失败时 NVS 本就没动, 恢复写即使失败旧值也在位, 此时仍报 SAVE_FAILED
//   而非误报异常; 只有读回证明旧值确实不在位时才报 RESTORE_FAILED。
//   S4 是设计批准, 不是 NVS 写原子性的无条件保证, 断电保持须台架/实车验证。
//   迁移见 storeLoadBirthday() (storeBegin() 调); 新键不存在时读旧 birthM/birthD 迁移。
BirthdaySaveStatus storeSaveBirthday(uint8_t month, uint8_t day) {
  uint32_t newV;
  if (month == 0 && day == 0) newV = 0;  // 清除
  else if (month >= 1 && month <= 12 && day >= 1 && day <= 31)
    newV = (uint32_t)month * 100 + day;
  else return BirthdaySaveStatus::INVALID_INPUT;  // 非法输入: 不动 NVS/RAM
  uint32_t oldV = s_pref.getUInt("birth", 0);
  if (s_pref.putUInt("birth", newV) != 4 ||
      s_pref.getUInt("birth", 0xFFFFFFFF) != newV) {
    // 失败: 尽力恢复旧值 (put 失败时 NVS 本就没动, 恢复写是冗余的同一值; 读回不一致
    // 时恢复写把被写错的新值改回旧值)。恢复写成功与否都要读回确认旧值是否确实在位,
    // 只有旧值在位才算 SAVE_FAILED (旧值确认保留), 否则 RESTORE_FAILED。
    s_pref.putUInt("birth", oldV);
    if (s_pref.getUInt("birth", 0xFFFFFFFF) == oldV)
      return BirthdaySaveStatus::SAVE_FAILED;
    return BirthdaySaveStatus::RESTORE_FAILED;
  }
  if (newV == 0) {
    g_persist.birthMonth = 0;
    g_persist.birthDay = 0;
  } else {
    g_persist.birthMonth = (uint8_t)(newV / 100);
    g_persist.birthDay = (uint8_t)(newV % 100);
  }
  return BirthdaySaveStatus::OK;
}

// S4 迁移 (storeBegin() 调, 新键不存在时读旧 birthM/birthD; 返回 true=g_persist 已是
// 有效生日, false=未设置或迁移未完成)。旧键处理选 (a) 迁移成功后删除旧键: 单源头,
// 不留 stale 旧键被日后误读; 迁移成功前不删旧数据。断电发生在各步骤时的数据状态:
//   - 写新键前断电: 新键不存在, 旧键原样, 下次开机重试迁移;
//   - 写新键后、删旧键前断电: 新键已是权威 (带读回校验), 下次开机读新键并顺手清掉残留旧键;
//   - 删旧键过程中断电: remove 是单键操作, 至多残留一个旧键, 新键已权威, 残留旧键永不再读。
//   旧键不全/非法/读失败 -> 视为未设置, 不拼凑, 旧键原样保留; 新键值非法 -> 视为未设置,
//   不回退读旧键 (新键存在即表示迁移已发生或值已写过, 旧键是 stale 数据, 不复活),
//   残留旧键不动 (inert, 永不再读); 迁移写失败 -> RAM 仍读到旧生日 (数据未丢),
//   旧键原样保留, 下次开机重试迁移; 新键为 0 (已清除) -> 视为未设置, 残留旧键清掉不复活。
static bool storeLoadBirthday() {
  uint32_t v = s_pref.getUInt("birth", 0xFFFFFFFF);  // 哨兵默认: 区分"键不存在"与"值 0=已清除"
  if (v == 0xFFFFFFFF) {
    // 新键不存在: 尝试旧键迁移 (两键齐全且合法才迁)
    uint8_t oldM = s_pref.getUChar("birthM", 0);
    uint8_t oldD = s_pref.getUChar("birthD", 0);
    if (oldM < 1 || oldM > 12 || oldD < 1 || oldD > 31) {
      g_persist.birthMonth = 0;  // 部分/非法旧数据 (含读失败返回的 0xFF): 视为未设置
      g_persist.birthDay = 0;
      return false;
    }
    uint32_t newV = (uint32_t)oldM * 100 + oldD;
    if (s_pref.putUInt("birth", newV) != 4 ||
        s_pref.getUInt("birth", 0xFFFFFFFF) != newV) {
      // 迁移写失败: RAM 仍读到旧生日, 旧键原样保留, 下次开机重试
      g_persist.birthMonth = oldM;
      g_persist.birthDay = oldD;
      return false;
    }
    s_pref.remove("birthM");
    s_pref.remove("birthD");
    g_persist.birthMonth = oldM;
    g_persist.birthDay = oldD;
    return true;
  }
  if (v == 0) {
    // 新键存在且为 0 = 已清除: 视为未设置; 残留旧键是 stale 数据, 清掉不复活
    g_persist.birthMonth = 0;
    g_persist.birthDay = 0;
    s_pref.remove("birthM");
    s_pref.remove("birthD");
    return false;
  }
  uint8_t m = (uint8_t)(v / 100);
  uint8_t d = (uint8_t)(v % 100);
  if (m < 1 || m > 12 || d < 1 || d > 31) {
    // 新键值非法: 视为未设置 (旧键不动, 不回退)
    g_persist.birthMonth = 0;
    g_persist.birthDay = 0;
    return false;
  }
  g_persist.birthMonth = m;
  g_persist.birthDay = d;
  s_pref.remove("birthM");  // 新键权威: 清掉迁移残留旧键 (断电卡在"写新键后、删旧键前"时留下)
  s_pref.remove("birthD");
  return true;
}

// P2-47: storeSaveCorner 已删除 (CarCYD 页已删, cornerSig/gaugeSig 无调用方)

static void fsEnsure() {
  static bool ok = false;
  if (!ok) ok = LittleFS.begin(true);
}

void tripLogSample() {
  fsEnsure();
  File f = LittleFS.open("/triplog.txt", "a");
  if (!f) return;
  // 上限 1MB：满了就清空重记，防止闪存被日志写满（2026-12-02 用户问缓存会不会爆内存后加）
  // M2: 超过 384KB 就裁半 (别等分区 15/16 满: 那时剩余空间不够写临时副本)
  if (f.size() > 384 * 1024) {
    f.close();
    trimTriplog();
    f = LittleFS.open("/triplog.txt", "a");
    if (!f) return;
    if (f.size() > 700 * 1024) {  // 裁半失败的兜底: 整体清空重记
      f.close();
      LittleFS.remove("/triplog.txt");
      f = LittleFS.open("/triplog.txt", "a");
      if (!f) return;
      f.printf("# LOG ROTATED\n");
    }
  }
  // 分钟采样: 时间,车速,转速,水温,电压,负荷,里程
  // P2-42: GPS 有效用 GPS 时间; 无效时用本次开机内保存的 epoch + 流逝秒数推算;
  //   两者皆无 (如重启后尚未定位) 写 --:--:--, 不用冻结旧时间冒充实时。
  char tbuf[16];
  if (g_vd.clkValid) {
    snprintf(tbuf, sizeof(tbuf), "%02d:%02d:%02d",
             g_vd.clkHour, g_vd.clkMin, g_vd.clkSec);
  } else if (g_persist.lastGpsEpoch > 0 && s_gpsEpochSavedThisBoot) {
    int32_t el = (int32_t)(millis() - s_gpsEpochSavedMs);
    if (el < 0) el = 0;
    uint32_t ep = g_persist.lastGpsEpoch + (uint32_t)(el / 1000);
    uint32_t bj = (ep + 28800) % 86400;  // UTC epoch -> 北京时间
    snprintf(tbuf, sizeof(tbuf), "%02u:%02u:%02u",
             (unsigned)(bj / 3600), (unsigned)((bj / 60) % 60), (unsigned)(bj % 60));
  } else {
    snprintf(tbuf, sizeof(tbuf), "--:--:--");
  }
  f.printf("%s,%.0f,%.0f,%.0f,%.2f,%.0f,%.2f\n",
           tbuf,
           g_vd.speed, g_vd.rpm, g_vd.coolant, g_vd.voltage,
           g_vd.load, g_vd.tripKm);
  f.close();
  storageCleanupIfNeeded();  // 每分钟采样时顺带检查用量
}

// ============================================================
// 清理模式（2026-12-02 用户定：16MB 闪存用到 15MB 就开始清理）
// 二期分区表（partitions/v2/16m-gauge.csv）：app0/app1 各 4MB（双分区 OTA，
// 不可清理）+ assets 5MB + littlefs 1MB + coredump 64KB + 备用 1.875MB。
// 清理只盯 littlefs 数据区（1MB），按 15/16 的比例换算：用量超过数据区 93.75%
// （约 0.94MB）即触发
// 清理顺序：最旧的 CAN 录制 → 行车日志截半（留最新一半）；探测报告与设置永不删
// 录制中的 CAN 文件不删；触发点：开机、录制前、每分钟采样时、串口 CLEANUP 手动
// ============================================================
// P1-38: 比较前对两侧都做归一化（统一路径分隔符、只移除约定的前导 `/`），
// 再做完整路径或文件名精确比较；删除前再次确认录制状态和目标文件身份。
// 禁止用 strstr(nm, skip) 子串匹配（可能误跳过名称中恰好包含相同字符的其他文件）。
// （归一化在 File::name() 带/不带斜杠两种情况下都正确，与待确认第 5 项的实测结果无关。）
static bool deleteOldestCanlog(const char* skipName) {
  File root = LittleFS.open("/");
  if (!root) return false;
  const char* skip = skipName;
  if (skip && skip[0] == '/') skip++;  // canLogName() 带斜杠，目录里的名字不带
  char oldest[48] = {0};
  uint32_t oldestT = 0xFFFFFFFF;
  File f = root.openNextFile();
  while (f) {
    const char* nm = f.name();
    // nm 侧同样归一化：只移除一处前导 `/`
    // （File::name() 在不同调用下可能带/不带斜杠，只归一化 skip 侧不够）
    const char* nmN = nm;
    if (nmN && nmN[0] == '/') nmN++;
    // canlog 文件识别用前缀精确比较，不用 strstr 子串匹配
    // （"xcanlog_..." 这类名字里恰好含 canlog_ 的文件不是 CAN 录制，不能删）
    if (nmN && strncmp(nmN, "canlog_", 7) == 0 &&
        (!skip || !skip[0] || strcmp(nmN, skip) != 0)) {
      uint32_t t = f.getLastWrite();
      if (t < oldestT) { oldestT = t; snprintf(oldest, sizeof(oldest), "/%s", nmN); }
    }
    f = root.openNextFile();
  }
  if (!oldest[0]) return false;
  // 删除前再次确认：当前录制中的文件绝不删
  // （录制状态可能在选定目标后发生变化；storageCleanupDo 的 recName 是循环开始时抓的，
  //  若中途开始了新录制，skip 参数已过期，此处是最后一道防线）
  if (canIsRecording()) {
    const char* rec = canLogName();
    if (rec && rec[0] == '/') rec++;
    const char* oldN = oldest[0] == '/' ? oldest + 1 : oldest;
    if (rec && rec[0] && strcmp(oldN, rec) == 0) {
      Serial.printf("[CLEANUP] skip delete: %s is recording\n", oldest);
      return false;
    }
  }
  Serial.printf("[CLEANUP] delete oldest canlog: %s\n", oldest);
  return LittleFS.remove(oldest);
}

static void trimTriplog() {
  File f = LittleFS.open("/triplog.txt", "r");
  if (!f) return;
  size_t sz = f.size();
  if (sz < 4096) { f.close(); return; }  // 太小不截
  size_t cut = sz / 2;
  f.seek(cut);
  while (f.available()) { if (f.read() == '\n') break; }  // 对齐到行首
  File t = LittleFS.open("/triplog_tmp.txt", "w");
  if (!t) { f.close(); return; }
  t.printf("# LOG TRIMMED, kept newest half\n");
  uint8_t buf[256];
  bool okCopy = true;  // M2: 写不下就放弃, 保留原日志 (原代码不检查, 随后删原文件会丢最新数据)
  while (f.available()) {
    size_t n = f.read(buf, sizeof(buf));
    if (n == 0) break;
    if (t.write(buf, n) != n) { okCopy = false; break; }
  }
  t.close(); f.close();
  if (!okCopy) {
    LittleFS.remove("/triplog_tmp.txt");
    Serial.println("[CLEANUP] trim 空间不足, 保留原日志");
    return;
  }
  LittleFS.remove("/triplog.txt");
  LittleFS.rename("/triplog_tmp.txt", "/triplog.txt");
  Serial.printf("[CLEANUP] triplog trimmed %u bytes -> newest half\n", (unsigned)sz);
}

static void storageCleanupDo() {
  const char* recName = canIsRecording() ? canLogName() : "";
  size_t total = LittleFS.totalBytes();
  // 1. 删最旧的 CAN 录制，直到回到 15/16 以下
  while (total > 0 && LittleFS.usedBytes() * 16 >= total * 15) {
    if (!deleteOldestCanlog(recName)) break;
  }
  // 2. 还不够就截行车日志一半（留最新一半）
  if (total > 0 && LittleFS.usedBytes() * 16 >= total * 15) trimTriplog();
  size_t used = LittleFS.usedBytes();
  Serial.printf("[CLEANUP] done, now %u/%u KB (%.1f%%)\n",
                (unsigned)(used / 1024), (unsigned)(total / 1024),
                total ? used * 100.0f / total : 0);
}

void storageCleanupIfNeeded() {
  fsEnsure();
  size_t total = LittleFS.totalBytes();
  size_t used = LittleFS.usedBytes();
  if (total == 0 || used * 16 < total * 15) return;  // 未到 15/16
  Serial.printf("[CLEANUP] storage %u/%u KB (%.1f%%) >= 15/16, cleaning...\n",
                (unsigned)(used / 1024), (unsigned)(total / 1024), used * 100.0f / total);
  storageCleanupDo();
}

void storageCleanupForce() {
  fsEnsure();
  size_t total = LittleFS.totalBytes();
  size_t used = LittleFS.usedBytes();
  Serial.printf("[CLEANUP] manual: storage %u/%u KB (%.1f%%)\n",
                (unsigned)(used / 1024), (unsigned)(total / 1024),
                total ? used * 100.0f / total : 0);
  storageCleanupDo();
}

void tripLogSummary() {
  fsEnsure();
  File f = LittleFS.open("/triplog.txt", "a");
  if (!f) return;
  f.printf("# TRIP END km=%.2f min=%u avgFuel=%.1f maxCool=%.0f maxRpm=%.0f harsh=%u/%u\n",
           g_vd.tripKm, (unsigned)(g_vd.tripSec / 60), g_vd.avgFuel,
           g_vd.tripMaxCoolant, g_vd.tripMaxRpm,
           (unsigned)g_vd.harshAccel, (unsigned)g_vd.harshBrake);
  f.close();
}

// 清码前存故障码（审查 P2-1，三重保险第二条）：逐条写进行车日志；
// 冻结帧（Mode 02）固件尚未实现，只存码（见 docs/UI定版规格.md）
void tripLogDtc() {
  if (g_vd.dtcCount == 0) return;
  fsEnsure();
  File f = LittleFS.open("/triplog.txt", "a");
  if (!f) return;
  for (int i = 0; i < g_vd.dtcCount; i++) {
    f.printf("# DTC %s %s\n", g_vd.dtcCodes[i], obdDtcDesc(g_vd.dtcCodes[i]));
  }
  f.close();
}

// P2-39: 清码成功后写清前快照的故障码 (obdClearDtc 成功后复读会清零
// g_vd.dtcCount, 所以码须在清前快照、成功后凭快照写; 清码失败不写)
void tripLogDtcCodes(const char codes[][6], int count) {
  if (count <= 0) return;
  if (count > 6) count = 6;
  fsEnsure();
  File f = LittleFS.open("/triplog.txt", "a");
  if (!f) return;
  for (int i = 0; i < count; i++) {
    char code[7] = {0};
    strncpy(code, codes[i], 6);
    if (code[0] == 0) continue;
    f.printf("# DTC %s %s\n", code, obdDtcDesc(code));
  }
  f.close();
}

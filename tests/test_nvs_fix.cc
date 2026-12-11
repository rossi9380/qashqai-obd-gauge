// ============================================================
// GPT 第三轮复审 F1/F3/N1/N2 专项主机测试
// 测：F1 启动恢复（NVS=10 -> King 且 NVS 修正为 King；0-9 正常恢复；
// 11 恢复诊断页；9 恢复简表页；非法值回 King）、F3 退出持久化（退出后 lastPage
// 等于回落页）、N1 迁移写失败（putUChar 失败/读回不一致时 pageVer
// 不被置 2/3）、N2 begin() 失败（不迁移、不读持久化值）。
// 迁移含三级：ver==0 (V-A.5 存量) 与 ver==1 (V-B 存量) 的诊断页 9 -> 11，
// 及 2026-12-08 简表前移一级 ver==2 -> 3（旧二期 9 小智 -> 10、10 诊断 -> 11、
// 11 简表 -> 9，0-8 不变）。
// 说明：gauge 源码是 IDF 耦合的（Arduino 垫片/FreeRTOS/TFT），不能直接在
// 主机编；逻辑部分按固件同款实现镜像，源码部分直接读真实文件断言，
// 两者结合防止镜像与固件漂移（与 test_vb_port.cc 同款做法）。
// Preferences 垫片：本文件内 MockPrefs 按真实垫片
// xiaozhi/main/boards/es3n28p-gauge/preferences_compat.cc 的语义实现
// （begin()->bool；putUChar 成功返回写入长度 1、失败返回 0；
// getUChar 键不存在返回默认值），并额外加失败注入开关（真实垫片无
// 失败注入能力，注入只用于验证“生产代码如何处理返回值”，不证明真实
// NVS 驱动的故障表现）。覆盖边界见文件末尾注释与 10-host-test-report.md。
// 2026-12-10 fix2 (GPT 28 段): ver==2 迁移改为双标记幂等设计
// (mig2src=源页号先写+读回, mig2done=1 表示 lastPage 已迁移完):
// lastPage 写成功而 pageVer 写失败时, 下次启动不再对已迁移值重复套用
// 9→10→11→9 置换。MockPrefs 新增 keyStatus()/remove() 与注入开关,
// storeBeginMirror 的 ver==2 分支按新设计重写, 新增 §7 故障注入用例
// (GPT 28 段 4 个必覆盖用例 + 读回失败/查询失败/多启动序列/用户换页)。
// ver==0/==1 分支的映射是幂等函数 (输出再套一次不变), 不受此缺陷影响。
// 用法：g++ -std=c++17 test_nvs_fix.cc -o test_nvs_fix
//./test_nvs_fix [gauge 源码目录，默认../main/boards/es3n28p-gauge/gauge]
// （第 2 个可选参数：板目录，默认../main/boards/es3n28p-gauge，
// 用于读 preferences_compat.cc / gauge_bridge.cc）
// ============================================================
#include <algorithm>
#include <cstdio>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <map>
#include <sstream>
#include <string>
#include <vector>

static int g_pass = 0, g_fail = 0;
#define CHECK(cond, msg) do { \
if (cond) { g_pass++;} \
else { g_fail++; printf("FAIL: %s (line %d)\n", msg, __LINE__);} \
} while (0)

static std::string readFile(const std::string& path) {
std::ifstream f(path);
if (!f) return std::string();
std::ostringstream ss;
ss << f.rdbuf();
return ss.str();
}

static bool contains(const std::string& hay, const std::string& needle) {
return hay.find(needle)!= std::string::npos;
}
// 空白全剥离后比较：生产源码的对齐空格数可能调整，断言只认 token 序列
// （如 "PAGE_DIAG,     // 10" 与 "PAGE_DIAG, // 12" 等价）。
static std::string flatWs(const std::string& s) {
std::string o;
for (char c : s) if (c != ' ' && c != '\t' && c != '\n' && c != '\r') o.push_back(c);
return o;
}
static bool containsFlat(const std::string& hay, const std::string& needle) {
return flatWs(hay).find(flatWs(needle))!= std::string::npos;
}

// ---- 页常量（与真实 data.h 一致，见下方源码断言） ----
// fix4 2026-12-11: Round 页整页删除, 总 13 页 (简表 10 / 小智 11 / 诊断 12)。
static const uint8_t PAGE_KING = 0;
static const uint8_t PAGE_XIAOZHI = 11;
static const uint8_t PAGE_DIAG = 12;
static const uint8_t PAGE_SIMPLE = 10;
static const uint8_t PAGE_COUNT = 13;

// ============================================================
// MockPrefs：按 preferences_compat.cc 语义的内存模拟 + 失败注入
// beginOk=false -> begin() 返回 false（N2 注入）
// failPutCallNo >= 0 -> 第 N 次 putUChar 调用返回 0（N1 注入，
// 从 0 计数：0=第一次 put，1=第二次 put）
// failAllPut -> 全部 putUChar 返回 0
// failPutKey 非空 -> 写该键的 putUChar 恒返回 0（多启动持续失败注入，
// 如 pageVer 每次写都失败；putCount 跨启动累计，failPutCallNo 无法表达）
// failPutKeys 非空 -> 写其中任一键的 putUChar 恒返回 0（fix4：一次换页内
// 同时让取消标记与 pageVer 关闭写失败，模拟断电恰在页写之后）
// failPutKeyOnce 非空 -> 写该键的 putUChar 首次返回 0、之后恢复正常
// （fix5：标记写重试恢复注入——首次写失败、重试成功；用后自动清空）
// failPutNos -> 指定调用序号的 putUChar 返回 0（多步失败组合注入）
// liePutKey 非空 -> 写该键的 putUChar 返回 0（报失败）但值实际落盘
// （fix6：模拟“API 返回失败，但实际值已经落盘”——putRes 与 NVS 实际
// 状态可以不一致；与 staleKey（报成功但不落盘）正好相反）
// failKeyStatusKey 非空 -> 该键的 keyStatus() 返回 QUERY_ERROR
// failGetUCharStatusKey 非空 -> 该键的 getUCharStatus() 返回 QUERY_ERROR
// （fix3：迁移标记读值失败注入——键存在但读值失败，不得把默认值当真实数据）
// failGetUCharStatusKeys 非空 -> 其中任一键的 getUCharStatus() 返回
// QUERY_ERROR（fix6：一次保存内同时让两个键读值失败，如预读 mig2take
// 与读回 lastPage 同时失败）
// failGetNotFoundKey 非空 -> 该键的 getUCharStatus() 返回 NOT_FOUND
// （fix6：模拟读值称“键不存在”——put 报成功但读回查无此键，如 GPT 32
// 段 P0-2 用例 2；与 QUERY_ERROR 不同，须区分对待）
// failRemoveKey 非空 -> 该键的 remove() 返回 false（键仍在）
// staleKey 非空 -> 该键的 put 返回 1（报成功）但值不落盘，
// 随后 getUChar 读回旧值（读回不一致注入）
// getCount -> getUChar 调用次数（N2：begin 失败时应为 0）
// ============================================================
struct MockPrefs {
std::map<std::string, uint8_t> kv;
bool begun = false;
bool beginOk = true;
int failPutCallNo = -1;
bool failAllPut = false;
std::string failPutKey;
std::string failPutKeyOnce;
std::vector<std::string> failPutKeys;
std::vector<int> failPutNos;
std::string liePutKey;
std::string failKeyStatusKey;
std::string failGetUCharStatusKey;
std::vector<std::string> failGetUCharStatusKeys;
std::string failGetNotFoundKey;
std::string failRemoveKey;
std::string staleKey;
int putCount = 0;
int getCount = 0;

bool begin(const char* /*name*/) {
if (!beginOk) return false;
begun = true;
return true;
}
uint8_t getUChar(const char* key, uint8_t def) {
getCount++;
if (!begun) return def;
auto it = kv.find(key);
return it == kv.end()? def: it->second;
}
size_t putUChar(const char* key, uint8_t value) {
if (!begun) return 0;
int n = putCount++;
if (failAllPut || n == failPutCallNo ||
(!failPutKey.empty() && failPutKey == key) ||
std::find(failPutKeys.begin(), failPutKeys.end(), key) != failPutKeys.end() ||
std::find(failPutNos.begin(), failPutNos.end(), n) != failPutNos.end()) return 0;
if (!failPutKeyOnce.empty() && failPutKeyOnce == key) { failPutKeyOnce.clear(); return 0; }
if (liePutKey == key) { kv[key] = value; return 0; } // fix6: 报失败但值已落盘（putRes 与实际状态不一致）
if (staleKey == key) return 1; // 报成功但不落盘
kv[key] = value;
return 1;
}
// fix2: 三态键查询（对照 Preferences::keyStatus，见 preferences_compat.cc）。
// EXISTS = 键存在；NOT_FOUND = 查询成功、键不存在；QUERY_ERROR = 查询本身失败
// （注入 failKeyStatusKey，或 begin 未成功时也按查询失败计——真实垫片
// handle_ 为空时 keyStatus 返回 QUERY_ERROR）。
enum class KeyStatus { EXISTS, NOT_FOUND, QUERY_ERROR };
KeyStatus keyStatus(const char* key) {
if (!begun) return KeyStatus::QUERY_ERROR;
if (failKeyStatusKey == key) return KeyStatus::QUERY_ERROR;
return kv.find(key) == kv.end() ? KeyStatus::NOT_FOUND : KeyStatus::EXISTS;
}
// fix3: 带状态的 u8 读取（对照 Preferences::getUCharStatus，见
// preferences_compat.cc）。EXISTS=读到值写出 out；NOT_FOUND=键不存在；
// QUERY_ERROR=注入 failGetUCharStatusKey，或 begin 未成功时也按查询失败计。
KeyStatus getUCharStatus(const char* key, uint8_t& out) {
if (!begun) return KeyStatus::QUERY_ERROR;
if (failGetUCharStatusKey == key) return KeyStatus::QUERY_ERROR;
if (std::find(failGetUCharStatusKeys.begin(), failGetUCharStatusKeys.end(), key) != failGetUCharStatusKeys.end()) return KeyStatus::QUERY_ERROR;
if (failGetNotFoundKey == key) return KeyStatus::NOT_FOUND; // fix6: 读值称键不存在（与 QUERY_ERROR 区分）
auto it = kv.find(key);
if (it == kv.end()) return KeyStatus::NOT_FOUND;
out = it->second;
return KeyStatus::EXISTS;
}
// fix2: remove()（对照垫片：键不存在返回 false；注入 failRemoveKey 时返回 false）。
bool remove(const char* key) {
if (!begun) return false;
if (failRemoveKey == key) return false;
auto it = kv.find(key);
if (it == kv.end()) return false;
kv.erase(it);
return true;
}
void seed(const char* key, uint8_t v) { kv[key] = v;}
// 直接读底层存储（模拟离线读 NVS，如 esptool read_flash），不经过
// begin 句柄门控；用于断言“begin 失败时 NVS 未被动过”。
uint8_t stored(const char* key, uint8_t def) const {
auto it = kv.find(key);
return it == kv.end() ? def : it->second;
}
};

// ============================================================
// 镜像 1：storeBegin() 的 N2 门 + N1 迁移（逐行对照真实 store.cpp）
// 返回：nvsOk / ramPage（本趟 RAM 看到的迁移后页）/ 迁移是否完成。
// 真实代码里迁移失败时 RAM 仍为迁移后值、NVS 保持旧值、pageVer 不变，
// 此处同样：ramPage 取迁移后值，NVS 值从 mock 里读。
// ============================================================
struct BeginResult {
bool nvsOk = false;
bool migrated = false; // pageVer 成功置 2 (ver==0/1) 或 3 (ver==2) 或 5 (ver==3/4, fix4)
uint8_t ramPage = 0;
};

static BeginResult storeBeginMirror(MockPrefs& pref) {
BeginResult r;
if (!pref.begin("gauge")) { // N2：失败即返回，不迁移、不读
r.nvsOk = false;
return r;
}
r.nvsOk = true;
uint8_t lastPage = pref.getUChar("lastPage", 0);
uint8_t pageVer = pref.getUChar("pageVer", 0);
if (pageVer == 0) {
if (lastPage >= 2 && lastPage <= 5) lastPage += 4;
if (lastPage == 9) lastPage = 11;
bool ok = pref.putUChar("lastPage", lastPage) == 1 &&
pref.getUChar("lastPage", 0xFF) == lastPage;
if (!ok) {
// lastPage 写/读回失败：不置 pageVer=2，下次开机重试
} else if (pref.putUChar("pageVer", 2)!= 1 ||
pref.getUChar("pageVer", 0xFF)!= 2) {
// pageVer 写/读回失败：pageVer 保持 0
} else {
r.migrated = true;
}
} else if (pageVer == 1) {
bool ok = true;
if (lastPage == 9) {
lastPage = 11;
ok = pref.putUChar("lastPage", lastPage) == 1 &&
pref.getUChar("lastPage", 0xFF) == lastPage;
}
if (ok && (pref.putUChar("pageVer", 2)!= 1 ||
pref.getUChar("pageVer", 0xFF)!= 2)) {
ok = false;
} else if (ok) {
r.migrated = true;
}
} else if (pageVer == 2) {
// 2026-12-08 简表前移：旧二期 9=小智 -> 10，10=诊断 -> 11，11=简表 -> 9；0-8 不变。
// 2026-12-10 fix3：双标记 + 用户接管取消（逐行对照真实 store.cpp）。
// mig2cancel=1 表示迁移未完成期间用户已主动切页（storeSavePageMirror 写），
// 下次启动只升 pageVer，不再改写 lastPage；mig2src/mig2done 改用
// getUCharStatus 带状态读，读值失败时整轮跳过、不猜测。
// 2026-12-10 fix4 (GPT 30 段 O10 闭环)：重试路径 (mig2src 已存) 绝不重写
// lastPage，只升 pageVer 关迁移；损坏的 mig2cancel 视为已接管；
// storeSavePageMirror 改页先行（先写 lastPage 并校验，再写取消+关闭）。
// 2026-12-10 fix5 (GPT 31 段 P0)：新增独立接管标记 mig2take（存页号），
// 只在 mig2take==当前 lastPage 时才视为接管；读值失败整轮跳过；清理点
// 由三标记扩为四标记（含 mig2take）。
// 2026-12-10 fix6 (GPT 32 段 P0)：fix5 的 preserve 布尔规则废除，改为
// 双槽证据——新增 mig2prev（存旧接管页号）；不确定的保存先把旧证据复制
// 到 mig2prev 再写新标记；迁移分支 mig2take==cur 或 mig2prev==cur 任一
// 成立即接管；清理点由四标记扩为五标记（含 mig2prev）。
uint8_t cur = lastPage;
MockPrefs::KeyStatus srcSt = pref.keyStatus("mig2src");
MockPrefs::KeyStatus doneSt = pref.keyStatus("mig2done");
MockPrefs::KeyStatus cancelSt = pref.keyStatus("mig2cancel");
MockPrefs::KeyStatus takeSt = pref.keyStatus("mig2take");
MockPrefs::KeyStatus prevSt = pref.keyStatus("mig2prev"); // fix6: 第二证据槽（旧接管页号）
if (srcSt == MockPrefs::KeyStatus::QUERY_ERROR ||
doneSt == MockPrefs::KeyStatus::QUERY_ERROR ||
cancelSt == MockPrefs::KeyStatus::QUERY_ERROR ||
takeSt == MockPrefs::KeyStatus::QUERY_ERROR ||
prevSt == MockPrefs::KeyStatus::QUERY_ERROR) {
// 标记查询失败：本轮跳过，pageVer 保持 2，RAM 保持当前值，不猜、不写。
} else {
uint8_t src = 0xFF;
bool done = false;
bool readOk = true;
if (srcSt == MockPrefs::KeyStatus::EXISTS) {
if (pref.getUCharStatus("mig2src", src) != MockPrefs::KeyStatus::EXISTS)
readOk = false;
}
if (doneSt == MockPrefs::KeyStatus::EXISTS) {
uint8_t d = 0;
if (pref.getUCharStatus("mig2done", d) != MockPrefs::KeyStatus::EXISTS)
readOk = false;
else done = (d == 1);
}
bool cancelled = false;
bool cancelReadOk = true;
if (cancelSt == MockPrefs::KeyStatus::EXISTS) {
uint8_t cv = 0;
if (pref.getUCharStatus("mig2cancel", cv) != MockPrefs::KeyStatus::EXISTS)
cancelReadOk = false;
else if (cv == 1) cancelled = true;
else cancelled = true; // fix4 (GPT 30 段边界 B)：损坏值（非 1）视为已接管，不再清除后继续迁移
}
bool srcBad = (srcSt == MockPrefs::KeyStatus::EXISTS) &&
!(src == 9 || src == 10 || src == 11);
// fix5: 独立接管标记 mig2take（存页号）。只在标记值==当前 lastPage 时
// 才视为接管；不一致时忽略（页写失败/读回说谎时无假阳性）。
// fix6: 第二证据槽 mig2prev（存旧接管页号）。同款校验：只在值==当前
// lastPage 时才视为接管；两槽任一匹配即接管。
bool take = false;
bool takeReadOk = true;
if (takeSt == MockPrefs::KeyStatus::EXISTS) {
uint8_t tv = 0;
if (pref.getUCharStatus("mig2take", tv) != MockPrefs::KeyStatus::EXISTS)
takeReadOk = false;
else if (tv == cur) take = true;
}
bool prev = false;
bool prevReadOk = true;
if (prevSt == MockPrefs::KeyStatus::EXISTS) {
uint8_t pv2 = 0;
if (pref.getUCharStatus("mig2prev", pv2) != MockPrefs::KeyStatus::EXISTS)
prevReadOk = false;
else if (pv2 == cur) prev = true;
}
if (take || prev) cancelled = true;
if (!readOk || !cancelReadOk || !takeReadOk || !prevReadOk) {
// 标记读值失败：本轮跳过，pageVer 保持 2，RAM 保持当前值，不猜、不写。
} else if (cancelled) {
// 用户已接管页面选择：只升 pageVer，不动 lastPage；成功后清四标记。
if (pref.putUChar("pageVer", 3) == 1 &&
pref.getUChar("pageVer", 0xFF) == 3) {
pref.remove("mig2src");
pref.remove("mig2done");
pref.remove("mig2cancel");
pref.remove("mig2take");
pref.remove("mig2prev");
r.migrated = true;
}
} else if (srcBad) {
// 标记损坏：源未知，不动 lastPage，只升 pageVer 关迁移，顺手清标记。
if (pref.putUChar("pageVer", 3) == 1 &&
pref.getUChar("pageVer", 0xFF) == 3) {
pref.remove("mig2src");
pref.remove("mig2done");
pref.remove("mig2cancel");
pref.remove("mig2take");
pref.remove("mig2prev");
r.migrated = true;
}
} else if (done) {
// 已迁移完：不碰 lastPage，只升 pageVer；成功后清标记。
if (pref.putUChar("pageVer", 3) == 1 &&
pref.getUChar("pageVer", 0xFF) == 3) {
pref.remove("mig2src");
pref.remove("mig2done");
pref.remove("mig2cancel");
pref.remove("mig2take");
pref.remove("mig2prev");
r.migrated = true;
}
} else if (srcSt == MockPrefs::KeyStatus::EXISTS) {
// fix4 (GPT 30 段 O10 闭环) 重试路径：迁移已尝试过 (mig2src 已存)，
// 绝不重写 lastPage，只升 pageVer 关迁移、清标记（“迁移中断前未写”
// 与“用户事后切到源页”在 NVS 里无法区分，任何重写都可能覆盖选择）。
if (pref.putUChar("pageVer", 3) == 1 &&
pref.getUChar("pageVer", 0xFF) == 3) {
pref.remove("mig2src");
pref.remove("mig2done");
pref.remove("mig2cancel");
pref.remove("mig2take");
pref.remove("mig2prev");
r.migrated = true;
}
} else {
// fix4 首次路径：mig2src 不存在，cur 必是旧映射值，可安全迁移。
uint8_t migSrc = cur;
uint8_t tgt = migSrc;
if (tgt == 9) tgt = 10;
else if (tgt == 10) tgt = 11;
else if (tgt == 11) tgt = 9;
bool needMove = (migSrc == 9 || migSrc == 10 || migSrc == 11);
if (!needMove) {
// 0-8 不变：只升 pageVer（原有行为，本身幂等）。成功后清掉可能残留的
// 接管标记 (fix5: mig2take 只在 ver==2 分支被读, pageVer==3 后无用)。
if (pref.putUChar("pageVer", 3) == 1 &&
pref.getUChar("pageVer", 0xFF) == 3) {
pref.remove("mig2take");
pref.remove("mig2prev");
r.migrated = true;
}
} else {
lastPage = tgt; // RAM 先取目标值
bool ok = true;
// 先存源标记（写+读回校验）；失败则本轮跳过，lastPage 不动。
if (pref.putUChar("mig2src", migSrc) != 1 ||
pref.getUChar("mig2src", 0xFF) != migSrc) ok = false;
if (ok) {
if (pref.putUChar("lastPage", tgt) != 1 ||
pref.getUChar("lastPage", 0xFF) != tgt) ok = false;
}
if (ok) {
// 记完成标记；即使这步失败仍继续升 pageVer（与真实代码一致）。
if (pref.putUChar("mig2done", 1) != 1 ||
pref.getUChar("mig2done", 0xFF) != 1) {
// 告警：仍继续升 pageVer。
}
}
if (ok) {
if (pref.putUChar("pageVer", 3) == 1 &&
pref.getUChar("pageVer", 0xFF) == 3) {
pref.remove("mig2src");
pref.remove("mig2done");
pref.remove("mig2cancel");
pref.remove("mig2take");
pref.remove("mig2prev");
r.migrated = true;
}
}
}
}
}
} else if (pageVer == 3) {
// fix4 2026-12-11 Round 页删除 (pageVer==3 -> 5): 12 页 -> 13 页, 映射与真实
// store.cpp pageVer==3 分支逐行对照 (mig3src/mig3done/mig3cancel/
// mig3take/mig3prev 五标记, 结构与 mig2 分支一一对应)。
//   0 不变; 1-11 -> +1; 防御 12->11/13->12 (旧 3->4 已写过 14 页值)。
uint8_t cur = lastPage;
MockPrefs::KeyStatus srcSt = pref.keyStatus("mig3src");
MockPrefs::KeyStatus doneSt = pref.keyStatus("mig3done");
MockPrefs::KeyStatus cancelSt = pref.keyStatus("mig3cancel");
MockPrefs::KeyStatus takeSt = pref.keyStatus("mig3take");
MockPrefs::KeyStatus prevSt = pref.keyStatus("mig3prev");
if (srcSt == MockPrefs::KeyStatus::QUERY_ERROR ||
doneSt == MockPrefs::KeyStatus::QUERY_ERROR ||
cancelSt == MockPrefs::KeyStatus::QUERY_ERROR ||
takeSt == MockPrefs::KeyStatus::QUERY_ERROR ||
prevSt == MockPrefs::KeyStatus::QUERY_ERROR) {
// 标记查询失败：本轮跳过，pageVer 保持 3，RAM 保持当前值，不猜、不写。
} else {
uint8_t src = 0xFF;
bool done = false;
bool readOk = true;
if (srcSt == MockPrefs::KeyStatus::EXISTS) {
if (pref.getUCharStatus("mig3src", src) != MockPrefs::KeyStatus::EXISTS)
readOk = false;
}
if (doneSt == MockPrefs::KeyStatus::EXISTS) {
uint8_t d = 0;
if (pref.getUCharStatus("mig3done", d) != MockPrefs::KeyStatus::EXISTS)
readOk = false;
else done = (d == 1);
}
bool cancelled = false;
bool cancelReadOk = true;
if (cancelSt == MockPrefs::KeyStatus::EXISTS) {
uint8_t cv = 0;
if (pref.getUCharStatus("mig3cancel", cv) != MockPrefs::KeyStatus::EXISTS)
cancelReadOk = false;
else if (cv == 1) cancelled = true;
else cancelled = true; // 损坏值（非 1）视为已接管
}
bool srcBad = (srcSt == MockPrefs::KeyStatus::EXISTS) &&
!(src >= 1 && src <= 13);
bool take = false;
bool takeReadOk = true;
if (takeSt == MockPrefs::KeyStatus::EXISTS) {
uint8_t tv = 0;
if (pref.getUCharStatus("mig3take", tv) != MockPrefs::KeyStatus::EXISTS)
takeReadOk = false;
else if (tv == cur) take = true;
}
bool prev = false;
bool prevReadOk = true;
if (prevSt == MockPrefs::KeyStatus::EXISTS) {
uint8_t pv2 = 0;
if (pref.getUCharStatus("mig3prev", pv2) != MockPrefs::KeyStatus::EXISTS)
prevReadOk = false;
else if (pv2 == cur) prev = true;
}
if (take || prev) cancelled = true;
if (!readOk || !cancelReadOk || !takeReadOk || !prevReadOk) {
// 标记读值失败：本轮跳过，pageVer 保持 3，RAM 保持当前值，不猜、不写。
} else if (cancelled) {
// 用户已接管页面选择：只升 pageVer，不动 lastPage；成功后清五标记。
if (pref.putUChar("pageVer", 5) == 1 &&
pref.getUChar("pageVer", 0xFF) == 5) {
pref.remove("mig3src");
pref.remove("mig3done");
pref.remove("mig3cancel");
pref.remove("mig3take");
pref.remove("mig3prev");
r.migrated = true;
}
} else if (srcBad) {
// 标记损坏：源未知，不动 lastPage，只升 pageVer 关迁移，顺手清标记。
if (pref.putUChar("pageVer", 5) == 1 &&
pref.getUChar("pageVer", 0xFF) == 5) {
pref.remove("mig3src");
pref.remove("mig3done");
pref.remove("mig3cancel");
pref.remove("mig3take");
pref.remove("mig3prev");
r.migrated = true;
}
} else if (done) {
// 已迁移完：不碰 lastPage，只升 pageVer；成功后清标记。
if (pref.putUChar("pageVer", 5) == 1 &&
pref.getUChar("pageVer", 0xFF) == 5) {
pref.remove("mig3src");
pref.remove("mig3done");
pref.remove("mig3cancel");
pref.remove("mig3take");
pref.remove("mig3prev");
r.migrated = true;
}
} else if (srcSt == MockPrefs::KeyStatus::EXISTS) {
// 重试路径：迁移已尝试过 (mig3src 已存)，绝不重写 lastPage，
// 只升 pageVer 关迁移、清标记。
if (pref.putUChar("pageVer", 5) == 1 &&
pref.getUChar("pageVer", 0xFF) == 5) {
pref.remove("mig3src");
pref.remove("mig3done");
pref.remove("mig3cancel");
pref.remove("mig3take");
pref.remove("mig3prev");
r.migrated = true;
}
} else {
// 首次路径：mig3src 不存在，cur 必是旧映射值，可安全迁移。
uint8_t migSrc = cur;
uint8_t tgt = migSrc;
if (tgt == 0) tgt = 0;
else if (tgt <= 11) tgt = tgt + 1;
else if (tgt == 12) tgt = 11;
else if (tgt == 13) tgt = 12;
bool needMove = (migSrc >= 1 && migSrc <= 13);
if (!needMove) {
// 0 不变：只升 pageVer。成功后清掉可能残留的接管标记。
if (pref.putUChar("pageVer", 5) == 1 &&
pref.getUChar("pageVer", 0xFF) == 5) {
pref.remove("mig3take");
pref.remove("mig3prev");
r.migrated = true;
}
} else {
lastPage = tgt; // RAM 先取目标值
bool ok = true;
// 先存源标记（写+读回校验）；失败则本轮跳过，lastPage 不动。
if (pref.putUChar("mig3src", migSrc) != 1 ||
pref.getUChar("mig3src", 0xFF) != migSrc) ok = false;
if (ok) {
if (pref.putUChar("lastPage", tgt) != 1 ||
pref.getUChar("lastPage", 0xFF) != tgt) ok = false;
}
if (ok) {
// 记完成标记；即使这步失败仍继续升 pageVer（与真实代码一致）。
if (pref.putUChar("mig3done", 1) != 1 ||
pref.getUChar("mig3done", 0xFF) != 1) {
// 告警：仍继续升 pageVer。
}
}
if (ok) {
if (pref.putUChar("pageVer", 5) == 1 &&
pref.getUChar("pageVer", 0xFF) == 5) {
pref.remove("mig3src");
pref.remove("mig3done");
pref.remove("mig3cancel");
pref.remove("mig3take");
pref.remove("mig3prev");
r.migrated = true;
}
}
}
}
}
} else if (pageVer == 4) {
// fix4 2026-12-11 Round 页删除 (pageVer==4 -> 5): 14 页 -> 13 页, 映射与真实
// store.cpp pageVer==4 分支逐行对照 (mig4src/mig4done/mig4cancel/
// mig4take/mig4prev 五标记, 结构与 mig3 分支一一对应)。
//   0-4 不变 (Round 4 折到弧形新页 4); 5-13 -> -1。
uint8_t cur = lastPage;
MockPrefs::KeyStatus srcSt = pref.keyStatus("mig4src");
MockPrefs::KeyStatus doneSt = pref.keyStatus("mig4done");
MockPrefs::KeyStatus cancelSt = pref.keyStatus("mig4cancel");
MockPrefs::KeyStatus takeSt = pref.keyStatus("mig4take");
MockPrefs::KeyStatus prevSt = pref.keyStatus("mig4prev");
if (srcSt == MockPrefs::KeyStatus::QUERY_ERROR ||
doneSt == MockPrefs::KeyStatus::QUERY_ERROR ||
cancelSt == MockPrefs::KeyStatus::QUERY_ERROR ||
takeSt == MockPrefs::KeyStatus::QUERY_ERROR ||
prevSt == MockPrefs::KeyStatus::QUERY_ERROR) {
// 标记查询失败：本轮跳过，pageVer 保持 4，RAM 保持当前值，不猜、不写。
} else {
uint8_t src = 0xFF;
bool done = false;
bool readOk = true;
if (srcSt == MockPrefs::KeyStatus::EXISTS) {
if (pref.getUCharStatus("mig4src", src) != MockPrefs::KeyStatus::EXISTS)
readOk = false;
}
if (doneSt == MockPrefs::KeyStatus::EXISTS) {
uint8_t d = 0;
if (pref.getUCharStatus("mig4done", d) != MockPrefs::KeyStatus::EXISTS)
readOk = false;
else done = (d == 1);
}
bool cancelled = false;
bool cancelReadOk = true;
if (cancelSt == MockPrefs::KeyStatus::EXISTS) {
uint8_t cv = 0;
if (pref.getUCharStatus("mig4cancel", cv) != MockPrefs::KeyStatus::EXISTS)
cancelReadOk = false;
else if (cv == 1) cancelled = true;
else cancelled = true; // 损坏值（非 1）视为已接管
}
bool srcBad = (srcSt == MockPrefs::KeyStatus::EXISTS) &&
!(src >= 5 && src <= 13);
bool take = false;
bool takeReadOk = true;
if (takeSt == MockPrefs::KeyStatus::EXISTS) {
uint8_t tv = 0;
if (pref.getUCharStatus("mig4take", tv) != MockPrefs::KeyStatus::EXISTS)
takeReadOk = false;
else if (tv == cur) take = true;
}
bool prev = false;
bool prevReadOk = true;
if (prevSt == MockPrefs::KeyStatus::EXISTS) {
uint8_t pv2 = 0;
if (pref.getUCharStatus("mig4prev", pv2) != MockPrefs::KeyStatus::EXISTS)
prevReadOk = false;
else if (pv2 == cur) prev = true;
}
if (take || prev) cancelled = true;
if (!readOk || !cancelReadOk || !takeReadOk || !prevReadOk) {
// 标记读值失败：本轮跳过，pageVer 保持 4，RAM 保持当前值，不猜、不写。
} else if (cancelled) {
// 用户已接管页面选择：只升 pageVer，不动 lastPage；成功后清五标记。
if (pref.putUChar("pageVer", 5) == 1 &&
pref.getUChar("pageVer", 0xFF) == 5) {
pref.remove("mig4src");
pref.remove("mig4done");
pref.remove("mig4cancel");
pref.remove("mig4take");
pref.remove("mig4prev");
r.migrated = true;
}
} else if (srcBad) {
// 标记损坏：源未知，不动 lastPage，只升 pageVer 关迁移，顺手清标记。
if (pref.putUChar("pageVer", 5) == 1 &&
pref.getUChar("pageVer", 0xFF) == 5) {
pref.remove("mig4src");
pref.remove("mig4done");
pref.remove("mig4cancel");
pref.remove("mig4take");
pref.remove("mig4prev");
r.migrated = true;
}
} else if (done) {
// 已迁移完：不碰 lastPage，只升 pageVer；成功后清标记。
if (pref.putUChar("pageVer", 5) == 1 &&
pref.getUChar("pageVer", 0xFF) == 5) {
pref.remove("mig4src");
pref.remove("mig4done");
pref.remove("mig4cancel");
pref.remove("mig4take");
pref.remove("mig4prev");
r.migrated = true;
}
} else if (srcSt == MockPrefs::KeyStatus::EXISTS) {
// 重试路径：迁移已尝试过 (mig4src 已存)，绝不重写 lastPage，
// 只升 pageVer 关迁移、清标记。
if (pref.putUChar("pageVer", 5) == 1 &&
pref.getUChar("pageVer", 0xFF) == 5) {
pref.remove("mig4src");
pref.remove("mig4done");
pref.remove("mig4cancel");
pref.remove("mig4take");
pref.remove("mig4prev");
r.migrated = true;
}
} else {
// 首次路径：mig4src 不存在，cur 必是旧映射值，可安全迁移。
uint8_t migSrc = cur;
uint8_t tgt = migSrc;
if (tgt <= 4) tgt = tgt;
else if (tgt <= 13) tgt = tgt - 1;
bool needMove = (migSrc >= 5 && migSrc <= 13);
if (!needMove) {
// 0-4 不变：只升 pageVer。成功后清掉可能残留的接管标记。
if (pref.putUChar("pageVer", 5) == 1 &&
pref.getUChar("pageVer", 0xFF) == 5) {
pref.remove("mig4take");
pref.remove("mig4prev");
r.migrated = true;
}
} else {
lastPage = tgt; // RAM 先取目标值
bool ok = true;
// 先存源标记（写+读回校验）；失败则本轮跳过，lastPage 不动。
if (pref.putUChar("mig4src", migSrc) != 1 ||
pref.getUChar("mig4src", 0xFF) != migSrc) ok = false;
if (ok) {
if (pref.putUChar("lastPage", tgt) != 1 ||
pref.getUChar("lastPage", 0xFF) != tgt) ok = false;
}
if (ok) {
// 记完成标记；即使这步失败仍继续升 pageVer（与真实代码一致）。
if (pref.putUChar("mig4done", 1) != 1 ||
pref.getUChar("mig4done", 0xFF) != 1) {
// 告警：仍继续升 pageVer。
}
}
if (ok) {
if (pref.putUChar("pageVer", 5) == 1 &&
pref.getUChar("pageVer", 0xFF) == 5) {
pref.remove("mig4src");
pref.remove("mig4done");
pref.remove("mig4cancel");
pref.remove("mig4take");
pref.remove("mig4prev");
r.migrated = true;
}
}
}
}
}
} else {
r.migrated = true; // pageVer>=5：已迁移过，无事可做
}
r.ramPage = lastPage;
return r;
}

// ============================================================
// 镜像 2：F1 启动恢复（逐行对照真实 main.cpp gaugeTaskSetup）
// storeSavePage(PAGE_KING) 以 putUChar("lastPage", 0) 表示。
// ============================================================
struct RestoreResult {
uint8_t g_page = 0;
bool nvsCorrected = false; // 是否把 NVS 修正为 King
};

static RestoreResult startupRestoreMirror(MockPrefs& pref, uint8_t lastPage) {
RestoreResult r;
uint8_t g_page = lastPage < PAGE_COUNT? lastPage: PAGE_KING;
if (g_page == PAGE_XIAOZHI) {
g_page = PAGE_KING;
pref.putUChar("lastPage", PAGE_KING);
r.nvsCorrected = true;
}
r.g_page = g_page;
return r;
}

// ============================================================
// 镜像 3：F3 退出持久化（逐行对照真实 ui.cpp uiExitXiaozhiPage）
// uiSetPage：p>=PAGE_COUNT 钳为 0；p==g_page 时不动作；
// storeSavePage(prev)：无条件写 NVS lastPage=prev。
// ============================================================
struct ExitResult {
uint8_t g_page = 0;
};

static ExitResult exitMirror(MockPrefs& pref, uint8_t curPage, uint8_t prevPage) {
ExitResult r;
uint8_t p = prevPage;
if (p >= PAGE_COUNT) p = 0;
r.g_page = (p == curPage)? curPage: p;
pref.putUChar("lastPage", prevPage);
return r;
}

// ============================================================
// 镜像 4：storeSavePage() 的 fix6 接管（逐行对照真实 store.cpp）
// 写与读回分开处理 + 双槽接管证据（mig2take 存新页号，mig2prev 存旧页号）。
// 流程：读 pageVer 定是否待处理（==2 或读失败）；待处理时先读旧证据
// （mig2take 是否存在及其值），再写页（put 与读回分开判断：确认/可能/
// 确定未落盘），确定未落盘直接返回；已确认时直接写新标记；不确定时双
// 保护——先把旧证据复制到 mig2prev（写+读回校验，最多重试 3 次），复制
// 成功（或无旧证据）时再写新标记，复制失败或旧标记读不到时不覆写旧标记；
// 只要页面可能已落盘就尝试关闭。
// 关闭：pageVer 读失败时仍写取消标记后返回；done 读失败不跳过，仍尝试
// 取消与关闭；mig2done==1 时无操作；关闭成功后清五标记。
// fix5 的 preserve 布尔规则已废除（见 fix6 报告 §2）；旧证据的保护改由
// “复制到第二槽”这一结构保证。
// ============================================================
static void storeMig2TakeMarkMirror(MockPrefs& pref, uint8_t page) {
for (int attempt = 0; attempt < 3; attempt++) {
uint8_t rb = 0;
if (pref.putUChar("mig2take", page) == 1 &&
pref.getUCharStatus("mig2take", rb) == MockPrefs::KeyStatus::EXISTS &&
rb == page)
return;
}
}
static bool storeMig2PrevMarkMirror(MockPrefs& pref, uint8_t page) {
for (int attempt = 0; attempt < 3; attempt++) {
uint8_t rb = 0;
if (pref.putUChar("mig2prev", page) == 1 &&
pref.getUCharStatus("mig2prev", rb) == MockPrefs::KeyStatus::EXISTS &&
rb == page)
return true;
}
return false;
}
// 2026-12-11 新增两页: mig3 接管标记镜像 (与 mig2 同款, 只改键名)。
static void storeMig3TakeMarkMirror(MockPrefs& pref, uint8_t page) {
for (int attempt = 0; attempt < 3; attempt++) {
uint8_t rb = 0;
if (pref.putUChar("mig3take", page) == 1 &&
pref.getUCharStatus("mig3take", rb) == MockPrefs::KeyStatus::EXISTS &&
rb == page)
return;
}
}
static bool storeMig3PrevMarkMirror(MockPrefs& pref, uint8_t page) {
for (int attempt = 0; attempt < 3; attempt++) {
uint8_t rb = 0;
if (pref.putUChar("mig3prev", page) == 1 &&
pref.getUCharStatus("mig3prev", rb) == MockPrefs::KeyStatus::EXISTS &&
rb == page)
return true;
}
return false;
}
// fix4: mig4 接管标记镜像 (与 mig3 同款, 只改键名)。
static void storeMig4TakeMarkMirror(MockPrefs& pref, uint8_t page) {
for (int attempt = 0; attempt < 3; attempt++) {
uint8_t rb = 0;
if (pref.putUChar("mig4take", page) == 1 &&
pref.getUCharStatus("mig4take", rb) == MockPrefs::KeyStatus::EXISTS &&
rb == page)
return;
}
}
static bool storeMig4PrevMarkMirror(MockPrefs& pref, uint8_t page) {
for (int attempt = 0; attempt < 3; attempt++) {
uint8_t rb = 0;
if (pref.putUChar("mig4prev", page) == 1 &&
pref.getUCharStatus("mig4prev", rb) == MockPrefs::KeyStatus::EXISTS &&
rb == page)
return true;
}
return false;
}
// 为一迁移级写接管证据 (镜像 storeMigTakeForLevel)。level=2 用 mig2*,
// level=3 用 mig3*, level=4 用 mig4* (fix4)。confirmed 直接写 take; 否则走双保护
// (先复制旧证据到 prev 槽, 再写新标记; 复制失败或旧标记读不到时不覆写旧标记)。
static void storeMigTakeForLevelMirror(MockPrefs& pref, uint8_t level, uint8_t page,
bool confirmed, MockPrefs::KeyStatus takeSt, uint8_t oldTake) {
if (confirmed) {
if (level == 4) storeMig4TakeMarkMirror(pref, page);
else if (level == 3) storeMig3TakeMarkMirror(pref, page);
else storeMig2TakeMarkMirror(pref, page);
return;
}
bool canOverwrite = true;
if (takeSt == MockPrefs::KeyStatus::EXISTS) {
canOverwrite = (level == 4) ? storeMig4PrevMarkMirror(pref, oldTake)
: (level == 3) ? storeMig3PrevMarkMirror(pref, oldTake)
: storeMig2PrevMarkMirror(pref, oldTake);
} else if (takeSt == MockPrefs::KeyStatus::QUERY_ERROR) {
canOverwrite = false;
}
if (canOverwrite) {
if (level == 4) storeMig4TakeMarkMirror(pref, page);
else if (level == 3) storeMig3TakeMarkMirror(pref, page);
else storeMig2TakeMarkMirror(pref, page);
}
}
// 接管关闭镜像 (level=2/3/4: storeMig{2,3,4}CloseOnUserSave)。
// 3/4 级不对称 (与真实代码一致): pageVer 读失败时不盲写 mig{3,4}cancel
// (由 mig{3,4}take 证据保护); 2 级读失败时仍写 mig2cancel (只在 ver==2 分支被读, 盲写无害)。
static void storeMigCloseForLevelMirror(MockPrefs& pref, uint8_t level) {
uint8_t pv = 0;
MockPrefs::KeyStatus pvSt = pref.getUCharStatus("pageVer", pv);
if (level == 2) {
if (pvSt == MockPrefs::KeyStatus::QUERY_ERROR) {
uint8_t rb = 0;
pref.putUChar("mig2cancel", 1);
pref.getUCharStatus("mig2cancel", rb);
return;
}
if (pvSt == MockPrefs::KeyStatus::NOT_FOUND) return;
if (pv == 3) {
pref.remove("mig2take");
pref.remove("mig2prev");
pref.remove("mig2cancel");
return;
}
if (pv != 2) return;
uint8_t done = 0;
MockPrefs::KeyStatus doneSt = pref.getUCharStatus("mig2done", done);
if (doneSt == MockPrefs::KeyStatus::EXISTS && done == 1) return;
uint8_t cv = 0;
MockPrefs::KeyStatus cancelSt = pref.getUCharStatus("mig2cancel", cv);
if (!(cancelSt == MockPrefs::KeyStatus::EXISTS && cv == 1)) {
uint8_t rb = 0;
pref.putUChar("mig2cancel", 1);
pref.getUCharStatus("mig2cancel", rb);
}
uint8_t pvRb = 0;
if (pref.putUChar("pageVer", 3) == 1 &&
pref.getUCharStatus("pageVer", pvRb) == MockPrefs::KeyStatus::EXISTS &&
pvRb == 3) {
pref.remove("mig2src");
pref.remove("mig2done");
pref.remove("mig2cancel");
pref.remove("mig2take");
pref.remove("mig2prev");
}
return;
}
// level==3
if (level == 3) {
if (pvSt == MockPrefs::KeyStatus::QUERY_ERROR) return; // 不盲写 mig3cancel
if (pvSt == MockPrefs::KeyStatus::NOT_FOUND) return;
if (pv == 4 || pv == 5) { // fix4: pv==4 旧版已完成; pv==5 新版已完成
pref.remove("mig3take");
pref.remove("mig3prev");
pref.remove("mig3cancel");
return;
}
if (pv != 3) return;
uint8_t done = 0;
MockPrefs::KeyStatus doneSt = pref.getUCharStatus("mig3done", done);
if (doneSt == MockPrefs::KeyStatus::EXISTS && done == 1) return;
uint8_t cv = 0;
MockPrefs::KeyStatus cancelSt = pref.getUCharStatus("mig3cancel", cv);
if (!(cancelSt == MockPrefs::KeyStatus::EXISTS && cv == 1)) {
uint8_t rb = 0;
pref.putUChar("mig3cancel", 1);
pref.getUCharStatus("mig3cancel", rb);
}
uint8_t pvRb = 0;
if (pref.putUChar("pageVer", 5) == 1 &&
pref.getUCharStatus("pageVer", pvRb) == MockPrefs::KeyStatus::EXISTS &&
pvRb == 5) {
pref.remove("mig3src");
pref.remove("mig3done");
pref.remove("mig3cancel");
pref.remove("mig3take");
pref.remove("mig3prev");
}
}
// level==4 (fix4: 与 level==3 同款, 只改级与键名)
if (level == 4) {
if (pvSt == MockPrefs::KeyStatus::QUERY_ERROR) return; // 不盲写 mig4cancel
if (pvSt == MockPrefs::KeyStatus::NOT_FOUND) return;
if (pv == 5) { // fix4: mig4->5 已完成
pref.remove("mig4take");
pref.remove("mig4prev");
pref.remove("mig4cancel");
return;
}
if (pv != 4) return;
uint8_t done = 0;
MockPrefs::KeyStatus doneSt = pref.getUCharStatus("mig4done", done);
if (doneSt == MockPrefs::KeyStatus::EXISTS && done == 1) return;
uint8_t cv = 0;
MockPrefs::KeyStatus cancelSt = pref.getUCharStatus("mig4cancel", cv);
if (!(cancelSt == MockPrefs::KeyStatus::EXISTS && cv == 1)) {
uint8_t rb = 0;
pref.putUChar("mig4cancel", 1);
pref.getUCharStatus("mig4cancel", rb);
}
uint8_t pvRb = 0;
if (pref.putUChar("pageVer", 5) == 1 &&
pref.getUCharStatus("pageVer", pvRb) == MockPrefs::KeyStatus::EXISTS &&
pvRb == 5) {
pref.remove("mig4src");
pref.remove("mig4done");
pref.remove("mig4cancel");
pref.remove("mig4take");
pref.remove("mig4prev");
}
}
}
static void storeSavePageMirror(MockPrefs& pref, uint8_t page) {
// fix4: 仲裁 A 扩展到 pv==4。待处理级: pv==2 只保 2 级; pv==3 只保 3 级;
// pv==4 只保 4 级; 读失败 (未知) 三级都保。
uint8_t pv = 0;
MockPrefs::KeyStatus pvSt = pref.getUCharStatus("pageVer", pv);
bool migPending;
if (pvSt == MockPrefs::KeyStatus::QUERY_ERROR) migPending = true;
else if (pvSt == MockPrefs::KeyStatus::NOT_FOUND) migPending = false;
else migPending = (pv == 2 || pv == 3 || pv == 4);
if (!migPending) {
pref.putUChar("lastPage", page);
return;
}
bool prot2 = (pvSt == MockPrefs::KeyStatus::QUERY_ERROR) || (pv == 2);
bool prot3 = (pvSt == MockPrefs::KeyStatus::QUERY_ERROR) || (pv == 3);
bool prot4 = (pvSt == MockPrefs::KeyStatus::QUERY_ERROR) || (pv == 4);
uint8_t oldTake2 = 0xFF, oldTake3 = 0xFF, oldTake4 = 0xFF;
MockPrefs::KeyStatus takeSt2 = MockPrefs::KeyStatus::NOT_FOUND;
MockPrefs::KeyStatus takeSt3 = MockPrefs::KeyStatus::NOT_FOUND;
MockPrefs::KeyStatus takeSt4 = MockPrefs::KeyStatus::NOT_FOUND;
if (prot2) takeSt2 = pref.getUCharStatus("mig2take", oldTake2);
if (prot3) takeSt3 = pref.getUCharStatus("mig3take", oldTake3);
if (prot4) takeSt4 = pref.getUCharStatus("mig4take", oldTake4);
size_t putRes = pref.putUChar("lastPage", page);
uint8_t rbVal = 0xFF;
MockPrefs::KeyStatus rbSt = pref.getUCharStatus("lastPage", rbVal);
bool confirmed = (rbSt == MockPrefs::KeyStatus::EXISTS && rbVal == page);
bool noWrite = (putRes == 0) &&
((rbSt == MockPrefs::KeyStatus::EXISTS && rbVal != page) ||
rbSt == MockPrefs::KeyStatus::NOT_FOUND);
if (noWrite) return; // 确定未落盘：不写标记、不关闭
if (prot2) storeMigTakeForLevelMirror(pref, 2, page, confirmed, takeSt2, oldTake2);
if (prot3) storeMigTakeForLevelMirror(pref, 3, page, confirmed, takeSt3, oldTake3);
if (prot4) storeMigTakeForLevelMirror(pref, 4, page, confirmed, takeSt4, oldTake4);
if (prot2) storeMigCloseForLevelMirror(pref, 2);
if (prot3) storeMigCloseForLevelMirror(pref, 3);
if (prot4) storeMigCloseForLevelMirror(pref, 4);
}

int main(int argc, char** argv) {
std::string dir = argc > 1? argv[1]
: "../main/boards/es3n28p-gauge/gauge";
std::string boardDir = argc > 2? argv[2]: "../main/boards/es3n28p-gauge";
std::string dataH = readFile(dir + "/data.h");
std::string storeCpp = readFile(dir + "/store.cpp");
std::string storeH = readFile(dir + "/store.h");
std::string mainCpp = readFile(dir + "/main.cpp");
std::string uiCpp = readFile(dir + "/ui.cpp");
std::string inputCpp = readFile(dir + "/input.cpp");
std::string bridgeCc = readFile(boardDir + "/gauge_bridge.cc");
std::string prefCc = readFile(boardDir + "/preferences_compat.cc");
std::string prefH = readFile(boardDir + "/Preferences.h");
CHECK(!dataH.empty(), "read data.h");
CHECK(!storeCpp.empty(), "read store.cpp");
CHECK(!storeH.empty(), "read store.h");
CHECK(!mainCpp.empty(), "read main.cpp");
CHECK(!uiCpp.empty(), "read ui.cpp");
CHECK(!inputCpp.empty(), "read input.cpp");
CHECK(!bridgeCc.empty(), "read gauge_bridge.cc");
CHECK(!prefCc.empty(), "read preferences_compat.cc");
CHECK(!prefH.empty(), "read Preferences.h");

// ---- 0. 页常量与真实 data.h 一致 ----
CHECK(contains(dataH, "PAGE_KING = 0"), "data.h: PAGE_KING == 0");
CHECK(containsFlat(dataH, "PAGE_SIMPLE, // 9"), "data.h: PAGE_SIMPLE == 9 (fix10)");
CHECK(containsFlat(dataH, "PAGE_XIAOZHI, // 10"), "data.h: PAGE_XIAOZHI == 10 (fix10)");
CHECK(containsFlat(dataH, "PAGE_DIAG, // 11"), "data.h: PAGE_DIAG == 11 (fix10)");
CHECK(containsFlat(dataH, "PAGE_COUNT, // 12"), "data.h: PAGE_COUNT == 12 (fix10)");

// ---- 1. F1 启动恢复 ----
{
MockPrefs p; p.begin("gauge"); p.seed("lastPage", 11);
RestoreResult r = startupRestoreMirror(p, 11);
CHECK(r.g_page == PAGE_KING, "F1: NVS=11 (小智页) -> 启动页 King");
CHECK(r.nvsCorrected, "F1: NVS=11 -> 触发 NVS 修正");
CHECK(p.getUChar("lastPage", 0xFF) == PAGE_KING, "F1: NVS=11 -> NVS 被修正为 King(0)");
}
for (uint8_t pg = 0; pg <= 10; pg++) {
MockPrefs p; p.begin("gauge"); p.seed("lastPage", pg);
RestoreResult r = startupRestoreMirror(p, pg);
char msg[64];
snprintf(msg, sizeof msg, "F1: NVS=%u 正常恢复", pg);
CHECK(r.g_page == pg, msg);
snprintf(msg, sizeof msg, "F1: NVS=%u 不修正 NVS", pg);
CHECK(!r.nvsCorrected && p.getUChar("lastPage", 0xFF) == pg, msg);
}
{
MockPrefs p; p.begin("gauge"); p.seed("lastPage", 12);
RestoreResult r = startupRestoreMirror(p, 12);
CHECK(r.g_page == PAGE_DIAG, "F1: NVS=12 -> 恢复诊断页");
CHECK(!r.nvsCorrected && p.getUChar("lastPage", 0xFF) == 12, "F1: NVS=12 不修正 NVS");
}
{
MockPrefs p; p.begin("gauge"); p.seed("lastPage", 10);
RestoreResult r = startupRestoreMirror(p, 10);
CHECK(r.g_page == PAGE_SIMPLE, "F1: NVS=10 -> 恢复简表页");
CHECK(!r.nvsCorrected && p.getUChar("lastPage", 0xFF) == 10, "F1: NVS=10 不修正 NVS");
}
for (uint8_t pg: {13, 100, 200, 255}) {
MockPrefs p; p.begin("gauge"); p.seed("lastPage", pg);
RestoreResult r = startupRestoreMirror(p, pg);
char msg[64];
snprintf(msg, sizeof msg, "F1: NVS=%u 非法值回 King", pg);
CHECK(r.g_page == PAGE_KING, msg);
snprintf(msg, sizeof msg, "F1: NVS=%u 非法值不修正 NVS(保持原值)", pg);
CHECK(!r.nvsCorrected && p.getUChar("lastPage", 0xFF) == pg, msg);
}

// ---- 2. F3 退出持久化 ----
for (uint8_t prev: {0, 3, 8, 9, 10, 12}) {
MockPrefs p; p.begin("gauge"); p.seed("lastPage", 11); // 在小智页时 NVS 仍为 11
ExitResult r = exitMirror(p, PAGE_XIAOZHI, prev);
char msg[64];
snprintf(msg, sizeof msg, "F3: 从小智页退出到 %u, g_page=%u", prev, prev);
CHECK(r.g_page == prev, msg);
snprintf(msg, sizeof msg, "F3: 从小智页退出到 %u, NVS lastPage=%u", prev, prev);
CHECK(p.getUChar("lastPage", 0xFF) == prev, msg);
}

// ---- 3. N1 迁移成功路径（回归：新检查不破坏原迁移语义） ----
// verOut：ver==0/1 迁移后 pageVer=2，ver==2 迁移后 pageVer=3，ver==3/4 迁移后 pageVer=5 (fix4)。
{
struct Case { uint8_t ver, in, ram, nvs, verOut;};
const Case cases[] = {
{0, 2, 6, 6, 2}, {0, 3, 7, 7, 2}, {0, 4, 8, 8, 2}, {0, 5, 11, 11, 2},
{0, 9, 11, 11, 2}, {0, 0, 0, 0, 2}, {0, 1, 1, 1, 2}, {0, 6, 6, 6, 2},
{0, 8, 8, 8, 2}, {0, 10, 10, 10, 2}, {1, 9, 11, 11, 2}, {1, 3, 3, 3, 2},
{1, 0, 0, 0, 2}, {1, 8, 8, 8, 2}, {2, 7, 7, 7, 3},
{2, 9, 10, 10, 3}, {2, 10, 11, 11, 3}, {2, 11, 9, 9, 3},
{2, 0, 0, 0, 3}, {2, 8, 8, 8, 3},
// fix4 Round 页删除 (ver==3 -> 5): 12 页 -> 13 页, 0 不变; 1-11 -> +1;
// 防御 12->11/13->12 (旧 3->4 已写过 14 页值)。
{3, 0, 0, 0, 5}, {3, 1, 2, 2, 5}, {3, 2, 3, 3, 5}, {3, 3, 4, 4, 5},
{3, 4, 5, 5, 5}, {3, 5, 6, 6, 5}, {3, 6, 7, 7, 5}, {3, 7, 8, 8, 5},
{3, 8, 9, 9, 5}, {3, 9, 10, 10, 5}, {3, 10, 11, 11, 5}, {3, 11, 12, 12, 5},
{3, 12, 11, 11, 5}, {3, 13, 12, 12, 5},
// fix4 (ver==4 -> 5): 14 页 -> 13 页, 0-4 不变 (Round 4 折到弧形新页 4); 5-13 -> -1。
{4, 0, 0, 0, 5}, {4, 1, 1, 1, 5}, {4, 3, 3, 3, 5}, {4, 4, 4, 4, 5},
{4, 5, 4, 4, 5}, {4, 6, 5, 5, 5}, {4, 10, 9, 9, 5}, {4, 11, 10, 10, 5},
{4, 12, 11, 11, 5}, {4, 13, 12, 12, 5},
};
for (const auto& c: cases) {
MockPrefs p; p.begin("gauge");
p.seed("lastPage", c.in); p.seed("pageVer", c.ver);
BeginResult r = storeBeginMirror(p);
char msg[96];
snprintf(msg, sizeof msg, "N1: ver=%u page=%u -> RAM=%u NVS=%u ver=%u",
c.ver, c.in, c.ram, c.nvs, c.verOut);
CHECK(r.nvsOk && r.ramPage == c.ram &&
p.getUChar("lastPage", 0xFF) == c.nvs &&
p.getUChar("pageVer", 0xFF) == c.verOut,
msg);
}
}

// ---- 4. N1 迁移写失败：pageVer 不被置 2/3 ----
{
// 4a. ver=0, page=2, 全部 put 失败：RAM 仍为迁移后值 6（本趟显示用），
// NVS 保持旧值 2，pageVer 保持 0。
MockPrefs p; p.begin("gauge"); p.failAllPut = true;
p.seed("lastPage", 2); p.seed("pageVer", 0);
BeginResult r = storeBeginMirror(p);
CHECK(r.nvsOk, "N1-4a: put 全失败时 nvsOk 仍 true(begin 成功)");
CHECK(r.ramPage == 6, "N1-4a: put 全失败时 RAM 仍为迁移后值 6");
CHECK(p.getUChar("lastPage", 0xFF) == 2, "N1-4a: put 全失败时 NVS lastPage 保持 2");
CHECK(p.getUChar("pageVer", 0xFF) == 0, "N1-4a: put 全失败时 pageVer 保持 0(不置 2)");
CHECK(!r.migrated, "N1-4a: put 全失败时 migrated=false");
}
{
// 4b. ver=0, page=9, 仅第 1 次 put（lastPage）失败：NVS 保持 9，ver 保持 0。
MockPrefs p; p.begin("gauge"); p.failPutCallNo = 0;
p.seed("lastPage", 9); p.seed("pageVer", 0);
BeginResult r = storeBeginMirror(p);
CHECK(r.ramPage == 11, "N1-4b: lastPage 写失败时 RAM 仍为迁移后值 11");
CHECK(p.getUChar("lastPage", 0xFF) == 9, "N1-4b: lastPage 写失败时 NVS 保持 9");
CHECK(p.getUChar("pageVer", 0xFF) == 0, "N1-4b: lastPage 写失败时 pageVer 保持 0");
CHECK(!r.migrated, "N1-4b: lastPage 写失败时 migrated=false");
}
{
// 4c. ver=0, page=3, lastPage 写成功、第 2 次 put（pageVer）失败：
// NVS lastPage 已是 7，pageVer 保持 0（下次重跑迁移，lastPage 7 不变）。
MockPrefs p; p.begin("gauge"); p.failPutCallNo = 1;
p.seed("lastPage", 3); p.seed("pageVer", 0);
BeginResult r = storeBeginMirror(p);
CHECK(p.getUChar("lastPage", 0xFF) == 7, "N1-4c: pageVer 写失败时 NVS lastPage 已是 7");
CHECK(p.getUChar("pageVer", 0xFF) == 0, "N1-4c: pageVer 写失败时 pageVer 保持 0");
CHECK(!r.migrated, "N1-4c: pageVer 写失败时 migrated=false");
}
{
// 4d. ver=1, page=9, lastPage 写失败：NVS 保持 9，ver 保持 1。
MockPrefs p; p.begin("gauge"); p.failPutCallNo = 0;
p.seed("lastPage", 9); p.seed("pageVer", 1);
BeginResult r = storeBeginMirror(p);
CHECK(r.ramPage == 11, "N1-4d: ver=1 lastPage 写失败时 RAM 仍为 11");
CHECK(p.getUChar("lastPage", 0xFF) == 9, "N1-4d: ver=1 lastPage 写失败时 NVS 保持 9");
CHECK(p.getUChar("pageVer", 0xFF) == 1, "N1-4d: ver=1 lastPage 写失败时 pageVer 保持 1");
CHECK(!r.migrated, "N1-4d: ver=1 lastPage 写失败时 migrated=false");
}
{
// 4e. ver=1, page=4（无 lastPage 写，第 1 次 put 即 pageVer）失败：ver 保持 1。
MockPrefs p; p.begin("gauge"); p.failPutCallNo = 0;
p.seed("lastPage", 4); p.seed("pageVer", 1);
BeginResult r = storeBeginMirror(p);
CHECK(p.getUChar("lastPage", 0xFF) == 4, "N1-4e: ver=1 pageVer 写失败时 NVS lastPage 保持 4");
CHECK(p.getUChar("pageVer", 0xFF) == 1, "N1-4e: ver=1 pageVer 写失败时 pageVer 保持 1");
CHECK(!r.migrated, "N1-4e: ver=1 pageVer 写失败时 migrated=false");
}
{
// 4f. 读回不一致：put 报成功（返回 1）但值不落盘，get 读回旧值：
// lastPage 键 stale -> pageVer 不置 2。
MockPrefs p; p.begin("gauge"); p.staleKey = "lastPage";
p.seed("lastPage", 2); p.seed("pageVer", 0);
BeginResult r = storeBeginMirror(p);
CHECK(p.getUChar("lastPage", 0xFF) == 2, "N1-4f: lastPage 读回不一致时 NVS 保持旧值 2");
CHECK(p.getUChar("pageVer", 0xFF) == 0, "N1-4f: lastPage 读回不一致时 pageVer 保持 0");
CHECK(!r.migrated, "N1-4f: lastPage 读回不一致时 migrated=false");
}
{
// 4g. 读回不一致：pageVer 键 stale -> pageVer 不置 2（lastPage 已落盘）。
MockPrefs p; p.begin("gauge"); p.staleKey = "pageVer";
p.seed("lastPage", 0); p.seed("pageVer", 0);
BeginResult r = storeBeginMirror(p);
CHECK(p.getUChar("lastPage", 0xFF) == 0, "N1-4g: pageVer 读回不一致时 NVS lastPage 已是 0");
CHECK(p.getUChar("pageVer", 0xFF) == 0, "N1-4g: pageVer 读回不一致时 pageVer 保持 0");
CHECK(!r.migrated, "N1-4g: pageVer 读回不一致时 migrated=false");
}
{
// 4h. ver=2, page=10（旧诊断）, 仅第 1 次 put（mig2src 源标记）失败：RAM 仍为迁移后值 11，
// NVS 保持 10，ver 保持 2（下次开机重跑 10->11；fix2 首次先写源标记，失败即整轮跳过）。
MockPrefs p; p.begin("gauge"); p.failPutCallNo = 0;
p.seed("lastPage", 10); p.seed("pageVer", 2);
BeginResult r = storeBeginMirror(p);
CHECK(r.ramPage == 11, "N1-4h: ver=2 lastPage 写失败时 RAM 仍为迁移后值 11");
CHECK(p.getUChar("lastPage", 0xFF) == 10, "N1-4h: ver=2 lastPage 写失败时 NVS 保持 10");
CHECK(p.getUChar("pageVer", 0xFF) == 2, "N1-4h: ver=2 lastPage 写失败时 pageVer 保持 2(不置 3)");
CHECK(!r.migrated, "N1-4h: ver=2 lastPage 写失败时 migrated=false");
}
{
// 4i. ver=2, page=7（无 lastPage 写，第 1 次 put 即 pageVer）失败：ver 保持 2。
MockPrefs p; p.begin("gauge"); p.failPutCallNo = 0;
p.seed("lastPage", 7); p.seed("pageVer", 2);
BeginResult r = storeBeginMirror(p);
CHECK(r.ramPage == 7, "N1-4i: ver=2 pageVer 写失败时 RAM 仍为 7");
CHECK(p.getUChar("lastPage", 0xFF) == 7, "N1-4i: ver=2 pageVer 写失败时 NVS lastPage 保持 7");
CHECK(p.getUChar("pageVer", 0xFF) == 2, "N1-4i: ver=2 pageVer 写失败时 pageVer 保持 2(不置 3)");
CHECK(!r.migrated, "N1-4i: ver=2 pageVer 写失败时 migrated=false");
}

// ---- 5. N2 begin() 失败：不迁移、不读持久化值 ----
{
MockPrefs p; p.beginOk = false;
p.seed("lastPage", 2); p.seed("pageVer", 0); // 存量旧值（模拟真实 NVS 内容）
int getsBefore = p.getCount;
BeginResult r = storeBeginMirror(p);
CHECK(!r.nvsOk, "N2: begin 失败时 nvsOk=false");
CHECK(p.getCount == getsBefore, "N2: begin 失败时无任何 getUChar 读取（不读默认值）");
CHECK(p.stored("lastPage", 0xFF) == 2, "N2: begin 失败时 NVS lastPage 未动（无迁移写）");
CHECK(p.stored("pageVer", 0xFF) == 0, "N2: begin 失败时 NVS pageVer 未动");
CHECK(!r.migrated, "N2: begin 失败时 migrated=false");
}
{
MockPrefs p; p.beginOk = true;
p.seed("lastPage", 0); p.seed("pageVer", 2);
BeginResult r = storeBeginMirror(p);
CHECK(r.nvsOk, "N2: begin 成功时 nvsOk=true（对照）");
}

// ---- 6. 源码防漂移断言（真实生产文件） ----
CHECK(containsFlat(mainCpp, "g_page = g_persist.lastPage < PAGE_COUNT? g_persist.lastPage: (uint8_t)PAGE_KING;"),
"src F1: main.cpp 启动恢复用 PAGE_KING 兜底");
CHECK(contains(mainCpp, "if (g_page == PAGE_XIAOZHI) {"),
"src F1: main.cpp 有 PAGE_XIAOZHI 回落分支");
CHECK(contains(mainCpp, "storeSavePage(PAGE_KING);"),
"src F1: main.cpp 回落时把 NVS 同步修正为 King");
CHECK(!contains(mainCpp, "StartListening("),
"src F2: main.cpp 启动恢复处无 StartListening（F2 由 F1 解决，不加语音初始化）");
CHECK(contains(mainCpp, "if (!storeNvsOk())"),
"src N2: main.cpp 调用方检查 storeNvsOk()");
CHECK(contains(uiCpp, "#include \"store.h\""),
"src F3: ui.cpp 包含 store.h");
CHECK(contains(uiCpp, "storeSavePage(s_prevGaugePage);"),
"src F3: uiExitXiaozhiPage 内持久化回落页");
CHECK(contains(storeCpp, "if (!s_pref.begin(\"gauge\", false))"),
"src N2: store.cpp 检查 begin() 返回值");
CHECK(contains(storeCpp, "s_pref.putUChar(\"lastPage\", g_persist.lastPage) == 1"),
"src N1: store.cpp 查 lastPage putUChar 返回值（==1）");
CHECK(contains(storeCpp, "s_pref.getUChar(\"lastPage\", 0xFF) == g_persist.lastPage"),
"src N1: store.cpp 对 lastPage 做读回核对");
CHECK(containsFlat(storeCpp, "s_pref.putUChar(\"pageVer\", 2)!= 1"),
"src N1: store.cpp 查 pageVer putUChar 返回值（!=1）");
CHECK(containsFlat(storeCpp, "s_pref.getUChar(\"pageVer\", 0xFF)!= 2"),
"src N1: store.cpp 对 pageVer 做读回核对");
CHECK(contains(storeCpp, "if (g_persist.lastPage == 9) g_persist.lastPage = 11;"),
"src N1: store.cpp 诊断页迁移目标为 11（V-B 9 -> 11）");
CHECK(contains(storeCpp, "else if (pageVer == 2)"),
"src N1: store.cpp 有 ver==2 -> 3 简表前移迁移分支");
CHECK(contains(storeCpp, "if (tgt == 9) tgt = 10;"),
"src N1: store.cpp ver==2 迁移：旧小智 9 -> 10（fix2 双标记重设计）");
CHECK(contains(storeCpp, "else if (tgt == 10) tgt = 11;"),
"src N1: store.cpp ver==2 迁移：旧诊断 10 -> 11（fix2 双标记重设计）");
CHECK(contains(storeCpp, "else if (tgt == 11) tgt = 9;"),
"src N1: store.cpp ver==2 迁移：旧简表 11 -> 9（fix2 双标记重设计）");
CHECK(containsFlat(storeCpp, "s_pref.putUChar(\"pageVer\", 3)== 1"),
"src N1: store.cpp ver==2 迁移查 pageVer=3 putUChar 返回值（fix2 用 ==1）");
CHECK(containsFlat(storeCpp, "s_pref.getUChar(\"pageVer\", 0xFF)== 3"),
"src N1: store.cpp ver==2 迁移对 pageVer=3 做读回核对（fix2 用 ==3）");
CHECK(contains(storeCpp, "\"mig2src\""),
"src fix2: store.cpp ver==2 迁移用 mig2src 源标记");
CHECK(contains(storeCpp, "\"mig2done\""),
"src fix2: store.cpp ver==2 迁移用 mig2done 完成标记");
CHECK(contains(storeCpp, "\"mig2cancel\""),
"src fix3: store.cpp ver==2 迁移用 mig2cancel 用户接管取消标记");
CHECK(contains(storeCpp, "storeMig2CloseOnUserSave"),
"src fix4: storeSavePage 调用接管关闭 storeMig2CloseOnUserSave");
CHECK(contains(storeCpp, "getUCharStatus(\"mig2src\""),
"src fix3: store.cpp 迁移用带状态读 mig2src（不用 getUChar 默认值）");
CHECK(contains(storeCpp, "getUCharStatus(\"mig2done\""),
"src fix3: store.cpp 迁移/接管用带状态读 mig2done（不用 getUChar 默认值）");
CHECK(contains(storeCpp, "getUCharStatus(\"mig2cancel\""),
"src fix3: store.cpp 迁移/接管用带状态读 mig2cancel（不用 getUChar 默认值）");
CHECK(contains(storeCpp, "getUCharStatus(\"pageVer\""),
"src fix3: 接管检查用带状态读 pageVer（不用 getUChar 默认值）");
CHECK(contains(storeCpp, "} else if (cancelled) {"),
"src fix3: store.cpp 迁移分支有取消路径（只升 pageVer，不动 lastPage）");
CHECK(contains(prefH, "KeyStatus getUCharStatus(const char* key, uint8_t& out);"),
"src fix3: Preferences.h 声明带状态 u8 读取 getUCharStatus");
CHECK(contains(prefCc, "Preferences::KeyStatus Preferences::getUCharStatus"),
"src fix3: preferences_compat.cc 实现 getUCharStatus（三态读值）");
CHECK(contains(storeCpp, "keyStatus(\"mig2src\")"),
"src fix2: store.cpp 迁移前三态查询 mig2src");
CHECK(contains(storeCpp, "QUERY_ERROR"),
"src fix2: store.cpp 迁移/清理处理 keyStatus 查询失败");
// 2026-12-11 新增两页 (mig3, pageVer==3 -> 4): 同款五标记 + 接管关闭,
// 结构与 mig2 一一对应 (只改级与键名); 仲裁 A 扩展到 pv==3。
CHECK(contains(storeCpp, "else if (pageVer == 3)"),
"src mig3: store.cpp 有 ver==3 -> 4 新增两页迁移分支");
CHECK(contains(storeCpp, "\"mig3src\""),
"src mig3: store.cpp ver==3 迁移用 mig3src 源标记");
CHECK(contains(storeCpp, "\"mig3done\""),
"src mig3: store.cpp ver==3 迁移用 mig3done 完成标记");
CHECK(contains(storeCpp, "\"mig3cancel\""),
"src mig3: store.cpp ver==3 迁移用 mig3cancel 用户接管取消标记");
CHECK(contains(storeCpp, "\"mig3take\""),
"src mig3: store.cpp ver==3 迁移用 mig3take 接管标记");
CHECK(contains(storeCpp, "\"mig3prev\""),
"src mig3: store.cpp ver==3 迁移用 mig3prev 第二证据槽");
CHECK(contains(storeCpp, "storeMig3CloseOnUserSave"),
"src mig3: storeSavePage 调用接管关闭 storeMig3CloseOnUserSave");
CHECK(contains(storeCpp, "migPending = (pv == 2 || pv == 3 || pv == 4 || pv == 5 || pv == 6 || pv == 7)"),
"src mig7: storeSavePage 把 pv==2..7 当待处理 (仲裁 A 扩展, fix10)");
CHECK(contains(storeCpp, "else if (tgt == 8) tgt = 9;"),
"src mig3: store.cpp ver==3 Radar 8->9 (fix9 12->13 页直达)");
CHECK(contains(storeCpp, "else if (tgt == 10) tgt = 9;"),
"src mig4: store.cpp ver==4 Radar 10->9 (fix9 14->13 页直达)");
CHECK(contains(storeCpp, "\"mig4src\"") && contains(storeCpp, "\"mig4take\""),
"src mig4: store.cpp ver==4 迁移用 mig4src/mig4take 标记");
CHECK(contains(storeCpp, "storeMig4CloseOnUserSave"),
"src mig4: storeSavePage 调用接管关闭 storeMig4CloseOnUserSave");
CHECK(contains(storeCpp, "else if (pageVer == 5)") &&
contains(storeCpp, "\"mig5src\"") && contains(storeCpp, "\"mig5take\"") &&
contains(storeCpp, "storeMig5CloseOnUserSave"),
"src mig5: fix10 ver==5 -> 8 五标记分支 (fix4 13->12 页直达)");
CHECK(contains(storeCpp, "else if (pageVer == 6)") &&
contains(storeCpp, "\"mig6src\"") && contains(storeCpp, "\"mig6take\"") &&
contains(storeCpp, "storeMig6CloseOnUserSave"),
"src mig6: fix10 ver==6 -> 8 五标记分支 (11->12 页, 转速页)");
CHECK(contains(storeCpp, "else if (pageVer == 7)") &&
contains(storeCpp, "\"mig7src\"") && contains(storeCpp, "\"mig7take\"") &&
contains(storeCpp, "storeMig7CloseOnUserSave") &&
contains(storeCpp, "if (tgt <= 1) tgt = 0;"),
"src mig7: fix10 ver==7 -> 8 五标记分支 (13->12 页, 删 HUD 折 King)");
CHECK(contains(storeH, "bool storeNvsOk();"),
"src N2: store.h 声明 storeNvsOk()");
CHECK(!containsFlat(inputCpp, "if (uiIsXiaozhiPage()) { uiExitXiaozhiPage(); return;}"),
"src F3: input.cpp 短按不再经 uiExitXiaozhiPage 退出 (小智页进循环)");
CHECK(!containsFlat(uiCpp, "if (g_page == PAGE_XIAOZHI) { uiExitXiaozhiPage(); return;}"),
"src F3: uiNextPage 不再有小智页防御分支 (小智页进循环)");
CHECK(contains(bridgeCc, "uiExitXiaozhiPage();"),
"src F3: gauge_bridge.cc 20s 空闲回落经 uiExitXiaozhiPage 退出");
CHECK(contains(prefCc, "size_t Preferences::putUChar"),
"src N1: 垫片 putUChar 返回 size_t（写入长度语义）");
CHECK(contains(prefCc, "return 1;\n}"),
"src N1: 垫片 putUChar 成功返回 1");

// ---- 7. fix2 幂等迁移故障注入（GPT 28 段，2026-12-10） ----
// 覆盖 GPT 第 28 段 §二要求的 4 个用例（pageVer 写失败后再次启动不得
// 再次迁移）+ 读回失败/标记查询失败/多启动序列/用户换页/损坏标记。
// 多启动用例：同一 MockPrefs 对象上多次调 storeBeginMirror 即多次启动；
// putCount 跨启动累计，failPutCallNo 是绝对序号，故多启动用例改用
// failPutKey（按键失败）或在每次启动前把 putCount 清零（仅测试计数器）。
{
MockPrefs p; p.begin("gauge");
p.seed("lastPage", 9); p.seed("pageVer", 2);
p.failPutKey = "pageVer"; // GPT 用例 1：pageVer=2, lastPage=9，写 pageVer 失败
BeginResult r1 = storeBeginMirror(p);
CHECK(r1.ramPage == 10, "fix2-7a: boot1 RAM=10（迁移后值）");
CHECK(p.getUChar("lastPage", 0xFF) == 10, "fix2-7a: boot1 NVS lastPage=10");
CHECK(p.getUChar("pageVer", 0xFF) == 2, "fix2-7a: boot1 pageVer 保持 2");
CHECK(p.stored("mig2src", 0xFF) == 9, "fix2-7a: boot1 mig2src=9 已存");
CHECK(p.stored("mig2done", 0xFF) == 1, "fix2-7a: boot1 mig2done=1 已存");
p.failPutKey = "";
BeginResult r2 = storeBeginMirror(p);
CHECK(r2.ramPage == 10, "fix2-7a: boot2 RAM 仍为 10（不得再次变成 11）");
CHECK(p.getUChar("lastPage", 0xFF) == 10, "fix2-7a: boot2 NVS lastPage 仍为 10");
CHECK(p.getUChar("pageVer", 0xFF) == 3, "fix2-7a: boot2 pageVer=3 迁移关闭");
CHECK(p.stored("mig2src", 0xFF) == 0xFF, "fix2-7a: boot2 mig2src 已清理");
CHECK(p.stored("mig2done", 0xFF) == 0xFF, "fix2-7a: boot2 mig2done 已清理");
}
{
MockPrefs p; p.begin("gauge");
p.seed("lastPage", 10); p.seed("pageVer", 2);
p.failPutKey = "pageVer"; // GPT 用例 2：pageVer=2, lastPage=10，写 pageVer 失败
storeBeginMirror(p);
CHECK(p.getUChar("lastPage", 0xFF) == 11, "fix2-7b: boot1 NVS lastPage=11");
CHECK(p.getUChar("pageVer", 0xFF) == 2, "fix2-7b: boot1 pageVer 保持 2");
p.failPutKey = "";
BeginResult r2 = storeBeginMirror(p);
CHECK(r2.ramPage == 11, "fix2-7b: boot2 RAM 仍为 11（不得再次变成 9）");
CHECK(p.getUChar("lastPage", 0xFF) == 11, "fix2-7b: boot2 NVS lastPage 仍为 11");
CHECK(p.getUChar("pageVer", 0xFF) == 3, "fix2-7b: boot2 pageVer=3 迁移关闭");
}
{
MockPrefs p; p.begin("gauge");
p.seed("lastPage", 11); p.seed("pageVer", 2);
p.failPutKey = "pageVer"; // GPT 用例 3：pageVer=2, lastPage=11，写 pageVer 失败
storeBeginMirror(p);
CHECK(p.getUChar("lastPage", 0xFF) == 9, "fix2-7c: boot1 NVS lastPage=9");
CHECK(p.getUChar("pageVer", 0xFF) == 2, "fix2-7c: boot1 pageVer 保持 2");
p.failPutKey = "";
BeginResult r2 = storeBeginMirror(p);
CHECK(r2.ramPage == 9, "fix2-7c: boot2 RAM 仍为 9（不得再次变成 10）");
CHECK(p.getUChar("lastPage", 0xFF) == 9, "fix2-7c: boot2 NVS lastPage 仍为 9");
CHECK(p.getUChar("pageVer", 0xFF) == 3, "fix2-7c: boot2 pageVer=3 迁移关闭");
}
{
MockPrefs p; p.begin("gauge");
p.seed("lastPage", 0); p.seed("pageVer", 2);
p.failPutKey = "pageVer"; // GPT 用例 4：pageVer=2, lastPage=0，写 pageVer 失败
storeBeginMirror(p);
CHECK(p.getUChar("lastPage", 0xFF) == 0, "fix2-7d: boot1 NVS lastPage 始终为 0");
CHECK(p.getUChar("pageVer", 0xFF) == 2, "fix2-7d: boot1 pageVer 保持 2");
p.failPutKey = "";
BeginResult r2 = storeBeginMirror(p);
CHECK(r2.ramPage == 0, "fix2-7d: boot2 RAM 仍为 0");
CHECK(p.getUChar("lastPage", 0xFF) == 0, "fix2-7d: boot2 NVS lastPage 仍为 0");
CHECK(p.getUChar("pageVer", 0xFF) == 3, "fix2-7d: boot2 pageVer=3 迁移关闭");
}
{
MockPrefs p; p.begin("gauge");
p.seed("lastPage", 9); p.seed("pageVer", 2);
p.failPutNos = {1}; // 仅第 2 次 put（lastPage）失败：mig2src 已存，lastPage 未写
BeginResult r1 = storeBeginMirror(p);
CHECK(r1.ramPage == 10, "fix2-7e: lastPage 写失败时 RAM 仍为迁移后值 10");
CHECK(p.getUChar("lastPage", 0xFF) == 9, "fix2-7e: lastPage 写失败时 NVS 保持 9");
CHECK(p.getUChar("pageVer", 0xFF) == 2, "fix2-7e: lastPage 写失败时 pageVer 保持 2");
CHECK(p.stored("mig2src", 0xFF) == 9, "fix2-7e: lastPage 写失败时 mig2src=9 已存");
CHECK(p.stored("mig2done", 0xFF) == 0xFF, "fix2-7e: lastPage 写失败时 mig2done 未写");
CHECK(!r1.migrated, "fix2-7e: lastPage 写失败时 migrated=false");
p.failPutNos.clear(); p.putCount = 0;
BeginResult r2 = storeBeginMirror(p); // fix4 重试：mig2src 已存，绝不重写 lastPage，只升版关迁移
CHECK(r2.ramPage == 9, "fix4-7e: boot2 RAM=9（重试不再重写 lastPage，恢复页为旧值一次）");
CHECK(p.getUChar("lastPage", 0xFF) == 9, "fix4-7e: boot2 NVS lastPage 仍为 9（不重写）");
CHECK(p.getUChar("pageVer", 0xFF) == 3, "fix4-7e: boot2 pageVer=3 迁移关闭");
CHECK(r2.migrated, "fix4-7e: boot2 migrated=true");
// 注：fix4 有意改动——“迁移最终完成”让位于“绝不覆盖用户选择”：
// “迁移中断前未写”与“用户事后切到源页”在 NVS 里无法区分，重试重写
// 可能覆盖选择。残留只是本次恢复页为旧映射值一次（用户按一次键即回）。
}
{
MockPrefs p; p.begin("gauge");
p.seed("lastPage", 9); p.seed("pageVer", 2);
p.failPutNos = {2}; // 仅第 3 次 put（mig2done）失败：仍继续升 pageVer
BeginResult r1 = storeBeginMirror(p);
CHECK(p.getUChar("lastPage", 0xFF) == 10, "fix2-7f: mig2done 写失败时 NVS lastPage=10");
CHECK(p.getUChar("pageVer", 0xFF) == 3, "fix2-7f: mig2done 写失败仍升 pageVer=3（不阻塞关闭）");
CHECK(r1.migrated, "fix2-7f: mig2done 写失败时 migrated=true");
}
{
MockPrefs p; p.begin("gauge");
p.seed("lastPage", 9); p.seed("pageVer", 2);
p.failPutNos = {2, 3}; // mig2done 与 pageVer 两次写都失败
BeginResult r1 = storeBeginMirror(p);
CHECK(p.getUChar("lastPage", 0xFF) == 10, "fix2-7g: boot1 NVS lastPage=10");
CHECK(p.getUChar("pageVer", 0xFF) == 2, "fix2-7g: boot1 pageVer 保持 2");
CHECK(p.stored("mig2src", 0xFF) == 9, "fix2-7g: boot1 mig2src=9 已存");
CHECK(p.stored("mig2done", 0xFF) == 0xFF, "fix2-7g: boot1 mig2done 未写");
CHECK(!r1.migrated, "fix2-7g: boot1 migrated=false");
p.failPutNos.clear(); p.putCount = 0;
BeginResult r2 = storeBeginMirror(p); // 重试：cur==tgt，重写同一值，不循环
CHECK(r2.ramPage == 10, "fix2-7g: boot2 RAM=10");
CHECK(p.getUChar("lastPage", 0xFF) == 10, "fix2-7g: boot2 NVS lastPage 仍为 10");
CHECK(p.getUChar("pageVer", 0xFF) == 3, "fix2-7g: boot2 pageVer=3 迁移关闭");
}
{
MockPrefs p; p.begin("gauge");
p.seed("lastPage", 9); p.seed("pageVer", 2);
p.failPutKey = "pageVer"; // pageVer 持续写失败，三次启动：旧代码会 9→10→11→9 循环
storeBeginMirror(p);
CHECK(p.getUChar("lastPage", 0xFF) == 10, "fix2-7h: boot1 NVS lastPage=10");
storeBeginMirror(p);
CHECK(p.getUChar("lastPage", 0xFF) == 10, "fix2-7h: boot2 NVS lastPage 仍为 10（不变成 11）");
storeBeginMirror(p);
CHECK(p.getUChar("lastPage", 0xFF) == 10, "fix2-7h: boot3 NVS lastPage 仍为 10（不变成 9）");
CHECK(p.getUChar("pageVer", 0xFF) == 2, "fix2-7h: 三次启动后 pageVer 仍为 2（只等写成功）");
CHECK(p.stored("mig2src", 0xFF) == 9, "fix2-7h: mig2src=9 全程不变");
}
{
MockPrefs p; p.begin("gauge");
p.seed("lastPage", 9); p.seed("pageVer", 2);
p.failPutKey = "pageVer";
storeBeginMirror(p); // boot1：lastPage=10，pageVer=2，mig2done=1
storeSavePageMirror(p, 7); // 用户在 boot1 内换到第 7 页（显式存页，接管钩子）
CHECK(p.stored("mig2cancel", 0xFF) == 0xFF, "fix3-7i: mig2done 已置时换页不写取消标记（迁移只差升版）");
p.failPutKey = "";
BeginResult r2 = storeBeginMirror(p); // boot2：done 已置，不碰 lastPage
CHECK(p.getUChar("lastPage", 0xFF) == 7, "fix3-7i: 用户换页选择保留（不被迁回 10）");
CHECK(p.getUChar("pageVer", 0xFF) == 3, "fix3-7i: boot2 pageVer=3 迁移关闭");
CHECK(r2.migrated, "fix3-7i: boot2 migrated=true");
}
{
MockPrefs p; p.begin("gauge");
p.seed("lastPage", 9); p.seed("pageVer", 2);
p.failPutNos = {2, 3}; // mig2done 与 pageVer 两次写都失败
storeBeginMirror(p); // boot1：lastPage=10，mig2src=9，mig2done 未写，pageVer=2
storeSavePageMirror(p, 7); // 用户在 boot1 内换到第 7 页（显式存页：页先行落盘 + 接管关闭）
CHECK(p.getUChar("pageVer", 0xFF) == 3, "fix4-7j: 双失败后用户换页当刻关闭迁移（pageVer=3）");
CHECK(p.stored("mig2src", 0xFF) == 0xFF, "fix4-7j: 换页当刻 mig2src 已清理");
CHECK(p.stored("mig2cancel", 0xFF) == 0xFF, "fix4-7j: 换页当刻 mig2cancel 已清理（关闭成功后清标记）");
p.failPutNos.clear(); p.putCount = 0;
BeginResult r2 = storeBeginMirror(p); // boot2：pageVer 已是 3，走 mig3 迁移 (7->8, ver->5)
CHECK(p.getUChar("lastPage", 0xFF) == 8, "fix3-7j: 双失败后用户换页保留（接管取消，非 mayWrite 守卫；mig3 7->8）");
CHECK(p.getUChar("pageVer", 0xFF) == 5, "fix3-7j: boot2 pageVer=5 (mig3 迁移关闭)");
CHECK(p.stored("mig2src", 0xFF) == 0xFF, "fix3-7j: boot2 mig2src 已清理");
CHECK(p.stored("mig2done", 0xFF) == 0xFF, "fix3-7j: boot2 mig2done 已清理");
CHECK(p.stored("mig2cancel", 0xFF) == 0xFF, "fix3-7j: boot2 mig2cancel 已清理");
CHECK(r2.migrated, "fix3-7j: boot2 migrated=true");
}
{
MockPrefs p; p.begin("gauge");
p.seed("lastPage", 9); p.seed("pageVer", 2);
p.failPutNos = {2, 3}; // mig2done 与 pageVer 两次写都失败
storeBeginMirror(p); // boot1：lastPage=10，mig2src=9，mig2done 未写，pageVer=2
storeSavePageMirror(p, 9); // 用户在 boot1 内换到第 9 页（恰等于源值——fix2 的残余风险点）
CHECK(p.getUChar("pageVer", 0xFF) == 3, "fix4-7j2: 双失败后用户换到源页当刻关闭迁移（pageVer=3）");
CHECK(p.stored("mig2cancel", 0xFF) == 0xFF, "fix4-7j2: 换页当刻 mig2cancel 已清理");
p.failPutNos.clear(); p.putCount = 0;
BeginResult r2 = storeBeginMirror(p); // boot2：pageVer 已是 3，走 mig3 迁移 (9->10, ver->5)
CHECK(p.getUChar("lastPage", 0xFF) == 10, "fix3-7j2: 双失败+换到源页时用户选择保留（mig3 9->10，仍为简表页）");
CHECK(p.getUChar("pageVer", 0xFF) == 5, "fix3-7j2: boot2 pageVer=5 (mig3 迁移关闭)");
CHECK(p.stored("mig2cancel", 0xFF) == 0xFF, "fix3-7j2: boot2 mig2cancel 已清理");
CHECK(r2.migrated, "fix3-7j2: boot2 migrated=true");
}
// ---- 7p-7u. fix3 用户接管与标记读值（GPT 29 段 O10 + 标记读值失败，2026-12-10） ----
// 接管原则：迁移未完成期间任何一次显式存页都使迁移事务失效；下次启动
// 只升 pageVer，不再改写 lastPage。源页/目标页/其他页的选择一律保留。
{
MockPrefs p; p.begin("gauge");
p.seed("lastPage", 9); p.seed("pageVer", 2);
p.failPutNos = {2, 3}; // mig2done 与 pageVer 两次写都失败
storeBeginMirror(p); // boot1：lastPage=10，mig2src=9，mig2done 未写，pageVer=2
storeSavePageMirror(p, 10); // 用户换到目标页 10（迁移本想写的值）
p.failPutNos.clear(); p.putCount = 0;
BeginResult r2 = storeBeginMirror(p); // boot2：pageVer 已是 3，走 mig3 迁移 (10->11, ver->5)
CHECK(p.getUChar("lastPage", 0xFF) == 11, "fix3-7p: 双失败后用户换到目标页保留（mig3 10->11，仍为小智页）");
CHECK(p.getUChar("pageVer", 0xFF) == 5, "fix3-7p: boot2 pageVer=5 (mig3 迁移关闭)");
CHECK(p.stored("mig2cancel", 0xFF) == 0xFF, "fix3-7p: boot2 mig2cancel 已清理");
CHECK(r2.migrated, "fix3-7p: boot2 migrated=true");
}
{
MockPrefs p; p.begin("gauge");
p.seed("lastPage", 11); p.seed("pageVer", 2);
p.failPutNos = {2, 3}; // mig2done 与 pageVer 两次写都失败
storeBeginMirror(p); // boot1：lastPage=9，mig2src=11，mig2done 未写，pageVer=2
storeSavePageMirror(p, 0); // 用户换到 King（源/目标之外的页）
p.failPutNos.clear(); p.putCount = 0;
BeginResult r2 = storeBeginMirror(p); // boot2：pageVer 已是 3，走 mig3 迁移 (0 不变, ver->5)
CHECK(p.getUChar("lastPage", 0xFF) == 0, "fix3-7q: 双失败后用户换到 King 保留（mig3 0 不变）");
CHECK(p.getUChar("pageVer", 0xFF) == 5, "fix3-7q: boot2 pageVer=5 (mig3 迁移关闭)");
CHECK(p.stored("mig2cancel", 0xFF) == 0xFF, "fix3-7q: boot2 mig2cancel 已清理");
CHECK(r2.migrated, "fix3-7q: boot2 migrated=true");
}
{
MockPrefs p; p.begin("gauge");
p.seed("lastPage", 9); p.seed("pageVer", 2);
p.failPutNos = {2, 3}; // mig2done 与 pageVer 两次写都失败
storeBeginMirror(p); // boot1：lastPage=10，mig2src=9，mig2done 未写，pageVer=2
// fix4-7r：取消与关闭两写都失败（模拟断电恰在页写之后）：本次用户选择
// 仍落盘，pageVer 保持 2，下次换页重试取消+关闭。
p.failPutKeys = {"mig2cancel", "pageVer"};
storeSavePageMirror(p, 7);
CHECK(p.getUChar("lastPage", 0xFF) == 7, "fix4-7r: 取消+关闭写失败时用户换页仍落盘（不阻塞存页）");
CHECK(p.stored("mig2cancel", 0xFF) == 0xFF, "fix4-7r: 取消写失败时 mig2cancel 未落盘");
CHECK(p.getUChar("pageVer", 0xFF) == 2, "fix4-7r: 关闭写失败时 pageVer 保持 2");
p.failPutKeys.clear(); p.failPutNos.clear(); p.putCount = 0;
storeSavePageMirror(p, 5); // 用户再换一次页：取消+关闭重试成功
CHECK(p.getUChar("pageVer", 0xFF) == 3, "fix4-7r: 下次换页时关闭重试成功（pageVer=3）");
CHECK(p.stored("mig2cancel", 0xFF) == 0xFF, "fix4-7r: 关闭成功后 mig2cancel 已清理");
BeginResult r2 = storeBeginMirror(p); // boot2：pageVer 已是 3，走 mig3 迁移 (5->6, ver->5)
CHECK(p.getUChar("lastPage", 0xFF) == 6, "fix4-7r: boot2 用户最后一次选择保留（mig3 5->6，仍为 GPS 页）");
CHECK(p.getUChar("pageVer", 0xFF) == 5, "fix4-7r: boot2 pageVer=5 (mig3 迁移关闭)");
CHECK(r2.migrated, "fix4-7r: boot2 migrated=true");
}
{
MockPrefs p; p.begin("gauge");
p.seed("lastPage", 9); p.seed("pageVer", 2);
p.failGetUCharStatusKey = "mig2src"; // mig2src 键存在（本轮无）——先种子一个再测读失败
p.seed("mig2src", 9);
BeginResult r1 = storeBeginMirror(p); // boot1：读值失败，整轮跳过，不猜、不写
CHECK(r1.ramPage == 9, "fix3-7s: mig2src 读值失败时 RAM 保持 9（不迁移）");
CHECK(p.getUChar("lastPage", 0xFF) == 9, "fix3-7s: mig2src 读值失败时 NVS lastPage 保持 9");
CHECK(p.getUChar("pageVer", 0xFF) == 2, "fix3-7s: mig2src 读值失败时 pageVer 保持 2");
CHECK(!r1.migrated, "fix3-7s: mig2src 读值失败时 migrated=false");
p.failGetUCharStatusKey = "";
BeginResult r2 = storeBeginMirror(p); // fix4 boot2：恢复后重试路径只升版，不再重写 lastPage（同 7e）
CHECK(r2.ramPage == 9, "fix4-7s: boot2 RAM=9（重试不再重写，恢复页为旧值一次）");
CHECK(p.getUChar("lastPage", 0xFF) == 9, "fix4-7s: boot2 NVS lastPage 仍为 9（不重写）");
CHECK(p.getUChar("pageVer", 0xFF) == 3, "fix4-7s: boot2 pageVer=3");
CHECK(r2.migrated, "fix4-7s: boot2 migrated=true");
}
{
MockPrefs p; p.begin("gauge");
p.seed("lastPage", 9); p.seed("pageVer", 2);
p.seed("mig2done", 1); // 上轮 lastPage 与 mig2done 都已写好，只差升版
p.failGetUCharStatusKey = "mig2done"; // mig2done 读值失败：不得把默认值 0 当成“未完成”
BeginResult r1 = storeBeginMirror(p); // boot1：整轮跳过，不动 lastPage
CHECK(r1.ramPage == 9, "fix3-7s2: mig2done 读值失败时 RAM 保持 9（不迁移）");
CHECK(p.getUChar("lastPage", 0xFF) == 9, "fix3-7s2: mig2done 读值失败时 NVS lastPage 保持 9");
CHECK(p.getUChar("pageVer", 0xFF) == 2, "fix3-7s2: mig2done 读值失败时 pageVer 保持 2");
CHECK(!r1.migrated, "fix3-7s2: mig2done 读值失败时 migrated=false");
p.failGetUCharStatusKey = "";
BeginResult r2 = storeBeginMirror(p); // boot2：done 分支，只升 pageVer
CHECK(p.getUChar("lastPage", 0xFF) == 9, "fix3-7s2: boot2 NVS lastPage 仍为 9（done 分支不动）");
CHECK(p.getUChar("pageVer", 0xFF) == 3, "fix3-7s2: boot2 pageVer=3");
CHECK(r2.migrated, "fix3-7s2: boot2 migrated=true");
}
{
MockPrefs p; p.begin("gauge");
p.seed("lastPage", 9); p.seed("pageVer", 2);
p.seed("mig2cancel", 7); // 损坏的取消标记（只应为 1）
BeginResult r1 = storeBeginMirror(p); // fix4：损坏视为已接管，只升版，不动 lastPage
CHECK(r1.ramPage == 9, "fix4-7t: 取消标记损坏时 RAM 保持 9（不迁移）");
CHECK(p.getUChar("lastPage", 0xFF) == 9, "fix4-7t: 取消标记损坏时 NVS lastPage 保持 9（不覆盖）");
CHECK(p.getUChar("pageVer", 0xFF) == 3, "fix4-7t: 取消标记损坏时 pageVer=3（只升版关迁移）");
CHECK(p.stored("mig2cancel", 0xFF) == 0xFF, "fix4-7t: 损坏的 mig2cancel 已清理（取消路径成功后清标记）");
CHECK(r1.migrated, "fix4-7t: 取消标记损坏时 migrated=true");
}
{
MockPrefs p; p.begin("gauge");
p.seed("lastPage", 9); p.seed("pageVer", 2);
p.failPutNos = {2, 3}; // mig2done 与 pageVer 两次写都失败
storeBeginMirror(p); // boot1：lastPage=10，mig2src=9，mig2done 未写，pageVer=2
p.failPutNos.clear(); p.putCount = 0;
p.failPutKey = "pageVer"; // 换页时关闭写失败（取消标记写成功，pageVer 保持 2）
storeSavePageMirror(p, 9); // 用户换到源页 9：取消标记已写，关闭失败
CHECK(p.getUChar("lastPage", 0xFF) == 9, "fix4-7u: 换页时关闭失败，用户选择仍落盘");
CHECK(p.stored("mig2cancel", 0xFF) == 1, "fix4-7u: 换页时关闭失败，mig2cancel=1 已写");
CHECK(p.getUChar("pageVer", 0xFF) == 2, "fix4-7u: 换页时关闭失败，pageVer 保持 2");
BeginResult r2 = storeBeginMirror(p); // boot2：取消路径升版失败（pageVer 仍被注入失败），用户选择不丢
CHECK(p.getUChar("lastPage", 0xFF) == 9, "fix3-7u: 取消路径升版失败时用户选择保留");
CHECK(p.getUChar("pageVer", 0xFF) == 2, "fix3-7u: 取消路径升版失败时 pageVer 保持 2");
CHECK(p.stored("mig2cancel", 0xFF) == 1, "fix3-7u: 取消路径升版失败时 mig2cancel 仍在");
CHECK(!r2.migrated, "fix3-7u: 取消路径升版失败时 migrated=false");
p.failPutKey = "";
BeginResult r3 = storeBeginMirror(p); // boot3：取消路径重试成功
CHECK(p.getUChar("lastPage", 0xFF) == 9, "fix3-7u: boot3 用户选择仍保留");
CHECK(p.getUChar("pageVer", 0xFF) == 3, "fix3-7u: boot3 pageVer=3 迁移关闭");
CHECK(p.stored("mig2cancel", 0xFF) == 0xFF, "fix3-7u: boot3 mig2cancel 已清理");
CHECK(r3.migrated, "fix3-7u: boot3 migrated=true");
}
// ---- 7v-7z7. fix4 O10 最后闭环故障注入（GPT 30 段，2026-12-10） ----
// 原则：重试路径（mig2src 已存）绝不重写 lastPage；接管关闭（取消+
// pageVer=3）是第二道保护；单点或双点故障均不得覆盖用户选择。
// 全部用例都在同一 MockPrefs 上多次调 storeBeginMirror（多次启动）与
// storeSavePageMirror（启动内换页），模拟重启前后的完整 NVS 状态。
{
MockPrefs p; p.begin("gauge");
p.seed("lastPage", 9); p.seed("pageVer", 2);
p.failPutNos = {2, 3}; // mig2done 与 pageVer 两次写都失败
storeBeginMirror(p); // boot1：lastPage=10，mig2src=9，mig2done 未写，pageVer=2
// fix4-7v (GPT 30 段)：取消标记写失败，用户切到源页，立即重启——
// 不再依赖“下次换页重试”，重试路径绝不重写 lastPage。
p.failPutKeys = {"mig2cancel", "pageVer"};
storeSavePageMirror(p, 9);
CHECK(p.getUChar("lastPage", 0xFF) == 9, "fix4-7v: 取消+关闭写失败时用户切到源页仍落盘");
CHECK(p.stored("mig2cancel", 0xFF) == 0xFF, "fix4-7v: 取消写失败时 mig2cancel 未落盘");
CHECK(p.getUChar("pageVer", 0xFF) == 2, "fix4-7v: 关闭写失败时 pageVer 保持 2");
p.failPutKeys.clear(); p.failPutNos.clear(); p.putCount = 0;
BeginResult r2 = storeBeginMirror(p); // boot2：重试路径只升版，不动 lastPage
CHECK(r2.ramPage == 9, "fix4-7v: boot2 RAM=9（源页保留，不被迁成 10）");
CHECK(p.getUChar("lastPage", 0xFF) == 9, "fix4-7v: boot2 NVS lastPage=9（用户选择保留）");
CHECK(p.getUChar("pageVer", 0xFF) == 3, "fix4-7v: boot2 pageVer=3 迁移关闭");
CHECK(p.stored("mig2src", 0xFF) == 0xFF, "fix4-7v: boot2 mig2src 已清理");
CHECK(r2.migrated, "fix4-7v: boot2 migrated=true");
}
{
MockPrefs p; p.begin("gauge");
p.seed("lastPage", 9); p.seed("pageVer", 2);
p.failPutNos = {2, 3};
storeBeginMirror(p); // boot1：lastPage=10，mig2src=9，mig2done 未写，pageVer=2
p.failPutKeys = {"mig2cancel", "pageVer"};
storeSavePageMirror(p, 10); // 用户切到目标页 10
CHECK(p.getUChar("lastPage", 0xFF) == 10, "fix4-7w: 取消+关闭写失败时用户切到目标页仍落盘");
p.failPutKeys.clear(); p.failPutNos.clear(); p.putCount = 0;
BeginResult r2 = storeBeginMirror(p); // boot2：重试路径只升版
CHECK(p.getUChar("lastPage", 0xFF) == 10, "fix4-7w: boot2 NVS lastPage=10（目标页保留）");
CHECK(p.getUChar("pageVer", 0xFF) == 3, "fix4-7w: boot2 pageVer=3 迁移关闭");
CHECK(r2.migrated, "fix4-7w: boot2 migrated=true");
}
{
MockPrefs p; p.begin("gauge");
p.seed("lastPage", 9); p.seed("pageVer", 2);
p.failPutNos = {2, 3};
storeBeginMirror(p); // boot1：lastPage=10，mig2src=9，mig2done 未写，pageVer=2
p.failPutNos.clear(); p.putCount = 0;
p.failGetUCharStatusKey = "mig2cancel"; // 取消标记查询失败（读值失败）
p.failPutKey = "pageVer"; // 关闭写也失败：取消标记须仍可观测
storeSavePageMirror(p, 7);
CHECK(p.getUChar("lastPage", 0xFF) == 7, "fix4-7x: 取消查询失败时用户换页仍落盘");
CHECK(p.stored("mig2cancel", 0xFF) == 1, "fix4-7x: 取消查询失败时仍写取消标记（读失败不阻塞写）");
CHECK(p.getUChar("pageVer", 0xFF) == 2, "fix4-7x: 关闭写失败时 pageVer 保持 2");
p.failGetUCharStatusKey = ""; p.failPutKey = "";
BeginResult r2 = storeBeginMirror(p); // boot2：取消路径，只升版
CHECK(p.getUChar("lastPage", 0xFF) == 7, "fix4-7x: boot2 用户选择保留");
CHECK(p.getUChar("pageVer", 0xFF) == 3, "fix4-7x: boot2 pageVer=3 迁移关闭");
CHECK(r2.migrated, "fix4-7x: boot2 migrated=true");
}
{
MockPrefs p; p.begin("gauge");
p.seed("lastPage", 9); p.seed("pageVer", 2);
p.seed("mig2src", 9); p.seed("mig2cancel", 7); // 损坏的取消标记 + 迁移已尝试过
BeginResult r1 = storeBeginMirror(p); // boot1：损坏视为已接管，只升版
CHECK(r1.ramPage == 9, "fix4-7y: 取消标记损坏时 RAM 保持 9（不迁移）");
CHECK(p.getUChar("lastPage", 0xFF) == 9, "fix4-7y: 取消标记损坏时用户选择保留（不被迁成 10）");
CHECK(p.getUChar("pageVer", 0xFF) == 3, "fix4-7y: 取消标记损坏时 pageVer=3");
CHECK(p.stored("mig2cancel", 0xFF) == 0xFF, "fix4-7y: 损坏的 mig2cancel 已清理");
CHECK(r1.migrated, "fix4-7y: 取消标记损坏时 migrated=true");
}
{
MockPrefs p; p.begin("gauge");
p.seed("lastPage", 11); p.seed("pageVer", 2);
p.failPutNos = {2, 3};
storeBeginMirror(p); // boot1：lastPage=9，mig2src=11，mig2done 未写，pageVer=2
// fix4-7z (GPT 30 段)：页写与取消写之间模拟断电——页写成功后断电，
// 取消与关闭写从未落盘（等价于两写失败）；重启后按事务规则恢复。
p.failPutKeys = {"mig2cancel", "pageVer"};
storeSavePageMirror(p, 11); // 用户切回源页 11（断电前只写完 lastPage）
CHECK(p.getUChar("lastPage", 0xFF) == 11, "fix4-7z: 断电前页写已落盘");
CHECK(p.stored("mig2cancel", 0xFF) == 0xFF, "fix4-7z: 断电后取消标记未落盘");
CHECK(p.getUChar("pageVer", 0xFF) == 2, "fix4-7z: 断电后 pageVer 保持 2");
p.failPutKeys.clear(); p.failPutNos.clear(); p.putCount = 0;
BeginResult r2 = storeBeginMirror(p); // boot2：重试路径只升版，不动 lastPage
CHECK(p.getUChar("lastPage", 0xFF) == 11, "fix4-7z: boot2 源页保留（不被迁成 9）");
CHECK(p.getUChar("pageVer", 0xFF) == 3, "fix4-7z: boot2 pageVer=3 迁移关闭");
CHECK(r2.migrated, "fix4-7z: boot2 migrated=true");
}
{
MockPrefs p; p.begin("gauge");
p.seed("lastPage", 9); p.seed("pageVer", 2);
p.failPutNos = {2, 3};
storeBeginMirror(p); // boot1：lastPage=10，mig2src=9，mig2done 未写，pageVer=2
p.failPutNos.clear(); p.putCount = 0;
p.failPutKey = "lastPage"; // 页写失败：选择未落盘，不做接管/关闭
storeSavePageMirror(p, 7);
CHECK(p.getUChar("lastPage", 0xFF) == 10, "fix4-7z2: 页写失败时 NVS 保持旧值 10（选择未落盘）");
CHECK(p.stored("mig2cancel", 0xFF) == 0xFF, "fix4-7z2: 页写失败时不写取消标记");
CHECK(p.getUChar("pageVer", 0xFF) == 2, "fix4-7z2: 页写失败时 pageVer 保持 2");
p.failPutKey = "";
BeginResult r2 = storeBeginMirror(p); // boot2：重试路径只升版，不动 lastPage
CHECK(p.getUChar("lastPage", 0xFF) == 10, "fix4-7z2: boot2 NVS lastPage 仍为 10");
CHECK(p.getUChar("pageVer", 0xFF) == 3, "fix4-7z2: boot2 pageVer=3 迁移关闭");
CHECK(r2.migrated, "fix4-7z2: boot2 migrated=true");
// 注：页先行顺序使 GPT 原句“取消写成功而页写失败”不可达——页写失败
// 时取消根本不会尝试；接管只在选择确实落盘后才发生。
}
{
MockPrefs p; p.begin("gauge");
p.seed("lastPage", 9); p.seed("pageVer", 2);
p.failPutKey = "pageVer"; // boot1：pageVer 写失败，mig2done=1（只差升版）
storeBeginMirror(p); // boot1：lastPage=10，mig2done=1，pageVer=2
storeSavePageMirror(p, 7); // 用户换页：mig2done 已置，不得触发取消或关闭
CHECK(p.getUChar("lastPage", 0xFF) == 7, "fix4-7z3: mig2done 已置时用户换页仍落盘");
CHECK(p.stored("mig2cancel", 0xFF) == 0xFF, "fix4-7z3: mig2done 已置时换页不写取消标记");
CHECK(p.getUChar("pageVer", 0xFF) == 2, "fix4-7z3: mig2done 已置时换页不关闭迁移（pageVer 保持 2，等下次启动 done 分支）");
p.failPutKey = "";
BeginResult r2 = storeBeginMirror(p); // boot2：done 分支，只升版
CHECK(p.getUChar("lastPage", 0xFF) == 7, "fix4-7z3: boot2 用户选择保留");
CHECK(p.getUChar("pageVer", 0xFF) == 3, "fix4-7z3: boot2 pageVer=3");
CHECK(r2.migrated, "fix4-7z3: boot2 migrated=true");
}
{
MockPrefs p; p.begin("gauge");
p.seed("lastPage", 9); p.seed("pageVer", 2);
p.failPutNos = {2, 3};
storeBeginMirror(p); // boot1：lastPage=10，mig2src=9，mig2done 未写，pageVer=2
p.failPutNos.clear(); p.putCount = 0;
p.failGetUCharStatusKey = "mig2done"; // 接管读 mig2done 时类型不匹配（QUERY_ERROR）
storeSavePageMirror(p, 7);
CHECK(p.getUChar("lastPage", 0xFF) == 7, "fix4-7z5: mig2done 读值失败时用户换页仍落盘");
// 2026-12-10 fix5 (GPT 31 段 P0#2)：mig2done 读失败不再跳过关闭——
// 仍写取消标记并尝试 pageVer=3；关闭成功后取消标记已被清理（故仍为缺失）。
CHECK(p.stored("mig2cancel", 0xFF) == 0xFF, "fix4-7z5: mig2done 读值失败时仍尝试关闭，成功后取消标记已清理");
CHECK(p.getUChar("pageVer", 0xFF) == 3, "fix4-7z5: mig2done 读值失败时仍尝试取消与关闭，pageVer=3 (fix5)");
p.failGetUCharStatusKey = "";
BeginResult r2 = storeBeginMirror(p); // boot2：pageVer 已是 3，走 mig3 迁移 (7->8, ver->5)
CHECK(p.getUChar("lastPage", 0xFF) == 8, "fix4-7z5: boot2 用户选择保留（mig3 7->8，仍为 Retro 页）");
CHECK(p.getUChar("pageVer", 0xFF) == 5, "fix4-7z5: boot2 pageVer=5 (mig3 迁移关闭)");
CHECK(r2.migrated, "fix4-7z5: boot2 migrated=true");
}
{
MockPrefs p; p.begin("gauge");
p.seed("lastPage", 9); p.seed("pageVer", 2);
p.failPutCallNo = 0; // boot1：首次迁移写 mig2src 失败（整轮跳过，lastPage 未写）
BeginResult r1 = storeBeginMirror(p);
CHECK(r1.ramPage == 10, "fix4-7z6: mig2src 写失败时 RAM 仍为迁移后值 10");
CHECK(p.getUChar("lastPage", 0xFF) == 9, "fix4-7z6: mig2src 写失败时 NVS lastPage 保持 9");
CHECK(p.getUChar("pageVer", 0xFF) == 2, "fix4-7z6: mig2src 写失败时 pageVer 保持 2");
CHECK(!r1.migrated, "fix4-7z6: mig2src 写失败时 migrated=false");
p.failPutCallNo = -1; p.putCount = 0;
p.failPutKey = "mig2cancel"; // 用户换页：取消写失败，但关闭写成功
storeSavePageMirror(p, 7);
CHECK(p.getUChar("lastPage", 0xFF) == 7, "fix4-7z6: 取消写失败时用户换页仍落盘");
CHECK(p.stored("mig2cancel", 0xFF) == 0xFF, "fix4-7z6: 取消写失败时 mig2cancel 未落盘");
CHECK(p.getUChar("pageVer", 0xFF) == 3, "fix4-7z6: 关闭写成功时 pageVer=3（第二道保护）");
p.failPutKey = "";
BeginResult r2 = storeBeginMirror(p); // boot2：pageVer 已是 3，走 mig3 迁移 (7->8, ver->5)
CHECK(p.getUChar("lastPage", 0xFF) == 8, "fix4-7z6: boot2 用户选择保留（mig3 7->8，仍为 Retro 页）");
CHECK(r2.migrated, "fix4-7z6: boot2 migrated=true");
}
{
// fix4-7z7（原已知残留窗口，现已由 fix5 封住）：首次迁移写 mig2src 失败 +
// 用户换页时取消写失败 + 关闭写失败（三独立写失败）。fix4 时下次启动首次
// 路径重跑，会把用户刚选的新映射页号当旧映射值再映射一次（9→10）。
// fix5 新增独立接管标记 mig2take=9（存页号，写在页确认落盘后），boot2
// 以 mig2take==lastPage 判定接管，不再重跑。新的残留窗口见 §8-8j（须
// 再加 mig2take 写失败，四独立写失败），本用例改为保护通过。
MockPrefs p; p.begin("gauge");
p.seed("lastPage", 9); p.seed("pageVer", 2);
p.failPutCallNo = 0; // boot1：首次迁移写 mig2src 失败
BeginResult r1 = storeBeginMirror(p);
CHECK(!r1.migrated, "fix4-7z7: mig2src 写失败时 migrated=false");
CHECK(p.getUChar("lastPage", 0xFF) == 9, "fix4-7z7: mig2src 写失败时 NVS lastPage 保持 9");
p.failPutCallNo = -1; p.putCount = 0;
p.failPutKeys = {"mig2cancel", "pageVer"}; // 用户换页：取消与关闭两写都失败
storeSavePageMirror(p, 9); // 用户切到新映射的简表页 9
CHECK(p.getUChar("lastPage", 0xFF) == 9, "fix4-7z7: 三失败时用户换页仍落盘");
CHECK(p.stored("mig2take", 0xFF) == 9, "fix4-7z7: 三失败时接管标记 mig2take=9 已落盘 (fix5)");
CHECK(p.getUChar("pageVer", 0xFF) == 2, "fix4-7z7: 三失败时 pageVer 保持 2");
p.failPutKeys.clear();
BeginResult r2 = storeBeginMirror(p); // boot2：mig2take=9==lastPage，接管，只升版
CHECK(p.getUChar("lastPage", 0xFF) == 9, "fix4-7z7: 三失败时 boot2 用户选择保留 (fix5: mig2take 保护，不再重跑)");
CHECK(p.getUChar("pageVer", 0xFF) == 3, "fix4-7z7: boot2 pageVer=3 迁移关闭");
CHECK(p.stored("mig2take", 0xFF) == 0xFF, "fix4-7z7: boot2 mig2take 已清理");
CHECK(r2.migrated, "fix4-7z7: boot2 migrated=true");
}
{
MockPrefs p; p.begin("gauge");
p.seed("lastPage", 9); p.seed("pageVer", 2);
p.failKeyStatusKey = "mig2src"; // 标记查询失败：本轮跳过，不猜、不写
BeginResult r1 = storeBeginMirror(p);
CHECK(r1.ramPage == 9, "fix2-7k: 标记查询失败时 RAM 保持 9（不迁移）");
CHECK(p.getUChar("lastPage", 0xFF) == 9, "fix2-7k: 标记查询失败时 NVS lastPage 保持 9");
CHECK(p.getUChar("pageVer", 0xFF) == 2, "fix2-7k: 标记查询失败时 pageVer 保持 2");
CHECK(!r1.migrated, "fix2-7k: 标记查询失败时 migrated=false");
p.failKeyStatusKey = "";
BeginResult r2 = storeBeginMirror(p);
CHECK(p.getUChar("lastPage", 0xFF) == 10, "fix2-7k: boot2 恢复后正常迁移到 10");
CHECK(p.getUChar("pageVer", 0xFF) == 3, "fix2-7k: boot2 pageVer=3");
CHECK(r2.migrated, "fix2-7k: boot2 migrated=true");
}
{
MockPrefs p; p.begin("gauge");
p.seed("lastPage", 9); p.seed("pageVer", 2);
p.seed("mig2src", 5); // 损坏标记：源值不在 9/10/11 内
BeginResult r1 = storeBeginMirror(p);
CHECK(r1.ramPage == 9, "fix2-7l: 损坏标记时 RAM 保持 9（不动 lastPage）");
CHECK(p.getUChar("lastPage", 0xFF) == 9, "fix2-7l: 损坏标记时 NVS lastPage 保持 9");
CHECK(p.getUChar("pageVer", 0xFF) == 3, "fix2-7l: 损坏标记时只升 pageVer 关迁移");
CHECK(p.stored("mig2src", 0xFF) == 0xFF, "fix2-7l: 损坏标记已清理");
CHECK(r1.migrated, "fix2-7l: 损坏标记时 migrated=true（关迁移）");
}
{
MockPrefs p; p.begin("gauge");
p.seed("lastPage", 9); p.seed("pageVer", 2);
p.staleKey = "pageVer"; // pageVer 读回不一致：put 报成功但值不落盘
BeginResult r1 = storeBeginMirror(p);
CHECK(p.getUChar("lastPage", 0xFF) == 10, "fix2-7m: pageVer 读回失败时 NVS lastPage 已是 10");
CHECK(p.getUChar("pageVer", 0xFF) == 2, "fix2-7m: pageVer 读回失败时 pageVer 保持 2");
CHECK(p.stored("mig2src", 0xFF) == 9, "fix2-7m: pageVer 读回失败时 mig2src=9 已存");
CHECK(p.stored("mig2done", 0xFF) == 1, "fix2-7m: pageVer 读回失败时 mig2done=1 已存");
CHECK(!r1.migrated, "fix2-7m: pageVer 读回失败时 migrated=false");
p.staleKey = "";
BeginResult r2 = storeBeginMirror(p); // boot2：done 已置，只升 pageVer，不动 lastPage
CHECK(p.getUChar("lastPage", 0xFF) == 10, "fix2-7m: boot2 NVS lastPage 仍为 10");
CHECK(p.getUChar("pageVer", 0xFF) == 3, "fix2-7m: boot2 pageVer=3");
CHECK(r2.migrated, "fix2-7m: boot2 migrated=true");
}
{
MockPrefs p; p.begin("gauge");
p.seed("lastPage", 9); p.seed("pageVer", 2);
p.staleKey = "mig2src"; // mig2src 读回不一致：源标记未落盘，整轮跳过
BeginResult r1 = storeBeginMirror(p);
CHECK(r1.ramPage == 10, "fix2-7n: mig2src 读回失败时 RAM 仍为迁移后值 10");
CHECK(p.getUChar("lastPage", 0xFF) == 9, "fix2-7n: mig2src 读回失败时 NVS lastPage 保持 9");
CHECK(p.getUChar("pageVer", 0xFF) == 2, "fix2-7n: mig2src 读回失败时 pageVer 保持 2");
CHECK(p.stored("mig2src", 0xFF) == 0xFF, "fix2-7n: mig2src 读回失败时标记未落盘");
CHECK(!r1.migrated, "fix2-7n: mig2src 读回失败时 migrated=false");
p.staleKey = "";
BeginResult r2 = storeBeginMirror(p);
CHECK(p.getUChar("lastPage", 0xFF) == 10, "fix2-7n: boot2 恢复后正常迁移到 10");
CHECK(p.getUChar("pageVer", 0xFF) == 3, "fix2-7n: boot2 pageVer=3");
CHECK(r2.migrated, "fix2-7n: boot2 migrated=true");
}
{
// ver==0/==1 映射幂等性证明：输出值再套一次映射不变，故 lastPage 写成功
// 而 pageVer 写失败时下次重跑不改变已迁移值（不受 28 段缺陷影响）。
auto mapV0 = [](uint8_t x) { if (x >= 2 && x <= 5) x += 4; if (x == 9) x = 11; return x; };
auto mapV1 = [](uint8_t x) { return x == 9 ? (uint8_t)11 : x; };
for (uint8_t x = 0; x < 12; x++) {
CHECK(mapV0(mapV0(x)) == mapV0(x), "fix2-7o: ver==0 映射幂等 f(f(x))==f(x)");
CHECK(mapV1(mapV1(x)) == mapV1(x), "fix2-7o: ver==1 映射幂等 f(f(x))==f(x)");
}
MockPrefs p; p.begin("gauge");
p.seed("lastPage", 3); p.seed("pageVer", 0);
p.failPutKey = "pageVer"; // ver==0，pageVer 持续写失败：三次启动 lastPage 恒为 7
storeBeginMirror(p);
CHECK(p.getUChar("lastPage", 0xFF) == 7, "fix2-7o: ver==0 boot1 NVS lastPage=7");
storeBeginMirror(p);
CHECK(p.getUChar("lastPage", 0xFF) == 7, "fix2-7o: ver==0 boot2 NVS lastPage 仍为 7");
storeBeginMirror(p);
CHECK(p.getUChar("lastPage", 0xFF) == 7, "fix2-7o: ver==0 boot3 NVS lastPage 仍为 7");
CHECK(p.getUChar("pageVer", 0xFF) == 0, "fix2-7o: ver==0 三次启动后 pageVer 仍为 0");
}

// ---- 8a-8n. fix5 O10 读回失败与首次迁移接管故障注入（GPT 31 段，2026-12-10） ----
// 原则：写与读回分开处理——只有“put 失败且读回确认旧值/键不存在”才算
// 确定未落盘；其余一律按可能已保存并尝试关闭；接管标记 mig2take 存页号，
// 只在 mig2take==当前 lastPage 时才视为接管。
// 全部用例都在同一 MockPrefs 上多次调 storeBeginMirror（多次启动）与
// storeSavePageMirror（启动内换页），模拟重启前后的完整 NVS 状态。
{
// fix5-8a (GPT 31 段 P0#1)：lastPage put 成功、读回 QUERY_ERROR，立即重启——
// 读回失败不能被当作“页面没有落盘”，标记必须落盘，重启后接管保护。
MockPrefs p; p.begin("gauge");
p.seed("lastPage", 9); p.seed("pageVer", 2);
p.failGetUCharStatusKey = "lastPage"; // 读回失败（put 成功、读回无法确认）
p.failPutKeys = {"mig2cancel", "pageVer"}; // 取消与关闭两写都失败：保护只靠标记
storeSavePageMirror(p, 9);
CHECK(p.getUChar("lastPage", 0xFF) == 9, "fix5-8a: put 成功读回失败时用户换页仍落盘");
CHECK(p.stored("mig2take", 0xFF) == 9, "fix5-8a: 读回失败时接管标记 mig2take=9 仍写下");
CHECK(p.getUChar("pageVer", 0xFF) == 2, "fix5-8a: 取消+关闭写失败时 pageVer 保持 2");
p.failGetUCharStatusKey = ""; p.failPutKeys.clear();
BeginResult r2 = storeBeginMirror(p); // boot2：mig2take=9==lastPage，接管，只升版
CHECK(p.getUChar("lastPage", 0xFF) == 9, "fix5-8a: boot2 用户选择保留（读回失败未导致覆盖）");
CHECK(p.getUChar("pageVer", 0xFF) == 3, "fix5-8a: boot2 pageVer=3 迁移关闭");
CHECK(r2.migrated, "fix5-8a: boot2 migrated=true");
}
{
// fix5-8b (GPT 31 段 P0#1)：lastPage put 成功（报成功但不落盘）、读回 NOT_FOUND，
// 立即重启——标记与 lastPage 不一致时必须被忽略（无假阳性），首次路径正常关闭。
MockPrefs p; p.begin("gauge");
p.seed("pageVer", 2); // lastPage 缺失：读回 NOT_FOUND
p.staleKey = "lastPage"; // put 报成功但值不落盘
p.failPutKeys = {"mig2cancel", "pageVer"}; // 取消与关闭两写都失败
storeSavePageMirror(p, 9);
CHECK(p.stored("lastPage", 0xFF) == 0xFF, "fix5-8b: put 假成功时 NVS lastPage 仍缺失");
CHECK(p.stored("mig2take", 0xFF) == 9, "fix5-8b: 仅可能落盘时标记仍写下（无已验证证据可摧毁）");
CHECK(p.getUChar("pageVer", 0xFF) == 2, "fix5-8b: 取消+关闭写失败时 pageVer 保持 2");
p.staleKey = ""; p.failPutKeys.clear();
BeginResult r2 = storeBeginMirror(p); // boot2：mig2take=9 != lastPage(缺失→0)，忽略，首次路径 0 不变
CHECK(r2.ramPage == 0, "fix5-8b: boot2 RAM=0（标记不一致被忽略，不迁移不存在的页）");
CHECK(p.stored("lastPage", 0xFF) == 0xFF, "fix5-8b: boot2 NVS lastPage 仍缺失");
CHECK(p.getUChar("pageVer", 0xFF) == 3, "fix5-8b: boot2 pageVer=3 迁移关闭");
CHECK(r2.migrated, "fix5-8b: boot2 migrated=true");
}
{
// fix5-8c (GPT 31 段 P0#2)：pageVer 读值失败，lastPage 已成功写入——
// 接管关闭不能整体跳过，仍须写取消标记。
MockPrefs p; p.begin("gauge");
p.seed("lastPage", 9); p.seed("pageVer", 2);
p.failGetUCharStatusKey = "pageVer"; // pageVer 读值失败（存页门控与接管关闭两次读都失败）
storeSavePageMirror(p, 7);
CHECK(p.getUChar("lastPage", 0xFF) == 7, "fix5-8c: pageVer 读失败时用户换页仍落盘");
CHECK(p.stored("mig2take", 0xFF) == 7, "fix5-8c: pageVer 读失败时接管标记 mig2take=7 已落盘");
CHECK(p.stored("mig2cancel", 0xFF) == 1, "fix5-8c: pageVer 读失败时仍写取消标记");
CHECK(p.getUChar("pageVer", 0xFF) == 2, "fix5-8c: pageVer 读失败时不盲写 pageVer=3");
p.failGetUCharStatusKey = "";
BeginResult r2 = storeBeginMirror(p); // boot2：取消路径，只升版
CHECK(p.getUChar("lastPage", 0xFF) == 7, "fix5-8c: boot2 用户选择保留");
CHECK(p.getUChar("pageVer", 0xFF) == 3, "fix5-8c: boot2 pageVer=3 迁移关闭");
CHECK(r2.migrated, "fix5-8c: boot2 migrated=true");
}
{
// fix5-8d (GPT 31 段 P0#2)：mig2done 读值失败，lastPage 已成功写入——
// done 未知时仍要保护已保存的页面，不跳过取消与关闭。
MockPrefs p; p.begin("gauge");
p.seed("lastPage", 9); p.seed("pageVer", 2);
p.failGetUCharStatusKey = "mig2done";
storeSavePageMirror(p, 7);
CHECK(p.getUChar("lastPage", 0xFF) == 7, "fix5-8d: mig2done 读失败时用户换页仍落盘");
CHECK(p.getUChar("pageVer", 0xFF) == 3, "fix5-8d: mig2done 读失败时仍关闭迁移，pageVer=3");
CHECK(p.stored("mig2take", 0xFF) == 0xFF, "fix5-8d: 关闭成功后接管标记已清理");
CHECK(p.stored("mig2cancel", 0xFF) == 0xFF, "fix5-8d: 关闭成功后取消标记已清理");
p.failGetUCharStatusKey = "";
BeginResult r2 = storeBeginMirror(p); // boot2：pageVer 已是 3，走 mig3 迁移 (7->8, ver->5)
CHECK(p.getUChar("lastPage", 0xFF) == 8, "fix5-8d: boot2 用户选择保留（mig3 7->8，仍为 Retro 页）");
CHECK(r2.migrated, "fix5-8d: boot2 migrated=true");
}
{
// fix5-8e (GPT 31 段 P0#2)：mig2cancel 读值失败，随后取消写成功——
// 取消标记读失败不阻塞写取消与关闭。
MockPrefs p; p.begin("gauge");
p.seed("lastPage", 9); p.seed("pageVer", 2);
p.failGetUCharStatusKey = "mig2cancel";
storeSavePageMirror(p, 7);
CHECK(p.getUChar("lastPage", 0xFF) == 7, "fix5-8e: 取消查询失败时用户换页仍落盘");
CHECK(p.getUChar("pageVer", 0xFF) == 3, "fix5-8e: 取消查询失败但写成功时 pageVer=3");
CHECK(p.stored("mig2cancel", 0xFF) == 0xFF, "fix5-8e: 关闭成功后取消标记已清理");
p.failGetUCharStatusKey = "";
BeginResult r2 = storeBeginMirror(p); // boot2：pageVer 已是 3，走 mig3 迁移 (7->8, ver->5)
CHECK(p.getUChar("lastPage", 0xFF) == 8, "fix5-8e: boot2 用户选择保留（mig3 7->8，仍为 Retro 页）");
CHECK(r2.migrated, "fix5-8e: boot2 migrated=true");
}
{
// fix5-8f (GPT 31 段 P0#2)：mig2cancel 写成功，pageVer 写失败——
// 第一道保护已落盘，重启后取消路径保护用户选择。
MockPrefs p; p.begin("gauge");
p.seed("lastPage", 9); p.seed("pageVer", 2);
p.failPutKey = "pageVer";
storeSavePageMirror(p, 7);
CHECK(p.getUChar("lastPage", 0xFF) == 7, "fix5-8f: 关闭写失败时用户换页仍落盘");
CHECK(p.stored("mig2cancel", 0xFF) == 1, "fix5-8f: 取消写成功时 mig2cancel=1 已落盘");
CHECK(p.stored("mig2take", 0xFF) == 7, "fix5-8f: 取消写成功时接管标记 mig2take=7 已落盘");
CHECK(p.getUChar("pageVer", 0xFF) == 2, "fix5-8f: 关闭写失败时 pageVer 保持 2");
p.failPutKey = "";
BeginResult r2 = storeBeginMirror(p); // boot2：取消路径，只升版
CHECK(p.getUChar("lastPage", 0xFF) == 7, "fix5-8f: boot2 用户选择保留");
CHECK(p.getUChar("pageVer", 0xFF) == 3, "fix5-8f: boot2 pageVer=3 迁移关闭");
CHECK(r2.migrated, "fix5-8f: boot2 migrated=true");
}
{
// fix5-8g (GPT 31 段 P0#2)：pageVer 写成功但读回失败——
// 关闭未确认，取消标记与接管标记仍在，重启后取消路径保护用户选择。
MockPrefs p; p.begin("gauge");
p.seed("lastPage", 9); p.seed("pageVer", 2);
p.staleKey = "pageVer"; // pageVer put 报成功但值不落盘（读回不一致）
storeSavePageMirror(p, 7);
CHECK(p.getUChar("lastPage", 0xFF) == 7, "fix5-8g: pageVer 读回失败时用户换页仍落盘");
CHECK(p.stored("mig2cancel", 0xFF) == 1, "fix5-8g: pageVer 读回失败时取消标记已落盘");
CHECK(p.stored("mig2take", 0xFF) == 7, "fix5-8g: pageVer 读回失败时接管标记已落盘");
CHECK(p.getUChar("pageVer", 0xFF) == 2, "fix5-8g: pageVer 读回失败时 pageVer 保持 2");
p.staleKey = "";
BeginResult r2 = storeBeginMirror(p); // boot2：取消路径，只升版
CHECK(p.getUChar("lastPage", 0xFF) == 7, "fix5-8g: boot2 用户选择保留");
CHECK(p.getUChar("pageVer", 0xFF) == 3, "fix5-8g: boot2 pageVer=3 迁移关闭");
CHECK(r2.migrated, "fix5-8g: boot2 migrated=true");
}
{
// fix5-8h (GPT 31 段 P0#3)：mig2src 首次写失败，随后用户切页——
// 首次迁移未写源标记时，接管标记是唯一的保护证据。
MockPrefs p; p.begin("gauge");
p.seed("lastPage", 9); p.seed("pageVer", 2);
p.failPutCallNo = 0; // boot1：首次迁移写 mig2src 失败
BeginResult r1 = storeBeginMirror(p);
CHECK(!r1.migrated, "fix5-8h: mig2src 写失败时 migrated=false");
CHECK(p.getUChar("lastPage", 0xFF) == 9, "fix5-8h: mig2src 写失败时 NVS lastPage 保持 9");
CHECK(p.stored("mig2src", 0xFF) == 0xFF, "fix5-8h: mig2src 写失败时标记未落盘");
p.failPutCallNo = -1; p.putCount = 0;
storeSavePageMirror(p, 7); // 用户切页（干净保存：标记+取消+关闭都成功）
CHECK(p.getUChar("lastPage", 0xFF) == 7, "fix5-8h: mig2src 写失败后用户换页仍落盘");
CHECK(p.getUChar("pageVer", 0xFF) == 3, "fix5-8h: 干净保存时 pageVer=3 迁移关闭");
BeginResult r2 = storeBeginMirror(p); // boot2：pageVer 已是 3，走 mig3 迁移 (7->8, ver->5)
CHECK(p.getUChar("lastPage", 0xFF) == 8, "fix5-8h: boot2 用户选择保留（mig3 7->8，仍为 Retro 页）");
CHECK(r2.migrated, "fix5-8h: boot2 migrated=true");
}
{
// fix5-8i：7z7 换页对（源页 10→目标页 11）：mig2src 写失败 + 取消与
// 关闭写失败，标记成功 → boot2 接管保护，证明保护不依赖具体页号。
MockPrefs p; p.begin("gauge");
p.seed("lastPage", 10); p.seed("pageVer", 2);
p.failPutCallNo = 0; // boot1：首次迁移写 mig2src 失败
BeginResult r1 = storeBeginMirror(p);
CHECK(!r1.migrated, "fix5-8i: mig2src 写失败时 migrated=false");
CHECK(p.getUChar("lastPage", 0xFF) == 10, "fix5-8i: mig2src 写失败时 NVS lastPage 保持 10");
p.failPutCallNo = -1; p.putCount = 0;
p.failPutKeys = {"mig2cancel", "pageVer"}; // 用户换页：取消与关闭两写都失败
storeSavePageMirror(p, 11); // 用户切到目标页 11
CHECK(p.getUChar("lastPage", 0xFF) == 11, "fix5-8i: 三失败时用户换页仍落盘");
CHECK(p.stored("mig2take", 0xFF) == 11, "fix5-8i: 三失败时接管标记 mig2take=11 已落盘");
CHECK(p.getUChar("pageVer", 0xFF) == 2, "fix5-8i: 三失败时 pageVer 保持 2");
p.failPutKeys.clear();
BeginResult r2 = storeBeginMirror(p); // boot2：mig2take=11==lastPage，接管，只升版
CHECK(p.getUChar("lastPage", 0xFF) == 11, "fix5-8i: boot2 目标页保留（不被迁回 9）");
CHECK(p.getUChar("pageVer", 0xFF) == 3, "fix5-8i: boot2 pageVer=3 迁移关闭");
CHECK(r2.migrated, "fix5-8i: boot2 migrated=true");
}
{
// fix5-8j（新的已知残留窗口，钉死边界，诚实记录不标为通过）：首次迁移写
// mig2src 失败 + 用户换页时接管标记写失败（3 次重试均失败）+ 取消写失败 +
// 关闭写失败（四独立写失败），下次启动首次路径重跑，会把用户刚选的新映射
// 页号当旧映射值再映射一次。单点、双点、三点故障均不能到达此处（8a/8h/8i/
// 7v/7w/7z/7z6 已证）；四点齐败等价于 NVS 持续写失败。结论见 fix5 报告 §5。
MockPrefs p; p.begin("gauge");
p.seed("lastPage", 9); p.seed("pageVer", 2);
p.failPutCallNo = 0; // boot1：首次迁移写 mig2src 失败
BeginResult r1 = storeBeginMirror(p);
CHECK(!r1.migrated, "fix5-8j: mig2src 写失败时 migrated=false");
CHECK(p.getUChar("lastPage", 0xFF) == 9, "fix5-8j: mig2src 写失败时 NVS lastPage 保持 9");
p.failPutCallNo = -1; p.putCount = 0;
p.failPutKeys = {"mig2take", "mig2cancel", "pageVer"}; // 标记+取消+关闭三写都失败
storeSavePageMirror(p, 9); // 用户切到新映射的简表页 9
CHECK(p.getUChar("lastPage", 0xFF) == 9, "fix5-8j: 四失败时用户换页仍落盘");
CHECK(p.stored("mig2take", 0xFF) == 0xFF, "fix5-8j: 四失败时接管标记 mig2take 未落盘（3 次重试均失败）");
CHECK(p.getUChar("pageVer", 0xFF) == 2, "fix5-8j: 四失败时 pageVer 保持 2");
p.failPutKeys.clear();
BeginResult r2 = storeBeginMirror(p); // boot2：无任何接管证据，首次路径重跑（已知残留）
CHECK(p.getUChar("lastPage", 0xFF) == 10, "fix5-8j: 四失败时 boot2 首次路径重跑（残留：新映射 9 被再映射为 10）");
CHECK(p.getUChar("pageVer", 0xFF) == 3, "fix5-8j: boot2 pageVer=3 迁移关闭");
CHECK(r2.migrated, "fix5-8j: boot2 migrated=true");
}
{
// fix5-8k：接管标记写首次失败、重试成功——标记写重试可恢复单次瞬时写失败。
MockPrefs p; p.begin("gauge");
p.seed("lastPage", 9); p.seed("pageVer", 2);
p.failPutKeyOnce = "mig2take"; // 标记首次写失败，之后恢复正常
p.failPutKeys = {"mig2cancel", "pageVer"}; // 取消与关闭两写都失败：保护只靠标记
storeSavePageMirror(p, 7);
CHECK(p.getUChar("lastPage", 0xFF) == 7, "fix5-8k: 标记重试时用户换页仍落盘");
CHECK(p.stored("mig2take", 0xFF) == 7, "fix5-8k: 标记首次写失败、重试后 mig2take=7 已落盘");
CHECK(p.getUChar("pageVer", 0xFF) == 2, "fix5-8k: 取消+关闭写失败时 pageVer 保持 2");
p.failPutKeys.clear();
BeginResult r2 = storeBeginMirror(p); // boot2：mig2take=7==lastPage，接管，只升版
CHECK(p.getUChar("lastPage", 0xFF) == 7, "fix5-8k: boot2 用户选择保留");
CHECK(p.getUChar("pageVer", 0xFF) == 3, "fix5-8k: boot2 pageVer=3 迁移关闭");
CHECK(r2.migrated, "fix5-8k: boot2 migrated=true");
}
{
// fix5-8l：已验证的一致证据不得被不确定的后一次保存摧毁。
// 2026-12-10 fix6 (GPT 32 段 P0)：preserve 布尔规则废除，改为双槽保护——
// 不确定的保存先把旧证据复制到 mig2prev，再写新标记 mig2take；旧证据
// 不再以“不覆写 mig2take”的方式保留，而是以 mig2prev 的形式保留。
// 块 1：put 失败 + 读回 QUERY_ERROR；块 2：put 假成功（读回与旧值矛盾）。
// 两块的断言随之同步：mig2prev==9（旧证据已复制），mig2take==7（新标记
// 已写下）；boot2 经 mig2prev==lastPage 接管，旧选择仍保留。
MockPrefs p; p.begin("gauge");
p.seed("lastPage", 9); p.seed("pageVer", 2);
p.failPutKeys = {"mig2cancel", "pageVer"}; // 首次保存：取消与关闭写失败
storeSavePageMirror(p, 9); // 首次保存：标记 mig2take=9 已验证一致
CHECK(p.stored("mig2take", 0xFF) == 9, "fix5-8l: 首次保存后接管标记 mig2take=9 已落盘");
CHECK(p.getUChar("lastPage", 0xFF) == 9, "fix5-8l: 首次保存后 NVS lastPage=9");
p.failPutKey = "lastPage"; // 第二次保存：页写失败
p.failGetUCharStatusKey = "lastPage"; // 且读回无法确认
storeSavePageMirror(p, 7);
CHECK(p.getUChar("lastPage", 0xFF) == 9, "fix5-8l: 不确定保存后 NVS lastPage 仍为 9");
CHECK(p.stored("mig2prev", 0xFF) == 9, "fix6-8l: 不确定保存先把旧证据复制到 mig2prev=9 (fix6 双槽保护)");
CHECK(p.stored("mig2take", 0xFF) == 7, "fix6-8l: 复制成功后新标记 mig2take=7 已写下 (fix6)");
CHECK(p.getUChar("pageVer", 0xFF) == 2, "fix5-8l: 不确定保存后 pageVer 保持 2");
p.failPutKey = ""; p.failGetUCharStatusKey = ""; p.failPutKeys.clear();
BeginResult r2 = storeBeginMirror(p); // boot2：mig2prev=9==lastPage，接管，只升版 (fix6)
CHECK(p.getUChar("lastPage", 0xFF) == 9, "fix5-8l: boot2 旧用户选择保留（不被迁成 10）");
CHECK(p.getUChar("pageVer", 0xFF) == 3, "fix5-8l: boot2 pageVer=3 迁移关闭");
CHECK(r2.migrated, "fix5-8l: boot2 migrated=true");
}
{
// 块 2：put 假成功（staleKey：报成功但不落盘，读回旧值 9 与新页 7 矛盾）。
MockPrefs p; p.begin("gauge");
p.seed("lastPage", 9); p.seed("pageVer", 2);
p.failPutKeys = {"mig2cancel", "pageVer"};
storeSavePageMirror(p, 9); // 首次保存：标记 mig2take=9 已验证一致
p.failPutKeys.clear();
p.staleKey = "lastPage"; // 第二次保存：put 报成功但页不落盘
p.failPutKeys = {"mig2cancel", "pageVer"}; // 取消与关闭写失败：保护只靠旧标记
storeSavePageMirror(p, 7);
CHECK(p.getUChar("lastPage", 0xFF) == 9, "fix5-8l: 假成功保存后 NVS lastPage 仍为 9");
CHECK(p.stored("mig2prev", 0xFF) == 9, "fix6-8l: 假成功保存先把旧证据复制到 mig2prev=9 (fix6 双槽保护)");
CHECK(p.stored("mig2take", 0xFF) == 7, "fix6-8l: 复制成功后新标记 mig2take=7 已写下 (fix6)");
CHECK(p.getUChar("pageVer", 0xFF) == 2, "fix5-8l: 假成功保存后 pageVer 保持 2");
p.staleKey = ""; p.failPutKeys.clear();
BeginResult r2 = storeBeginMirror(p); // boot2：mig2prev=9==lastPage，接管，只升版 (fix6)
CHECK(p.getUChar("lastPage", 0xFF) == 9, "fix5-8l: boot2 旧用户选择保留（不被迁成 10）");
CHECK(p.getUChar("pageVer", 0xFF) == 3, "fix5-8l: boot2 pageVer=3 迁移关闭");
CHECK(r2.migrated, "fix5-8l: boot2 migrated=true");
}
{
// fix5-8m：页写确定失败时标记 untouched、不关闭——旧证据保持原样。
MockPrefs p; p.begin("gauge");
p.seed("lastPage", 9); p.seed("pageVer", 2);
p.failPutKeys = {"mig2cancel", "pageVer"};
storeSavePageMirror(p, 9); // 首次保存：标记 mig2take=9 已验证一致
CHECK(p.stored("mig2take", 0xFF) == 9, "fix5-8m: 首次保存后接管标记 mig2take=9 已落盘");
p.failPutKeys.clear();
p.failPutKey = "lastPage"; // 第二次保存：页写确定失败（读回确认旧值）
storeSavePageMirror(p, 7);
CHECK(p.getUChar("lastPage", 0xFF) == 9, "fix5-8m: 页写确定失败时 NVS 保持旧值 9");
CHECK(p.stored("mig2take", 0xFF) == 9, "fix5-8m: 页写确定失败时接管标记 untouched（仍为 9）");
CHECK(p.stored("mig2cancel", 0xFF) == 0xFF, "fix5-8m: 页写确定失败时不写取消标记");
CHECK(p.getUChar("pageVer", 0xFF) == 2, "fix5-8m: 页写确定失败时 pageVer 保持 2");
p.failPutKey = "";
BeginResult r2 = storeBeginMirror(p); // boot2：mig2take=9==lastPage，接管，只升版
CHECK(p.getUChar("lastPage", 0xFF) == 9, "fix5-8m: boot2 旧用户选择保留");
CHECK(p.getUChar("pageVer", 0xFF) == 3, "fix5-8m: boot2 pageVer=3 迁移关闭");
CHECK(r2.migrated, "fix5-8m: boot2 migrated=true");
}
{
// fix5-8n：pageVer==3 不再是非接管路径，仲裁 A 扩展
// 到 pv==3：存页时写 mig3take 证据并关闭 mig3 迁移（pageVer 3->5, fix4）；
// mig2take 不写（2 级已关闭）。pageVer 键不存在（ver==0 状态）仍只写
// lastPage，不写标记。
MockPrefs p; p.begin("gauge");
p.seed("lastPage", 7); p.seed("pageVer", 3);
storeSavePageMirror(p, 5);
CHECK(p.getUChar("lastPage", 0xFF) == 5, "fix5-8n: pageVer==3 时存页仍落盘");
CHECK(p.stored("mig2take", 0xFF) == 0xFF, "fix5-8n: pageVer==3 时不写 mig2take（2 级已关闭）");
CHECK(p.stored("mig3take", 0xFF) == 0xFF, "fix5-8n: pageVer==3 时 mig3take 已清理（关闭成功后清标记）");
CHECK(p.stored("mig3cancel", 0xFF) == 0xFF, "fix5-8n: pageVer==3 时 mig3cancel 已清理（关闭成功后清标记）");
CHECK(p.getUChar("pageVer", 0xFF) == 5, "fix5-8n: pageVer==3 时存页关闭 mig3 迁移（pageVer=5）");
}
{
// pageVer 键不存在（ver==0 状态）：同样只写 lastPage，不写标记。
MockPrefs p; p.begin("gauge");
p.seed("lastPage", 7);
storeSavePageMirror(p, 5);
CHECK(p.getUChar("lastPage", 0xFF) == 5, "fix5-8n: pageVer 缺失时存页仍落盘");
CHECK(p.stored("mig2take", 0xFF) == 0xFF, "fix5-8n: pageVer 缺失时不写接管标记");
CHECK(p.stored("pageVer", 0xFF) == 0xFF, "fix5-8n: pageVer 缺失时不新建 pageVer 键");
}

// ---- fix4 mig4 (pageVer==4 -> 5, 14 页 -> 13 页) 行为用例 ----
// 与 mig3 同款五标记仲裁; 映射 0-4 不变 (Round 4 折到弧形新页 4), 5-13 -> -1。
{
MockPrefs p; p.begin("gauge");
p.seed("lastPage", 13); p.seed("pageVer", 4); // fix3 板诊断页
BeginResult r = storeBeginMirror(p);
CHECK(r.ramPage == 12 && p.getUChar("lastPage", 0xFF) == 12, "mig4: 诊断页 13->12");
CHECK(p.getUChar("pageVer", 0xFF) == 5 && r.migrated, "mig4: pageVer 升到 5");
CHECK(p.stored("mig4src", 0xFF) == 0xFF, "mig4: 成功后 mig4src 已清理");
}
{
MockPrefs p; p.begin("gauge");
p.seed("lastPage", 4); p.seed("pageVer", 4); // fix3 板 Round 页
BeginResult r = storeBeginMirror(p);
CHECK(r.ramPage == 4 && p.getUChar("lastPage", 0xFF) == 4, "mig4: Round 4 折到弧形新页 4 (不变)");
CHECK(p.getUChar("pageVer", 0xFF) == 5 && r.migrated, "mig4: Round 页 pageVer 升到 5");
}
{
MockPrefs p; p.begin("gauge");
p.seed("lastPage", 13); p.seed("pageVer", 4);
storeSavePageMirror(p, 7); // 迁移待处理期间用户换页: 接管并关闭
CHECK(p.getUChar("lastPage", 0xFF) == 7, "mig4: pv==4 时存页落盘");
CHECK(p.getUChar("pageVer", 0xFF) == 5, "mig4: pv==4 时存页关闭迁移 (pageVer=5)");
BeginResult r = storeBeginMirror(p); // boot2: 已关闭, 不再迁移
CHECK(r.ramPage == 7 && p.getUChar("lastPage", 0xFF) == 7, "mig4: 接管后用户选择保留");
}
{
MockPrefs p; p.begin("gauge");
// 重试路径: mig4src 已存 (上次迁移中断), lastPage 已是迁移后值 12, 绝不重写。
p.seed("lastPage", 12); p.seed("pageVer", 4); p.seed("mig4src", 13);
BeginResult r = storeBeginMirror(p);
CHECK(p.getUChar("lastPage", 0xFF) == 12, "mig4: 重试路径不重写 lastPage");
CHECK(p.getUChar("pageVer", 0xFF) == 5 && r.migrated, "mig4: 重试路径只升 pageVer 关迁移");
}
{
MockPrefs p; p.begin("gauge");
// 标记损坏: mig4src=99 (不在 5-13), 源未知, 不动 lastPage, 只关迁移。
p.seed("lastPage", 8); p.seed("pageVer", 4); p.seed("mig4src", 99);
BeginResult r = storeBeginMirror(p);
CHECK(p.getUChar("lastPage", 0xFF) == 8, "mig4: src 损坏时不动 lastPage");
CHECK(p.getUChar("pageVer", 0xFF) == 5 && r.migrated, "mig4: src 损坏时只升 pageVer 关迁移");
}
{
MockPrefs p; p.begin("gauge");
// 用户已接管: mig4cancel=1, 只升 pageVer, 不动 lastPage。
p.seed("lastPage", 9); p.seed("pageVer", 4); p.seed("mig4cancel", 1);
BeginResult r = storeBeginMirror(p);
CHECK(p.getUChar("lastPage", 0xFF) == 9, "mig4: cancel 时不动 lastPage");
CHECK(p.getUChar("pageVer", 0xFF) == 5 && r.migrated, "mig4: cancel 时只升 pageVer 关迁移");
}
{
MockPrefs p; p.begin("gauge");
// 标记查询失败: 整轮跳过, pageVer 保持 4, 不猜不写。
p.seed("lastPage", 13); p.seed("pageVer", 4); p.seed("mig4src", 13);
p.failKeyStatusKey = "mig4src";
BeginResult r = storeBeginMirror(p);
CHECK(p.getUChar("lastPage", 0xFF) == 13, "mig4: 查询失败时不动 lastPage");
CHECK(p.getUChar("pageVer", 0xFF) == 4 && !r.migrated, "mig4: 查询失败时 pageVer 保持 4");
}
{
MockPrefs p; p.begin("gauge");
// done 已置: 已迁移完, 只升 pageVer。
p.seed("lastPage", 12); p.seed("pageVer", 4); p.seed("mig4src", 13); p.seed("mig4done", 1);
BeginResult r = storeBeginMirror(p);
CHECK(p.getUChar("lastPage", 0xFF) == 12, "mig4: done 时不动 lastPage");
CHECK(p.getUChar("pageVer", 0xFF) == 5 && r.migrated, "mig4: done 时只升 pageVer 关迁移");
}

// ---- 9a-9n. fix6 preserve 漏洞与双槽证据故障注入（GPT 32 段，2026-12-10） ----
// 原则：fix5 的 preserve 布尔规则废除，改为双槽证据——不确定的保存先把
// 旧证据复制到 mig2prev，再写新标记 mig2take；复制失败或旧标记读不到时
// 不覆写旧标记。已确认时直接写新标记；确定未落盘时什么都不动。
// 全部用例都在同一 MockPrefs 上多次调 storeBeginMirror（多次启动）与
// storeSavePageMirror（启动内换页），模拟重启前后的完整 NVS 状态。
// 其中 9e/9f/9g-2/9l-2 为诚实钉死的残留窗口（不标为通过），见 fix6 报告 §5。
{
// fix6-9a (GPT 32 段 P0-1 决定性时序)：旧证据 M=9/lastPage=9 已存在，
// 用户切到 10，put 成功、读回 QUERY_ERROR，取消与关闭都失败，立即重启——
// fix5 时 preserve=true 会拦住新标记不写，重启后首次迁移可能再映射 10；
// fix6 双保护：mig2prev=9（旧证据已复制）+ mig2take=10（新标记已写下），
// boot2 经 mig2take 接管，10 保留。
MockPrefs p; p.begin("gauge");
p.seed("lastPage", 9); p.seed("pageVer", 2);
p.failPutKeys = {"mig2cancel", "pageVer"}; // 首次保存：取消与关闭写失败
storeSavePageMirror(p, 9); // 首次保存：标记 mig2take=9 已验证一致
CHECK(p.stored("mig2take", 0xFF) == 9, "fix6-9a: 首次保存后接管标记 mig2take=9 已落盘");
CHECK(p.getUChar("lastPage", 0xFF) == 9, "fix6-9a: 首次保存后 NVS lastPage=9");
p.failGetUCharStatusKey = "lastPage"; // 第二次保存：读回 QUERY_ERROR
storeSavePageMirror(p, 10); // 用户切到 10：put 成功、读回失败、取消+关闭失败
CHECK(p.getUChar("lastPage", 0xFF) == 10, "fix6-9a: put 成功读回失败时用户换页仍落盘");
CHECK(p.stored("mig2prev", 0xFF) == 9, "fix6-9a: 读回失败时旧证据已复制到 mig2prev=9 (fix6 双槽保护)");
CHECK(p.stored("mig2take", 0xFF) == 10, "fix6-9a: 读回失败时新标记 mig2take=10 已写下（不再保留过期页号）");
CHECK(p.getUChar("pageVer", 0xFF) == 2, "fix6-9a: 取消+关闭写失败时 pageVer 保持 2");
p.failGetUCharStatusKey = ""; p.failPutKeys.clear();
BeginResult r2 = storeBeginMirror(p); // boot2：mig2take=10==lastPage，接管，只升版
CHECK(p.getUChar("lastPage", 0xFF) == 10, "fix6-9a: boot2 用户新选择 10 保留（不再被再映射）");
CHECK(p.getUChar("pageVer", 0xFF) == 3, "fix6-9a: boot2 pageVer=3 迁移关闭");
CHECK(p.stored("mig2take", 0xFF) == 0xFF, "fix6-9a: boot2 mig2take 已清理");
CHECK(p.stored("mig2prev", 0xFF) == 0xFF, "fix6-9a: boot2 mig2prev 已清理");
CHECK(r2.migrated, "fix6-9a: boot2 migrated=true");
}
{
// fix6-9b (GPT 32 段 P0-2 用例 2)：put 成功、读回 NOT_FOUND（与 QUERY_ERROR
// 区分），取消与关闭都失败，立即重启——双保护：mig2prev=9 + mig2take=10。
MockPrefs p; p.begin("gauge");
p.seed("lastPage", 9); p.seed("pageVer", 2);
p.failPutKeys = {"mig2cancel", "pageVer"};
storeSavePageMirror(p, 9); // 首次保存：标记 mig2take=9 已验证一致
p.failGetNotFoundKey = "lastPage"; // 第二次保存：读回称键不存在
storeSavePageMirror(p, 10);
CHECK(p.getUChar("lastPage", 0xFF) == 10, "fix6-9b: put 成功读回 NOT_FOUND 时用户换页仍落盘");
CHECK(p.stored("mig2prev", 0xFF) == 9, "fix6-9b: 读回 NOT_FOUND 时旧证据已复制到 mig2prev=9");
CHECK(p.stored("mig2take", 0xFF) == 10, "fix6-9b: 读回 NOT_FOUND 时新标记 mig2take=10 已写下");
CHECK(p.getUChar("pageVer", 0xFF) == 2, "fix6-9b: 取消+关闭写失败时 pageVer 保持 2");
p.failGetNotFoundKey = ""; p.failPutKeys.clear();
BeginResult r2 = storeBeginMirror(p); // boot2：mig2take=10==lastPage，接管
CHECK(p.getUChar("lastPage", 0xFF) == 10, "fix6-9b: boot2 用户新选择 10 保留");
CHECK(p.getUChar("pageVer", 0xFF) == 3, "fix6-9b: boot2 pageVer=3 迁移关闭");
CHECK(r2.migrated, "fix6-9b: boot2 migrated=true");
}
{
// fix6-9c (GPT 32 段 P0-2 用例 3 + §3 表第 3 行)：put 失败、读回
// QUERY_ERROR，取消与关闭都失败，立即重启——页未落盘，旧证据不得被
// 无依据摧毁：mig2prev=9 + mig2take=10 双写下，boot2 经 mig2prev 接管，
// 旧选择 9 保留。
MockPrefs p; p.begin("gauge");
p.seed("lastPage", 9); p.seed("pageVer", 2);
p.failPutKeys = {"mig2cancel", "pageVer"};
storeSavePageMirror(p, 9); // 首次保存：标记 mig2take=9 已验证一致
p.failPutKeys.clear();
p.failPutKey = "lastPage"; // 第二次保存：页写失败
p.failGetUCharStatusKey = "lastPage"; // 且读回无法确认
p.failPutKeys = {"mig2cancel", "pageVer"}; // 取消与关闭写失败
storeSavePageMirror(p, 10);
CHECK(p.getUChar("lastPage", 0xFF) == 9, "fix6-9c: 页写失败时 NVS lastPage 仍为旧值 9");
CHECK(p.stored("mig2prev", 0xFF) == 9, "fix6-9c: 不确定保存时旧证据已复制到 mig2prev=9");
CHECK(p.stored("mig2take", 0xFF) == 10, "fix6-9c: 不确定保存时新标记 mig2take=10 已写下");
CHECK(p.getUChar("pageVer", 0xFF) == 2, "fix6-9c: 取消+关闭写失败时 pageVer 保持 2");
p.failPutKey = ""; p.failGetUCharStatusKey = ""; p.failPutKeys.clear();
BeginResult r2 = storeBeginMirror(p); // boot2：mig2prev=9==lastPage，接管
CHECK(p.getUChar("lastPage", 0xFF) == 9, "fix6-9c: boot2 旧用户选择 9 保留（不被迁成 10）");
CHECK(p.getUChar("pageVer", 0xFF) == 3, "fix6-9c: boot2 pageVer=3 迁移关闭");
CHECK(r2.migrated, "fix6-9c: boot2 migrated=true");
}
{
// fix6-9d (GPT 32 段 P0-2 用例 4)：put 失败但实际值已落盘（liePutKey），
// 读回 QUERY_ERROR，取消与关闭都失败，立即重启——putRes 与实际 NVS 状态
// 可以不一致，代码不得把 putRes==0 固定解释成“完全没写进去”。
MockPrefs p; p.begin("gauge");
p.seed("lastPage", 9); p.seed("pageVer", 2);
p.failPutKeys = {"mig2cancel", "pageVer"};
storeSavePageMirror(p, 9); // 首次保存：标记 mig2take=9 已验证一致
p.failPutKeys.clear();
p.liePutKey = "lastPage"; // 第二次保存：put 报失败但值实际落盘
p.failGetUCharStatusKey = "lastPage"; // 且读回无法确认
p.failPutKeys = {"mig2cancel", "pageVer"}; // 取消与关闭写失败
storeSavePageMirror(p, 10);
CHECK(p.getUChar("lastPage", 0xFF) == 10, "fix6-9d: put 报失败但值已落盘时 NVS lastPage=10");
CHECK(p.stored("mig2prev", 0xFF) == 9, "fix6-9d: 旧证据已复制到 mig2prev=9");
CHECK(p.stored("mig2take", 0xFF) == 10, "fix6-9d: 新标记 mig2take=10 已写下");
CHECK(p.getUChar("pageVer", 0xFF) == 2, "fix6-9d: 取消+关闭写失败时 pageVer 保持 2");
p.liePutKey = ""; p.failGetUCharStatusKey = ""; p.failPutKeys.clear();
BeginResult r2 = storeBeginMirror(p); // boot2：mig2take=10==lastPage，接管
CHECK(p.getUChar("lastPage", 0xFF) == 10, "fix6-9d: boot2 用户新选择 10 保留");
CHECK(p.getUChar("pageVer", 0xFF) == 3, "fix6-9d: boot2 pageVer=3 迁移关闭");
CHECK(r2.migrated, "fix6-9d: boot2 migrated=true");
}
{
// fix6-9e (GPT 32 段 P0-2 用例 5 + §3 表第 4 行)：mig2take 预读
// QUERY_ERROR，lastPage 写成功但读回异常，取消与关闭都失败——旧标记存在
// 性未知，无法复制、无法证明无物可摧毁，不覆写 mig2take（仍尝试关闭）；
// 关闭也失败时，重启后旧标记与新页不一致，首次路径重跑（诚实钉死的残留，
// 见 fix6 报告 §5；须预读失败 + 读回失败 + 取消失败 + 关闭失败四重叠加）。
MockPrefs p; p.begin("gauge");
p.seed("lastPage", 9); p.seed("pageVer", 2);
p.failPutKeys = {"mig2cancel", "pageVer"};
storeSavePageMirror(p, 9); // 首次保存：标记 mig2take=9 已验证一致
p.failPutKeys.clear();
p.failGetUCharStatusKeys = {"mig2take", "lastPage"}; // 预读与读回同时失败
p.failPutKeys = {"mig2cancel", "pageVer"}; // 取消与关闭写失败
storeSavePageMirror(p, 10);
CHECK(p.getUChar("lastPage", 0xFF) == 10, "fix6-9e: 旧标记读不到时用户换页仍落盘");
CHECK(p.stored("mig2take", 0xFF) == 9, "fix6-9e: 旧标记读不到时不覆写 mig2take（仍为 9，未被无依据摧毁）");
CHECK(p.stored("mig2prev", 0xFF) == 0xFF, "fix6-9e: 旧标记读不到时不写 mig2prev（无值可复制）");
CHECK(p.getUChar("pageVer", 0xFF) == 2, "fix6-9e: 取消+关闭写失败时 pageVer 保持 2");
p.failGetUCharStatusKeys.clear(); p.failPutKeys.clear();
BeginResult r2 = storeBeginMirror(p); // boot2：无匹配证据，首次路径重跑（残留）
CHECK(p.getUChar("lastPage", 0xFF) == 11, "fix6-9e: 四重叠加时 boot2 首次路径重跑（残留：10 被再映射为 11）");
CHECK(p.getUChar("pageVer", 0xFF) == 3, "fix6-9e: boot2 pageVer=3 迁移关闭");
CHECK(r2.migrated, "fix6-9e: boot2 migrated=true");
}
{
// fix6-9f（新的残留窗口，钉死边界，诚实记录不标为通过）：GPT 32 段决定
// 性时序 + 复制写失败 + 取消失败 + 关闭失败——旧证据无法复制到第二槽，
// 新标记不得覆写旧标记，重启后首次路径重跑。须读回异常 + 复制写失败 +
// 取消失败 + 关闭失败（+ mig2src 不存在）多重叠加；单点、双点、三点故障
// 均不能到达此处（9a/9c/9d/9i 已证）。
MockPrefs p; p.begin("gauge");
p.seed("lastPage", 9); p.seed("pageVer", 2);
p.failPutKeys = {"mig2cancel", "pageVer"};
storeSavePageMirror(p, 9); // 首次保存：标记 mig2take=9 已验证一致
p.failPutKeys.clear();
p.failGetUCharStatusKey = "lastPage"; // 第二次保存：读回 QUERY_ERROR
p.failPutKeys = {"mig2prev", "mig2cancel", "pageVer"}; // 复制+取消+关闭三写都失败
storeSavePageMirror(p, 10);
CHECK(p.getUChar("lastPage", 0xFF) == 10, "fix6-9f: 复制失败时用户换页仍落盘");
CHECK(p.stored("mig2take", 0xFF) == 9, "fix6-9f: 复制失败时不覆写旧标记 mig2take（仍为 9）");
CHECK(p.stored("mig2prev", 0xFF) == 0xFF, "fix6-9f: 复制写失败时 mig2prev 未落盘（3 次重试均失败）");
CHECK(p.getUChar("pageVer", 0xFF) == 2, "fix6-9f: 取消+关闭写失败时 pageVer 保持 2");
p.failGetUCharStatusKey = ""; p.failPutKeys.clear();
BeginResult r2 = storeBeginMirror(p); // boot2：无匹配证据，首次路径重跑（残留）
CHECK(p.getUChar("lastPage", 0xFF) == 11, "fix6-9f: 多重叠加时 boot2 首次路径重跑（残留：10 被再映射为 11）");
CHECK(p.getUChar("pageVer", 0xFF) == 3, "fix6-9f: boot2 pageVer=3 迁移关闭");
CHECK(r2.migrated, "fix6-9f: boot2 migrated=true");
}
{
// fix6-9g：复制成功但新标记写失败（3 次重试均失败）+ 取消与关闭失败。
// 块 1：页写失败（页未落盘）——旧页由 mig2prev 保护，boot2 接管保留 9。
MockPrefs p; p.begin("gauge");
p.seed("lastPage", 9); p.seed("pageVer", 2);
p.failPutKeys = {"mig2cancel", "pageVer"};
storeSavePageMirror(p, 9); // 首次保存：标记 mig2take=9 已验证一致
p.failPutKeys.clear();
p.failPutKey = "lastPage"; // 第二次保存：页写失败
p.failGetUCharStatusKey = "lastPage"; // 且读回无法确认
p.failPutKeys = {"mig2take", "mig2cancel", "pageVer"}; // 新标记+取消+关闭三写都失败
storeSavePageMirror(p, 10);
CHECK(p.getUChar("lastPage", 0xFF) == 9, "fix6-9g: 页写失败时 NVS lastPage 仍为旧值 9");
CHECK(p.stored("mig2prev", 0xFF) == 9, "fix6-9g: 新标记写失败时旧证据已复制到 mig2prev=9");
CHECK(p.stored("mig2take", 0xFF) == 9, "fix6-9g: 新标记写失败时 mig2take 仍为旧值 9（3 次重试均失败）");
CHECK(p.getUChar("pageVer", 0xFF) == 2, "fix6-9g: 取消+关闭写失败时 pageVer 保持 2");
p.failPutKey = ""; p.failGetUCharStatusKey = ""; p.failPutKeys.clear();
BeginResult r2 = storeBeginMirror(p); // boot2：mig2prev=9==lastPage，接管
CHECK(p.getUChar("lastPage", 0xFF) == 9, "fix6-9g: boot2 旧用户选择 9 保留（第二槽保护）");
CHECK(p.getUChar("pageVer", 0xFF) == 3, "fix6-9g: boot2 pageVer=3 迁移关闭");
CHECK(r2.migrated, "fix6-9g: boot2 migrated=true");
}
{
// 块 2：页写成功（页已落盘）——新标记写失败，旧证据在第二槽但与新页
// 不一致，boot2 无匹配证据，首次路径重跑（残留，见 fix6 报告 §5；与
// fix5-8j 同阶：新标记写失败 + 取消 + 关闭 + mig2src 不存在）。
MockPrefs p; p.begin("gauge");
p.seed("lastPage", 9); p.seed("pageVer", 2);
p.failPutKeys = {"mig2cancel", "pageVer"};
storeSavePageMirror(p, 9); // 首次保存：标记 mig2take=9 已验证一致
p.failPutKeys.clear();
p.failGetUCharStatusKey = "lastPage"; // 第二次保存：读回 QUERY_ERROR
p.failPutKeys = {"mig2take", "mig2cancel", "pageVer"}; // 新标记+取消+关闭三写都失败
storeSavePageMirror(p, 10);
CHECK(p.getUChar("lastPage", 0xFF) == 10, "fix6-9g: 页写成功时 NVS lastPage=10");
CHECK(p.stored("mig2prev", 0xFF) == 9, "fix6-9g: 新标记写失败时旧证据已复制到 mig2prev=9");
CHECK(p.stored("mig2take", 0xFF) == 9, "fix6-9g: 新标记写失败时 mig2take 仍为旧值 9");
CHECK(p.getUChar("pageVer", 0xFF) == 2, "fix6-9g: 取消+关闭写失败时 pageVer 保持 2");
p.failGetUCharStatusKey = ""; p.failPutKeys.clear();
BeginResult r2 = storeBeginMirror(p); // boot2：无匹配证据，首次路径重跑（残留）
CHECK(p.getUChar("lastPage", 0xFF) == 11, "fix6-9g: 多重叠加时 boot2 首次路径重跑（残留：10 被再映射为 11）");
CHECK(p.getUChar("pageVer", 0xFF) == 3, "fix6-9g: boot2 pageVer=3 迁移关闭");
CHECK(r2.migrated, "fix6-9g: boot2 migrated=true");
}
{
// fix6-9h：启动时 mig2prev 直接作为接管证据。块 1：mig2prev==cur 时接管，
// 不迁移；块 2（反例）：mig2prev 与 cur 不一致时忽略，首次路径正常迁移。
MockPrefs p; p.begin("gauge");
p.seed("lastPage", 9); p.seed("pageVer", 2);
p.seed("mig2prev", 9); // 只有第二槽证据，无 mig2take、无 mig2src
BeginResult r1 = storeBeginMirror(p);
CHECK(r1.ramPage == 9, "fix6-9h: mig2prev==cur 时 RAM 保持 9（不迁移）");
CHECK(p.getUChar("lastPage", 0xFF) == 9, "fix6-9h: mig2prev==cur 时 NVS lastPage 保持 9");
CHECK(p.getUChar("pageVer", 0xFF) == 3, "fix6-9h: mig2prev==cur 时只升 pageVer 关迁移");
CHECK(p.stored("mig2prev", 0xFF) == 0xFF, "fix6-9h: 接管成功后 mig2prev 已清理");
CHECK(r1.migrated, "fix6-9h: mig2prev==cur 时 migrated=true");
}
{
MockPrefs p; p.begin("gauge");
p.seed("lastPage", 9); p.seed("pageVer", 2);
p.seed("mig2prev", 7); // 第二槽证据与当前页不一致：必须被忽略（无假阳性）
BeginResult r1 = storeBeginMirror(p);
CHECK(r1.ramPage == 10, "fix6-9h: mig2prev 不一致时 RAM=10（首次路径正常迁移）");
CHECK(p.getUChar("lastPage", 0xFF) == 10, "fix6-9h: mig2prev 不一致时 NVS lastPage=10");
CHECK(p.getUChar("pageVer", 0xFF) == 3, "fix6-9h: mig2prev 不一致时 pageVer=3 迁移关闭");
CHECK(r1.migrated, "fix6-9h: mig2prev 不一致时 migrated=true");
}
{
// fix6-9i：复制写首次失败、重试成功——第二槽写重试可恢复单次瞬时写失败。
MockPrefs p; p.begin("gauge");
p.seed("lastPage", 9); p.seed("pageVer", 2);
p.failPutKeys = {"mig2cancel", "pageVer"};
storeSavePageMirror(p, 9); // 首次保存：标记 mig2take=9 已验证一致
p.failPutKeys.clear();
p.failPutKeyOnce = "mig2prev"; // 复制首次写失败，之后恢复正常
p.failGetUCharStatusKey = "lastPage"; // 第二次保存：读回 QUERY_ERROR
p.failPutKeys = {"mig2cancel", "pageVer"}; // 取消与关闭写失败：保护只靠双槽
storeSavePageMirror(p, 10);
CHECK(p.getUChar("lastPage", 0xFF) == 10, "fix6-9i: 复制重试时用户换页仍落盘");
CHECK(p.stored("mig2prev", 0xFF) == 9, "fix6-9i: 复制首次写失败、重试后 mig2prev=9 已落盘");
CHECK(p.stored("mig2take", 0xFF) == 10, "fix6-9i: 复制成功后新标记 mig2take=10 已写下");
CHECK(p.getUChar("pageVer", 0xFF) == 2, "fix6-9i: 取消+关闭写失败时 pageVer 保持 2");
p.failGetUCharStatusKey = ""; p.failPutKeys.clear();
BeginResult r2 = storeBeginMirror(p); // boot2：mig2take=10==lastPage，接管
CHECK(p.getUChar("lastPage", 0xFF) == 10, "fix6-9i: boot2 用户新选择 10 保留");
CHECK(p.getUChar("pageVer", 0xFF) == 3, "fix6-9i: boot2 pageVer=3 迁移关闭");
CHECK(r2.migrated, "fix6-9i: boot2 migrated=true");
}
{
// fix6-9j：已确认落盘时直接写新标记，不复制旧证据（旧证据已无意义），
// mig2prev 保持缺失。
MockPrefs p; p.begin("gauge");
p.seed("lastPage", 9); p.seed("pageVer", 2);
p.failPutKeys = {"mig2cancel", "pageVer"};
storeSavePageMirror(p, 9); // 首次保存：标记 mig2take=9 已验证一致
// 第二次保存仍让取消与关闭写失败（否则关闭成功会清掉标记，无法观测新标记值）。
storeSavePageMirror(p, 10); // 干净保存：读回确认新页
CHECK(p.getUChar("lastPage", 0xFF) == 10, "fix6-9j: 已确认保存时 NVS lastPage=10");
CHECK(p.stored("mig2take", 0xFF) == 10, "fix6-9j: 已确认保存时新标记 mig2take=10 已写下");
CHECK(p.stored("mig2prev", 0xFF) == 0xFF, "fix6-9j: 已确认保存时不写 mig2prev（旧证据已无意义）");
CHECK(p.getUChar("pageVer", 0xFF) == 2, "fix6-9j: 取消+关闭写失败时 pageVer 保持 2");
p.failPutKeys.clear();
BeginResult r2 = storeBeginMirror(p); // boot2：mig2take=10==lastPage，接管
CHECK(p.getUChar("lastPage", 0xFF) == 10, "fix6-9j: boot2 用户新选择 10 保留");
CHECK(p.getUChar("pageVer", 0xFF) == 3, "fix6-9j: boot2 pageVer=3 迁移关闭");
CHECK(r2.migrated, "fix6-9j: boot2 migrated=true");
}
{
// fix6-9k：页写确定失败时什么都不动——旧证据原样保留，不写新标记，
// 不写第二槽，不关闭。
MockPrefs p; p.begin("gauge");
p.seed("lastPage", 9); p.seed("pageVer", 2);
p.failPutKeys = {"mig2cancel", "pageVer"};
storeSavePageMirror(p, 9); // 首次保存：标记 mig2take=9 已验证一致
p.failPutKeys.clear();
p.failPutKey = "lastPage"; // 第二次保存：页写确定失败（读回确认旧值）
storeSavePageMirror(p, 10);
CHECK(p.getUChar("lastPage", 0xFF) == 9, "fix6-9k: 页写确定失败时 NVS 保持旧值 9");
CHECK(p.stored("mig2take", 0xFF) == 9, "fix6-9k: 页写确定失败时接管标记 untouched（仍为 9）");
CHECK(p.stored("mig2prev", 0xFF) == 0xFF, "fix6-9k: 页写确定失败时不写 mig2prev");
CHECK(p.stored("mig2cancel", 0xFF) == 0xFF, "fix6-9k: 页写确定失败时不写取消标记");
CHECK(p.getUChar("pageVer", 0xFF) == 2, "fix6-9k: 页写确定失败时 pageVer 保持 2");
p.failPutKey = "";
BeginResult r2 = storeBeginMirror(p); // boot2：mig2take=9==lastPage，接管
CHECK(p.getUChar("lastPage", 0xFF) == 9, "fix6-9k: boot2 旧用户选择保留");
CHECK(p.getUChar("pageVer", 0xFF) == 3, "fix6-9k: boot2 pageVer=3 迁移关闭");
CHECK(r2.migrated, "fix6-9k: boot2 migrated=true");
}
{
// fix6-9l：旧标记预读 QUERY_ERROR + 页写不确定 + 取消与关闭都失败。
// 块 1：页未落盘（put 失败，无说谎）——旧标记未被摧毁，boot2 经旧标记接管，
// 旧选择保留。块 2：页实际已落盘（put 报失败但值已落盘）——旧标记与新页
// 不一致且无第二槽，boot2 首次路径重跑（残留，见 fix6 报告 §5；须预读
// 失败 + 说谎写 + 取消失败 + 关闭失败四重叠加）。
MockPrefs p; p.begin("gauge");
p.seed("lastPage", 9); p.seed("pageVer", 2);
p.failPutKeys = {"mig2cancel", "pageVer"};
storeSavePageMirror(p, 9); // 首次保存：标记 mig2take=9 已验证一致
p.failPutKeys.clear();
p.failGetUCharStatusKeys = {"mig2take", "lastPage"}; // 预读与读回同时失败
p.failPutKey = "lastPage"; // 页写失败（无说谎）
p.failPutKeys = {"mig2cancel", "pageVer"}; // 取消与关闭写失败
storeSavePageMirror(p, 10);
CHECK(p.getUChar("lastPage", 0xFF) == 9, "fix6-9l: 旧标记读不到且页写失败时 NVS 保持旧值 9");
CHECK(p.stored("mig2take", 0xFF) == 9, "fix6-9l: 旧标记读不到时不覆写 mig2take（仍为 9）");
CHECK(p.stored("mig2prev", 0xFF) == 0xFF, "fix6-9l: 旧标记读不到时不写 mig2prev");
CHECK(p.getUChar("pageVer", 0xFF) == 2, "fix6-9l: 取消+关闭写失败时 pageVer 保持 2");
p.failGetUCharStatusKeys.clear(); p.failPutKey = ""; p.failPutKeys.clear();
BeginResult r2 = storeBeginMirror(p); // boot2：mig2take=9==lastPage，接管
CHECK(p.getUChar("lastPage", 0xFF) == 9, "fix6-9l: boot2 旧用户选择 9 保留");
CHECK(p.getUChar("pageVer", 0xFF) == 3, "fix6-9l: boot2 pageVer=3 迁移关闭");
CHECK(r2.migrated, "fix6-9l: boot2 migrated=true");
}
{
MockPrefs p; p.begin("gauge");
p.seed("lastPage", 9); p.seed("pageVer", 2);
p.failPutKeys = {"mig2cancel", "pageVer"};
storeSavePageMirror(p, 9); // 首次保存：标记 mig2take=9 已验证一致
p.failPutKeys.clear();
p.failGetUCharStatusKeys = {"mig2take", "lastPage"}; // 预读与读回同时失败
p.liePutKey = "lastPage"; // 页写报失败但值实际已落盘
p.failPutKeys = {"mig2cancel", "pageVer"}; // 取消与关闭写失败
storeSavePageMirror(p, 10);
CHECK(p.getUChar("lastPage", 0xFF) == 10, "fix6-9l: 说谎写时 NVS lastPage=10（值已落盘）");
CHECK(p.stored("mig2take", 0xFF) == 9, "fix6-9l: 说谎写时旧标记仍为 9（未被无依据摧毁）");
CHECK(p.stored("mig2prev", 0xFF) == 0xFF, "fix6-9l: 说谎写时 mig2prev 未写（旧标记读不到，无法复制）");
CHECK(p.getUChar("pageVer", 0xFF) == 2, "fix6-9l: 取消+关闭写失败时 pageVer 保持 2");
p.failGetUCharStatusKeys.clear(); p.liePutKey = ""; p.failPutKeys.clear();
BeginResult r2 = storeBeginMirror(p); // boot2：无匹配证据，首次路径重跑（残留）
CHECK(p.getUChar("lastPage", 0xFF) == 11, "fix6-9l: 四重叠加时 boot2 首次路径重跑（残留：10 被再映射为 11）");
CHECK(p.getUChar("pageVer", 0xFF) == 3, "fix6-9l: boot2 pageVer=3 迁移关闭");
CHECK(r2.migrated, "fix6-9l: boot2 migrated=true");
}
{
// fix6-9m：启动时 mig2prev 读值失败——整轮跳过，不猜、不写、不迁移；
// 读值恢复后下次启动经 mig2prev 接管。
MockPrefs p; p.begin("gauge");
p.seed("lastPage", 9); p.seed("pageVer", 2);
p.seed("mig2prev", 9);
p.failGetUCharStatusKey = "mig2prev"; // mig2prev 读值失败
BeginResult r1 = storeBeginMirror(p);
CHECK(r1.ramPage == 9, "fix6-9m: mig2prev 读值失败时 RAM 保持 9（不迁移）");
CHECK(p.getUChar("lastPage", 0xFF) == 9, "fix6-9m: mig2prev 读值失败时 NVS lastPage 保持 9");
CHECK(p.getUChar("pageVer", 0xFF) == 2, "fix6-9m: mig2prev 读值失败时 pageVer 保持 2");
CHECK(!r1.migrated, "fix6-9m: mig2prev 读值失败时 migrated=false");
p.failGetUCharStatusKey = "";
BeginResult r2 = storeBeginMirror(p); // boot2：mig2prev=9==lastPage，接管
CHECK(p.getUChar("lastPage", 0xFF) == 9, "fix6-9m: boot2 用户选择保留");
CHECK(p.getUChar("pageVer", 0xFF) == 3, "fix6-9m: boot2 pageVer=3 迁移关闭");
CHECK(r2.migrated, "fix6-9m: boot2 migrated=true");
}
{
// fix6-9n：清理完整性——迁移关闭时五标记全部清掉。块 1：取消路径成功后
// mig2src/mig2done/mig2cancel/mig2take/mig2prev 全清；块 2：0–8 不变分支
// 成功后 mig2take/mig2prev 全清。
MockPrefs p; p.begin("gauge");
p.seed("lastPage", 9); p.seed("pageVer", 2);
p.seed("mig2src", 9); p.seed("mig2done", 1); p.seed("mig2cancel", 1);
p.seed("mig2take", 9); p.seed("mig2prev", 9);
BeginResult r1 = storeBeginMirror(p); // boot1：取消路径，只升版
CHECK(p.getUChar("lastPage", 0xFF) == 9, "fix6-9n: 取消路径时 NVS lastPage 保持 9");
CHECK(p.getUChar("pageVer", 0xFF) == 3, "fix6-9n: 取消路径时 pageVer=3 迁移关闭");
CHECK(p.stored("mig2src", 0xFF) == 0xFF, "fix6-9n: 取消路径成功后 mig2src 已清理");
CHECK(p.stored("mig2done", 0xFF) == 0xFF, "fix6-9n: 取消路径成功后 mig2done 已清理");
CHECK(p.stored("mig2cancel", 0xFF) == 0xFF, "fix6-9n: 取消路径成功后 mig2cancel 已清理");
CHECK(p.stored("mig2take", 0xFF) == 0xFF, "fix6-9n: 取消路径成功后 mig2take 已清理");
CHECK(p.stored("mig2prev", 0xFF) == 0xFF, "fix6-9n: 取消路径成功后 mig2prev 已清理");
CHECK(r1.migrated, "fix6-9n: 取消路径时 migrated=true");
}
{
MockPrefs p; p.begin("gauge");
p.seed("lastPage", 5); p.seed("pageVer", 2);
p.seed("mig2take", 9); p.seed("mig2prev", 9); // 陈旧残留标记（与当前页不一致）
BeginResult r1 = storeBeginMirror(p); // boot1：0–8 不变，只升版
CHECK(p.getUChar("lastPage", 0xFF) == 5, "fix6-9n: 0–8 不变时 NVS lastPage 保持 5");
CHECK(p.getUChar("pageVer", 0xFF) == 3, "fix6-9n: 0–8 不变时 pageVer=3 迁移关闭");
CHECK(p.stored("mig2take", 0xFF) == 0xFF, "fix6-9n: 0–8 不变分支成功后 mig2take 已清理");
CHECK(p.stored("mig2prev", 0xFF) == 0xFF, "fix6-9n: 0–8 不变分支成功后 mig2prev 已清理");
CHECK(r1.migrated, "fix6-9n: 0–8 不变时 migrated=true");
}

printf("test_nvs_fix: %d pass, %d fail\n", g_pass, g_fail);
return g_fail? 1: 0;
}

// ============================================================
// 覆盖边界（主机测试确认，不夸大）：
// - 已证：F1/F3/N1/N2 的分支逻辑（镜像实现 + 真实源码文本断言防漂移）；
// MockPrefs 的返回值语义逐项对照 preferences_compat.cc 源码确认
// （begin->bool；putUChar 成功 1/失败 0；getUChar 缺键返默认值）。
// - 未证（须台架/实车）：真实 NVS 分区损坏、nvs_commit 失败、断电恰在
// 两写之间等硬件故障下 putUChar 的实际返回值与读回表现；F1/F3 在
// 真实板上的 NVS 落盘时序；begin() 在真实 NVS 分区损坏时的返回值。
// 这些仍标【尚未硬件验证】，不因主机测试通过而改标。
// ============================================================

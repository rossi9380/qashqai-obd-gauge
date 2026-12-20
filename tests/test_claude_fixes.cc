// ============================================================
// Claude 补丁集主机测试 (H1/H2/H3/H4/H5/M1/M2/M3/M4 + L 小项)
// 测：H5 报警冷却初值/电压 3 秒去抖/故障码基线（镜像逻辑）、备忘换行
// 清洗（镜像）、DTC 300ms 窗口切片后按键不丢（镜像时序模拟：旧单次
// 等待会丢、新 5ms 切片 + 片间轮询不丢）、以及各补丁在真实源码中的
// 落点断言（防漂移，与 test_nvs_fix.cc 同款做法：镜像逻辑 + 源码文本）。
// 说明：gauge 源码是 IDF 耦合的，不能直接在主机编；逻辑部分按固件同款
// 实现镜像，源码部分直接读真实文件断言。覆盖边界见文件末尾注释。
// 用法：g++ -std=c++17 test_claude_fixes.cc -o test_claude_fixes
//./test_claude_fixes [gauge 源码目录，默认../main/boards/es3n28p-gauge/gauge]
// （第 2 个可选参数：板目录，默认../main/boards/es3n28p-gauge）
// ============================================================
#include <cstdio>
#include <cstdint>
#include <cstring>
#include <fstream>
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
static std::string flatWs(const std::string& s) {
std::string o;
for (char c: s) if (c!= ' ' && c!= '\t' && c!= '\n' && c!= '\r') o.push_back(c);
return o;
}
static bool containsFlat(const std::string& hay, const std::string& needle) {
return flatWs(hay).find(flatWs(needle))!= std::string::npos;
}

// ================= 镜像 1：H5 报警逻辑（与 gauge_bridge.cc CheckAlarms 同款） =================
struct AlarmMirror {
uint32_t lastAlarmMs_[3] = {0, 0, 0};
bool alarmFired_[3] = {false, false, false};
bool dtcBaselineSet_ = false;
uint32_t voltBadSinceMs_ = 0;
uint8_t lastDtcCount_ = 0;
int fired[3] = {0, 0, 0}; // 各 kind 触发次数
static const uint32_t kCooldownMs = 5 * 60 * 1000;
void fire(int kind, uint32_t now) {
lastAlarmMs_[kind] = now;
alarmFired_[kind] = true;
fired[kind]++;
}
// 水温报警分支
void coolantTick(bool engineOn, float coolant, uint32_t now) {
if (engineOn && coolant >= 110.0f) {
if (!alarmFired_[0] || now - lastAlarmMs_[0] >= kCooldownMs) fire(0, now);
}
}
// 电压报警分支（连续 3 秒越界才报）
void voltTick(float v, uint32_t now) {
bool bad = v < 12.2f || v > 15.5f;
if (!bad) voltBadSinceMs_ = 0;
else if (voltBadSinceMs_ == 0) voltBadSinceMs_ = now;
if (bad && now - voltBadSinceMs_ >= 3000 &&
(!alarmFired_[1] || now - lastAlarmMs_[1] >= kCooldownMs)) fire(1, now);
}
// 故障码分支（第一次读成功只建基线）
void dtcTick(bool readOk, uint8_t count, uint32_t now) {
if (readOk) {
if (!dtcBaselineSet_) { dtcBaselineSet_ = true; lastDtcCount_ = count;}
else if (count > lastDtcCount_ &&
(!alarmFired_[2] || now - lastAlarmMs_[2] >= kCooldownMs)) fire(2, now);
lastDtcCount_ = count;
}
}
};

// ================= 镜像 2：备忘换行清洗（与 AddMemo 同款） =================
static std::string memoSanitize(const std::string& text) {
std::string clean = text;
for (auto& ch: clean) if (ch == '\n' || ch == '\r') ch = ' ';
return clean;
}

// ================= 镜像 3：按键状态机 + DTC 窗口时序模拟 =================
// input.cpp 的 IO3 状态机镜像：按下沿记时间，松开沿按总时长判定动作。
struct BtnMirror {
bool last = true; // INPUT_PULLUP: HIGH=松开
uint32_t downMs = 0;
int shorts = 0, long1s = 0, long3s = 0;
void poll(bool pressed, uint32_t now) {
if (pressed && last) downMs = now;
if (!pressed &&!last) {
uint32_t dur = now - downMs;
if (dur >= 50 && dur < 1000) shorts++;
else if (dur >= 1000 && dur < 3000) long1s++;
else if (dur >= 3000) long3s++;
}
last =!pressed;
}
};

// 模拟一次 300ms DTC 读窗：pressStart/pressEnd 为按键按下/松开时刻（相对窗起 ms）。
// sliceMs=300 为旧实现（整窗一次等满）；sliceMs=5 为新实现（5ms 切片，片间轮询）。
// 返回该窗内短按动作数。loop 轮询间隔 2ms（gaugeTaskLoop 末 vTaskDelay 2ms）。
static int simDtcWindow(uint32_t sliceMs, uint32_t pressStart, uint32_t pressEnd) {
BtnMirror btn;
// 窗前先轮询一次（与 gaugeTaskLoop 窗前 inputTask() 对齐），建立 last=true
btn.poll(false, 0);
uint32_t t = 0;
while (t < 300) {
uint32_t slice = sliceMs;
if (t + slice > 300) slice = 300 - t;
// 片内按 1ms 步进采样按键（真实 twai_receive 返回即处理，片内也可能有帧；
// 这里只关心片边界轮询：片内不轮询，保守模拟最坏情况）
t += slice;
bool pressed = (t >= pressStart && t < pressEnd);
btn.poll(pressed, t);
}
// 窗后恢复正常 loop 轮询（2ms 间隔），把松开沿补采回来（采到松开后 +10ms）
uint32_t postEnd = pressEnd + 10;
if (postEnd < 320) postEnd = 320;
for (uint32_t tt = 300; tt <= postEnd; tt += 2) {
bool pressed = (tt >= pressStart && tt < pressEnd);
btn.poll(pressed, tt);
}
return btn.shorts;
}

// ================= 镜像 4：ISO-TP 多帧重组（与 obd.cpp obdReadDtc 首帧分支同款） =================
// 模拟固件的首帧→流控→连续帧重组：FF 解码总长、FC 编码（物理地址）、CF 序号校验、
// 100ms 停滞超时、256 字节上限、首帧内含全部载荷时无须等 CF。
struct IsoTpMirror {
  // 一帧 CAN 数据（8 字节，DLC 恒 8；最后帧可短，dlc 字段说明实际长度）
  struct Frame { uint32_t id; uint8_t dlc; uint8_t data[8]; };
  // 喂一帧，返回动作：0=继续等，1=重组完成，2=放弃（incomplete）
  // outFc：需要发流控时填 FC 帧（id+data），否则 id=0。
  // nowMs：虚拟时钟（调用方推进；停滞超时按此判断）。
  std::vector<uint8_t> buf;  // 已重组载荷
  uint16_t totalLen = 0;
  uint8_t expectSeq = 1;
  uint32_t lastCfMs = 0;
  bool started = false;  // 已见首帧
  bool done = false;
  bool failed = false;
  Frame lastFc{};

  int feedFf(const Frame& f, uint32_t nowMs) {
    if ((f.data[0] & 0xF0) != 0x10 || f.dlc < 3 || f.data[2] != 0x43) return 2;
    totalLen = (uint16_t)(((f.data[0] & 0x0F) << 8) | f.data[1]);
    if (totalLen < 2 || totalLen > 256) return 2;
    buf.clear();
    size_t firstN = totalLen < 6 ? totalLen : 6;
    for (size_t i = 0; i < firstN; i++) buf.push_back(f.data[2 + i]);
    started = true;
    lastCfMs = nowMs;
    if (buf.size() >= totalLen) { done = true; return 1; }
    // 发流控：[0x30, BlockSize=0, STmin=0]，物理地址 0x7E0+(响应 ID-0x7E8)
    lastFc = Frame{0x7E0 + (f.id - 0x7E8), 8, {0x30, 0x00, 0x00, 0, 0, 0, 0, 0}};
    expectSeq = 1;
    return 0;
  }
  int feedCf(const Frame& f, uint32_t nowMs) {
    if (!started || done || failed) return 2;
    if ((f.data[0] & 0xF0) != 0x20) return 0;  // 非连续帧：忽略，等下一帧
    uint8_t seq = f.data[0] & 0x0F;
    if (seq != expectSeq) { failed = true; return 2; }
    lastCfMs = nowMs;
    expectSeq = (uint8_t)((expectSeq + 1) & 0x0F);
    size_t n = totalLen - buf.size();
    if (n > 7) n = 7;
    if (f.dlc < 1 + n) { failed = true; return 2; }
    for (size_t i = 0; i < n; i++) buf.push_back(f.data[1 + i]);
    if (buf.size() >= totalLen) { done = true; return 1; }
    return 0;
  }
  // 停滞检查：距上一帧（首帧/CF）超过 100ms 即放弃
  bool stalled(uint32_t nowMs) const {
    return started && !done && !failed && (nowMs - lastCfMs > 100);
  }
};

int main(int argc, char** argv) {
std::string gaugeDir = argc > 1? argv[1]: "../main/boards/es3n28p-gauge/gauge";
std::string boardDir = argc > 2? argv[2]: "../main/boards/es3n28p-gauge";
std::string sensorsCpp = readFile(gaugeDir + "/sensors.cpp");
std::string obdCpp = readFile(gaugeDir + "/obd.cpp");
std::string storeCpp = readFile(gaugeDir + "/store.cpp");
std::string fontH = readFile(gaugeDir + "/font_cjk.h");
std::string bridgeCc = readFile(boardDir + "/gauge_bridge.cc");
std::string bridgeH = readFile(boardDir + "/gauge_bridge.h");
std::string wallpaperCc = readFile(boardDir + "/gauge_wallpaper.cc");
std::string displayCc = readFile(boardDir + "/gauge_display.cc");
std::string heapH = readFile(gaugeDir + "/heap_probe.h");
std::string configJson = readFile(boardDir + "/config.json");
CHECK(!sensorsCpp.empty(), "read sensors.cpp");
CHECK(!obdCpp.empty(), "read obd.cpp");
CHECK(!storeCpp.empty(), "read store.cpp");
CHECK(!fontH.empty(), "read font_cjk.h");
CHECK(!bridgeCc.empty(), "read gauge_bridge.cc");
CHECK(!bridgeH.empty(), "read gauge_bridge.h");
CHECK(!wallpaperCc.empty(), "read gauge_wallpaper.cc");
CHECK(!displayCc.empty(), "read gauge_display.cc");
CHECK(!heapH.empty(), "read heap_probe.h");
CHECK(!configJson.empty(), "read config.json");

// ---------- H5 镜像逻辑 ----------
{
AlarmMirror a;
// 开机头 5 分钟内水温报警必须立即响（旧 bug：lastAlarmMs_=0 时 now-0<5min 被吞）
a.coolantTick(true, 115.0f, 1000);
CHECK(a.fired[0] == 1, "H5: 开机 1s 水温 115 立即报警（不被冷却初值吞掉）");
a.coolantTick(true, 115.0f, 2000);
CHECK(a.fired[0] == 1, "H5: 冷却期内水温报警不重复");
a.coolantTick(true, 115.0f, 1000 + 5 * 60 * 1000);
CHECK(a.fired[0] == 2, "H5: 5 分钟冷却过后水温报警可再报");
}
{
AlarmMirror a;
// 起动瞬间电压掉到 10V、2 秒回升：不报
a.voltTick(10.0f, 1000);
a.voltTick(10.0f, 2000);
a.voltTick(13.5f, 3000);
CHECK(a.fired[1] == 0, "H5: 电压越界 2 秒即恢复，不报警");
// 持续越界 3 秒：报
a.voltTick(10.0f, 10000);
a.voltTick(10.0f, 12000);
a.voltTick(10.0f, 13000);
CHECK(a.fired[1] == 1, "H5: 电压连续越界满 3 秒报警");
// 恢复后计时清零，再次短暂越界不报
a.voltTick(13.5f, 14000);
a.voltTick(10.0f, 15000);
a.voltTick(10.0f, 16000);
a.voltTick(13.5f, 17000);
CHECK(a.fired[1] == 1, "H5: 电压恢复后 voltBadSinceMs_ 清零，短暂越界不报");
}
{
AlarmMirror a;
// 开机第一次读到 2 个旧码：只建基线，不报警
a.dtcTick(true, 2, 1000);
CHECK(a.fired[2] == 0 && a.dtcBaselineSet_ && a.lastDtcCount_ == 2,
"H5: 首次读码成功只建基线不报警");
// 码数不变：不报；新增 1 个：报
a.dtcTick(true, 2, 2000);
CHECK(a.fired[2] == 0, "H5: 码数不变不报警");
a.dtcTick(true, 3, 3000);
CHECK(a.fired[2] == 1, "H5: 新增故障码报警");
// 读失败时不碰基线（dtcReadOk=false 的轮次不更新 lastDtcCount_）
a.dtcTick(false, 0, 4000);
CHECK(a.lastDtcCount_ == 3, "H5: 读失败不改基线");
}

// ---------- 备忘换行清洗镜像 ----------
CHECK(memoSanitize("a\nb\rc") == "a b c", "L: 备忘 \\n/\\r 改空格");
CHECK(memoSanitize("无换行") == "无换行", "L: 备忘无换行原样");
{
std::string m = memoSanitize("a\n\nb");
CHECK(m.size() == 4 && m[0] == 'a' && m[1] == ' ' && m[2] == ' ' && m[3] == 'b',
"L: 备忘连续换行各改一个空格");
}

// ---------- DTC 窗口切片：按键不丢（镜像时序模拟） ----------
// 旧实现（300ms 单次等满）：按下+松开都落在窗内的短按丢失
CHECK(simDtcWindow(300, 100, 160) == 0, "L: 旧 300ms 整窗等待会丢窗内 60ms 短按（对照组）");
// 新实现（5ms 切片 + 片间轮询）：同一短按被捕获
CHECK(simDtcWindow(5, 100, 160) == 1, "L: 5ms 切片捕获窗内 60ms 短按");
CHECK(simDtcWindow(5, 0, 60) == 1, "L: 5ms 切片捕获窗首短按");
CHECK(simDtcWindow(5, 240, 299) == 1, "L: 5ms 切片捕获窗尾短按");
CHECK(simDtcWindow(5, 280, 340) == 1, "L: 5ms 切片捕获跨窗尾短按");
// 无按键时不误触发
CHECK(simDtcWindow(5, 0, 0) == 0, "L: 5ms 切片无按键不误触发");
// 抖动（<50ms）不触发
CHECK(simDtcWindow(5, 100, 130) == 0, "L: 5ms 切片 30ms 抖动不触发短按");

// ---------- 源码落点断言（防漂移） ----------
// H1
CHECK(contains(sensorsCpp, "#include <driver/gpio.h>"), "src H1: sensors.cpp 含 driver/gpio.h");
CHECK(contains(sensorsCpp, "GPIO_MODE_INPUT_OUTPUT_OD"), "src H1: 开漏模式");
CHECK(containsFlat(sensorsCpp, "owPinInit(); // H1"), "src H1: dsBegin 用 owPinInit");
CHECK(containsFlat(sensorsCpp, "gpio_get_level((gpio_num_t)DS_PIN)"), "src H1: 读位用 gpio_get_level");
CHECK(!contains(sensorsCpp, "pinMode(DS_PIN, INPUT);"), "src H1: 不再有 pinMode(DS_PIN, INPUT)");
// H2/H3
CHECK(contains(obdCpp, "g.alerts_enabled = TWAI_ALERT_BUS_OFF | TWAI_ALERT_BUS_RECOVERED;"),
"src H2: twaiStartMode 开 bus-off 告警");
// R-01（2026-12-08）：TWAI 中断改 LOWMED，Level 1 占满时不再安装失败
CHECK(contains(obdCpp, "g.intr_flags = ESP_INTR_FLAG_LOWMED;"),
"src R-01: TWAI intr_flags LOWMED (not LEVEL1-only)");
// DTC ISO-TP 多帧（2026-12-08）：首帧→流控→连续帧重组，与单帧同一份解析
CHECK(contains(obdCpp, "parseDtcPayload"), "src DTC-MF: shared parseDtcPayload exists");
CHECK(contains(obdCpp, "s_dtcReasm"), "src DTC-MF: reassembly buffer exists");
CHECK(contains(obdCpp, "fc.data[0] = 0x30;"), "src DTC-MF: FlowControl 0x30 sent");
CHECK(contains(obdCpp, "fc.identifier = 0x7E0 + (rx.identifier - 0x7E8);"),
"src DTC-MF: FC to physical address 0x7E0+(resp-0x7E8)");
CHECK(contains(obdCpp, "expectSeq"), "src DTC-MF: CF sequence check exists");
CHECK(contains(obdCpp, "lastCfMs > 100"), "src DTC-MF: 100ms CF stall timeout exists");
CHECK(!contains(obdCpp, "本阶段不做完整 ISO-TP 多帧接收"),
"src DTC-MF: stale 'no multi-frame' comment removed");
CHECK(contains(obdCpp, "twai_initiate_recovery();"), "src H2: bus-off 调 twai_initiate_recovery");
CHECK(contains(obdCpp, "kAllowBaudToggle = false"), "src H3: 默认关闭自动换波特率");
CHECK(containsFlat(obdCpp, "if (kAllowBaudToggle && !g_vd.everLinked"), "src H3: 换波特率门控 kAllowBaudToggle");
// ---------- ISO-TP 多帧重组镜像（2026-12-08 DTC 多帧实现） ----------
{
  // 3 个码：载荷 [43 03 P0300 C0300 U0100] 共 8 字节 → FF(6 字节)+1 个 CF(2 字节)
  IsoTpMirror m;
  IsoTpMirror::Frame ff{0x7E8, 8, {0x10, 0x08, 0x43, 0x03, 0x01, 0x00, 0x00, 0x00}};
  // 首帧载荷：data[2..7] = 43 03 01 00 00 00（注意：首帧只含 6 字节载荷）
  CHECK(m.feedFf(ff, 0) == 0, "ISOTP 3 codes: FF starts reassembly (needs CF)");
  CHECK(m.totalLen == 8, "ISOTP 3 codes: totalLen==8");
  CHECK(m.lastFc.id == 0x7E0 && m.lastFc.data[0] == 0x30 && m.lastFc.data[1] == 0x00 &&
        m.lastFc.data[2] == 0x00, "ISOTP 3 codes: FC is [30 00 00] to 0x7E0 (physical)");
  CHECK(m.buf.size() == 6, "ISOTP 3 codes: FF contributes 6 payload bytes");
  IsoTpMirror::Frame cf{0x7E8, 8, {0x21, 0x00, 0x00, 0, 0, 0, 0, 0}};
  CHECK(m.feedCf(cf, 10) == 1 && m.done, "ISOTP 3 codes: CF seq 1 completes reassembly");
  CHECK(m.buf == std::vector<uint8_t>({0x43, 0x03, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00}),
        "ISOTP 3 codes: reassembled payload == [43 03 01 00 00 00 00 00]");
}
{
  // 6 个码：载荷 14 字节 → FF(6)+CF1(7)+CF2(1)；序号 1→2
  IsoTpMirror m;
  IsoTpMirror::Frame ff{0x7E9, 8, {0x10, 0x0E, 0x43, 0x06, 0x01, 0x02, 0x03, 0x04}};
  CHECK(m.feedFf(ff, 0) == 0, "ISOTP 6 codes: FF starts");
  CHECK(m.lastFc.id == 0x7E1, "ISOTP 6 codes: FC to 0x7E1 for responder 0x7E9 (physical)");
  IsoTpMirror::Frame cf1{0x7E9, 8, {0x21, 0x05, 0x06, 0x07, 0x08, 0x09, 0x0A, 0x0B}};
  CHECK(m.feedCf(cf1, 10) == 0 && !m.done, "ISOTP 6 codes: CF1 seq 1, not done yet");
  IsoTpMirror::Frame cf2{0x7E9, 8, {0x22, 0x0C, 0, 0, 0, 0, 0, 0}};
  CHECK(m.feedCf(cf2, 20) == 1 && m.done, "ISOTP 6 codes: CF2 seq 2 completes");
  CHECK(m.buf.size() == 14 && m.buf[0] == 0x43 && m.buf[1] == 0x06 && m.buf[13] == 0x0C,
        "ISOTP 6 codes: reassembled 14 bytes, head/tail correct");
}
{
  // 序号错：CF 序号 2 先到（期望 1）→ 放弃
  IsoTpMirror m;
  IsoTpMirror::Frame ff{0x7E8, 8, {0x10, 0x08, 0x43, 0x03, 0x01, 0x00, 0x00, 0x00}};
  CHECK(m.feedFf(ff, 0) == 0, "ISOTP seq: FF starts");
  IsoTpMirror::Frame cf{0x7E8, 8, {0x22, 0x00, 0x00, 0, 0, 0, 0, 0}};
  CHECK(m.feedCf(cf, 10) == 2 && m.failed, "ISOTP seq: wrong seq aborts reassembly");
}
{
  // 停滞：首帧后 100ms 无 CF → 放弃；99ms 不放弃
  IsoTpMirror m;
  IsoTpMirror::Frame ff{0x7E8, 8, {0x10, 0x08, 0x43, 0x03, 0x01, 0x00, 0x00, 0x00}};
  m.feedFf(ff, 0);
  CHECK(!m.stalled(99), "ISOTP stall: 99ms no stall");
  CHECK(m.stalled(101), "ISOTP stall: 101ms stalls and aborts");
}
{
  // 载荷全在首帧里（totalLen<=6）：无须等 CF、不发流控
  IsoTpMirror m;
  IsoTpMirror::Frame ff{0x7E8, 8, {0x10, 0x02, 0x43, 0x00, 0, 0, 0, 0}};
  CHECK(m.feedFf(ff, 0) == 1 && m.done, "ISOTP short: totalLen 2 completes on FF alone");
  CHECK(m.lastFc.id == 0, "ISOTP short: no FC sent when payload fits in FF");
  CHECK(m.buf == std::vector<uint8_t>({0x43, 0x00}), "ISOTP short: payload [43 00] (0 codes)");
}
{
  // 越界：totalLen 300（>256）→ 拒绝；totalLen 1（<2）→ 拒绝
  IsoTpMirror m;
  IsoTpMirror::Frame ffBig{0x7E8, 8, {0x11, 0x2C, 0x43, 0x03, 0, 0, 0, 0}};
  CHECK(m.feedFf(ffBig, 0) == 2, "ISOTP bounds: totalLen 300 rejected");
  IsoTpMirror::Frame ffSmall{0x7E8, 8, {0x10, 0x01, 0x43, 0, 0, 0, 0, 0}};
  CHECK(m.feedFf(ffSmall, 0) == 2, "ISOTP bounds: totalLen 1 rejected");
  // 非 0x43 首帧不是 DTC 多帧
  IsoTpMirror::Frame ffOther{0x7E8, 8, {0x10, 0x08, 0x62, 0x03, 0, 0, 0, 0}};
  CHECK(m.feedFf(ffOther, 0) == 2, "ISOTP bounds: non-0x43 FF is not a DTC multi-frame");
}
// H4
CHECK(contains(bridgeCc, "if (app.GetDeviceState() == kDeviceStateIdle) {"),
"src H4: Speak 只在 Idle 调 WakeWordInvoke");
CHECK(contains(bridgeCc, "安全类报警 (水温/电压) 仍须另加本地提示音"),
"src H4: Speak 注释记本地提示音仍须另加 (脚本未实现, 等用户定音源)");
CHECK(!contains(bridgeCc, "PlaySound"),
"src H4: 本地提示音未擅自实现 (等用户定音源, 不得冒充已做)");
// H5
CHECK(contains(bridgeH, "bool alarmFired_[3] = {false, false, false};"), "src H5: alarmFired_ 成员");
CHECK(contains(bridgeH, "bool dtcBaselineSet_ = false;"), "src H5: dtcBaselineSet_ 成员");
CHECK(contains(bridgeH, "uint32_t voltBadSinceMs_ = 0;"), "src H5: voltBadSinceMs_ 成员");
CHECK(contains(bridgeCc, "alarmFired_[kind] = true;"), "src H5: FireAlarm 置位 alarmFired_");
CHECK(contains(bridgeCc, "auto due = [&](int k) { return !alarmFired_[k] || now - lastAlarmMs_[k] >= kAlarmCooldownMs; };"),
"src H5: due lambda (未报过或超冷却才报)");
CHECK(contains(bridgeCc, "now - voltBadSinceMs_ >= 3000"), "src H5: 电压连续 3 秒才报");
CHECK(contains(bridgeCc, "if (!dtcBaselineSet_) {"),
"src H5: 首次读码只建基线");
CHECK(contains(bridgeCc, "dtcBaselineSet_ = true;"),
"src H5: 首次读码置基线标志");
// M1
CHECK(contains(wallpaperCc, "#include <esp_crt_bundle.h>"), "src M1: 含 esp_crt_bundle.h");
CHECK(contains(wallpaperCc, "cfg.crt_bundle_attach = esp_crt_bundle_attach;"), "src M1: https 配证书校验");
CHECK(contains(wallpaperCc, "2u * 1000u * 1000u"), "src M1: 解码尺寸上限 200 万像素");
CHECK(contains(wallpaperCc, "LittleFS.open(\"/wallpaper.tmp\", \"w\")"), "src M1: 先写临时文件");
CHECK(contains(wallpaperCc, "LittleFS.rename(\"/wallpaper.tmp\", kWallpaperPath)"), "src M1: rename 原子替换");
CHECK(contains(wallpaperCc, "xTaskCreate(wallpaperTask, \"wallpaper_dl\", 12288,"), "src M1: 壁纸任务栈 12288");
CHECK(contains(configJson, "CONFIG_MBEDTLS_CERTIFICATE_BUNDLE=y"), "src M1: config.json 开证书包");
// M2
CHECK(contains(storeCpp, "bool okCopy = true;"), "src M2: trimTriplog 检查复制写");
CHECK(containsFlat(storeCpp, "if(!okCopy){LittleFS.remove(\"/triplog_tmp.txt\");"),
"src M2: 写失败保留原日志");
CHECK(contains(storeCpp, "if (f.size() > 384 * 1024) {"), "src M2: 超 384KB 即截半");
CHECK(contains(storeCpp, "if (f.size() > 700 * 1024) {"), "src M2: 裁半失败兜底整体清空");
CHECK(!contains(storeCpp, "if (f.size() > 1024 * 1024) {"), "src M2: 不再有 1MB 清空");
// M3
CHECK(contains(bridgeCc, "s.gpsAgeMs > 5000") && contains(bridgeCc, "s.rpmAgeMs <= 15000"), "src M3+fix17: 未连 ECU 时 GPS 新鲜静止且越过熄火确认窗才放行 OTA");
// M4
CHECK(contains(heapH, "#ifndef GAUGE_HEAP_PROBE"), "src M4: heap_probe.h 有总开关");
CHECK(contains(heapH, "#define GAUGE_HEAP_PROBE 1"), "src M4: 总开关默认 1");
CHECK(contains(heapH, "#if GAUGE_HEAP_PROBE"), "src M4: 开时走真实打点");
CHECK(contains(heapH, "static inline void heapProbe(const char*) {}"), "src M4: 关时 heapProbe 为空");
// L
CHECK(contains(bridgeCc, "std::string clean = text;"), "src L: AddMemo 先拷一份");
CHECK(contains(bridgeCc, "if (ch == '\\n' || ch == '\\r') ch = ' ';"), "src L: 备忘换行改空格");
CHECK(contains(bridgeH, "void SetChatMessageOnly(const char* msg);"), "src L: SetChatMessageOnly 声明");
CHECK(contains(displayCc, "SetChatMessageOnly(content);"), "src L: SetChatMessage 用单锁接口");
CHECK(containsFlat(obdCpp, "TickType_t wait = obdWaitTicks(remain < 5 ? remain : 5);"),
"src L: obdReadDtc 5ms 切片等待");
CHECK(contains(obdCpp, "dtcOpTryBegin"), "src L: obdReadDtc 重入保护");
// GPS 缺字：字库含息与全角冒号
CHECK(contains(fontH, "{0x606F,"), "src L: 字库含息 U+606F");
CHECK(contains(fontH, "{0xFF1A,"), "src L: 字库含全角冒号 U+FF1A");
CHECK(contains(fontH, "1298"), "src L: 字库 1298 字（重跑后）");

printf("test_claude_fixes: %d pass, %d fail\n", g_pass, g_fail);
return g_fail? 1: 0;
}

// ============================================================
// 覆盖边界（主机测试确认，不夸大）：
// - 已证：H5 三分支镜像逻辑（初值/去抖/基线）、备忘清洗、DTC 切片后
// 按键时序（镜像模拟：窗内 60ms 短按在窗首/窗中/窗尾/跨窗尾均捕获，
// 抖动不误触发；旧整窗等待对照组确实丢失）、各补丁源码落点。
// - 未证（须台架/实车）：H1 开漏时序须示波器或上板验证（补丁原文即标
// 明是假设）；H2 bus-off 恢复须真实总线故障触发；H3 不发 250k 须实车
// 抓包确认；H4 云端播报须联网 + 车载小智账号；本地提示音未实现（脚本未动，等用户定音源）；
// M1 https 下载与大图拒收须联网实测；M2 须 LittleFS 写满场景实测；
// obdReadDtc 切片须台架实按验证（镜像模拟不能证明真实 twai_receive
// 的 5ms 返回延迟与 FreeRTOS 调度）；字库须实屏确认“息/：”不再是方框。
// 这些仍标，不因主机测试通过而改标。
// ============================================================

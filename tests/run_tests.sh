#!/bin/bash
# 二期主机测试运行脚本
set -e
cd "$(dirname "$0")"
BOARD="../main/boards/es3n28p-gauge"
echo "=== test_dtc_table (real dtc_table.cc) ==="
g++ -std=c++17 -I"$BOARD" test_dtc_table.cc "$BOARD/dtc_table.cc" -o test_dtc_table
./test_dtc_table
echo "=== test_pure_logic (mirrored logic) ==="
g++ -std=c++17 test_pure_logic.cc -o test_pure_logic
./test_pure_logic
echo "=== test_vb_port (V-B port: pages/migration/vb rules, reads real gauge sources) ==="
g++ -std=c++17 test_vb_port.cc -o test_vb_port
./test_vb_port "$BOARD/gauge"
echo "=== test_rpmbar (Arc/Round RPM bar 2026-12-11: frac/angle mapping, 7.0 split, delta range, invalid->empty, deadband, cache clear) ==="
g++ -std=c++17 test_rpmbar.cc -o test_rpmbar
./test_rpmbar "$BOARD/gauge"
echo "=== test_nvs_fix (GPT round 3: F1/F3/N1/N2, mirrored logic + real source checks) ==="
g++ -std=c++17 test_nvs_fix.cc -o test_nvs_fix
./test_nvs_fix "$BOARD/gauge" "$BOARD"
echo "=== test_claude_fixes (Claude patch set: H1-H5/M1-M4/L, mirrored logic + real source checks) ==="
g++ -std=c++17 test_claude_fixes.cc -o test_claude_fixes
./test_claude_fixes "$BOARD/gauge" "$BOARD"
echo "=== test_dma_shot_fix (D-01/D-02/D-05 + FBCRC/FULLFLUSH, mirrored logic + real source checks) ==="
g++ -std=c++17 test_dma_shot_fix.cc -o test_dma_shot_fix
./test_dma_shot_fix "$BOARD/gauge" "$BOARD"
echo "=== test_shot_v2_sound (SHOT v3 protocol + page beep + RPM alarm, mirrored logic + real source checks) ==="
g++ -std=c++17 test_shot_v2_sound.cc -o test_shot_v2_sound
./test_shot_v2_sound "$BOARD/gauge" "$BOARD"
echo "=== test_gps_fix (GPS no-fix still shows data: RMC-V time + GGA gpsLastMs + GSV in-view, mirrored logic + real source checks) ==="
g++ -std=c++17 test_gps_fix.cc -o test_gps_fix
./test_gps_fix "$BOARD/gauge"
echo "=== test_usb_diag (R-03 phase 1: USB CDC diag stats only, no bottom-layer change) ==="
g++ -std=c++17 test_usb_diag.cc -o test_usb_diag
./test_usb_diag "$BOARD/gauge" "$BOARD"
echo "=== test_diag_add (2026-12-11 diag-add: 41F listen+gear+raw / 454 RAW 1Hz / MIL on DTC row / six-grid time finding, mirrored logic + real source checks) ==="
g++ -std=c++17 test_diag_add.cc -o test_diag_add
./test_diag_add "$BOARD/gauge"
echo "=== test_pagedata (2026-12-11 pagedata: 9 dead slots -> 9 unconfirmed PIDs + Arc on-fill tick soften + Round v5 bright deepen, mirrored logic + real source checks) ==="
g++ -std=c++17 test_pagedata.cc -o test_pagedata
./test_pagedata "$BOARD/gauge"
echo "=== test_simple_page (PAGE_SIMPLE 2026-12-08: 2x3 grid, CJK16 labels + font6 values, transparent --) ==="
g++ -std=c++17 test_simple_page.cc -o test_simple_page
./test_simple_page "$BOARD/gauge" "$BOARD"
echo "=== test_xiaozhi_v17 (PAGE_XIAOZHI v17 dashboard 2026-12-08: 4 states, cat poses, offline stock, page 10) ==="
g++ -std=c++17 test_xiaozhi_v17.cc -o test_xiaozhi_v17
./test_xiaozhi_v17 "$BOARD/gauge" "$BOARD"
echo "=== test_uidetail (32号报告 2026-12-08: King空心刻度/Arc数字内移/Circular行填充/天气联网) ==="
g++ -std=c++17 test_uidetail.cc -o test_uidetail
./test_uidetail "$BOARD/gauge" "$BOARD"
echo "=== test_king_noecu (58号 2026-12-09: King无ECU仍显数字, obdPidValid加linked门控, 镜像判定+真实源码检查) ==="
g++ -std=c++17 test_king_noecu.cc -o test_king_noecu
./test_king_noecu "$BOARD/gauge"
echo "=== test_phase2_prep (二期准备 2026-12-10: A/B/C 组 + 聊天路径 + 自检/锁定页回归, 真 dtc_table.cc + 真实源码检查) ==="
g++ -std=c++17 -I"$BOARD" test_phase2_prep.cc "$BOARD/dtc_table.cc" -o test_phase2_prep
./test_phase2_prep "$BOARD/gauge" "$BOARD" "../docs/gpt-review-supplement/phase2-prep-backup-20261210" "../docs/gpt-review-supplement/selftest-backup-20261210" "../main/CMakeLists.txt" "../main/application.cc" "../main/ota.cc"
echo "=== test_unified_fix1 (GPT 27段第二轮补修 2026-12-10: 真扭矩新鲜度/逐PID门控/actLong3/tripConfirm清/NVS旧键/GPS单调/OTA分区, 镜像判定+真实源码检查) ==="
g++ -std=c++17 test_unified_fix1.cc -o test_unified_fix1
./test_unified_fix1 "$BOARD/gauge" "$BOARD" ".."
echo "=== test_unified_fix2 (GPT 28段补修 2026-12-10: 迁移双标记幂等源码断言/GPS完整日期校验/keyStatus三态/UDS调度仿真/扭矩派生/按键边界/DTC三重保险/driveExtTick1s计时/OTA重试语义/自检隔离保留, 镜像判定+真实源码检查) ==="
g++ -std=c++17 test_unified_fix2.cc -o test_unified_fix2
./test_unified_fix2 "$BOARD/gauge" "$BOARD" ".."
echo "=== test_unified_fix3 (GPT 29段补修 2026-12-10: O10用户切页接管源码断言/迁移标记带状态读值/powerKw删除全树扫描/inputBootTask与inputTask交接/dtcNoCodeMsg完整实现, 真实源码检查; 故障注入行为见 test_nvs_fix §7p-7u) ==="
g++ -std=c++17 test_unified_fix3.cc -o test_unified_fix3
./test_unified_fix3 "$BOARD/gauge" "$BOARD" ".."
echo "=== test_unified_fix4 (GPT 30段补修 2026-12-10: O10最后闭环源码断言/重试绝不重写lastPage/损坏取消视为接管/存页页先行+两道保护/带状态读回, 真实源码检查; 故障注入行为见 test_nvs_fix §7v-7z7) ==="
g++ -std=c++17 test_unified_fix4.cc -o test_unified_fix4
./test_unified_fix4 "$BOARD/gauge" "$BOARD" "."
echo "=== test_unified_fix5 (GPT 31段补修 2026-12-10: O10读回失败与首次迁移接管源码断言/写读回分开处理/接管关闭早退路径/独立接管标记mig2take/保留旧证据, 真实源码检查; 故障注入行为见 test_nvs_fix §8) ==="
g++ -std=c++17 test_unified_fix5.cc -o test_unified_fix5
./test_unified_fix5 "$BOARD/gauge" "$BOARD" "."
echo "=== test_unified_fix6 (GPT 32段补修 2026-12-10: O10 preserve与putRes交互源码断言/双槽证据mig2take+mig2prev/不确定保存先复制旧证据再写新标记/首次迁移两槽任一匹配即接管/清理点扩为五标记, 真实源码检查; 故障注入行为见 test_nvs_fix §9) ==="
g++ -std=c++17 test_unified_fix6.cc -o test_unified_fix6
./test_unified_fix6 "$BOARD/gauge" "$BOARD" "."
echo "=== test_newpages (2026-12-11 两新页: King 变体页第 2 页 + Arc v21 新页第 6 页, 总 14 页; 变体页七次定版: 豆包 4 表情新四档/顶栏时间+星期/6 格大字/人物放大 V1/底部实时转速数字/数字变色/表盘刻度定版, 真实字库选档 + 真实源码检查) ==="
g++ -std=c++17 -DPROGMEM= -I"$BOARD/gauge" -I"$BOARD/gfx_fonts" test_newpages.cc "$BOARD/gfx_fonts/Font16.c" "$BOARD/gfx_fonts/Font32rle.c" -o test_newpages
./test_newpages "$BOARD/gauge" "$BOARD"
echo "=== test_fix17 (2026-12-11 小修打包: GPSRAW/OTA门禁新鲜度/播报队列/壁纸上限/消息时序, 镜像+源码检查) ==="
g++ -std=c++17 test_fix17.cc -o test_fix17
./test_fix17 "$BOARD/gauge" "$BOARD" ".."
echo "=== test_font_exp (字体实验: 灰度字库/调用点, fix17 更新 9 项旧断言) ==="
g++ -std=c++17 -I"$BOARD/gauge" test_font_exp.cc -o test_font_exp
./test_font_exp "$BOARD/gauge" "$BOARD"
echo "=== test_fix21 (shutdown summary page timing + source checks) ==="
g++ -std=c++17 test_fix21.cc -o test_fix21
./test_fix21 "$BOARD/gauge" "$BOARD"
echo "=== test_fix21b (GPS/network unified clock, real clocksrc.cpp) ==="
g++ -std=c++17 -I"$BOARD/gauge" test_fix21b.cc "$BOARD/gauge/clocksrc.cpp" -o test_fix21b
./test_fix21b "$BOARD/gauge" "$BOARD"
echo "=== test_fix22 (audit fixes source checks) ==="
g++ -std=c++17 test_fix22.cc -o test_fix22
./test_fix22 "$BOARD/gauge" "$BOARD" ".."
echo "=== test_fix23 (deep sleep + weather retry) ==="
g++ -std=c++17 -I"$BOARD/gauge" test_fix23.cc -o test_fix23
./test_fix23 "$BOARD/gauge" "$BOARD"
echo "=== test_fix24 (voice prebuffer/jitter/audio priority + page override) ==="
g++ -std=c++17 test_fix24.cc -o test_fix24
./test_fix24 "../main"
echo "=== test_fix25 (GPS full-info page) ==="
g++ -std=c++17 test_fix25.cc -o test_fix25
./test_fix25 "$BOARD/gauge"
echo "=== test_fix26 (OBD schedule/font true width/clear cancel) ==="
g++ -std=c++17 -I"$BOARD/gauge" test_fix26.cc -o test_fix26
./test_fix26 "$BOARD/gauge"
echo "=== test_fix27 (beautify: units/no-data gray/color semantics/simple bright) ==="
g++ -std=c++17 test_fix27.cc -o test_fix27
./test_fix27 "$BOARD/gauge" "$BOARD"
echo "=== test_p1_01_deepsleep (engine confidence/silent wake/peripheral off) ==="
g++ -std=c++17 -I"$BOARD/gauge" test_p1_01_deepsleep.cc -o test_p1_01_deepsleep
./test_p1_01_deepsleep "$BOARD/gauge" "$BOARD"
echo "=== test_fix29c (2026-12-14 fix29 C组: IO3边沿锁存短按20ms/循环延时保底1tick/WIFISAVE帮助占位符, 镜像仿真+源码检查) ==="
g++ -std=c++17 test_fix29c.cc -o test_fix29c
./test_fix29c "$BOARD/gauge" "$BOARD"
echo "=== test_fix29a (2026-12-14 fix29 A组: GPS跳点速度/HDOP门控+候选重建锚点/轨迹600满抽稀续记, 真sensors.cpp+合成NMEA) ==="
# 真 sensors.cpp 需 Arduino/driver/config 桩头: 生成到 /tmp (不入仓),
# -I 置于 gauge 目录之前, 板目录真 Arduino.h/config.h 不参与主机编译。
FIX29A_STUB=/tmp/fix29a-stub
mkdir -p "$FIX29A_STUB/driver"
cat > "$FIX29A_STUB/Arduino.h" <<'EOF'
#pragma once
#include <cstdint>
#include <cstddef>
#include <cstring>
#include <cstdio>
#include <cstdlib>
#include <cmath>
#include <string>
#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif
#define SERIAL_8N1 0x06
extern uint32_t g_testMs;
static inline uint32_t millis() { return g_testMs; }
static inline void delay(uint32_t) {}
static inline void delayMicroseconds(uint32_t) {}
static inline void noInterrupts() {}
static inline void interrupts() {}
static inline void* ps_malloc(size_t n) { return malloc(n); }
struct TestSerial {
  std::string in;
  size_t pos = 0;
  void begin(int, int, int, int) {}
  int available() { return (int)(in.size() - pos); }
  int read() { return pos < in.size() ? (uint8_t)in[pos++] : -1; }
  void print(const char*) {}
  void println(const char*) {}
  void println() {}
};
extern TestSerial Serial, Serial0;
EOF
cat > "$FIX29A_STUB/driver/gpio.h" <<'EOF'
#pragma once
typedef int gpio_num_t;
enum { GPIO_MODE_INPUT_OUTPUT_OD = 3 };
static inline int gpio_set_level(gpio_num_t, uint32_t) { return 0; }
static inline int gpio_get_level(gpio_num_t) { return 1; }
static inline int gpio_reset_pin(gpio_num_t) { return 0; }
static inline int gpio_set_direction(gpio_num_t, int) { return 0; }
EOF
cat > "$FIX29A_STUB/config.h" <<'EOF'
#pragma once
#define GPS_UART_RX_PIN 44
#define GPS_UART_TX_PIN 43
#define DS18B20_PIN 2
EOF
g++ -std=c++17 -I"$FIX29A_STUB" -I"$BOARD/gauge" test_fix29a.cc -o test_fix29a
./test_fix29a "$BOARD/gauge"
echo "=== test_fix29b (2026-12-14 fix29 B组: Mode01只认ECM 7E8+3次无应答回退锁定/30s复核, DTC快照保留+读清互斥BUSY, 真obd.h纯逻辑+源码检查) ==="
g++ -std=c++17 -I"$BOARD/gauge" test_fix29b.cc -o test_fix29b
./test_fix29b "$BOARD/gauge"
echo "=== test_fix30 (2026-12-14 fix30: 休眠GPS硬门控/语音活动+激活失败恢复+OBD tick向上取整/迟到7E8锁+GPS尖峰门/trip-odo口径+DTC新鲜度, 真sensors+纯逻辑) ==="
g++ -std=c++17 -I"$FIX29A_STUB" -I"$BOARD/gauge" test_fix30.cc -o test_fix30
./test_fix30 "$BOARD/gauge" "$BOARD"
echo "=== test_fix31 (关唤醒词/按钮后台不切页/暖车静默OR) ==="
g++ -std=c++17 test_fix31.cc -o test_fix31
./test_fix31 "$BOARD"
echo "=== ALL HOST TESTS DONE ==="

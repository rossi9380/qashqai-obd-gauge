// Copyright (c) 2026 抖音搜索啊赛 (Douyin search Asai) / rossi9380 - Qashqai OBD Gauge (see NOTICE / LICENSE)
// ============================================================
// V-A.3 F4: SYSTEM DIAGNOSTICS 独立诊断页 (第 12 页, PAGE_DIAG)
// 任务书第五部分 + 审计 §7 (58 行字段核对)。
// 只读显示: 只读 g_vd / g_bc / g_persist 与 OBD/CAN/GPS 访问器,
// 不改任何全局量, 不发 CAN/UDS 请求, 不改原有页面数据逻辑。
// 字段映射集中在 diagpage.cpp 的 kDiagRows[] (字段 -> 数据结构/字段名/无效时显示);
// 无数据源的字段一律显示 N/A, 不编造; 不支持的字段不缓存旧值冒充实时数据。
// V-B N-1 (方案 A 脏行重画): diagDraw() 首次全量、例行 tick 只重画变了的行;
// 失效接口见 diagInvalidate()/diagInvalidateRows() (ui.cpp 接线)。
// ============================================================
#pragma once
#include "data.h"

// 全量绘制一帧 (320x240, 2 列 x 3 行; A 区 7 行、其余每区 6 行, 共 37 行;
// 只用 ASCII, font 1/2)。
void diagDraw();

// V-B N-1: 渲染缓存失效 —— 下次 diagDraw() 走全量路径并重填缓存。
// 调用点 (ui.cpp): s_uiDirty 置位 / 告别结束 / 监听返回 / 横幅出现或消失。
void diagInvalidate();

// V-B N-1: 只标脏 [first, first+count) 行 (行号 0-36, 越界忽略)。
// 调用点 (ui.cpp): 页码药丸过期时标脏 F 区第 5、6 行 (行号 35、36)
// 与 E 区第 5、6 行 (行号 29、30, 报告 29 补)。
void diagInvalidateRows(int first, int count);

// 药丸过期缝隙恢复 (见 diagpage.cpp): 行擦除覆盖不到的列间缝与药丸底边。
// 调用点 (ui.cpp): 页码药丸过期时, 与 diagInvalidateRows(29, 2)/(35, 2) 同处调用。
// 参数为药丸实际绘制矩形 (drawPagePill 记录的屏上矩形)。
void diagRestorePillSeam(int pillX, int pillY, int pillW, int pillH);

// 固件身份常量 (非采集值): 当前工作副本 V-B。
const char* diagFwVersion();

// 内存读取 (供 F 区): 固件版用 ESP API; 主机测试版由测试文件提供 (-DDIAGPAGE_HOST_TEST)。
uint32_t diagMemHeapFree();
uint32_t diagMemPsramFree();

// PID 字节表 (与 obd.cpp:55-76 s_pids[] 顺序一致, 供 obdIsSupported() 计数用;
// 只复制字节值, 不复制转换逻辑)。
extern const uint8_t kDiagPidBytes[PID_N];

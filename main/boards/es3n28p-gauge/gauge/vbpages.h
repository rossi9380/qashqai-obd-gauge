// Copyright (c) 2026 抖音搜索啊赛 (Douyin search Asai) / rossi9380 - Qashqai OBD Gauge (see NOTICE / LICENSE)
// ============================================================
// V-B 四页 (弧形 / 弧形新页 / 车辆健康 / GPS), 效果图第九轮定稿
//   (弧形新页: 2026-12-11 新增, 效果图 v21 定版, 插在弧形页之后、健康页之前;
//    圆形页 fix4 2026-12-11 整页删除)
// 视觉依据 (只读): ~/workspace/vb-ui-developer-package/stage1-mockups/
//   draw_mockups.py (坐标/颜色/字体/布局逐行对照) + mockup-checklist.md
// 绘制原则 (不闪, N-1 同款):
//   静态元素只在 force (入页/恢复) 时画一次; 动态值一律走 pagedraw.h
//   的 pdVal 值缓存 (变了才重画该槽位, 先 fillRect 清自己那块再画);
//   每 tick 绝不 fillScreen、绝不全页重画。CJK 手动缓存项 (健康状态卡 /
//   GPS 经纬度与定位状态 / 罗盘箭头 / 弧形水温条) 同样只在变化时重画。
// 真实数据铁律: 效果图数字全是示意值, 绝不写进代码当真实数据;
//   每个字段接真实数据源, 读不到显示 "--" (或"未知/未定位/离线"),
//   有效性一律以 obdPidValid() 为准, 不只看数值非零。
// 字段映射见 mockup-checklist.md 文末"字段映射表"。
//   挡位: 未验证, 恒显示 "--" (UDS 22 2C04 gearRatio 未验证;
//   CAN 0x41F DBC 未标定, 均不可信)。
//   平均油耗: 与 GT7/King/Moto 同门控 (tripKm>0.1 且 avgFuel>0.1,
//   里程 GPS/OBD 双来源, main.cpp:595/612-631), 否则 "--"。
//   DTC: 只有 Mode 03 读取成功 (dtcReadOk 且 !dtcIncomplete) 才按码数
//   显示"无故障"/"N 个故障"; 读取失败/不完整显示"未知"。
//   ECU 状态: !linked->"离线"; linked 且 dtcReadOk->"正常";
//   linked 但 Mode 03 从未成功->"未知" (定义见 vbpages.cpp, 待实车复核)。
//   通信状态: linked (最近 2 秒内收到响应)->"正常", 超时->"离线"。
//   GPS: 速度/海拔/卫星/经纬度/定位状态一律以 gpsFix 门控, 无定位清旧值
//   显示 "--"/"未定位"; 航向只在 gpsCourseValid 时画罗盘箭头
//   (sensors.cpp 解析 RMC 第 8 字段, 静止/空字段时无效, 不伪造方向)。
//   信号格: ATGM336H 的 NMEA 无信号质量字段 (无 GSV 解析), 省略不画。
//   顶角时间: GPS 时间 (gpsHour/gpsMin + gpsTimeValid, 与其他页同规则),
//   无时间显示 "--:--"。
//   DS18B20: 弧形新页右上角车内温度用它 (其余四页没有任何字段用它,
//   水温/进气温度均为 OBD PID), 不画。
//   MAP: 已在 OBD 轮询表 (obd.cpp:66, cvMAP), 按 obdPidValid 门控;
//   ECU 不支持/无响应时诚实显示 "--", 不绕过门控。
// 字体近似 (PIL 字体与 TFT 字体不完全对应, 取最接近可用字体):
//   FB(15/17/20) -> PF_2(16px)/PF_2/PF_4(26px); FIT(28/30/34) -> PF_4;
//   FIT(58/72) -> PF_6(48px); CB(13/15/19) -> FONT_CJK_12/16/16;
//   逐项对账见交付文档 vb-alignment.md。
// 图标: Tabler 线条图标的手绘等价 (温度计/风/gauge/engine/电池/
//   警告三角/对勾圆圈/汽车/定位针/导航/卫星/速度表), 位置尺寸与脚本一致;
//   不把 PNG 拷进固件。
// ============================================================
#pragma once
#include "data.h"

// 画 V-B 页 (page = PAGE_VB_ARC..PAGE_VB_GPS)。
// force=true: 全量重画静态帧 (入页/覆盖层恢复/监听返回/告别结束);
// force=false: 只更新动态值 (pdVal 缓存 + 手动缓存项)。
void vbDraw(uint8_t page, bool force);

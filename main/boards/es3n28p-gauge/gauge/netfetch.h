// Copyright (c) 2026 抖音搜索啊赛 (Douyin search Asai) / rossi9380 - Qashqai OBD Gauge (see NOTICE / LICENSE)
// ============================================================
// 联网取数任务 (32 号报告第 4/5 项; 2026-12-08)
// 板子在线 (小智已连服务器) 时取数 (fix21: 家里 60 秒一轮 (未配置时静默)
// 重试/失败保留上次快照/进小智页立即拉; 天气 30 分钟一轮):
//   天气: Open-Meteo 免 key 免费接口 (forecast + air-quality),
//         位置优先 GPS 定位、有定位时用 GPS 坐标, 无定位用默认位置 (缺省北京, 改 netfetch.cpp 里的 kDefaultLat/kDefaultLon);
//   家里: 公开版本默认未配置, 不连任何服务; 想接自己的服务时,
//         在 netfetch.cpp 的 fetchHome 里取数回填 (字段见 gauge_page_xiaozhi.h)。
// 取到填 WeatherSnapshot / HomeSnapshot (xiaozhiPageSetWeather / SetHome);
// 取不到不碰快照、不编数, 离线/失败时页面按 v17 规则显缓存或 "--"。
// 独立低优先级任务 (不挡仪表 UI/音频); 只读 g_vd GPS, 不改任何全局量。
// ============================================================
#pragma once

// 板子启动时调一次 (gaugeStartTask 里, 与 gauge/usbTxTask 并列)。
void netfetchStartTask();
// fix21: 首次进小智页立即拉家里数据 (uiSetPage 切到小智页时调)。
// 在线时打断 60 秒等待立即重拉 (10 秒内刚拉过则忽略, 防切页刷接口);
// 离线时保留请求, 联网恢复后第一轮即拉。
void netfetchKick();

// Copyright (c) 2026 抖音搜索啊赛 (Douyin search Asai) / rossi9380 - Qashqai OBD Gauge (see NOTICE / LICENSE)
// ============================================================
// 自定义壁纸（二期）
// gauge.set_wallpaper MCP 工具触发：后台任务从 URL 下载图片（仅 JPEG，
// PNG 不支持——解码只用 esp_new_jpeg，PNG 会解析失败并保留旧壁纸），
// 解码并缩放到 320×240 RGB565，存 LittleFS /wallpaper.bin，
// 自检画面（uiSetSelfTest）用它作背景；无壁纸时用默认纯色。
// 下载失败不影响仪表运行；文件格式：原始 RGB565 像素，320*240*2 = 153600 字节。
// ============================================================
#pragma once

#include <string>

// 启动一次壁纸下载（后台任务）。已在下载中返回 false。
bool gaugeStartWallpaperDownload(const std::string& url);
// 是否已有壁纸文件
bool gaugeHasWallpaper();
// 把壁纸读进 320×240 RGB565 缓冲（out 至少 153600 字节）。无壁纸返回 false。
bool gaugeReadWallpaper(uint16_t* out);

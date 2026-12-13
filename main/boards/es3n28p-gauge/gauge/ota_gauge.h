// Copyright (c) 2026 抖音搜索啊赛 (Douyin search Asai) / rossi9380 - Qashqai OBD Gauge (see NOTICE / LICENSE)
// ============================================================
// 仪表远程 OTA（二期功能 9，C 组）
// MCP 工具 gauge.ota_update：语音触发升级。门禁先行（桥的
// CanUpgradeFirmware，仅熄火且车速 0）；门禁通过后在后台任务里走
// 小智核心 OTA 流程（Ota::CheckVersion 查服务端新版 →
// Application::UpgradeFirmware 下载 → 成功重启；失败留守旧槽、不重启）。
//
// 升级包来源：默认问 OTA 服务端（NVS wifi/ota_url，缺省 CONFIG_OTA_URL，
// 见 Ota::GetCheckVersionUrl）；工具可选传 url 直升（协调人手动升级用，
// 须 http(s)，不写死内网 IP/令牌）。
//
// 串口触发待办：串口分发在 gauge/main.cpp（非本组文件），以后由其 owner
// 加 OTA 命令调 OtaGauge_RequestUpdate(url, err)。
//
// 注意：本文件已改名为 gauge/ota_gauge.cpp（原 .cc 后缀进不了构建）。
// main/CMakeLists.txt:187 的 gauge glob 只含 *.cpp，.cc 文件不会被编译。
// ============================================================
#pragma once

#include <string>

// A 组约定接口（一字不差）：桥 GaugeBridge::RegisterMcpTools() 末尾调它
// （gauge_bridge.cc:648），注册 gauge.ota_update；其余工具仍由桥注册。
void OtaGauge_RegisterMcpTools();

// 升级请求入口（MCP 工具与以后串口命令共用）：
//   门禁不过 → 返回 false，err 为中文原因，不启动任何下载；
//   门禁通过 → 起后台任务执行升级，返回 true（升级结果语音播报，
//   成功自动重启，失败留守旧版并语音提示）。
//   url 为空 = 先问服务端有没有新版；非空 = 直接从该地址下载升级。
bool OtaGauge_RequestUpdate(const std::string& url, std::string& err);

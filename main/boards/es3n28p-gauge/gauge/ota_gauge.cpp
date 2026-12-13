// Copyright (c) 2026 抖音搜索啊赛 (Douyin search Asai) / rossi9380 - Qashqai OBD Gauge (see NOTICE / LICENSE)
// ============================================================
// 仪表远程 OTA（二期功能 9，C 组）
// 触发：语音（MCP 工具 gauge.ota_update，唯一已实现入口）。
// 串口命令未实现（分发在 gauge/main.cpp，非本组文件，见头文件待办）。
//
// 流程（全部复用小智核心，不自写下载/校验/写 flash）：
//   1. 工具回调内先过门禁 GaugeBridge::CanUpgradeFirmware()
//      （仅熄火且车速 0；未连 ECU 时用 GPS 车速确认，两者都没有就拒绝）。
//      门禁不过直接回中文原因，不启动任何下载。
//   2. 门禁通过 → 起后台任务 otaGaugeTask（MCP 回调不阻塞，语音链路不停）：
//      a. url 为空：本地 Ota 查服务端（与开机 CheckNewVersion 同一路，
//         NVS wifi/ota_url，缺省 CONFIG_OTA_URL）；无新版就语音报
//         “已经是最新版”并结束；有新版取服务端下发的 firmware.url。
//      b. 调 Application::UpgradeFirmware(url, version)：内含第二道门禁
//         （板级 CanUpgradeFirmware，工具调用后车辆若起步/点火在此拦下），
//         置 kDeviceStateUpgrading → 小智页状态 Upgrading，
//         经 Ota::Upgrade 下载到另一槽 → 校验通过才 esp_ota_set_boot_partition
//         → 成功自动重启；失败恢复音频服务、留守旧版、语音提示。
//   3. 回滚保证链（双槽 ota_0/ota_1 + otadata，partitions/v2/16m-gauge.csv）：
//      下载/校验失败 → 不切启动分区，旧版原地继续跑；
//      校验通过已切分区 → 新版首启为 PENDING_VERIFY，须跑到开机版本检查
//      成功才 esp_ota_mark_app_valid_cancel_rollback()（Ota::MarkCurrentVersionValid）；
//      新版首启未确认就复位 → bootloader 回滚旧槽。
//      风险点（fix17 缓解）：首启若无网络、版本检查 10 次重试耗尽，
//      旧逻辑新版一直未标记有效，下次断电重启可能被回滚。现仪表板在
//      CheckNewVersion 入口即 MarkCurrentVersionValid（能跑到激活任务
//      说明新版已成功启动），无网也不回滚；版本源仍未定（服务端下发或
//      工具传 url），不编造默认源。
// ============================================================
#include "ota_gauge.h"

#include <atomic>
#include <expected>
#include <string>

#include <esp_log.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

#include "application.h"
#include "gauge_bridge.h"
#include "mcp_server.h"
#include "ota.h"

static const char* TAG = "ota_gauge";
static std::atomic<bool> s_otaRunning{false};

// 门禁不过的原因（供 LLM 转述；只读桥快照，不碰 g_vd）
static std::string OtaGateReason() {
  GaugeSnapshot s = GaugeBridge::GetInstance().GetSnapshot();
  // fix17: 与桥 CanUpgradeFirmware 同口径 (含样本新鲜度/熄火确认窗)。
  if (s.linked) {
    if (s.engineOn || s.rpm > 50) return "发动机还在运转，请熄火后再升级";
    if (s.speedKmh != 0) return "车还在动（车速不为 0），请停车后再升级";
    if (s.rpmAgeMs > 5000 || s.speedAgeMs > 5000)
      return "车辆数据不新鲜，无法确认已熄火停稳，请稍后再试";
    return "";  // 门禁通过
  }
  // 未连 ECU：用 GPS 车速确认，两者都没有就拒绝（与桥门禁同一口径）
  if (!s.hasGps || s.gpsAgeMs > 5000)
    return "没连上 ECU 也没有新鲜 GPS 定位，无法确认车辆已停稳，拒绝升级";
  if (s.gpsSpeedKmh >= 1.0f) return "GPS 显示车还在动，请停车后再升级";
  if (s.everLinked && s.rpmAgeMs <= 15000)
    return "刚与 ECU 断开，无法确认已熄火，请等十几秒后再升级";
  return "";
}

static void otaGaugeTask(void* arg) {
  std::string* url = static_cast<std::string*>(arg);
  std::string target = *url;
  delete url;
  std::string version;

  auto& bridge = GaugeBridge::GetInstance();
  bridge.SetChatState(GaugeChatState::Upgrading, "正在检查更新…");

  if (target.empty()) {
    // 无 URL：问 OTA 服务端有没有新版（与开机 CheckNewVersion 同一路）
    Ota ota;
    auto checked = ota.CheckVersion();
    if (!checked) {
      ESP_LOGW(TAG, "Check version failed: %s", checked.error().ToString().c_str());
      bridge.SetChatState(GaugeChatState::Idle);
      bridge.Speak("检查更新失败，请检查网络后重试");
      s_otaRunning = false;
      vTaskDelete(nullptr);
      return;
    }
    if (!ota.HasNewVersion()) {
      ESP_LOGI(TAG, "Already latest: %s", ota.GetCurrentVersion().c_str());
      bridge.SetChatState(GaugeChatState::Idle);
      bridge.Speak("已经是最新版，不用升级");
      s_otaRunning = false;
      vTaskDelete(nullptr);
      return;
    }
    target = ota.GetFirmwareUrl();
    version = ota.GetFirmwareVersion();
    ESP_LOGI(TAG, "New version %s: %s", version.c_str(), target.c_str());
  }

  // Application::UpgradeFirmware 内含第二道门禁 + 置 Upgrading 状态 +
  // 下载/重启/失败恢复（见头文件流程注释）。
  bool ok = Application::GetInstance().UpgradeFirmware(target, version);
  if (!ok) {
    bridge.SetChatState(GaugeChatState::Idle);
    // 失败分两种：下载/校验失败，或第二道门禁拦下（工具调用后车辆起步/点火）。
    std::string reason = OtaGateReason();
    if (!reason.empty()) {
      bridge.Speak(reason.c_str());
    } else {
      bridge.Speak("升级失败，仍是旧版，下次停车时再试");
    }
  }
  // 成功时 UpgradeFirmware 内已重启，本行走不到；失败时清标志位。
  s_otaRunning = false;
  vTaskDelete(nullptr);
}

bool OtaGauge_RequestUpdate(const std::string& url, std::string& err) {
  if (!url.empty()) {
    if (url.size() > 512 ||
        (url.rfind("http://", 0) != 0 && url.rfind("https://", 0) != 0)) {
      err = "升级地址无效，只接受 http(s) 链接";
      return false;
    }
  }
  std::string reason = OtaGateReason();
  if (!reason.empty()) {
    err = reason;
    return false;
  }
  bool expected = false;
  if (!s_otaRunning.compare_exchange_strong(expected, true)) {
    err = "升级已在进行中，请稍等";
    return false;
  }
  std::string* u = new std::string(url);
  // 栈 12288：OTA 可能走 HTTPS，TLS 握手栈需求大（壁纸任务同款取值）。
  BaseType_t ret = xTaskCreate(otaGaugeTask, "ota_gauge", 12288, u, 5, nullptr);
  if (ret != pdPASS) {
    delete u;
    s_otaRunning = false;
    err = "升级任务启动失败，请重试";
    return false;
  }
  ESP_LOGI(TAG, "OTA update started (url %s)", url.empty() ? "<server check>" : url.c_str());
  return true;
}

void OtaGauge_RegisterMcpTools() {
  static bool registered = false;
  if (registered) return;
  registered = true;
  auto& mcp = McpServer::GetInstance();
  mcp.AddTool("gauge.ota_update",
              "远程升级仪表固件：仅熄火且车速 0 时允许（行车中或发动机运转时拒绝）。"
              "不传 url 时先问服务端有没有新版，有才升级；传 url 则直接从该地址下载升级。"
              "升级成功自动重启，失败留守旧版。",
              PropertyList({
                  Property("url", kPropertyTypeString, std::string("")).SetMaxLength(512),
              }),
              [](const PropertyList& props) -> ToolResult {
                std::string url = props["url"].value<std::string>();
                std::string err;
                if (!OtaGauge_RequestUpdate(url, err)) {
                  return std::unexpected(err);
                }
                return std::string("升级已开始，完成后自动重启");
              });
}

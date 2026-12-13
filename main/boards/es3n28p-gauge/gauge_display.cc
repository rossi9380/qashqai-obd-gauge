// Copyright (c) 2026 抖音搜索啊赛 (Douyin search Asai) / rossi9380 - Qashqai OBD Gauge (see NOTICE / LICENSE)
// ============================================================
// 小智显示层实现（二期）
// 只写桥的共享状态，不画图。状态文本按 Lang::Strings 常量映射为聊天状态。
// ============================================================
#include "gauge_display.h"

#include <cstring>

#include "assets/lang_config.h"

GaugeDisplay::GaugeDisplay() {
  width_ = 320;
  height_ = 240;
}

GaugeChatState GaugeDisplay::MapStatus(const char* status) {
  if (!status) return GaugeChatState::Idle;
  if (strcmp(status, Lang::Strings::STANDBY) == 0) return GaugeChatState::Idle;
  if (strcmp(status, Lang::Strings::LISTENING) == 0) return GaugeChatState::Listening;
  if (strcmp(status, Lang::Strings::SPEAKING) == 0) return GaugeChatState::Speaking;
  if (strcmp(status, Lang::Strings::CONNECTING) == 0) return GaugeChatState::Connecting;
  if (strcmp(status, Lang::Strings::UPGRADING) == 0) return GaugeChatState::Upgrading;
  // 未知状态（如激活/配网/检查版本）：保持当前状态，不乱切
  return GaugeBridge::GetInstance().GetChatState();
}

void GaugeDisplay::SetStatus(const char* status) {
  if (!status) return;
  std::lock_guard<std::timed_mutex> lock(mutex_);
  GaugeChatState s = MapStatus(status);
  GaugeBridge::GetInstance().SetChatState(s);
}

void GaugeDisplay::SetEmotion(const char* emotion) {
  if (!emotion) return;
  // 表情只影响猫图神态：当前第 10 页按聊天状态选猫图（默认/聆听/说话三张），
  // emotion 字符串存桥里备用（不另画表情，避免与猫图冲突）。
  std::lock_guard<std::timed_mutex> lock(mutex_);
  (void)emotion;
  GaugeBridge::GetInstance().OnChatActivity();
}

void GaugeDisplay::SetChatMessage(const char* role, const char* content) {
  if (!role || !content) return;
  std::lock_guard<std::timed_mutex> lock(mutex_);
  // 气泡只显示最新一条对话（user=你说的话，assistant=小智的回答，system=系统提示）。
  // 空 system 消息 = 清屏信号（回到待机时 Application 会发一次），不覆盖气泡。
  if (strcmp(role, "system") == 0 && content[0] == '\0') {
    GaugeBridge::GetInstance().SetChatState(GaugeChatState::Idle);
    return;
  }
  if (strcmp(role, "user") == 0)
    GaugeBridge::GetInstance().NoteUserMessage();  // fix23: 转思考态
  GaugeBridge::GetInstance().SetChatMessageOnly(content);
  GaugeBridge::GetInstance().OnChatActivity();
}

void GaugeDisplay::ClearChatMessages() {
  std::lock_guard<std::timed_mutex> lock(mutex_);
  GaugeBridge::GetInstance().SetChatState(GaugeChatState::Idle, "");
}

bool GaugeDisplay::Lock(int timeout_ms) {
  if (timeout_ms <= 0) {
    mutex_.lock();
    return true;
  }
  return mutex_.try_lock_for(std::chrono::milliseconds(timeout_ms));
}

void GaugeDisplay::Unlock() {
  mutex_.unlock();
}

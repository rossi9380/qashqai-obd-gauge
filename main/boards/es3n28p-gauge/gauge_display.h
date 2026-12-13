// Copyright (c) 2026 抖音搜索啊赛 (Douyin search Asai) / rossi9380 - Qashqai OBD Gauge (see NOTICE / LICENSE)
// ============================================================
// 小智显示层（二期）
// GaugeDisplay : public Display —— 小智核心只通过 Display 接口写状态，
// 不直接碰屏。屏幕只由仪表 UI（LovyanGFX 垫片）持有。
// SetStatus/SetEmotion/SetChatMessage 只写桥的共享状态（互斥保护），
// 真正的绘制由仪表任务的第 6 页（gauge_page_xiaozhi.cc）做。
// 不用 LVGL，不建任何 LVGL 对象。
// ============================================================
#pragma once

#include <chrono>
#include <mutex>

#include "display/display.h"
#include "gauge_bridge.h"

class GaugeDisplay : public Display {
 public:
  GaugeDisplay();
  virtual ~GaugeDisplay() = default;

  // Display 接口：只写桥的共享状态，不画图
  virtual void SetStatus(const char* status) override;
  virtual void SetEmotion(const char* emotion) override;
  virtual void SetChatMessage(const char* role, const char* content) override;
  virtual void ClearChatMessages() override;

  virtual bool Lock(int timeout_ms = 0) override;
  virtual void Unlock() override;

 private:
  std::timed_mutex mutex_;
  GaugeChatState MapStatus(const char* status);
};

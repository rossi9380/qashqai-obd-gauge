// Copyright (c) 2026 抖音搜索啊赛 (Douyin search Asai) / rossi9380 - Qashqai OBD Gauge (see NOTICE / LICENSE)
// ============================================================
// 故障码中文对照表（二期）
// 供语音故障码讲解（MCP 工具 gauge.explain_dtc）与行车日志（obdDtcDesc）共用。
// 每个码：中文含义 + 严重程度 + 能否继续行驶建议。
// 未知码返回 nullptr，调用方用 fallback 文案（“未知故障码，建议到店读取”）。
// 来源：OBD-II 标准 P0xxx 定义 + 日产逍客（MR20DE + CVT）常见码。
// ============================================================
#pragma once

#include <cstdint>

enum DtcSeverity : uint8_t {
  DTC_MINOR = 0,      // 轻微：可继续行驶，尽快检修
  DTC_ATTENTION = 1,  // 注意：谨慎行驶，尽快到店
  DTC_SERIOUS = 2,    // 严重：建议低速行驶，尽快到店
  DTC_STOP = 3,       // 立即停车：不要继续行驶，联系救援
};

struct DtcInfo {
  const char* code;       // "P0301"
  const char* desc;       // 中文含义
  DtcSeverity severity;   // 严重程度
  const char* advice;     // 能否继续行驶建议
};

// 查表；未知码返回 nullptr
const DtcInfo* dtcLookup(const char* code);
// 严重程度中文名（"轻微"/"注意"/"严重"/"立即停车"）
const char* dtcSeverityName(DtcSeverity s);

// Copyright (c) 2026 抖音搜索啊赛 (Douyin search Asai) / rossi9380 - Qashqai OBD Gauge (see NOTICE / LICENSE)
// ============================================================
// pagedraw: 主题/CarCYD 页共用的值缓存绘图 (TFT_eSPI 直画)
// 原则: 静态帧只在 force 时画; 动态值带缓存, 文本/颜色不变不重画,
// 重画时先 fillRect 清自己那块再画 (不闪, 不叠字); 不用 sprite。
// 换页时调 pdValReset() 清缓存。
// ============================================================
#pragma once
#include <Arduino.h>
#include <TFT_eSPI.h>

// 字体代号 (TFT_eSPI 内置 + GFXFF)
enum PdFont : uint8_t {
  PF_1 = 0,   // 8px
  PF_2,       // 16px
  PF_4,       // 26px
  PF_6,       // 48px
  PF_7,       // 48px 七段 (仅数字)
  PF_8,       // 75px 七段 (仅数字)
  PF_FS9,     // FreeSans 9pt
  PF_FS12,    // FreeSans 12pt
  PF_FS18,    // FreeSans 18pt
  PF_FS24,    // FreeSans 24pt (约 32px, fix4 Arc 踏板数值用)
};

void pdSetFont(PdFont f);
// fix5: FreeSans 字模访问口 (供 ui.cpp 在 g_draw 精灵上 setFreeFont + 双画加粗;
// 非 FreeSans 档返回 nullptr)。
const GFXfont* pdFreeFont(PdFont f);
// 动态值 (带缓存): datum 用 TFT_eSPI 的 TL/TC/TR/ML/MC/MR/BL/BC/BR_DATUM
// slot 取值 0-255 (uint8_t), 全仓实际最大 130; slot>=256 的分支为死代码已删 (P2-15)
void pdVal(uint8_t slot, int x, int y, int w, int h, const char* txt,
           uint16_t color, uint16_t bg, PdFont font, uint8_t datum);
void pdValReset();
// 静态文本 (force 时画, 不缓存)
void pdText(int x, int y, const char* txt, uint16_t color, PdFont font, uint8_t datum);
void pdTextBg(int x, int y, const char* txt, uint16_t color, uint16_t bg, PdFont font, uint8_t datum);
int pdTextWidth(const char* txt, PdFont font);

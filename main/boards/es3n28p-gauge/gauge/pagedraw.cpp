// Copyright (c) 2026 抖音搜索啊赛 (Douyin search Asai) / rossi9380 - Qashqai OBD Gauge (see NOTICE / LICENSE)
// ============================================================
// pagedraw: 值缓存绘图实现
// ============================================================
#include "pagedraw.h"
#include "ui.h"
#include "FreeSans9pt7b.h"   // 二期：pdSetFont 用 FreeSans 字模（IDF 下需显式 include）
#include "FreeSans12pt7b.h"
#include "FreeSans18pt7b.h"
#include "FreeSans24pt7b.h"  // fix4: Arc 踏板数值 PF_FS24 (取自 TFT_eSPI 捆绑的 Adafruit GFX FreeSans)

static TFT_eSPI& tft = uiTft();

const GFXfont* pdFreeFont(PdFont f) {
  switch (f) {
    case PF_FS9: return &FreeSans9pt7b;
    case PF_FS12: return &FreeSans12pt7b;
    case PF_FS18: return &FreeSans18pt7b;
    case PF_FS24: return &FreeSans24pt7b;
    default: return nullptr;
  }
}
void pdSetFont(PdFont f) {
  switch (f) {
    case PF_1: tft.setFreeFont(nullptr); tft.setTextFont(1); break;
    case PF_2: tft.setFreeFont(nullptr); tft.setTextFont(2); break;
    case PF_4: tft.setFreeFont(nullptr); tft.setTextFont(4); break;
    case PF_6: tft.setFreeFont(nullptr); tft.setTextFont(6); break;
    case PF_7: tft.setFreeFont(nullptr); tft.setTextFont(7); break;
    case PF_8: tft.setFreeFont(nullptr); tft.setTextFont(8); break;
    case PF_FS9: tft.setFreeFont(&FreeSans9pt7b); break;
    case PF_FS12: tft.setFreeFont(&FreeSans12pt7b); break;
    case PF_FS18: tft.setFreeFont(&FreeSans18pt7b); break;
    case PF_FS24: tft.setFreeFont(&FreeSans24pt7b); break;
  }
}

// datum -> 锚点
static void anchor(int x, int y, int w, int h, uint8_t datum, int& ax, int& ay) {
  switch (datum) {
    case TL_DATUM: ax = x; ay = y; break;
    case TC_DATUM: ax = x + w / 2; ay = y; break;
    case TR_DATUM: ax = x + w; ay = y; break;
    case ML_DATUM: ax = x; ay = y + h / 2; break;
    case MC_DATUM: ax = x + w / 2; ay = y + h / 2; break;
    case MR_DATUM: ax = x + w; ay = y + h / 2; break;
    case BL_DATUM: ax = x; ay = y + h; break;
    case BC_DATUM: ax = x + w / 2; ay = y + h; break;
    case BR_DATUM: ax = x + w; ay = y + h; break;
    default: ax = x; ay = y; break;
  }
}

struct ValSlot {
  char text[24];
  uint16_t color = 0, bg = 0;
  uint8_t font = 0, datum = 0;
  int16_t x = 0, y = 0, w = 0, h = 0;
  bool init = false;
};
static ValSlot s_slots[256];

void pdValReset() {
  for (auto& s : s_slots) s.init = false;
}

void pdVal(uint8_t slot, int x, int y, int w, int h, const char* txt,
           uint16_t color, uint16_t bg, PdFont font, uint8_t datum) {
  // P2-15：原 `if (slot >= 256) return;` 是死代码——slot 是 uint8_t，恒 <256，
  // 全仓调用均为字面量、最大 130（见 gt7themes.cpp）。已删；slot 取值 0–255
  // 的注明请见 pagedraw.h 的修改请求（汇报末尾）。
  // 二期：IDF 下 `if (slot >= 256)` 会触发 -Wtype-limits（恒假比较），同样删掉。
  if (!txt) txt = "";  // 防空指针
  // P2-16：长文本在入口处截断为缓存宽度（23 字符 + NUL），截断后的串同时用于
  // 比较与绘制；此前比较的是缓存内截断版、绘制的却是原始版，长文本每帧都重画
  // 且可能画出格外。裁剪行为本身（无省略号、不另行裁剪）未改。
  char buf[sizeof(ValSlot::text)];
  strncpy(buf, txt, sizeof(buf) - 1);
  buf[sizeof(buf) - 1] = 0;
  ValSlot& s = s_slots[slot];
  if (s.init && s.x == x && s.y == y && s.w == w && s.h == h &&
      s.color == color && s.bg == bg && s.font == (uint8_t)font &&
      s.datum == datum && strcmp(s.text, buf) == 0) {
    return;  // 没变, 不画
  }
  tft.fillRect(x, y, w, h, bg);
  pdSetFont(font);
  tft.setTextColor(color, bg);
  tft.setTextDatum(datum);
  int ax, ay;
  anchor(x, y, w, h, datum, ax, ay);
  tft.drawString(buf, ax, ay);
  tft.setTextDatum(TL_DATUM);
  strncpy(s.text, buf, sizeof(s.text) - 1);
  s.text[sizeof(s.text) - 1] = 0;
  s.color = color; s.bg = bg; s.font = (uint8_t)font; s.datum = datum;
  s.x = x; s.y = y; s.w = w; s.h = h; s.init = true;
}

void pdText(int x, int y, const char* txt, uint16_t color, PdFont font, uint8_t datum) {
  if (!txt) return;  // R2: 空指针防护 (与 pdVal 入口一致; TFT drawString 会解引用)
  pdSetFont(font);
  tft.setTextColor(color, color);  // 透明底: 避免粘性黑 textbg 在标签后留黑框
  tft.setTextDatum(datum);
  tft.drawString(txt, x, y);
  tft.setTextDatum(TL_DATUM);
}

void pdTextBg(int x, int y, const char* txt, uint16_t color, uint16_t bg, PdFont font, uint8_t datum) {
  if (!txt) return;  // R2: 空指针防护 (与 pdVal 入口一致)
  pdSetFont(font);
  tft.setTextColor(color, bg);
  tft.setTextDatum(datum);
  tft.drawString(txt, x, y);
  tft.setTextDatum(TL_DATUM);
}

int pdTextWidth(const char* txt, PdFont font) {
  if (!txt) return 0;  // R2: 空指针防护 (与 pdVal 入口一致; textWidth 会解引用)
  pdSetFont(font);
  return tft.textWidth(txt);
}

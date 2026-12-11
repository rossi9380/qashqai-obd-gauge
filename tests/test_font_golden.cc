// GPT 要求核查①：PIL 黄金图测试配套的 C++ 解码器（42 号报告，2026-12-09；48 号扩到 29 字）
// 用法：g++ -std=c++17 test_font_golden.cc -o test_font_golden
//       ./test_font_golden [gauge 源码目录] > /tmp/golden_cpp.txt
// 对灰度字库里的指定码点，用与 ui.cpp drawCjkSprGray4 完全相同的解码逻辑
// （bit = yy*w+xx，高 nibble 在前，行优先）输出 alpha 网格（0-15，每行 w 个字符），
// 供 Python 侧 PIL 渲染逐像素比对。只读，不改任何固件代码。
// 48 号字集（29 字）：原 5 不对称字 + 复杂笔画 + 左右/上下结构 + 点撇捺钩边缘
//   + 窄字形（奇数宽度口径）+ 字库首/末字（偏移表边界）+ ASCII 混排串用字。
#include <cstdio>
#include <cstdint>
#include <cstring>

#ifndef PROGMEM
#define PROGMEM
#endif
#include "font_cjk_gray4.h"

static const CjkGlyph4* cjkFind4(const CjkFont4& f, uint32_t cp) {
  int lo = 0, hi = (int)f.count - 1;
  while (lo <= hi) {
    int mid = (lo + hi) / 2;
    if (f.glyphs[mid].cp == cp) return &f.glyphs[mid];
    if (f.glyphs[mid].cp < cp) lo = mid + 1; else hi = mid - 1;
  }
  return nullptr;
}

// 与 ui.cpp drawCjkSprGray4 内层解码逐行一致
static void dumpGlyph(uint32_t cp) {
  const CjkGlyph4* g = cjkFind4(FONT_GRAY4_16, cp);
  if (!g) { printf("U+%04X MISSING\n", (unsigned)cp); return; }
  printf("U+%04X w=%u off=%u\n", (unsigned)cp, (unsigned)g->w, (unsigned)g->off);
  for (int yy = 0; yy < (int)FONT_GRAY4_16.size; yy++) {
    for (int xx = 0; xx < g->w; xx++) {
      int bit = yy * g->w + xx;
      uint8_t byte = FONT_GRAY4_16.data[g->off + bit / 2];
      uint8_t a = (bit % 2 == 0) ? (byte >> 4) : (byte & 0x0F);
      printf("%X", (unsigned)a);
    }
    printf("\n");
  }
}

int main(int argc, char** argv) {
  (void)argc; (void)argv;
  // 原 5 不对称字（41/42 号）：海（氵左、右侧密）、晚（日左、免右密）、
  //   慢（忄左、曼右密）、水、温（瓦片标签用字）
  dumpGlyph(0x6D77);  // 海
  dumpGlyph(0x665A);  // 晚
  dumpGlyph(0x6162);  // 慢
  dumpGlyph(0x6C34);  // 水
  dumpGlyph(0x6E29);  // 温
  // 复杂笔画：雾（雨+務 13 画）、踏（足+沓 15 画）、障（14 画）、踩（15 画）
  dumpGlyph(0x96FE);  // 雾
  dumpGlyph(0x8E0F);  // 踏
  dumpGlyph(0x969C);  // 障
  dumpGlyph(0x8E29);  // 踩
  // 左右结构：湿（氵+显）、晴（日+青）、锁（钅+索）
  dumpGlyph(0x6E7F);  // 湿
  dumpGlyph(0x6674);  // 晴
  dumpGlyph(0x9501);  // 锁
  // 上下结构：雷（雨+田）、雪（雨+彐）
  dumpGlyph(0x96F7);  // 雷
  dumpGlyph(0x96EA);  // 雪
  // 点/撇/捺/钩边缘细节：八（撇+捺）、录（彔钩笔）、认（言旁撇捺）、速（辶+点）
  dumpGlyph(0x516B);  // 八
  dumpGlyph(0x5F55);  // 录
  dumpGlyph(0x8BA4);  // 认
  dumpGlyph(0x901F);  // 速
  // 窄字形（w=8，奇数宽度口径：行字节数 = w*16/2，行首须落在高 nibble）
  dumpGlyph(0x00B0);  // °
  dumpGlyph(0x2103);  // ℃
  dumpGlyph(0x00B7);  // ·
  dumpGlyph(0x0030);  // 0（数字）
  dumpGlyph(0x0047);  // G（ASCII 字母）
  // 字库首/末字（偏移表边界）：% 为最低码点（off=0），：为最高码点（off=末尾）
  dumpGlyph(0x0025);  // %
  dumpGlyph(0xFF1A);  // ：
  // 空格（批 2 串分隔符，1-bit 同款全零字形，w=8）：解码须为全零 16 行
  dumpGlyph(0x0020);  // space
  // ASCII 混排串 "GPS信息" 其余用字（G 已在窄字形组）
  dumpGlyph(0x0050);  // P
  dumpGlyph(0x0053);  // S
  dumpGlyph(0x4FE1);  // 信
  dumpGlyph(0x606F);  // 息
  // 51 号封顶字（除息外 9 字）：黄金图须覆盖放置修正后的字形
  dumpGlyph(0x4E94);  // 五
  dumpGlyph(0x91CC);  // 里
  dumpGlyph(0x8FD4);  // 返
  dumpGlyph(0x7A0B);  // 程
  dumpGlyph(0x65E0);  // 无
  dumpGlyph(0x66F4);  // 更
  dumpGlyph(0x4EAE);  // 亮
  dumpGlyph(0x8017);  // 耗
  dumpGlyph(0x52A1);  // 务
  return 0;
}

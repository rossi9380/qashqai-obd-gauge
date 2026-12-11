// Adopted by Bodmer to support TFT_eSPI library.
// Font structures for newer Adafruit_GFX (1.1 and later).
//
// 二期改动：原版把 GFXglyph/GFXfont 包在 #ifdef LOAD_GFXFF 里，且该分支会
// #include 一整套 Fonts/GFXFF/*（本工程只拷了 FreeSans 9/12/18 三个字模，
// 其余文件不存在）。这里只保留两个结构体定义（无条件），字模文件另行
// #include（FreeSans9pt7b.h / FreeSans12pt7b.h / FreeSans18pt7b.h）。

#ifndef _GFXFONT_H_
#define _GFXFONT_H_

typedef struct { // Data stored PER GLYPH
  uint32_t bitmapOffset;     // Pointer into GFXfont->bitmap
  uint8_t  width, height;    // Bitmap dimensions in pixels
  uint8_t  xAdvance;         // Distance to advance cursor (x axis)
  int8_t   xOffset, yOffset; // Dist from cursor pos to UL corner
} GFXglyph;

typedef struct { // Data stored for FONT AS A WHOLE:
  uint8_t  *bitmap;      // Glyph bitmaps, concatenated
  GFXglyph *glyph;       // Glyph array
  uint16_t  first, last; // ASCII extents
  uint8_t   yAdvance;    // Newline distance (y axis)
} GFXfont;

#endif // _GFXFONT_H_

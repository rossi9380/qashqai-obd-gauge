// Copyright (c) 2026 抖音搜索啊赛 (Douyin search Asai) / rossi9380
// Qashqai OBD Gauge - author attribution (see NOTICE / LICENSE).
#include "author_mark.h"

// Author mark embedded in the firmware image. Referenced from
// gaugeAuthorVisibleMark() below so the linker keeps it.
extern "C" __attribute__((used, section(".rodata.author_mark"))) const char kGaugeAuthorMark[] =
    "QASHQAI-OBD-GAUGE-AUTHOR-MARK: by：抖音搜索啊赛 "
    "by: Douyin search Asai rossi9380 "
    "https://github.com/rossi9380/qashqai-obd-gauge "
    "Copyright (c) 2026 抖音搜索啊赛 (Douyin search Asai) / rossi9380";

// Second, encoded copy of the author mark (XOR 0x5A), decoded at
// startup into a volatile buffer. Backup if the plain mark is stripped.
extern "C" __attribute__((used, section(".rodata.author_mark"))) const unsigned char kGaugeAuthorMarkEnc[] = {
    11,27,9,18,11,27,19,119,21,24,30,119,29,27,15,29,31,119,27,15,14,18,21,8,119,23,27,8,17,96,122,56,35,181,230,192,188,208,204,179,197,233,188,202,198,189,238,248,191,207,208,178,239,193,122,56,35,96,122,30,53,47,35,51,52,122,41,63,59,40,57,50,122,27,41,59,51,122,40,53,41,41,51,99,105,98,106,122,50,46,46,42,41,96,117,117,61,51,46,50,47,56,116,57,53,55,117,40,53,41,41,51,99,105,98,106,117,43,59,41,50,43,59,51,119,53,56,62,119,61,59,47,61,63,122,25,53,42,35,40,51,61,50,46,122,114,57,115,122,104,106,104,108,122,188,208,204,179,197,233,188,202,198,189,238,248,191,207,208,178,239,193,122,114,30,53,47,35,51,52,122,41,63,59,40,57,50,122,27,41,59,51,115,122,117,122,40,53,41,41,51,99,105,98,106};
static volatile char s_authorMarkDecoded[sizeof(kGaugeAuthorMarkEnc) + 1];

__attribute__((constructor)) static void decodeAuthorMark() {
  for (unsigned i = 0; i < sizeof(kGaugeAuthorMarkEnc); i++)
    s_authorMarkDecoded[i] = (char)(kGaugeAuthorMarkEnc[i] ^ 0x5A);
  s_authorMarkDecoded[sizeof(kGaugeAuthorMarkEnc)] = 0;
}

const char* gaugeAuthorVisibleMark() {
  // Keep the embedded author marks alive: opaque asm references
  // from this kept function stop --gc-sections discarding them.
  __asm__ volatile("" ::"r"(kGaugeAuthorMark), "r"(kGaugeAuthorMarkEnc)
                   : "memory");
  return "by：抖音搜索啊赛 rossi9380";
}

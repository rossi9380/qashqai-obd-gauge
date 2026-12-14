// fix25 GPS 全信息页: GSA/HDOP/分星座/信号柱解析镜像 + 轨迹等比缩放
// + 小指南针门控 (fix25b 停车位置取消) + 真实源码检查 (防镜像漂移)。
#include <cstdio>
#include <cstdint>
#include <cstring>
#include <cstdlib>
#include <cmath>
#include <fstream>
#include <sstream>
#include <string>
static int pass = 0, fail = 0;
#define CHECK(c, n) do { if (c) pass++; else { fail++; printf("FAIL: %s\n", n); } } while (0)
static std::string readFile(const std::string& p) {
  std::ifstream f(p); if (!f) return "";
  std::ostringstream ss; ss << f.rdbuf(); return ss.str();
}
static bool has(const std::string& s, const char* t) { return s.find(t) != std::string::npos; }
static bool splitField(const char* line, int idx, char* out, int outLen) {
  int cur = 0, p = 0;
  for (int i = 0; line[i] && cur <= idx; i++) {
    if (line[i] == ',' || line[i] == '*') {
      if (cur == idx) { out[p] = 0; return true; }
      cur++; p = 0; continue;
    }
    if (cur == idx && p < outLen - 1) out[p++] = line[i];
  }
  if (cur == idx) { out[p] = 0; return true; }
  out[0] = 0; return false;
}
// 镜像 parseGsa 计数逻辑
static void parseGsaMirror(const char* line, int& type, int& cntGps, int& cntBds) {
  char f[16]; type = 0; cntGps = 0; cntBds = 0;
  if (splitField(line, 2, f, sizeof f) && f[0]) type = atoi(f);
  int sysId = 0;
  if (splitField(line, 18, f, sizeof f) && f[0]) sysId = atoi(f);
  bool isGps = line[1] == 'G' && line[2] == 'P';
  bool isBds = (line[1] == 'G' && line[2] == 'B') || (line[1] == 'B' && line[2] == 'D');
  bool isGn = line[1] == 'G' && line[2] == 'N';
  for (int i = 3; i <= 14; i++) {
    if (!splitField(line, i, f, sizeof f) || !f[0]) continue;
    int prn = atoi(f); if (prn <= 0) continue;
    if (isGps || sysId == 1) cntGps++;
    else if (isBds || sysId == 4) cntBds++;
    else if (isGn) {
      if (prn >= 1 && prn <= 32) cntGps++;
      else if (prn >= 201 && prn <= 237) cntBds++;
    }
  }
}
int main(int argc, char** argv) {
  std::string gauge = argc > 1 ? argv[1] : "../main/boards/es3n28p-gauge/gauge";
  int type, cg, cb;
  parseGsaMirror("$GNGSA,A,3,05,12,18,25,29,31,201,205,210,215,220,,,,1.2,0.9,0.8*00", type, cg, cb);
  CHECK(type == 3 && cg == 6 && cb == 5, "GNGSA 3D GPS6 BDS5 by PRN range");
  parseGsaMirror("$GPGSA,A,2,05,12,18,,,,,,,,,,2.0,1.5,1.3*00", type, cg, cb);
  CHECK(type == 2 && cg == 3 && cb == 0, "GPGSA 2D GPS3");
  parseGsaMirror("$GBGSA,A,3,01,03,07,11,23,,,,,,,,1.4,1.0,0.9,4*00", type, cg, cb);
  CHECK(type == 3 && cg == 0 && cb == 5, "GBGSA BDS5 sysId4");
  parseGsaMirror("$GNGSA,A,1,,,,,,,,,,,,,99.99,99.99,99.99*00", type, cg, cb);
  CHECK(type == 1 && cg == 0 && cb == 0, "GSA no fix");
  // HDOP 门控镜像: quality>0 且 0<hdop<50
  auto hdopOk = [](int q, float h) { return q > 0 && h > 0 && h < 50; };
  CHECK(hdopOk(1, 0.9f) && !hdopOk(0, 0.9f) && !hdopOk(1, 99.99f), "HDOP gate");
  // 信号柱降序前8镜像
  {
    uint8_t bars[8] = {0}; int barN = 0;
    int vals[] = {24, 38, 30, 36, 22, 34, 28, 40, 26, 32};
    for (int v : vals) {
      int pos = barN < 8 ? barN : 7;
      if (barN == 8 && v <= bars[7]) continue;
      while (pos > 0 && bars[pos - 1] < v) { if (pos < 8) bars[pos] = bars[pos - 1]; pos--; }
      bars[pos] = (uint8_t)v; if (barN < 8) barN++;
    }
    CHECK(barN == 8 && bars[0] == 40 && bars[7] == 26, "SNR bars top8 desc");
  }
  // 轨迹等比缩放镜像: 包围盒 fit, 纵横比不变, 远距自动缩小
  auto project = [](double la, double lo, double minLa, double maxLa,
                    double minLo, double maxLo, int& x, int& y) {
    const int px0 = 11, px1 = 123, py0 = 40, py1 = 161;
    double midLa = (minLa + maxLa) / 2, cosLa = cos(midLa * M_PI / 180);
    double spanLa = fmax(maxLa - minLa, 0.0005);
    double spanLo = fmax((maxLo - minLo) * cosLa, 0.0005);
    double scale = fmin((px1 - px0) / spanLo, (py1 - py0) / spanLa);
    double cLa = midLa, cLo = (minLo + maxLo) / 2;
    x = (px0 + px1) / 2 + (int)((lo - cLo) * cosLa * scale);
    y = (py0 + py1) / 2 - (int)((la - cLa) * scale);
  };
  {
    int x1, y1, x2, y2;
    // 近距 1km 方框: 应占满一维
    project(22.3781, 107.3716, 22.3781, 22.3871, 107.3716, 107.3813, x1, y1);
    project(22.3871, 107.3813, 22.3781, 22.3871, 107.3716, 107.3813, x2, y2);
    CHECK(x2 - x1 >= 70 && y1 - y2 >= 60, "near track fills map");
    // 远距 100km: 同样 fit 进框 (自动缩小比例), 不出界
    project(22.3781, 107.3716, 22.3781, 23.2781, 107.3716, 108.3416, x1, y1);
    project(23.2781, 108.3416, 22.3781, 23.2781, 107.3716, 108.3416, x2, y2);
    CHECK(x1 >= 11 && x2 <= 123 && y2 >= 40 && y1 <= 161, "far track auto-scales in box");
    // 等比: 正方形经纬度跨度 (已 cos 修正) 像素跨度比接近 1
    project(22.0, 107.0, 22.0, 22.09, 107.0, 107.097, x1, y1);
    project(22.09, 107.097, 22.0, 22.09, 107.0, 107.097, x2, y2);
    double ratio = (double)(x2 - x1) / (y1 - y2);
    CHECK(ratio > 0.85 && ratio < 1.18, "aspect ratio preserved");
  }
  // 小指南针门控镜像: 定位+航向有效+车速>=5 才转, 否则灰停北 (bucket -1)
  auto bucket = [](bool fix, bool cv, float spd, float course) {
    return (fix && cv && spd >= 5.0f) ? (int)(course / 3.0f) : -1;
  };
  CHECK(bucket(true, true, 76, 73) == 24, "compass turns at speed");
  CHECK(bucket(true, true, 3, 73) == -1, "compass grey north low speed");
  CHECK(bucket(false, false, 0, 0) == -1, "compass grey north no fix");
  // 真实源码检查
  std::string sensors = readFile(gauge + "/sensors.cpp");
  std::string vb = readFile(gauge + "/vbpages.cpp");
  std::string data = readFile(gauge + "/data.h");
  std::string store = readFile(gauge + "/store.cpp");
  std::string main = readFile(gauge + "/main.cpp");
  CHECK(has(sensors, "parseGsa") && has(sensors, "\"GSA\""), "firmware parses GSA");
  CHECK(has(sensors, "gpsHdopValid") && has(sensors, "quality > 0"), "firmware HDOP gate");
  CHECK(has(sensors, "gpsSnrBars") && has(sensors, "snrCycleList"), "firmware per-sat SNR bars");
  CHECK(has(sensors, "gpsViewGps") && has(sensors, "gpsUsedBds"), "firmware constellation split");
  CHECK(!has(data, "parkLatE6") && !has(store, "storeSaveParkPosition") &&
        !has(main, "storeSaveParkPosition"), "fix25b parking removed");
  CHECK(has(store, "remove(\"parkLat\")"), "fix25b park orphan keys cleaned");
  CHECK(has(vb, "bh = 140"), "fix25b track map enlarged");
  CHECK(has(vb, "pdVal(VB_S_G_SPD, 138, 46"), "fix25b speed digit gap");
  CHECK(has(vb, "vbGpsTrackMap") && has(vb, "cosLat"), "track map equal-ratio fit");
  CHECK(has(vb, "小指南针") && has(vb, "EXT_RED") && has(vb, "灰停北"), "mini compass red/white grey-north");
  CHECK(has(vb, "时间源") && has(vb, "clkSource"), "time source display");
  CHECK(has(vb, "OBD %.0f") && has(vb, "差 %+.0f"), "OBD speed compare diff");
  CHECK(has(vb, "定位正常 · %uD") && has(vb, "精度 HDOP"), "fix type + HDOP card");
  // SHOT 实测字体修复: ASCII 混排 FreeSans + 斗字入字库
  std::string font = readFile(gauge + "/font_cjk.h");
  CHECK(has(vb, "vbGpsDrawMixed") && has(vb, "PF_FS9"), "ASCII mixed FreeSans");
  CHECK(has(font, "0x6597"), "dou glyph in CJK font");
  printf("test_fix25: %d pass, %d fail\n", pass, fail);
  return fail ? 1 : 0;
}

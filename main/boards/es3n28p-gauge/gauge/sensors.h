// Copyright (c) 2026 抖音搜索啊赛 (Douyin search Asai) / rossi9380 - Qashqai OBD Gauge (see NOTICE / LICENSE)
// ============================================================
// GPS (ATGM336H, UART0 IO43/IO44, 9600 NMEA) + DS18B20 (IO2)
// ============================================================
#pragma once
#include "data.h"

void gpsBegin(bool wakeModule = true);  // Serial0 9600, 模块默认 1Hz 输出 (fix15 删无效 PMTK 句, 见 sensors.cpp); wakeModule=false 时不发唤醒句 (静默核查保持待机)
void gpsStandby();   // 睡前发 $PCAS12,65535 待机 (约 18 小时, 每次进休眠续期)
void gpsWake();      // 发 $PCAS06,0 查询句唤醒待机中的模块 (任意命令可唤醒)
void gpsTask();      // 读串口行并解析 RMC/GGA/GSV, 更新 g_vd + 里程累计
uint32_t gpsLastFixMs(void);  // P1-42: 最后一次有效定位更新时间 (millis), 供 main.cpp 里程积分用;
                              // 与 g_vd.gpsLastMs (超时丢星判定) 不同, 不要混淆
// GPS-FIX 2026-12-08: NMEA 接收统计 (区分"模块没接/没数据"与"有数据但没定位")。
// rxOk = 校验通过的 NMEA 句数, rxBad = 行完整但校验失败的句数, rxBytes = 串口读到的总字节数。
struct GpsStats { uint32_t rxOk, rxBad, rxBytes; };
GpsStats gpsStats(void);
// fix17: GPSRAW 诊断转发。seconds>0 开启限时转发 (上限 120 秒, 到时自动关),
// seconds==0 立即关闭。默认关; 转发走 USB Serial 带 [GPSRAW] 前缀,
// 含校验失败句 (定性天线/接线用), 不影响解析与定位逻辑。
void gpsRawForward(uint32_t seconds);
bool gpsRawForwardActive(void);
void dsBegin();      // 1-Wire 初始化
void dsTask();       // 异步转换: 启动 -> 750ms 后读数, 更新 g_vd.cabinTemp

// TMP-3 (V-A.3): DS18B20 故障原因码, 供新诊断页面温度区显示。
// 六种失败各置其一, 成功读数后回 NONE; 计数为自上电累计 (不清零)。
enum DsError : uint8_t {
  DS_ERR_NONE = 0,          // 无故障 (最近一次读数成功, 或尚未读过)
  DS_ERR_NO_DEVICE = 1,     // 启动转换时 owReset 无应答 (感应器未接/断线)
  DS_ERR_READ_NO_DEVICE = 2,// 读数时 owReset 无应答 (读数中途掉线)
  DS_ERR_CRC = 3,           // Scratchpad CRC-8 失败
  DS_ERR_ALL_ZERO = 4,      // 整包 9 字节全零 (总线短路特征)
  DS_ERR_POWER_ON = 5,      // raw==0x0550 上电复位假值 (85°C)
  DS_ERR_OUT_OF_RANGE = 6,  // 换算后超出 -55~+125°C 满量程
  DS_ERR_N = 7              // 原因种数 (哨兵, 不作原因码)
};
DsError dsLastError(void);            // 最近一次失败的原因 (成功后为 NONE)
uint32_t dsErrorCount(DsError e);     // 该原因累计失败次数 (NONE/非法枚举返回 0)
uint8_t dsFailCount(void);  // DS18B20 当前连续失败次数 (0=新鲜或已清 valid, 1-2=正显保持旧值)

// fix29 A组: GPS 跳点门控参数 (里程积分用, sensors.cpp)。
// 单步位移上限 = 时间间隔 x 合理最高速 + 余量: 60m/s=216km/h 已高于
// 本车极速, 30m 余量覆盖两端定位误差; 超限判跳点, 不计里程、不更新
// 锚点。HDOP 已解析 (GGA 字段 8): 有效且 >5 (精度差) 时本笔定位不进
// 里程/锚点; HDOP 无效 (无 GGA/已过期清 valid) 时不凭空否决真实定位,
// 只靠速度门控。被拒定位若自成一条合理轨迹持续 >=4 秒 (锚点已错/
// 定位整体偏移), 只重建锚点不补计跳跃距离 (宁少计, 不编里程)。
static constexpr double GPS_STEP_MAX_SPEED_MPS = 60.0;
static constexpr double GPS_STEP_MARGIN_M = 30.0;
static constexpr float GPS_HDOP_MAX_FOR_TRIP = 5.0f;
static constexpr uint32_t GPS_JUMP_REANCHOR_MS = 4000;
// fix30: <=90m 单点尖峰门。速度门 60m/s+30m 余量在 1Hz 下放行
// 90m 单步, 一笔尖峰去+回各计一次虚增 ~180m。步长明显超过
// 车速预期 (max(OBD,GPS 速度)x间隔+15m, 且 >20m) 时先扣住一笔
// 不计、不动锚点: 下一笔回到原轨迹=尖峰丢弃按弦长计; 下一笔
// 与扣住点衔接=真位移 (隧道出口等) 按锚点弦长计。宁少计一秒,
// 不编尖峰里程。
static constexpr double GPS_SPIKE_MIN_M = 20.0;
static constexpr double GPS_SPIKE_MARGIN_M = 15.0;

// 轨迹点 (遥测页用, 只留本趟, PSRAM)。fix29 A组: 600 点满后隔点抽稀
// (保留全程形状, 最近轨迹仍按原间隔记录) 继续记, 不再停记。
struct TrackPt { float lat, lon; uint8_t spd; };
extern TrackPt* g_track;
extern uint16_t g_trackN;
extern uint16_t g_trackCap;
void trackAdd(float lat, float lon, uint8_t spd);
void trackClear();

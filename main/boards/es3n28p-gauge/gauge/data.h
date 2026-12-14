// Copyright (c) 2026 抖音搜索啊赛 (Douyin search Asai) / rossi9380 - Qashqai OBD Gauge (see NOTICE / LICENSE)
// ============================================================
// 逍客 OBD 仪表 v1.0 - 共享数据模型
// 板子: LCDWiki ES3N28P (ESP32-S3 N16R8, ILI9341 320x240)
// ============================================================
#pragma once
#include <Arduino.h>
#include <stdint.h>

// ---------------- OBD PID 表 (Mode 01) ----------------
struct PidInfo {
  uint8_t pid;
  float value;      // 换算后数值
  bool valid;       // 最近一次读到有效值
  uint8_t failCnt;  // 连续失败次数 (>=3 判为探测失败, 按规格打叉)
  uint32_t lastPoll;
  uint32_t lastOkMs;  // 最近一次成功读到该 PID 的时刻 (ms, 供里程积分等用)
  uint16_t intervalMs;
};

// PID 索引 (对应 pids[] 顺序, 见 obd.cpp)
// 2026-12-02 第二轮更新: 删大气压 0x33 / 燃油系统 0x03 / 绝对负荷 0x43 /
// 相对油门 0x45 / 指令当量比 0x44 / 催化温度 0x3C / 蒸发压力 0x32
// 2026-12-11 诊断追加: P_MIL (Mode 01 PID 0x01, 故障灯, 4 字节响应,
// 只取 A 字节 bit7; 见 obd.cpp cvMil)。追加在末尾, 已有索引不动。
enum PidIdx {
  P_RPM = 0, P_SPEED, P_COOLANT, P_VOLT, P_MAP, P_INTAKE_T, P_TIMING,
  P_THROTTLE, P_LOAD, P_MAF, P_PEDAL, P_STFT, P_LTFT,
  P_O2B1, P_O2B2, P_THR_CMD, P_LAMBDA,
  P_FUEL_RATE, P_RAIL_PRESS, P_FUEL_LEVEL, P_AMB_TEMP,
  P_RUNTIME, P_MIL,
  PID_N  // 23
};

// ---------------- 车辆实时数据 ----------------
struct VehicleData {
  // OBD 原始值 (由 obd.cpp 填充)
  float rpm = 0, speed = 0, coolant = 0, voltage = 0;
  float mapKpa = 0;        // 进气歧管绝对压力 kPa
  float intakeTemp = 0, timing = 0, throttle = 0, load = 0, maf = 0;
  float pedal = 0, stft = 0, ltft = 0, o2b1 = 0, o2b2 = 0;
  float thrCmd = 0, lambda_ = 0;
  float fuelRate = 0, railPress = 0, fuelLevel = 0;  // railPress 单位 kPa (0x23, (A*256+B)*10)
  float ambTemp = 0, runtimeS = 0;
  bool    linked = false;  // ECU 已连上 (最近 2s 内收到响应)
  bool    everLinked = false;
  bool    engineOn = false;  // 转速 > 0

  // 派生量
  float torque = 0;        // 有效扭矩 N·m (优先 UDS 真扭矩, 否则负荷 x 2.0 估算: 负荷% x 2.0, 满负荷 100% 对应 200 N·m)
  float torqueEst = 0;     // 估算扭矩 = 负荷 x 2.0 (main.cpp: torqueEst = load * 2.0f)
  float instFuel = 0;      // 瞬时油耗 L/100km (MAF 估算)
  float avgFuel = 0;       // 平均油耗 L/100km (本趟累计)

  // UDS Mode 0x22 / 0x21 自定义 DID (未验证: 有回复才显示, 否则打叉)
  // 扭矩是 ECU 扭矩模型输出 (转速+负荷算出), 不是传感器实测, 别当标定数据
  float realTorque = 0;    // 22 1214 TCM 7E1, x/10 N·m
  bool  realTorqueValid = false;
  // 2026-12-10 fix1 (GPT 27 段第二轮): 真实扭矩独立更新时间戳 (ms)。
  // 只在收到并成功解析一帧有效真实扭矩响应时刷新 (applyUds case 0);
  // 发请求、超时、解析失败、长度不符都走不到那里, 不刷新。
  // 与 realTorqueValid 的区别: valid 只在 UDS 轮询 3 次失败/进监听时才清,
  // 轮询循环本身停转 (如仪表任务被饿死) 时 valid 滞留真、值冻结;
  // realTorqueMs 让消费方能按 wall-clock 判新鲜度 (见 realTorqueFresh)。
  uint32_t realTorqueMs = 0;
  float steerAngle = 0;    // 22 1208 ABS 740, x/10 度 (有符号)
  bool  steerValid = false;
  bool  brakeOn = false;   // 22 1305 刹车开关 bit5 (ABS)
  bool  brakeValid = false;
  float cvtTemp = 0;       // 22 110C TCM 7E1, x-40 摄氏度
  bool  cvtTempValid = false;
  float gearRatio = 0;     // 22 2C04 ECM 7E0, 速比 (原始值/100, 未验证)
  bool  gearValid = false;
  float fuelRemainL = 0;   // 22 1186 ECM 7E0, x L
  bool  fuelRemainValid = false;
  // 第 3 页新增 (OBDb 已验证)
  float tireBar[4] = {0, 0, 0, 0};  // 22 0201-0204 TPMS 758, x/4 psi -> bar
  bool  tireValid[4] = {false, false, false, false};  // 顺序 FL/FR/RL/RR, 待上车核对
  float vvtOilTemp = 0;    // 22 111F ECM 7E0, x-50 摄氏度 (OBDb 已验证)
  bool  vvtOilValid = false;
  // 第 4 页车身 (UDS)
  bool  handbrake = false;  // 22 2079 bit3 (ECM 7E0)
  bool  handbrakeValid = false;
  bool  reverseGear = false;  // 22 2079 bit6 (ECM 7E0), 备用: 0x41F=2
  bool  reverseValid = false;
  float cruiseSet = 0;     // 22 122B ECM 7E0, x*9/160 km/h (OBDb 已验证, 0=未设定)
  bool  cruiseSetValid = false;
  uint16_t brakePressRaw = 0;  // 22 1209 ECM 7E0, 制动总泵压力原始值 (换算未给出)
  bool  brakePressValid = false;
  // 第 8 页 CVT 与动力 (CVTz50 已验证)
  uint16_t slipRpm = 0;    // 21 01 TCM 7E1, x rpm (Mode 0x21)
  bool  slipValid = false;
  uint32_t cvtDeter = 0;   // 21 03 TCM 7E1, 劣化计数 (>210000 提示换油)
  bool  cvtDeterValid = false;
  float secPressMPa = 0;   // 22 110A TCM 7E1, x*25 kPa -> MPa (从动轮)
  bool  secPressValid = false;
  float priPressMPa = 0;   // 22 110B TCM 7E1, x*25 kPa -> MPa (主动轮)
  bool  priPressValid = false;
  float linePressMPa = 0;  // 22 110E TCM 7E1, x*25 kPa -> MPa (主油压)
  bool  linePressValid = false;
  float oilTemp2095 = 0;   // 22 2095 ECM 7E0, x*3/4-48 摄氏度 (未验证)
  bool  oilTemp2095Valid = false;
  bool  acComp = false;    // 22 1307 ECM 7E0, 空调压缩机 (未验证, 暂按 bit0)
  bool  acCompValid = false;
  bool  coolFan = false;   // 22 1313 ECM 7E0, 冷却风扇 (未验证, 暂按 bit0)
  bool  coolFanValid = false;

  // 故障码 (Mode 03)
  uint8_t dtcCount = 0;
  char dtcCodes[6][6];     // "P0301" 等, 最多 6 个 (单帧上限 3 个, 预留)
  uint32_t dtcReadMs = 0;
  bool dtcReadOk = false;    // 本次读取是否成功收到有效 0x43 帧
  bool dtcIncomplete = false;  // 本次结果是否不完整 (窗口内收到多帧首帧, 须按"未知"而非"0 码"处理)
  uint8_t dtcNegNrc = 0;  // 本轮 Mode 03 否定响应 NRC (0=未见否定响应；否则为最近一次 NRC)

  // DS18B20 车内温度
  float cabinTemp = 0;
  bool  cabinValid = false;

  // GPS
  bool  gpsFix = false;
  uint8_t gpsSats = 0;       // GGA 定位用卫星数 (有定位才可信)
  // GPS-FIX 2026-12-08: GSV 可见卫星数。室内无定位时 GGA 用星数为 0、
  // 但模块仍在收星 (GSV 有星可视), 该数是"模块在工作"的唯一信号证据；
  // 只由 GSV 刷新, 5 秒无数据超时随 gpsClearStale() 清零 (不残留)。
  uint8_t gpsSatsInView = 0; // GSV 可见卫星总数 (fix15: 多星座按 talker 求和)
  uint8_t gpsSnrMax = 0;     // fix15: GSV 最强卫星 SNR (dB-Hz, 0=无信号数据)
  // fix25 GPS 全信息页: 全部来自真实 NMEA, 无句/超时清 valid, 显示 --。
  float gpsHdop = 0;             // GGA 字段 8
  bool gpsHdopValid = false;
  uint8_t gpsFixType = 0;        // GSA 字段 2: 1=无定位 2=2D 3=3D
  bool gpsFixTypeValid = false;
  uint8_t gpsUsedGps = 0;        // GSA 定位用星: GPS
  uint8_t gpsUsedBds = 0;        // GSA 定位用星: 北斗
  bool gpsUsedConstValid = false;
  uint8_t gpsViewGps = 0;        // GSV 可见: GPS
  uint8_t gpsViewBds = 0;        // GSV 可见: 北斗
  uint8_t gpsSnrBars[8] = {0};   // GSV 每星 SNR 降序前 8 (0=无此星/无 SNR)
  uint8_t gpsSnrBarN = 0;
  float gpsSpeed = 0;      // km/h (真速度)
  float gpsAlt = 0;
  double gpsLat = 0, gpsLon = 0;
  uint8_t gpsHour = 0, gpsMin = 0, gpsSec = 0;
  uint8_t gpsDay = 0, gpsMon = 0;
  uint16_t gpsYear = 0;
  bool  gpsTimeValid = false;
  uint32_t gpsLastMs = 0;
  // fix21b 统一时钟 (GPS/网络互为兜底, 见 clocksrc.h): 显示层读 clk*,
  // GPS 页/诊断页仍读 gps* 原始值。clkValid=false (从未校准) 显 --,
  // clkCalibrated=false 表示源已断、时钟自由运行 (时间仍走, 不冻结)。
  bool  clkValid = false;
  bool  clkCalibrated = false;
  uint8_t clkSource = 0;  // 0 无 1 GPS 2 网络
  uint8_t clkHour = 0, clkMin = 0, clkSec = 0;  // 北京时间
  uint8_t clkDay = 0, clkMon = 0;
  uint16_t clkYear = 0;
  uint32_t clkEpoch = 0;  // UTC epoch 秒
  // V-B: RMC 对地航向 (度, 真北, 0-359)。只在移动时可信: 静止时模块输出
  // 空字段或旧值, gpsCourseValid=false 时罗盘不画箭头, 不得伪造方向。
  float gpsCourse = 0;
  bool  gpsCourseValid = false;

  // 行程 (本趟)
  float tripKm = 0;
  uint32_t tripSec = 0;
  float tripMaxSpeed = 0;  // GPS 真速度最高
  float tripMaxRpm = 0;
  float tripMaxCoolant = 0;
  float tripFuelL = 0;     // 本趟耗油 L
  uint32_t harshAccel = 0, harshBrake = 0;
  float lastSpeedMs = 0;   // 上次车速 (m/s, 用于急加速/急刹判断)
  uint32_t lastSpeedMsAt = 0;

  // 0-100 计时
  bool  accelTiming = false;
  uint32_t accelStartMs = 0;
  float accelResult = 0;   // 上次 0-100 用时 s (0=无)
  float accelBest = 0;     // 最快 0-100 用时 s (0=无, 行车电脑页用)
  bool  accelDone = false;
  float tripMaxObdSpeed = 0;  // 本趟 OBD 车速最高 (GPS 无信号时兜底)

  // 暖车
  bool  warmActive = false;   // 冷启动暖车中
  uint32_t engineStartMs = 0; // 发动机启动时刻
  bool  warmBuzzed = false;

  // 电瓶
  float battRestV = 0;     // 每日首次启动静置电压
  float battCrankMinV = 0; // 打火最低电压
  bool  battSampledToday = false;
};

// ---------------- CAN 广播帧状态 (opendbc DBC 解码, 见 canbus.cpp) ----------------
// 每帧记"听到时间": 2 秒内没再听到算掉线, 相关瓦片打叉.
// 注意: DBC 证明信号在总线上, 但 OBD 口后有无网关过滤上车才知道.
struct CanBroadcast {
  // 0x453 灯光
  bool blinkerL = false, blinkerR = false, headlight = false;
  uint32_t t453 = 0; bool heard453 = false;
  // 0x454 车门/尾门/刹车灯/刹车踏板
  bool doorOpen[4] = {false, false, false, false};  // FL/FR/RL/RR
  bool bootOpen = false, brakeLight = false, brakePedal = false;
  uint32_t t454 = 0; bool heard454 = false;
  // 0x41F 挡位
  int8_t gear = -1;  // 1=P 2=R 3=N 4=D 6=L, -1=未知
  bool sports = false;
  uint32_t t41F = 0; bool heard41F = false;
  // 2026-12-11 诊断追加 (P2-24a 实现): 最近一次收到的 0x454 / 0x41F 原始帧
  // (只读快照, 供诊断页 RAW 行显示; canbusDecode 内随解码更新, canbusReset
  // 随 g_bc 一起清零; 不改接收逻辑)。454 为 8 字节, 41F 为 2 字节。
  uint8_t raw454[8] = {0};
  uint8_t raw41F[2] = {0};
  // 0x002 转向角 / 0x185 转向角2+方向盘扭矩
  float steerAngleBc = 0; float steerRate = 0;
  float steerAngle2 = 0, steerTorque = 0;
  uint32_t t002 = 0, t185 = 0; bool heard002 = false, heard185 = false;
  // 0x29A / 0x285 轮速 (km/h)
  float wheelFL = 0, wheelFR = 0, wheelRL = 0, wheelRR = 0;
  uint32_t t29A = 0, t285 = 0; bool heard29A = false, heard285 = false;
  // 0x15C 油门 (DBC 无换算, raw 0-1023 按满量程显示 %)
  float gasPct = 0; uint16_t gasRaw = 0;
  uint32_t t15C = 0; bool heard15C = false;
  // 0x1C3 刹车压力 raw (DBC 无换算) / 0x20B 刹车踏板
  uint16_t brakePressBc = 0; bool brakeActive = false;
  uint32_t t1C3 = 0; bool heard1C3 = false;
  bool brakePedal20B = false; uint32_t t20B = 0; bool heard20B = false;
  // 0x292 纵向加速度 / 0x299 ESP
  float roughAccel = 0; uint32_t t292 = 0; bool heard292 = false;
  bool espDisabled = false; uint32_t t299 = 0; bool heard299 = false;
  // 0x4F9 安全带: 位定义未在公开 DBC 镜像中确认, v1.0 只记听到+原始数据
  bool heard4F9 = false; uint32_t t4F9 = 0; uint8_t raw4F9[8] = {0};
  bool seatbeltLatched = false; bool seatbeltKnown = false;  // 标定后启用
};
extern CanBroadcast g_bc;

// ---------------- 全局状态 ----------------
extern VehicleData g_vd;

// 页面 (12 页: 公路之王 / 机车风 / V-B 弧形/弧形新页 / 转速页 /
// 健康/GPS / GT7 2 套主题 GT3/Retro / 简表 / 小智 / 系统诊断)
// fix8 2026-12-11: King 变体页与 Radar 页整页删除 (用户令)。
// fix9 2026-12-11: 新增转速页 (头像四档联动)。
// fix10 2026-12-11: HUD 主页整页删除 (用户看渲染图说不要), 转速页保留。
// 新页序: 0 King / 1 Moto / 2 Arc / 3 Arc 新页 / 4 转速页 /
// 5 Health / 6 GPS / 7 GT3 / 8 Retro / 9 简表 / 10 小智 / 11 诊断。
// GT3/Retro 仍连续, gt7Draw(p - PAGE_GT3) 自动适配。存量迁移见 store.cpp
// (目标 pageVer==8; ver3/ver4/ver5/ver6/ver7 分支一次映射到 12 页, 被删页折相邻)。
enum PageId : uint8_t {
  PAGE_KING = 0, PAGE_MOTO,  // 0 King / 1 Moto
  PAGE_VB_ARC, PAGE_VB_ARC2, PAGE_TACH,  // 2 Arc / 3 弧形新页 / 4 转速页
  PAGE_VB_HEALTH, PAGE_VB_GPS,  // 5 Health / 6 GPS
  PAGE_GT3, PAGE_RETRO,  // 7 GT3 / 8 Retro (Radar 已删)
  PAGE_SIMPLE,   // 9: 简表页
  PAGE_XIAOZHI,  // 10: 二期小智页 (短按循环内, 长按 1 秒唤醒对话)
  PAGE_DIAG,     // 11: 系统诊断页
  PAGE_COUNT,  // 12
  // fix8 已删页哨兵 (不在页表内, g_page 永不取此值; 保留绘制代码不可达,
  // 避免大改 King/GT7 锁定页代码; King 底图数据已删省 Flash)。
  PAGE_KING_CYBER = PAGE_COUNT,
  PAGE_RADAR = PAGE_COUNT + 1,
};
extern uint8_t g_page;          // 当前页
extern bool    g_selfTest;      // 开机自检进行中
extern uint32_t g_selfTestStart;
extern uint32_t g_gray4MissingCount;  // 43 号：灰度字库缺字累计次数（问候语用字已全在库，正常为 0）
extern bool    g_night;         // 夜间模式 (屏幕亮度 80%，RGB 灯同规则)
extern uint8_t g_brightness;    // 当前背光占空比 0-255

// 模式: 正常仪表 / CAN 监听
enum RunMode : uint8_t { MODE_NORMAL = 0, MODE_CAN_LISTEN };
extern RunMode g_mode;

// NVS 累计 (store.cpp)
struct PersistData {
  uint8_t  lastPage = 0;
  float    odoKm = 0;        // 累计里程 km (仪表累计)
  float    totalFuelL = 0;   // 累计耗油 L
  uint8_t  birthMonth = 0, birthDay = 0;  // 生日 (未提供=0)
  uint32_t lastGpsEpoch = 0; // 上次保存的 GPS 时间 (秒)
  float    battRestV = 0;
  float    battCrankMinV = 0;
  // ---- 二期 B 组驾驶扩展 (2026-12-10, 新键, 缺键即默认值 0/-1, 无需迁移) ----
  uint32_t accelBestMs = 0;   // 0-100 最好成绩 ms (0=无; 行车电脑重置/熄火不丢)
  uint32_t accelLastMs = 0;   // 0-100 最近一次 ms (0=无)
  float    battRestMean = 0;  // 静置电压历史均值 (趋势预警用)
  uint32_t battRestCount = 0; // 静置电压样本数
  float    battLastRestV = 0; // 最近一次静置电压 (0=无样本)
  float    battLastCrankV = 0;  // 最近一次打火最低电压 (0=无样本)
  float    fuelLastTank = -1; // 上一箱油耗 L/100km (-1=无上一箱可算)
  uint8_t  cornerSig[4] = {0, 1, 2, 3};  // 保留字段 (CarCYD 页已删, 暂不用)
  uint8_t  gaugeSig[6] = {0, 1, 2, 3, 4, 5};  // 保留字段 (CarCYD 页已删, 暂不用)
};
extern PersistData g_persist;

// (2026-12-10 fix1: 行车电脑手动重置确认入口已删, tripResetAll() 随之删除;
//  本趟数据仍在发动机启动边沿自动清零, 见 main.cpp 发动机启动分支。)

// 颜色 (RGB565)
#define C_BG      0x0000
#define C_PANEL   0x1082
#define C_EDGE    0x4208
#define C_TEXT    0xE73C
#define C_DIM     0x8C51
#define C_GOLD    0xFE00
#define C_AMBER   0xFD20
#define C_GREEN   0x07E0
#define C_RED     0xF800
#define C_BLUE    0x3D7D   // 车速 0-40 蓝 (59,130,246)
#define C_SKY     0x3D7E   // 天蓝近似, 见 speedColor()
#define C_TEAL    0x2DEB   // 运行时间青 (45,212,191)
#define C_ORANGE  0xFCA0

uint16_t rgb565(uint8_t r, uint8_t g, uint8_t b);
uint16_t speedColor5(float kmh);   // 车速五段色 (第1页规则)
uint16_t speedColorMoto(float kmh); // 机车页五段色 (>=125 红)
uint16_t coolantColor(float c);
uint16_t voltColor(float v);
uint16_t intakeColor(float kpa);   // 进气表压
uint16_t rpmColor(float rpm);
uint16_t graphiteSpeedColor(float kmh); // 遥测页石墨橙五段

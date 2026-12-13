// Copyright (c) 2026 抖音搜索啊赛 (Douyin search Asai) / rossi9380 - Qashqai OBD Gauge (see NOTICE / LICENSE)
// ============================================================
// 小智页 v17 仪表盘式（第 10 页，二期）
// 布局 320×240：顶栏（小智状态 + 车速转速 + 日期农历）/ 左栏（大时间 +
// 星期 + 车内温度 + 日落 + 猫）/ 右上天气卡 / 右下车辆 + 家里双卡。
// 绘制：帧内缓存，只重画变化的区域（与 GT7 页同款做法，不整屏清刷，
// 配合帧缓冲脏矩形回刷，不闪屏）。
// 进入本页时 uiSetPage 调 xiaozhiPageInvalidate() 强制全量重画一次。
// 天气快照由联网任务填（netfetch.cpp：Open-Meteo 免 key 接口；在线时每 30 分钟
// 取一次；取不到不碰快照、不编数）；默认无数据（天气显 --）。
// 家里快照默认未配置（页面显「未配置」）；使用者在 netfetch.cpp 里对接自己的
// 服务后，调 xiaozhiPageSetHome(h) 回填，字段见下面的 HomeSnapshot。
// 天气实时须新鲜（45 分钟内取到过），过期不算实时；离线有存货时按存货显。
// ============================================================
#pragma once

#include <cstdint>

// ---- 天气快照（联网任务填；无数据时 hasData=false，页面显 --） ----
// 天气状况码：0 晴 1 多云 2 阴 3 雨 4 雷阵雨 5 雪 6 雾
struct WeatherHour {
  char label[8];  // "现在" / "18时" 等
  int cond = 0;
  int tempC = 0;
};

struct WeatherSnapshot {
  bool hasData = false;     // 有实时或存货数据
  uint32_t updatedMs = 0;   // 存货更新时刻（millis；在线实时数据不用）
  int tempC = 0;            // 当前温度
  int cond = 0;             // 天气状况码 0-6
  char city[16] = "";       // 城市（GPS 定位；无数据时 --）
  int todayHigh = 0, todayLow = 0;
  int tomorrowHigh = 0, tomorrowLow = 0;
  int tomorrowCond = 0;
  int humidity = 0;         // %
  int windLevel = 0;        // 级
  char windDir[8] = "";     // "东南"
  char air[16] = "";        // "良好"
  char uv[16] = "";         // "中等"
  WeatherHour hours[4];     // 逐时 4 格
};

// ---- 家里快照（使用者自己接服务后回填；默认 online=false，页面显「未配置」） ----
// 字段为通用占位：灯开/关数、室温、服务器状态；按自己服务的返回格式增删。
struct HomeSnapshot {
  bool online = false;      // 服务可达（回填后置 true）
  int lightsOn = 0, lightsOff = 0;
  float livingTempC = 0;
  bool hasLivingTemp = false;
  bool serverOk = false;
  bool hasServer = false;
  int hubOk = 0, hubTotal = 0;  // 服务项计数 (使用者自接服务时填)
  bool hasHub = false;
};

void xiaozhiPageSetWeather(const WeatherSnapshot& w);
void xiaozhiPageSetHome(const HomeSnapshot& h);

void drawXiaozhiPage();       // uiTask 每帧调（仅当 g_page == PAGE_XIAOZHI）
void xiaozhiPageInvalidate(); // 进入小智页时调：下一帧全量重画

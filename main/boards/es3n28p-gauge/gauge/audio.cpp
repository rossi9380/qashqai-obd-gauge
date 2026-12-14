// Copyright (c) 2026 抖音搜索啊赛 (Douyin search Asai) / rossi9380 - Qashqai OBD Gauge (see NOTICE / LICENSE)
// ============================================================
// 报警与提示音 (B13) —— 二期版 (见 audio.h 头注释: 发声走小智音效通道)
// ============================================================
#include "audio.h"
#include "data.h"
#include "deepsleep.h"  // P1-01: 静默核查期不出声
#include <cstring>  // fix21: 安全横幅文案拷贝

#include <Arduino.h>

#include "application.h"
#include "assets/lang_config.h"

// 声组节拍 (与 V-B audio.cpp 的 BEEP_* 常量相同；150ms 是状态机步进，
// 实际每声长度由 OGG 素材决定：两文件同为单声蜂鸣 0.14 秒)。
// 素材：自合成压电蜂鸣音（方波 2700Hz；用户 2026-12-08 发抖音视频
//   指定要视频里魔术师 OBD 仪表的“滴滴滴滴”蜂鸣声，视频因抖音反爬
//   无法下载，频率按魔术师仪表硬件手册“蜂鸣器”+ 压电蜂鸣器标准谐振
//   2700Hz 合成，非视频实测值）。
#define BEEP_TONE_MS  150   // 单声长（状态机步进）
#define BEEP_GAP_MS   150   // 声间间隔
#define BEEP_PAUSE_MS 600   // 每组后的停顿

#define WARM_BEEPS_PER_GROUP 3  // 暖车报警：3 声一组
#define RPM_BEEPS_PER_GROUP  4  // 转速报警：4 声一组（“滴滴滴滴”）
#define SAFETY_BEEPS_PER_GROUP 2  // 安全报警（水温/电压）：2 声一组（“滴滴”，一次事件只响一组）

// 转速报警迟滞：>4000 置位，<3900 复位；3900–4000 之间保持上一状态。
#define RPM_ALARM_ON_RPM  4000.0f
#define RPM_ALARM_OFF_RPM 3900.0f

static bool s_audioOk = false;

// 报警种类（单状态机互斥：同一时刻只响一种）。fix21: 种类枚举移至
// audio.h (AudioAlarmKind) 供 ui.cpp 横幅同触发同优先级读取, 不另造一份。
enum AudioPhase : uint8_t { P_IDLE, P_TONE, P_GAP, P_PAUSE };
static AudioAlarmKind s_kind = AUDIO_ALARM_NONE;
static AudioAlarmKind s_bannerKind = AUDIO_ALARM_NONE;  // fix21: 发布给横幅的当前种类
static char s_safetyBanner[48] = "";  // fix21: 安全横幅文案 (带真实数值)
static AudioPhase s_phase = P_IDLE;
static uint32_t s_phaseStart = 0;
static uint8_t s_beepCnt = 0;
static bool s_rpmAlarmOn = false;  // 转速报警迟滞锁存
static bool s_safetyReq = false;   // 安全报警一次请求（FireAlarm 置位，组播完清零）

// 报警声：经主任务播小智提示音 (OGG_EXCLAMATION)。
// 用 Schedule 而不用直接 PlaySound: 仪表任务与音频任务是两个线程,
// PlaySound 内部会碰解码队列, 走主任务与桥的 Speak/Alert 一致, 安全。
static void playOneBeep() {
  if (deepSleepSilentActive()) return;  // P1-01 静默核查不出声 (功放亦已禁用)
  Application::GetInstance().Schedule([]() {
    Application::GetInstance().PlaySound(Lang::Sounds::OGG_EXCLAMATION);
  });
}

void audioBegin() {
  // 二期: ES8311 由小智的 Es8311AudioCodec 拥有, 这里不做任何硬件初始化。
  // 音效通道随小智音频服务就绪而可用; audioBeepTask 只在报警条件满足时才发声。
  s_audioOk = true;
}

bool audioOk() { return s_audioOk; }

// 切页音效：单声 OGG_POPUP（短促 blip），不进报警状态机。
// 只由 input.cpp 短按切页成功处调一次；与报警声同走 Schedule→PlaySound
// 队列，不抢占语音（语音播报期间排队，见 audio.h）。
void audioPageBeep() {
  if (!s_audioOk || deepSleepSilentActive()) return;  // P1-01 静默核查不出声
  Application::GetInstance().Schedule([]() {
    Application::GetInstance().PlaySound(Lang::Sounds::OGG_POPUP);
  });
}

// 安全报警本地提示音（2026-12-08，GPT 建议补全）：水温/电压报警不能只依赖
// 云端 TTS（随身 WiFi 没开时云端不通，报警就只剩字幕条）。GaugeBridge::FireAlarm
// 在 kind 0（水温）/1（电压）时调一次，置位一次请求；状态机播完 2 声组即清零，
// 一次事件只响一组（5 分钟冷却是桥侧的事，这里不重复计时）。与暖车/转速报警
// 同一个单状态机互斥，不另起音频通道、不抢占小智语音。
void audioSafetyBeep(const char* bannerTxt) {
  if (!s_audioOk) return;
  // fix21: 横幅文案随请求一起存 (桥侧带真实数值), 横幅与 2 声同触发。
  strncpy(s_safetyBanner, bannerTxt ? bannerTxt : "", sizeof s_safetyBanner - 1);
  s_safetyBanner[sizeof s_safetyBanner - 1] = 0;
  s_safetyReq = true;
}

AudioAlarmKind audioAlarmKind() { return s_bannerKind; }
const char* audioSafetyBannerTxt() { return s_safetyBanner; }

void audioBeepTask() {
  uint32_t now = millis();
  // 转速报警迟滞锁存：>4000 置位，<3900 复位；3900–4000 之间保持上一状态。
  // 熄火/自检时强制复位（自检演示转速扫到 8000，不响）。
  if (!g_vd.engineOn || g_selfTest) {
    s_rpmAlarmOn = false;
  } else if (!s_rpmAlarmOn && g_vd.rpm > RPM_ALARM_ON_RPM) {
    s_rpmAlarmOn = true;
  } else if (s_rpmAlarmOn && g_vd.rpm < RPM_ALARM_OFF_RPM) {
    s_rpmAlarmOn = false;
  }

  // 暖车报警规则 (2026-11-24 用户定, 与 V-B audio.cpp 相同):
  // 启动后 60 秒内转速 >3000 响, 回落或满 60 秒停; 60 秒后只闪横幅。
  // 自检期间演示转速会扫到 8000, 不响。engineStartMs=0 (从未启动) 时条件恒假。
  bool warmCond = g_vd.engineOn && !g_selfTest &&
                  (millis() - g_vd.engineStartMs < 60000) && g_vd.rpm > 3000;

  // 优先级：转速报警 > 安全报警（一次请求） > 暖车报警；同一时刻只响一种（单状态机互斥）。
  // 两者同时满足（如冷车起步转速冲过 4000）只响转速报警 4 声组；
  // 转速回落后若仍在暖车窗口内，自动切回暖车报警 3 声组。
  // 安全请求是一次性的：组播完即清零，不循环；若播一半被转速抢占，请求保留，
  // 转速回落后继续把这一组播完。
  AudioAlarmKind kind = AUDIO_ALARM_NONE;
  if (s_rpmAlarmOn) kind = AUDIO_ALARM_RPM;
  else if (s_safetyReq) kind = AUDIO_ALARM_SAFETY;
  else if (warmCond) kind = AUDIO_ALARM_WARM;
  // fix21: 横幅种类与滴滴同触发同优先级 (含安全请求被转速抢占时横幅先
  // 显示转速, 安全组真正播出时再切安全文案); 音频不可用则不响也不显。
  s_bannerKind = s_audioOk ? kind : AUDIO_ALARM_NONE;
  if (kind == AUDIO_ALARM_NONE) {
    // 条件不满足: 回到空闲, 下次满足时从第 1 声起音。
    s_phase = P_IDLE;
    s_beepCnt = 0;
    s_kind = AUDIO_ALARM_NONE;
    return;
  }
  if (!s_audioOk) return;
  // 种类切换：正在响的组作废，从新种类的第 1 声起音。
  if (kind != s_kind) {
    s_kind = kind;
    s_phase = P_IDLE;
    s_beepCnt = 0;
  }
  uint8_t groupBeeps = (s_kind == AUDIO_ALARM_RPM) ? RPM_BEEPS_PER_GROUP
                       : (s_kind == AUDIO_ALARM_SAFETY) ? SAFETY_BEEPS_PER_GROUP
                                                  : WARM_BEEPS_PER_GROUP;
  switch (s_phase) {
    case P_IDLE:
      playOneBeep();
      s_beepCnt = 1;
      s_phase = P_TONE;
      s_phaseStart = now;
      break;
    case P_TONE:
      if (now - s_phaseStart >= BEEP_TONE_MS) {
        s_phase = P_GAP;
        s_phaseStart = now;
      }
      break;
    case P_GAP:
      if (now - s_phaseStart >= BEEP_GAP_MS) {
        if (s_beepCnt < groupBeeps) {
          playOneBeep();
          s_beepCnt++;
          s_phase = P_TONE;
        } else {
          // 一组播完：安全报警是一次请求，播完即清零，不循环；
          // 暖车/转速是持续条件，PAUSE 后回空闲、条件仍满足则再响一组。
          if (s_kind == AUDIO_ALARM_SAFETY) s_safetyReq = false;
          s_phase = P_PAUSE;
        }
        s_phaseStart = now;
      }
      break;
    case P_PAUSE:
      if (now - s_phaseStart >= BEEP_PAUSE_MS) {
        s_phase = P_IDLE;  // 回空闲, 条件仍满足则下一轮再响一组
      }
      break;
  }
}

// Copyright (c) 2026 抖音搜索啊赛 (Douyin search Asai) / rossi9380 - Qashqai OBD Gauge (see NOTICE / LICENSE)
// ============================================================
// ES3N28P Qashqai OBD Gauge + XiaoZhi（二期合一板）
// WifiBoard 子类：ES8311 音频 + GaugeDisplay（不走 LVGL）+ 仪表任务。
// 屏幕只由仪表 UI（TFT_eSPI 垫片，esp_lcd）持有——本板不初始化显示 SPI/面板，
// 也不建 LVGL 对象；GaugeDisplay 只写桥的共享状态，不画图。
// 麦克风：ES8311 输入增益先降一档作基线（前置验证 RMS 21k–27k 偏高，
// 二期实车校准增益/底噪/直流偏置三选一）。
// 唤醒词：不设（长按 1 秒手动唤醒是兜底；触屏的“你好小智”已关闭，不自动恢复）。
// ============================================================
#include "wifi_board.h"
#include "codecs/es8311_audio_codec.h"
#include "application.h"
#include "audio_codec.h"
#include "backlight.h"
#include "board.h"
#include "config.h"

#include <driver/i2c_master.h>
#include <esp_log.h>
#include <esp_sleep.h>

#include "deepsleep.h"  // P1-01: 定时唤醒静默核查 (等结论再启动小智核心)
#include "gauge_bridge.h"
#include "gauge_display.h"
#include "gauge_task.h"  // gaugeStartTask()
#include "ui.h"  // uiSetBrightness（背光委托）

#define TAG "Es3n28pGaugeBoard"

// 背光：委托给仪表 uiSetBrightness（IO45 PWM，仪表任务渐变应用）。
// 昼夜自动亮度由仪表 derivedTask 在切换时写目标；框架 MCP 亮度工具经这里写，
// 下次昼夜切换时会被仪表目标覆盖（昼夜是主控，见 main.cpp）。
class GaugeBacklight : public Backlight {
 public:
  GaugeBacklight() = default;
  void SetBrightnessImpl(uint8_t brightness) override {
    uiSetBrightness(brightness);
  }
};

class Es3n28pGaugeBoard : public WifiBoard {
 private:
  i2c_master_bus_handle_t codec_i2c_bus_ = nullptr;
  GaugeDisplay* display_ = nullptr;

  void InitializeI2c() {
    i2c_master_bus_config_t i2c_bus_cfg = {
        .i2c_port = I2C_NUM_0,
        .sda_io_num = AUDIO_CODEC_I2C_SDA_PIN,
        .scl_io_num = AUDIO_CODEC_I2C_SCL_PIN,
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .glitch_ignore_cnt = 7,
        .intr_priority = 0,
        .trans_queue_depth = 0,
        .flags = {
            .enable_internal_pullup = 1,
        },
    };
    ESP_ERROR_CHECK(i2c_new_master_bus(&i2c_bus_cfg, &codec_i2c_bus_));
  }

  // 音频功放使能：GPIO1，低电平使能
  void InitializeAudioPaEnable() {
    gpio_config_t io_conf = {};
    io_conf.pin_bit_mask = (1ULL << AUDIO_PA_ENABLE_PIN);
    io_conf.mode = GPIO_MODE_OUTPUT;
    io_conf.pull_up_en = GPIO_PULLUP_DISABLE;
    io_conf.pull_down_en = GPIO_PULLDOWN_DISABLE;
    io_conf.intr_type = GPIO_INTR_DISABLE;
    gpio_config(&io_conf);
    // P1-01: 定时唤醒静默核查期功放保持禁用 (高), 不出提示音;
    // 静默退出时 deepsleep.cpp 拉低使能。其余唤醒照常使能。
    bool timerWake =
        esp_sleep_get_wakeup_cause() == ESP_SLEEP_WAKEUP_TIMER;
    gpio_set_level(AUDIO_PA_ENABLE_PIN, timerWake ? 1 : 0);
  }

 public:
  Es3n28pGaugeBoard() {
    InitializeI2c();
    InitializeAudioPaEnable();
    display_ = new GaugeDisplay();
    // 麦克风增益基线：ES8311 默认 30dB，前置验证 RMS 21k–27k 偏高，
    // 先降 6dB 到 24dB 作基线；实车再校准（增益/底噪/直流偏置三选一）。
    GetAudioCodec()->SetInputGain(24.0f);
    // 仪表任务（FreeRTOS，优先级 5）：UI + OBD + GPS + DS18B20 + 桥 Tick。
    // 屏幕（SPI/面板）由仪表任务的 uiBegin()->tft.init() 初始化，本板不碰。
    gaugeStartTask();
    // P1-01: 定时唤醒静默核查 —— 在此阻塞等仪表任务结论, 小智
    // 核心 (音频/WiFi/唤醒词) 尚未启动, 核查期不亮屏不自检不
    // 出声; 有活动才返回继续正常开机, 全静默仪表任务直接再睡
    // (本行不返回)。非定时唤醒立即返回, 开机时序不变。
    deepSleepWaitSilentCheck();
    // 仪表 MCP 工具（gauge.get_status / switch_page / read_data / explain_dtc /
    // trip_summary / add_memo / list_memos / set_wallpaper）
    GaugeBridge::GetInstance().RegisterMcpTools();
    ESP_LOGI(TAG, "ES3N28P gauge board ready (11 pages, mic gain baseline -1 notch)");
  }

  virtual AudioCodec* GetAudioCodec() override {
    static Es8311AudioCodec audio_codec(
        codec_i2c_bus_,
        I2C_NUM_0,
        AUDIO_INPUT_SAMPLE_RATE,
        AUDIO_OUTPUT_SAMPLE_RATE,
        AUDIO_I2S_GPIO_MCLK,
        AUDIO_I2S_GPIO_BCLK,
        AUDIO_I2S_GPIO_WS,
        AUDIO_I2S_GPIO_DOUT,
        AUDIO_I2S_GPIO_DIN,
        AUDIO_CODEC_PA_PIN,
        AUDIO_CODEC_ES8311_ADDR,
        true,
        true);
    return &audio_codec;
  }

  virtual Display* GetDisplay() override {
    return display_;
  }

  // LED：不设。背面 WS2812B（GPIO42）由仪表 rgbled.cpp 持有（水温/转向/转速联动），
  // 不归小智核心管，避免两处抢 GPIO42。
  // 注意：不得返回 nullptr——Application::HandleStateChangedEvent() 等处对
  // GetLed() 返回值无判空直接调用 OnStateChanged()，返回空指针会在首次状态
  // 变化时触发 LoadProhibited 崩溃（实测：启动约 1.9 秒、starting→
  // wifi_configuring 时复位重启循环）。NoLed 是空操作、不占 GPIO，与“不归
  // 小智核心管”的原意一致。
  virtual Led* GetLed() override {
    static NoLed led;
    return &led;
  }

  virtual Backlight* GetBacklight() override {
    static GaugeBacklight backlight;
    return &backlight;
  }

  // OTA 门禁（二期）：仅熄火且车速 0 时允许升级；行驶中拒绝。
  virtual bool CanUpgradeFirmware() override {
    return GaugeBridge::GetInstance().CanUpgradeFirmware();
  }
};

DECLARE_BOARD(Es3n28pGaugeBoard);

#include <esp_log.h>
#include <esp_err.h>
#include <nvs.h>
#include <nvs_flash.h>
#include <driver/gpio.h>
#include <esp_event.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

#include "application.h"
#include "heap_probe.h"  // B-14 临时测试打点（测试用，用后删除）

// B-14 临时测试打点（测试用，用后删除）：小智主任务句柄，供 heapProbe() 读栈高水位。
TaskHandle_t g_heapMainTaskHandle = nullptr;

#define TAG "main"

extern "C" void app_main(void)
{
    // B-14 临时测试打点 P0（测试用，用后删除）：app_main 入口基线，NVS 初始化前。
    // 此时 IDF 控制台（USB CDC）已就绪，printf 与 Serial 同一路输出。
    g_heapMainTaskHandle = xTaskGetCurrentTaskHandle();
    heapProbe("P0");

    // Initialize NVS flash for WiFi configuration
    esp_err_t ret = nvs_flash_init();
    if (ret == ESP_ERR_NVS_NO_FREE_PAGES || ret == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_LOGW(TAG, "Erasing NVS flash to fix corruption");
        ESP_ERROR_CHECK(nvs_flash_erase());
        ret = nvs_flash_init();
    }
    ESP_ERROR_CHECK(ret);

    // Initialize and run the application
    auto& app = Application::GetInstance();
    app.Initialize();
    heapProbe("P2");  // B-14 临时测试打点（测试用，用后删除）：Initialize 完成、音频服务已 Start
    app.Run();  // This function runs the main event loop and never returns
}

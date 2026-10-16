#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "esp_err.h"
#include "esp_check.h"
#include "esp_memory_utils.h"
#include "esp_timer.h"
#include "bsp/esp-bsp.h"
#include "bsp/display.h"
#include "images.h"

#include <lvgl.h>
#include "lv_demos.h"

#include "ui.h"
#include "updateUI.h"
#include "StatsModule.h"   // added for stats UI
#include "vcan_receiver.h" // added for VCAN telemetry stream

#include "SlaveBootHandler.h"
#include "p4_uart.h"
#include "p4_modes.h"
#include "p4_ota.h"

static const char *TAG = "P4_MAIN";

static SlaveBootHandler g_boot;

// single StatsModule instance (UI thread / LVGL timer will use this)
StatsModule stats;

// ------------------------------------------------------------
// LVGL Tick Callback (esp_timer hardware timer)
// ------------------------------------------------------------
static void lvgl_tick_cb(void *arg)
{
    lv_tick_inc(1); // advance LVGL time by 1 ms accurately
}

// ------------------------------------------------------------
// LVGL Task (Core 1)
// ------------------------------------------------------------
void runLVGLTask(void *arg)
{
    const TickType_t xPeriod = pdMS_TO_TICKS(20); // 50 FPS smooth clock
    TickType_t xLastWakeTime = xTaskGetTickCount();

    for (;;)
    {
        // Check if the VCAN data feed is stale (e.g., no heartbeat for 2000ms)
        bool is_stale = vcan::Receiver::instance().isStale(2000);

        main_cluster_update(); // Poll VCAN receiver & compute smoothed values (OUTSIDE lvgl_lock)

        // Lock LVGL for thread-safe rendering
        bsp_display_lock(-1);

        // Call the modular UI draw pipeline.
        gauge_ui_update(is_stale);

        // Render the frame pass
        lv_timer_handler();

        bsp_display_unlock();

        vTaskDelayUntil(&xLastWakeTime, xPeriod);
    }
}

// ------------------------------------------------------------
// app_main (C++ entry point)
// ------------------------------------------------------------
extern "C" void app_main(void)
{
    // Disable messaging / log levels
    esp_log_level_set("*", ESP_LOG_NONE);
    esp_log_level_set("updateSpeed", ESP_LOG_NONE);
    esp_log_level_set("updateUI", ESP_LOG_VERBOSE);
    esp_log_level_set("P4_UART", ESP_LOG_NONE);
    esp_log_level_set("VCAN_RX", ESP_LOG_NONE);
    esp_log_level_set("P4_OTA", ESP_LOG_VERBOSE);
    esp_log_level_set("P4_MODES", ESP_LOG_VERBOSE);

    ESP_LOGI(TAG, "Starting Truck Gauge Cluster");

    // ---------------------------------------------------------
    // 1. Boot handler FIRST (controls EN/IO9 + monitors GPIOs)
    // ---------------------------------------------------------
    g_boot.begin(5);

    // ---------------------------------------------------------
    // 2. Initialize Native VCAN Receiver & Modules
    // ---------------------------------------------------------
    vcan::Receiver::instance().init();
    main_cluster_init();  // Registers PGN callbacks for this gauge module

    // ---------------------------------------------------------
    // 3. Initialize OTA system (queue + task)
    // ---------------------------------------------------------
    p4_ota_init();

    // ---------------------------------------------------------
    // 4. Start UART RX task (P4 UART pipeline)
    // ---------------------------------------------------------
    start_uart_rx_task();

    // Give UART RX task time to start
    vTaskDelay(pdMS_TO_TICKS(20));

    // ---------------------------------------------------------
    // 5. Initial PING to C6
    // ---------------------------------------------------------
    uart_send_frame(CMD_PING, nullptr, 0);

    // Start in Telemetry mode
    current_mode.store(p4_mode_t::TELEMETRY, std::memory_order_relaxed);

    // ---------------------------------------------------------
    // 6. Display + LVGL initialization
    // ---------------------------------------------------------

#ifdef BSP_LCD_DRAW_BUFF_SIZE
#undef BSP_LCD_DRAW_BUFF_SIZE
#endif

#ifdef BSP_LCD_DRAW_BUFF_DOUBLE
#undef BSP_LCD_DRAW_BUFF_DOUBLE
#endif

#define LVGL_DRAW_BUF_HEIGHT 200
#define BSP_LCD_DRAW_BUFF_SIZE (BSP_LCD_H_RES * LVGL_DRAW_BUF_HEIGHT)
#define BSP_LCD_DRAW_BUFF_DOUBLE 0 

    ESP_LOGI("MAIN", "Initializing display with fast internal SRAM chunks (%d pixels)...", BSP_LCD_DRAW_BUFF_SIZE);

    auto *disp = bsp_display_start();

    if (disp == NULL)
    {
        ESP_LOGE("MAIN", "BSP Display initialization failed!");
        return;
    }

    ESP_LOGI("MAIN", "Display and graphics engine successfully running!");

    // Initialize High-Precision Hardware Timer for LVGL Ticks
    const esp_timer_create_args_t lvgl_tick_timer_args = {
        .callback = &lvgl_tick_cb,
        .arg = NULL,
        .dispatch_method = ESP_TIMER_TASK,
        .name = "lvgl_tick_timer",
        .skip_unhandled_events = false
    };
    esp_timer_handle_t lvgl_tick_timer = NULL;
    ESP_ERROR_CHECK(esp_timer_create(&lvgl_tick_timer_args, &lvgl_tick_timer));
    ESP_ERROR_CHECK(esp_timer_start_periodic(lvgl_tick_timer, 1000)); // Every 1000 us (1 ms)

    // ---------------------------------------------------------
    // 7. Dynamic Asset Optimization: Move Background to PSRAM
    // ---------------------------------------------------------
    size_t bg_image_bytes = 800 * 800 * 2;
    ESP_LOGI("MAIN", "Allocating %.2f MB in PSRAM for background...", (float)bg_image_bytes / (1024.0f * 1024.0f));

    uint8_t *psram_bg_buffer = (uint8_t *)heap_caps_malloc(bg_image_bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);

    static lv_img_dsc_t optimized_bg_desc;

    if (psram_bg_buffer == NULL)
    {
        ESP_LOGE("MAIN", "Failed to allocate PSRAM for background image! Leaving asset in slow Flash.");
    }
    else
    {
        ESP_LOGI("MAIN", "Copying background data from Flash to PSRAM...");
        memcpy(psram_bg_buffer, img_main_gauge_bg.data, bg_image_bytes);

        optimized_bg_desc = img_main_gauge_bg;
        optimized_bg_desc.data = psram_bg_buffer;

        ESP_LOGI("MAIN", "Background asset successfully duplicated to high-speed PSRAM!");
    }

    // Turn on the backlight now that initialization succeeded
    bsp_display_backlight_on();

    bsp_display_lock(-1);
    ui_init();
    
    // Apply redirected PSRAM background image descriptor if allocation succeeded
    if (psram_bg_buffer != NULL && objects.main_gauge_bg != NULL)
    {
        lv_img_set_src(objects.main_gauge_bg, &optimized_bg_desc);
    }
    
    ui_tick();
    bsp_display_unlock();

    // ---------------------------------------------------------
    // 8. LVGL render task (Core 1)
    // ---------------------------------------------------------
    xTaskCreatePinnedToCore(
        runLVGLTask,
        "runLVGLTask",
        12288,
        nullptr,
        10,
        nullptr,
        1 // Core 1
    );

    // ---------------------------------------------------------
    // 9. Idle loop
    // ---------------------------------------------------------
    while (true)
    {
        vTaskDelay(pdMS_TO_TICKS(1000));
    }
}
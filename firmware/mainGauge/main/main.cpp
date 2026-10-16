#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "esp_err.h"
#include "esp_check.h"
#include "esp_memory_utils.h"
#include "bsp/esp-bsp.h"
#include "bsp/display.h"
#include "images.h"

#include <lvgl.h>
#include "lv_demos.h"

#include "ui.h"
#include "updateUI.h"
// #include "src/updateSpeed.h"
// #include "src/GaugePacket.h"
#include "StatsModule.h"   // added for stats UI
#include "vcan_receiver.h" // added for VCAN telemetry stream

// #include "src/espnow_receiver.h"
// #include "src/espnow_task.h"

#include "SlaveBootHandler.h"
#include "p4_uart.h"
#include "p4_modes.h"
#include "p4_ota.h"

static const char *TAG = "P4_MAIN";

static SlaveBootHandler g_boot;

// single StatsModule instance (UI thread / LVGL timer will use this)
StatsModule stats;

// ------------------------------------------------------------
// LVGL Task (Core 1)
// ------------------------------------------------------------

void lvgl_tick_task(void *arg)
{
    while (1)
    {
        lv_tick_inc(1); // advance LVGL time by 1 ms
        vTaskDelay(1);  // sleep 1 ms
    }
}

// // Stats timer callback runs on the LVGL thread. It only updates when in STATS mode.
// static void stats_timer_cb(lv_timer_t *timer)
// {
//     // Only run when UI is in STATS mode
//     if (current_mode != p4_mode_t::STATS) return;

//     GaugePacket pkt{};
//     gauge_state_get(pkt); // quick copy from shared state

//     // speed: use existing pkt.speed (assumed mph)
//     float speed_mph = static_cast<float>(pkt.speed);

//     // distance: odometerTenths -> meters
//     float distance_meters = static_cast<float>(pkt.odometerTenths) * 0.1f * 1609.344f;

//     // simple EMA smoothing to reduce jitter
//     static float smoothed_speed = 0.0f;
//     const float alpha = 0.25f;
//     smoothed_speed = alpha * speed_mph + (1.0f - alpha) * smoothed_speed;

//     // update stats UI (safe on LVGL thread)
//     stats.lvglUpdateCharts();
// }

void runLVGLTask(void *arg)
{
    const TickType_t xPeriod = pdMS_TO_TICKS(20); // 50 FPS smooth clock
    TickType_t xLastWakeTime = xTaskGetTickCount();

    for (;;)
    {
        // Check if the VCAN data feed is stale (e.g., no heartbeat for 2000ms)[cite: 20]
        bool is_stale = vcan::Receiver::instance().isStale(2000);

        main_cluster_update(); // Poll VCAN receiver & compute smoothed values (OUTSIDE lvgl_lock)

        // Lock LVGL for thread-safe rendering
        bsp_display_lock(-1); // or lvgl_port_lock(-1) depending on your BSP setup

        // Call the modular UI draw pipeline. 
        // Individual gauge modules (like small_gauge) will pull from their 
        // subscribed PGN cache, apply smoothing, and update the UI elements[cite: 15, 16].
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
    // Disable messaging
    esp_log_level_set("*", ESP_LOG_NONE);
    // esp_log_level_set("*", ESP_LOG_INFO);
    // esp_log_level_set("*", ESP_LOG_WARN);
    esp_log_level_set("updateSpeed", ESP_LOG_NONE);
    esp_log_level_set("updateUI", ESP_LOG_VERBOSE);
    esp_log_level_set("P4_UART", ESP_LOG_NONE);
    esp_log_level_set("VCAN_RX", ESP_LOG_NONE);
    esp_log_level_set("P4_OTA", ESP_LOG_VERBOSE);
    esp_log_level_set("P4_MODES", ESP_LOG_VERBOSE);
    // esp_log_level_set("UI", ESP_LOG_INFO);
    // esp_log_level_set("StatsModule", ESP_LOG_INFO);
    // esp_log_level_set("P4_TELEM", ESP_LOG_INFO);
    // esp_log_level_set("STATE", ESP_LOG_NONE);
    // esp_log_level_set("P4_MAIN", ESP_LOG_NONE);

    ESP_LOGI(TAG, "Starting Truck Gauge Cluster");

    // ---------------------------------------------------------
    // 1. Boot handler FIRST (controls EN/IO9 + monitors GPIO51)
    // ---------------------------------------------------------
    g_boot.begin(5);

    // ---------------------------------------------------------
    // 2. Initialize global gauge state BEFORE UART RX starts
    // ---------------------------------------------------------
    // gauge_state_init();

    // ---------------------------------------------------------
    // 2. Initialize Native VCAN Receiver & Modules INSTEAD of GaugePacket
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
    current_mode = p4_mode_t::TELEMETRY;

    // ---------------------------------------------------------
    // 6. Display + LVGL initialization (High-Performance Internal SRAM Strategy)
    // ---------------------------------------------------------

// 1. Undefine the full-screen macros so we can substitute our optimized version
#ifdef BSP_LCD_DRAW_BUFF_SIZE
#undef BSP_LCD_DRAW_BUFF_SIZE
#endif

#ifdef BSP_LCD_DRAW_BUFF_DOUBLE
#undef BSP_LCD_DRAW_BUFF_DOUBLE
#endif

// 2. Define a height that is a fraction of the screen (e.g., 100 rows out of 800)
// This forces the allocation to easily fit inside ultra-fast internal SRAM.
#define LVGL_DRAW_BUF_HEIGHT 100
#define BSP_LCD_DRAW_BUFF_SIZE (BSP_LCD_H_RES * LVGL_DRAW_BUF_HEIGHT)
#define BSP_LCD_DRAW_BUFF_DOUBLE 1 // 0 = Single partial buffer, perfect for internal SRAM

    ESP_LOGI("MAIN", "Initializing display with fast internal SRAM chunks (%d pixels)...", BSP_LCD_DRAW_BUFF_SIZE);

    // 3. Call the public BSP startup function.
    // It looks at our modified macro sizes, allocates the internal memory,
    // and registers the LVGL v8.4 driver layout completely automatically.
    auto *disp = bsp_display_start();

    if (disp == NULL)
    {
        ESP_LOGE("MAIN", "BSP Display initialization failed!");
        return;
    }

    ESP_LOGI("MAIN", "Display and graphics engine successfully running via internal SRAM!");

    // ---------------------------------------------------------
    // 7. Dynamic Asset Optimization: Move Background to PSRAM
    // ---------------------------------------------------------

    // Calculate the byte size of the 800x800 background image (RGB565 = 2 bytes per pixel)
    size_t bg_image_bytes = 800 * 800 * 2;

    ESP_LOGI("MAIN", "Allocating %.2f MB in PSRAM for background...", (float)bg_image_bytes / (1024.0f * 1024.0f));

    // Allocate space in external PSRAM (SPIRAM)
    uint8_t *psram_bg_buffer = (uint8_t *)heap_caps_malloc(bg_image_bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);

    if (psram_bg_buffer == NULL)
    {
        ESP_LOGE("MAIN", "Failed to allocate PSRAM for background image! Leaving asset in slow Flash.");
    }
    else
    {
        // Copy the image data straight from its Flash address to fast PSRAM
        ESP_LOGI("MAIN", "Copying background data from Flash to PSRAM...");
        memcpy(psram_bg_buffer, img_main_gauge_bg.data, bg_image_bytes);

        // CREATE A WRITABLE COPY:
        // Create a non-const copy of the structure in standard runtime RAM
        static lv_img_dsc_t optimized_bg_desc;
        optimized_bg_desc = img_main_gauge_bg;    // Copy headers, width, height, dimensions
        optimized_bg_desc.data = psram_bg_buffer; // Overwrite the source pointer to our PSRAM buffer

        // REDIRECT THE WIDGET POINTER:
        // Find where you set your background widget image asset in main.cpp
        // (usually look for something like: lv_img_set_src(ui_img_bg_widget, &img_main_gauge_bg); )
        // You MUST change that setup call to use our new writable copy instead:
        //
        // lv_img_set_src(your_background_obj, &optimized_bg_desc);

        ESP_LOGI("MAIN", "Background asset successfully duplicated to high-speed PSRAM!");
    }

    // Turn on the backlight now that initialization succeeded
    // bsp_display_backlight_on();
    bsp_display_brightness_set(90);

    bsp_display_lock(0);
    ui_init();
    ui_tick();
    bsp_display_unlock();

    // Create LVGL timer for stats updates (runs on LVGL thread)
    // Timer callback will only act when current_mode == STATS
    // lv_timer_create(stats_timer_cb, 100 /* ms */, NULL); // 10 Hz

    // ---------------------------------------------------------
    // 7. LVGL tick + render tasks (Core 1)
    // ---------------------------------------------------------
    xTaskCreatePinnedToCore(
        lvgl_tick_task,
        "lvgl_tick",
        2048,
        NULL,
        2, // slightly higher priority
        NULL,
        1 // Core 1
    );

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
    // 8. Idle loop
    // ---------------------------------------------------------
    while (true)
    {
        vTaskDelay(10);
    }
}

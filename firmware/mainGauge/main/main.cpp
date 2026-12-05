#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "esp_err.h"
#include "esp_check.h"
#include "esp_memory_utils.h"
#include "esp_heap_caps.h"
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
// LVGL configuration
//
// esp_lvgl_port owns the only LVGL task (lv_timer_handler loop) and the only
// tick source (esp_timer). Do NOT add another lv_tick_inc() or
// lv_timer_handler() caller: a second tick makes LVGL time run fast (wrong
// animation speeds, wrong perf-monitor FPS) and a second render loop fights
// the port task for the LVGL mutex.
// ------------------------------------------------------------
static constexpr int      LVGL_CORE             = 1;  // LVGL owns core 1; comms tasks live on core 0
static constexpr int      LVGL_TASK_PRIORITY    = 5;
static constexpr uint32_t LVGL_TICK_PERIOD_MS   = 2;
static constexpr uint32_t LVGL_DRAW_BUF_LINES   = 40; // 800 x 40 x 2 B = 64 KB per buffer; only ~250 KB internal DMA RAM is free (64 lines failed)
static constexpr uint32_t GAUGE_UPDATE_PERIOD_MS = 20; // 50 Hz; LERP_FACTOR in updateUI.cpp is tuned for this

// Runs inside the LVGL task (lv_timer_handler), so the LVGL lock is already held.
static void gauge_update_timer_cb(lv_timer_t *)
{
    main_cluster_update(); // poll VCAN cache, compute smoothed values
    gauge_ui_update(vcan::Receiver::instance().isStale(2000));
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
    esp_log_level_set("P4_MAIN", ESP_LOG_INFO);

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
    // 6. Display + LVGL initialization
    //
    // Partial rendering into two internal-SRAM DMA buffers: LVGL renders
    // band N+1 while DMA2D copies band N into the DPI framebuffer.
    // (bsp_display_start() would use the BSP's own 800x50 single buffer;
    // redefining BSP_LCD_DRAW_BUFF_* here has no effect on the BSP.)
    // ---------------------------------------------------------
    ESP_LOGI(TAG, "Free internal DMA heap before display init: %u (largest block %u)",
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA),
             (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA));

    bsp_display_cfg_t disp_cfg = {};
    disp_cfg.lvgl_port_cfg = ESP_LVGL_PORT_INIT_CONFIG();
    disp_cfg.lvgl_port_cfg.task_priority   = LVGL_TASK_PRIORITY;
    disp_cfg.lvgl_port_cfg.task_stack      = 8192;
    disp_cfg.lvgl_port_cfg.task_affinity   = LVGL_CORE;
    disp_cfg.lvgl_port_cfg.timer_period_ms = LVGL_TICK_PERIOD_MS;
    disp_cfg.buffer_size        = BSP_LCD_H_RES * LVGL_DRAW_BUF_LINES;
    disp_cfg.double_buffer      = true;
    disp_cfg.flags.buff_dma     = true;
    disp_cfg.flags.buff_spiram  = false;
    disp_cfg.flags.sw_rotate    = false; // no rotation used

    lv_disp_t *disp = bsp_display_start_with_config(&disp_cfg);
    if (disp == NULL)
    {
        ESP_LOGE(TAG, "BSP display initialization failed!");
        return;
    }

    ESP_LOGI(TAG, "Display running: 2 x %u px draw buffers, LVGL task on core %d",
             (unsigned)disp_cfg.buffer_size, LVGL_CORE);

    bsp_display_brightness_set(90);

    // ---------------------------------------------------------
    // 7. Build UI and start the gauge update timer (runs in the LVGL task)
    // ---------------------------------------------------------
    bsp_display_lock(0);
    ui_init();
    ui_tick();
    lv_timer_create(gauge_update_timer_cb, GAUGE_UPDATE_PERIOD_MS, nullptr);
    bsp_display_unlock();

    // app_main returns; its task is deleted and its stack freed.
}

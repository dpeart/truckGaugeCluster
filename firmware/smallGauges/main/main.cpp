#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/event_groups.h"
#include "nvs_flash.h"
#include "nvs.h"
#include "esp_log.h"
#include "esp_err.h"
#include "esp_ota_ops.h"
#include "esp_timer.h"
#include "driver/gpio.h"

#include "ota_handler.h"
#include "ST77916.h"
#include "PCF85063.h"
#include "QMI8658.h"
#include "TCA9554PWR.h"
#include "BAT_Driver.h"
#include "PWR_Key.h"

// LVGL is configured through Kconfig (CONFIG_LV_CONF_SKIP=y); there is no lv_conf.h.
#include "lvgl.h"
#include "LVGL_Driver.h"

#include "sdkconfig.h"
#include "gauge_variant.h"
#include "gauge_select.h"
#include "common_ui.h"
#include "espnow_receiver.h"
#include "lvgl_lock.h"
#include "wifi_ota.h"

// C++ VCAN Receiver Header
#include "vcan_protocol.h"
#include "vcan_receiver.h"

#define CONFIG_ESPNOW_CHANNEL 1
#define LVGL_BUF_LEN (EXAMPLE_LCD_WIDTH * EXAMPLE_LCD_HEIGHT)

// Event Group bits for synchronization
#define UI_READY_BIT (1 << 0)
static EventGroupHandle_t s_app_event_group = NULL;

static const char *TAG = "MAIN";
#define ONBOARD_LED_GPIO 2

// Chosen at boot from NVS; NULL means no gauge is chosen yet and the picker shows.
static const gauge_variant_t *s_variant = nullptr;

// -----------------------------------------------------------------------------
// OTA rollback: confirm a new image once the display is proven to work.
// Until confirmed, a reset (crash, watchdog, power loss) makes the bootloader
// go back to the previous image. ESP-NOW is deliberately not required, so an
// update installed with the sender off is still confirmed.
// -----------------------------------------------------------------------------
static constexpr uint32_t OTA_CONFIRM_AFTER_MS = 5000;  // healthy UI time required

static void ota_confirm_if_healthy(uint32_t ui_ready_ms)
{
    static bool s_done = false;
    if (s_done) return;

    // Only an image the bootloader is waiting on needs confirming.
    esp_ota_img_states_t state;
    const esp_partition_t *running = esp_ota_get_running_partition();
    if (esp_ota_get_state_partition(running, &state) != ESP_OK || state != ESP_OTA_IMG_PENDING_VERIFY)
    {
        s_done = true;  // factory image, or already confirmed
        return;
    }

    const uint32_t now_ms = (uint32_t)(esp_timer_get_time() / 1000);
    if (lvgl_flush_done_count == 0 || (now_ms - ui_ready_ms) < OTA_CONFIRM_AFTER_MS)
        return;

    esp_err_t err = esp_ota_mark_app_valid_cancel_rollback();
    if (err == ESP_OK)
        ESP_LOGI(TAG, "OTA image on %s confirmed (UI up %lu ms, %lu flushes)", running->label,
                 (unsigned long)(now_ms - ui_ready_ms), (unsigned long)lvgl_flush_done_count);
    else
        ESP_LOGE(TAG, "Confirming OTA image failed (%s)", esp_err_to_name(err));
    s_done = true;
}

static void lvgl_task(void *arg)
{
    static bool first = true;
    uint32_t ui_ready_ms = 0;

    while (1)
    {
        lvgl_lock();

        if (first)
        {
            if (s_variant)
            {
                ESP_LOGI("LVGL", "Starting UI initialization (%s)...", s_variant->name);
                s_variant->ui_init();
            }
            else
            {
                ESP_LOGI("LVGL", "No gauge chosen: showing the picker");
                gauge_picker_show();
            }

            // Signal that UI initialization is complete
            if (s_app_event_group)
            {
                xEventGroupSetBits(s_app_event_group, UI_READY_BIT);
            }

            first = false;
            ui_ready_ms = (uint32_t)(esp_timer_get_time() / 1000);
            ESP_LOGI("LVGL", "UI ready");
        }

        lv_timer_handler();
        lvgl_unlock();

        // Reaching here repeatedly means the LVGL loop is alive.
        ota_confirm_if_healthy(ui_ready_ms);

        vTaskDelay(pdMS_TO_TICKS(10));
    }
}

void gauge_task(void *arg)
{
    bool was_stale = false;
    static uint16_t s_digital_pins = 0;

    // Wait efficiently for UI initialization without busy-loop polling
    xEventGroupWaitBits(
        s_app_event_group,
        UI_READY_BIT,
        pdFALSE, // Don't clear bit on exit
        pdTRUE,  // Wait for all bits
        portMAX_DELAY);

    while (1)
    {
        if (get_wifi_state() != APP_WIFI_STATE_ESP_NOW_ONLY)
        {
            vTaskDelay(pdMS_TO_TICKS(500));
            continue;
        }

        // Direct C++ Singleton Call
        bool is_stale = vcan::Receiver::instance().isStale(2000);
        if (is_stale != was_stale)
        {
            if (is_stale)
                ESP_LOGW("GAUGE", "ESP-NOW Link LOST");
            else
                ESP_LOGI("GAUGE", "ESP-NOW Link RESTORED");
            was_stale = is_stale;
        }

        // Indicators (Digital Pins)
        uint8_t buf[256];
        uint8_t len = 0;
        uint32_t last_seen_ms = 0;

        if (vcan::Receiver::instance().getLastPayload(PGN_EXHAUST_DIG, buf, &len, &last_seen_ms) == ESP_OK)
        {
            constexpr size_t min_len = offsetof(pgn_exhaust_dig_t, digital_pins) + sizeof(pgn_exhaust_dig_t::digital_pins);
            if (len >= min_len)
            {
                const auto *msg = reinterpret_cast<const pgn_exhaust_dig_t *>(buf);
                s_digital_pins = msg->digital_pins;
            }
        }

        process_indicators(s_digital_pins);

        // 1. Fetch payloads and compute smooth state outside the mutex lock
        s_variant->update();

        // 2. Lock LVGL strictly for quick UI updates
        lvgl_lock();
        gauge_ui_set_stale(is_stale);
        s_variant->ui_update(is_stale);
        lvgl_unlock();

        vTaskDelay(pdMS_TO_TICKS(16));
    }
}

void monitor_task(void *arg)
{
    const esp_partition_t *running = esp_ota_get_running_partition();

    while (1)
    {
        char ip_addr_str[16] = "N/A";
        get_wifi_ip_str(ip_addr_str, sizeof(ip_addr_str));

        ESP_LOGI(TAG, "WiFi State: %s | IP: %s | Partition: %s",
                 wifi_state_to_str(get_wifi_state()), ip_addr_str, running->label);

        vTaskDelay(pdMS_TO_TICKS(5000));
    }
}

// Settings-screen buttons (EEZ action button_pressed). Runs on the LVGL task
// with the lock held, so each one only queues work for the Wi-Fi control task.
static void settings_button_pressed(int id)
{
    switch (id)
    {
    case 0:
        ESP_LOGI(TAG, "OTA button: %s OTA mode", g_ota_mode_enabled ? "leaving" : "entering");
        wifi_ota_post(WIFI_CMD_OTA_TOGGLE);
        break;
    case 1:
        wifi_ota_post(WIFI_CMD_REBOOT);
        break;
    case 2: // Factory reset: Wi-Fi credentials only
        wifi_ota_post(WIFI_CMD_RESET_PROVISIONING);
        break;
    case 3: // Change gauge: back to the picker, Wi-Fi kept
        wifi_ota_post(WIFI_CMD_CHANGE_GAUGE);
        break;
    default:
        ESP_LOGW(TAG, "Unknown settings button %d", id);
        break;
    }
}

void Driver_Init(void)
{
    I2C_Init();
    EXIO_Init();
}

extern "C" void app_main(void)
{
    esp_log_level_set("*", ESP_LOG_NONE);
    esp_log_level_set("*", ESP_LOG_INFO);
    esp_log_level_set("small_gauge", ESP_LOG_INFO);
    esp_log_level_set("updateUI", ESP_LOG_NONE);
    esp_log_level_set("UI", ESP_LOG_INFO);
    esp_log_level_set("VCAN_RX", ESP_LOG_INFO);
    ESP_LOGI(TAG, "Starting Truck Gauge Cluster");

    // Initialize synchronization primitives first
    s_app_event_group = xEventGroupCreate();
    lvgl_lock_init();

    esp_err_t ret = nvs_flash_init();
    if (ret == ESP_ERR_NVS_NO_FREE_PAGES || ret == ESP_ERR_NVS_NEW_VERSION_FOUND)
    {
        ESP_ERROR_CHECK(nvs_flash_erase());
        ret = nvs_flash_init();
    }
    ESP_ERROR_CHECK(ret);

    // A new OTA image is confirmed later, from the LVGL task (ota_confirm_if_healthy).
    {
        esp_ota_img_states_t state;
        const esp_partition_t *running = esp_ota_get_running_partition();
        if (esp_ota_get_state_partition(running, &state) == ESP_OK && state == ESP_OTA_IMG_PENDING_VERIFY)
            ESP_LOGW(TAG, "New OTA image on %s: confirming once the UI has run %lu ms",
                     running->label, (unsigned long)OTA_CONFIRM_AFTER_MS);
    }

    s_variant = gauge_select_load();
    gauge_set_active_variant(s_variant);
    gauge_set_button_handler(settings_button_pressed);
    if (s_variant)
    {
        ESP_LOGI(TAG, "Gauge %u: %s (%s)", s_variant->id, s_variant->name, s_variant->description);
        wifi_ota_set_name(s_variant->name);
    }
    else
    {
        ESP_LOGW(TAG, "No gauge chosen yet");
    }

    network_setup();
    init_wifi_state_machine();
    Driver_Init();

    LCD_Init();
    Set_Backlight(100);
    LVGL_Init();

    if (disp != NULL && disp->driver != NULL)
    {
        disp->driver->user_data = panel_handle;
    }

    xTaskCreatePinnedToCore(
        lvgl_task,
        "lvgl_task",
        8192,
        NULL,
        5,
        NULL,
        1);

    espnow_receiver_init(1);

    // Direct C++ Singleton Initialization
    vcan::Receiver::instance().init();

    if (s_variant)
    {
        s_variant->init();

        xTaskCreatePinnedToCore(
            gauge_task,
            "gauge_task",
            12288,
            NULL,
            5,
            NULL,
            0);
    }

    xTaskCreatePinnedToCore(
        monitor_task,
        "monitor_task",
        4096,
        NULL,
        1,
        NULL,
        0);
}
#include <stdio.h>
#include <string.h>
#include <math.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "driver/gpio.h"
#include "driver/i2c.h"

#include "esp_log.h"
#include <esp_timer.h>
#include "esp_wifi.h"
#include "esp_now.h"
#include "nvs_flash.h"
#include "esp_netif.h"
#include "esp_event.h"

#include "Globals.h"
#include "CruiseControl.h"
#include "interruptHandlers.h"
#include "vcan_protocol.h"
#include "vcan_sender.h"
#include "sender_sched.h"
#include "daq_cache.h"

// -------------------- LOGGING --------------------
static const char *TAG = "GaugeCluster";

bool DEBUG_SIMULATION_MODE = true;

// -------------------- Legacy I2C Init --------------------
static void i2c_master_init(void)
{
    i2c_config_t conf = {};
    conf.mode = I2C_MODE_MASTER;
    conf.sda_io_num = (gpio_num_t)I2C_MASTER_SDA_IO;
    conf.scl_io_num = (gpio_num_t)I2C_MASTER_SCL_IO;
    conf.sda_pullup_en = GPIO_PULLUP_ENABLE;
    conf.scl_pullup_en = GPIO_PULLUP_ENABLE;
    conf.master.clk_speed = I2C_MASTER_FREQ_HZ;

    ESP_ERROR_CHECK(i2c_param_config(I2C_MASTER_NUM, &conf));
    ESP_ERROR_CHECK(i2c_driver_install(I2C_MASTER_NUM, conf.mode, 0, 0, 0));
}

// -------------------- Legacy I2C Scanner --------------------
void scanI2CBus(void)
{
    ESP_LOGI("I2C_SCAN", "Scanning I2C bus...");
    int devices_found = 0;

    for (uint8_t addr = 1; addr < 127; addr++) {
        i2c_cmd_handle_t cmd = i2c_cmd_link_create();
        i2c_master_start(cmd);
        i2c_master_write_byte(cmd, (addr << 1) | I2C_MASTER_WRITE, true);
        i2c_master_stop(cmd);

        esp_err_t ret = i2c_master_cmd_begin(I2C_MASTER_NUM, cmd, pdMS_TO_TICKS(50));
        i2c_cmd_link_delete(cmd);

        if (ret == ESP_OK) {
            ESP_LOGI("I2C_SCAN", "Found device at address: 0x%02X", addr);
            devices_found++;
        }
    }

    if (devices_found == 0) {
        ESP_LOGW("I2C_SCAN", "No I2C devices found!");
    }
}

// -------------------- ESP-NOW INIT --------------------
void initEspNow(void)
{
    esp_err_t ret = nvs_flash_init();
    if (ret == ESP_ERR_NVS_NO_FREE_PAGES || ret == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        ret = nvs_flash_init();
    }
    ESP_ERROR_CHECK(ret);

    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    esp_netif_create_default_wifi_sta();

    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&cfg));

    ESP_ERROR_CHECK(esp_wifi_set_storage(WIFI_STORAGE_RAM));
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_start());

    ESP_ERROR_CHECK(esp_now_init());
    esp_now_peer_info_t peerInfo = {};
    uint8_t broadcastAddress[] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
    memcpy(peerInfo.peer_addr, broadcastAddress, 6);
    peerInfo.channel = 0;
    peerInfo.encrypt = false;

    if (esp_now_add_peer(&peerInfo) != ESP_OK) {
        ESP_LOGE(TAG, "Failed to add ESP-NOW peer");
    } else {
        ESP_LOGI(TAG, "ESP-NOW peer added successfully");
    }

    if (vcan::Sender::instance().init() != ESP_OK) {
        ESP_LOGW(TAG, "vcan::Sender init failed");
    }
}

void configure_log_levels(void)
{
    esp_log_level_set("*", ESP_LOG_WARN);
    esp_log_level_set("GaugeCluster",    ESP_LOG_INFO);
    esp_log_level_set("DAQ_CACHE",       ESP_LOG_VERBOSE);
    esp_log_level_set("sender_sched",    ESP_LOG_NONE);
    esp_log_level_set("mcp960x",         ESP_LOG_NONE);
    esp_log_level_set("GNSS_TEST",       ESP_LOG_NONE);
    esp_log_level_set("ADC_TEST",        ESP_LOG_NONE);
    esp_log_level_set("RTD_TEST",        ESP_LOG_NONE);
    esp_log_level_set("MAIN_TEST",       ESP_LOG_NONE);
    esp_log_level_set("MERGED_SYSTEM",   ESP_LOG_NONE);
    esp_log_level_set("VCAN_RX",         ESP_LOG_VERBOSE);
    esp_log_level_set("VCAN-SENDER",     ESP_LOG_VERBOSE);
}

// -------------------- MAIN --------------------
extern "C" void app_main(void)
{
    configure_log_levels();

    i2c_master_init();
    scanI2CBus();
    initEspNow();
    initInterruptHandlers();

    if (daq_cache_init() != ESP_OK) {
        ESP_LOGE(TAG, "Failed to initialize DAQ Cache!");
    }

    // Initialize sender scheduler and register PGNs
    sender_sched_init();

    // Send rate per message: fast enough for what each display needs, no
    // faster. Needles need 20 Hz to look smooth, lamps 10 Hz to feel instant;
    // temperatures and levels change slowly.
    sender_sched_register(PGN_SYS_HEARTBEAT, VCAN_PRIO_NORMAL, 1000);  // 1 Hz
    sender_sched_register(PGN_PT_DRIVE,      VCAN_PRIO_FAST,   50);    // 20 Hz: rpm/speed needles
    sender_sched_register(PGN_BODY_SIGNALS,  VCAN_PRIO_FAST,   100);   // 10 Hz: turn signals, beams
    sender_sched_register(PGN_PT_PRESSURES,  VCAN_PRIO_NORMAL, 250);   // 4 Hz
    sender_sched_register(PGN_PT_TEMPS,      VCAN_PRIO_NORMAL, 500);   // 2 Hz
    sender_sched_register(PGN_ELEC_LEVELS,   VCAN_PRIO_NORMAL, 500);   // 2 Hz
    sender_sched_register(PGN_NAV_MOTION,    VCAN_PRIO_NORMAL, 500);   // 2 Hz
    sender_sched_register(PGN_PT_CRUISE,     VCAN_PRIO_NORMAL, 200);   // 5 Hz: indicator follows Set promptly
    sender_sched_register(PGN_BODY_DISTANCE, VCAN_PRIO_NORMAL, 1000);  // 1 Hz
    sender_sched_register(PGN_ENV_AIR,       VCAN_PRIO_NORMAL, 1000);  // 1 Hz
    sender_sched_register(PGN_NAV_POSITION,  VCAN_PRIO_NORMAL, 1000);  // 1 Hz
    sender_sched_register(PGN_NAV_STATUS,    VCAN_PRIO_NORMAL, 1000);  // 1 Hz
    sender_sched_register(PGN_NAV_TIME,      VCAN_PRIO_NORMAL, 1000);  // 1 Hz

    // Loop-timing stats, logged once a second (tag GaugeCluster): how long a
    // pass takes bounds the real send rate (a PGN can go out at most once per pass).
    uint32_t loop_passes = 0;
    int64_t loop_max_us = 0;
    int64_t loop_window_start_us = esp_timer_get_time();

    while (true)
    {
        const int64_t pass_start_us = esp_timer_get_time();

        // 1. Sample hardware off-mutex and update cache snapshot
        daq_cache_update();

        // 2. Tick scheduler (sole owner of vCAN frame packing and transmission)
        sender_sched_tick();

        const int64_t pass_end_us = esp_timer_get_time();
        if (pass_end_us - pass_start_us > loop_max_us)
            loop_max_us = pass_end_us - pass_start_us;
        loop_passes++;
        if (pass_end_us - loop_window_start_us >= 1000000)
        {
            ESP_LOGI(TAG, "loop: %lu passes/s, max work %lld ms (+10 ms delay each)",
                     (unsigned long)loop_passes, (long long)(loop_max_us / 1000));
            loop_passes = 0;
            loop_max_us = 0;
            loop_window_start_us = pass_end_us;
        }

        // 3. Yield to FreeRTOS (~10ms cadence)
        vTaskDelay(pdMS_TO_TICKS(10));
    }
}
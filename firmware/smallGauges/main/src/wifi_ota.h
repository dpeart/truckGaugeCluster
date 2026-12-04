#pragma once

#include <stdbool.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    APP_WIFI_STATE_INIT,
    APP_WIFI_STATE_ESP_NOW_ONLY,
    APP_WIFI_STATE_PROVISIONING,
    APP_WIFI_STATE_CONNECTED,
} app_wifi_state_t;

extern bool g_ota_mode_enabled;

// Commands run by the Wi-Fi control task. Wi-Fi start/stop, provisioning,
// NVS and reboots are slow and can fail, so UI and HTTP handlers post a
// command instead of doing the work on their own task (e.g. under the LVGL lock).
typedef enum {
    WIFI_CMD_OTA_TOGGLE,          // enter OTA mode, or leave it if active
    WIFI_CMD_REBOOT,
    WIFI_CMD_RESET_PROVISIONING,  // forget Wi-Fi credentials, then reboot
    WIFI_CMD_PROV_FAILED,         // internal: provisioning failed, back to ESP-NOW
} wifi_cmd_t;

void network_setup(void);
void init_wifi_state_machine(void);

/**
 * @brief Queue a command for the Wi-Fi control task. Safe from any task,
 *        including the LVGL task and HTTP handlers. Returns quickly.
 */
esp_err_t wifi_ota_post(wifi_cmd_t cmd);

// Helpers for monitoring
app_wifi_state_t get_wifi_state(void);
const char* wifi_state_to_str(app_wifi_state_t state);
void get_wifi_ip_str(char *buf, size_t len);

#ifdef __cplusplus
}
#endif

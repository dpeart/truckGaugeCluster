#include "esp_log.h"
#include "lvgl.h"
#include "screens.h"
#include "wifi_ota.h"

static const char *TAG_UI = "UI";

void action_switch_screen(lv_event_t *e)
{
    ESP_LOGW(TAG_UI, "LONG PRESS EVENT FIRED!");

    int id = (int)lv_event_get_user_data(e);
    ESP_LOGI(TAG_UI, "User data = %d", id);

    switch (id)
    {
    case 1:
        ESP_LOGI(TAG_UI, "Switching to MAIN screen");
        lv_scr_load(objects.main);
        break;

    case 0:
        ESP_LOGI(TAG_UI, "Switching to settings screen");
        lv_scr_load(objects.settings);
        break;
    }
}

void action_button_pressed(lv_event_t *e)
{
    int id = (int)lv_event_get_user_data(e);

    ESP_LOGI(TAG_UI, "Config button pressed, id=%d", id);

    switch (id)
    {

    // These run on the LVGL task with the LVGL lock held, so they only queue
    // the work for the Wi-Fi control task and return straight away.
    case 0: // OTA toggle
        ESP_LOGI(TAG_UI, "OTA button pressed: %s OTA mode", g_ota_mode_enabled ? "exiting" : "entering");
        wifi_ota_post(WIFI_CMD_OTA_TOGGLE);
        break;

    case 1: // Reboot
        ESP_LOGI(TAG_UI, "Reboot button pressed");
        wifi_ota_post(WIFI_CMD_REBOOT);
        break;

    case 2: // Factory Reset: forget Wi-Fi credentials only, keep firmware
        ESP_LOGI(TAG_UI, "Factory Reset button pressed");
        wifi_ota_post(WIFI_CMD_RESET_PROVISIONING);
        break;

    default:
        ESP_LOGW(TAG_UI, "Unknown button ID: %d", id);
        break;
    }
}
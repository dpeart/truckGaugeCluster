#include <cstring>
#include "p4_modes.h"
#include "p4_uart.h"
#include "esp_log.h"
#include "src/ui/ui.h"        // implement ui_show_stats_screen / ui_show_telemetry_screen
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lvgl.h"
#include "esp_timer.h"

static const char *TAG = "P4_MODES";

// Global current mode (default TELEMETRY)
volatile p4_mode_t current_mode = p4_mode_t::TELEMETRY;

// ---------------------------------------------------------
// Mode API
// ---------------------------------------------------------
void p4_set_mode(p4_mode_t newMode)
{
    p4_mode_t old = current_mode;
    if (old == newMode) return;

    // update global mode
    current_mode = newMode;
    ESP_LOGI(TAG, "Mode changed: %d -> %d", static_cast<int>(old), static_cast<int>(newMode));
}

p4_mode_t p4_get_mode(void)
{
    return current_mode;
}

static volatile uint32_t s_mode_request_ms = 0;
static bool s_mode_requested = false;

static inline uint32_t now_ms()
{
    return static_cast<uint32_t>(esp_timer_get_time() / 1000ULL);
}

static void send_mode_request(uint8_t cmd)
{
    s_mode_request_ms = now_ms();
    s_mode_requested = true;
    uart_send_frame(cmd, nullptr, 0);
}

uint32_t p4_ms_since_mode_request(void)
{
    if (!s_mode_requested)
        return UINT32_MAX;
    return now_ms() - s_mode_request_ms;
}

// ---------------------------------------------------------
// Mode send helpers (P4 -> C6)
// These now call p4_set_mode so hooks run consistently.
// ---------------------------------------------------------
void send_mode_telemetry()
{
    ESP_LOGI(TAG, "Sending TELEMETRY mode to C6");
    send_mode_request(CMD_MODE_TELEMETRY);
    p4_set_mode(p4_mode_t::TELEMETRY);
}

void send_mode_c6_ota()
{
    ESP_LOGI(TAG, "Sending C6 OTA mode to C6");
    send_mode_request(CMD_MODE_C6_OTA);
    p4_set_mode(p4_mode_t::C6_OTA);
}

void send_mode_p4_ota()
{
    ESP_LOGI(TAG, "Sending P4 OTA mode to C6");
    send_mode_request(CMD_MODE_P4_OTA);
    p4_set_mode(p4_mode_t::P4_OTA);
}

void send_mode_factory_reset()
{
    ESP_LOGI(TAG, "Sending C6 FACTORY RESET mode to C6");
    send_mode_request(CMD_MODE_C6_FACTORY_RESET);
    p4_set_mode(p4_mode_t::C6_FACTORY_RESET);
}

void send_mode_reboot()
{
    ESP_LOGI(TAG, "Sending C6 REBOOT mode to C6");
    send_mode_request(CMD_MODE_C6_REBOOT);
    p4_set_mode(p4_mode_t::C6_REBOOT);
}

void send_mode_provisioning()
{
    ESP_LOGI(TAG, "Sending C6 PROVISIONING mode request");
    send_mode_request(CMD_MODE_PROVISIONING);
    p4_set_mode(p4_mode_t::PROVISIONING);
}

// ---------------------------------------------------------
// ACK handler (C6 -> P4)
// Use p4_set_mode so enter/exit hooks run.
// ---------------------------------------------------------
void handle_ack(const uint8_t *payload, uint16_t len)
{
    char msg[64] = {0};

    // Copy payload into a null-terminated string
    if (payload && len > 0)
    {
        size_t copy_len = (len < sizeof(msg) - 1) ? len : sizeof(msg) - 1;
        memcpy(msg, payload, copy_len);
        ESP_LOGI(TAG, "ACK from C6: %s", msg);
    }
    else
    {
        ESP_LOGI(TAG, "ACK from C6 (no payload)");
        return;
    }

    // ---------------------------------------------------------
    // MODE TRANSITIONS BASED ON EXACT C6 ACK STRINGS
    // ---------------------------------------------------------

    if (strcmp(msg, "Telemetry mode active") == 0)
    {
        ESP_LOGI(TAG, "Switching to TELEMETRY mode");
        p4_set_mode(p4_mode_t::TELEMETRY);
    }
    else if (strcmp(msg, "Entering C6 OTA mode") == 0)
    {
        ESP_LOGI(TAG, "C6 confirmed OTA mode");
        p4_set_mode(p4_mode_t::C6_OTA);
    }
    else if (strcmp(msg, "Entering P4 OTA mode") == 0)
    {
        ESP_LOGI(TAG, "C6 acknowledged P4 OTA request");
        p4_set_mode(p4_mode_t::P4_OTA);
    }
    else if (strcmp(msg, "Factory reset requested") == 0)
    {
        ESP_LOGW(TAG, "C6 confirmed FACTORY RESET");
        p4_set_mode(p4_mode_t::C6_FACTORY_RESET);
    }
    else if (strcmp(msg, "Rebooting C6") == 0)
    {
        ESP_LOGW(TAG, "C6 confirmed REBOOT");
        p4_set_mode(p4_mode_t::C6_REBOOT);
    }
    else if (strcmp(msg, "Entering provisioning mode") == 0)
    {
        ESP_LOGI(TAG, "C6 entered PROVISIONING mode");
        p4_set_mode(p4_mode_t::PROVISIONING);
    }
    else
    {
        ESP_LOGW(TAG, "Unknown ACK message: %s", msg);
    }
}

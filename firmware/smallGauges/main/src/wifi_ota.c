#include "sdkconfig.h"

#include "wifi_ota.h"
#include "esp_wifi.h"
#include "esp_event.h"
#include "esp_netif.h"
#include "esp_http_server.h"
#include "esp_log.h"
#include "mdns.h"
#include "wifi_provisioning/manager.h"
#include "wifi_provisioning/scheme_softap.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "freertos/queue.h"
#include "esp_system.h"
#include <stdatomic.h>

#include "ota_handler.h"
#include "gauge_select.h"
#include <string.h>

static const char *TAG = "WIFI_OTA";

#define PROV_POP "abcd1234"

// Provisioning SSID and mDNS / DHCP hostname; set from the chosen gauge variant.
static char s_name[32] = "smallGauge";
#define PROV_SSID s_name
#define HOSTNAME s_name

void wifi_ota_set_name(const char *name)
{
    if (name && name[0])
        strlcpy(s_name, name, sizeof(s_name));
}

typedef struct {
    wifi_cmd_t cmd;
    int arg;
} wifi_msg_t;

static httpd_handle_t server = NULL;
static esp_netif_t *sta_netif = NULL;

static volatile _Atomic app_wifi_state_t s_current_wifi_state = ATOMIC_VAR_INIT(APP_WIFI_STATE_INIT);
static SemaphoreHandle_t s_wifi_state_mutex = NULL;

// Provisioning-manager state. Only touched from the control task (and from
// set_wifi_mode, which runs there), so it needs no extra locking.
static bool s_prov_mgr_initialized = false;
static bool s_prov_mgr_running = false;
bool g_ota_mode_enabled = false;

static QueueHandle_t s_cmd_queue = NULL;
static void wifi_control_task(void *arg);

static void setup_mdns(void)
{
    esp_err_t err = mdns_init();
    if (err != ESP_OK)
    {
        if (err == ESP_ERR_INVALID_STATE)
            return;
        ESP_LOGE(TAG, "mDNS init failed: %s", esp_err_to_name(err));
        return;
    }
    mdns_hostname_set(HOSTNAME);
    mdns_instance_name_set(HOSTNAME);
    ESP_LOGI(TAG, "mDNS initialized as %s.local", HOSTNAME);
}

static void start_webserver(void)
{
    if (server == NULL)
    {
        httpd_config_t config = HTTPD_DEFAULT_CONFIG();
        config.lru_purge_enable = true;
        config.stack_size = 8192;

        if (httpd_start(&server, &config) == ESP_OK)
        {
            register_ota_handler(server);
            setup_mdns();
            ESP_LOGI(TAG, "HTTP OTA Webserver started successfully");
        }
        else
        {
            ESP_LOGE(TAG, "Failed to start HTTP OTA Webserver");
        }
    }
}

static void stop_webserver(void)
{
    if (server)
    {
        httpd_stop(server);
        server = NULL;
        mdns_free();
        ESP_LOGI(TAG, "HTTP Server and mDNS stopped");
    }
}

void set_wifi_mode(app_wifi_state_t new_state);

// ESP-NOW telemetry: STA mode, fixed channel, no power save. Caller holds the state mutex.
static void start_espnow_mode(void)
{
    ESP_LOGI(TAG, "Wi-Fi: ESP-NOW telemetry mode");
    esp_wifi_set_mode(WIFI_MODE_STA);
    esp_wifi_start();
    esp_wifi_set_channel(1, WIFI_SECOND_CHAN_NONE);
    esp_wifi_set_ps(WIFI_PS_NONE);
}

static void wifi_event_handler(void *arg, esp_event_base_t event_base,
                               int32_t event_id, void *event_data)
{
    app_wifi_state_t current_state = atomic_load(&s_current_wifi_state);

    if (event_base == WIFI_EVENT)
    {
        if (event_id == WIFI_EVENT_STA_START)
        {
            if (current_state == APP_WIFI_STATE_CONNECTED)
                esp_wifi_connect();
        }
        else if (event_id == WIFI_EVENT_STA_DISCONNECTED)
        {
            stop_webserver();
            if (current_state == APP_WIFI_STATE_CONNECTED)
                esp_wifi_connect();
        }
    }
    else if (event_base == IP_EVENT)
    {
        if (event_id == IP_EVENT_STA_GOT_IP)
        {
            if (current_state == APP_WIFI_STATE_CONNECTED)
                start_webserver();
        }
    }
    else if (event_base == WIFI_PROV_EVENT)
    {
        if (event_id == WIFI_PROV_CRED_SUCCESS)
        {
            ESP_LOGI(TAG, "Provisioning successful!");
            esp_restart();
        }
        else if (event_id == WIFI_PROV_CRED_FAIL)
        {
            // Don't stop Wi-Fi from inside its own event handler: hand it to the control task.
            ESP_LOGW(TAG, "Provisioning failed. Returning to ESP-NOW mode.");
            wifi_ota_post(WIFI_CMD_PROV_FAILED);
        }
    }
}

void set_wifi_mode(app_wifi_state_t new_state)
{
    if (s_wifi_state_mutex) {
        xSemaphoreTake(s_wifi_state_mutex, portMAX_DELAY);
    }

    atomic_store(&s_current_wifi_state, new_state);

    esp_wifi_disconnect();
    esp_wifi_stop();

    switch (new_state)
    {
    case APP_WIFI_STATE_INIT:
        ESP_LOGI(TAG, "Wi-Fi: Initializing...");
        break;

    case APP_WIFI_STATE_ESP_NOW_ONLY:
        start_espnow_mode();
        break;

    case APP_WIFI_STATE_PROVISIONING:
    {
        ESP_LOGI(TAG, "Wi-Fi: Provisioning mode (SoftAP)");
        wifi_prov_mgr_config_t config = {
            .scheme = wifi_prov_scheme_softap,
            .scheme_event_handler = WIFI_PROV_EVENT_HANDLER_NONE};

        esp_err_t err = ESP_OK;
        if (!s_prov_mgr_initialized)
        {
            err = wifi_prov_mgr_init(config);
            if (err == ESP_OK)
                s_prov_mgr_initialized = true;
        }

        if (err == ESP_OK)
        {
            err = wifi_prov_mgr_start_provisioning(WIFI_PROV_SECURITY_1, PROV_POP, PROV_SSID, NULL);
        }

        if (err != ESP_OK)
        {
            // Stay usable as a gauge rather than aborting.
            ESP_LOGE(TAG, "Provisioning start failed (%s); back to ESP-NOW mode", esp_err_to_name(err));
            if (s_prov_mgr_initialized)
            {
                wifi_prov_mgr_deinit();
                s_prov_mgr_initialized = false;
            }
            g_ota_mode_enabled = false;
            atomic_store(&s_current_wifi_state, APP_WIFI_STATE_ESP_NOW_ONLY);
            start_espnow_mode();
            break;
        }

        s_prov_mgr_running = true;
        break;
    }

    case APP_WIFI_STATE_CONNECTED:
        ESP_LOGI(TAG, "Wi-Fi: Connected (STA + OTA server)");
        esp_wifi_set_mode(WIFI_MODE_STA);
        esp_wifi_start();
        esp_wifi_connect();
        esp_wifi_set_ps(WIFI_PS_NONE);
        break;

    default:
        ESP_LOGW(TAG, "Unhandled Wi-Fi state: %d", new_state);
        break;
    }

    if (s_wifi_state_mutex) {
        xSemaphoreGive(s_wifi_state_mutex);
    }
}

void network_setup(void)
{
    if (s_wifi_state_mutex == NULL) {
        s_wifi_state_mutex = xSemaphoreCreateMutex();
    }

    if (s_cmd_queue == NULL) {
        s_cmd_queue = xQueueCreate(4, sizeof(wifi_msg_t));
        configASSERT(s_cmd_queue);
        BaseType_t ok = xTaskCreate(wifi_control_task, "wifi_ctrl", 4096, NULL, 4, NULL);
        configASSERT(ok == pdPASS);
    }

    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    sta_netif = esp_netif_create_default_wifi_sta();
    esp_netif_set_hostname(sta_netif, HOSTNAME);
    esp_netif_create_default_wifi_ap();
    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&cfg));
    ESP_ERROR_CHECK(esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, &wifi_event_handler, NULL));
    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, ESP_EVENT_ANY_ID, &wifi_event_handler, NULL));
    ESP_ERROR_CHECK(esp_event_handler_register(WIFI_PROV_EVENT, ESP_EVENT_ANY_ID, &wifi_event_handler, NULL));
}

void init_wifi_state_machine(void)
{
    set_wifi_mode(APP_WIFI_STATE_ESP_NOW_ONLY);
}

static void enter_ota_mode(void)
{
    g_ota_mode_enabled = true;

    wifi_prov_mgr_config_t config = {
        .scheme = wifi_prov_scheme_softap,
        .scheme_event_handler = WIFI_PROV_EVENT_HANDLER_NONE};

    if (!s_prov_mgr_initialized)
    {
        if (wifi_prov_mgr_init(config) == ESP_OK)
        {
            s_prov_mgr_initialized = true;
        }
    }

    bool provisioned = false;
    wifi_prov_mgr_is_provisioned(&provisioned);

    if (s_prov_mgr_initialized)
    {
        wifi_prov_mgr_deinit();
        s_prov_mgr_initialized = false;
    }

    if (!provisioned)
    {
        ESP_LOGW(TAG, "OTA requested but provisioning missing. Entering provisioning mode.");
        set_wifi_mode(APP_WIFI_STATE_PROVISIONING);
        return;
    }

    // If already provisioned, clean up the manager before switching to STA connected mode
    if (s_prov_mgr_initialized)
    {
        wifi_prov_mgr_deinit();
        s_prov_mgr_initialized = false;
    }
    
    set_wifi_mode(APP_WIFI_STATE_CONNECTED);
}

// Stop a running provisioning service, if any, and forget partial credentials.
static void stop_provisioning(void)
{
    if (s_prov_mgr_running)
    {
        wifi_prov_mgr_stop_provisioning();
        wifi_prov_mgr_reset_provisioning();
        s_prov_mgr_running = false;
    }
    if (s_prov_mgr_initialized)
    {
        wifi_prov_mgr_deinit();
        s_prov_mgr_initialized = false;
    }
}

static void exit_ota_mode(void)
{
    g_ota_mode_enabled = false;

    if (s_prov_mgr_running)
    {
        ESP_LOGW(TAG, "OTA exit requested — stopping active provisioning service");
    }
    stop_provisioning();

    set_wifi_mode(APP_WIFI_STATE_ESP_NOW_ONLY);
}

// Factory reset: forget the Wi-Fi credentials only. The firmware, its boot
// partition and other NVS settings are kept. After the reboot the gauge runs in
// ESP-NOW mode; pressing OTA starts provisioning again (no credentials stored).
static void reset_provisioning_and_reboot(void)
{
    ESP_LOGW(TAG, "Factory reset: clearing Wi-Fi credentials");
    stop_provisioning();

    esp_err_t err = wifi_prov_mgr_reset_provisioning();  // esp_wifi_restore()
    if (err != ESP_OK)
    {
        ESP_LOGE(TAG, "Clearing Wi-Fi credentials failed (%s)", esp_err_to_name(err));
    }

    vTaskDelay(pdMS_TO_TICKS(200));  // let the log drain
    esp_restart();
}

static void wifi_control_task(void *arg)
{
    wifi_msg_t msg;
    while (true)
    {
        if (xQueueReceive(s_cmd_queue, &msg, portMAX_DELAY) != pdTRUE)
            continue;

        switch (msg.cmd)
        {
        case WIFI_CMD_OTA_TOGGLE:
            if (g_ota_mode_enabled)
                exit_ota_mode();
            else
                enter_ota_mode();
            break;

        case WIFI_CMD_REBOOT:
            ESP_LOGI(TAG, "Reboot requested");
            vTaskDelay(pdMS_TO_TICKS(200));
            esp_restart();
            break;

        case WIFI_CMD_RESET_PROVISIONING:
            reset_provisioning_and_reboot();
            break;

        case WIFI_CMD_PROV_FAILED:
            g_ota_mode_enabled = false;
            stop_provisioning();
            set_wifi_mode(APP_WIFI_STATE_ESP_NOW_ONLY);
            break;

        case WIFI_CMD_SET_GAUGE:
            if (gauge_select_save((uint8_t)msg.arg) == ESP_OK)
            {
                ESP_LOGI(TAG, "Gauge %d selected, rebooting", msg.arg);
                vTaskDelay(pdMS_TO_TICKS(200));
                esp_restart();
            }
            break;

        case WIFI_CMD_CHANGE_GAUGE:
            // Wi-Fi credentials stay; only the variant is forgotten.
            gauge_select_clear();
            ESP_LOGI(TAG, "Gauge selection cleared, rebooting to the picker");
            vTaskDelay(pdMS_TO_TICKS(200));
            esp_restart();
            break;

        default:
            ESP_LOGW(TAG, "Unknown Wi-Fi command %d", (int)msg.cmd);
            break;
        }
    }
}

esp_err_t wifi_ota_post(wifi_cmd_t cmd)
{
    return wifi_ota_post_arg(cmd, 0);
}

esp_err_t wifi_ota_post_arg(wifi_cmd_t cmd, int arg)
{
    if (s_cmd_queue == NULL)
        return ESP_ERR_INVALID_STATE;
    wifi_msg_t msg = {.cmd = cmd, .arg = arg};
    if (xQueueSend(s_cmd_queue, &msg, 0) != pdTRUE)
    {
        ESP_LOGW(TAG, "Wi-Fi command %d dropped: queue full", (int)cmd);
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

app_wifi_state_t get_wifi_state(void)
{
    return atomic_load(&s_current_wifi_state);
}

const char *wifi_state_to_str(app_wifi_state_t state)
{
    const char *names[] = {"INIT", "ESP_NOW_ONLY", "PROVISIONING", "CONNECTED"};
    if (state >= 0 && state <= 3)
        return names[state];
    return "UNKNOWN";
}

void get_wifi_ip_str(char *buf, size_t len)
{
    esp_netif_ip_info_t ip_info;
    if (sta_netif && esp_netif_get_ip_info(sta_netif, &ip_info) == ESP_OK && ip_info.ip.addr != 0)
    {
        snprintf(buf, len, IPSTR, IP2STR(&ip_info.ip));
    }
    else
    {
        snprintf(buf, len, "N/A");
    }
}
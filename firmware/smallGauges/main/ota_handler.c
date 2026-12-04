#include <sys/param.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_system.h"
#include "ota_handler.h"
#include "wifi_ota.h"
#include "esp_http_server.h"
#include "esp_ota_ops.h"
#include "esp_log.h"
#include "esp_app_format.h"
#include "esp_app_desc.h"
#include <string.h>

static const char *TAG = "OTA";

// Consecutive socket timeouts tolerated during an upload before giving up.
#define OTA_MAX_RECV_TIMEOUTS 5

/* Simple HTML upload form */
static const char* upload_html = 
    "<html><body>"
    "<h1>Truck Gauge Update</h1>"
    "<input type=\"file\" id=\"file_input\" accept=\".bin\">"
    "<button onclick=\"upload()\">Upload Firmware</button><br><br>"
    "<hr>"
    "<h3>System Actions</h3>"
    "<button onclick=\"factoryReset()\" style=\"background-color:#ff4444; color:white;\">Factory Reset (Clear WiFi)</button>"
    "<div id=\"prg\" style=\"margin-top:20px;\"></div>"
    "<script>"
    "function upload() {"
    "  var file = document.getElementById('file_input').files[0];"
    "  if(!file) { alert('Select a .bin file first!'); return; }"
    "  var xhr = new XMLHttpRequest();"
    "  xhr.open('POST', '/update', true);"
    "  xhr.onload = function() {"
    "    if(xhr.status === 200) {"
    "      document.getElementById('prg').innerHTML = 'Update Complete! Rebooting in 5 seconds...';"
    "      setTimeout(function() { location.reload(); }, 5000);"
    "    } else { document.getElementById('prg').innerHTML = 'Error: ' + xhr.responseText; }"
    "  };"
    "  xhr.upload.onprogress = function(e) {"
    "    var p = Math.floor((e.loaded / e.total) * 100);"
    "    document.getElementById('prg').innerHTML = 'Uploading: ' + p + '%';"
    "  };"
    "  xhr.send(file);"
    "}"
    "function factoryReset() {"
    "  if(confirm('Are you sure you want to clear all WiFi settings and reboot?')) {"
    "    var xhr = new XMLHttpRequest();"
    "    xhr.open('POST', '/reset', true);"
    "    xhr.onload = function() {"
    "      document.getElementById('prg').innerHTML = xhr.responseText;"
    "      alert('Wi-Fi settings cleared. After the reboot, press OTA on the gauge to set up Wi-Fi again.');"
    "    };"
    "    xhr.send();"
    "  }"
    "}"
    "</script>"
    "</body></html>";

// Read and discard the rest of a failed upload. Closing with unread data in
// the socket makes lwIP send a reset, and the client often loses our error reply.
static void drain_request(httpd_req_t *req, int remaining, char *buf, size_t buf_len)
{
    int timeouts = 0;
    while (remaining > 0) {
        int n = httpd_req_recv(req, buf, MIN(remaining, (int)buf_len));
        if (n == HTTPD_SOCK_ERR_TIMEOUT && ++timeouts <= OTA_MAX_RECV_TIMEOUTS) continue;
        if (n <= 0) break;
        timeouts = 0;
        remaining -= n;
    }
}

// The app descriptor sits right after the image header and first segment header.
#define APP_DESC_OFFSET (sizeof(esp_image_header_t) + sizeof(esp_image_segment_header_t))
#define IMAGE_CHECK_LEN (APP_DESC_OFFSET + sizeof(esp_app_desc_t))

// Reject an upload that is not a smallGauges app before anything is written,
// e.g. the main gauge's or the sender's .bin. Returns NULL if it looks right.
static const char *check_image(const char *buf, size_t len)
{
    if (len < IMAGE_CHECK_LEN)
        return "File too small to be a firmware image";

    const esp_image_header_t *hdr = (const esp_image_header_t *)buf;
    if (hdr->magic != ESP_IMAGE_HEADER_MAGIC)
        return "Not an ESP32 firmware image";
    if (hdr->chip_id != ESP_CHIP_ID_ESP32S3)
        return "Firmware is for a different chip";

    esp_app_desc_t desc;
    memcpy(&desc, buf + APP_DESC_OFFSET, sizeof(desc));
    if (desc.magic_word != ESP_APP_DESC_MAGIC_WORD)
        return "Not an app image";

    const esp_app_desc_t *running = esp_app_get_description();
    if (strncmp(desc.project_name, running->project_name, sizeof(desc.project_name)) != 0)
    {
        ESP_LOGE(TAG, "Upload is project '%.32s', expected '%s'", desc.project_name, running->project_name);
        return "Wrong firmware: this is not a small gauge image";
    }
    ESP_LOGI(TAG, "Upload: %.32s %.32s (%.16s %.16s)", desc.project_name, desc.version, desc.date, desc.time);
    return NULL;
}

static esp_err_t ota_get_handler(httpd_req_t *req) {
    httpd_resp_set_type(req, "text/html");
    return httpd_resp_send(req, upload_html, HTTPD_RESP_USE_STRLEN);
}

static esp_err_t ota_post_handler(httpd_req_t *req)
{
    esp_ota_handle_t ota_handle = 0;
    const esp_partition_t *update_partition = esp_ota_get_next_update_partition(NULL);

    if (update_partition == NULL) {
        ESP_LOGE(TAG, "Passive OTA partition not found");
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Partition not found");
        return ESP_FAIL;
    }

    ESP_LOGI(TAG, "Update partition: %s @ 0x%lx, len=%d",
             update_partition->label,
             (unsigned long)update_partition->address,
             req->content_len);

    esp_err_t err = esp_ota_begin(update_partition, req->content_len, &ota_handle);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "esp_ota_begin failed (%s)", esp_err_to_name(err));
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "OTA Begin failed");
        return ESP_FAIL;
    }

    char buf[1024];
    _Static_assert(sizeof(buf) >= IMAGE_CHECK_LEN, "buffer must hold the image header");
    int remaining = req->content_len;
    int timeouts = 0;
    size_t have = 0;       // bytes in buf not yet written
    bool checked = false;  // image header verified

    while (remaining > 0) {
        int recv_len = httpd_req_recv(req, buf + have, MIN(remaining, (int)(sizeof(buf) - have)));
        if (recv_len <= 0) {
            if (recv_len == HTTPD_SOCK_ERR_TIMEOUT && ++timeouts <= OTA_MAX_RECV_TIMEOUTS) {
                ESP_LOGW(TAG, "OTA recv timeout, retrying (%d/%d)...", timeouts, OTA_MAX_RECV_TIMEOUTS);
                continue;
            }
            ESP_LOGE(TAG, "OTA receive failed (%d) with %d bytes left", recv_len, remaining);
            esp_ota_abort(ota_handle);
            httpd_resp_send_err(req, HTTPD_408_REQ_TIMEOUT, "Upload interrupted; nothing was installed");
            return ESP_FAIL;
        }
        timeouts = 0;
        remaining -= recv_len;
        have += recv_len;

        if (!checked) {
            if (have < IMAGE_CHECK_LEN && remaining > 0)
                continue;  // keep reading until the whole header is in buf
            const char *why = check_image(buf, have);
            if (why) {
                esp_ota_abort(ota_handle);
                drain_request(req, remaining, buf, sizeof(buf));
                httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, why);
                return ESP_FAIL;
            }
            checked = true;
        }

        err = esp_ota_write(ota_handle, buf, have);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "esp_ota_write failed (%s)", esp_err_to_name(err));
            esp_ota_abort(ota_handle);
            drain_request(req, remaining, buf, sizeof(buf));
            httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Write failed; is this a gauge .bin file?");
            return ESP_FAIL;
        }
        have = 0;
    }

    ESP_LOGI(TAG, "All data received, calling esp_ota_end");
    err = esp_ota_end(ota_handle);  // frees the handle even on failure
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "esp_ota_end failed (%s)", esp_err_to_name(err));
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR,
                            err == ESP_ERR_OTA_VALIDATE_FAILED ? "Image is corrupt or invalid" : "OTA End failed");
        return ESP_FAIL;
    }

    ESP_LOGI(TAG, "Calling esp_ota_set_boot_partition(%s)", update_partition->label);
    err = esp_ota_set_boot_partition(update_partition);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "esp_ota_set_boot_partition failed (%s)", esp_err_to_name(err));
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Set boot partition failed");
        return ESP_FAIL;
    }

    ESP_LOGI(TAG, "OTA update complete, rebooting...");
    httpd_resp_set_hdr(req, "Connection", "close");
    httpd_resp_sendstr(req, "OK");

    vTaskDelay(pdMS_TO_TICKS(1000));
    esp_restart();
    return ESP_OK;
}

static esp_err_t reset_handler(httpd_req_t *req)
{
    ESP_LOGW(TAG, "Factory reset requested via web...");
    httpd_resp_set_hdr(req, "Connection", "close");
    httpd_resp_sendstr(req, "Wi-Fi settings cleared. Rebooting...");
    vTaskDelay(pdMS_TO_TICKS(1000));  // let the response reach the browser

    // Clears only the Wi-Fi credentials, then reboots (on the Wi-Fi control task).
    wifi_ota_post(WIFI_CMD_RESET_PROVISIONING);
    return ESP_OK;
}

esp_err_t register_ota_handler(httpd_handle_t server)
{
    httpd_uri_t index_uri = {
        .uri = "/",
        .method = HTTP_GET,
        .handler = ota_get_handler,
        .user_ctx = NULL
    };
    httpd_register_uri_handler(server, &index_uri);

    httpd_uri_t ota_get_uri = {
        .uri = "/update",
        .method = HTTP_GET,
        .handler = ota_get_handler,
        .user_ctx = NULL
    };
    httpd_register_uri_handler(server, &ota_get_uri);

    httpd_uri_t ota_uri = {
        .uri = "/update",
        .method = HTTP_POST,
        .handler = ota_post_handler,
        .user_ctx = NULL
    };
    httpd_register_uri_handler(server, &ota_uri);

    httpd_uri_t reset_uri = {
        .uri = "/reset",
        .method = HTTP_POST,
        .handler = reset_handler,
        .user_ctx = NULL
    };
    return httpd_register_uri_handler(server, &reset_uri);
}
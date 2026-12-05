#include <sys/param.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_system.h"
#include "ota_handler.h"
#include "nvs_flash.h"
#include "esp_http_server.h"
#include "esp_ota_ops.h"
#include "esp_log.h"
#include "wifi_ota.h"
#include "c6_uart.h"
#include "c6_modes.h"

static const char *TAG = "OTA";

/* Simple HTML upload form */
static const char *upload_html =
    "<html><body>"
    "<h1>Truck Gauge Update</h1>"
    "<div style='padding:10px; border:2px solid #444; display:inline-block; margin-bottom:20px;'>"
    "<b>OTA Mode:</b> %s"
    "</div><br><br>"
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
    "  xhr.setRequestHeader('Content-Type', 'application/octet-stream');"
    "  xhr.onload = function() {"
    "    if(xhr.status === 200) {"
    "      document.getElementById('prg').innerHTML = 'Update Complete!';"
    "    } else { document.getElementById('prg').innerHTML = 'Error: ' + xhr.responseText; }"
    "  };"
    "  xhr.upload.onprogress = function(e) {"
    "    var p = Math.floor((e.loaded / e.total) * 100);"
    "    document.getElementById('prg').innerHTML = 'Uploading: ' + p + '%%';"
    "  };"
    "  xhr.send(file);"
    "}"
    "function factoryReset() {"
    "  if(confirm(\"Are you sure you want to clear all WiFi settings and reboot?\")) {"
    "    var xhr = new XMLHttpRequest();"
    "    xhr.open('POST', '/reset', true);"
    "    xhr.onload = function() {"
    "      document.getElementById('prg').innerHTML = xhr.responseText;"
    "      alert('Device is resetting. Connect to the Setup AP to re-provision.');"
    "    };"
    "    xhr.send();"
    "  }"
    "}"
    "</script>"
    "</body></html>";

static esp_err_t ota_get_handler(httpd_req_t *req)
{
    ota_target_t target = wifi_ota_get_target();
    const char *mode_str = (target == OTA_TARGET_C6)
                               ? "C6 Firmware Update"
                               : "P4 Firmware Update";

    char page_buf[MAX_PAYLOAD];
    snprintf(page_buf, sizeof(page_buf), upload_html, mode_str);

    httpd_resp_set_type(req, "text/html");
    return httpd_resp_send(req, page_buf, HTTPD_RESP_USE_STRLEN);
}

static esp_err_t ota_post_handler(httpd_req_t *req)
{
    ota_target_t target = wifi_ota_get_target();
    ESP_LOGI(TAG, "OTA POST handler invoked (target=%s)",
             (target == OTA_TARGET_C6) ? "C6" : "P4");

    esp_ota_handle_t ota_handle = 0;
    const esp_partition_t *update_partition = NULL;

    ESP_LOGI(TAG, "HTTP content_len = %d", req->content_len);

    if (target == OTA_TARGET_C6)
    {
        update_partition = esp_ota_get_next_update_partition(NULL);
        if (!update_partition)
        {
            ESP_LOGE(TAG, "Passive OTA partition not found");
            httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Partition not found");
            return ESP_FAIL;
        }

        ESP_LOGI(TAG, "Update partition: %s @ 0x%lx, len=%d",
                 update_partition->label,
                 (unsigned long)update_partition->address,
                 req->content_len);

        esp_err_t err = esp_ota_begin(update_partition, req->content_len, &ota_handle);
        if (err != ESP_OK)
        {
            ESP_LOGE(TAG, "esp_ota_begin failed (%s)", esp_err_to_name(err));
            httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Target Begin failed");
            return ESP_FAIL;
        }
    }
    else
    {
        ESP_LOGI(TAG, "P4 OTA: streaming firmware to P4");

        uint32_t total_len = req->content_len;
        ESP_LOGI(TAG, "Waiting for P4 initializing OTA session...");
        link_reply_t r = uart_request(CMD_C6_UPLOAD_BEGIN, (uint8_t *)&total_len,
                                      sizeof(total_len), 15000);
        if (r != LINK_ACK)
        {
            ESP_LOGE(TAG, "P4 failed to initialize session (%s)",
                     r == LINK_NACK ? "NACK" : "timeout");
            httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR,
                                r == LINK_NACK ? "P4 rejected OTA begin" : "P4 Initialization Timeout");
            return ESP_FAIL;
        }

        ESP_LOGI(TAG, "P4 initialized. Starting data stream.");
    }

    static char buf[MAX_PAYLOAD];
    int remaining = req->content_len;
    int total_streamed = 0;

    while (remaining > 0)
    {
        // P4 chunks carry a 4-byte offset, so read slightly less per chunk
        int to_read = MIN(remaining, (target == OTA_TARGET_C6) ? MAX_PAYLOAD : FW_CHUNK_DATA);
        int recv_len = httpd_req_recv(req, buf, to_read);

        if (recv_len <= 0)
        {
            if (recv_len == HTTPD_SOCK_ERR_TIMEOUT)
            {
                ESP_LOGW(TAG, "OTA recv timeout, retrying...");
                continue;
            }
            ESP_LOGE(TAG, "OTA receive failed (%d)", recv_len);
            return ESP_FAIL;
        }

        if (target == OTA_TARGET_C6)
        {
            esp_err_t err = esp_ota_write(ota_handle, buf, recv_len);
            if (err != ESP_OK)
            {
                ESP_LOGE(TAG, "esp_ota_write failed (%s)", esp_err_to_name(err));
                return ESP_FAIL;
            }
        }
        else
        {
            if (!uart_send_firmware_chunk((uint32_t)total_streamed, (uint8_t *)buf, recv_len))
            {
                // The P4 aborts its session on its own after a few seconds idle.
                httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR,
                                    "P4 did not accept firmware chunk");
                return ESP_FAIL;
            }
            total_streamed += recv_len;
        }

        remaining -= recv_len;
    }

    if (target == OTA_TARGET_C6)
    {
        ESP_LOGI(TAG, "All data received, calling esp_ota_end");
        esp_err_t err = esp_ota_end(ota_handle);
        if (err != ESP_OK)
        {
            ESP_LOGE(TAG, "esp_ota_end failed (%s)", esp_err_to_name(err));
            httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "OTA End failed");
            return ESP_FAIL;
        }

        ESP_LOGI(TAG, "Calling esp_ota_set_boot_partition(%s)", update_partition->label);
        err = esp_ota_set_boot_partition(update_partition);
        if (err != ESP_OK)
        {
            ESP_LOGE(TAG, "esp_ota_set_boot_partition failed (%s)", esp_err_to_name(err));
            httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Set boot partition failed");
            return ESP_FAIL;
        }

        ESP_LOGI(TAG, "OTA update complete, rebooting...");
        uart_send_frame(CMD_C6_UPLOAD_END, NULL, 0);
        httpd_resp_set_hdr(req, "Connection", "close");
        httpd_resp_sendstr(req, "OK");

        vTaskDelay(pdMS_TO_TICKS(1000));
        esp_restart();
    }
    else
    {
        if (total_streamed != req->content_len)
        {
            ESP_LOGE(TAG, "P4 OTA ERROR: streamed %d of %d bytes -- aborting",
                     total_streamed, req->content_len);
            httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR,
                                "P4 OTA truncated");
            return ESP_FAIL;
        }

        // The P4 validates the image and sets its boot partition before
        // replying, so the browser gets the real result. It reboots after ACK.
        ESP_LOGI(TAG, "P4 OTA stream complete. Waiting for P4 to finalize...");
        link_reply_t r = uart_request(CMD_STREAM_FIRMWARE_DONE, NULL, 0, 20000);
        if (r != LINK_ACK)
        {
            ESP_LOGE(TAG, "P4 finalize failed (%s)", r == LINK_NACK ? "NACK" : "timeout");
            httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR,
                                r == LINK_NACK ? "P4 rejected the image" : "P4 finalize timeout");
            return ESP_FAIL;
        }

        ESP_LOGI(TAG, "P4 accepted the image and is rebooting");
        httpd_resp_set_hdr(req, "Connection", "close");
        httpd_resp_sendstr(req, "OK");
    }

    return ESP_OK;
}

static esp_err_t reset_handler(httpd_req_t *req)
{
    ESP_LOGW(TAG, "Factory reset requested via web...");
    httpd_resp_set_hdr(req, "Connection", "close");
    httpd_resp_sendstr(req, "Provisioning cleared. Rebooting to Setup Mode...");
    vTaskDelay(pdMS_TO_TICKS(1000));
    nvs_flash_erase();
    esp_restart();
    return ESP_OK;
}

esp_err_t register_ota_handler(httpd_handle_t server)
{
    httpd_uri_t index_uri = {
        .uri = "/",
        .method = HTTP_GET,
        .handler = ota_get_handler,
        .user_ctx = NULL};
    httpd_register_uri_handler(server, &index_uri);

    httpd_uri_t ota_get_uri = {
        .uri = "/update",
        .method = HTTP_GET,
        .handler = ota_get_handler,
        .user_ctx = NULL};
    httpd_register_uri_handler(server, &ota_get_uri);

    httpd_uri_t ota_uri = {
        .uri = "/update",
        .method = HTTP_POST,
        .handler = ota_post_handler,
        .user_ctx = NULL};
    httpd_register_uri_handler(server, &ota_uri);

    httpd_uri_t reset_uri = {
        .uri = "/reset",
        .method = HTTP_POST,
        .handler = reset_handler,
        .user_ctx = NULL};
    return httpd_register_uri_handler(server, &reset_uri);
}
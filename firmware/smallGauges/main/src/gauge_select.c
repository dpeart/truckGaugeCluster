#include "gauge_select.h"
#include "wifi_ota.h"
#include "nvs.h"
#include "esp_log.h"
#include "lvgl.h"
#include <stdint.h>

static const char *TAG = "GAUGE_SEL";

#define NVS_NAMESPACE "gauge"
#define NVS_KEY       "variant"

// Defined by the gauge_variantN components (the only global symbol each exports).
extern const gauge_variant_t g_gauge_variant_1;
extern const gauge_variant_t g_gauge_variant_2;
extern const gauge_variant_t g_gauge_variant_3;
extern const gauge_variant_t g_gauge_variant_4;
extern const gauge_variant_t g_gauge_variant_5;

static const gauge_variant_t *const s_variants[GAUGE_VARIANT_COUNT] = {
    &g_gauge_variant_1, &g_gauge_variant_2, &g_gauge_variant_3,
    &g_gauge_variant_4, &g_gauge_variant_5,
};

const gauge_variant_t *gauge_select_by_id(uint8_t id)
{
    if (id < 1 || id > GAUGE_VARIANT_COUNT) return NULL;
    return s_variants[id - 1];
}

const gauge_variant_t *gauge_select_load(void)
{
    nvs_handle_t h;
    if (nvs_open(NVS_NAMESPACE, NVS_READONLY, &h) != ESP_OK)
        return NULL;  // namespace not created yet: nothing chosen

    uint8_t id = 0;
    esp_err_t err = nvs_get_u8(h, NVS_KEY, &id);
    nvs_close(h);
    if (err != ESP_OK)
        return NULL;

    const gauge_variant_t *v = gauge_select_by_id(id);
    if (v == NULL)
        ESP_LOGW(TAG, "Stored gauge id %u is not valid; showing the picker", id);
    return v;
}

esp_err_t gauge_select_save(uint8_t id)
{
    if (gauge_select_by_id(id) == NULL) return ESP_ERR_INVALID_ARG;

    nvs_handle_t h;
    esp_err_t err = nvs_open(NVS_NAMESPACE, NVS_READWRITE, &h);
    if (err == ESP_OK)
    {
        err = nvs_set_u8(h, NVS_KEY, id);
        if (err == ESP_OK) err = nvs_commit(h);
        nvs_close(h);
    }
    if (err != ESP_OK)
        ESP_LOGE(TAG, "Saving gauge %u failed (%s)", id, esp_err_to_name(err));
    return err;
}

esp_err_t gauge_select_clear(void)
{
    nvs_handle_t h;
    esp_err_t err = nvs_open(NVS_NAMESPACE, NVS_READWRITE, &h);
    if (err == ESP_OK)
    {
        err = nvs_erase_key(h, NVS_KEY);
        if (err == ESP_ERR_NVS_NOT_FOUND) err = ESP_OK;
        if (err == ESP_OK) err = nvs_commit(h);
        nvs_close(h);
    }
    if (err != ESP_OK)
        ESP_LOGE(TAG, "Clearing gauge selection failed (%s)", esp_err_to_name(err));
    return err;
}

// -----------------------------------------------------------------------------
// Picker screen (360x360 round panel)
// -----------------------------------------------------------------------------

#define BTN_W   230
#define BTN_H   44
#define BTN_GAP 8
#define BTN_TOP 56   // 5 buttons end at y=308; corners stay inside the circle

static void picker_btn_cb(lv_event_t *e)
{
    int id = (int)(intptr_t)lv_event_get_user_data(e);
    ESP_LOGI(TAG, "Picker: gauge %d chosen", id);

    // Grey out everything so a second tap does nothing while we reboot.
    lv_obj_t *scr = lv_obj_get_parent(lv_event_get_target(e));
    for (uint32_t i = 0; i < lv_obj_get_child_cnt(scr); i++)
        lv_obj_add_state(lv_obj_get_child(scr, i), LV_STATE_DISABLED);

    wifi_ota_post_arg(WIFI_CMD_SET_GAUGE, id);
}

void gauge_picker_show(void)
{
    lv_obj_t *scr = lv_obj_create(NULL);
    lv_obj_clear_flag(scr, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_bg_color(scr, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);

    lv_obj_t *title = lv_label_create(scr);
    lv_label_set_text(title, "Select gauge");
    lv_obj_set_style_text_font(title, &lv_font_montserrat_16, 0);
    lv_obj_set_style_text_color(title, lv_color_white(), 0);
    lv_obj_align(title, LV_ALIGN_TOP_MID, 0, 26);

    for (int i = 0; i < GAUGE_VARIANT_COUNT; i++)
    {
        const gauge_variant_t *v = s_variants[i];

        lv_obj_t *btn = lv_btn_create(scr);
        lv_obj_set_size(btn, BTN_W, BTN_H);
        lv_obj_align(btn, LV_ALIGN_TOP_MID, 0, BTN_TOP + i * (BTN_H + BTN_GAP));
        lv_obj_add_event_cb(btn, picker_btn_cb, LV_EVENT_CLICKED, (void *)(intptr_t)v->id);

        lv_obj_t *label = lv_label_create(btn);
        lv_label_set_text_fmt(label, "%u   %s", v->id, v->description);
        lv_obj_set_style_text_font(label, &lv_font_montserrat_14, 0);
        lv_obj_center(label);
    }

    lv_scr_load(scr);
}

#include "gauge_variant.h"
#include "esp_log.h"
#include <stdint.h>

static const char *TAG = "UI";

static const gauge_variant_t *s_active = NULL;
static gauge_button_handler_t s_button_handler = NULL;

const gauge_variant_t *gauge_active_variant(void) { return s_active; }
void gauge_set_active_variant(const gauge_variant_t *variant) { s_active = variant; }
void gauge_set_button_handler(gauge_button_handler_t handler) { s_button_handler = handler; }

// -----------------------------------------------------------------------------
// EEZ action callbacks. Every variant's generated screens.c refers to these
// names, so they live here (shared), not in a variant.
// -----------------------------------------------------------------------------

void action_switch_screen(lv_event_t *e)
{
    if (s_active == NULL) return;

    int id = (int)(intptr_t)lv_event_get_user_data(e);
    switch (id)
    {
    case 1:
        ESP_LOGI(TAG, "Switching to main screen");
        lv_scr_load(s_active->main_screen());
        break;
    case 0:
        ESP_LOGI(TAG, "Switching to settings screen");
        lv_scr_load(s_active->settings_screen());
        break;
    default:
        ESP_LOGW(TAG, "Unknown screen id %d", id);
        break;
    }
}

void action_button_pressed(lv_event_t *e)
{
    int id = (int)(intptr_t)lv_event_get_user_data(e);
    ESP_LOGI(TAG, "Settings button pressed, id=%d", id);
    if (s_button_handler)
        s_button_handler(id);
    else
        ESP_LOGW(TAG, "No button handler registered");
}

// -----------------------------------------------------------------------------
// Stale-link overlay: dims the main screen and shows "NO DATA".
// -----------------------------------------------------------------------------

static lv_obj_t *s_stale_overlay = NULL;
static bool s_stale_shown = false;

// Built lazily on first use so it sits on top of everything EEZ created.
static void create_stale_overlay(lv_obj_t *parent)
{
    s_stale_overlay = lv_obj_create(parent);
    lv_obj_remove_style_all(s_stale_overlay);
    lv_obj_set_size(s_stale_overlay, LV_PCT(100), LV_PCT(100));
    lv_obj_center(s_stale_overlay);
    lv_obj_add_flag(s_stale_overlay, LV_OBJ_FLAG_IGNORE_LAYOUT | LV_OBJ_FLAG_FLOATING);
    // Not clickable: touches pass through to the gauge's own buttons underneath.
    lv_obj_clear_flag(s_stale_overlay, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);

    // A translucent black layer dims whatever is underneath (~40% brightness).
    lv_obj_set_style_bg_color(s_stale_overlay, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(s_stale_overlay, LV_OPA_60, 0);

    lv_obj_t *label = lv_label_create(s_stale_overlay);
    lv_label_set_text(label, "NO DATA");
    if (s_active->overlay_font)
        lv_obj_set_style_text_font(label, s_active->overlay_font, 0);
    lv_obj_set_style_text_color(label, lv_color_white(), 0);
    lv_obj_center(label);
}

void gauge_ui_set_stale(bool stale)
{
    if (s_active == NULL) return;
    lv_obj_t *main_screen = s_active->main_screen();
    if (main_screen == NULL) return;
    if (stale == s_stale_shown && s_stale_overlay != NULL) return;

    if (s_stale_overlay == NULL)
    {
        if (!stale) { s_stale_shown = false; return; }  // nothing to hide yet
        create_stale_overlay(main_screen);
    }

    if (stale)
    {
        lv_obj_move_foreground(s_stale_overlay);
        lv_obj_clear_flag(s_stale_overlay, LV_OBJ_FLAG_HIDDEN);
    }
    else
    {
        lv_obj_add_flag(s_stale_overlay, LV_OBJ_FLAG_HIDDEN);
    }
    s_stale_shown = stale;
}

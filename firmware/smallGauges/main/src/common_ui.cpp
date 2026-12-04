#include "common_ui.h"
#include "vcan_protocol.h"
#include "ST77916.h"
#include "lvgl.h"
#include "screens.h"
#include "fonts.h"

static uint16_t last_processed_digital_pins = 0x0000;

void process_indicators(uint16_t current_pins)
{
    // Determine current headlight state using your real bit masks
    bool headlights_now =
        (current_pins & VCAN_BIT(DIG_HEAD_HIGH)) ||
        (current_pins & VCAN_BIT(DIG_HEAD_LOW));

    // Determine previous headlight state
    bool headlights_prev =
        (last_processed_digital_pins & VCAN_BIT(DIG_HEAD_HIGH)) ||
        (last_processed_digital_pins & VCAN_BIT(DIG_HEAD_LOW));

    // Only update backlight if something changed
    if (headlights_now != headlights_prev)
    {
        if (headlights_now)
            Set_Backlight(60);
        else
            Set_Backlight(100);
    }

    last_processed_digital_pins = current_pins;
}

// -----------------------------------------------------------------------------
// Stale-link overlay
// -----------------------------------------------------------------------------

static lv_obj_t *s_stale_overlay = nullptr;
static bool s_stale_shown = false;

// Built lazily on first use so it sits on top of everything EEZ created.
static void create_stale_overlay(void)
{
    s_stale_overlay = lv_obj_create(objects.main);
    lv_obj_remove_style_all(s_stale_overlay);
    lv_obj_set_size(s_stale_overlay, LV_PCT(100), LV_PCT(100));
    lv_obj_center(s_stale_overlay);
    lv_obj_add_flag(s_stale_overlay, LV_OBJ_FLAG_IGNORE_LAYOUT | LV_OBJ_FLAG_FLOATING);
    // Let touches pass through to the gauge's buttons underneath.
    lv_obj_clear_flag(s_stale_overlay, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);

    // A translucent black layer dims whatever is underneath (~40% brightness).
    lv_obj_set_style_bg_color(s_stale_overlay, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(s_stale_overlay, LV_OPA_60, 0);

    lv_obj_t *label = lv_label_create(s_stale_overlay);
    lv_label_set_text(label, "NO DATA");
    lv_obj_set_style_text_font(label, &ui_font_roboto_mono_30, 0);
    lv_obj_set_style_text_color(label, lv_color_white(), 0);
    lv_obj_center(label);
}

void ui_set_stale(bool stale)
{
    if (objects.main == nullptr) return;
    if (stale == s_stale_shown && s_stale_overlay != nullptr) return;

    if (s_stale_overlay == nullptr)
    {
        if (!stale) { s_stale_shown = false; return; }  // nothing to hide yet
        create_stale_overlay();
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

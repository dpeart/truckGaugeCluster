#include "updateUI.h"
#include "small_gauge.h" // per-gauge module(s)
#include <math.h>
#include <stdlib.h>
#include "lvgl.h" // ensure LVGL types are available for update helpers
#include "ui.h"   // your objects/screen state headers

static int32_t cached_iat = -999;
static int32_t cached_egt = -999;
static int32_t cached_battery = -999;

void update_iat_meter(float temp_f)
{
    if (objects.iat == NULL || isnan(temp_f)) return;

    int32_t display_val = lroundf(temp_f);
    if (display_val != cached_iat)
    {
        lv_meter_set_indicator_value(objects.iat, screen_main_state.iat_temp, display_val);
        cached_iat = display_val;
    }
}

void update_egt_meter(float temp_f)
{
    if (objects.egt == NULL || isnan(temp_f)) return;

    int32_t display_val = lroundf(temp_f);
    if (display_val != cached_egt)
    {
        lv_meter_set_indicator_value(objects.egt, screen_main_state.egt_temp, display_val);
        cached_egt = display_val;
    }
}

void update_battery_arc(float volts)
{
    if (objects.battery == NULL || isnan(volts)) return;

    // The arc's range is in tenths of a volt (115 = 11.5 V).
    int32_t display_val = lroundf(volts * 10.0f);
    if (display_val != cached_battery)
    {
        lv_arc_set_value(objects.battery, display_val);
        cached_battery = display_val;
    }
}

// Single entry point called by gauge_task
void gauge_ui_update(bool is_stale)
{

    // Call per-gauge draw functions while LVGL is locked by the caller.
    // Each gauge module performs its own smoothing and calls the update_* helpers above.
    small_gauge_draw();
}
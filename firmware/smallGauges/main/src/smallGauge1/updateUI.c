#include "updateUI.h"
#include "small_gauge.h"
#include "lvgl.h"
#include "ui.h"
#include <math.h>
#include <stdlib.h>

static int32_t cached_coolant = -999;
static int32_t cached_oil = -999;
static int32_t cached_fuel = -999;

void update_coolant_meter(float temp_f)
{
    if (objects.coolant_temp == NULL || isnan(temp_f)) return;

    int32_t display_val = lroundf(temp_f);
    if (display_val != cached_coolant)
    {
        lv_meter_set_indicator_value(objects.coolant_temp, screen_main_state.coolant_temp, display_val);
        cached_coolant = display_val;
    }
}

void update_oil_pressure_meter(float psi)
{
    if (objects.oil_pressure == NULL || isnan(psi)) return;

    int32_t display_val = lroundf(psi);
    if (abs(display_val - cached_oil) > UPDATE_THRESHOLD)
    {
        lv_meter_set_indicator_value(objects.oil_pressure, screen_main_state.oil_pressure, display_val);
        cached_oil = display_val;
    }
}

void update_fuel_arc(float pct)
{
    if (objects.fuel_level == NULL || isnan(pct)) return;

    int32_t display_val = lroundf(pct);
    if (abs(display_val - cached_fuel) > UPDATE_THRESHOLD)
    {
        lv_arc_set_value(objects.fuel_level, display_val);
        cached_fuel = display_val;
    }
}

void gauge_ui_update(bool is_stale)
{
    small_gauge_draw();
}
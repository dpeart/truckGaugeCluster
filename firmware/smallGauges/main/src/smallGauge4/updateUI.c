// updateUI.c
#include "updateUI.h"
#include "small_gauge.h"
#include "lvgl.h"
#include "ui.h"
#include "esp_log.h"
#include <math.h>
#include <stdlib.h>
#include <inttypes.h>

static const char *TAG = "updateUI";

static int32_t cached_oil_temp = -999;
static int32_t cached_boost = -999;

void update_oil_temp_meter(float temp_f) {
    if (objects.oil_temp == NULL || isnan(temp_f)) return;

    int32_t display_val = lroundf(temp_f);
    if (display_val != cached_oil_temp) {   // any whole-degree change, as before
        ESP_LOGD(TAG, "Oil temp: %.1f F -> %" PRId32, temp_f, display_val);
        lv_meter_set_indicator_value(objects.oil_temp, screen_main_state.oil_temp, display_val);
        cached_oil_temp = display_val;
    }
}

void update_boost_pressure_meter(float psi) {
    if (objects.boost_pressure == NULL || isnan(psi)) return;

    int32_t display_val = lroundf(psi);
    if (abs(display_val - cached_boost) > UPDATE_THRESHOLD) {
        ESP_LOGD(TAG, "Boost: %.2f psi -> %" PRId32, psi, display_val);
        lv_meter_set_indicator_value(objects.boost_pressure, screen_main_state.boost_pressure, display_val);
        cached_boost = display_val;
    }
}

void gauge_ui_update(bool is_stale) {
    
    // Call per-gauge draw functions while LVGL lock is held by the caller
    small_gauge_draw();
}
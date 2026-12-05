// small_gauge.cpp
#include "small_gauge.h"
#include "vcan_protocol.h"
#include "vcan_receiver.h"
#include "vcan_codec.h"
#include "updateUI.h"
#include "esp_log.h"
#include "esp_timer.h"
#include <cstddef>
#include <cmath>

static const char *TAG = "small_gauge";

/* Smoothing state */
static float s_oil_lerp = 0.0f;
static float s_boost_lerp = 0.0f;
static const float LERP_ALPHA = 0.15f;

// Eases the displayed value toward a new reading. A reading that is "not
// available" (NAN) is skipped, so the needle holds instead of jumping.
static inline void ease_toward(float &shown, float reading, float alpha)
{
    if (!std::isnan(reading)) shown += (reading - shown) * alpha;
}

extern "C" void small_gauge_init(void)
{
    s_oil_lerp = 0.0f;
    s_boost_lerp = 0.0f;
    ESP_LOGI(TAG, "initialized (boost+oil)");
}

extern "C" void small_gauge_deinit(void)
{
    ESP_LOGI(TAG, "deinitialized");
}

/**
 * @brief Step 1: Poll VCAN receiver & compute LERP values + logging.
 * @note Call this OUTSIDE of the lvgl_lock() window.
 */
extern "C" void small_gauge_update(void)
{
    auto& receiver = vcan::Receiver::instance();

    vcan_pt_temps_t temps;
    if (receiver.read(PGN_PT_TEMPS, temps))
        ease_toward(s_oil_lerp, vcan_dec_temp_f(temps.oil), LERP_ALPHA);

    vcan_pt_pressures_t press;
    if (receiver.read(PGN_PT_PRESSURES, press))
        ease_toward(s_boost_lerp, vcan_dec_psi(press.boost), LERP_ALPHA);

    // Rate-limited so the console stays readable.
    static uint32_t last_log_ms = 0;
    const uint32_t now = (uint32_t)(esp_timer_get_time() / 1000ULL);
    if (now - last_log_ms >= 500)
    {
        last_log_ms = now;
        ESP_LOGI(TAG, "oil %.1f F | boost %.2f psi", s_oil_lerp, s_boost_lerp);
    }
}

/**
 * @brief Step 2: Apply smoothed values (°F, psi) to the LVGL widgets.
 * @note Call this INSIDE the lvgl_lock() window.
 */
extern "C" void small_gauge_draw(void)
{
    update_oil_temp_meter(s_oil_lerp);
    update_boost_pressure_meter(s_boost_lerp);
}

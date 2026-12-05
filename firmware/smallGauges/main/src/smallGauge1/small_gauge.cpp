#include "small_gauge.h"
#include "vcan_protocol.h"
#include "vcan_receiver.h"
#include "vcan_codec.h"
#include "updateUI.h"

#include "esp_log.h"
#include <cstddef>
#include <cmath>

static const char *TAG = "small_gauge";

/* Local UI smoothing state */
static float s_coolant_lerp = 0.0f;
static float s_oil_lerp = 0.0f;
static float s_fuel_lerp = 0.0f;

static constexpr float LERP_ALPHA = 0.15f;

// Eases the displayed value toward a new reading. A reading that is "not
// available" (NAN) is skipped, so the needle holds instead of jumping.
static inline void ease_toward(float &shown, float reading, float alpha)
{
    if (!std::isnan(reading)) shown += (reading - shown) * alpha;
}


extern "C" void small_gauge_init(void)
{
    s_coolant_lerp = 0.0f;
    s_oil_lerp = 0.0f;
    s_fuel_lerp = 0.0f;
    ESP_LOGI(TAG, "initialized small_gauge");
}

extern "C" void small_gauge_deinit(void)
{
    ESP_LOGI(TAG, "deinitialized");
}

/**
 * @brief Step 1: Poll VCAN receiver & compute LERP values.
 * @note Call this OUTSIDE of the lvgl_lock() window.
 */
extern "C" void small_gauge_update(void)
{
    auto &receiver = vcan::Receiver::instance();

    vcan_pt_temps_t temps;
    if (receiver.read(PGN_PT_TEMPS, temps))
        ease_toward(s_coolant_lerp, vcan_dec_temp_f(temps.coolant), LERP_ALPHA);

    vcan_pt_pressures_t press;
    if (receiver.read(PGN_PT_PRESSURES, press))
        ease_toward(s_oil_lerp, vcan_dec_psi(press.oil), LERP_ALPHA);

    vcan_elec_levels_t levels;
    if (receiver.read(PGN_ELEC_LEVELS, levels))
        ease_toward(s_fuel_lerp, vcan_dec_pct(levels.fuel_level), LERP_ALPHA);
}

/**
 * @brief Step 2: Apply smoothed values (°F, psi, %) to the LVGL widgets.
 * @note Call this INSIDE the lvgl_lock() window.
 */
extern "C" void small_gauge_draw(void)
{
    update_coolant_meter(s_coolant_lerp);
    update_oil_pressure_meter(s_oil_lerp);
    update_fuel_arc(s_fuel_lerp);
}

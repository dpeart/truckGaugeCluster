#include "small_gauge.h"
#include "esp_log.h"
#include "vcan_receiver.h"
#include "vcan_codec.h"
#include "vcan_protocol.h"
#include "updateUI.h"

#include <cstddef>
#include <cmath>

static const char *TAG = "small_gauge";

/* Local UI smoothing states */
static float s_iat_lerp  = 0.0f;
static float s_egt_lerp  = 0.0f;
static float s_batt_lerp = 0.0f;
static constexpr float LERP_ALPHA = 0.15f;

// Eases the displayed value toward a new reading. A reading that is "not
// available" (NAN) is skipped, so the needle holds instead of jumping.
static inline void ease_toward(float &shown, float reading, float alpha)
{
    if (!std::isnan(reading)) shown += (reading - shown) * alpha;
}


extern "C" void small_gauge_init(void)
{
    s_iat_lerp  = 0.0f;
    s_egt_lerp  = 0.0f;
    s_batt_lerp = 0.0f;
    ESP_LOGI(TAG, "small_gauge C++ initialized");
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
    auto& receiver = vcan::Receiver::instance();

    vcan_env_air_t air;
    if (receiver.read(PGN_ENV_AIR, air))
        ease_toward(s_iat_lerp, vcan_dec_temp_f(air.intake), LERP_ALPHA);

    vcan_pt_temps_t temps;
    if (receiver.read(PGN_PT_TEMPS, temps))
        ease_toward(s_egt_lerp, vcan_dec_temp_f(temps.egt), LERP_ALPHA);

    vcan_elec_levels_t levels;
    if (receiver.read(PGN_ELEC_LEVELS, levels))
        ease_toward(s_batt_lerp, vcan_dec_volt(levels.battery), LERP_ALPHA);
}

/**
 * @brief Step 2: Apply smoothed values (°F, °F, volts) to the LVGL widgets.
 * @note Call this INSIDE the lvgl_lock() window.
 */
extern "C" void small_gauge_draw(void)
{
    update_iat_meter(s_iat_lerp);
    update_egt_meter(s_egt_lerp);
    update_battery_arc(s_batt_lerp);
}

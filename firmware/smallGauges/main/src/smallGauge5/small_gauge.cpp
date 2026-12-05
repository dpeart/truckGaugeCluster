// small_gauge.cpp
// Info gauge module: GPS heading, ambient temp, GNSS time, and indicator flags

#include "small_gauge.h"
#include "vcan_protocol.h"
#include "vcan_receiver.h"
#include "vcan_codec.h"
#include "updateUI.h"
#include "esp_log.h"
#include "esp_timer.h"
#include <cstddef>
#include <cmath>
#include <cstring>
#include <inttypes.h>

static const char *TAG = "small_gauge";

/* Cached state for UI update. NAN / false = no data yet. */
static float    s_ambient_f     = NAN;
static bool     s_time_valid    = false;
static uint8_t  s_hour          = 0;
static uint8_t  s_minute        = 0;
static char     s_compass_str[5] = "--";

/* Evaluated indicator flags */
static bool s_ind_wif      = false;
static bool s_ind_washer   = false;
static bool s_ind_low_fuel = false;
static bool s_ind_low_batt = false;
static bool s_ind_eng_temp = false;
static bool s_ind_low_oil  = false;
static bool s_ind_trans_hot = false;

// One warning's on/off state. A warning comes on only after its trip condition
// has held for a delay, so a single bump in a reading can't raise it, and goes
// off only once the reading is back past a separate clear point, so a value
// sitting on the line can't make it flicker (which would also keep restarting
// the warning rotation). Missing data always clears it.
struct WarningLatch {
    bool     on = false;
    uint32_t trip_since_ms = 0;
    bool     tripping = false;

    bool update(bool trip, bool clear, uint32_t delay_ms, uint32_t now)
    {
        if (on)
        {
            if (clear) on = false;
        }
        else if (!trip)
        {
            tripping = false;
        }
        else if (!tripping)
        {
            tripping = true;
            trip_since_ms = now;
        }
        else if (now - trip_since_ms >= delay_ms)
        {
            on = true;
        }
        if (on) tripping = false;
        return on;
    }
};

/* Most warnings wait this long; low oil pressure reacts faster. */
static constexpr uint32_t WARN_DELAY_MS     = 2000;
static constexpr uint32_t WARN_OIL_DELAY_MS = 500;

static WarningLatch s_latch_wif, s_latch_washer, s_latch_low_fuel, s_latch_low_batt,
                    s_latch_eng_temp, s_latch_trans_hot, s_latch_low_oil;

static inline uint32_t now_ms(void) {
    return static_cast<uint32_t>(esp_timer_get_time() / 1000ULL);
}

/* A PGN older than this is treated as missing: its warnings are suppressed. */
static constexpr uint32_t PGN_FRESH_MS = 2000;

static inline bool is_fresh(uint32_t last_seen_ms, uint32_t now) {
    // Signed so a frame stamped just after 'now' was sampled still counts as fresh.
    return static_cast<int32_t>(now - last_seen_ms) <= static_cast<int32_t>(PGN_FRESH_MS);
}

// 8-point compass text for a heading in degrees; "--" without a heading.
static void heading_to_compass(float deg, char out[5])
{
    static const char *const DIRS[8] = {"N", "NE", "E", "SE", "S", "SW", "W", "NW"};
    if (std::isnan(deg))
    {
        strcpy(out, "--");
        return;
    }
    const int idx = static_cast<int>(lroundf(deg / 45.0f)) & 7;
    strcpy(out, DIRS[idx]);
}

extern "C" void small_gauge_init(void)
{
    s_ambient_f    = NAN;
    s_time_valid   = false;
    s_hour         = 0;
    s_minute       = 0;
    strcpy(s_compass_str, "--");

    s_ind_wif      = false;
    s_ind_washer   = false;
    s_ind_low_fuel = false;
    s_ind_low_batt = false;
    s_ind_eng_temp = false;
    s_ind_low_oil  = false;
    s_ind_trans_hot = false;
    s_latch_wif = s_latch_washer = s_latch_low_fuel = s_latch_low_batt = WarningLatch{};
    s_latch_eng_temp = s_latch_trans_hot = s_latch_low_oil = WarningLatch{};

    ESP_LOGI(TAG, "small gauge info screen initialized");
}

extern "C" void small_gauge_deinit(void)
{
    ESP_LOGI(TAG, "deinitialized");
}

/**
 * @brief Step 1: Poll VCAN receiver, parse PGNs & evaluate indicator thresholds.
 * @note Call this OUTSIDE of the lvgl_lock() window.
 */
extern "C" void small_gauge_update(void)
{
    auto& receiver = vcan::Receiver::instance();
    uint32_t last_seen_ms = 0;
    uint32_t latest_rx_ms = 0;
    const uint32_t now = now_ms();

    // Values feeding the warnings. Each stays NAN / false unless its message is
    // present, fresh and the value is available, so missing data never trips
    // a warning.
    float coolant_f = NAN;
    float trans_f   = NAN;
    float oil_psi   = NAN;
    float rpm       = NAN;
    float fuel_pct  = NAN;
    float battery_v = NAN;
    bool  wif = false, washer = false;

    auto note_rx = [&](uint32_t seen) { if (seen > latest_rx_ms) latest_rx_ms = seen; };

    // 1. Coolant and transmission temperatures (over-temp warnings)
    vcan_pt_temps_t temps;
    if (receiver.read(PGN_PT_TEMPS, temps, &last_seen_ms))
    {
        note_rx(last_seen_ms);
        if (is_fresh(last_seen_ms, now))
        {
            coolant_f = vcan_dec_temp_f(temps.coolant);
            trans_f   = vcan_dec_temp_f(temps.trans);
        }
    }

    // Oil pressure, and engine speed to tell "engine stopped" from "low oil"
    vcan_pt_pressures_t press;
    if (receiver.read(PGN_PT_PRESSURES, press, &last_seen_ms))
    {
        note_rx(last_seen_ms);
        if (is_fresh(last_seen_ms, now)) oil_psi = vcan_dec_psi(press.oil);
    }
    vcan_pt_drive_t drive;
    if (receiver.read(PGN_PT_DRIVE, drive, &last_seen_ms))
    {
        note_rx(last_seen_ms);
        if (is_fresh(last_seen_ms, now)) rpm = vcan_dec_rpm(drive.engine_rpm);
    }

    // 2. Fuel level and battery (low warnings)
    vcan_elec_levels_t levels;
    if (receiver.read(PGN_ELEC_LEVELS, levels, &last_seen_ms))
    {
        note_rx(last_seen_ms);
        if (is_fresh(last_seen_ms, now))
        {
            fuel_pct  = vcan_dec_pct(levels.fuel_level);
            battery_v = vcan_dec_volt(levels.battery);
        }
    }

    // 3. Warning inputs from the digital card
    vcan_body_signals_t sig;
    if (receiver.read(PGN_BODY_SIGNALS, sig, &last_seen_ms))
    {
        note_rx(last_seen_ms);
        if (is_fresh(last_seen_ms, now))
        {
            wif    = vcan_state_is_on(sig.states, VCAN_SIG_WATER_IN_FUEL);
            washer = vcan_state_is_on(sig.states, VCAN_SIG_LOW_WASHER);
        }
    }

    // 4. Ambient temperature
    vcan_env_air_t air;
    if (receiver.read(PGN_ENV_AIR, air, &last_seen_ms))
    {
        note_rx(last_seen_ms);
        s_ambient_f = vcan_dec_temp_f(air.ambient);
    }

    // 5. Compass text from the GPS heading
    vcan_nav_motion_t motion;
    if (receiver.read(PGN_NAV_MOTION, motion, &last_seen_ms))
    {
        note_rx(last_seen_ms);
        heading_to_compass(vcan_dec_heading(motion.heading), s_compass_str);
    }

    // 6. Clock (GPS UTC); held while the time is not valid
    vcan_nav_time_t t;
    if (receiver.read(PGN_NAV_TIME, t, &last_seen_ms))
    {
        note_rx(last_seen_ms);
        s_time_valid = vcan_state_is_on(&t.states, 0);
        if (s_time_valid)
        {
            s_hour   = t.hour;
            s_minute = t.minute;
        }
    }

    // --- Indicator evaluation. Each warning has a trip point and a clear point.
    // NAN (missing or stale data) never trips and always clears.
    using std::isnan;
    s_ind_wif = s_latch_wif.update(wif, !wif, WARN_DELAY_MS, now);
    s_ind_washer = s_latch_washer.update(washer, !washer, WARN_DELAY_MS, now);
    // Fuel: on below 10 %, off above 12 % (sloshing moves the reading).
    s_ind_low_fuel = s_latch_low_fuel.update(fuel_pct < 10.0f,
                                             isnan(fuel_pct) || fuel_pct > 12.0f, WARN_DELAY_MS, now);
    // Battery: on below 11.0 V, off above 11.5 V.
    s_ind_low_batt = s_latch_low_batt.update(battery_v < 11.0f,
                                             isnan(battery_v) || battery_v > 11.5f, WARN_DELAY_MS, now);
    // Engine over-temperature: on above 235 °F, off below 230 °F.
    s_ind_eng_temp = s_latch_eng_temp.update(coolant_f > 235.0f,
                                             isnan(coolant_f) || coolant_f < 230.0f, WARN_DELAY_MS, now);
    // Trans fluid starts to break down past 240 °F; off below 235 °F.
    s_ind_trans_hot = s_latch_trans_hot.update(trans_f > 240.0f,
                                               isnan(trans_f) || trans_f < 235.0f, WARN_DELAY_MS, now);
    // Low oil only counts with the engine running, so a stopped engine doesn't
    // warn. With no engine speed available (no tach source yet) it warns on
    // pressure alone, like a factory oil light at key-on. On below 7 psi, off
    // above 10 psi, with a short delay since this one can't wait.
    const bool engine_stopped = rpm < 400.0f;
    s_ind_low_oil = s_latch_low_oil.update(oil_psi < 7.0f && !engine_stopped,
                                           isnan(oil_psi) || oil_psi > 10.0f || engine_stopped,
                                           WARN_OIL_DELAY_MS, now);

    // Throttled logging (once per second)
    static uint32_t last_log_ms = 0;
    if (now - last_log_ms >= 1000) {
        ESP_LOGI(TAG, "UPDATE Flags | WIF:%d Washer:%d LowFuel:%d LowBatt:%d HighTemp:%d LowOil:%d TransHot:%d",
                 s_ind_wif, s_ind_washer, s_ind_low_fuel, s_ind_low_batt, s_ind_eng_temp,
                 s_ind_low_oil, s_ind_trans_hot);
        last_log_ms = now;
    }

    if (latest_rx_ms > 0 && (now - latest_rx_ms) > 2000) {
        ESP_LOGW(TAG, "CAN data stale! Last update %" PRIu32 " ms ago", (now - latest_rx_ms));
    }
}

/**
 * @brief Step 2: Apply updated cached values directly to LVGL widgets.
 * @note Call this INSIDE the lvgl_lock() window.
 */
extern "C" void small_gauge_draw(void)
{
    update_ambient_temp_display(s_ambient_f);
    update_heading_display(s_compass_str);
    if (s_time_valid) update_time_display(s_hour, s_minute);
    update_indicators_display(s_ind_wif, s_ind_washer, s_ind_low_fuel, s_ind_low_batt, s_ind_eng_temp,
                              s_ind_low_oil, s_ind_trans_hot);
}
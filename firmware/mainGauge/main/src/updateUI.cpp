#include "updateUI.h"
#include "vcan_protocol.h"
#include "vcan_codec.h"
#include "vcan_receiver.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "lvgl.h"
#include "ui.h"
#include "images.h"
#include <cstddef>
#include <cstring>
#include <cmath>

static const char *TAG = "updateUI";

// Cached latest speed for external getter
static float s_cached_speed_mph = 0.0f;

// Smoothing & cached state variables
static float current_smooth_speed  = 0.0f;
static float previous_smooth_speed = 0.0f;

static float current_smooth_rpm    = 0.0f;
static float previous_smooth_rpm   = 0.0f;

// Time-based exponential smoothing (frame-rate independent).
// Time constant = how long the needle takes to cover ~63% of a jump.
// The tach is kept tight on purpose: it should feel instant, the smoothing
// only hides the steps between ~15-20 Hz data updates. The speedo can be calmer.
static constexpr float TACH_TAU_S  = 0.05f;
static constexpr float SPEED_TAU_S = 0.15f;
static int64_t s_last_update_us = 0;

static inline float smooth_toward(float current, float target, float dt_s, float tau_s)
{
    const float alpha = 1.0f - expf(-dt_s / tau_s);
    return current + (target - current) * alpha;
}

// Latest values from vCAN, computed in the update step, drawn in the draw step.
// A signal that is "not available" keeps its last value, so needles hold
// rather than drop to zero when one message goes missing.
static float    s_target_speed_mph = 0.0f;
static float    s_target_rpm       = 0.0f;
static uint32_t s_odometer_tenths  = 0;

// Text-only readouts; an empty string hides the label.
static char s_gear_text[4]   = "";   // "R", "N", "1".. ; empty when gear is unknown
static char s_cruise_text[4] = "";   // set speed, only while cruise is holding
static bool s_od_off         = false;

// Indicator lamps currently lit (bit per lamp below).
enum : uint8_t {
    LAMP_LEFT = 1 << 0, LAMP_RIGHT = 1 << 1,
    LAMP_HIGH_BEAM = 1 << 2, LAMP_LOW_BEAM = 1 << 3, LAMP_RUNNING = 1 << 4,
    LAMP_CRUISE_ON = 1 << 5, LAMP_CRUISE_SET = 1 << 6,
    LAMP_PARK_BRAKE = 1 << 7,
};
constexpr uint8_t LAMP_HEADLAMPS = LAMP_HIGH_BEAM | LAMP_LOW_BEAM | LAMP_RUNNING;
constexpr uint8_t LAMP_CRUISE    = LAMP_CRUISE_ON | LAMP_CRUISE_SET;
static uint8_t s_lamps = 0;

// Track previous states locally to avoid redundant LVGL calls
static uint8_t  last_processed_lamps    = 0;
static uint32_t last_processed_odometer = 0xFFFFFFFF;

float get_current_speed_mph(void)
{
    return s_cached_speed_mph;
}

void main_cluster_init(void)
{
    ESP_LOGI(TAG, "Main cluster UI initialized");
}

void main_cluster_deinit(void)
{
    ESP_LOGI(TAG, "Main cluster UI deinitialized");
}

static void update_left_turn(bool state)
{
    if (objects.left != NULL)
    {
        lv_obj_set_style_img_opa(objects.left, state ? LV_OPA_COVER : 50, LV_PART_MAIN);
    }
}

static void update_right_turn(bool state)
{
    if (objects.right != NULL)
    {
        lv_obj_set_style_img_opa(objects.right, state ? LV_OPA_COVER : 50, LV_PART_MAIN);
    }
}

// The running, low and high beam lamps share one spot on the gauge face, so
// only the brightest lamp that is on is shown: high over low over running.
// With all three off it falls back to a faint high-beam icon, matching the
// turn arrows, so the spot looks the same as it always has.
static void update_headlamp(uint8_t lamps)
{
    if (objects.high_beam == NULL)
        return;

    const lv_img_dsc_t *icon = &img_high_beam;
    bool on = true;
    if (lamps & LAMP_HIGH_BEAM)     icon = &img_high_beam;
    else if (lamps & LAMP_LOW_BEAM) icon = &img_low_beam;
    else if (lamps & LAMP_RUNNING)  icon = &img_running_lights;
    else                            on = false;

    lv_img_set_src(objects.high_beam, icon);
    lv_obj_set_style_img_opa(objects.high_beam, on ? LV_OPA_COVER : 50, LV_PART_MAIN);
}

// Cruise uses one spot like the headlamps: amber when switched on, green once
// set and holding speed (the usual armed/engaged colours), faint when off.
static void update_cruise(uint8_t lamps)
{
    if (objects.cruise == NULL)
        return;

    const bool set = lamps & LAMP_CRUISE_SET;
    const bool on  = lamps & LAMP_CRUISE;
    lv_img_set_src(objects.cruise, set || !on ? &img_cruise_set : &img_cruise_on);
    lv_obj_set_style_img_opa(objects.cruise, on ? LV_OPA_COVER : 50, LV_PART_MAIN);
}

// Parking brake: a red warning, so it is hidden when off rather than shown
// faint. Steady when stopped; flashes at 2 Hz if the truck is moving with the
// brake set, the usual "driving with the parking brake on" warning. Until a
// road-speed source exists the speed stays at 0, so it simply shows steady.
static void update_park_brake(bool on, float speed_mph)
{
    constexpr float MOVING_MPH = 3.0f;
    static bool shown = false;   // matches the hidden flag set at screen creation

    if (objects.park_brake == NULL)
        return;

    bool show = on;
    if (on && speed_mph > MOVING_MPH)
        show = (esp_timer_get_time() / 250000) % 2 == 0;

    if (show == shown)
        return;
    shown = show;
    if (show) lv_obj_clear_flag(objects.park_brake, LV_OBJ_FLAG_HIDDEN);
    else      lv_obj_add_flag(objects.park_brake, LV_OBJ_FLAG_HIDDEN);
}

// Sets a label's text and shows it, or hides it for an empty string. Each label
// keeps its own cache so LVGL is only touched when something changes.
static void update_readout(lv_obj_t *label, const char *text, char *cache, size_t cache_len)
{
    if (label == NULL || strcmp(text, cache) == 0)
        return;
    strncpy(cache, text, cache_len - 1);
    cache[cache_len - 1] = '\0';

    if (text[0] == '\0')
    {
        lv_obj_add_flag(label, LV_OBJ_FLAG_HIDDEN);
        return;
    }
    lv_label_set_text(label, text);
    lv_obj_clear_flag(label, LV_OBJ_FLAG_HIDDEN);
}

// O/D OFF: amber, shown only while overdrive is locked out.
static void update_od_off(bool on)
{
    static char cache[8] = "";
    update_readout(objects.od_off, on ? "O/D OFF" : "", cache, sizeof(cache));
}

static void process_odometer(uint32_t mileage_tenths)
{
    if (mileage_tenths == last_processed_odometer)
        return;

    last_processed_odometer = mileage_tenths;

    int miles = mileage_tenths / 10;
    int tenth = mileage_tenths % 10;

    static char odoStr[16];
    snprintf(odoStr, sizeof(odoStr), "%06d.%d", miles, tenth);

    if (objects.odometer != NULL)
    {
        lv_label_set_text(objects.odometer, odoStr);
    }
}

static void process_indicators(uint8_t lamps)
{
    const uint8_t changed = lamps ^ last_processed_lamps;
    if (!changed)
        return;

    if (changed & LAMP_LEFT)      update_left_turn(lamps & LAMP_LEFT);
    if (changed & LAMP_RIGHT)     update_right_turn(lamps & LAMP_RIGHT);
    if (changed & LAMP_HEADLAMPS) update_headlamp(lamps);
    if (changed & LAMP_CRUISE)    update_cruise(lamps);

    last_processed_lamps = lamps;
}

static void update_speed_ui(int32_t display_val, int32_t prev_display_val)
{
    if (prev_display_val != display_val && screen_main_state.speed_indicator != NULL)
    {
        lv_meter_set_indicator_value(objects.speed,
                                     (lv_meter_indicator_t *)screen_main_state.speed_indicator,
                                     display_val);
    }
}

static void update_speed_digital_ui(float target_speed_mph)
{
    static char speed_str[8];
    snprintf(speed_str, sizeof(speed_str), "%ld", lrintf(target_speed_mph));

    static char last_speed_str[8] = "";
    if (strcmp(speed_str, last_speed_str) != 0)
    {
        if (objects.digital_speed != NULL)
        {
            lv_label_set_text(objects.digital_speed, speed_str);
            strncpy(last_speed_str, speed_str, sizeof(last_speed_str));
        }
    }
}

static void update_tach_ui(int32_t display_val, int32_t prev_display_val)
{
    if (prev_display_val != display_val && screen_main_state.tach_indicator != NULL)
    {
        lv_meter_set_indicator_value(objects.tach,
                                     (lv_meter_indicator_t *)screen_main_state.tach_indicator,
                                     display_val);
    }
}

// -----------------------------------------------------------------------------
// Step 1: Poll VCAN receiver & compute smoothed values (OUTSIDE lvgl_lock)
// -----------------------------------------------------------------------------
void main_cluster_update(void)
{
    auto& receiver = vcan::Receiver::instance();

    // 1. Needles: engine and road speed
    vcan_pt_drive_t drive;
    if (receiver.read(PGN_PT_DRIVE, drive))
    {
        const float rpm = vcan_dec_rpm(drive.engine_rpm);
        const float mph = vcan_dec_speed_mph(drive.road_speed);
        if (!std::isnan(rpm)) s_target_rpm = rpm;
        if (!std::isnan(mph)) s_target_speed_mph = s_cached_speed_mph = mph;

        int gear;
        if (!vcan_dec_gear(drive.gear, &gear))  s_gear_text[0] = '\0';
        else if (gear == VCAN_GEAR_REVERSE)     strcpy(s_gear_text, "R");
        else if (gear == VCAN_GEAR_NEUTRAL)     strcpy(s_gear_text, "N");
        else snprintf(s_gear_text, sizeof(s_gear_text), "%d", gear);

        // The DAQ's overdrive input is wired to the O/D OFF lamp feed, so "on"
        // means overdrive is locked out.
        s_od_off = vcan_state_is_on(&drive.trans_states, VCAN_TRANS_OVERDRIVE);
    }

    // 2. Indicator lamps. "Not available" (digital card missing) shows as off.
    vcan_body_signals_t sig;
    if (receiver.read(PGN_BODY_SIGNALS, sig))
    {
        uint8_t lamps = 0;
        if (vcan_state_is_on(sig.states, VCAN_SIG_LEFT_TURN))  lamps |= LAMP_LEFT;
        if (vcan_state_is_on(sig.states, VCAN_SIG_RIGHT_TURN)) lamps |= LAMP_RIGHT;
        if (vcan_state_is_on(sig.states, VCAN_SIG_HIGH_BEAM))  lamps |= LAMP_HIGH_BEAM;
        if (vcan_state_is_on(sig.states, VCAN_SIG_LOW_BEAM))   lamps |= LAMP_LOW_BEAM;
        if (vcan_state_is_on(sig.states, VCAN_SIG_RUNNING_LIGHTS)) lamps |= LAMP_RUNNING;
        if (vcan_state_is_on(sig.states, VCAN_SIG_PARKING_BRAKE))  lamps |= LAMP_PARK_BRAKE;
        s_lamps = (s_lamps & LAMP_CRUISE) | lamps;
    }

    // Cruise arrives in its own message; missing or "not available" shows as off.
    vcan_pt_cruise_t cruise;
    if (receiver.read(PGN_PT_CRUISE, cruise))
    {
        uint8_t lamps = 0;
        if (vcan_state_is_on(&cruise.states, VCAN_CRUISE_ENABLED)) lamps |= LAMP_CRUISE_ON;
        if (vcan_state_is_on(&cruise.states, VCAN_CRUISE_ACTIVE))  lamps |= LAMP_CRUISE_SET;
        s_lamps = (s_lamps & ~LAMP_CRUISE) | lamps;

        const float set_mph = vcan_dec_speed_mph(cruise.set_speed);
        if ((lamps & LAMP_CRUISE_SET) && !std::isnan(set_mph))
            snprintf(s_cruise_text, sizeof(s_cruise_text), "%ld", lrintf(set_mph));
        else
            s_cruise_text[0] = '\0';
    }

    // 3. Odometer, displayed in tenths of a mile
    vcan_body_distance_t dist;
    if (receiver.read(PGN_BODY_DISTANCE, dist))
    {
        const double miles = vcan_dec_dist_mi(dist.odometer);
        if (!std::isnan(miles)) s_odometer_tenths = static_cast<uint32_t>(llround(miles * 10.0));
    }

    // 4/5. Smooth speed and tach toward their targets based on real elapsed time
    const int64_t now_us = esp_timer_get_time();
    float dt_s = (s_last_update_us == 0) ? 0.0f : (now_us - s_last_update_us) / 1e6f;
    s_last_update_us = now_us;
    if (dt_s > 0.25f) dt_s = 0.25f; // after a stall, don't overshoot the math

    previous_smooth_speed = current_smooth_speed;
    current_smooth_speed = smooth_toward(current_smooth_speed, s_target_speed_mph * 10.0f, dt_s, SPEED_TAU_S);

    previous_smooth_rpm = current_smooth_rpm;
    current_smooth_rpm = smooth_toward(current_smooth_rpm, s_target_rpm / 20.0f, dt_s, TACH_TAU_S);
}

// -----------------------------------------------------------------------------
// Step 2: Apply updated values to LVGL widgets (INSIDE lvgl_lock)
// -----------------------------------------------------------------------------
void gauge_ui_update(bool is_stale)
{
    (void)is_stale;

    int32_t speed_display_val      = (int32_t)(current_smooth_speed + 0.5f);
    int32_t prev_speed_display_val = (int32_t)(previous_smooth_speed + 0.5f);

    int32_t tach_display_val       = (int32_t)(current_smooth_rpm + 0.5f);
    int32_t prev_tach_display_val  = (int32_t)(previous_smooth_rpm + 0.5f);

    process_indicators(s_lamps);
    update_park_brake(s_lamps & LAMP_PARK_BRAKE, s_cached_speed_mph);
    process_odometer(s_odometer_tenths);

    static char gear_cache[4] = "";
    static char cruise_cache[4] = "";
    update_readout(objects.gear, s_gear_text, gear_cache, sizeof(gear_cache));
    update_readout(objects.cruise_speed, s_cruise_text, cruise_cache, sizeof(cruise_cache));
    update_od_off(s_od_off);

    update_speed_ui(speed_display_val, prev_speed_display_val);
    update_speed_digital_ui(s_target_speed_mph);
    update_tach_ui(tach_display_val, prev_tach_display_val);
}
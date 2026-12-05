#include "updateUI.h"
#include "vcan_protocol.h"
#include "vcan_codec.h"
#include "vcan_receiver.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "lvgl.h"
#include "ui.h"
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

// Indicator lamps currently lit (bit per lamp below).
enum : uint8_t { LAMP_LEFT = 1 << 0, LAMP_RIGHT = 1 << 1, LAMP_HIGH_BEAM = 1 << 2 };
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

static void update_high_beam(bool state)
{
    if (objects.high_beam != NULL)
    {
        lv_obj_set_style_img_opa(objects.high_beam, state ? LV_OPA_COVER : 50, LV_PART_MAIN);
    }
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
    if (changed & LAMP_HIGH_BEAM) update_high_beam(lamps & LAMP_HIGH_BEAM);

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
    }

    // 2. Indicator lamps. "Not available" (digital card missing) shows as off.
    vcan_body_signals_t sig;
    if (receiver.read(PGN_BODY_SIGNALS, sig))
    {
        uint8_t lamps = 0;
        if (vcan_state_is_on(sig.states, VCAN_SIG_LEFT_TURN))  lamps |= LAMP_LEFT;
        if (vcan_state_is_on(sig.states, VCAN_SIG_RIGHT_TURN)) lamps |= LAMP_RIGHT;
        if (vcan_state_is_on(sig.states, VCAN_SIG_HIGH_BEAM))  lamps |= LAMP_HIGH_BEAM;
        s_lamps = lamps;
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
    process_odometer(s_odometer_tenths);

    update_speed_ui(speed_display_val, prev_speed_display_val);
    update_speed_digital_ui(s_target_speed_mph);
    update_tach_ui(tach_display_val, prev_tach_display_val);
}
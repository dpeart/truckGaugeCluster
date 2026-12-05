#include "Globals.h"
#include "daq_cache.h"
#include "vcan_protocol.h"
#include "vcan_codec.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

// Card Driver Headers
#include "SM_16UNIVIN.h"
#include "SM_RTD.h"
#include "SM_16DIGIN.h"
#include "mcp960x.h"
#include "DFRobot_GNSS.h"
#include "AuberinsSensors.h"

#include <stdint.h>
#include <string.h>
#include <cmath>
#include <algorithm>

static const char *TAG = "DAQ_CACHE";

// Core global storage and mutex
static daq_cache_t g_daq_cache = {};
static SemaphoreHandle_t g_cache_mutex = NULL;

// Device tracking states (Latched Circuit Breakers)
static dev_health_t g_univin_health = {};
static dev_health_t g_rtd_health = {};
static dev_health_t g_digin_health = {};
static dev_health_t g_mcp9601_health = {};
static dev_health_t g_gnss_health = {};

// Card Driver Instances
static SM_16_UNIVIN *g_univin_card = nullptr;
static SM_RTD *g_rtd_card = nullptr;
static SM_16DIGIN *g_digin_card = nullptr;
static DFRobot_GNSS_I2C *g_gnss_card = nullptr;
static mcp960x_t g_mcp9601_dev = {};
static bool g_mcp9601_ready = false;

// Helper: timestamp in milliseconds
static inline uint32_t get_now_ms(void)
{
    return (uint32_t)(esp_timer_get_time() / 1000ULL);
}

/**
 * Calculates current ambient atmospheric pressure in PSI based on altitude.
 * Used to turn the absolute pressure sensors into gauge pressure.
 *
 * @param altitudeMeters GPS altitude (NAN when unknown).
 * @param gpsFix Fix status (0 = no fix): without a fix the home altitude is used.
 * @return Local atmospheric pressure in PSIA.
 */
float getAmbientBaroPsi(float altitudeMeters, uint8_t gpsFix)
{
    float altitudeFt = GOSHEN_ALTITUDE_FT;

    // Use GPS altitude only with a fix and within sane atmospheric limits
    if (gpsFix > 0 && !std::isnan(altitudeMeters) && altitudeMeters > -500.0f && altitudeMeters < 9000.0f)
    {
        altitudeFt = altitudeMeters * 3.28084f;
    }

    // Standard International Barometric Formula
    float baroPsi = 14.69595f * std::pow(1.0f - (2.25577e-5f * altitudeFt), 5.25588f);
    return baroPsi;
}

// -----------------------------------------------------------------------------
// Health / Circuit Breaker Logic
// -----------------------------------------------------------------------------
static bool check_and_update_health(dev_health_t *health, esp_err_t status, const char *dev_name)
{
    if (health->circuit_breaker_tripped)
    {
        return false;
    }

    if (status == ESP_OK)
    {
        health->consecutive_errors = 0;
        return true;
    }

    health->total_errors++;
    health->consecutive_errors++;
    health->last_error_time_ms = get_now_ms();

    ESP_LOGW(TAG, "%s read failed (%s) [%d/%d]",
             dev_name, esp_err_to_name(status),
             health->consecutive_errors, MAX_CONSECUTIVE_ERRORS);

    if (health->consecutive_errors >= MAX_CONSECUTIVE_ERRORS)
    {
        health->circuit_breaker_tripped = true;
        ESP_LOGE(TAG, "Circuit breaker TRIPPED for %s. Disabling device.", dev_name);
        return false;
    }

    return true;
}

void daq_cache_reset_circuit_breakers(void)
{
    if (xSemaphoreTake(g_cache_mutex, portMAX_DELAY) == pdTRUE)
    {
        memset(&g_univin_health, 0, sizeof(dev_health_t));
        memset(&g_rtd_health, 0, sizeof(dev_health_t));
        memset(&g_digin_health, 0, sizeof(dev_health_t));
        memset(&g_mcp9601_health, 0, sizeof(dev_health_t));
        memset(&g_gnss_health, 0, sizeof(dev_health_t));
        xSemaphoreGive(g_cache_mutex);
        ESP_LOGI(TAG, "All circuit breakers reset.");
    }
}

// -----------------------------------------------------------------------------
// Hardware Driver Read Helpers
// -----------------------------------------------------------------------------
static esp_err_t read_univin_card(daq_cache_t *cache)
{
    if (!g_univin_card || !g_univin_card->isAlive())
    {
        return ESP_ERR_NOT_FOUND;
    }

    int batt_mv = g_univin_card->readAnalogMv(1);
    if (batt_mv < 0)
    {
        return ESP_ERR_INVALID_RESPONSE;
    }
    cache->battery_v = batt_mv / 1000.0f;

    int oil_mv = g_univin_card->readAnalogMv(ADC_OIL_PRESSURE);
    int fuel_mv = g_univin_card->readAnalogMv(ADC_FUEL_PRESSURE);
    int boost_mv = g_univin_card->readAnalogMv(ADC_BOOST_PRESSURE);

    if (oil_mv < 0 || fuel_mv < 0 || boost_mv < 0)
    {
        return ESP_ERR_INVALID_RESPONSE;
    }

    cache->oil_psi = calculatePressure5BAR(static_cast<float>(oil_mv), cache->baro_psia);
    cache->fuel_psi = calculatePressure5BAR(static_cast<float>(fuel_mv), cache->baro_psia);
    cache->boost_psi = calculatePressure5BAR(static_cast<float>(boost_mv), cache->baro_psia);
    return ESP_OK;
}

static inline float c_to_f(float c) { return c * 1.8f + 32.0f; }

static esp_err_t read_rtd_card(daq_cache_t *cache)
{
    if (!g_rtd_card || !g_rtd_card->isAlive())
    {
        return ESP_ERR_NOT_FOUND;
    }

    float c_coolant = g_rtd_card->readTemp(1);
    float c_oil = g_rtd_card->readTemp(2);
    float c_trans = g_rtd_card->readTemp(3);
    float c_ambient = g_rtd_card->readTemp(4);
    float c_ia = g_rtd_card->readTemp(5);

    if (c_coolant <= -900.0f || c_oil <= -900.0f || c_trans <= -900.0f ||
        c_ambient <= -900.0f || c_ia <= -900.0f)
    {
        return ESP_ERR_INVALID_RESPONSE;
    }

    cache->coolant_f = c_to_f(c_coolant);
    cache->oil_temp_f = c_to_f(c_oil);
    cache->trans_temp_f = c_to_f(c_trans);
    cache->ambient_f = c_to_f(c_ambient);
    cache->intake_f = c_to_f(c_ia);

    return ESP_OK;
}

static esp_err_t read_digin_card(daq_cache_t *cache)
{
    if (!g_digin_card || !g_digin_card->isAlive())
    {
        return ESP_ERR_NOT_FOUND;
    }

    int pins = g_digin_card->readInputs();
    if (pins < 0)
    {
        return ESP_ERR_INVALID_RESPONSE;
    }

    cache->digital_pins = static_cast<uint16_t>(pins);
    cache->digital_valid = true;
    return ESP_OK;
}

static esp_err_t read_mcp9601_card(daq_cache_t *cache)
{
    if (!g_mcp9601_ready)
    {
        return ESP_ERR_NOT_FOUND;
    }

    float c_egt = 0.0f;
    esp_err_t err = mcp960x_get_thermocouple_temp(&g_mcp9601_dev, &c_egt);
    if (err != ESP_OK || std::isnan(c_egt) || c_egt < -100.0f)
    {
        return (err != ESP_OK) ? err : ESP_ERR_INVALID_RESPONSE;
    }

    cache->egt_f = c_to_f(c_egt);

    return ESP_OK;
}

static esp_err_t read_gnss_card(daq_cache_t *cache)
{
    if (!g_gnss_card)
    {
        return ESP_ERR_NOT_FOUND;
    }

    // UTC date & time. The module reports a zero date until it has synced.
    sTim_t date = g_gnss_card->getDate();
    sTim_t utc = g_gnss_card->getUTC();

    cache->year = date.year;
    cache->month = date.month;
    cache->day = date.date;
    cache->hour = utc.hour;
    cache->minute = utc.minute;
    cache->second = utc.second;
    cache->time_valid = date.year >= 2020;

    // Fix quality. The module doesn't report fix type or HDOP, so a fix is
    // inferred from the satellite count (4+ = 3D).
    uint8_t sats = g_gnss_card->getNumSatUsed();
    cache->gps_sats = sats;
    cache->gps_fix = (sats >= 4) ? 2 : 0;
    cache->hdop = NAN;

    if (cache->gps_fix == 0)
    {
        // Without a fix the position and motion readings are meaningless.
        cache->lat_deg = cache->lon_deg = NAN;
        cache->gps_speed_mph = cache->heading_deg = cache->altitude_m = NAN;
        return ESP_OK;
    }

    // The module gives unsigned degrees plus a hemisphere letter.
    sLonLat_t lat = g_gnss_card->getLat();
    sLonLat_t lon = g_gnss_card->getLon();
    cache->lat_deg = (lat.latDirection == 'S') ? -lat.latitudeDegree : lat.latitudeDegree;
    cache->lon_deg = (lon.lonDirection == 'W') ? -lon.lonitudeDegree : lon.lonitudeDegree;

    cache->gps_speed_mph = static_cast<float>(g_gnss_card->getSog() * 1.15078); // knots -> mph
    cache->heading_deg = static_cast<float>(g_gnss_card->getCog());
    cache->altitude_m = static_cast<float>(g_gnss_card->getAlt());

    return ESP_OK;
}

// Maps a sine phase to a value sweeping between min and max.
static inline float sine_sweep(float rad, float min_val, float max_val)
{
    float norm = (std::sin(rad) + 1.0f) * 0.5f;
    return min_val + (norm * (max_val - min_val));
}

// ---------------------------------------------------------------------------
// Simulated drive cycle for RPM / speed / gear (time-based, so it does not
// depend on how fast the DAQ loop runs). Repeats every ~37 s:
//   0.0 - 0.7 s   rev blip in neutral: 700 (idle) -> 5000 rpm (tach fast-rise test)
//   0.7 - 1.7 s   blip falls back to idle
//   1.7 - 3.2 s   idle
//   3.2 - 23.7 s  launch + upshifts 1..4 (47RE: 3 gears + overdrive): rpm
//                 1000 -> 2600 per gear, dropping on each shift (tach fast-drop
//                 test); speed follows rpm through the truck's real gearing
//                 (70 mph at 1500 rpm in 4th), ~120 mph at the end of 4th
//   23.7 - 35.7 s coast down in 4th to a stop; rpm follows speed to idle
//   35.7 - 37.0 s idle
// ---------------------------------------------------------------------------
static void sim_drive_cycle(float t, float *rpm, float *mph, int *gear)
{
    // 47RE ratios 2.45 / 1.45 / 1.00 / 0.69, relative to first gear.
    constexpr int GEARS = 4;
    static const float RATIO[GEARS]    = {1.0f, 1.45f / 2.45f, 1.00f / 2.45f, 0.69f / 2.45f};
    static const float GEAR_DUR[GEARS] = {3.5f, 4.5f, 5.5f, 7.0f};        // s per gear
    // mph per (rpm / ratio), from the truck: 70 mph at 1500 rpm in 4th.
    const float K = 70.0f / 1500.0f * RATIO[GEARS - 1];
    // Diesel shift point; engine always running, so the tach never drops below idle.
    const float IDLE = 700.0f, SHIFT_RPM = 2600.0f, LAUNCH_RPM = 1000.0f;

    *gear = 0;
    *mph = 0.0f;

    if (t < 0.7f) { *rpm = IDLE + (5000.0f - IDLE) * (t / 0.7f); return; }
    if (t < 1.7f) { *rpm = 5000.0f - (5000.0f - IDLE) * ((t - 0.7f) / 1.0f); return; }
    if (t < 3.2f) { *rpm = IDLE; return; }

    float tg = t - 3.2f;
    for (int g = 0; g < GEARS; ++g)
    {
        if (tg < GEAR_DUR[g])
        {
            float start = (g == 0) ? LAUNCH_RPM : SHIFT_RPM * RATIO[g] / RATIO[g - 1];
            *rpm = start + (SHIFT_RPM - start) * (tg / GEAR_DUR[g]);
            *mph = *rpm * K / RATIO[g];
            *gear = g + 1;
            return;
        }
        tg -= GEAR_DUR[g];
    }

    const float COAST_DUR = 12.0f;
    if (tg < COAST_DUR)
    {
        float top = SHIFT_RPM * K / RATIO[GEARS - 1];
        *mph = top * (1.0f - tg / COAST_DUR);
        float r = *mph / K * RATIO[GEARS - 1];
        *rpm = (r > IDLE) ? r : IDLE;   // converter slips below idle speed
        *gear = (r > IDLE) ? GEARS : 0;
        return;
    }
    *rpm = IDLE;
}

// Replaces every signal with moving test values, so all gauges can be
// exercised on the bench without sensors. Health reports every source as OK.
static void inject_debug_simulation(daq_cache_t *cache)
{
    if (!DEBUG_SIMULATION_MODE || !cache)
    {
        ESP_LOGW(TAG, "Simulation skipped: mode disabled or null cache pointer");
        return;
    }

    static uint8_t step = 0;
    step++;

    float rad_main = (static_cast<float>(step) / 255.0f) * 2.0f * 3.14159265f;
    float rad_off1 = std::fmod(rad_main + 1.57079632f, 2.0f * 3.14159265f);
    float rad_off2 = std::fmod(rad_main + 3.14159265f, 2.0f * 3.14159265f);

    // Drive cycle for the needles, plus distance integrated from speed.
    static int64_t last_us = 0;
    const int64_t now_us = esp_timer_get_time();
    {
        const float t = std::fmod(static_cast<float>(now_us) / 1e6f, 37.0f);
        float sim_rpm, sim_mph;
        int sim_gear;
        sim_drive_cycle(t, &sim_rpm, &sim_mph, &sim_gear);
        cache->rpm = sim_rpm;
        cache->speed_mph = sim_mph;
        cache->gear = sim_gear;
        cache->gear_valid = true;
    }
    if (std::isnan(cache->odometer_mi)) cache->odometer_mi = 123456.0;
    if (last_us != 0) cache->odometer_mi += cache->speed_mph * ((now_us - last_us) / 3.6e9);
    last_us = now_us;

    cache->oil_psi = sine_sweep(rad_main, 3.0f, 90.0f);    // dips under 7 psi so the low-oil warning shows
    cache->fuel_psi = sine_sweep(rad_off1, 20.0f, 70.0f);
    cache->boost_psi = sine_sweep(rad_main, 0.0f, 60.0f);
    cache->battery_v = sine_sweep(rad_main, 10.0f, 14.7f);
    cache->baro_psia = 14.4f;

    cache->coolant_f = sine_sweep(rad_main, 150.0f, 250.0f);
    cache->oil_temp_f = sine_sweep(rad_off1, 150.0f, 300.0f);
    cache->trans_temp_f = sine_sweep(rad_off2, 80.0f, 250.0f);
    cache->intake_f = sine_sweep(rad_main, 50.0f, 200.0f);
    cache->ambient_f = sine_sweep(rad_off1, 5.0f, 105.0f);
    cache->egt_f = sine_sweep(rad_main, 200.0f, 1400.0f);

    cache->fuel_pct = sine_sweep(rad_off2, 0.0f, 100.0f);
    // One input channel at a time, so every lamp/warning lights in turn. 4 s
    // each, longer than the info gauge's 2 s warning delay, so the switch
    // warnings still get shown.
    uint8_t active_pin = (get_now_ms() / 4000) % 15;
    uint16_t pins = (1U << active_pin);

    // Cruise is worked through its switches, as a driver would, so update_cruise()
    // latches the set speed exactly as it does on the truck. 12 s cycle: 4 s off,
    // then the master switch on, and 4 s later Set is pressed once at the
    // current speed (waiting until above 40 mph, as nobody sets cruise at idle).
    const uint32_t cruise_phase = (get_now_ms() / 4000) % 3;
    static bool set_pressed = false;
    if (cruise_phase >= 1) pins |= 1U << (DIG_CRUISE_ON - 1);
    if (cruise_phase != 2) set_pressed = false;
    else if (!set_pressed && cache->speed_mph > 40.0f)
    {
        pins |= 1U << (DIG_CRUISE_SET - 1);   // held for one pass: a single press
        set_pressed = true;
    }
    cache->digital_pins = pins;
    cache->digital_valid = true;

    cache->lat_deg = 37.774929 + sine_sweep(rad_main, 0.0f, 0.0005f);
    cache->lon_deg = -122.419416 + sine_sweep(rad_main, 0.0f, 0.0005f);
    cache->gps_speed_mph = cache->speed_mph;
    cache->altitude_m = sine_sweep(rad_off1, 100.0f, 250.0f);
    cache->heading_deg = sine_sweep(rad_main, 0.0f, 359.9f);
    cache->hdop = 0.9f;
    cache->gps_fix = 2;
    cache->gps_sats = static_cast<uint8_t>(sine_sweep(rad_off2, 8.0f, 12.0f));

    cache->year = 2026;
    cache->month = 10;
    cache->day = 4;
    cache->hour = (step / 10) % 24;
    cache->minute = (step * 2) % 60;
    cache->second = (step * 5) % 60;
    cache->time_valid = true;

    for (int i = 0; i < VCAN_HEALTH_SIMULATION; ++i)
    {
        if (i != VCAN_HEALTH_IMU && i != VCAN_HEALTH_TCM) cache->health[i] = VCAN_STATE_ON;
    }
}

// Cruise indicator state. Follows the usual cruise behaviour: Set engages at
// the current speed, Resume re-engages once a speed has been set, the brake
// lights disengage, and turning the master switch off forgets the set speed.
// Only button presses count (not holding them), so Set held through a brake
// application doesn't re-engage.
static void update_cruise(daq_cache_t *c)
{
    static bool engaged = false;
    static bool has_set = false;
    static float set_mph = NAN;
    static uint16_t prev_pins = 0;

    if (!c->digital_valid)
    {
        c->cruise_enabled = c->cruise_active = VCAN_STATE_NA;
        c->cruise_set_mph = NAN;
        return;
    }

    const uint16_t pins = c->digital_pins;
    const uint16_t pressed = pins & ~prev_pins;
    prev_pins = pins;
    auto bit = [](uint16_t v, int ch) { return ((v >> (ch - 1)) & 1U) != 0; };

    const bool on = bit(pins, DIG_CRUISE_ON);
    if (!on)
    {
        engaged = has_set = false;
        set_mph = NAN;
    }
    else if (bit(pins, DIG_BRAKE_LIGHT))
    {
        engaged = false;
    }
    else if (bit(pressed, DIG_CRUISE_SET))
    {
        engaged = has_set = true;
        set_mph = c->speed_mph;
    }
    else if (bit(pressed, DIG_CRUISE_RESUME) && has_set)
    {
        engaged = true;
    }

    c->cruise_enabled = vcan_state_from_bool(on);
    c->cruise_active = vcan_state_from_bool(engaged);
    c->cruise_set_mph = engaged ? set_mph : NAN;
}

// -----------------------------------------------------------------------------
// Missing-data handling
// When a card is missing or its read fails, its signals become NAN (sent as
// "not available") instead of repeating the last good value forever.
// -----------------------------------------------------------------------------
static void invalidate_univin(daq_cache_t *c) { c->battery_v = c->oil_psi = c->fuel_psi = c->boost_psi = NAN; }
static void invalidate_rtd(daq_cache_t *c)
{
    c->coolant_f = c->oil_temp_f = c->trans_temp_f = c->ambient_f = c->intake_f = NAN;
}
static void invalidate_digin(daq_cache_t *c) { c->digital_valid = false; }
static void invalidate_egt(daq_cache_t *c) { c->egt_f = NAN; }
static void invalidate_gnss(daq_cache_t *c)
{
    c->lat_deg = c->lon_deg = NAN;
    c->gps_speed_mph = c->heading_deg = c->altitude_m = c->hdop = NAN;
    c->gps_fix = 0;
    c->gps_sats = 0xFF;
    c->time_valid = false;
}

// Heartbeat health for one source: not fitted, cut out by its circuit
// breaker, or working (a few transient read errors still count as working).
static uint8_t health_state(esp_err_t last_err, const dev_health_t &h)
{
    if (last_err == ESP_ERR_NOT_FOUND) return VCAN_STATE_NA;
    if (h.circuit_breaker_tripped) return VCAN_STATE_ERROR;
    return VCAN_STATE_ON;
}

// Everything starts as "no value"; nothing reads gear, fuel level, rpm,
// road speed or cruise yet, so those stay NAN until a source exists.
static void cache_set_unknown(daq_cache_t *c)
{
    memset(c, 0, sizeof(*c));
    invalidate_univin(c);
    invalidate_rtd(c);
    invalidate_digin(c);
    invalidate_egt(c);
    invalidate_gnss(c);
    c->rpm = c->speed_mph = NAN;
    c->gear_valid = false;
    c->fuel_pct = NAN;
    c->baro_psia = NAN;
    c->cruise_enabled = c->cruise_active = VCAN_STATE_NA;
    c->cruise_set_mph = NAN;
    c->odometer_mi = NAN;
    memset(c->health, VCAN_STATE_NA, sizeof(c->health));
}

// -----------------------------------------------------------------------------
// Core DAQ Operations
// -----------------------------------------------------------------------------
esp_err_t daq_cache_init(void)
{
    if (!g_cache_mutex)
    {
        g_cache_mutex = xSemaphoreCreateMutex();
        if (!g_cache_mutex)
        {
            ESP_LOGE(TAG, "Failed to create DAQ mutex");
            return ESP_ERR_NO_MEM;
        }
    }

    if (!g_univin_card)
        g_univin_card = new SM_16_UNIVIN(I2C_MASTER_NUM, 0);
    if (!g_rtd_card)
        g_rtd_card = new SM_RTD(I2C_MASTER_NUM, 0);
    if (!g_digin_card)
        g_digin_card = new SM_16DIGIN(I2C_MASTER_NUM, 0);
    if (!g_gnss_card)
        g_gnss_card = new DFRobot_GNSS_I2C(I2C_MASTER_NUM, I2C_GNSS_ADR);

    if (g_univin_card->begin())
    {
        ESP_LOGI(TAG, "16UNIVIN card connected.");
    }
    else
    {
        ESP_LOGW(TAG, "16UNIVIN card failed to begin.");
    }

    if (g_rtd_card->begin())
    {
        ESP_LOGI(TAG, "SM_RTD card connected.");
    }
    else
    {
        ESP_LOGW(TAG, "SM_RTD card failed to begin.");
    }

    if (g_digin_card->begin())
    {
        ESP_LOGI(TAG, "16DIGIN card connected.");
    }
    else
    {
        ESP_LOGW(TAG, "16DIGIN card failed to begin.");
    }

    if (g_gnss_card->begin())
    {
        g_gnss_card->enablePower();
        g_gnss_card->setGnss(eGPS_BeiDou);
        g_gnss_card->setRgbOn();
        ESP_LOGI(TAG, "DFRobot GNSS module connected.");
    }
    else
    {
        ESP_LOGW(TAG, "DFRobot GNSS module failed to begin.");
    }

    esp_err_t mcp_err = mcp960x_init_desc(&g_mcp9601_dev, MCP960X_ADDR_DEFAULT, I2C_MASTER_NUM);
    if (mcp_err == ESP_OK)
    {
        mcp_err = mcp960x_init(&g_mcp9601_dev);
    }

    if (mcp_err == ESP_OK)
    {
        mcp960x_set_sensor_config(&g_mcp9601_dev, MCP960X_TYPE_K, 0);
        g_mcp9601_ready = true;
        ESP_LOGI(TAG, "MCP9601 EGT sensor connected.");
    }
    else
    {
        g_mcp9601_ready = false;
        ESP_LOGW(TAG, "MCP9601 EGT sensor failed to begin (%s).", esp_err_to_name(mcp_err));
    }

    cache_set_unknown(&g_daq_cache);
    daq_cache_reset_circuit_breakers();

    ESP_LOGI(TAG, "DAQ Cache initialized (Debug Sim: %s)",
             DEBUG_SIMULATION_MODE ? "ENABLED" : "DISABLED");
    return ESP_OK;
}

esp_err_t daq_cache_update(void)
{
    daq_cache_t working_cache;

    if (xSemaphoreTake(g_cache_mutex, pdMS_TO_TICKS(10)) == pdTRUE)
    {
        working_cache = g_daq_cache;
        xSemaphoreGive(g_cache_mutex);
    }
    else
    {
        cache_set_unknown(&working_cache);
    }

    // Each card: read it unless its circuit breaker has tripped. A transient
    // read error keeps the last good values (no flicker on the gauges); once the
    // card is missing or cut out, its signals become "not available".
    struct CardStep {
        dev_health_t *health;
        esp_err_t (*read)(daq_cache_t *);
        void (*invalidate)(daq_cache_t *);
        const char *name;
        int slot;
    };
    static esp_err_t last_err[5] = {ESP_OK, ESP_OK, ESP_OK, ESP_OK, ESP_OK};
    static const CardStep steps[] = {
        {&g_gnss_health,    read_gnss_card,    invalidate_gnss,   "GNSS_CARD",    VCAN_HEALTH_GNSS},
        {&g_univin_health,  read_univin_card,  invalidate_univin, "UNIVIN_CARD",  VCAN_HEALTH_ANALOG},
        {&g_rtd_health,     read_rtd_card,     invalidate_rtd,    "RTD_CARD",     VCAN_HEALTH_RTD},
        {&g_digin_health,   read_digin_card,   invalidate_digin,  "DIGIN_CARD",   VCAN_HEALTH_DIGITAL},
        {&g_mcp9601_health, read_mcp9601_card, invalidate_egt,    "MCP9601_CARD", VCAN_HEALTH_EGT},
    };

    for (size_t i = 0; i < sizeof(steps) / sizeof(steps[0]); ++i)
    {
        const CardStep &st = steps[i];
        // GNSS goes first: the pressure cards need this pass's barometric pressure.
        if (st.read == read_univin_card)
        {
            working_cache.baro_psia = getAmbientBaroPsi(working_cache.altitude_m, working_cache.gps_fix);
        }

        if (!st.health->circuit_breaker_tripped)
        {
            last_err[i] = st.read(&working_cache);
            check_and_update_health(st.health, last_err[i], st.name);
        }
        if (last_err[i] == ESP_ERR_NOT_FOUND || st.health->circuit_breaker_tripped)
        {
            st.invalidate(&working_cache);
        }
        working_cache.health[st.slot] = health_state(last_err[i], *st.health);
    }
    working_cache.health[VCAN_HEALTH_IMU] = VCAN_STATE_NA;
    working_cache.health[VCAN_HEALTH_TCM] = VCAN_STATE_NA;
    working_cache.health[VCAN_HEALTH_SIMULATION] = vcan_state_from_bool(DEBUG_SIMULATION_MODE);

    if (DEBUG_SIMULATION_MODE)
    {
        inject_debug_simulation(&working_cache);
    }
    // After the simulation, so simulated switches go through the same logic.
    update_cruise(&working_cache);

    static uint32_t last_log_ms = 0;
    uint32_t now = get_now_ms();

    if (now - last_log_ms >= 1000)
    {
        const daq_cache_t &c = working_cache;
        ESP_LOGI(TAG, "=== DAQ FRAME ===");
        ESP_LOGI(TAG, "  RPM: %.0f | Speed: %.1f mph | Gear: %d%s",
                 c.rpm, c.speed_mph, c.gear, c.gear_valid ? "" : " (n/a)");
        ESP_LOGI(TAG, "  Batt: %.2f V | Fuel: %.1f %% | DigPins: 0x%04X%s",
                 c.battery_v, c.fuel_pct, c.digital_pins, c.digital_valid ? "" : " (n/a)");
        ESP_LOGI(TAG, "  Temps (F): Coolant=%.1f Oil=%.1f Trans=%.1f IAT=%.1f Amb=%.1f EGT=%.1f",
                 c.coolant_f, c.oil_temp_f, c.trans_temp_f, c.intake_f, c.ambient_f, c.egt_f);
        ESP_LOGI(TAG, "  Pressures (psi): Oil=%.1f Fuel=%.1f Boost=%.1f Baro=%.2f",
                 c.oil_psi, c.fuel_psi, c.boost_psi, c.baro_psia);
        ESP_LOGI(TAG, "  GNSS UTC: %04u-%02u-%02u %02u:%02u:%02u%s | Sats: %u | Fix: %u",
                 c.year, c.month, c.day, c.hour, c.minute, c.second,
                 c.time_valid ? "" : " (n/a)", c.gps_sats, c.gps_fix);
        ESP_LOGI(TAG, "  GNSS Pos: %.6f, %.6f | Alt: %.0f m | Speed: %.1f mph | Hdg: %.1f",
                 c.lat_deg, c.lon_deg, c.altitude_m, c.gps_speed_mph, c.heading_deg);
        ESP_LOGI(TAG, "  Health: %u %u %u %u %u %u %u %u | Odo: %.1f mi",
                 c.health[0], c.health[1], c.health[2], c.health[3],
                 c.health[4], c.health[5], c.health[6], c.health[7], c.odometer_mi);
        last_log_ms = now;
    }

    if (xSemaphoreTake(g_cache_mutex, portMAX_DELAY) == pdTRUE)
    {
        memcpy(&g_daq_cache, &working_cache, sizeof(daq_cache_t));
        xSemaphoreGive(g_cache_mutex);
    }

    return ESP_OK;
}

esp_err_t daq_cache_get(daq_cache_t *out_cache)
{
    if (!out_cache)
        return ESP_ERR_INVALID_ARG;
    if (!g_cache_mutex)
        return ESP_ERR_INVALID_STATE;

    if (xSemaphoreTake(g_cache_mutex, pdMS_TO_TICKS(10)) == pdTRUE)
    {
        memcpy(out_cache, &g_daq_cache, sizeof(daq_cache_t));
        xSemaphoreGive(g_cache_mutex);
        return ESP_OK;
    }

    return ESP_ERR_TIMEOUT;
}
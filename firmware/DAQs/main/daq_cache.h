#pragma once

#include <stdint.h>
#include <stdbool.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

// -----------------------------------------------------------------------------
// Build Configuration Flags
// -----------------------------------------------------------------------------
// Set to 1 during development to enable synthetic debug data.
// Set to 0 for production to completely exclude debug code & static footprint.
#ifndef CONFIG_DAQ_ENABLE_DEBUG_SIM
#define CONFIG_DAQ_ENABLE_DEBUG_SIM 0
#endif

// -----------------------------------------------------------------------------
// Circuit Breaker / Health Configuration
// -----------------------------------------------------------------------------
#define MAX_CONSECUTIVE_ERRORS 5

typedef struct {
    uint32_t total_errors;
    uint8_t consecutive_errors;
    bool circuit_breaker_tripped;
    uint32_t last_error_time_ms;
} dev_health_t;

// -----------------------------------------------------------------------------
// DAQ Structures
// -----------------------------------------------------------------------------
// Latest value of every signal, in real units. NAN means "no value": the
// source isn't fitted, has failed, or nothing produces that signal yet. The
// sender turns NAN into J1939 "not available", so gauges can tell missing
// data from a real reading.
//
// This is also where a future TCM's CAN data gets merged in: whichever source
// is fresher/better writes the field, and the sender doesn't care which.
typedef struct {
    // Powertrain
    float rpm;
    float speed_mph;
    int   gear;               // VCAN_GEAR_* convention: -1 R, 0 N, 1.. forward
    bool  gear_valid;
    float coolant_f;
    float oil_temp_f;
    float trans_temp_f;
    float egt_f;
    float oil_psi;            // gauge pressure
    float fuel_psi;
    float boost_psi;

    // Electrical and levels
    float battery_v;
    float fuel_pct;

    // Environment
    float ambient_f;
    float intake_f;
    float baro_psia;

    // Digital input card, raw: bit n = channel n+1 (DIG_* in Globals.h).
    // The sender maps channels to protocol signals.
    uint16_t digital_pins;
    bool     digital_valid;

    // Cruise, as 2-bit states (VCAN_STATE_*). Tracked from the switches by
    // the DAQ, because Set and Resume are momentary buttons and the gauges
    // need to know whether cruise is holding speed.
    uint8_t cruise_enabled;   // master switch on
    uint8_t cruise_active;    // set and holding speed
    float   cruise_set_mph;   // speed when Set was pressed; NAN if unknown

    // Distance
    double odometer_mi;

    // GPS
    double  lat_deg;          // signed: south and west are negative
    double  lon_deg;
    float   gps_speed_mph;
    float   heading_deg;
    float   altitude_m;
    float   hdop;
    uint8_t gps_fix;          // 0 none, 1 2D, 2 3D
    uint8_t gps_sats;

    // GPS UTC time
    uint16_t year;
    uint8_t  month;
    uint8_t  day;
    uint8_t  hour;
    uint8_t  minute;
    uint8_t  second;
    bool     time_valid;

    // Per-source health for the heartbeat: VCAN_STATE_* indexed by VCAN_HEALTH_*.
    uint8_t health[8];
} daq_cache_t;

// -----------------------------------------------------------------------------
// API Declarations
// -----------------------------------------------------------------------------

/**
 * @brief Initialize DAQ cache resources and mutexes.
 */
esp_err_t daq_cache_init(void);

/**
 * @brief Poll hardware off-mutex, perform health checks, and commit snapshot.
 */
esp_err_t daq_cache_update(void);

/**
 * @brief Thread-safe retrieval of current DAQ cache snapshot.
 */
esp_err_t daq_cache_get(daq_cache_t *out_cache);

/**
 * @brief Reset latched circuit breaker state for hardware recovery.
 */
void daq_cache_reset_circuit_breakers(void);

float getAmbientBaroPsi(float altitudeMeters, uint8_t gpsFix);

#ifdef __cplusplus
}
#endif
#ifndef VCAN_PROTOCOL_H
#define VCAN_PROTOCOL_H

// vCAN: the cluster's telemetry protocol, carried over ESP-NOW.
//
// Follows J1939 conventions so the same messages could go onto a real CAN bus:
// every payload is exactly 8 bytes, little-endian, values are unsigned integers
// with a fixed resolution and offset, the top of each range is reserved for
// "error" / "not available", on/off signals are 2-bit states, unused bytes are 0xFF.
//
// The DAQ is the only sender. It merges its own sensors (and later the TCM's CAN
// data) into these messages, so gauges never care where a value came from.
//
// Read and write values only through vcan_codec.h: it owns every resolution and
// offset, so scaling is defined in exactly one place.
//
// Full design and rationale: firmware/VCAN_PGN_PROPOSAL.md

#include <stdint.h>

#ifdef __cplusplus
#define VCAN_STATIC_ASSERT static_assert
#else
#define VCAN_STATIC_ASSERT _Static_assert
#endif

// Bump when any message layout or meaning changes; receivers refuse to decode
// data from a sender with a different version instead of showing wrong values.
#define VCAN_PROTOCOL_VERSION 2

#define VCAN_PAYLOAD_LEN 8

// Source addresses (header byte 2). Only the DAQ sends today.
#define VCAN_SA_DAQ 0x10

// Priorities (header byte 3), J1939 style: lower is more urgent.
// Fast = needle and lamp data, Normal = everything else.
#define VCAN_PRIO_FAST   3
#define VCAN_PRIO_NORMAL 6

// ---------------------------------------------------------------------------
// PGNs: J1939 Proprietary-B range, one block of 16 per domain
// ---------------------------------------------------------------------------
// 0xFF0x System
#define PGN_SYS_HEARTBEAT  0xFF00
// 0xFF1x Powertrain
#define PGN_PT_DRIVE       0xFF10
#define PGN_PT_TEMPS       0xFF11
#define PGN_PT_PRESSURES   0xFF12
#define PGN_PT_CRUISE      0xFF13
#define PGN_PT_TRANS       0xFF14   // reserved for TCM-only data; layout not defined yet
// 0xFF2x Body
#define PGN_BODY_SIGNALS   0xFF20
#define PGN_BODY_DISTANCE  0xFF21
// 0xFF3x Electrical and levels
#define PGN_ELEC_LEVELS    0xFF30
// 0xFF4x Environment
#define PGN_ENV_AIR        0xFF40
// 0xFF5x Navigation
#define PGN_NAV_POSITION   0xFF50
#define PGN_NAV_MOTION     0xFF51
#define PGN_NAV_STATUS     0xFF52
#define PGN_NAV_TIME       0xFF53
// 0xFF6x Dynamics
#define PGN_DYN_ACCEL      0xFF60   // reserved; no sender yet
// 0xFFEx-0xFFFx Diagnostics: reserved

// ---------------------------------------------------------------------------
// 2-bit states. Several messages carry groups of on/off signals as 2-bit
// fields, four per byte, so "off" can be told apart from "unknown".
// Use vcan_state_get/set in vcan_codec.h with the indexes below.
// ---------------------------------------------------------------------------
#define VCAN_STATE_OFF   0
#define VCAN_STATE_ON    1
#define VCAN_STATE_ERROR 2
#define VCAN_STATE_NA    3

// Heartbeat health slots: one per DAQ data source.
// ON = working, ERROR = failing or cut out, NA = not fitted. SIMULATION is ON
// while the DAQ is sending simulated data.
enum {
    VCAN_HEALTH_ANALOG = 0,
    VCAN_HEALTH_RTD,
    VCAN_HEALTH_DIGITAL,
    VCAN_HEALTH_GNSS,
    VCAN_HEALTH_EGT,
    VCAN_HEALTH_IMU,
    VCAN_HEALTH_TCM,
    VCAN_HEALTH_SIMULATION,
};

// PT_DRIVE transmission states.
enum {
    VCAN_TRANS_OVERDRIVE = 0,
    VCAN_TRANS_TCC_LOCK,
};

// PT_CRUISE states.
enum {
    VCAN_CRUISE_ENABLED = 0,   // master switch on
    VCAN_CRUISE_ACTIVE,        // holding speed
    VCAN_CRUISE_SET_SW,
    VCAN_CRUISE_RESUME_SW,
};

// BODY_SIGNALS: logical signals, independent of how the DAQ is wired.
// Bytes 0-1 lamps, byte 2 warnings, byte 3 switches.
enum {
    VCAN_SIG_LEFT_TURN = 0,
    VCAN_SIG_RIGHT_TURN,
    VCAN_SIG_HIGH_BEAM,
    VCAN_SIG_LOW_BEAM,
    VCAN_SIG_PARKING_BRAKE,    // byte 1
    VCAN_SIG_BRAKE_LIGHT,
    VCAN_SIG_RUNNING_LIGHTS,
    VCAN_SIG_WATER_IN_FUEL = 8, // byte 2
    VCAN_SIG_LOW_WASHER,
    VCAN_SIG_IGNITION = 12,    // byte 3
};

// ---------------------------------------------------------------------------
// Messages. Field comments give the codec type (see vcan_codec.h) and rate.
// ---------------------------------------------------------------------------

// Liveness, protocol version and per-source health. 1 Hz.
typedef struct __attribute__((packed)) {
    uint8_t  seq;
    uint8_t  protocol_version;   // VCAN_PROTOCOL_VERSION of the sender
    uint32_t uptime_s;
    uint8_t  health[2];          // 2-bit states, VCAN_HEALTH_*
} vcan_sys_heartbeat_t;

// Needle data for the main gauge. 20 Hz.
typedef struct __attribute__((packed)) {
    uint16_t engine_rpm;         // rpm
    uint16_t road_speed;         // speed_mph
    uint8_t  gear;               // gear
    uint8_t  trans_states;       // 2-bit states, VCAN_TRANS_*
    uint8_t  reserved[2];
} vcan_pt_drive_t;

// Fluid and exhaust temperatures. 2 Hz.
typedef struct __attribute__((packed)) {
    uint16_t coolant;            // temp_f
    uint16_t oil;                // temp_f
    uint16_t trans;              // temp_f
    uint16_t egt;                // temp_f
} vcan_pt_temps_t;

// Engine pressures, gauge (relative to ambient). 4 Hz.
typedef struct __attribute__((packed)) {
    uint16_t oil;                // psi
    uint16_t fuel;               // psi
    uint16_t boost;              // psi (vacuum is negative)
    uint16_t reserved;
} vcan_pt_pressures_t;

// Cruise control. 1 Hz.
typedef struct __attribute__((packed)) {
    uint8_t  states;             // 2-bit states, VCAN_CRUISE_*
    uint16_t set_speed;          // speed_mph
    uint8_t  reserved[5];
} vcan_pt_cruise_t;

// Lamps, warnings and switches. 10 Hz, so turn signals respond quickly.
typedef struct __attribute__((packed)) {
    uint8_t  states[4];          // 2-bit states, VCAN_SIG_*
    uint8_t  reserved[4];
} vcan_body_signals_t;

// Distance travelled. 1 Hz.
typedef struct __attribute__((packed)) {
    uint32_t odometer;           // dist_mi
    uint32_t trip;               // dist_mi (not available until trip is added)
} vcan_body_distance_t;

// Battery and fuel level. 2 Hz.
typedef struct __attribute__((packed)) {
    uint16_t battery;            // volt
    uint8_t  fuel_level;         // pct
    uint8_t  reserved[5];
} vcan_elec_levels_t;

// Air temperatures and barometric pressure. 1 Hz.
typedef struct __attribute__((packed)) {
    uint16_t ambient;            // temp_f
    uint16_t intake;             // temp_f
    uint16_t baro;               // psi (absolute)
    uint16_t reserved;
} vcan_env_air_t;

// GPS position. 1 Hz.
typedef struct __attribute__((packed)) {
    uint32_t lat;                // latlon
    uint32_t lon;                // latlon
} vcan_nav_position_t;

// GPS speed, heading and altitude. 2 Hz.
typedef struct __attribute__((packed)) {
    uint16_t speed;              // speed_mph
    uint16_t heading;            // heading
    uint16_t altitude;           // alt_m
    uint16_t reserved;
} vcan_nav_motion_t;

// GPS fix quality. 1 Hz.
typedef struct __attribute__((packed)) {
    uint8_t  fix_type;           // 0 none, 1 2D, 2 3D; 0xFF not available
    uint8_t  satellites;         // count; 0xFF not available
    uint8_t  hdop;               // hdop
    uint8_t  reserved[5];
} vcan_nav_status_t;

// UTC date and time from GPS. 1 Hz. Field order follows J1939 TD.
typedef struct __attribute__((packed)) {
    uint8_t  second;
    uint8_t  minute;
    uint8_t  hour;
    uint8_t  day;
    uint8_t  month;
    uint8_t  year;               // years since 1985 (J1939)
    uint8_t  states;             // 2-bit; slot 0 = time valid
    uint8_t  reserved;
} vcan_nav_time_t;

// Acceleration. Reserved: no sender yet.
typedef struct __attribute__((packed)) {
    uint16_t x;                  // accel_g
    uint16_t y;                  // accel_g
    uint16_t z;                  // accel_g
    uint16_t reserved;
} vcan_dyn_accel_t;

VCAN_STATIC_ASSERT(sizeof(vcan_sys_heartbeat_t) == VCAN_PAYLOAD_LEN, "heartbeat must be 8 bytes");
VCAN_STATIC_ASSERT(sizeof(vcan_pt_drive_t)      == VCAN_PAYLOAD_LEN, "PT_DRIVE must be 8 bytes");
VCAN_STATIC_ASSERT(sizeof(vcan_pt_temps_t)      == VCAN_PAYLOAD_LEN, "PT_TEMPS must be 8 bytes");
VCAN_STATIC_ASSERT(sizeof(vcan_pt_pressures_t)  == VCAN_PAYLOAD_LEN, "PT_PRESSURES must be 8 bytes");
VCAN_STATIC_ASSERT(sizeof(vcan_pt_cruise_t)     == VCAN_PAYLOAD_LEN, "PT_CRUISE must be 8 bytes");
VCAN_STATIC_ASSERT(sizeof(vcan_body_signals_t)  == VCAN_PAYLOAD_LEN, "BODY_SIGNALS must be 8 bytes");
VCAN_STATIC_ASSERT(sizeof(vcan_body_distance_t) == VCAN_PAYLOAD_LEN, "BODY_DISTANCE must be 8 bytes");
VCAN_STATIC_ASSERT(sizeof(vcan_elec_levels_t)   == VCAN_PAYLOAD_LEN, "ELEC_LEVELS must be 8 bytes");
VCAN_STATIC_ASSERT(sizeof(vcan_env_air_t)       == VCAN_PAYLOAD_LEN, "ENV_AIR must be 8 bytes");
VCAN_STATIC_ASSERT(sizeof(vcan_nav_position_t)  == VCAN_PAYLOAD_LEN, "NAV_POSITION must be 8 bytes");
VCAN_STATIC_ASSERT(sizeof(vcan_nav_motion_t)    == VCAN_PAYLOAD_LEN, "NAV_MOTION must be 8 bytes");
VCAN_STATIC_ASSERT(sizeof(vcan_nav_status_t)    == VCAN_PAYLOAD_LEN, "NAV_STATUS must be 8 bytes");
VCAN_STATIC_ASSERT(sizeof(vcan_nav_time_t)      == VCAN_PAYLOAD_LEN, "NAV_TIME must be 8 bytes");
VCAN_STATIC_ASSERT(sizeof(vcan_dyn_accel_t)     == VCAN_PAYLOAD_LEN, "DYN_ACCEL must be 8 bytes");

#endif // VCAN_PROTOCOL_H

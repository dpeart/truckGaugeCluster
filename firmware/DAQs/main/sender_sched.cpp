#include "sender_sched.h"
#include "vcan_protocol.h"
#include "vcan_sender.h"
#include "vcan_codec.h"
#include "daq_cache.h"
#include "esp_timer.h"
#include "esp_log.h"
#include <string.h>
#include <stdlib.h>
#include <stdint.h>

#include "Globals.h"

static const char *TAG = "sender_sched";
#define MAX_PGNS 32

typedef struct
{
    uint32_t pgn;
    uint8_t priority;
    uint32_t min_interval_ms;
    uint32_t last_sent_ms;
    bool enabled;
} sched_entry_t;

static sched_entry_t s_table[MAX_PGNS];
static int s_count = 0;

static inline uint32_t now_ms(void) { return (uint32_t)(esp_timer_get_time() / 1000ULL); }

void sender_sched_init(void)
{
    memset(s_table, 0, sizeof(s_table));
    s_count = 0;
    ESP_LOGI(TAG, "sender scheduler initialized");
}

void sender_sched_register(uint32_t pgn, uint8_t priority, uint32_t min_interval_ms)
{
    if (s_count >= MAX_PGNS)
    {
        ESP_LOGI(TAG, "sender_sched_register: table full, cannot register PGN 0x%04X", (unsigned)pgn);
        return;
    }
    s_table[s_count].pgn = pgn;
    s_table[s_count].priority = priority;
    s_table[s_count].min_interval_ms = min_interval_ms;
    s_table[s_count].last_sent_ms = 0;
    s_table[s_count].enabled = true;
    s_count++;
    ESP_LOGI(TAG, "registered PGN 0x%04X prio=%u interval=%ums", (unsigned)pgn, priority, (unsigned)min_interval_ms);
}

static int cmp_sched(const void *a, const void *b)
{
    const sched_entry_t *pa = (const sched_entry_t *)a;
    const sched_entry_t *pb = (const sched_entry_t *)b;
    if (pa->priority != pb->priority)
        return (int)pa->priority - (int)pb->priority;
    if (pa->last_sent_ms < pb->last_sent_ms)
        return -1;
    if (pa->last_sent_ms > pb->last_sent_ms)
        return 1;
    return 0;
}

// ---------------------------------------------------------------------------
// Wiring -> protocol signal map. The only place that knows which digital input
// channel carries which signal; change it here when the harness changes.
// Signals not listed are sent as "not available".
// ---------------------------------------------------------------------------
struct DigMap
{
    uint8_t channel; // DIG_* (1-based input channel)
    uint8_t signal;  // index into the message's 2-bit state field
};

static const DigMap BODY_MAP[] = {
    {DIG_LEFT, VCAN_SIG_LEFT_TURN},
    {DIG_RIGHT, VCAN_SIG_RIGHT_TURN},
    {DIG_HEAD_HIGH, VCAN_SIG_HIGH_BEAM},
    {DIG_HEAD_LOW, VCAN_SIG_LOW_BEAM},
    {DIG_PARKING_BRAKE, VCAN_SIG_PARKING_BRAKE},
    {DIG_BRAKE_LIGHT, VCAN_SIG_BRAKE_LIGHT},
    {DIG_WATER_FUEL, VCAN_SIG_WATER_IN_FUEL},
    {DIG_LOW_WASHER, VCAN_SIG_LOW_WASHER},
    {DIG_IGNITION, VCAN_SIG_IGNITION},
    {DIG_RUNNING_LIGHTS, VCAN_SIG_RUNNING_LIGHTS},
};

static const DigMap TRANS_MAP[] = {
    {DIG_OVER_DRIVE, VCAN_TRANS_OVERDRIVE},
    {DIG_TCC, VCAN_TRANS_TCC_LOCK},
};

// Raw cruise buttons only; on/engaged come from the DAQ's cruise tracking.
static const DigMap CRUISE_MAP[] = {
    {DIG_CRUISE_SET, VCAN_CRUISE_SET_SW},
    {DIG_CRUISE_RESUME, VCAN_CRUISE_RESUME_SW},
};

// Fills the mapped 2-bit states from the input card; every other slot stays
// "not available" (the caller pre-fills the field with 0xFF).
template <size_t N>
static void map_digital(const daq_cache_t &c, const DigMap (&map)[N], uint8_t *states)
{
    for (const DigMap &m : map)
    {
        const uint8_t st = !c.digital_valid ? VCAN_STATE_NA
                                            : vcan_state_from_bool((c.digital_pins >> (m.channel - 1)) & 1U);
        vcan_state_set(states, m.signal, st);
    }
}

// Builds one message from the latest DAQ snapshot and broadcasts it.
// Every message starts as all 0xFF, so anything not set is "not available"
// and reserved bytes follow the J1939 convention.
void send_pgn_now(uint32_t pgn)
{
    auto &sender = vcan::Sender::instance();

    daq_cache_t c{};
    if (daq_cache_get(&c) != ESP_OK)
    {
        return; // cache busy; the scheduler retries next pass
    }

    switch (pgn)
    {
    case PGN_SYS_HEARTBEAT:
    {
        vcan_sys_heartbeat_t m;
        memset(&m, 0xFF, sizeof(m));
        static uint8_t seq = 0;
        m.seq = ++seq;
        m.protocol_version = VCAN_PROTOCOL_VERSION;
        m.uptime_s = now_ms() / 1000;
        for (unsigned i = 0; i < 8; ++i)
            vcan_state_set(m.health, i, c.health[i]);
        sender.send(m);
        break;
    }
    case PGN_PT_DRIVE:
    {
        vcan_pt_drive_t m;
        memset(&m, 0xFF, sizeof(m));
        m.engine_rpm = vcan_enc_rpm(c.rpm);
        m.road_speed = vcan_enc_speed_mph(c.speed_mph);
        m.gear = c.gear_valid ? vcan_enc_gear(c.gear) : VCAN_U8_NA;
        map_digital(c, TRANS_MAP, &m.trans_states);
        sender.send(m);
        break;
    }
    case PGN_PT_TEMPS:
    {
        vcan_pt_temps_t m;
        m.coolant = vcan_enc_temp_f(c.coolant_f);
        m.oil = vcan_enc_temp_f(c.oil_temp_f);
        m.trans = vcan_enc_temp_f(c.trans_temp_f);
        m.egt = vcan_enc_temp_f(c.egt_f);
        sender.send(m);
        break;
    }
    case PGN_PT_PRESSURES:
    {
        vcan_pt_pressures_t m;
        memset(&m, 0xFF, sizeof(m));
        m.oil = vcan_enc_psi(c.oil_psi);
        m.fuel = vcan_enc_psi(c.fuel_psi);
        m.boost = vcan_enc_psi(c.boost_psi);
        sender.send(m);
        break;
    }
    case PGN_PT_CRUISE:
    {
        vcan_pt_cruise_t m;
        memset(&m, 0xFF, sizeof(m));
        map_digital(c, CRUISE_MAP, &m.states);
        vcan_state_set(&m.states, VCAN_CRUISE_ENABLED, c.cruise_enabled);
        vcan_state_set(&m.states, VCAN_CRUISE_ACTIVE, c.cruise_active);
        m.set_speed = vcan_enc_speed_mph(c.cruise_set_mph);
        sender.send(m);
        break;
    }
    case PGN_BODY_SIGNALS:
    {
        vcan_body_signals_t m;
        memset(&m, 0xFF, sizeof(m));
        map_digital(c, BODY_MAP, m.states);
        sender.send(m);
        break;
    }
    case PGN_BODY_DISTANCE:
    {
        vcan_body_distance_t m;
        memset(&m, 0xFF, sizeof(m));
        m.odometer = vcan_enc_dist_mi(c.odometer_mi);
        sender.send(m);
        break;
    }
    case PGN_ELEC_LEVELS:
    {
        vcan_elec_levels_t m;
        memset(&m, 0xFF, sizeof(m));
        m.battery = vcan_enc_volt(c.battery_v);
        m.fuel_level = vcan_enc_pct(c.fuel_pct);
        sender.send(m);
        break;
    }
    case PGN_ENV_AIR:
    {
        vcan_env_air_t m;
        memset(&m, 0xFF, sizeof(m));
        m.ambient = vcan_enc_temp_f(c.ambient_f);
        m.intake = vcan_enc_temp_f(c.intake_f);
        m.baro = vcan_enc_psi(c.baro_psia);
        sender.send(m);
        break;
    }
    case PGN_NAV_POSITION:
    {
        vcan_nav_position_t m;
        m.lat = vcan_enc_latlon(c.lat_deg);
        m.lon = vcan_enc_latlon(c.lon_deg);
        sender.send(m);
        break;
    }
    case PGN_NAV_MOTION:
    {
        vcan_nav_motion_t m;
        memset(&m, 0xFF, sizeof(m));
        m.speed = vcan_enc_speed_mph(c.gps_speed_mph);
        m.heading = vcan_enc_heading(c.heading_deg);
        m.altitude = vcan_enc_alt_m(c.altitude_m);
        sender.send(m);
        break;
    }
    case PGN_NAV_STATUS:
    {
        vcan_nav_status_t m;
        memset(&m, 0xFF, sizeof(m));
        m.fix_type = c.gps_fix;
        m.satellites = c.gps_sats;
        m.hdop = vcan_enc_hdop(c.hdop);
        sender.send(m);
        break;
    }
    case PGN_NAV_TIME:
    {
        vcan_nav_time_t m;
        memset(&m, 0xFF, sizeof(m));
        if (c.time_valid)
        {
            m.second = c.second;
            m.minute = c.minute;
            m.hour = c.hour;
            m.day = c.day;
            m.month = c.month;
            m.year = vcan_enc_year(c.year);
        }
        vcan_state_set(&m.states, 0, vcan_state_from_bool(c.time_valid));
        sender.send(m);
        break;
    }
    default:
        break;
    }
}

void sender_sched_tick(void)
{
    uint32_t now = now_ms();

    sched_entry_t candidates[MAX_PGNS];
    int cand_count = 0;
    for (int i = 0; i < s_count; ++i)
    {
        if (!s_table[i].enabled)
            continue;
        uint32_t elapsed = now - s_table[i].last_sent_ms;
        if (elapsed >= s_table[i].min_interval_ms)
        {
            candidates[cand_count++] = s_table[i];
        }
    }

    if (cand_count == 0)
        return;

    qsort(candidates, cand_count, sizeof(sched_entry_t), cmp_sched);

    const int MAX_SEND_PER_TICK = 3;
    int sends = 0;

    for (int ci = 0; ci < cand_count && sends < MAX_SEND_PER_TICK; ++ci)
    {
        uint32_t pgn = candidates[ci].pgn;

        send_pgn_now(pgn);

        for (int i = 0; i < s_count; ++i)
        {
            if (s_table[i].pgn == pgn)
            {
                s_table[i].last_sent_ms = now;
                break;
            }
        }

        ESP_LOGI(TAG, "sent PGN 0x%04X prio=%u", (unsigned)pgn, candidates[ci].priority);
        sends++;
    }
}
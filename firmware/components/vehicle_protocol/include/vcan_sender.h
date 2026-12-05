#ifndef VCAN_SENDER_H
#define VCAN_SENDER_H

// Broadcasts vCAN messages over ESP-NOW. Used only by the DAQ.
//
// One send() overload per message type ties each struct to its PGN and
// priority, so a message can't be sent under the wrong PGN.

#include "esp_err.h"
#include "vcan_protocol.h"
#include <mutex>
#include <cstdint>

namespace vcan
{

    class Sender
    {
    public:
        static Sender &instance();

        esp_err_t init();

        esp_err_t sendRawPayload(uint16_t pgn, uint8_t src_addr, uint8_t priority, const void *payload, uint8_t len);

        esp_err_t send(const vcan_sys_heartbeat_t &m)  { return sendMsg(PGN_SYS_HEARTBEAT, VCAN_PRIO_NORMAL, m); }
        esp_err_t send(const vcan_pt_drive_t &m)       { return sendMsg(PGN_PT_DRIVE,      VCAN_PRIO_FAST,   m); }
        esp_err_t send(const vcan_pt_temps_t &m)       { return sendMsg(PGN_PT_TEMPS,      VCAN_PRIO_NORMAL, m); }
        esp_err_t send(const vcan_pt_pressures_t &m)   { return sendMsg(PGN_PT_PRESSURES,  VCAN_PRIO_NORMAL, m); }
        esp_err_t send(const vcan_pt_cruise_t &m)      { return sendMsg(PGN_PT_CRUISE,     VCAN_PRIO_NORMAL, m); }
        esp_err_t send(const vcan_body_signals_t &m)   { return sendMsg(PGN_BODY_SIGNALS,  VCAN_PRIO_FAST,   m); }
        esp_err_t send(const vcan_body_distance_t &m)  { return sendMsg(PGN_BODY_DISTANCE, VCAN_PRIO_NORMAL, m); }
        esp_err_t send(const vcan_elec_levels_t &m)    { return sendMsg(PGN_ELEC_LEVELS,   VCAN_PRIO_NORMAL, m); }
        esp_err_t send(const vcan_env_air_t &m)        { return sendMsg(PGN_ENV_AIR,       VCAN_PRIO_NORMAL, m); }
        esp_err_t send(const vcan_nav_position_t &m)   { return sendMsg(PGN_NAV_POSITION,  VCAN_PRIO_NORMAL, m); }
        esp_err_t send(const vcan_nav_motion_t &m)     { return sendMsg(PGN_NAV_MOTION,    VCAN_PRIO_NORMAL, m); }
        esp_err_t send(const vcan_nav_status_t &m)     { return sendMsg(PGN_NAV_STATUS,    VCAN_PRIO_NORMAL, m); }
        esp_err_t send(const vcan_nav_time_t &m)       { return sendMsg(PGN_NAV_TIME,      VCAN_PRIO_NORMAL, m); }

    private:
        Sender() = default;
        ~Sender() = default;

        Sender(const Sender &) = delete;
        Sender &operator=(const Sender &) = delete;

        template <typename T>
        esp_err_t sendMsg(uint16_t pgn, uint8_t priority, const T &m)
        {
            static_assert(sizeof(T) == VCAN_PAYLOAD_LEN, "vCAN messages are 8 bytes");
            return sendRawPayload(pgn, VCAN_SA_DAQ, priority, &m, sizeof(m));
        }

        std::mutex mutex_;
        bool initialized_ = false;
    };

} // namespace vcan

#endif // VCAN_SENDER_H

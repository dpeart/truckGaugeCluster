#ifndef VCAN_RECEIVER_H
#define VCAN_RECEIVER_H

// Keeps the latest copy of every vCAN message and lets gauges read them.
//
// Frames arrive from the radio or UART context and are queued to a worker
// task, which stores them and runs any callbacks. Gauges normally poll with
// read<T>() from their UI loop.

#include "esp_err.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "vcan_protocol.h"
#include <mutex>
#include <vector>
#include <functional>
#include <array>
#include <cstdint>
#include <cstring>

namespace vcan {

constexpr size_t VCAN_EVENT_QUEUE_LEN = 32;

using PgnCallback = std::function<void(uint16_t pgn, const uint8_t *data, uint8_t len)>;

struct Event {
    uint16_t pgn;
    uint8_t len;
    std::array<uint8_t, VCAN_PAYLOAD_LEN> data;
};

struct TrackedPgn {
    uint16_t pgn;
    uint8_t len;
    std::array<uint8_t, VCAN_PAYLOAD_LEN> data;
    uint32_t last_seen_ms;
};

struct Subscription {
    uint16_t pgn;
    PgnCallback callback;
};

class Receiver {
public:
    static Receiver& instance();

    esp_err_t init();
    esp_err_t processFrame(const uint8_t *buf, size_t buf_len);
    esp_err_t dispatch(uint32_t id, const uint8_t *payload, uint8_t payload_len);
    esp_err_t registerCallback(uint16_t pgn, PgnCallback cb);
    esp_err_t getLastPayload(uint16_t pgn, uint8_t *out_buf, uint8_t *out_len, uint32_t *last_seen_ms);
    bool isStale(uint32_t timeout_ms) const;
    void reset();

    // True once a heartbeat with a different protocol version has been seen.
    // read<T>() then refuses everything, so gauges hold rather than show
    // values decoded with the wrong layout.
    bool protocolMismatch() const;

    // Copy the latest message of type T into `out`. Returns false if it has
    // never arrived, or if the protocol versions do not match.
    // `last_seen_ms` (optional) gets the esp_timer time it arrived, in ms.
    template <typename T>
    bool read(uint16_t pgn, T &out, uint32_t *last_seen_ms = nullptr)
    {
        static_assert(sizeof(T) == VCAN_PAYLOAD_LEN, "vCAN messages are 8 bytes");
        if (protocolMismatch()) return false;

        uint8_t buf[VCAN_PAYLOAD_LEN];
        uint8_t len = 0;
        uint32_t seen = 0;
        if (getLastPayload(pgn, buf, &len, &seen) != ESP_OK || len != sizeof(T)) return false;

        memcpy(&out, buf, sizeof(T));
        if (last_seen_ms) *last_seen_ms = seen;
        return true;
    }

private:
    Receiver() = default;
    ~Receiver() = default;

    Receiver(const Receiver&) = delete;
    Receiver& operator=(const Receiver&) = delete;

    static void workerTaskStub(void *arg);
    void workerTask();
    void updateTracked(uint16_t pgn, const uint8_t *payload, uint8_t len);
    void checkHeartbeat(const uint8_t *payload, uint8_t len);

    mutable std::mutex mutex_;
    bool initialized_ = false;
    QueueHandle_t event_queue_ = nullptr;
    TaskHandle_t worker_task_ = nullptr;

    std::vector<Subscription> subscriptions_;
    std::vector<TrackedPgn> tracked_pgns_;

    // Protocol version from the last heartbeat; 0 until one arrives.
    uint8_t sender_version_ = 0;

    // Link liveness: updated on every frame the worker processes.
    // isStale() reports true until the first frame arrives.
    bool rx_seen_ = false;
    uint32_t last_rx_ms_ = 0;
};

} // namespace vcan

#endif // VCAN_RECEIVER_H

# C6 ↔ P4 UART protocol review

Scope:
- C6: `C6-UART/main/` (`c6_uart.c`, `espnow_receiver.c`, `ota_handler.c`, `main.c`, `wifi_ota.c`)
- P4: `mainGauge/main/src/` (`p4_uart.cpp`, `p4_modes.cpp`, `p4_ota.cpp`)
- Shared: `components/vehicle_protocol/vcan_receiver.cpp`

Link: UART1, 460800 baud, RTS/CTS.

Frame format:

```
"POAT" magic (4, LE 0x54414F50) | cmd (1) | len (2, LE) | payload (len) | XOR checksum (1)
```

## Summary

The telemetry path works and has low latency:
- The C6 forwards each ESP-NOW frame to the UART as soon as it arrives.
- Hardware flow control is enabled.
- Both sides resync on the magic.

The weak spots are the **command/ACK layer and the OTA path**. ACKs are not tied to the request they answer. Errors are counted but never acted on. The P4 does not report whether finalize succeeded. Each of these can produce an OTA that reports success but did not complete, or a mode switch that does not take effect. In normal driving none of these problems show up. They appear during OTA, during mode changes, and when the line is noisy.

---

## P0: correctness bugs

### 1. Stale ACK/NACK satisfies the next `wait_for_ack` (C6)

**Where:** `c6_uart.c:181` and `wait_for_ack`.

**What happens:**
- `ack_sem` is a binary semaphore. Any ACK or NACK gives it, solicited or not.
- The P4 sends unsolicited NACKs on any checksum, oversize or timeout error (`p4_uart.cpp:241,273,302`).
- The P4 also sends ACK strings for mode changes.
- So the semaphore can already be "given" before the C6 starts waiting.

**Effect:**
- The next `wait_for_ack()` returns at once with whatever `last_received_cmd` was left over.
- The UPLOAD_BEGIN handshake (`ota_handler.c:119`) can "succeed" before the P4 has opened its OTA partition.
- A chunk can be treated as ACKed when it was not.

**Fix:**
- Drain the semaphore (`xSemaphoreTake(ack_sem, 0)`) before sending the request.
- Better: add a sequence byte and have the ACK echo it (see D2). The waiter then ignores ACKs that do not match.

### 2. OTA chunk failures are not propagated (C6)

**Where:** `uart_send_firmware_chunk` (`c6_uart.c:142`) and `ota_handler.c:131–209`.

**What happens:**
- The function returns `void`.
- Its NACK-retry branch can never run, because `wait_for_ack()` already returns `false` on NACK, so the retry is skipped on exactly the case it is meant for.
- A timeout returns silently.
- `total_streamed += recv_len` runs whether or not the chunk was acknowledged. The final `total_streamed != content_len` check therefore always passes.

**Effect:** a firmware image with missing chunks is reported to the browser as a success. The P4 is then left to catch the problem during image validation, if it does.

**Fix:**
- Return a result from `wait_for_ack` (`ACK`, `NACK`, `TIMEOUT`).
- Retry the same chunk up to N times on NACK or timeout.
- Abort the HTTP request (and send an ABORT command to the P4) when retries run out.
- Count only acknowledged bytes.

### 3. The P4 finalize result never reaches the C6 or the user

**Where:** `ota_handler.c:208-209` and `p4_uart.cpp:138`.

**What happens:**
- The C6 sends `UPLOAD_END` and then `STREAM_FIRMWARE_DONE` immediately, without waiting for either.
- On the P4, `UPLOAD_END` clears `ota_upload_in_progress` before `esp_ota_end`/`set_boot_partition` has run in the OTA task.
- The NACKs that `p4_ota.cpp` sends on finalize failure arrive after the C6 has already told the browser "OK".

**Fix:**
- The P4 replies to `UPLOAD_END` with a result frame (`ACK` or `NACK` plus an `esp_err_t`) after finalize has finished.
- The C6 waits up to ~10 s for it and returns that result to the HTTP client.
- Clear `ota_upload_in_progress` only after that.

### 4. Any VCAN frame forces the P4 back to TELEMETRY

**Where:** `p4_uart.cpp:105-108`.

**What happens:**
- The user taps "P4 OTA". The P4 sets `P4_OTA` and sends the request.
- The C6 is still in telemetry, so it keeps forwarding frames for a few ms.
- The next frame flips the P4 back to `TELEMETRY` before the C6's ACK arrives.
- There is a similar race in the other direction around `exit_ota_mode`.

**Effect:** OTA mode sometimes does not stick, or the settings screen shows the wrong state.

**Fix:**
- Let the C6 be the only source of truth: the P4 changes mode only on an explicit mode ACK, or on a `MODE_STATUS` frame (see D4).
- Remove the implicit switch on VCAN frames, or apply it only when the P4 has no request pending and has seen no ACK for more than ~2 s.

### 5. The P4 TX path has no lock

**Where:** `p4_uart.cpp:36`.

**What happens:**
- `uart_send_frame` is called from three tasks: the UART RX task (NACKs, PONG), the OTA task (ACK/NACK per chunk) and the LVGL task (mode buttons).
- The send writes the header and the payload as separate `uart_write_bytes` calls.
- Two senders can interleave into a corrupt frame. The C6 discards it after a checksum mismatch, so the ACK it was waiting for is lost and the C6 times out.

**Fix:**
- Add a mutex around the header+payload+checksum write. The C6 already does this.
- Or build the whole frame in one buffer and send it with a single `uart_write_bytes` call (see item 9).

### 6. Different maximum payload on each side

**What happens:**
- The C6 RX buffer is 512 B (`c6_uart.c:245`); the P4 accepts 4096 B.
- The C6 drops an oversize frame silently. It sends no NACK and does not resync past the payload, so it hunts for the magic inside the payload bytes.
- Nothing from the P4 is that large today. A longer ACK string or a future status/log frame would be enough to break it.

**Fix:** one `PROTO_MAX_PAYLOAD` constant in a shared header, enforced on TX on both sides.

---

## P1: robustness and performance

### 7. C6 TX blocks inside the ESP-NOW receive callback

**Where:** `espnow_receiver.c:21` → `uart_send_vcan_frame` → `c6_uart.c:92`.

**What happens:**
- The callback runs in the Wi-Fi task.
- `uart_send_frame` takes the mutex and then, when the TX buffer is low, busy-waits with `vTaskDelay(10)`.
- If the P4 holds CTS (during flash erase in OTA, for example), the Wi-Fi task stalls. This can cause dropped ESP-NOW packets and Wi-Fi/OTA HTTP timeouts.

**Fix:**
- In the callback, only copy the frame into a FreeRTOS queue (or a ring buffer) and return.
- A dedicated UART TX task drains the queue. On overflow, drop the oldest telemetry frame; stale telemetry is worthless.

### 8. P4 RX reads byte by byte and logs heavily

**Where:** `p4_uart.cpp:213` reads 1 byte per `uart_read_bytes` call to find the magic. Several `ESP_LOGI` lines run per frame.

**Effect:**
- At ~16–40 frames/s the logging costs more than the parsing.
- On the 800×800 UI, console output at 115200 baud can block the RX task for milliseconds at a time.

**Fix:**
- Read into a 256-byte block buffer and run a small state machine over it.
- Move the per-frame logs to `ESP_LOGD`.

### 9. A malloc per frame on both sides

**Where:** `p4_uart.cpp:53` and the C6 `uart_send_frame` CRC buffer.

**What happens:** every frame allocates heap memory just to compute an XOR checksum.

**Fix:**
- Compute the checksum incrementally over the header and payload; no buffer is needed.
- If a contiguous frame is wanted for a single write, use a static TX buffer under the TX mutex.

### 10. `PING` on the C6 does Wi-Fi teardown from the RX task

**Where:** `c6_uart.c:185-193`.

**What happens:** `CMD_PING` calls `exit_ota_mode()`, which stops Wi-Fi/HTTP, inside the UART RX task. While that runs (hundreds of ms), no UART frames are processed.

**Fix:** set `current_mode` (or post an event) and let the mode loop in `main.c` do the transition, as it already does for the other modes.

### 11. Shared mode variables are not atomic

**What happens:** `current_mode` (both sides) and `ota_upload_in_progress` (P4) are plain variables written from 2–3 tasks.

**Fix:**
- Use `std::atomic` on the P4 and `_Atomic` or a critical section on the C6.
- More importantly, give `ota_upload_in_progress` a timeout. Today, if the C6 reboots mid-upload, the P4 stays "in progress" forever, and the settings screen can never cancel OTA.

### 12. Mode handshakes depend on exact ACK strings

**Where:** `p4_modes.cpp:83-132`.

**What happens:**
- The P4 matches strings such as `"Telemetry mode active"` and `"Entering P4 OTA mode"`.
- Changing any wording in C6 `main.c` silently breaks mode sync.
- `handle_ack(..., uint8_t len)` also truncates the `uint16_t` length.

**Fix:**
- Use a binary ACK payload: `[acked_cmd, status, mode]`.
- Keep the text only as an optional trailing field for logs.

### 13. VCAN payload length is truncated to 8 bits

**Where:** `vcan_receiver.cpp:119`.

**What happens:**
- `payload_len = (uint8_t)(buf_len - 4)`. It cannot overflow `Event::data[256]`, so it is not a memory-safety bug.
- But a frame over 259 bytes wraps to a short length and is decoded as garbage, with no error.
- ESP-NOW v1 is limited to 250 B, so this is latent. ESP-NOW v2 (1470 B) would trigger it.

**Fix:** reject `buf_len > 4 + Event::data.size()` with an error.

### 14. C6 UART init order

**Where:** `c6_uart.c:332-333`.

**What happens:** `uart_driver_install` runs before `uart_param_config`. It works on current IDF, but the documented order is config → set_pin → install.

**Fix:** swap the two calls. This is cheap.

---

## P2: protocol design improvements

These are worth doing together as a "v2" frame, because they change the wire format.

**D1. Shared header.**
- Today opcodes are defined twice with different names: `c6_uart.h` enum vs `p4_modes.h` constexpr.
- Move them into `firmware/components/vehicle_protocol/include/link_proto.h` (plain C, usable by both builds), with the magic, the max payload, the opcodes and the ACK status codes.

**D2. Sequence number and ACK correlation.**
- Add `seq` (1 B) to the header.
- An ACK/NACK echoes `seq` and `cmd`.
- This fixes P0-1 properly and lets the OTA retry logic detect duplicates.

**D3. CRC-16 instead of XOR.**
- XOR misses any two errors in the same bit column and all byte reorderings.
- For OTA data that matters. The P4's image SHA check is the last line of defence, but it should not be the only one.
- Use CRC-16/CCITT; `esp_rom_crc16_le` is in ROM on both chips, so it costs nothing.

**D4. Version and status frames.**
- `CMD_BOOTED` carries a protocol version and the firmware version.
- The C6 sends a periodic `MODE_STATUS` (current mode, Wi-Fi state, ESP-NOW frames/s, drop count), about once a second.
- The P4 then:
  - always shows the true C6 state
  - can tell "C6 alive but no DAQ data" apart from "C6 dead"
  - no longer needs the VCAN-forces-telemetry heuristic

**D5. OTA flow control.**
- Today each 4096 B chunk waits for an ACK (stop-and-wait). That is ~89 ms of wire time plus the flash write per chunk, which is fine.
- If speed ever matters, a window of 2 chunks roughly doubles throughput without much complexity.

**D6. ESP-NOW sender filtering.**
- `onReceive` forwards frames from any MAC.
- A neighbour's device, or anyone in range, can inject gauge data.
- At minimum, check the source MAC against the DAQ MAC, stored in NVS during pairing.
- Better: use an ESP-NOW encrypted peer (LMK), which is built in.

**D7. Web OTA auth.**
- `/update` and `/reset` on the C6 have no authentication.
- They are reachable only while OTA mode is on, which limits exposure.
- A simple shared token in a header, or HTTP basic auth, would stop accidental or opportunistic uploads.

---

## Suggested order of work

1. **P0-5 (P4 TX mutex) and P0-1 (drain `ack_sem`).** Small, low risk, and they remove the most likely sources of "random" OTA failures.
2. **P0-2 and P0-3 (OTA error propagation and finalize result).** Makes OTA failures visible instead of silent.
3. **P0-4, items 10 and 11 (mode-state cleanup and OTA timeout).**
4. **Item 7 (C6 TX queue) and item 8 (P4 RX block reads, quieter logs).** A latency and jitter win for the gauges.
5. **D1 to D4 as one "protocol v2" change.** Flash the C6 first (OTA), then the P4, or keep both versions working during the switch by checking the version in `CMD_BOOTED`.
6. **D6 and D7 (security)** whenever convenient.

## What is good and should stay

- RTS/CTS flow control on a 460800 baud link: correct, and it prevents silent overruns.
- Forwarding raw VCAN frames unparsed on the C6: the C6 stays simple, and new PGNs need no C6 change.
- Magic-based resync: recovers from mid-frame starts after either side reboots.
- `vcan::Receiver`: queue plus worker task decouples UART RX from the UI, and the `isStale()` link-health check is the right idea.

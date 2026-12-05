# vCAN PGN redesign — proposal

Status: proposal only, nothing implemented.
Affects: `components/vehicle_protocol`, DAQ sender, main gauge, small gauges 1–5.

## Goals

- Keep the J1939 conventions:
  - 8-byte payloads
  - little-endian byte order
  - integers with a fixed resolution and offset per signal
  - "not available" and "error" values
  - 2-bit on/off states
- Group signals by update rate and by which displays read them, not by sensor card.
- Leave room for new messages in every area.
- Scaling is defined once, in the shared header. No more `INT_SCALING` copies.

## Problems with the current set

**Grouping and naming**
- **Mixed update rates.** Coolant temperature goes out at 20 Hz inside `ENGINE_CORE`. EGT and fuel level go out at 10 Hz inside `EXHAUST_DIG`, because they share a message with the turn-signal bits.
- **Names that don't describe the contents.** `EXHAUST_DIG` and `CRUISE_ODO` group whatever fit in 8 bytes.
- **Display text in the protocol.** `compass4` in `GPS_STATUS` is a formatted string ("NE "). Gauges should work it out from the heading.
- **No structure in the IDs.** They run 0x01–0x0B in a flat list.

**Scaling**
- **The ×100 scale forces wide fields.** It limits an `int16` to ±327.67, so EGT needed an `int32`.
- **The scale is defined in 6 places.** `INT_SCALING` exists in the DAQ and in each small gauge.
- **Units are not stated.** They live only in DAQ code, or nowhere.
- **Speed is in whole mph.** The needle moves in 1 mph steps.
- **Altitude is unsigned and clamped at 0.**

**Bugs and gaps**
- **The heartbeat is not 8 bytes.** `pgn_heartbeat_t` is 12 bytes because the structs are not packed.
- **`protocol_version` is never checked.**
- **Cruise is always 0.** It is still sent every second.
- **Digital bits are raw input-card pin numbers.** Rewiring the card changes the protocol.
- **No way to report a missing or failed sensor.** Gauges show whatever value is in the frame.

## Conventions

### Frame

The 4-byte header is unchanged: `[PGN hi][PGN lo][source address][priority]`. It maps directly onto a J1939 29-bit ID (priority | PGN | SA) if a real CAN bridge is ever added.

| Field | Value |
|---|---|
| Payload | Always 8 bytes. Every struct is packed and has `static_assert(sizeof(T) == 8)`. |
| Byte order | Little-endian, as in J1939. |
| Unused bytes and bits | 0xFF, as in J1939. |
| Source address | 0x10 for the DAQ. A second sender later (for example an IMU node) gets its own address. |
| Priority | 3 for needle and lamp data, 6 for everything else. |

### PGN numbers

The messages use the **J1939 Proprietary B range, 0xFF00–0xFFFF**. This is the range J1939 sets aside for manufacturer-specific broadcast messages. Each area gets a block of 16:

| Range | Area |
|---|---|
| 0xFF00–0xFF0F | System |
| 0xFF10–0xFF1F | Powertrain |
| 0xFF20–0xFF2F | Body |
| 0xFF30–0xFF3F | Electrical and levels |
| 0xFF40–0xFF4F | Environment |
| 0xFF50–0xFF5F | Navigation |
| 0xFF60–0xFF6F | Dynamics |
| 0xFF70–0xFFDF | Free for new areas |
| 0xFFE0–0xFFFF | Diagnostics |

### Special values

| Field size | Highest valid value | Error | Not available |
|---|---|---|---|
| u8 | 0xFA | 0xFE | 0xFF |
| u16 | 0xFAFF | 0xFE00–0xFEFF | 0xFF00–0xFFFF |
| u32 | 0xFAFFFFFF | 0xFE000000–0xFEFFFFFF | 0xFF000000–0xFFFFFFFF |

- **When the DAQ sends them:**
  - "not available" when a card is missing
  - "error" when a card's fault cut-out has tripped or a reading is out of range
- **What the gauges get:** both decode to `NAN`, so a gauge can show "--" instead of a wrong value.

### 2-bit states

On/off signals use 2 bits each, 4 per byte:

| Bits | Meaning |
|---|---|
| 00 | Off |
| 01 | On |
| 10 | Error |
| 11 | Not available |

If the digital card is missing, every lamp reads "not available". The gauge can tell that apart from "off".

### Signal types

Every signal uses one of these types. Each has a resolution and an offset, so negative values need no signed fields.

| Type | Size | Resolution | Offset | Valid range |
|---|---|---|---|---|
| `TEMP_F` | u16 | 0.1 °F | −40 °F | −40 to 6385 °F |
| `PRESS_PSI` | u16 | 0.01 psi | −15 psi | −15 to 627 psi (gauge pressure; vacuum is negative) |
| `RPM` | u16 | 0.125 rpm | 0 | 0 to 8031 rpm |
| `SPEED_MPH` | u16 | 1/256 mph | 0 | 0 to 250.99 mph |
| `VOLT` | u16 | 0.001 V | 0 | 0 to 64.255 V |
| `PCT` | u8 | 0.4 % | 0 | 0 to 100 % |
| `GEAR` | u8 | 1 | −125 | 124 = R, 125 = N, 126 = 1st, … |
| `HEADING` | u16 | 1/128° | 0 | 0 to 359.99° |
| `LATLON` | u32 | 1e-7° | −210° | ±180° |
| `ALT_M` | u16 | 0.125 m | −2500 m | −2500 to 5531 m |
| `DIST_MI` | u32 | 0.1 mi | 0 | 0 to 420 million mi |

`vcan_codec.h` provides `encode`/`decode` for each type. Code at both ends only sees floats in real units:

```c
static inline uint16_t vcan_enc_temp_f(float f);   // NAN -> 0xFFFF; out of range -> 0xFE00
static inline float    vcan_dec_temp_f(uint16_t raw); // 0xFExx / 0xFFxx -> NAN
```

The receiver gets one typed read function. It replaces the `offsetof` length checks and `reinterpret_cast` repeated in every gauge:

```cpp
template <typename T> bool read(uint16_t pgn, T &out, uint32_t *age_ms = nullptr); // checks len == 8, copies

vcan_pt_temps_t t;
if (rx.read(PGN_PT_TEMPS, t)) coolant = vcan_dec_temp_f(t.coolant);
```

The DAQ cache can then store `float`s in real units and encode them only when sending.

## Messages

Byte ranges are inclusive.

### System

**0xFF00 `SYS_HEARTBEAT`**, 1 Hz, priority 6. Read by all devices.

| Bytes | Field | Type |
|---|---|---|
| 0 | sequence | u8 |
| 1 | protocol version (= 2) | u8 |
| 2–5 | uptime in seconds | u32 |
| 6–7 | health: one 2-bit state per source (analog, RTD, digital, GNSS, EGT, IMU, TCM link, simulation) | 8 × 2-bit |

Receivers compare the protocol version with their own. On a mismatch they show "protocol mismatch" instead of decoding values.

### Powertrain

**0xFF10 `PT_DRIVE`**, 20 Hz, priority 3. Read by the main gauge.

| Bytes | Field | Type |
|---|---|---|
| 0–1 | engine speed | `RPM` |
| 2–3 | road speed | `SPEED_MPH` |
| 4 | gear | `GEAR` |
| 5 | transmission states: overdrive, TCC lockup, —, — | 4 × 2-bit |
| 6–7 | reserved | 0xFF |

**0xFF11 `PT_TEMPS`**, 2 Hz, priority 6. Read by gauges 1–5.

| Bytes | Field | Type |
|---|---|---|
| 0–1 | coolant | `TEMP_F` |
| 2–3 | oil | `TEMP_F` |
| 4–5 | transmission | `TEMP_F` |
| 6–7 | exhaust gas (EGT) | `TEMP_F` |

**0xFF12 `PT_PRESSURES`**, 4 Hz, priority 6. Read by gauges 1, 3 and 4.

| Bytes | Field | Type |
|---|---|---|
| 0–1 | oil | `PRESS_PSI` |
| 2–3 | fuel | `PRESS_PSI` |
| 4–5 | boost | `PRESS_PSI` |
| 6–7 | reserved | 0xFF |

**0xFF13 `PT_CRUISE`**, 1 Hz and on change, priority 6. Read by the main gauge.

| Bytes | Field | Type |
|---|---|---|
| 0 | states: enabled, active, set switch, resume switch | 4 × 2-bit |
| 1–2 | set speed | `SPEED_MPH` |
| 3–7 | reserved | 0xFF |

### Body

**0xFF20 `BODY_SIGNALS`**, 10 Hz and on change, priority 3. Read by the main gauge and gauge 5.

| Bytes | Field | Type |
|---|---|---|
| 0 | lamps: left turn, right turn, high beam, low beam | 4 × 2-bit |
| 1 | parking brake (ch 5), brake light (ch 14, also cruise cancel), running lights (ch 8), — | 4 × 2-bit |
| 2 | warnings: water in fuel, low washer, —, — | 4 × 2-bit |
| 3 | switches: ignition, —, —, — | 4 × 2-bit |
| 4–7 | reserved | 0xFF |

The DAQ maps input-card pins to these signals. If the wiring changes, only the DAQ changes.

**0xFF21 `BODY_DISTANCE`**, 1 Hz, priority 6. Read by the main gauge.

| Bytes | Field | Type |
|---|---|---|
| 0–3 | odometer | `DIST_MI` |
| 4–7 | trip | `DIST_MI` (0xFFFFFFFF until trip is added) |

### Electrical and levels

**0xFF30 `ELEC_LEVELS`**, 2 Hz, priority 6. Read by gauges 1, 2 and 5.

| Bytes | Field | Type |
|---|---|---|
| 0–1 | battery voltage | `VOLT` |
| 2 | fuel level | `PCT` |
| 3–7 | reserved | 0xFF |

### Environment

**0xFF40 `ENV_AIR`**, 1 Hz, priority 6. Read by gauges 2 and 5.

| Bytes | Field | Type |
|---|---|---|
| 0–1 | ambient air | `TEMP_F` |
| 2–3 | intake air | `TEMP_F` |
| 4–5 | barometric pressure (absolute) | `PRESS_PSI` |
| 6–7 | reserved | 0xFF |

### Navigation

**0xFF50 `NAV_POSITION`**, 1 Hz, priority 6. No current reader.

| Bytes | Field | Type |
|---|---|---|
| 0–3 | latitude | `LATLON` |
| 4–7 | longitude | `LATLON` |

**0xFF51 `NAV_MOTION`**, 2 Hz, priority 6. Read by gauge 5 (heading).

| Bytes | Field | Type |
|---|---|---|
| 0–1 | GPS speed | `SPEED_MPH` |
| 2–3 | heading | `HEADING` |
| 4–5 | altitude | `ALT_M` |
| 6–7 | reserved | 0xFF |

**0xFF52 `NAV_STATUS`**, 1 Hz, priority 6. Read by gauge 5.

| Bytes | Field | Type |
|---|---|---|
| 0 | fix type (0 none, 1 2D, 2 3D) | u8 |
| 1 | satellites in use | u8 |
| 2 | HDOP, 0.1 per bit | u8 |
| 3–7 | reserved | 0xFF |

**0xFF53 `NAV_TIME`** (UTC), 1 Hz, priority 6. Read by gauge 5.

| Bytes | Field | Type |
|---|---|---|
| 0 | second | u8 |
| 1 | minute | u8 |
| 2 | hour | u8 |
| 3 | day | u8 |
| 4 | month | u8 |
| 5 | year − 1985 (J1939 offset) | u8 |
| 6 | state: time valid, —, —, — | 4 × 2-bit |
| 7 | reserved | 0xFF |

### Dynamics (reserved)

**0xFF60 `DYN_ACCEL`**, rate to be decided. No reader yet.

| Bytes | Field | Type |
|---|---|---|
| 0–1 | acceleration x | u16, 0.001 g per bit, offset −32 g |
| 2–3 | acceleration y | same |
| 4–5 | acceleration z | same |
| 6–7 | reserved | 0xFF |

## Who reads what

| Device | Messages |
|---|---|
| Main gauge | `PT_DRIVE`, `PT_CRUISE`, `BODY_SIGNALS`, `BODY_DISTANCE` |
| Gauge 1 | `PT_TEMPS` (coolant), `PT_PRESSURES` (oil), `ELEC_LEVELS` (fuel) |
| Gauge 2 | `PT_TEMPS` (EGT), `ELEC_LEVELS` (battery), `ENV_AIR` (intake) |
| Gauge 3 | `PT_PRESSURES` (fuel), `PT_TEMPS` (transmission) |
| Gauge 4 | `PT_PRESSURES` (boost), `PT_TEMPS` (oil) |
| Gauge 5 | `PT_TEMPS` (coolant), `ELEC_LEVELS`, `ENV_AIR` (ambient), `BODY_SIGNALS`, `NAV_MOTION` (heading → compass text), `NAV_STATUS`, `NAV_TIME` |

## Room to grow

- **System 0xFF01–0xFF0F:** broadcast commands to all gauges, such as night dimming, a units toggle or a page change.
- **Unused slots:** each area has 16 numbers and most messages have reserved bytes, so a new sensor never renumbers anything.
- **Unused range:** 0xFF70–0xFFDF is free for whole new areas.

## Implementation plan

1. **`vehicle_protocol`**
   - new `vcan_protocol.h` with the PGNs, packed structs and `static_assert`s
   - new `vcan_codec.h` with encode/decode per type
   - typed `read<T>()` in the receiver, with the receiver buffers cut from 256 bytes to 8
   - sender `send()` overloads updated
2. **DAQ**
   - cache fields become floats in real units
   - `INT_SCALING` removed
   - `sender_sched` encodes each message
   - pin-to-signal mapping table added
   - `compass4` removed
   - heartbeat health bits filled in from the fault cut-out state
3. **Main gauge**
   - reads `PT_DRIVE`, `BODY_SIGNALS`, `BODY_DISTANCE` and `PT_CRUISE`
   - speed now has fractional mph
4. **Small gauges 1–5**
   - typed reads and decoding replace `INT_SCALING`
   - "not available" shows as "--"
   - gauge 5 works out compass text from the heading
5. **Flash all devices together.** There is no period where old and new messages are both sent.

The old copies (`mainGaugeLVGL9`, `mainGaugeLVGLv9.5.5`, `DAQs - Copy`) are left alone.

## TCM over CAN (planned)

The DAQ is the only device that sends on ESP-NOW. When the transmission control module (TCM) is added:

```
TCM --CAN--> DAQ (merges with its own sensors) --ESP-NOW--> C6 -> main gauge, small gauges
```

- **Messages and gauges don't change.** A value such as road speed, gear or transmission temperature goes in the same field whether it came from the TCM or from a DAQ sensor. Gauges never know the difference.
- **The TCM's protocol only affects the DAQ's CAN reader.** It may be J1939 or the manufacturer's own; the DAQ translates either one into the messages above.
- **Merge rule in the DAQ, per signal:**
  1. use the TCM's value if it arrived within the last 500 ms
  2. otherwise use the DAQ's own sensor if it has one
  3. otherwise send "not available"
- **New messages:**
  - **Heartbeat:** one more health state, "TCM link", in bytes 6–7 (it uses the spare slot).
  - **0xFF14 `PT_TRANS`:** reserved for data only the TCM has. Possible fields: selected range, shift in progress, TCC slip, line pressure, output-shaft speed. The layout is fixed once the TCM is chosen.
- **Hardware:**
  - The DAQ is a classic ESP32 with one CAN controller (TWAI).
  - It needs a 3.3 V CAN transceiver, for example an SN65HVD230.
  - CAN reception should run in its own task with a queue, so it doesn't slow the DAQ's 10 ms sensor loop.

## Decisions

- **Our own message numbers (0xFF00–0xFFFF), not standard J1939 PGNs.** The DAQ translates whatever the TCM sends, so the ESP-NOW side never carries foreign messages. That keeps units imperial and the layouts simple.
- **Imperial units.** Messages in our own range may use any unit, and every display is imperial.

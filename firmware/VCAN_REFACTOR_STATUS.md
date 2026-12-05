# vCAN PGN refactor — working status

Design: `firmware/VCAN_PGN_PROPOSAL.md` (agreed 2026-12-04).
Branch: `version3.0`. **Code complete. DAQ and P4 (release) flashed 2026-12-05, and all 5 small gauges by USB; the main gauge is confirmed working, small gauges confirmed working, and "NO DATA" shows when the DAQ is off. Committed and pushed as 81c312a on branch `version3.0` (version2.0 keeps the old protocol).**

## Decisions made

- **J1939 conventions kept:**
  - 8-byte payloads, little-endian
  - integer fields with a resolution and an offset per value
  - 0xFE.. = error, 0xFF.. = not available
  - on/off signals as 2-bit states (0 off, 1 on, 2 error, 3 not available)
  - unused bytes filled with 0xFF
- **Message numbers** are our own, in J1939's user-defined range 0xFF00–0xFFFF. Each area gets a block of 16 (system 0xFF0x, powertrain 0xFF1x, …).
- **Units are imperial.** Gauges only ever see floats in real units through `vcan_codec.h`. `INT_SCALING` has been removed everywhere.
- **TCM (future):** the DAQ will read the TCM's CAN bus itself and merge it with its own sensors. The DAQ stays the only ESP-NOW sender.
- **No C6 change.** It forwards ESP-NOW frames to the P4 unchanged.
- **Left alone:** the old copies (`mainGaugeLVGL9`, `mainGaugeLVGLv9.5.5`, `DAQs - Copy`, `mainGauge/main/src/updateUI copy.cpp`).

## Done (2026-12-04)

| Area | Change | Build |
|---|---|---|
| `components/vehicle_protocol` | New `vcan_protocol.h` (PGNs, packed 8-byte structs with static_asserts, 2-bit state indexes) and `vcan_codec.h` (every resolution/offset, NAN = not available). Receiver accepts only 8-byte frames, has typed `read<T>()`, and ignores everything if the heartbeat's protocol version differs. Sender has one `send()` per message type. | — |
| DAQ | Cache holds real units, NAN when missing. Card reads keep the last value on a transient error; a missing or cut-out card becomes "not available". Heartbeat carries per-card health. `sender_sched.cpp` has the wiring → signal tables (`DigMap`). New send rates in `main.cpp`. **Bugs fixed:** pressures were scaled ×100 twice on real hardware; GPS longitude ignored the W/S hemisphere; heading was never read from GPS (now `getCog()`). Sim odometer now integrates speed and starts at 123456 mi. | clean |
| Main gauge | `updateUI.cpp` reads `PT_DRIVE`, `BODY_SIGNALS`, `BODY_DISTANCE`. Speed is now fractional mph. Diagnostics block updated. | clean (debug and `build_release`) |
| Small gauges | Headlight dimming uses `BODY_SIGNALS`. Gauges 1–4 read typed messages, and their `updateUI` helpers take real units. Gauge 5 builds its compass text from the heading, holds the clock until GPS time is valid, and shows "--" for missing ambient temp. | clean (one image, all 5 variants) |

## Next: flash and test (needs the user)

All devices must be updated together. Old and new firmware can't talk: an old gauge sees no data, and a new gauge ignores old frames.

1. **DAQ** (COM5): `idf.py -p COM5 flash monitor`. The log line "=== DAQ FRAME ===" every second should show real values and a Health line.
2. **P4 main gauge** (COM6): `idf.py -p COM6 flash` (debug build), or `idf.py -B build_release -D SDKCONFIG=sdkconfig.release -p COM6 flash` for the release build.
3. **Small gauges:** flash the `smallGauges` build to all five, the usual way (OTA or USB). The variant is chosen per device from NVS, so it's the same image for all.
4. **C6:** no change.

### Test checklist

- [x] Main gauge: tach and speed needles sweep with the sim drive cycle, and speed moves smoothly
- [x] Main gauge: left/right/high-beam lamps light in turn; odometer counts up from 123456.x
- [x] Gauge 1: coolant, oil pressure, fuel arc move
- [x] Gauge 2: intake air, EGT up to 1400 °F, battery arc
- [x] Gauge 3: trans temp, fuel pressure
- [x] Gauge 4: oil temp, boost
- [x] Gauge 5: ambient temp, compass text (now "N"/"NE", no padding; check the label alignment), clock, warnings rotating (water-in-fuel, low washer, low fuel, low battery, engine temp)
- [x] Small gauges dim when the low/high beam signal comes round in the sim
- [ ] Unplug a DAQ card (or run with sim off): its gauges hold instead of reading 0, and gauge 5 ambient shows "--"

## Questions for the user

1. ~~Digital channels 5 and 14~~ **Answered 2026-12-05:** 5 = parking brake, 14 = brake lights. Renamed to `DIG_PARKING_BRAKE` / `VCAN_SIG_PARKING_BRAKE`; `DIG_BRAKE_LIGHT` / `VCAN_SIG_BRAKE_LIGHT` unchanged (cruise cancel on 14 is correct). The old unused `digitalPins.h` still has 14 as parking brake — delete it with the cleanup.
2. **No real source yet for RPM, road speed, gear, fuel level or cruise.** Only the simulation fills them, as before. On real hardware they are now sent as "not available" instead of 0. Are the tach and speed PWM inputs (GPIO13/19) supposed to feed these?
3. **RTD channel defines don't match the reads.** `Globals.h` defines `RTD_COOLANT_TEMP 4` etc., but `read_rtd_card` reads coolant from channel 1. That's older than this refactor and I didn't change it. Which is correct?
4. **Boost clamps vacuum to 0** in `calculatePressure5BAR`. The protocol can now carry vacuum (down to −15 psi) if you want the gauge to show it.
5. **A protocol mismatch only logs an error** (`VCAN-RECEIVER`); the gauges just hold. Should they show it on screen?

## Cleanup candidates (not done)

- Done 2026-12-05: deleted `mainGauge/main/src/digitalPins.h` and the `updateUI copy.cpp/.h` backup.

## Other open items (not part of this refactor)

- The P4 currently runs the **release** build (`build_release`, `sdkconfig.release`, both untracked). The user hasn't decided whether to keep it.
- 9 px needles committed (5ab3508). Tear avoidance tried and backed out (06be9ff). Neither is pushed.

## Follow-ups (2026-12-05, committed as b2f51e5)

- Channel 8 is the **running lights** (`DIG_RUNNING_LIGHTS` / `VCAN_SIG_RUNNING_LIGHTS`, lamp byte 1). The unused "engine running" signal was removed.
- **P4 headlamp spot:** shows the brightest lamp that's on (high over low over running), and a faint high beam when all are off. The icons are `eez-projects/mainGauge/lamp_*.png`, built from the RealDash originals, aligned on the lamp body, with the dark edge removed.
- **Cruise:**
  - The DAQ tracks the cruise state (`update_cruise` in `daq_cache.cpp`):
    - Set engages at the current speed.
    - Resume re-engages once a speed has been set.
    - The brake lights (channel 14) disengage.
    - Master switch off clears everything.
  - PT_CRUISE now carries ENABLED/ACTIVE from that state, and runs at 5 Hz. The protocol layout is unchanged.
  - The sim works the switches instead of writing the state: master on for 8 s of every 12, then one Set press above 40 mph, so the set speed is latched by the same code as on the truck.
  - The old `cruise()` in `CruiseControl.cpp` is still unused.
- **P4 bottom row:** ◄ headlamp cruise ►.
  - Cruise is amber when on and green when set (`cruise_on.png` / `cruise_set.png`, from `Cruise.png`).
  - The turn arrows went from zoom 364 to 512.
- **P4 parking brake:** red Ⓟ (`park_brake.png`, from `ParkingBrake.png`) in the centre hub under the digital speed. Hidden when off, steady when on, and flashing at 2 Hz above 3 mph with the brake set.
- **P4 FPS/CPU overlay off** (`CONFIG_LV_USE_PERF_MONITOR` removed from `sdkconfig.defaults`, off in `sdkconfig` and `sdkconfig.release`). Built, not flashed.
- **Gauge 5 warnings:** added Low Oil Pressure (under 7 psi with the engine running, or pressure alone while engine speed is unknown) and Trans Temp (over 240 °F). Warnings are now ordered most serious first: oil, engine temp, trans temp, then the rest. The sim oil pressure now dips to 3 psi so the warning shows. Built; needs OTA.
- **P4 readouts:** gear in the hub above the speed (R/N/1..; hidden when unknown), amber O/D OFF below the hub (assumes channel 1 is the O/D OFF lamp feed), and the cruise set speed in green beside the cruise icon (only while set). DAQ and P4 flashed.
- **Gauge 5 warning hysteresis:** each warning comes on only after its condition has held for 2 s (0.5 s for low oil) and clears at a separate point: fuel 10 / 12 %, battery 11.0 / 11.5 V, coolant 235 / 230 °F, trans 240 / 235 °F, oil 7 / 10 psi. Missing data clears a warning. The DAQ sim now steps through the input channels every 4 s (time-based) so the switch warnings still show.
- **Small gauges dim on the running lights** as well as low and high beam (all five updated by OTA).

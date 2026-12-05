#pragma once

#include <stdint.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

// Threshold used by update_* helpers to avoid excessive LVGL updates.
// If your project defines UPDATE_THRESHOLD elsewhere, that value will be used.
#ifndef UPDATE_THRESHOLD
#define UPDATE_THRESHOLD 2
#endif


// UI update helpers, called with values in real units. Each redraws only when
// the displayed value moves by more than UPDATE_THRESHOLD, to save LVGL work.
// NAN (no data) leaves the widget where it is.
void update_coolant_meter(float temp_f);
void update_oil_pressure_meter(float psi);
void update_fuel_arc(float pct);

// Single entry point called by gauge_task each frame.
// - is_stale indicates whether the telemetry link is considered stale.
// - pkt parameter removed: per-gauge modules read their own subscribed state.
void gauge_ui_update(bool is_stale);

#ifdef __cplusplus
}
#endif

#ifndef UPDATE_UI_H
#define UPDATE_UI_H

#include <stdint.h>
#include <stdbool.h>

#define UPDATE_THRESHOLD 0

#ifdef __cplusplus
extern "C" {
#endif

// UI update helpers, called with values in real units (°F, °F, volts).
// Each redraws only when the displayed value changes; NAN (no data) leaves
// the widget where it is.
void update_iat_meter(float temp_f);
void update_egt_meter(float temp_f);
void update_battery_arc(float volts);
void gauge_ui_update(bool is_stale);

#ifdef __cplusplus
}
#endif

#endif // UPDATE_UI_H
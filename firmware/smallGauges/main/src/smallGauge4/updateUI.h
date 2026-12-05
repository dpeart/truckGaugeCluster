#ifndef UPDATE_UI_H
#define UPDATE_UI_H

#include "lvgl.h"
#include "screens.h"
#include "small_gauge.h"

#define UPDATE_THRESHOLD 1


#ifdef __cplusplus
extern "C" {
#endif  
// Meter handlers, called with values in real units (°F, psi). Each redraws
// only when the displayed value moves by more than UPDATE_THRESHOLD; NAN (no
// data) leaves the needle where it is.
void update_oil_temp_meter(float temp_f);
void update_boost_pressure_meter(float psi);

// High-level entry point for gauge_task
void gauge_ui_update(bool is_stale);
#ifdef __cplusplus
}
#endif
#endif // UPDATE_UI_H
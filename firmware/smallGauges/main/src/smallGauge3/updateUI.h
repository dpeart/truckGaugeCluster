#ifndef UPDATE_UI_H
#define UPDATE_UI_H


#include "lvgl.h"
#include "screens.h"

#ifdef __cplusplus
extern "C" {
#endif

#define UPDATE_THRESHOLD 1


// Meter handlers, called with values in real units (°F, psi). Each redraws
// only when the displayed value moves by more than UPDATE_THRESHOLD; NAN (no
// data) leaves the needle where it is.
void update_trans_temp_meter(float temp_f);
void update_fuel_pressure_meter(float psi);

// High-level entry point for gauge_task
void gauge_ui_update(bool is_stale);

#ifdef __cplusplus
}
#endif

#endif // UPDATE_UI_H
#pragma once
#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// Dim the backlight while the headlights are on, so the gauges aren't
// glaring at night. Called every loop; acts only when the state changes.
void process_indicators(bool headlights_on);


#ifdef __cplusplus
}
#endif

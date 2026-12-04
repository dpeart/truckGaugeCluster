#pragma once
#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// Dim the backlight while the headlights are on.
void process_indicators(uint16_t current_pins);


#ifdef __cplusplus
}
#endif

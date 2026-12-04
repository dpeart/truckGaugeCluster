#pragma once
#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

void process_indicators(uint16_t current_pins);

/**
 * @brief Show or hide the "NO DATA" overlay on the main screen.
 *        Dims the gauge and shows a centered label while the ESP-NOW link is stale.
 *        Cheap to call every frame: it only touches LVGL when the state changes.
 * @note  Call with the LVGL lock held.
 */
void ui_set_stale(bool stale);

#ifdef __cplusplus
}
#endif

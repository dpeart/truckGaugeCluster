#pragma once
// Which gauge layout this display runs. One firmware image holds all five
// variants; the choice is kept in NVS (namespace "gauge", key "variant") so a
// display can be reassigned in the truck without reflashing or losing Wi-Fi.

#include <stdint.h>
#include "esp_err.h"
#include "gauge_variant.h"

#ifdef __cplusplus
extern "C" {
#endif

// Variant by id (1..GAUGE_VARIANT_COUNT), or NULL.
const gauge_variant_t *gauge_select_by_id(uint8_t id);

// The variant stored in NVS, or NULL if none is stored (show the picker).
// NVS must be initialized.
const gauge_variant_t *gauge_select_load(void);

esp_err_t gauge_select_save(uint8_t id);
esp_err_t gauge_select_clear(void);

// Build the "Select gauge" screen and load it. Call with the LVGL lock held.
// A tap queues WIFI_CMD_SET_GAUGE, which saves the choice and reboots.
void gauge_picker_show(void);

#ifdef __cplusplus
}
#endif

#pragma once
// Interface between the shared firmware and one gauge layout ("variant").
//
// Each variant (main/src/smallGaugeN) is built as its own library, in which
// every symbol is made local except its descriptor g_gauge_variant_N. That lets
// all five EEZ-generated UIs, which use the same global names (objects, ui_init,
// fonts, images ...), live in one binary. Shared code reaches a variant only
// through this table.

#include <stdbool.h>
#include <stdint.h>
#include "lvgl.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct gauge_variant {
    uint8_t     id;           // 1..5, as stored in NVS
    const char *name;         // "smallGauge3": Wi-Fi provisioning SSID and mDNS hostname
    const char *description;  // shown on the picker, e.g. "Fuel press / Trans temp"

    void (*ui_init)(void);                // create the EEZ screens (LVGL lock held)
    void (*init)(void);                   // reset smoothing / cached state
    void (*update)(void);                 // read the receiver, compute values (no LVGL lock)
    void (*ui_update)(bool is_stale);     // push values to widgets (LVGL lock held)

    lv_obj_t *(*main_screen)(void);       // EEZ objects.main
    lv_obj_t *(*settings_screen)(void);   // EEZ objects.settings
    const lv_font_t *overlay_font;        // font for the "NO DATA" overlay
} gauge_variant_t;

#define GAUGE_VARIANT_COUNT 5

// The variant chosen at boot (NULL while the picker is showing).
const gauge_variant_t *gauge_active_variant(void);
void gauge_set_active_variant(const gauge_variant_t *variant);

// Settings-screen buttons (EEZ action button_pressed, user data = id):
// 0 OTA, 1 Reboot, 2 Factory reset, 3 Change gauge. main registers the handler;
// it runs on the LVGL task, so it must only queue work.
typedef void (*gauge_button_handler_t)(int id);
void gauge_set_button_handler(gauge_button_handler_t handler);

// Dim the active variant's main screen and show "NO DATA" while the link is
// stale. Cheap to call every frame. Call with the LVGL lock held.
void gauge_ui_set_stale(bool stale);

#ifdef __cplusplus
}
#endif

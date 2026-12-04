// Descriptor for one gauge variant. Compiled once per variant component with
// GAUGE_VARIANT_ID=N and that variant's EEZ ui/ folder on the include path, so
// "objects", "ui_init" and the fonts below resolve to that variant's copies.
// Only g_gauge_variant_N stays global after the component's post-build step.

#include "gauge_variant.h"
#include "small_gauge.h"
#include "updateUI.h"
#include "ui.h"
#include "screens.h"
#include "fonts.h"

#ifndef GAUGE_VARIANT_ID
#error "GAUGE_VARIANT_ID must be defined"
#endif

#define STR_(x) #x
#define STR(x) STR_(x)
#define CAT_(a, b) a##b
#define CAT(a, b) CAT_(a, b)

#if GAUGE_VARIANT_ID == 1
#define VARIANT_DESC "Coolant / Oil / Fuel"
#elif GAUGE_VARIANT_ID == 2
#define VARIANT_DESC "Battery / EGT / IAT"
#elif GAUGE_VARIANT_ID == 3
#define VARIANT_DESC "Fuel press / Trans temp"
#elif GAUGE_VARIANT_ID == 4
#define VARIANT_DESC "Oil temp / Boost"
#elif GAUGE_VARIANT_ID == 5
#define VARIANT_DESC "Clock / Warnings"
#else
#error "Unknown GAUGE_VARIANT_ID"
#endif

static void variant_ui_init(void) { ui_init(); }
static lv_obj_t *variant_main_screen(void) { return objects.main; }
static lv_obj_t *variant_settings_screen(void) { return objects.settings; }

const gauge_variant_t CAT(g_gauge_variant_, GAUGE_VARIANT_ID) = {
    .id = GAUGE_VARIANT_ID,
    .name = "smallGauge" STR(GAUGE_VARIANT_ID),
    .description = VARIANT_DESC,
    .ui_init = variant_ui_init,
    .init = small_gauge_init,
    .update = small_gauge_update,
    .ui_update = gauge_ui_update,
    .main_screen = variant_main_screen,
    .settings_screen = variant_settings_screen,
    .overlay_font = &ui_font_roboto_mono_30,
};

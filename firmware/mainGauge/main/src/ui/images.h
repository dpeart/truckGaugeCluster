#ifndef EEZ_LVGL_UI_IMAGES_H
#define EEZ_LVGL_UI_IMAGES_H

#include <lvgl.h>

#ifdef __cplusplus
extern "C" {
#endif

extern const lv_img_dsc_t img_center;
extern const lv_img_dsc_t img_right;
extern const lv_img_dsc_t img_left;
extern const lv_img_dsc_t img_center_glow_ring;
extern const lv_img_dsc_t img_main_gauge_bg;
extern const lv_img_dsc_t img_high_beam;
extern const lv_img_dsc_t img_low_beam;
extern const lv_img_dsc_t img_running_lights;
extern const lv_img_dsc_t img_cruise_on;
extern const lv_img_dsc_t img_cruise_set;
extern const lv_img_dsc_t img_park_brake;

#ifndef EXT_IMG_DESC_T
#define EXT_IMG_DESC_T
typedef struct _ext_img_desc_t {
    const char *name;
    const lv_img_dsc_t *img_dsc;
} ext_img_desc_t;
#endif

extern const ext_img_desc_t images[11];

#ifdef __cplusplus
}
#endif

#endif /*EEZ_LVGL_UI_IMAGES_H*/
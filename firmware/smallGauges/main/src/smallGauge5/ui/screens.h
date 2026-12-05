#ifndef EEZ_LVGL_UI_SCREENS_H
#define EEZ_LVGL_UI_SCREENS_H

#include <lvgl.h>

#ifdef __cplusplus
extern "C" {
#endif

// Screens

enum ScreensEnum {
    _SCREEN_ID_FIRST = 1,
    SCREEN_ID_MAIN = 1,
    SCREEN_ID_SETTINGS = 2,
    _SCREEN_ID_LAST = 2
};

typedef struct _objects_t {
    lv_obj_t *main;
    lv_obj_t *settings;
    lv_obj_t *info;
    lv_obj_t *heading;
    lv_obj_t *time;
    lv_obj_t *ambient_temp;
    lv_obj_t *temp_unit;
    lv_obj_t *water_in_fuel;
    lv_obj_t *obj0;
    lv_obj_t *obj1;
    lv_obj_t *low_washer_fluid;
    lv_obj_t *obj2;
    lv_obj_t *obj3;
    lv_obj_t *low_fuel;
    lv_obj_t *obj4;
    lv_obj_t *obj5;
    lv_obj_t *engine_temp;
    lv_obj_t *obj6;
    lv_obj_t *obj7;
    lv_obj_t *low_battery;
    lv_obj_t *obj8;
    lv_obj_t *obj9;
    lv_obj_t *low_oil_pressure;
    lv_obj_t *obj10;
    lv_obj_t *obj11;
    lv_obj_t *trans_temp;
    lv_obj_t *obj12;
    lv_obj_t *obj13;
    lv_obj_t *config;
    lv_obj_t *config_button;
    lv_obj_t *main_button;
    lv_obj_t *obj14;
    lv_obj_t *ota;
    lv_obj_t *obj15;
    lv_obj_t *reboot;
    lv_obj_t *obj16;
    lv_obj_t *reset;
    lv_obj_t *obj17;
    lv_obj_t *change_gauge;
} objects_t;

extern objects_t objects;

void create_screen_main();
void tick_screen_main();

void create_screen_settings();
void tick_screen_settings();

void tick_screen_by_id(enum ScreensEnum screenId);
void tick_screen(int screen_index);

void create_screens();

#ifdef __cplusplus
}
#endif

#endif /*EEZ_LVGL_UI_SCREENS_H*/
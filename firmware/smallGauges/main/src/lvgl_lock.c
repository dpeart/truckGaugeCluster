#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "lvgl.h"

static SemaphoreHandle_t s_lvgl_mutex = NULL;

void lvgl_lock_init(void)
{
    if (s_lvgl_mutex == NULL) {
        s_lvgl_mutex = xSemaphoreCreateRecursiveMutex();
    }
}

void lvgl_lock(void)
{
    if (s_lvgl_mutex) {
        xSemaphoreTakeRecursive(s_lvgl_mutex, portMAX_DELAY);
    }
}

void lvgl_unlock(void)
{
    if (s_lvgl_mutex) {
        xSemaphoreGiveRecursive(s_lvgl_mutex);
    }
}
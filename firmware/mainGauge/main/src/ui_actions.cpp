#include "ui_actions.h"
#include <cstring>
#include "esp_log.h"
#include "lvgl.h"
#include "actions.h"
#include "screens.h"
#include "p4_modes.h"
#include "StatsModule.h"

extern StatsModule stats;

#include "esp_system.h"
#include "nvs_flash.h"
#include "esp_partition.h"
#include "esp_ota_ops.h"
#include "esp_err.h"
#include "esp_timer.h"

static const char *TAG_UI = "UI";
// Time the current screen started loading. Buttons ignore clicks for
// SCREEN_GRACE_MS afterwards (swipe animation is 300 ms) so a swipe that
// lands a finger on a button cannot trigger it.
static uint32_t screen_entered_ms = 0;
static constexpr uint32_t SCREEN_GRACE_MS = 800;

static inline uint32_t now_ms()
{
    return static_cast<uint32_t>(esp_timer_get_time() / 1000ULL);
}

// ------------------------------------------------------------
// Circular Screen Navigation Array
// Order: Main (0) <---> Stats (1) <---> Settings (2)
// ------------------------------------------------------------
static lv_obj_t **screen_list[] = {
    &objects.main,
    &objects.stats_screen,
    &objects.settings};

static const int NUM_SCREENS = sizeof(screen_list) / sizeof(screen_list[0]);

// Helper: Determine index of currently active screen
static int get_current_screen_index()
{
    lv_obj_t *act_scr = lv_scr_act();
    for (int i = 0; i < NUM_SCREENS; ++i)
    {
        if (screen_list[i] != nullptr && *screen_list[i] == act_scr)
        {
            return i;
        }
    }
    return 0; // Default to main if unknown
}

// Helper: Centralized screen switching with mode enter/exit hooks
static void load_screen_by_index(int target_index, bool is_next = true)
{
    // Circular bounds check
    if (target_index < 0)
    {
        target_index = NUM_SCREENS - 1;
    }
    else if (target_index >= NUM_SCREENS)
    {
        target_index = 0;
    }

    lv_obj_t *current_scr = lv_scr_act();
    lv_obj_t *target_scr = *screen_list[target_index];

    if (current_scr == target_scr || target_scr == nullptr)
    {
        return;
    }

    //
    // --- LEAVING CURRENT SCREEN HOOKS ---
    //
    if (current_scr == objects.stats_screen)
    {
        ESP_LOGI(TAG_UI, "Leaving STATS screen -> stopping stats module");
        stats.stop(); // Resets stats state to IDLE & deletes timer
    }
    else if (current_scr == objects.settings)
    {
        if ((current_mode == p4_mode_t::C6_OTA || current_mode == p4_mode_t::P4_OTA))
        {
            if (!ota_upload_in_progress)
            {
                ESP_LOGW(TAG_UI, "Leaving settings — OTA idle, canceling OTA mode");
                send_mode_telemetry();
            }
        }
    }

    //
    // --- ENTERING TARGET SCREEN HOOKS ---
    //
    if (target_scr == objects.stats_screen)
    {
        ESP_LOGI(TAG_UI, "Entering STATS screen -> initializing LVGL line buffers");
        // Maintain TELEMETRY system mode so C6 continues streaming GaugePacket updates
        p4_set_mode(p4_mode_t::TELEMETRY);
        stats.lvglInit();
    }

    ESP_LOGI(TAG_UI, "Loading screen index: %d", target_index);

    // Pick animation type based on swipe direction:
    // Next screen     -> LV_SCR_LOAD_ANIM_MOVE_LEFT  (Slides in from right)
    // Previous screen -> LV_SCR_LOAD_ANIM_MOVE_RIGHT (Slides in from left)
    lv_scr_load_anim_t anim = is_next ? LV_SCR_LOAD_ANIM_MOVE_LEFT
                                      : LV_SCR_LOAD_ANIM_MOVE_RIGHT;

    // Parameters: (target_scr, anim_type, time_ms, delay_ms, auto_del)
    // MUST keep auto_del = false so EEZ Studio screen objects remain in memory!
    screen_entered_ms = now_ms();
    lv_scr_load_anim(target_scr, anim, 300, 0, false);
}

// ------------------------------------------------------------
// Swipe Gesture Handler (Called automatically by EEZ Studio)
// ------------------------------------------------------------

void action_swipe_screen(lv_event_t *e)
{
    // Debounce to prevent rapid double-screen skipping
    static uint32_t last_swipe_ms = 0;
    uint32_t now_ms = static_cast<uint32_t>(esp_timer_get_time() / 1000ULL);

    // Keep debounce time slightly longer than animation speed (400ms vs 300ms anim)
    if (now_ms - last_swipe_ms < 400)
    {
        return;
    }

    lv_dir_t dir = lv_indev_get_gesture_dir(lv_indev_get_act());
    int current_idx = get_current_screen_index();

    // Swipe LEFT (finger moves right to left) -> Go Forward / Next Screen
    if (dir == LV_DIR_LEFT)
    {
        last_swipe_ms = now_ms;
        ESP_LOGI(TAG_UI, "Swipe LEFT → Moving to NEXT screen");
        load_screen_by_index(current_idx + 1, true /* is_next */);
    }
    // Swipe RIGHT (finger moves left to right) -> Go Backward / Previous Screen
    else if (dir == LV_DIR_RIGHT)
    {
        last_swipe_ms = now_ms;
        ESP_LOGI(TAG_UI, "Swipe RIGHT → Moving to PREVIOUS screen");
        load_screen_by_index(current_idx - 1, false /* is_next */);
    }
}

// ------------------------------------------------------------
// Long Press Handler (Disabled / Empty to prevent conflicts)
// ------------------------------------------------------------
void action_switch_screen(lv_event_t *e)
{
    // Left empty on purpose so long-press events generated by screens.c do nothing.
    (void)e;
}

// ------------------------------------------------------------
// Button actions
//
// Bound to LV_EVENT_CLICKED (not PRESSED). CLICKED alone is not enough:
// buttons have PRESS_LOCK, so a swipe that *starts* on a button still
// produces CLICKED on release. We therefore also drop any click whose press
// turned into a gesture, and any click during the screen-load grace period.
// ------------------------------------------------------------

static void c6_reset_confirm_cb(lv_event_t *e)
{
    lv_obj_t *mbox = lv_event_get_current_target(e);
    const char *btn = lv_msgbox_get_active_btn_text(mbox);
    if (btn != nullptr && strcmp(btn, "Reset") == 0)
    {
        ESP_LOGW(TAG_UI, "C6 Reset confirmed");
        send_mode_factory_reset();
    }
    else
    {
        ESP_LOGI(TAG_UI, "C6 Reset cancelled");
    }
    lv_msgbox_close(mbox);
}

static void show_c6_reset_confirm()
{
    static const char *btns[] = {"Reset", "Cancel", ""};
    lv_obj_t *mbox = lv_msgbox_create(nullptr, "C6 Reset",
                                      "Factory-reset the C6?\nIts saved settings will be erased.",
                                      btns, false);
    lv_obj_set_style_text_font(mbox, &lv_font_montserrat_28, LV_PART_MAIN);
    lv_obj_set_width(mbox, 520);

    // The default button row is sized for the 14 px theme font; at 28 px the
    // two labels get clipped into one ("ResetCance"). Size it for the font.
    lv_obj_t *btnm = lv_msgbox_get_btns(mbox);
    lv_obj_set_size(btnm, 460, 80);
    lv_obj_set_style_pad_column(btnm, 40, LV_PART_MAIN);
    lv_obj_set_style_bg_color(btnm, lv_color_hex(0xff3b1f), LV_PART_ITEMS); // both buttons...
    lv_btnmatrix_set_btn_ctrl(btnm, 1, LV_BTNMATRIX_CTRL_CHECKED);           // ...Cancel uses the checked colour
    lv_obj_set_style_bg_color(btnm, lv_color_hex(0x505050), LV_PART_ITEMS | LV_STATE_CHECKED);

    lv_obj_center(mbox);
    lv_obj_add_event_cb(mbox, c6_reset_confirm_cb, LV_EVENT_VALUE_CHANGED, nullptr);
}

void action_button_pressed(lv_event_t *e)
{
    int id = (int)(intptr_t)lv_event_get_user_data(e);

    lv_indev_t *indev = lv_indev_get_act();
    if (indev != nullptr && lv_indev_get_gesture_dir(indev) != LV_DIR_NONE)
    {
        ESP_LOGW(TAG_UI, "Ignoring button %d: press turned into a swipe", id);
        return;
    }
    if (now_ms() - screen_entered_ms < SCREEN_GRACE_MS)
    {
        ESP_LOGW(TAG_UI, "Ignoring button %d: within screen-load grace period", id);
        return;
    }

    ESP_LOGI(TAG_UI, "Button clicked, id=%d", id);

    switch (id)
    {
    case 0: // P4 OTA toggle
        if (current_mode == p4_mode_t::P4_OTA)
        {
            if (!ota_upload_in_progress)
            {
                ESP_LOGW(TAG_UI, "Canceling P4 OTA, returning to telemetry");
                send_mode_telemetry(); // sets TELEMETRY via p4_set_mode()
            }
            else
            {
                ESP_LOGW(TAG_UI, "P4 OTA upload active — cancel blocked");
            }
        }
        else
        {
            send_mode_p4_ota();
        }
        break;

    case 1: // P4 Reboot
        ESP_LOGI(TAG_UI, "P4 Reboot");
        esp_restart();
        break;

    case 2: // P4 factory reset (no button on the Settings screen at present)
    {
        ESP_LOGW(TAG_UI, "P4 factory reset");
        ESP_ERROR_CHECK(nvs_flash_erase());
        ESP_ERROR_CHECK(nvs_flash_init());

        const esp_partition_t *factory = esp_partition_find_first(
            ESP_PARTITION_TYPE_APP, ESP_PARTITION_SUBTYPE_APP_FACTORY, NULL);
        if (factory)
        {
            ESP_LOGI(TAG_UI, "Setting boot partition to factory: %s", factory->label);
            ESP_ERROR_CHECK(esp_ota_set_boot_partition(factory));
        }
        else
        {
            ESP_LOGE(TAG_UI, "Factory partition not found!");
        }
        esp_restart();
        break;
    }

    case 10: // C6 OTA toggle
        if (current_mode == p4_mode_t::C6_OTA)
        {
            if (!ota_upload_in_progress)
            {
                ESP_LOGW(TAG_UI, "Canceling C6 OTA, returning to telemetry");
                send_mode_telemetry();
            }
            else
            {
                ESP_LOGW(TAG_UI, "C6 OTA upload active — cancel blocked");
            }
        }
        else
        {
            send_mode_c6_ota();
        }
        break;

    case 11: // C6 Reboot
        ESP_LOGI(TAG_UI, "C6 Reboot");
        send_mode_reboot();
        break;

    case 12: // C6 factory reset — destructive, ask first
        show_c6_reset_confirm();
        break;

    case 100: // Stats START
        if (objects.stats_screen == nullptr)
        {
            ESP_LOGW(TAG_UI, "Stats START: stats_screen object missing");
            break;
        }
        p4_set_mode(p4_mode_t::TELEMETRY); // keep telemetry flowing
        stats.lvglInit();
        stats.start();
        break;

    default:
        ESP_LOGW(TAG_UI, "Unknown button ID: %d", id);
        break;
    }
}

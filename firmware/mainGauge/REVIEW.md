# mainGauge firmware review — performance, correctness, cleanup

Date: 2026-12-04 · Branch: `version2.0` · Target: ESP32-P4 (Waveshare P4-WIFI6-Touch-LCD-XC, 800×800 MIPI-DSI JD9365), LVGL 8.4, esp_lvgl_port 2.9 (local copy), EEZ Studio generated UI.

Scope: `main/main.cpp`, `main/src/*`, `main/src/ui/screens.c`, `sdkconfig`/`sdkconfig.defaults`, the Waveshare BSP display path and the local `esp_lvgl_port`.

---

## TL;DR: the five changes that matter most for frame rate

| # | Problem | Fix | Expected effect |
|---|---------|-----|-----------------|
| 1 | The 800×800 background `img_main_gauge_bg` is **`LV_IMG_CF_TRUE_COLOR_ALPHA`** (3 B/px, 1.92 MB). Every dirty pixel goes through a per-pixel alpha blend. It is drawn on top of a circle-masked meter background. | Export it as **RGB565 with no alpha** (flatten it onto black first). Make the meter background transparent. | Largest single gain: the most-drawn layer becomes a plain copy |
| 2 | **Two LVGL render loops and two tick sources.** The esp_lvgl_port task already calls `lv_timer_handler()` and ticks LVGL from an esp_timer. `main.cpp` adds a second render task and a second 1 ms tick task, so the LVGL clock runs about **2× too fast**. | Delete `lvgl_tick_task`, and drive the gauge update from an `lv_timer` inside the port task (pinned to core 1). | Smoother cadence and less lock contention. Animations run at their real speed. **The perf monitor's FPS and CPU readings become trustworthy** (they are skewed today). |
| 3 | The draw-buffer override in `main.cpp` **does nothing**: the BSP is compiled with its own macros. You are really running **one** 800×50 buffer (not 2×100 rows), so the CPU stalls on every DMA2D copy. | Call `bsp_display_start_with_config()`. Use either double internal buffers or the tear-free direct mode. Both DPI framebuffers are already allocated. | Rendering overlaps with transfer and there are fewer flush stalls |
| 4 | A vestigial **full-screen `lv_btn` (`objects.config`)** sits on top of everything. It has no event handler. The theme gives it a press colour filter and a "grow" transform, so each touch causes several full-screen redraws. *(Correction: the theme is initialised dark, so there is no shadow.)* | Delete it in EEZ Studio. | Removes the full-screen redraws on touch |
| 5 | **Needle invalidation is huge.** `lv_meter` invalidates the bounding box from the pivot to the tip. For the 800 px meter that is up to about 380×380 px for the old position plus the same for the new one, every frame the needle moves. Everything under that box is recomposited: background image, glow ring, black disc, tach meter, 80 px label. | Bake the static layers into the background. Draw the needles as small `lv_line` objects from the visible inner radius to the tip (snippet below). | Dirty area per frame drops by roughly 3–5× |

Do #2 first so the measurements are honest. Then do #1, #4, #3 and #5 one at a time, and measure after each (see "Measuring" at the end).

---

## 1. Performance (P0 / P1)

### 1.1 [P0] Background image has an alpha channel
- `main/src/ui/ui_image_main_gauge_bg.c:3245`: `.header.cf = LV_IMG_CF_TRUE_COLOR_ALPHA`, 800×800.
- `main/src/ui/screens.c:68`: it is set as `bg_img_src` on the `speed` `lv_meter`.

With this format, LVGL 8 reads 3 bytes per pixel (unaligned) and alpha-blends every pixel of every dirty region. Underneath it, the meter draws its themed background: `card` + `circle` styles, so `radius = LV_RADIUS_CIRCLE`, plus `bg_color 0xffffcf` and a border. A full-size circle forces a radius mask on every row it touches.

**Fix**
1. In GIMP, flatten `main_gauge_bg` onto the colour it will actually sit on (black). In EEZ Studio, set the bitmap's colour depth to **16 bpp / RGB565 with no alpha** (`LV_IMG_CF_TRUE_COLOR`). The file also shrinks from 1.92 MB to 1.28 MB.
2. Bake the static decorations into that same image: `img_center_glow_ring` (250×250 ARGB, `screens.c:110`), the black 200×200 disc `obj0` (radius 100, so circle-masked, `screens.c:116`), and any tick marks or numerals. Then delete those widgets. Each one is an extra composited layer inside the needle's dirty box.
3. On both meters set `bg_opa 0`, `border_width 0`, `radius 0` and `shadow_width 0`, or call `lv_obj_remove_style_all()` and then re-add only what you need. Better still, put the background on a plain `lv_img` (or the screen's `bg_img_src`) and keep the meters fully transparent.

### 1.2 [P0] Duplicate LVGL loop and double tick (`main/main.cpp:40-100, 250-268`)
`bsp_display_start()` → `lvgl_port_init(ESP_LVGL_PORT_INIT_CONFIG())` already:
- creates `taskLVGL` (priority 4, **no core affinity**), which loops on `lv_timer_handler()` (`components/espressif__esp_lvgl_port/src/lvgl8/esp_lvgl_port.c:166-186`);
- starts an esp_timer that calls `lv_tick_inc(5)` every 5 ms (`:216`).

`main.cpp` then adds:
- `lvgl_tick_task`, which calls `lv_tick_inc(1)` every tick. **LVGL time now runs about 2× real time.** The effects:
  - screen-swipe animations last about 150 ms instead of 300 ms;
  - theme transitions run twice as fast;
  - `LV_DISP_DEF_REFR_PERIOD=15` becomes about 7.5 ms real;
  - the 100 ms stats timer becomes about 50 ms;
  - **the perf monitor's FPS and CPU numbers are skewed**.
- `runLVGLTask` (priority 10, core 1), which takes the same mutex and also calls `lv_timer_handler()`. Two tasks now compete to render. The port task floats between cores and can preempt or be preempted by comms work.

**Fix**: one render loop, one tick.
```cpp
// main.cpp — replace bsp_display_start() + both custom tasks
bsp_display_cfg_t cfg = {
    .lvgl_port_cfg = {
        .task_priority   = 5,
        .task_stack      = 8192,
        .task_affinity   = 1,        // LVGL owns core 1
        .task_max_sleep_ms = 500,
        .task_stack_caps = MALLOC_CAP_INTERNAL | MALLOC_CAP_DEFAULT,
        .timer_period_ms = 2,        // tick resolution
    },
    .buffer_size   = BSP_LCD_H_RES * 64,   // see 1.3
    .double_buffer = true,
    .flags = { .buff_dma = true, .buff_spiram = false, .sw_rotate = false },
};
lv_disp_t *disp = bsp_display_start_with_config(&cfg);

// Gauge update runs *inside* the LVGL task, already holding the lock
static void gauge_timer_cb(lv_timer_t *) {
    main_cluster_update();
    gauge_ui_update(vcan::Receiver::instance().isStale(2000));
}
bsp_display_lock(0);
ui_init();
lv_timer_create(gauge_timer_cb, 16, nullptr);   // ~60 Hz data → widgets
bsp_display_unlock();
// delete lvgl_tick_task, runLVGLTask, and the while(true) idle loop (just return)
```
Pin the comms tasks to **core 0**: UART RX (`p4_uart.cpp:327`, currently unpinned), OTA (`p4_ota.cpp:233`), VCAN receiver and SlaveBoot. LVGL then has core 1 to itself.

### 1.3 [P0] Draw-buffer configuration is not what the code says (`main/main.cpp:166-186`)
The `#undef`/`#define BSP_LCD_DRAW_BUFF_SIZE` / `BSP_LCD_DRAW_BUFF_DOUBLE` in `app_main` only change the log message. `bsp_display_start()` is compiled inside the BSP using its own header values (`esp32_p4_wifi6_touch_lcd_xc.h:246-247`): **800×50 px, single buffer**. With one buffer, LVGL renders a band, starts the DMA2D copy into the DPI framebuffer and **waits**, then renders the next band. A 380 px-tall needle box needs about 8 serialised bands.

In addition, `CONFIG_BSP_LCD_DPI_BUFFER_NUMS=2` already allocates **two full 800×800 framebuffers in PSRAM (2.56 MB)**, but avoid-tear mode is off, so the second one is never used.

Pick one of these and benchmark both:
- **Option A: partial mode, double internal buffers** (snippet above). **Measured: only about 250 KB of internal DMA RAM is free before display init. 2 × 64 lines failed (BSP assert), and 2 × 40 lines (2 × 64 KB) works.** This is what is implemented now. LVGL renders band N+1 while DMA2D copies band N.
- **Option B: tear-free direct mode** (the configuration Espressif recommends for P4 DSI). Use `menuconfig → BSP → CONFIG_BSP_DISPLAY_LVGL_AVOID_TEAR=y` and `CONFIG_BSP_DISPLAY_LVGL_DIRECT_MODE=y`. LVGL renders straight into the two DPI framebuffers, with no copy and no tearing. **You must pass `.buffer_size = BSP_LCD_H_RES * BSP_LCD_V_RES`**, or `lvgl_port_add_disp_priv` rejects it ("Direct mode must using full buffer", `esp_lvgl_port_disp.c:389-392`). The trade-off: rendering writes go to PSRAM (through L2), so measure it. On this UI, with small dirty areas after fixes 1.1 and 1.5, it usually wins.

If you stay with Option A, set `CONFIG_BSP_LCD_DPI_BUFFER_NUMS=1` to get 1.28 MB of PSRAM back.

### 1.4 [P0] Full-screen invisible button on top of everything (`screens.c:168-187`)
`objects.config` is an 800×800 `lv_btn` with `bg_opa 0` and **no event callback** (nothing references it). Under the default theme (`screens.c:582` initialises it with `dark=true`, so, correcting an earlier draft, there is **no** button shadow) a button gets:
- The pressed `color_filter`, `grow` (`transform_width`, `LV_THEME_DEFAULT_GROW=y`) and 80 ms transitions. Every press and release redraws more than the full screen several times.

It also covers the indicators and labels for hit-testing.

**Fix**: delete it in EEZ Studio. If you need a tap target, use a plain `lv_obj` with `lv_obj_remove_style_all()` + `LV_OBJ_FLAG_CLICKABLE`. Also consider `CONFIG_LV_THEME_DEFAULT_GROW=n`, which removes the grow effect globally.

### 1.5 [P1] Needle dirty areas (`updateUI.cpp:115-149`, `lv_meter.c:653-680`)
For a needle, `lv_meter_set_indicator_value()` invalidates `bbox(pivot → tip)` for the old value and again for the new one. Speed needle: r ≈ 400 − 23 = 377 px. Tach needle: about 177 px. A diagonal needle therefore dirties about 140 k px per position, 280 k px per frame, which is about 45 % of the screen. All of it goes through every layer listed in 1.1.

The centre 200×200 is covered by the disc and label anyway, so draw only the **visible segment** of each needle as a tiny `lv_line` whose object box is exactly the segment's bbox:
```cpp
// One per needle. Create once on the main screen, above the bg, below the centre disc/label.
struct Needle { lv_obj_t *line; lv_point_t pts[2]; int cx, cy, r_in, r_out; };

static void needle_set(Needle &n, int32_t value, int32_t vmin, int32_t vmax,
                       int32_t start_deg, int32_t sweep_deg)
{
    int32_t ang = start_deg + (value - vmin) * sweep_deg / (vmax - vmin);
    int32_t s = lv_trigo_sin(ang), c = lv_trigo_cos(ang);           // Q15
    lv_coord_t x0 = n.cx + ((c * n.r_in)  >> LV_TRIGO_SHIFT);
    lv_coord_t y0 = n.cy + ((s * n.r_in)  >> LV_TRIGO_SHIFT);
    lv_coord_t x1 = n.cx + ((c * n.r_out) >> LV_TRIGO_SHIFT);
    lv_coord_t y1 = n.cy + ((s * n.r_out) >> LV_TRIGO_SHIFT);
    lv_coord_t ox = LV_MIN(x0, x1), oy = LV_MIN(y0, y1);
    n.pts[0] = {(lv_coord_t)(x0 - ox), (lv_coord_t)(y0 - oy)};
    n.pts[1] = {(lv_coord_t)(x1 - ox), (lv_coord_t)(y1 - oy)};
    lv_obj_set_pos(n.line, ox, oy);              // object box == segment bbox
    lv_line_set_points(n.line, n.pts, 2);        // invalidates old + new box only
}
// speed: needle_set(speedNeedle, v, 0, 1400, 130, 280);  r_in≈205 (outside the tach), r_out≈377
```
Style it with `line_width 3`, `line_rounded false`, colour `0xff7a00`, and remove the meter needles. Together with 1.1 this is the biggest change to how the gauges render. Reconsider whether you still need the `lv_meter` objects at all: if the ticks are in the background image, they draw nothing useful.

Related:
- `updateUI.cpp:196-205`: the smoothing is per call (`LERP 0.15`), so needle speed depends on frame rate. Make it time-based: `alpha = 1 - expf(-dt / tau)`. Also skip `lv_*` calls when the integer value has not changed. That already happens for the needles, but the digital label is re-`snprintf`'d every frame. That is cheap, but harmless to fix.
- Consider dropping the needle resolution. 1400 steps over 280° means 0.2° per step, so the needle "moves" (and invalidates) on sub-pixel changes. About 0.5° per step looks identical and settles sooner.

### 1.6 [P1] Images zoomed at draw time (`screens.c:132,142,153`)
`left`/`right` use `lv_img_set_zoom(364)` (1.42×) and `high_beam` uses `zoom 135` (0.53×). All of them are ARGB. Transformed images in LVGL 8 software rendering go through the slow transform path on every redraw: each blink, and each time a needle box overlaps them. Export them at their final pixel size and leave zoom at 256. `high_beam` is 100×100 ARGB (30 KB) but displayed at about 53×53.

### 1.7 [P1] Perf monitor placed in the middle of the gauge
`CONFIG_LV_PERF_MONITOR_ALIGN_CENTER=y` puts the FPS label over the digital speed, the glow ring and the disc. It forces that stack to redraw every 300 ms and skews what you are measuring. Move it to a corner (`BOTTOM_RIGHT`) while tuning, and disable it for release.

### 1.8 [P2] Smaller config wins
- `CONFIG_LV_COLOR_SCREEN_TRANSP=y`: not needed for an opaque full-screen UI. Try disabling it.
- Remove the 19 `CONFIG_LV_FONT_MONTSERRAT_*` fonts and the 4 `CONFIG_LV_USE_DEMO_*` demos (`sdkconfig.defaults`, and `#include "lv_demos.h"` in `main.cpp:12`). This is flash and boot time, not FPS.
- The EEZ fonts are 8 bpp (`ui_font_*.c`, `.bpp = 8`). 4 bpp is visually indistinguishable at 30–80 px and halves glyph reads and font flash.
- `CONFIG_LV_USE_FONT_COMPRESSED=y` is unused (all fonts have `bitmap_format = 0`). Turn it off.
- `CONFIG_COMPILER_OPTIMIZATION_PERF=y` is good. Also confirm `CONFIG_LV_ATTRIBUTE_FAST_MEM_USE_IRAM=y` (already set).
- `sdkconfig.defaults` line `CONFIG_BSP_LCD_TYPE_800_800_3_4_INCH-y` has a typo (`-` should be `=`), so it is silently ignored. `sdkconfig` happens to have it set already, but a clean build from defaults would not.

### 1.9 [P1] Dead PSRAM copy of the background (`main/main.cpp:196-232`)
- `optimized_bg_desc` is never handed to any widget. The code copies 1.28 MB and then discards it.
- The size is wrong: the image is 800×800×**3** = 1.92 MB, not ×2.
- It is pointless with `CONFIG_SPIRAM_XIP_FROM_PSRAM=y` + `CONFIG_SPIRAM_RODATA=y`: const data already runs from PSRAM.

Delete the block. That saves 1.28 MB of PSRAM and boot time.

### 1.10 [Strategic] LVGL 9
You already have `firmware/mainGaugeLVGL9*` started. On the P4, LVGL 9 + esp_lvgl_port gets you:
- the SIMD (PIE) blend routines in this port (`esp_lvgl_port_lv_blend.h`, LVGL 9 only);
- a cleaner draw-unit/layer model;
- PPA/2D-DMA hooks.

Once fixes 1.1–1.5 are in, measure again. If you are still short of the target, the migration is the next big lever. EEZ Studio can regenerate for v9.

---

## 2. Correctness and robustness

### 2.1 [P0 · safety] Destructive settings buttons fire on `PRESSED`, and the guard is dead
- `screens.c:223,245,267,289,311,451` bind `action_button_pressed` to **`LV_EVENT_PRESSED`**. Touching "P4 Reset" (NVS erase + boot factory), "P4 Reboot" or "C6 Reset" fires immediately, **including when a swipe gesture starts on that button**.
- The guard `now_ms - settings_entered_ms < 500` (`ui_actions.cpp:171` etc.) never works: `settings_entered_ms` (`ui_actions.cpp:19`) is **never assigned** after boot, so it stays 0.

Fix:
- Bind to `LV_EVENT_CLICKED` (or `LV_EVENT_LONG_PRESSED` for reset and reboot).
- Set `settings_entered_ms` in `load_screen_by_index()` when the target is `objects.settings` or `objects.stats_screen`.
- Add a confirm step (an `lv_msgbox`) for the factory reset.

### 2.2 [P0] `uart_send_frame()` is not thread-safe (`p4_uart.cpp:36-74`)
It is called from at least four tasks:
- the UART RX task (PONG/NACK)
- the OTA task (ACK/NACK)
- the LVGL task (settings buttons → `send_mode_*`)
- `slave_boot_task` (GPIO triggers)

Each frame is written as three separate `uart_write_bytes()` calls, so frames from two tasks can interleave on the wire and corrupt each other. It also `malloc`s and `free`s `7 + len` bytes on every send just to compute an XOR.

Fix: protect it with a mutex (or one TX queue/task), compute the CRC incrementally over the header and payload, and build the frame in one static buffer for a single write.
```cpp
static SemaphoreHandle_t s_tx_mtx = xSemaphoreCreateMutex(); // create in start_uart_rx_task
uint8_t crc = calc_crc(header, 7) ^ calc_crc(payload, len);
xSemaphoreTake(s_tx_mtx, portMAX_DELAY);
uart_write_bytes(UART_PORT, header, 7); if (len) uart_write_bytes(UART_PORT, payload, len);
uart_write_bytes(UART_PORT, &crc, 1);
xSemaphoreGive(s_tx_mtx);
```

### 2.3 [P1] Shared flags without atomics
`ota_upload_in_progress` (a plain `bool`) and `current_mode` (`volatile` enum) are written from the UART RX task, the LVGL task and the SlaveBoot task, and read everywhere. `ui_actions.cpp:185,268` write `current_mode` directly, which bypasses `p4_set_mode()`. Make both `std::atomic<>` and route every mode change through `p4_set_mode()`.

### 2.4 [P1] OTA error paths leave state wedged (`p4_ota.cpp`)
- `p4_ota_finalize()` (`:82-106`): if `esp_ota_end` or `set_boot_partition` fails, `ota_active` stays `true` and the handle is never aborted. Nothing tells the C6 or the UI. Call `esp_ota_abort()`, clear the flags, and send `CMD_NACK`.
- `OTA_EVENT_BEGIN` (`:119-158`): a second BEGIN while `ota_active` leaks the first handle. Abort the old session first.
- `p4_ota_begin()` and `p4_ota_write()` are unused legacy paths with different semantics. Delete them.
- **No rollback protection**: `CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE` is not set, and nothing calls `esp_ota_mark_app_valid_cancel_rollback()`. A bad OTA image bricks the cluster until it is reflashed over USB. The small gauges already have this (commit `cd04209`). Port the same pattern: enable rollback and mark the app valid once LVGL has rendered its first frame.
- `ota_event_t` carries a 4 KB `data[]` even for BEGIN/FINALIZE. Each `xQueueSend` copies 4 KB. That is acceptable at 3 slots, but `static ota_event_t begin_evt` inside `handle_command` and `static ota_event_t evt` in `p4_ota_queue_chunk` are shared static buffers. They are safe only because one task calls them, so add a comment saying so.

### 2.5 [P1] UART RX parser
- `p4_uart.cpp:213`: the sync search reads **one byte per `uart_read_bytes()` call**. Each call takes the ring-buffer lock and may context-switch. Read into a 256 B block and scan for the magic in memory.
- There are about 6 `ESP_LOGI` calls per received frame (`:221-297`). They are disabled at runtime by `esp_log_level_set`, but each call still does a tag-level lookup. Use `ESP_LOGD`/`ESP_LOGV` with `LOG_LOCAL_LEVEL`, or delete them.
- The XOR "CRC" misses swapped and double-bit errors. A CRC-8 or CRC-16 (`esp_rom_crc16_le`) costs almost nothing. Change it on the C6 side too.
- `handle_ack(const uint8_t*, uint8_t len)` (`p4_modes.h:77`) is called with a `uint16_t` length. A 256-byte ACK truncates to `len = 0`.

### 2.6 [P1] Stale-data handling is unused
`gauge_ui_update(bool is_stale)` immediately does `(void)is_stale` (`updateUI.cpp:213`). If the C6 or VCAN link dies, the needles freeze at the last value and look valid, which is misleading on a speedometer. Drop the needles to 0 and dim them, or show a "NO DATA" state, when stale.

### 2.7 [P2] Stats module accuracy
- `get_current_speed_mph()` returns an **integer** mph (`updateUI.cpp:15,36`), so the quarter-mile distance integration and the 0–60 trigger quantise to 1 mph. Keep the raw speed as a float, or use the PGN's native resolution if it has more.
- The stats timer period comes from the doubled LVGL tick (see 1.2). `dt` itself uses `esp_timer` and is correct, but the sample rate is about 2× what you intended, so `MAX_RUN_SAMPLES` covers about 50 s, not about 100 s.

### 2.8 [P2] Startup
- `nvs_flash_init()` is never called at boot, only inside the reset handler. Call it early in `app_main` if anything ever uses NVS (for example a future "Gauge" selection like the small gauges have).
- `app_main` ends in `while(true) vTaskDelay(10)`. Just return. That frees the 10 KB main stack.

---

## 3. Build and maintainability

- **Case-sensitive paths** that work only on Windows:
  - `main/CMakeLists.txt:3`: `"./src/slaveBootHandler.cpp"`, but the file is `SlaveBootHandler.cpp`.
  - `p4_modes.cpp:8`: `#include "lvgl.h "` has a trailing space.

  Both break a Linux or CI build.
- `add_compile_options(-Wno-format)` (`CMakeLists.txt:10`) hides real `printf` bugs (`%u` vs `uint32_t`, `%ld`). Remove it and fix the warnings with `PRIu32` and similar.
- `main/lv_conf.h` is ignored (`CONFIG_LV_CONF_SKIP=y`) and claims `LV_COLOR_DEPTH 32`. Delete it so nobody "tunes" it.
- Delete the stale and duplicate files: `main/src/ui_actions.c` (old, not compiled), `updateUI copy.cpp/.h`, `main._rgbtestcpp`, `sdkconfig copy`, `sdkconfig.bak`, `sdkconfig.old` and `StatsModule::updateAxisScaling()` (empty). Also delete the commented-out GaugePacket and ESP-NOW code in `main.cpp`.
- `ui_actions.cpp:158-353`: the 500 ms guard block is copy-pasted 8 times (once twice in the same case). Hoist it to the top of `action_button_pressed()`.
- `esp_log_level_set("*", ESP_LOG_NONE)` at runtime still compiles in every log string. For release, set `CONFIG_LOG_DEFAULT_LEVEL` and `CONFIG_LOG_MAXIMUM_LEVEL` to WARN in menuconfig to shrink flash and remove the call overhead.
- `idf_component.yml` pulls in `esp_codec_dev`, `esp-file-iterator` and transitively the audio player, MP3 decoder and Wi-Fi remote, none of which are used. Trim it if the BSP allows (`BSP_CONFIG_NO_GRAPHIC_LIB` aside).

---

## 4. Measuring (do this before and after each change)

1. After fixing the tick (1.2), move the perf monitor to a corner and record FPS and CPU with the needles sweeping. Use a test mode that animates speed and RPM 0 → max → 0 continuously, so the numbers are repeatable without the truck.
2. Add a refresh monitor to see the dirty area and the render time per frame:
   ```c
   static void monitor_cb(lv_disp_drv_t *drv, uint32_t time_ms, uint32_t px)
   { ESP_LOGI("REFR", "%lu ms, %lu px", time_ms, px); }
   // after bsp_display_start*: lv_disp_get_default()->driver->monitor_cb = monitor_cb;
   ```
   Expect `px` to fall sharply after 1.1 + 1.5, and `ms per px` to fall after 1.1 + 1.4.
3. Check `heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA)` before choosing a buffer size for Option A.

## 5. Suggested order of work

1. Fix the tick and the single render loop (1.2), and move the perf monitor. **Baseline.**
2. Remove the full-screen button and switch the theme (1.4). Measure.
3. Make the background RGB565 without alpha, bake in the static layers, and make the meters transparent (1.1). Measure.
4. Set the buffers explicitly: try Option B, fall back to Option A (1.3). Measure.
5. Replace the needles with `lv_line` segments (1.5) and pre-size the icons (1.6). Measure.
6. Safety and correctness: 2.1 and 2.2 now (they are small), then 2.3, 2.4, 2.6.
7. Cleanup (section 3).

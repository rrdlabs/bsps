# Display, touch, and AOD

## Display initialization

The default graphics path initializes the SH8601 panel, FT3168/FT5x06 touch
input, and LVGL port:

```c
lv_display_t *display = bsp_display_start();
if (display == NULL) {
    /* Handle initialization failure. */
}
ESP_ERROR_CHECK(bsp_display_backlight_on());
```

`bsp_display_start_with_config()` accepts a `bsp_display_cfg_t` if the default
LVGL port or draw-buffer configuration needs adjustment. The default is the
recommended starting point for the Waveshare panel.

For applications that do not use LVGL, `bsp_display_new()` creates the
`esp_lcd` panel and IO handles. The raw-panel path does not automatically turn
the panel display or brightness on. Follow the function contract in
[`display.h`](../include/bsp/display.h), and use ESP-IDF panel APIs to manage
the handles you create.

Brightness uses SH8601 command `0x51`, not a PWM backlight. Initialize the
brightness path as part of panel creation, then use
`bsp_display_brightness_set(percent)` with a value from 0 to 100. Display
on/off and panel sleep are separate operations:

- `bsp_display_set_enabled()` sends display-on/display-off state.
- `bsp_display_enter_sleep()` sends display-off and sleep-in.
- `bsp_display_exit_sleep()` wakes and reinitializes the sleeping panel.

Do not treat brightness zero as equivalent to panel sleep.

`bsp_display_get_status()` returns the BSP-tracked initialized/enabled/sleeping
state, brightness, pixel-shift status, and rotation. Brightness is `-1` until
set through the BSP. The snapshot reports calls made through BSP APIs; direct
panel commands made by the application are not observable by the status API.

## LVGL thread safety

LVGL is not thread-safe. Any application task or callback that calls LVGL
outside the LVGL task must take the BSP mutex:

```c
if (bsp_display_lock(0)) {
    lv_label_set_text(label, "Updated");
    bsp_display_unlock();
}
```

The timeout is in milliseconds; zero waits indefinitely. Pair every successful
lock with exactly one unlock. In particular:

- Create, modify, move, or delete LVGL objects while holding the lock.
- `bsp_display_aod_enable()` and `bsp_display_aod_disable()` require the lock.
- `bsp_power_set_mode()` manages the display lock internally; **do not** call
  it while already holding the display lock.
- Do not block on power transitions while holding the LVGL lock.

## RGB565 and DMA notes

The panel transfer path expects byte ordering consistent with big-endian
RGB565. This BSP configures LVGL 9 with `LV_COLOR_FORMAT_RGB565_SWAPPED` and
disables the port's additional byte swap so the data is swapped exactly once.
Enabling another LVGL 16-bit swap option can produce incorrect colors.

The default draw buffer is DMA-capable internal memory and deliberately small.
`BSP_LCD_RGB_BOUNCE_BUFFER_HEIGHT` defaults to 8 rows. Increasing this
increases internal DMA memory use; large PSRAM draw buffers may introduce
copying and are not the default validated path. Adjust buffer configuration
only after checking the memory budget and panel behavior.

## Select AOD content

AOD content is app-owned. Put the items that should remain visible beneath a
dedicated LVGL container, then pass that container to
`bsp_power_set_mode(BSP_PWR_AOD, container)`:

```c
lv_obj_t *aod_root;

if (bsp_display_lock(0)) {
    aod_root = lv_obj_create(lv_screen_active());
    lv_obj_set_size(aod_root, 240, 100);
    lv_obj_align(aod_root, LV_ALIGN_CENTER, 0, 0);

    lv_obj_t *clock = lv_label_create(aod_root);
    lv_label_set_text(clock, "12:34");
    lv_obj_center(clock);
    bsp_display_unlock();
}

ESP_ERROR_CHECK(bsp_power_set_mode(BSP_PWR_AOD, aod_root));
```

Use the LVGL 8 screen accessor instead of `lv_screen_active()` when compiling
against LVGL 8. The app decides which widgets to show, their style, and how
often their text changes. AOD mode applies the configured low brightness,
audio power save, rail profile, and pixel-shift timer.

The shift timer moves the container through nine offsets, each coordinate in
`{-2, 0, +2}` pixels, returning to its original position after the sequence.
It advances once per minute. Leave at least a two-pixel safe margin around
important content to avoid clipping. The container must remain valid while
AOD is active and must not be managed by a layout that overwrites its position.
Before removing or replacing it, leave AOD (for example by switching to ACTIVE)
or explicitly call `bsp_display_aod_disable()` while holding the lock.

The standalone `bsp_display_aod_enable()` API only starts pixel shifting; it
does not lower brightness or change PMU rails. Use the power-mode API when the
whole system should enter AOD.

## Touch behavior

`bsp_display_get_input_dev()` returns the LVGL input device initialized with
the display path, or `NULL` when it is unavailable. The touch controller is
shared on I2C and uses GPIO21 as its interrupt input. In SLEEP the controller
rail is disabled, so touch does not wake the device; GPIO0 is used instead.

If managing touch separately, `bsp_touch_new()` creates an `esp_lcd_touch`
handle. Refer to [`touch.h`](../include/bsp/touch.h) for its configuration and
lifecycle contract.

The default LVGL input path supports ordinary LVGL gestures. Register a gesture
event on the screen or an app-owned object; the callback runs in the LVGL task:

```c
static void gesture_cb(lv_event_t *event)
{
    (void)event;
#if LVGL_VERSION_MAJOR >= 9
    lv_indev_t *indev = lv_indev_active();
#else
    lv_indev_t *indev = lv_indev_get_act();
#endif
    if (indev != NULL) {
        lv_dir_t direction = lv_indev_get_gesture_dir(indev);
        /* Apply app-specific navigation for direction. */
    }
}

lv_obj_add_event_cb(screen, gesture_cb, LV_EVENT_GESTURE, NULL);
```

Gesture processing is an awake UI feature. It does not configure a low-power
gesture wake path, and the touch controller is unpowered during `BSP_PWR_SLEEP`.

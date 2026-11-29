/*
 * hello_amoled — minimal bring-up example for the
 * Waveshare ESP32-S3-Touch-AMOLED-1.8 (V1) BSP.
 *
 * It initialises the SH8601 panel + FT3168 touch + LVGL, paints a screen and
 * shows live touch coordinates, proving the full display/touch path works.
 */
#include <stdint.h>

#include "bsp_api.h"

#include "esp_log.h"
#include "lvgl.h"

static const char *TAG = "hello_amoled";

static const bsp_api_t *s_bsp;
static lv_obj_t *s_touch_label;
static lv_obj_t *s_gesture_label;

static void gesture_event_cb(lv_event_t *event)
{
    (void)event;
#if LVGL_VERSION_MAJOR >= 9
    lv_indev_t *indev = lv_indev_active();
#else
    lv_indev_t *indev = lv_indev_get_act();
#endif
    if (indev == NULL) {
        return;
    }

    switch (lv_indev_get_gesture_dir(indev)) {
    case LV_DIR_LEFT:
        lv_label_set_text(s_gesture_label, "swipe: left");
        break;
    case LV_DIR_RIGHT:
        lv_label_set_text(s_gesture_label, "swipe: right");
        break;
    case LV_DIR_TOP:
        lv_label_set_text(s_gesture_label, "swipe: up");
        break;
    case LV_DIR_BOTTOM:
        lv_label_set_text(s_gesture_label, "swipe: down");
        break;
    default:
        lv_label_set_text(s_gesture_label, "swipe: unknown");
        break;
    }
}

static void touch_label_update(lv_timer_t *timer)
{
    (void)timer;
    lv_indev_t *indev = s_bsp->display.get_input_dev();
    if (indev == NULL) {
        return;
    }

    lv_point_t point;
    lv_indev_get_point(indev, &point);
    lv_label_set_text_fmt(s_touch_label, "x=%ld  y=%ld", (long)point.x, (long)point.y);
}

void app_main(void)
{
    ESP_LOGI(TAG, "Starting AMOLED BSP demo");

    s_bsp = bsp_api_get();
    esp_err_t init_result = s_bsp->init();
    if (init_result != ESP_OK) {
        ESP_LOGE(TAG, "BSP initialization failed: %s", esp_err_to_name(init_result));
        return;
    }
    ESP_ERROR_CHECK(s_bsp->display.backlight_on());

    bsp_board_revision_t revision = BSP_BOARD_REV_UNKNOWN;
    if (s_bsp->get_board_rev(&revision) == ESP_OK) {
        ESP_LOGI(TAG, "Detected board revision: %u", (unsigned)revision);
    }

    bsp_telemetry_t telemetry;
    if (s_bsp->telemetry.get(&telemetry) == ESP_OK) {
        ESP_LOGI(TAG, "Battery %u%% (%u mV), Wi-Fi=%s, IMU=%s, RTC=%s",
                 telemetry.batt_percent, telemetry.batt_mv,
                 telemetry.wifi_connected ? "connected" : "disconnected",
                 telemetry.imu_valid ? "valid" : "unavailable",
                 telemetry.rtc_valid ? "valid" : "unavailable");
    }

    if (!s_bsp->display.lock(0)) {
        ESP_LOGE(TAG, "Could not acquire display lock");
        return;
    }

#if LVGL_VERSION_MAJOR >= 9
    lv_obj_t *scr = lv_screen_active();
#else
    lv_obj_t *scr = lv_scr_act();
#endif

    /* Dark background matching the AMOLED. */
    lv_obj_set_style_bg_color(scr, lv_color_hex(0x05070d), 0);
    lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);

    lv_obj_t *title = lv_label_create(scr);
    lv_label_set_text(title, "Waveshare 1.8\" AMOLED");
    lv_obj_set_style_text_color(title, lv_color_hex(0x7cf7d4), 0);
    lv_obj_align(title, LV_ALIGN_TOP_MID, 0, 40);

    lv_obj_t *subtitle = lv_label_create(scr);
    lv_label_set_text_fmt(subtitle, "%dx%d  SH8601  FT3168",
                          (int)BSP_LCD_H_RES, (int)BSP_LCD_V_RES);
    lv_obj_set_style_text_color(subtitle, lv_color_hex(0x9aa4b2), 0);
    lv_obj_align(subtitle, LV_ALIGN_TOP_MID, 0, 80);

    s_touch_label = lv_label_create(scr);
    lv_label_set_text(s_touch_label, "touch the screen");
    lv_obj_set_style_text_color(s_touch_label, lv_color_hex(0xffffff), 0);
    lv_obj_align(s_touch_label, LV_ALIGN_CENTER, 0, 0);

    s_gesture_label = lv_label_create(scr);
    lv_label_set_text(s_gesture_label, "swipe to test gestures");
    lv_obj_set_style_text_color(s_gesture_label, lv_color_hex(0xffcc66), 0);
    lv_obj_align(s_gesture_label, LV_ALIGN_BOTTOM_MID, 0, -40);
    lv_obj_add_event_cb(scr, gesture_event_cb, LV_EVENT_GESTURE, NULL);

    s_bsp->display.unlock();

    lv_timer_create(touch_label_update, 80, NULL);

    ESP_LOGI(TAG, "Demo running");
}

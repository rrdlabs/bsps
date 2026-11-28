/*
 * hello_amoled — minimal bring-up example for the
 * Waveshare ESP32-S3-Touch-AMOLED-1.8 (V1) BSP.
 *
 * It initialises the SH8601 panel + FT3168 touch + LVGL, paints a screen and
 * shows live touch coordinates, proving the full display/touch path works.
 */
#include "bsp/esp-bsp.h"

#include "esp_log.h"
#include "lvgl.h"

static const char *TAG = "hello_amoled";

static lv_obj_t *s_touch_label;

static void touch_label_update(lv_timer_t *timer)
{
    (void)timer;
    lv_indev_t *indev = bsp_display_get_input_dev();
    if (indev == NULL) {
        return;
    }

    lv_point_t point;
    lv_indev_get_point(indev, &point);
    lv_label_set_text_fmt(s_touch_label, "x=%d  y=%d", point.x, point.y);
}

void app_main(void)
{
    ESP_LOGI(TAG, "Starting AMOLED BSP demo");

    /* Display, touch and the LVGL port. Safe to call before mounting storage. */
    lv_display_t *disp = bsp_display_start();
    if (disp == NULL) {
        ESP_LOGE(TAG, "bsp_display_start failed");
        return;
    }
    bsp_display_backlight_on();

    bsp_display_lock(0);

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
    lv_label_set_text_fmt(subtitle, "%dx%d  SH8601  FT3168", BSP_LCD_H_RES, BSP_LCD_V_RES);
    lv_obj_set_style_text_color(subtitle, lv_color_hex(0x9aa4b2), 0);
    lv_obj_align(subtitle, LV_ALIGN_TOP_MID, 0, 80);

    s_touch_label = lv_label_create(scr);
    lv_label_set_text(s_touch_label, "touch the screen");
    lv_obj_set_style_text_color(s_touch_label, lv_color_hex(0xffffff), 0);
    lv_obj_align(s_touch_label, LV_ALIGN_CENTER, 0, 0);

    bsp_display_unlock();

    lv_timer_create(touch_label_update, 80, NULL);

    ESP_LOGI(TAG, "Demo running");
}

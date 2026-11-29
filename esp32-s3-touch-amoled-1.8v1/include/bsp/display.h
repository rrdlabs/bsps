#pragma once

#include <stdbool.h>

#include "esp_lcd_types.h"

#ifdef __cplusplus
extern "C" {
#endif

/* LCD color formats */
#define ESP_LCD_COLOR_FORMAT_RGB565    (1)
#define ESP_LCD_COLOR_FORMAT_RGB888    (2)

/* LCD display color format */
#define BSP_LCD_COLOR_FORMAT        (ESP_LCD_COLOR_FORMAT_RGB565)
/* LCD display color bytes endianess */
#define BSP_LCD_BIGENDIAN           (0)
/* LCD display color bits */
#define BSP_LCD_BITS_PER_PIXEL      (16)
/* LCD display color space */
#define BSP_LCD_COLOR_SPACE         (ESP_LCD_COLOR_SPACE_RGB)
/* LCD display definition */
#define BSP_LCD_H_RES               (368)
#define BSP_LCD_V_RES               (448)

/**
 * @brief BSP display configuration structure
 */
typedef struct {
    int max_transfer_sz;    /*!< Maximum transfer size, in bytes. */
} bsp_display_config_t;

typedef struct {
    bool initialized;
    bool enabled;
    bool sleeping;
    bool aod_shift_enabled;
    int brightness_percent; /*!< -1 until brightness is set */
    uint8_t rotation; /*!< LVGL rotation enum value (0-3) */
} bsp_display_status_t;

/**
 * @brief Create new display panel
 *
 * For maximum flexibility, this function performs only reset and initialization
 * of the display. You must turn on the display explicitly by calling
 * esp_lcd_panel_disp_on_off(). The display's backlight is not turned on either.
 * You can use bsp_display_backlight_on/off(), bsp_display_brightness_set()
 * (on supported boards) or implement your own backlight control.
 *
 * If you want to free resources allocated by this function, you can use esp_lcd
 * API, ie.:
 *
 * \code{.c}
 * esp_lcd_panel_del(panel);
 * esp_lcd_panel_io_del(io);
 * spi_bus_free(spi_num_from_configuration);
 * \endcode
 *
 * @param[in]  config    display configuration
 * @param[out] ret_panel esp_lcd panel handle
 * @param[out] ret_io    esp_lcd IO handle
 * @return
 *      - ESP_OK         On success
 *      - Else           esp_lcd failure
 */
esp_err_t bsp_display_new(const bsp_display_config_t *config, esp_lcd_panel_handle_t *ret_panel, esp_lcd_panel_io_handle_t *ret_io);

/**
 * @brief Initialize display's brightness
 *
 * Brightness is controlled with the SH8601 0x51 command (not a PWM backlight).
 *
 * @return
 *      - ESP_OK                On success
 *      - ESP_ERR_INVALID_ARG   Parameter error
 */
esp_err_t bsp_display_brightness_init(void);

/**
 * @brief Set display's brightness
 *
 * Brightness is controlled with the SH8601 0x51 command.
 * Brightness must be already initialized by calling bsp_display_brightness_init()
 * or bsp_display_new().
 *
 * @param[in] brightness_percent Brightness in [%]
 * @return
 *      - ESP_OK                On success
 *      - ESP_ERR_INVALID_ARG   Parameter error
 */
esp_err_t bsp_display_brightness_set(int brightness_percent);

/**
 * @brief Read the BSP-tracked state of the default display
 *
 * The brightness is -1 until set, and rotation reflects calls to
 * bsp_display_rotate() for the BSP's default LVGL display.
 *
 * @param[out] status Destination structure
 * @return ESP_OK on success, ESP_ERR_INVALID_ARG for NULL
 */
esp_err_t bsp_display_get_status(bsp_display_status_t *status);

/**
 * @brief Send display-on or display-off to the initialized panel
 *
 * This controls the panel's display state; use bsp_display_brightness_set()
 * separately to control its brightness.
 *
 * @param enabled true to send display-on, false to send display-off
 * @return ESP_OK on success, otherwise an esp_lcd error
 */
esp_err_t bsp_display_set_enabled(bool enabled);

/**
 * @brief Put the initialized panel into sleep-in mode
 *
 * Turns the display off and sends the SH8601 sleep-in command.
 *
 * @return ESP_OK on success, otherwise an esp_lcd error
 */
esp_err_t bsp_display_enter_sleep(void);

/**
 * @brief Wake and reinitialize a panel previously put into sleep-in mode
 *
 * @return ESP_OK on success, otherwise an esp_lcd error
 */
esp_err_t bsp_display_exit_sleep(void);

/**
 * @brief Turn on display backlight
 *
 * Brightness is controlled with the SH8601 0x51 command.
 * Brightness must be already initialized by calling bsp_display_brightness_init()
 * or bsp_display_new().
 *
 * @return
 *      - ESP_OK                On success
 *      - ESP_ERR_INVALID_ARG   Parameter error
 */
esp_err_t bsp_display_backlight_on(void);

/**
 * @brief Turn off display backlight
 *
 * Brightness is controlled with the SH8601 0x51 command.
 * Brightness must be already initialized by calling bsp_display_brightness_init()
 * or bsp_display_new().
 *
 * @return
 *      - ESP_OK                On success
 *      - ESP_ERR_INVALID_ARG   Parameter error
 */
esp_err_t bsp_display_backlight_off(void);

#ifdef __cplusplus
}
#endif

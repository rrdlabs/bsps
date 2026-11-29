#pragma once

#include "bsp/console.h"
#include "bsp/esp32_s3_touch_amoled_1_8.h"
#include "bsp/power.h"
#include "bsp/settings.h"
#include "bsp/sensors.h"
#include "bsp/telemetry.h"
#include "bsp/wifi.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Initialize the BSP power/I2C layer, settings store, LVGL display and
 * telemetry service. SD mounting, Wi-Fi startup and the serial console remain
 * opt-in because their availability and ownership are application-specific.
 */
esp_err_t bsp_board_init(void);

#ifdef __cplusplus
}
#endif

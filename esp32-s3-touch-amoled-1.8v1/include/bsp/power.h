#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"
#include "lvgl.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    BSP_PWR_ACTIVE,
    BSP_PWR_AOD,
    BSP_PWR_SLEEP,
    BSP_PWR_OFF,
} bsp_power_mode_t;

typedef struct {
    uint8_t battery_percent; /*!< User-facing percent; remapped when battery saver is enabled */
    uint16_t battery_mv;
    uint16_t vbus_mv;
    uint16_t system_mv;
    bool vbus_connected;
    bool charging;
    uint8_t charge_state;
    uint8_t battery_percent_raw; /*!< AXP2101 percentage before any user-facing remapping */
} bsp_power_telemetry_t;

typedef enum {
    BSP_POWER_BUTTON_NONE,
    BSP_POWER_BUTTON_SHORT_PRESS,
    BSP_POWER_BUTTON_LONG_PRESS,
} bsp_power_button_event_t;

typedef enum {
    BSP_POWER_WAKE_NONE,
    BSP_POWER_WAKE_BUTTON,
    BSP_POWER_WAKE_LOW_BATTERY,
} bsp_power_wake_reason_t;

typedef struct {
    bsp_power_wake_reason_t reason;
    bool battery_sample_valid;
    uint8_t battery_percent;
    bool battery_monitor_error;
} bsp_power_wake_info_t;

/**
 * @brief Application hook invoked when runtime battery monitoring requests shutdown
 *
 * Called synchronously from the battery-monitor task when battery charge is at
 * or below CONFIG_BSP_POWER_LOW_BATTERY_THRESHOLD and the PMU is not charging
 * or connected to VBUS. The application should warn the user and synchronously
 * flush/commit important writes before returning. At the default 10% shutdown
 * reserve, telemetry.battery_percent is set to the user-facing 5% warning
 * value; battery_percent_raw retains the actual AXP2101 reading. The BSP
 * proceeds with power off after the callback returns even if it reports an
 * error.
 *
 * Do not call bsp_power_set_mode() from this callback.
 *
 * @param telemetry Fresh PMU telemetry that triggered the callback
 * @param user_ctx Application context passed to bsp_power_battery_monitor_start()
 * @return ESP_OK if preparation succeeded, otherwise an application error
 */
typedef esp_err_t (*bsp_power_shutdown_prepare_cb_t)(
    const bsp_power_telemetry_t *telemetry, void *user_ctx);

/**
 * @brief Initialize the AXP2101 interface and enable its short/long press IRQs
 *
 * @return ESP_OK on success, or an I2C error
 */
esp_err_t bsp_power_init(void);

/**
 * @brief Start runtime low-battery monitoring and forced shutdown
 *
 * Samples the AXP2101 immediately and then every
 * CONFIG_BSP_POWER_BATTERY_MONITOR_INTERVAL_SECONDS (more frequently near the
 * charge cap when battery saver is enabled). At or below
 * CONFIG_BSP_POWER_LOW_BATTERY_THRESHOLD, when not charging and VBUS is
 * disconnected, invokes prepare_cb and then requests BSP_PWR_OFF. The callback
 * runs in the monitor task and may block while the application flushes data.
 * The BSP logs a callback error but still proceeds with power off.
 *
 * When CONFIG_BSP_POWER_BATTERY_SAVER is enabled, this task also pauses AXP2101
 * charging at 85% actual charge and resumes it at or below 80%. Reported
 * telemetry maps actual 0-85% to user-facing 0-100%; the raw PMU percentage
 * remains available in battery_percent_raw.
 *
 * This service is opt-in and may be started only once per boot. It continues
 * until shutdown; applications should call it after initializing their
 * storage/UI and registering all state needed by prepare_cb.
 *
 * @param prepare_cb Application warning and synchronous flush callback
 * @param user_ctx Application context passed to prepare_cb
 * @return ESP_OK on success, ESP_ERR_INVALID_ARG for NULL, ESP_ERR_INVALID_STATE
 *         if already started, ESP_ERR_NO_MEM if its task cannot be created, or
 *         an initialization error
 */
esp_err_t bsp_power_battery_monitor_start(bsp_power_shutdown_prepare_cb_t prepare_cb,
                                         void *user_ctx);

/**
 * @brief Apply an operating power mode
 *
 * ACTIVE fixes CPU frequency at 240 MHz. AOD uses 80-240 MHz DFS, automatic
 * light sleep, and the configured low display brightness. For AOD, pass the
 * LVGL container holding the app-selected AOD widgets; it is shifted for
 * burn-in prevention.
 *
 * SLEEP sends SH8601 display-off/sleep-in, puts audio in standby, unmounts SD,
 * disables peripheral LDOs while retaining DCDC1, and enters light sleep for
 * the configured grace period.
 * The active-low BOOT button at GPIO 0 wakes the device and restores ACTIVE
 * mode. By default, the BSP remains in light sleep after the grace period.
 * When CONFIG_BSP_POWER_DEEP_SLEEP is enabled, the ULP-RISC-V battery monitor
 * starts and the device enters deep sleep instead. Deep-sleep wake restarts
 * the application; query bsp_power_get_wake_info() early after boot to
 * identify a button or low-battery wake. Touch is unpowered during SLEEP.
 * Stop Wi-Fi and close SD files before entering SLEEP; the BSP unmounts SD.
 * OFF stops telemetry, unmounts SD and settings, disables peripheral rails,
 * then sends the AXP2101 shutdown command; it normally does not return. Flush
 * storage before OFF.
 *
 * The caller must not hold the LVGL lock. AOD requires a started LVGL display.
 *
 * @param mode Requested power mode
 * @param aod_content AOD container when mode is BSP_PWR_AOD; ignored otherwise
 * @return ESP_OK on success, or an error from ESP-IDF, the BSP, or the AXP2101
 */
esp_err_t bsp_power_set_mode(bsp_power_mode_t mode, lv_obj_t *aod_content);

/**
 * @brief Get the last power mode applied by the BSP
 *
 * This reports software state and does not probe the PMU or hardware rails.
 *
 * @param[out] mode Current mode
 * @return ESP_OK on success, ESP_ERR_INVALID_ARG for NULL, or
 *         ESP_ERR_INVALID_STATE before bsp_power_init()
 */
esp_err_t bsp_power_get_mode(bsp_power_mode_t *mode);

/**
 * @brief Get the configured AOD brightness recommendation for a battery level
 *
 * This is a policy helper only; it does not read the PMU or change display
 * brightness. Applications can call it after telemetry updates and apply the
 * result with bsp_display_brightness_set().
 *
 * @param battery_percent Battery percentage from 0 to 100
 * @param[out] brightness_percent Recommended brightness from 1 to 100
 * @return ESP_OK on success, ESP_ERR_INVALID_ARG for invalid arguments
 */
esp_err_t bsp_power_get_aod_brightness_for_battery(uint8_t battery_percent,
                                                   uint8_t *brightness_percent);

/**
 * @brief Read AXP2101 battery and charger telemetry
 *
 * battery_percent is the user-facing percentage (0–100); when the optional
 * battery saver is enabled it maps raw 0–85% to 0–100%. battery_percent_raw
 * always contains the unmodified AXP2101 percentage.
 *
 * @param[out] telemetry Destination structure
 * @return ESP_OK on success, ESP_ERR_INVALID_ARG for NULL, or an I2C error
 */
esp_err_t bsp_power_get_telemetry(bsp_power_telemetry_t *telemetry);

/**
 * @brief Get the cause and retained battery sample from the last deep-sleep wake
 *
 * Call early after boot, before starting another SLEEP transition. The battery
 * sample is valid only when battery_sample_valid is true. A failed ULP I2C
 * sample is reported in battery_monitor_error. Deep-sleep wake information is
 * available only when CONFIG_BSP_POWER_DEEP_SLEEP is enabled.
 *
 * @param[out] info Destination structure
 * @return ESP_OK on success, or ESP_ERR_INVALID_ARG for NULL
 */
esp_err_t bsp_power_get_wake_info(bsp_power_wake_info_t *info);

/**
 * @brief Poll and clear a short- or long-press power-button IRQ
 *
 * Call periodically from application task context. Short/long events are
 * returned to the app so it can choose its own AOD/sleep/off policy.
 *
 * @param[out] event Event detected, or BSP_POWER_BUTTON_NONE
 * @return ESP_OK on success, ESP_ERR_INVALID_ARG for NULL, or an I2C error
 */
esp_err_t bsp_power_poll_button(bsp_power_button_event_t *event);

/**
 * @brief Apply the default short/long-press power-button policy
 *
 * A short press toggles between ACTIVE and AOD when an AOD container is
 * supplied; without one, it enters SLEEP. A long press enters OFF.
 *
 * @param event Button event returned by bsp_power_poll_button()
 * @param aod_content App-selected AOD container, or NULL when unavailable
 * @return ESP_OK on success, or an error from the requested mode transition
 */
esp_err_t bsp_power_handle_button(bsp_power_button_event_t event, lv_obj_t *aod_content);

#ifdef __cplusplus
}
#endif

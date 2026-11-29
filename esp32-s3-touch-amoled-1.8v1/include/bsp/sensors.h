#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    float accel_x_mg;
    float accel_y_mg;
    float accel_z_mg;
    float gyro_x_dps;
    float gyro_y_dps;
    float gyro_z_dps;
    float temperature_c;
    uint32_t timestamp;
} bsp_imu_sample_t;

typedef struct {
    uint16_t year;
    uint8_t month;
    uint8_t day;
    uint8_t weekday;
    uint8_t hour;
    uint8_t minute;
    uint8_t second;
} bsp_rtc_datetime_t;

typedef struct {
    uint8_t input_level_mask; /*!< Raw EXIO4-EXIO6 levels; high bits read as 1 */
} bsp_board_io_events_t;

typedef enum {
    BSP_BOARD_REV_UNKNOWN,
    BSP_BOARD_REV_V1,
    BSP_BOARD_REV_V2,
} bsp_board_revision_t;

#define BSP_BOARD_IO_LEVEL_PMU_IRQ (1U << 4)
#define BSP_BOARD_IO_LEVEL_RTC_IRQ (1U << 5)
#define BSP_BOARD_IO_LEVEL_IMU_IRQ (1U << 6)

enum {
    BSP_BOARD_DEVICE_TCA9554 = 1U << 0,
    BSP_BOARD_DEVICE_AXP2101 = 1U << 1,
    BSP_BOARD_DEVICE_FT3168 = 1U << 2,
    BSP_BOARD_DEVICE_ES8311 = 1U << 3,
    BSP_BOARD_DEVICE_PCF85063A = 1U << 4,
    BSP_BOARD_DEVICE_QMI8658 = 1U << 5,
    BSP_BOARD_DEVICE_CST816X = 1U << 6,
};

/**
 * @brief Detect the board revision from its touch-controller I2C address
 *
 * Initializes the power manager first so the shared peripheral rails are on
 * and the TCA9554-controlled touch reset is released, then waits for the touch
 * controller to boot. A response at 0x38 identifies the V1 FT3168 family; a
 * response at 0x15 identifies the V2 CST816 family. If neither or both
 * addresses respond, BSP_BOARD_REV_UNKNOWN is returned with ESP_OK.
 *
 * This detects the touch-controller variant only. It does not initialize or
 * validate the display driver; this BSP's display path supports V1/SH8601 only.
 * Call from application task context before bsp_display_start() when possible.
 *
 * @param[out] revision Detected revision, or BSP_BOARD_REV_UNKNOWN
 * @return ESP_OK on successful probing, ESP_ERR_INVALID_ARG for NULL, or an
 *         initialization/I2C error
 */
esp_err_t bsp_board_detect_revision(bsp_board_revision_t *revision);

/**
 * @brief Probe known I2C devices on the shared board bus
 *
 * A missing device is represented by a cleared mask bit. Bus errors other than
 * "not found" are returned. Touch device bits indicate address presence only;
 * use bsp_board_detect_revision() for an explicitly sequenced revision probe.
 * This does not identify or validate the display panel.
 *
 * @param[out] device_mask Bitwise OR of BSP_BOARD_DEVICE_* values
 * @return ESP_OK on success, ESP_ERR_INVALID_ARG for NULL, or an I2C error
 */
esp_err_t bsp_board_probe_devices(uint32_t *device_mask);

/**
 * @brief Read the current TCA9554 PMU/RTC/IMU input levels
 *
 * These expander inputs are available only while their rail and the shared
 * I2C bus are powered. The returned bits are raw electrical levels, not
 * asserted-event booleans. They are not deep-sleep wake sources.
 *
 * @param[out] events Current asserted input levels
 * @return ESP_OK on success, ESP_ERR_INVALID_ARG for NULL, or an I2C error
 */
esp_err_t bsp_board_poll_io_events(bsp_board_io_events_t *events);

/**
 * @brief Initialize the QMI8658 IMU on the shared I2C bus
 *
 * Probes both supported QMI8658 addresses and enables its default accelerometer
 * and gyroscope configuration.
 *
 * @return ESP_OK on success, ESP_ERR_NOT_FOUND if no QMI8658 responds, or an I2C error
 */
esp_err_t bsp_imu_init(void);

/**
 * @brief Enable or disable the IMU accelerometer and gyroscope
 *
 * @return ESP_OK on success, ESP_ERR_INVALID_STATE before bsp_imu_init(), or an I2C error
 */
esp_err_t bsp_imu_set_enabled(bool accelerometer, bool gyroscope);

/**
 * @brief Read the most recent accelerometer and gyroscope sample
 *
 * Acceleration is returned in mg and angular velocity in degrees per second.
 *
 * @return ESP_OK on success, ESP_ERR_INVALID_ARG for NULL, or an I2C error
 */
esp_err_t bsp_imu_read(bsp_imu_sample_t *sample);

/**
 * @brief Enable or disable the QMI8658 wake-on-motion detector
 *
 * The board maps IMU_INT to a TCA9554 input. Its polarity and interrupt routing
 * must be verified before relying on the input; this is not a SoC deep-sleep
 * wake source.
 *
 * @param enable Enable or disable motion detection
 * @param threshold Driver-specific threshold value, used only when enabling
 * @return ESP_OK on success, ESP_ERR_INVALID_STATE before bsp_imu_init(), or an I2C error
 */
esp_err_t bsp_imu_set_wake_on_motion(bool enable, uint8_t threshold);

/**
 * @brief Initialize the PCF85063A RTC on the shared I2C bus
 *
 * @return ESP_OK on success, ESP_ERR_NOT_FOUND if no RTC responds, or an I2C error
 */
esp_err_t bsp_rtc_init(void);

/**
 * @brief Read the PCF85063A oscillator-stop (backup power loss) flag
 *
 * Read the seconds register OS bit. A set flag indicates that RTC time may be
 * invalid and should be synchronized, for example from NTP. This call does not
 * clear the flag; setting the RTC time through bsp_rtc_set_time() clears it
 * according to the PCF85063A register behavior.
 *
 * @param[out] oscillator_stopped True if the RTC oscillator-stop flag is set
 * @return ESP_OK on success, ESP_ERR_INVALID_ARG for NULL,
 *         ESP_ERR_INVALID_STATE before bsp_rtc_init(), or an I2C error
 */
esp_err_t bsp_rtc_get_oscillator_stop_flag(bool *oscillator_stopped);

/**
 * @brief Read the current RTC date and time
 *
 * The PCF85063A driver represents years from 1970.
 *
 * @return ESP_OK on success, ESP_ERR_INVALID_ARG for NULL, or an I2C error
 */
esp_err_t bsp_rtc_get_time(bsp_rtc_datetime_t *datetime);

/**
 * @brief Set the RTC date and time
 *
 * Valid years are 1970–2069, matching the PCF85063A driver representation.
 *
 * @return ESP_OK on success, ESP_ERR_INVALID_ARG for an invalid date/time, or an I2C error
 */
esp_err_t bsp_rtc_set_time(const bsp_rtc_datetime_t *datetime);

/**
 * @brief Configure a daily RTC alarm and enable its alarm flag
 *
 * The driver disables day-of-month and weekday matching, so this alarm repeats
 * daily at the specified time. It is polled while awake and is not yet a verified
 * deep-sleep wake source on this board.
 *
 * @return ESP_OK on success, ESP_ERR_INVALID_ARG for an invalid time, or an I2C error
 */
esp_err_t bsp_rtc_set_daily_alarm(uint8_t hour, uint8_t minute, uint8_t second);

/**
 * @brief Poll and clear the RTC alarm flag
 *
 * @param[out] alarm_fired True if the alarm flag was set since the last poll
 * @return ESP_OK on success, ESP_ERR_INVALID_ARG for NULL, or an I2C error
 */
esp_err_t bsp_rtc_poll_alarm(bool *alarm_fired);

#ifdef __cplusplus
}
#endif

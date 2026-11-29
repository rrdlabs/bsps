#include <stddef.h>
#include <string.h>

#include "driver/i2c_master.h"
#include "esp_check.h"
#include "esp_io_expander.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "pcf85063a.h"
#include "qmi8658.h"

#include "bsp/esp32_s3_touch_amoled_1_8.h"
#include "bsp/power.h"
#include "bsp/sensors.h"

static const char *TAG = "bsp_sensors";
static qmi8658_dev_t imu_device;
static pcf85063a_dev_t rtc_device;
static bool imu_initialized;
static bool rtc_initialized;
static bool imu_accelerometer_enabled = true;
static bool imu_gyroscope_enabled = true;
static bool imu_wake_on_motion_enabled;
static bool imu_saved_accelerometer_enabled;
static bool imu_saved_gyroscope_enabled;

static esp_err_t probe_optional_device(i2c_master_bus_handle_t bus, uint8_t address, bool *found)
{
    esp_err_t ret = i2c_master_probe(bus, address, 50);
    if (ret == ESP_OK) {
        *found = true;
        return ESP_OK;
    }
    if (ret == ESP_ERR_NOT_FOUND) {
        *found = false;
        return ESP_OK;
    }
    return ret;
}

esp_err_t bsp_board_detect_revision(bsp_board_revision_t *revision)
{
    if (revision == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    *revision = BSP_BOARD_REV_UNKNOWN;
    ESP_RETURN_ON_ERROR(bsp_power_init(), TAG, "Initialize board power before revision probe failed");

    i2c_master_bus_handle_t bus = bsp_i2c_get_handle();
    if (bus == NULL) {
        return ESP_ERR_INVALID_STATE;
    }

    vTaskDelay(pdMS_TO_TICKS(50));

    bool v1_touch_found = false;
    bool v2_touch_found = false;
    ESP_RETURN_ON_ERROR(probe_optional_device(bus, 0x38, &v1_touch_found),
                        TAG, "V1 touch-controller probe failed");
    ESP_RETURN_ON_ERROR(probe_optional_device(bus, 0x15, &v2_touch_found),
                        TAG, "V2 touch-controller probe failed");

    if (v1_touch_found != v2_touch_found) {
        *revision = v1_touch_found ? BSP_BOARD_REV_V1 : BSP_BOARD_REV_V2;
    } else {
        ESP_LOGW(TAG, "Board revision is ambiguous (touch 0x38=%d, 0x15=%d)",
                 v1_touch_found, v2_touch_found);
    }
    return ESP_OK;
}

esp_err_t bsp_board_probe_devices(uint32_t *device_mask)
{
    if (device_mask == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    i2c_master_bus_handle_t bus = bsp_i2c_get_handle();
    if (bus == NULL) {
        return ESP_ERR_INVALID_STATE;
    }

    const struct {
        uint8_t address;
        uint32_t mask;
    } devices[] = {
        {BSP_IO_EXPANDER_I2C_ADDRESS, BSP_BOARD_DEVICE_TCA9554},
        {BSP_AXP2101_I2C_ADDRESS, BSP_BOARD_DEVICE_AXP2101},
        {0x38, BSP_BOARD_DEVICE_FT3168},
        {0x15, BSP_BOARD_DEVICE_CST816X},
        {BSP_ES8311_I2C_ADDRESS, BSP_BOARD_DEVICE_ES8311},
        {PCF85063A_ADDRESS, BSP_BOARD_DEVICE_PCF85063A},
    };

    uint32_t found_mask = 0;
    for (size_t i = 0; i < sizeof(devices) / sizeof(devices[0]); ++i) {
        bool found = false;
        ESP_RETURN_ON_ERROR(probe_optional_device(bus, devices[i].address, &found),
                            "bsp_sensors", "I2C probe failed at address 0x%02x", devices[i].address);
        if (found) {
            found_mask |= devices[i].mask;
        }
    }

    bool imu_found = false;
    ESP_RETURN_ON_ERROR(probe_optional_device(bus, QMI8658_ADDRESS_LOW, &imu_found),
                        "bsp_sensors", "QMI8658 address probe failed");
    if (!imu_found) {
        ESP_RETURN_ON_ERROR(probe_optional_device(bus, QMI8658_ADDRESS_HIGH, &imu_found),
                            "bsp_sensors", "QMI8658 address probe failed");
    }
    if (imu_found) {
        found_mask |= BSP_BOARD_DEVICE_QMI8658;
    }

    *device_mask = found_mask;
    return ESP_OK;
}

esp_err_t bsp_board_poll_io_events(bsp_board_io_events_t *events)
{
    if (events == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    esp_io_expander_handle_t expander = bsp_io_expander_init();
    if (expander == NULL) {
        return ESP_FAIL;
    }

    uint32_t levels = 0;
    ESP_RETURN_ON_ERROR(esp_io_expander_get_level(expander, 0x70, &levels),
                        "bsp_sensors", "Read TCA9554 event inputs failed");
    events->input_level_mask = (uint8_t)(levels & 0x70);
    return ESP_OK;
}

esp_err_t bsp_imu_init(void)
{
    if (imu_initialized) {
        return ESP_OK;
    }

    i2c_master_bus_handle_t bus = bsp_i2c_get_handle();
    if (bus == NULL) {
        return ESP_ERR_INVALID_STATE;
    }

    const uint8_t addresses[] = {QMI8658_ADDRESS_LOW, QMI8658_ADDRESS_HIGH};
    esp_err_t last_error = ESP_ERR_NOT_FOUND;
    for (size_t i = 0; i < sizeof(addresses) / sizeof(addresses[0]); ++i) {
        bool found = false;
        ESP_RETURN_ON_ERROR(probe_optional_device(bus, addresses[i], &found),
                            "bsp_sensors", "QMI8658 probe failed");
        if (!found) {
            continue;
        }

        memset(&imu_device, 0, sizeof(imu_device));
        last_error = qmi8658_init(&imu_device, bus, addresses[i]);
        if (last_error == ESP_OK) {
            qmi8658_set_accel_unit_mg(&imu_device, true);
            qmi8658_set_gyro_unit_dps(&imu_device, true);
            imu_initialized = true;
            return ESP_OK;
        }
        if (imu_device.dev_handle != NULL) {
            esp_err_t cleanup_ret = i2c_master_bus_rm_device(imu_device.dev_handle);
            if (cleanup_ret != ESP_OK) {
                ESP_LOGE(TAG, "Remove failed QMI8658 I2C device handle: %s",
                         esp_err_to_name(cleanup_ret));
            }
            imu_device.dev_handle = NULL;
        }
    }
    return last_error;
}

esp_err_t bsp_imu_set_enabled(bool accelerometer, bool gyroscope)
{
    if (!imu_initialized) {
        return ESP_ERR_INVALID_STATE;
    }

    if (imu_wake_on_motion_enabled) {
        ESP_RETURN_ON_ERROR(qmi8658_disable_wake_on_motion(&imu_device),
                            "bsp_sensors", "Disable QMI8658 motion mode failed");
        imu_wake_on_motion_enabled = false;
        imu_accelerometer_enabled = false;
        imu_gyroscope_enabled = false;
    }

    uint8_t flags = (accelerometer ? QMI8658_ENABLE_ACCEL : 0) |
                    (gyroscope ? QMI8658_ENABLE_GYRO : 0);
    ESP_RETURN_ON_ERROR(qmi8658_enable_sensors(&imu_device, flags),
                        "bsp_sensors", "Set QMI8658 sensor state failed");
    imu_accelerometer_enabled = accelerometer;
    imu_gyroscope_enabled = gyroscope;
    return ESP_OK;
}

esp_err_t bsp_imu_read(bsp_imu_sample_t *sample)
{
    if (sample == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!imu_initialized || (!imu_accelerometer_enabled && !imu_gyroscope_enabled)) {
        return ESP_ERR_INVALID_STATE;
    }

    qmi8658_data_t data = {0};
    ESP_RETURN_ON_ERROR(qmi8658_read_sensor_data(&imu_device, &data),
                        "bsp_sensors", "Read QMI8658 sample failed");
    if (!imu_accelerometer_enabled) {
        data.accelX = 0;
        data.accelY = 0;
        data.accelZ = 0;
    }
    if (!imu_gyroscope_enabled) {
        data.gyroX = 0;
        data.gyroY = 0;
        data.gyroZ = 0;
    }
    *sample = (bsp_imu_sample_t) {
        .accel_x_mg = data.accelX,
        .accel_y_mg = data.accelY,
        .accel_z_mg = data.accelZ,
        .gyro_x_dps = data.gyroX,
        .gyro_y_dps = data.gyroY,
        .gyro_z_dps = data.gyroZ,
        .temperature_c = data.temperature,
        .timestamp = data.timestamp,
    };
    return ESP_OK;
}

esp_err_t bsp_imu_set_wake_on_motion(bool enable, uint8_t threshold)
{
    if (!imu_initialized) {
        return ESP_ERR_INVALID_STATE;
    }
    if (enable) {
        if (!imu_wake_on_motion_enabled) {
            imu_saved_accelerometer_enabled = imu_accelerometer_enabled;
            imu_saved_gyroscope_enabled = imu_gyroscope_enabled;
        }
        imu_accelerometer_enabled = false;
        imu_gyroscope_enabled = false;
        imu_wake_on_motion_enabled = false;
        ESP_RETURN_ON_ERROR(qmi8658_enable_wake_on_motion(&imu_device, threshold),
                            "bsp_sensors", "Enable QMI8658 motion mode failed");
        imu_accelerometer_enabled = true;
        imu_wake_on_motion_enabled = true;
        return ESP_OK;
    }

    if (!imu_wake_on_motion_enabled) {
        return ESP_OK;
    }
    ESP_RETURN_ON_ERROR(qmi8658_disable_wake_on_motion(&imu_device),
                        "bsp_sensors", "Disable QMI8658 motion mode failed");
    imu_wake_on_motion_enabled = false;
    imu_accelerometer_enabled = false;
    imu_gyroscope_enabled = false;
    uint8_t flags = (imu_saved_accelerometer_enabled ? QMI8658_ENABLE_ACCEL : 0) |
                    (imu_saved_gyroscope_enabled ? QMI8658_ENABLE_GYRO : 0);
    ESP_RETURN_ON_ERROR(qmi8658_enable_sensors(&imu_device, flags),
                        "bsp_sensors", "Restore QMI8658 sensor state failed");
    imu_accelerometer_enabled = imu_saved_accelerometer_enabled;
    imu_gyroscope_enabled = imu_saved_gyroscope_enabled;
    return ESP_OK;
}

esp_err_t bsp_rtc_init(void)
{
    if (rtc_initialized) {
        return ESP_OK;
    }

    i2c_master_bus_handle_t bus = bsp_i2c_get_handle();
    if (bus == NULL) {
        return ESP_ERR_INVALID_STATE;
    }

    bool found = false;
    ESP_RETURN_ON_ERROR(probe_optional_device(bus, PCF85063A_ADDRESS, &found),
                        "bsp_sensors", "PCF85063A probe failed");
    if (!found) {
        return ESP_ERR_NOT_FOUND;
    }

    memset(&rtc_device, 0, sizeof(rtc_device));
    esp_err_t ret = pcf85063a_init(&rtc_device, bus, PCF85063A_ADDRESS);
    if (ret != ESP_OK) {
        if (rtc_device.dev_handle != NULL) {
            esp_err_t cleanup_ret = i2c_master_bus_rm_device(rtc_device.dev_handle);
            if (cleanup_ret != ESP_OK) {
                ESP_LOGE(TAG, "Remove failed PCF85063A I2C device handle: %s",
                         esp_err_to_name(cleanup_ret));
            }
            rtc_device.dev_handle = NULL;
        }
        return ret;
    }
    rtc_initialized = true;
    return ESP_OK;
}

esp_err_t bsp_rtc_get_oscillator_stop_flag(bool *oscillator_stopped)
{
    if (oscillator_stopped == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!rtc_initialized) {
        return ESP_ERR_INVALID_STATE;
    }

    uint8_t seconds = 0;
    ESP_RETURN_ON_ERROR(pcf85063a_read_register(&rtc_device, PCF85063A_RTC_SECOND_ADDR,
                                               &seconds, 1),
                        TAG, "Read PCF85063A oscillator-stop flag failed");
    *oscillator_stopped = (seconds & 0x80) != 0;
    return ESP_OK;
}

static bool valid_datetime(const bsp_rtc_datetime_t *datetime);

esp_err_t bsp_rtc_get_time(bsp_rtc_datetime_t *datetime)
{
    if (datetime == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!rtc_initialized) {
        return ESP_ERR_INVALID_STATE;
    }

    pcf85063a_datetime_t value = {0};
    ESP_RETURN_ON_ERROR(pcf85063a_get_time_date(&rtc_device, &value),
                        "bsp_sensors", "Read PCF85063A time failed");
    *datetime = (bsp_rtc_datetime_t) {
        .year = value.year,
        .month = value.month,
        .day = value.day,
        .weekday = value.dotw,
        .hour = value.hour,
        .minute = value.min,
        .second = value.sec,
    };
    if (!valid_datetime(datetime)) {
        return ESP_ERR_INVALID_RESPONSE;
    }
    return ESP_OK;
}

static bool is_leap_year(uint16_t year)
{
    return year % 4 == 0 && (year % 100 != 0 || year % 400 == 0);
}

static bool valid_datetime(const bsp_rtc_datetime_t *datetime)
{
    if (datetime == NULL || datetime->year < 1970 || datetime->year > 2069 ||
        datetime->month < 1 || datetime->month > 12 || datetime->weekday > 6 ||
        datetime->hour > 23 || datetime->minute > 59 || datetime->second > 59) {
        return false;
    }

    static const uint8_t month_days[] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    uint8_t max_day = month_days[datetime->month - 1];
    if (datetime->month == 2 && is_leap_year(datetime->year)) {
        ++max_day;
    }
    return datetime->day >= 1 && datetime->day <= max_day;
}

esp_err_t bsp_rtc_set_time(const bsp_rtc_datetime_t *datetime)
{
    if (!valid_datetime(datetime)) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!rtc_initialized) {
        return ESP_ERR_INVALID_STATE;
    }

    pcf85063a_datetime_t value = {
        .year = datetime->year,
        .month = datetime->month,
        .day = datetime->day,
        .dotw = datetime->weekday,
        .hour = datetime->hour,
        .min = datetime->minute,
        .sec = datetime->second,
    };
    return pcf85063a_set_time_date(&rtc_device, value);
}

esp_err_t bsp_rtc_set_daily_alarm(uint8_t hour, uint8_t minute, uint8_t second)
{
    if (hour > 23 || minute > 59 || second > 59) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!rtc_initialized) {
        return ESP_ERR_INVALID_STATE;
    }

    pcf85063a_datetime_t alarm = {
        .hour = hour,
        .min = minute,
        .sec = second,
    };
    ESP_RETURN_ON_ERROR(pcf85063a_set_alarm(&rtc_device, alarm),
                        "bsp_sensors", "Set PCF85063A daily alarm failed");

    uint8_t control = 0;
    ESP_RETURN_ON_ERROR(pcf85063a_read_register(&rtc_device, PCF85063A_RTC_CTRL_2_ADDR,
                                               &control, 1),
                        "bsp_sensors", "Read PCF85063A control register failed");
    control = (control | PCF85063A_RTC_CTRL_2_AIE) &
              (uint8_t)~PCF85063A_RTC_CTRL_2_AF;
    uint8_t write_data[] = {PCF85063A_RTC_CTRL_2_ADDR, control};
    return pcf85063a_write_register(&rtc_device, write_data, (uint8_t)sizeof(write_data));
}

esp_err_t bsp_rtc_poll_alarm(bool *alarm_fired)
{
    if (alarm_fired == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    *alarm_fired = false;
    if (!rtc_initialized) {
        return ESP_ERR_INVALID_STATE;
    }

    uint8_t alarm_status = 0;
    ESP_RETURN_ON_ERROR(pcf85063a_get_alarm_flag(&rtc_device, &alarm_status),
                        "bsp_sensors", "Read PCF85063A alarm flag failed");
    if ((alarm_status & PCF85063A_RTC_CTRL_2_AF) == 0) {
        return ESP_OK;
    }

    uint8_t control = 0;
    ESP_RETURN_ON_ERROR(pcf85063a_read_register(&rtc_device, PCF85063A_RTC_CTRL_2_ADDR,
                                               &control, 1),
                        "bsp_sensors", "Read PCF85063A control register failed");
    control &= (uint8_t)~PCF85063A_RTC_CTRL_2_AF;
    uint8_t write_data[] = {PCF85063A_RTC_CTRL_2_ADDR, control};
    ESP_RETURN_ON_ERROR(pcf85063a_write_register(&rtc_device, write_data,
                                                 (uint8_t)sizeof(write_data)),
                        "bsp_sensors", "Clear PCF85063A alarm flag failed");
    *alarm_fired = true;
    return ESP_OK;
}

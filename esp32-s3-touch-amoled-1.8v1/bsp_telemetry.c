#include <math.h>
#include <stdio.h>
#include <string.h>
#include <sys/statvfs.h>
#include <time.h>

#include "driver/temperature_sensor.h"
#include "esp_event.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#include "bsp/config.h"
#include "bsp/esp32_s3_touch_amoled_1_8.h"
#include "bsp/power.h"
#include "bsp/sensors.h"
#include "bsp/telemetry.h"
#include "bsp/wifi.h"

ESP_EVENT_DEFINE_BASE(BSP_EVENTS);

static const char *TAG = "bsp_telemetry";
#define TELEMETRY_NOTIFY_MODE_CHANGED (1U << 0)
#define TELEMETRY_NOTIFY_STOP         (1U << 1)

static SemaphoreHandle_t s_snapshot_mutex;
static TaskHandle_t s_task;
static bsp_telemetry_t s_snapshot;
static uint32_t s_poll_interval_ms;
static bool s_snapshot_ready;
static temperature_sensor_handle_t s_temperature_sensor;
static bsp_board_revision_t s_board_revision = BSP_BOARD_REV_UNKNOWN;
static SemaphoreHandle_t s_task_stopped;

static int64_t days_from_civil(int year, unsigned month, unsigned day)
{
    year -= month <= 2;
    const int era = (year >= 0 ? year : year - 399) / 400;
    const unsigned yoe = (unsigned)(year - era * 400);
    const unsigned adjusted_month = (unsigned)((int)month + (month > 2 ? -3 : 9));
    const unsigned doy = (153 * adjusted_month + 2) / 5 + day - 1;
    const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return (int64_t)era * 146097 + (int64_t)doe - 719468;
}

static time_t rtc_to_epoch(const bsp_rtc_datetime_t *dt)
{
    const int64_t days = days_from_civil(dt->year, dt->month, dt->day);
    return (time_t)(days * 86400 + dt->hour * 3600 + dt->minute * 60 + dt->second);
}

static void post_event(int32_t id, const bsp_telemetry_t *snapshot)
{
    esp_err_t err = esp_event_post(BSP_EVENTS, id, snapshot, sizeof(*snapshot), 0);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Post event %ld failed: %s", (long)id, esp_err_to_name(err));
    }
}

static void publish_snapshot(const bsp_telemetry_t *snapshot)
{
    xSemaphoreTake(s_snapshot_mutex, portMAX_DELAY);
    s_snapshot = *snapshot;
    s_snapshot_ready = true;
    xSemaphoreGive(s_snapshot_mutex);
    post_event(BSP_EVENT_TELEMETRY_UPDATED, snapshot);
}

static void poll_snapshot(void)
{
    static bool previous_vbus;
    static bool previous_sd_mounted;
    static bool previous_low_battery;
    static bool previous_motion_valid;
    static int64_t last_motion_event_ms;
    static float previous_accel[3];
    static bool first_sample = true;
    bsp_telemetry_t current = {0};

    current.board_rev = (uint8_t)s_board_revision;

    bsp_power_telemetry_t power = {0};
    if (bsp_power_get_telemetry(&power) == ESP_OK) {
        bsp_power_mode_t mode = BSP_PWR_ACTIVE;
        current.power_valid = true;
        current.power_mode = bsp_power_get_mode(&mode) == ESP_OK ? (uint8_t)mode : 0;
        current.batt_percent = power.battery_percent;
        current.batt_mv = power.battery_mv;
        current.vbus_mv = power.vbus_mv;
        current.vsys_mv = power.system_mv;
        current.batt_connected = power.battery_mv != 0;
        current.vbus_present = power.vbus_connected;
        current.is_charging = power.charging;
    }

    bsp_imu_sample_t imu = {0};
    if (bsp_imu_read(&imu) == ESP_OK) {
        current.imu_valid = true;
        current.accel_g[0] = imu.accel_x_mg / 1000.0f;
        current.accel_g[1] = imu.accel_y_mg / 1000.0f;
        current.accel_g[2] = imu.accel_z_mg / 1000.0f;
        current.gyro_dps[0] = imu.gyro_x_dps;
        current.gyro_dps[1] = imu.gyro_y_dps;
        current.gyro_dps[2] = imu.gyro_z_dps;
    }

    bsp_rtc_datetime_t rtc = {0};
    bool oscillator_stopped = true;
    if (bsp_rtc_get_time(&rtc) == ESP_OK) {
        current.rtc_available = true;
        if (bsp_rtc_get_oscillator_stop_flag(&oscillator_stopped) == ESP_OK) {
            current.rtc_valid = !oscillator_stopped;
            if (current.rtc_valid) {
                current.unix_time = rtc_to_epoch(&rtc);
            }
        }
    }

    bsp_wifi_status_t wifi = {0};
    if (bsp_wifi_get_status(&wifi) == ESP_OK) {
        current.wifi_valid = true;
        current.wifi_connected = wifi.connected;
        current.wifi_rssi = wifi.rssi;
        if (wifi.connected) {
            snprintf(current.ip_addr, sizeof(current.ip_addr), "%u.%u.%u.%u",
                     (unsigned)((wifi.ipv4_addr >> 0) & 0xff),
                     (unsigned)((wifi.ipv4_addr >> 8) & 0xff),
                     (unsigned)((wifi.ipv4_addr >> 16) & 0xff),
                     (unsigned)((wifi.ipv4_addr >> 24) & 0xff));
        }
    }

    current.sd_mounted = bsp_sdcard != NULL;
    if (current.sd_mounted) {
        struct statvfs fs = {0};
        if (statvfs(BSP_SD_MOUNT_POINT, &fs) == 0) {
            current.sd_total_bytes = (uint64_t)fs.f_blocks * fs.f_frsize;
            current.sd_free_bytes = (uint64_t)fs.f_bavail * fs.f_frsize;
        } else {
            ESP_LOGW(TAG, "Could not read SD card capacity");
        }
    }
    current.sram_free_bytes = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
    current.psram_free_bytes = heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
    current.uptime_sec = (uint32_t)(esp_timer_get_time() / 1000000ULL);

    if (s_temperature_sensor != NULL &&
        temperature_sensor_get_celsius(s_temperature_sensor, &current.chip_temp_c) == ESP_OK) {
        current.chip_temp_valid = true;
    }

    if (current.power_valid) {
        bsp_power_button_event_t button_event = BSP_POWER_BUTTON_NONE;
        if (bsp_power_poll_button(&button_event) == ESP_OK) {
            if (button_event == BSP_POWER_BUTTON_SHORT_PRESS) {
                post_event(BSP_EVENT_PWR_BTN_SHORT, &current);
            } else if (button_event == BSP_POWER_BUTTON_LONG_PRESS) {
                post_event(BSP_EVENT_PWR_BTN_LONG, &current);
            }
        }
        if (!first_sample && current.vbus_present != previous_vbus) {
            post_event(current.vbus_present ? BSP_EVENT_USB_PLUGGED : BSP_EVENT_USB_UNPLUGGED,
                       &current);
        }
        const bool low_battery = current.batt_connected && !current.is_charging &&
                                 current.batt_percent <=
                                     BSP_CONFIG_POWER_LOW_BATTERY_THRESHOLD;
        if (low_battery && !previous_low_battery) {
            post_event(BSP_EVENT_LOW_BATTERY, &current);
        }
        previous_low_battery = low_battery;
        previous_vbus = current.vbus_present;
    }

    if (!first_sample && current.sd_mounted != previous_sd_mounted) {
        post_event(BSP_EVENT_SD_MOUNT_CHANGED, &current);
    }
    previous_sd_mounted = current.sd_mounted;

    if (current.imu_valid) {
        if (previous_motion_valid) {
            const float dx = current.accel_g[0] - previous_accel[0];
            const float dy = current.accel_g[1] - previous_accel[1];
            const float dz = current.accel_g[2] - previous_accel[2];
            const float delta = sqrtf(dx * dx + dy * dy + dz * dz);
            const int64_t now_ms = esp_timer_get_time() / 1000;
            if (delta > 0.35f && now_ms - last_motion_event_ms >= 2000) {
                post_event(BSP_EVENT_SHAKE_OR_TILT, &current);
                last_motion_event_ms = now_ms;
            }
        }
        memcpy(previous_accel, current.accel_g, sizeof(previous_accel));
        previous_motion_valid = true;
    }

    first_sample = false;
    publish_snapshot(&current);
}

static void telemetry_task(void *arg)
{
    (void)arg;
    while (true) {
        bsp_power_mode_t mode = BSP_PWR_ACTIVE;
        if (bsp_power_get_mode(&mode) == ESP_OK && mode == BSP_PWR_SLEEP) {
            uint32_t notification = 0;
            if (xTaskNotifyWait(0, UINT32_MAX, &notification, portMAX_DELAY) == pdTRUE &&
                (notification & TELEMETRY_NOTIFY_STOP) != 0) {
                break;
            }
            continue;
        }
        poll_snapshot();
        uint32_t notification = 0;
        if (xTaskNotifyWait(0, UINT32_MAX, &notification,
                            pdMS_TO_TICKS(s_poll_interval_ms)) == pdTRUE &&
            (notification & TELEMETRY_NOTIFY_STOP) != 0) {
            break;
        }
    }
    xSemaphoreGive(s_task_stopped);
    vTaskDelete(NULL);
}

void bsp_telemetry_notify_power_mode_changed(void)
{
    TaskHandle_t task = s_task;
    if (task != NULL) {
        (void)xTaskNotify(task, TELEMETRY_NOTIFY_MODE_CHANGED, eSetBits);
    }
}

esp_err_t bsp_telemetry_start(uint32_t poll_interval_ms)
{
    if (s_task != NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    if (s_task_stopped != NULL) {
        (void)xSemaphoreTake(s_task_stopped, 0);
    }
    if (poll_interval_ms == 0) {
        poll_interval_ms = 1000;
    }
    if (s_snapshot_mutex == NULL) {
        s_snapshot_mutex = xSemaphoreCreateMutex();
        if (s_snapshot_mutex == NULL) {
            return ESP_ERR_NO_MEM;
        }
    }
    if (s_task_stopped == NULL) {
        s_task_stopped = xSemaphoreCreateBinary();
        if (s_task_stopped == NULL) {
            return ESP_ERR_NO_MEM;
        }
    }

    esp_err_t ret = esp_event_loop_create_default();
    if (ret != ESP_OK && ret != ESP_ERR_INVALID_STATE) {
        return ret;
    }

    ret = bsp_power_init();
    if (ret != ESP_OK) {
        return ret;
    }
    ret = bsp_board_detect_revision(&s_board_revision);
    if (ret != ESP_OK) {
        ESP_LOGW(TAG, "Board revision detection failed: %s", esp_err_to_name(ret));
        s_board_revision = BSP_BOARD_REV_UNKNOWN;
    }
    esp_err_t sensor_ret = bsp_imu_init();
    if (sensor_ret != ESP_OK) {
        ESP_LOGW(TAG, "IMU unavailable; motion telemetry disabled: %s",
                 esp_err_to_name(sensor_ret));
    }
    sensor_ret = bsp_rtc_init();
    if (sensor_ret != ESP_OK) {
        ESP_LOGW(TAG, "RTC unavailable; clock telemetry disabled: %s",
                 esp_err_to_name(sensor_ret));
    }

    temperature_sensor_config_t temp_config = TEMPERATURE_SENSOR_CONFIG_DEFAULT(10, 50);
    ret = temperature_sensor_install(&temp_config, &s_temperature_sensor);
    if (ret == ESP_OK) {
        ret = temperature_sensor_enable(s_temperature_sensor);
    }
    if (ret != ESP_OK) {
        ESP_LOGW(TAG, "Internal temperature sensor unavailable: %s", esp_err_to_name(ret));
        if (s_temperature_sensor != NULL) {
            esp_err_t cleanup_ret = temperature_sensor_uninstall(s_temperature_sensor);
            if (cleanup_ret != ESP_OK) {
                ESP_LOGE(TAG, "Clean up temperature sensor failed: %s",
                         esp_err_to_name(cleanup_ret));
            } else {
                s_temperature_sensor = NULL;
            }
        }
    }

    s_poll_interval_ms = poll_interval_ms;
    xSemaphoreTake(s_snapshot_mutex, portMAX_DELAY);
    memset(&s_snapshot, 0, sizeof(s_snapshot));
    s_snapshot_ready = false;
    xSemaphoreGive(s_snapshot_mutex);
    if (xTaskCreate(telemetry_task, "bsp_telemetry", 4096, NULL, 3, &s_task) != pdPASS) {
        s_task = NULL;
        if (s_temperature_sensor != NULL) {
            temperature_sensor_disable(s_temperature_sensor);
            temperature_sensor_uninstall(s_temperature_sensor);
            s_temperature_sensor = NULL;
        }
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

esp_err_t bsp_telemetry_stop(void)
{
    if (s_task != NULL) {
        TaskHandle_t task = s_task;
        (void)xTaskNotify(task, TELEMETRY_NOTIFY_STOP, eSetBits);
        if (xSemaphoreTake(s_task_stopped, portMAX_DELAY) != pdTRUE) {
            return ESP_ERR_TIMEOUT;
        }
        s_task = NULL;
    }
    if (s_temperature_sensor != NULL) {
        esp_err_t ret = temperature_sensor_disable(s_temperature_sensor);
        if (ret != ESP_OK && ret != ESP_ERR_INVALID_STATE) {
            return ret;
        }
        ret = temperature_sensor_uninstall(s_temperature_sensor);
        if (ret != ESP_OK) {
            return ret;
        }
        s_temperature_sensor = NULL;
    }
    return ESP_OK;
}

esp_err_t bsp_telemetry_get(bsp_telemetry_t *out)
{
    if (out == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (s_snapshot_mutex == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    xSemaphoreTake(s_snapshot_mutex, portMAX_DELAY);
    if (!s_snapshot_ready) {
        xSemaphoreGive(s_snapshot_mutex);
        return ESP_ERR_INVALID_STATE;
    }
    *out = s_snapshot;
    xSemaphoreGive(s_snapshot_mutex);
    return ESP_OK;
}

esp_err_t bsp_telemetry_to_json(char *buf, size_t len)
{
    if (buf == NULL || len == 0) {
        return ESP_ERR_INVALID_ARG;
    }
    bsp_telemetry_t t = {0};
    esp_err_t ret = bsp_telemetry_get(&t);
    if (ret != ESP_OK) {
        return ret;
    }
    int written = snprintf(buf, len,
        "{\"board_rev\":%u,\"power_mode\":%u,\"power_valid\":%s,"
        "\"battery_percent\":%u,\"battery_mv\":%u,\"vbus_mv\":%u,"
        "\"vsys_mv\":%u,\"battery_connected\":%s,\"vbus_present\":%s,"
        "\"charging\":%s,\"imu_valid\":%s,\"accel_g\":[%.3f,%.3f,%.3f],"
        "\"gyro_dps\":[%.2f,%.2f,%.2f],\"chip_temp_valid\":%s,"
        "\"chip_temp_c\":%.2f,\"sd_mounted\":%s,\"sd_total_bytes\":%llu,"
        "\"sd_free_bytes\":%llu,\"sram_free_bytes\":%u,\"psram_free_bytes\":%u,"
        "\"uptime_sec\":%u,\"wifi_valid\":%s,\"wifi_connected\":%s,"
        "\"wifi_rssi\":%d,\"ip_addr\":\"%s\",\"rtc_available\":%s,"
        "\"rtc_valid\":%s,\"unix_time\":%lld}",
        (unsigned)t.board_rev, (unsigned)t.power_mode, t.power_valid ? "true" : "false",
        (unsigned)t.batt_percent, (unsigned)t.batt_mv, (unsigned)t.vbus_mv,
        (unsigned)t.vsys_mv, t.batt_connected ? "true" : "false",
        t.vbus_present ? "true" : "false", t.is_charging ? "true" : "false",
        t.imu_valid ? "true" : "false", t.accel_g[0], t.accel_g[1], t.accel_g[2],
        t.gyro_dps[0], t.gyro_dps[1], t.gyro_dps[2],
        t.chip_temp_valid ? "true" : "false", t.chip_temp_c,
        t.sd_mounted ? "true" : "false", (unsigned long long)t.sd_total_bytes,
        (unsigned long long)t.sd_free_bytes, (unsigned)t.sram_free_bytes,
        (unsigned)t.psram_free_bytes, (unsigned)t.uptime_sec,
        t.wifi_valid ? "true" : "false", t.wifi_connected ? "true" : "false",
        (int)t.wifi_rssi, t.ip_addr, t.rtc_available ? "true" : "false",
        t.rtc_valid ? "true" : "false", (long long)t.unix_time);
    if (written < 0) {
        return ESP_FAIL;
    }
    return (size_t)written >= len ? ESP_ERR_INVALID_SIZE : ESP_OK;
}

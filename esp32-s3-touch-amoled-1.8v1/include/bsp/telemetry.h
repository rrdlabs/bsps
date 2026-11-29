#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <time.h>

#include "esp_err.h"
#include "esp_event.h"

#ifdef __cplusplus
extern "C" {
#endif

ESP_EVENT_DECLARE_BASE(BSP_EVENTS);

typedef enum {
    BSP_EVENT_TELEMETRY_UPDATED = 1,
    BSP_EVENT_PWR_BTN_SHORT,
    BSP_EVENT_PWR_BTN_LONG,
    BSP_EVENT_USB_PLUGGED,
    BSP_EVENT_USB_UNPLUGGED,
    BSP_EVENT_LOW_BATTERY,
    BSP_EVENT_SD_MOUNT_CHANGED,
    BSP_EVENT_SHAKE_OR_TILT,
} bsp_event_id_t;

typedef struct {
    uint8_t board_rev;
    uint8_t power_mode;
    uint8_t batt_percent;
    uint16_t batt_mv;
    uint16_t vbus_mv;
    uint16_t vsys_mv;
    bool batt_connected;
    bool vbus_present;
    bool is_charging;
    bool power_valid;

    float accel_g[3];
    float gyro_dps[3];
    bool imu_valid;
    float chip_temp_c;
    bool chip_temp_valid;

    bool sd_mounted;
    uint64_t sd_total_bytes;
    uint64_t sd_free_bytes;
    uint32_t sram_free_bytes;
    uint32_t psram_free_bytes;
    uint32_t uptime_sec;

    bool wifi_connected;
    int8_t wifi_rssi;
    char ip_addr[16];
    bool wifi_valid;
    bool rtc_valid;
    bool rtc_available;
    time_t unix_time;
} bsp_telemetry_t;

/**
 * Start the snapshot/polling service. A zero interval selects 1000 ms.
 * The service initializes RTC/IMU sampling but never starts Wi-Fi.
 */
esp_err_t bsp_telemetry_start(uint32_t poll_interval_ms);
esp_err_t bsp_telemetry_stop(void);
esp_err_t bsp_telemetry_get(bsp_telemetry_t *out);
esp_err_t bsp_telemetry_to_json(char *buf, size_t len);

/** Wake the polling task after a BSP power-mode transition. */
void bsp_telemetry_notify_power_mode_changed(void);

#ifdef __cplusplus
}
#endif

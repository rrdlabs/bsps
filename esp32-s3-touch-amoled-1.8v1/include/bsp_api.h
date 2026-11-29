#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "bsp/board.h"
#include "bsp/audio.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    esp_err_t (*set_mode)(bsp_power_mode_t mode, lv_obj_t *aod_content);
    esp_err_t (*get_mode)(bsp_power_mode_t *mode);
    esp_err_t (*get_telemetry)(bsp_power_telemetry_t *telemetry);
} bsp_api_power_t;

typedef struct {
    esp_err_t (*get)(bsp_telemetry_t *out);
    esp_err_t (*to_json)(char *buf, size_t len);
} bsp_api_telemetry_t;

typedef struct {
    esp_err_t (*mount)(void);
    esp_err_t (*read_file)(const char *path, char *buf, size_t size, size_t *out_len);
    esp_err_t (*write_atomic)(const char *path, const void *data, size_t len);
    esp_err_t (*format)(void);
} bsp_api_settings_t;

typedef struct {
    esp_err_t (*init)(bool start_serial_repl);
    esp_err_t (*exec)(const char *cmdline, char *out_buf, size_t out_size, int *cmd_ret);
} bsp_api_console_t;

typedef struct {
    lv_display_t *(*start)(void);
    lv_indev_t *(*get_input_dev)(void);
    esp_err_t (*backlight_on)(void);
    esp_err_t (*set_brightness)(int percent);
    esp_err_t (*get_status)(bsp_display_status_t *status);
    esp_err_t (*aod_enable)(lv_obj_t *content_root);
    esp_err_t (*aod_disable)(void);
    bool (*lock)(uint32_t timeout_ms);
    void (*unlock)(void);
} bsp_api_display_t;

typedef struct {
    esp_err_t (*mount)(void);
    esp_err_t (*unmount)(void);
    bool (*is_mounted)(void);
} bsp_api_sdcard_t;

typedef struct {
    esp_err_t (*init)(void);
    esp_err_t (*scan)(bsp_wifi_scan_result_t *results, size_t capacity, size_t *out_count);
    esp_err_t (*connect)(const char *ssid, const char *password, uint32_t timeout_ms);
    esp_err_t (*disconnect)(void);
    esp_err_t (*get_status)(bsp_wifi_status_t *status);
    esp_err_t (*get_saved_networks)(bsp_wifi_saved_network_t *networks,
                                    size_t capacity, size_t *out_count);
    esp_err_t (*forget_network)(const char *ssid);
} bsp_api_wifi_t;

typedef struct {
    esp_err_t (*init)(void);
    esp_err_t (*get_time)(bsp_rtc_datetime_t *datetime);
    esp_err_t (*set_time)(const bsp_rtc_datetime_t *datetime);
    esp_err_t (*get_oscillator_stop_flag)(bool *oscillator_stopped);
    esp_err_t (*set_daily_alarm)(uint8_t hour, uint8_t minute, uint8_t second);
    esp_err_t (*poll_alarm)(bool *alarm_fired);
} bsp_api_rtc_t;

typedef struct {
    esp_err_t (*init)(const i2s_std_config_t *i2s_config);
    esp_codec_dev_handle_t (*speaker_init)(void);
    esp_codec_dev_handle_t (*microphone_init)(void);
    esp_err_t (*standby)(void);
    esp_err_t (*set_volume)(int volume_percent);
    esp_err_t (*play_tone)(uint32_t frequency_hz, uint32_t duration_ms);
} bsp_api_audio_t;

typedef struct {
    esp_err_t (*init)(void);
    esp_err_t (*get_board_rev)(bsp_board_revision_t *revision);
    bsp_api_power_t power;
    bsp_api_telemetry_t telemetry;
    bsp_api_settings_t settings;
    bsp_api_console_t console;
    bsp_api_display_t display;
    bsp_api_sdcard_t sdcard;
    bsp_api_wifi_t wifi;
    bsp_api_audio_t audio;
    bsp_api_rtc_t rtc;
    esp_err_t (*invoke)(const char *endpoint, const char *arg,
                        char *resp_buf, size_t resp_size);
} bsp_api_t;

/**
 * Return the immutable BSP facade. Initialize the board with bsp->init()
 * before using hardware-backed API entries.
 */
const bsp_api_t *bsp_api_get(void);

#ifdef __cplusplus
}
#endif

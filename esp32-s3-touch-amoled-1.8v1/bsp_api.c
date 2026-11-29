#include <errno.h>
#include <stdlib.h>
#include <string.h>

#include "bsp_api.h"

#define BSP_API_SETTINGS_READ_MAX 4096

static esp_err_t api_get_board_rev(bsp_board_revision_t *revision)
{
    return bsp_board_detect_revision(revision);
}

static bool api_sdcard_is_mounted(void)
{
    return bsp_sdcard != NULL;
}

static esp_err_t response_text(char *buf, size_t size, const char *text)
{
    if (buf == NULL || size == 0) {
        return ESP_OK;
    }
    size_t text_len = strlen(text);
    if (text_len >= size) {
        buf[0] = '\0';
        return ESP_ERR_INVALID_SIZE;
    }
    memcpy(buf, text, text_len + 1);
    return ESP_OK;
}

static esp_err_t parse_percent(const char *arg, int *percent)
{
    if (arg == NULL || percent == NULL || *arg == '\0') {
        return ESP_ERR_INVALID_ARG;
    }
    errno = 0;
    char *end = NULL;
    long value = strtol(arg, &end, 10);
    if (errno != 0 || end == arg || *end != '\0' || value < 0 || value > 100) {
        return ESP_ERR_INVALID_ARG;
    }
    *percent = (int)value;
    return ESP_OK;
}

static esp_err_t parse_tone(const char *arg, uint32_t *frequency_hz, uint32_t *duration_ms)
{
    if (arg == NULL || frequency_hz == NULL || duration_ms == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    errno = 0;
    char *end = NULL;
    unsigned long frequency = strtoul(arg, &end, 10);
    if (errno != 0 || end == arg || *end != ',') {
        return ESP_ERR_INVALID_ARG;
    }
    const char *duration_arg = end + 1;
    errno = 0;
    unsigned long duration = strtoul(duration_arg, &end, 10);
    if (errno != 0 || end == duration_arg || *end != '\0' ||
        frequency > UINT32_MAX || duration > UINT32_MAX) {
        return ESP_ERR_INVALID_ARG;
    }
    *frequency_hz = (uint32_t)frequency;
    *duration_ms = (uint32_t)duration;
    return ESP_OK;
}

static esp_err_t api_invoke(const char *endpoint, const char *arg,
                            char *resp_buf, size_t resp_size)
{
    if (endpoint == NULL || (resp_buf == NULL && resp_size != 0)) {
        return ESP_ERR_INVALID_ARG;
    }
    if (resp_buf != NULL) {
        if (resp_size == 0) {
            return ESP_ERR_INVALID_SIZE;
        }
        resp_buf[0] = '\0';
    }

    if (strcmp(endpoint, "telemetry.json") == 0) {
        return bsp_telemetry_to_json(resp_buf, resp_size);
    }
    if (strcmp(endpoint, "power.mode") == 0) {
        if (arg == NULL) {
            return ESP_ERR_INVALID_ARG;
        }
        bsp_power_mode_t mode;
        if (strcmp(arg, "active") == 0) {
            mode = BSP_PWR_ACTIVE;
        } else if (strcmp(arg, "aod") == 0) {
            mode = BSP_PWR_AOD;
        } else if (strcmp(arg, "sleep") == 0) {
            mode = BSP_PWR_SLEEP;
        } else if (strcmp(arg, "off") == 0) {
            mode = BSP_PWR_OFF;
        } else {
            return ESP_ERR_INVALID_ARG;
        }
        esp_err_t ret = bsp_power_set_mode(mode, NULL);
        if (ret == ESP_OK) {
            return response_text(resp_buf, resp_size, "ok");
        }
        return ret;
    }
    if (strcmp(endpoint, "display.bright") == 0) {
        int percent = 0;
        esp_err_t ret = parse_percent(arg, &percent);
        if (ret != ESP_OK) {
            return ret;
        }
        ret = bsp_display_brightness_set(percent);
        if (ret == ESP_OK) {
            return response_text(resp_buf, resp_size, "ok");
        }
        return ret;
    }
    if (strcmp(endpoint, "settings.read") == 0) {
        if (arg == NULL || resp_buf == NULL || resp_size == 0) {
            return ESP_ERR_INVALID_ARG;
        }
        if (resp_size > BSP_API_SETTINGS_READ_MAX) {
            return ESP_ERR_INVALID_SIZE;
        }
        size_t bytes_read = 0;
        return bsp_settings_read_file(arg, resp_buf, resp_size, &bytes_read);
    }
    if (strcmp(endpoint, "settings.write") == 0) {
        if (arg == NULL) {
            return ESP_ERR_INVALID_ARG;
        }
        const char *separator = strchr(arg, '\n');
        if (separator == NULL || separator == arg) {
            return ESP_ERR_INVALID_ARG;
        }
        size_t path_len = (size_t)(separator - arg);
        if (path_len >= 128) {
            return ESP_ERR_INVALID_SIZE;
        }
        char path[128];
        memcpy(path, arg, path_len);
        path[path_len] = '\0';
        esp_err_t ret = bsp_settings_write_atomic(path, separator + 1,
                                                  strlen(separator + 1));
        if (ret == ESP_OK) {
            return response_text(resp_buf, resp_size, "ok");
        }
        return ret;
    }
    if (strcmp(endpoint, "console.exec") == 0) {
        if (arg == NULL || resp_buf == NULL || resp_size == 0) {
            return ESP_ERR_INVALID_ARG;
        }
        int command_result = 0;
        esp_err_t ret = bsp_console_exec(arg, resp_buf, resp_size, &command_result);
        if (ret != ESP_OK) {
            return ret;
        }
        return command_result == 0 ? ESP_OK : ESP_FAIL;
    }
    if (strcmp(endpoint, "audio.vol") == 0) {
        int volume = 0;
        esp_err_t ret = parse_percent(arg, &volume);
        if (ret != ESP_OK) {
            return ret;
        }
        ret = bsp_audio_set_volume(volume);
        if (ret == ESP_OK) {
            return response_text(resp_buf, resp_size, "ok");
        }
        return ret;
    }
    if (strcmp(endpoint, "audio.beep") == 0) {
        uint32_t frequency = 0;
        uint32_t duration = 0;
        esp_err_t ret = parse_tone(arg, &frequency, &duration);
        if (ret != ESP_OK) {
            return ret;
        }
        ret = bsp_audio_play_tone(frequency, duration);
        if (ret == ESP_OK) {
            return response_text(resp_buf, resp_size, "ok");
        }
        return ret;
    }
    return ESP_ERR_NOT_FOUND;
}

static const bsp_api_t s_api = {
    .init = bsp_board_init,
    .get_board_rev = api_get_board_rev,
    .power = {
        .set_mode = bsp_power_set_mode,
        .get_mode = bsp_power_get_mode,
        .get_telemetry = bsp_power_get_telemetry,
    },
    .telemetry = {
        .get = bsp_telemetry_get,
        .to_json = bsp_telemetry_to_json,
    },
    .settings = {
        .mount = bsp_settings_mount,
        .read_file = bsp_settings_read_file,
        .write_atomic = bsp_settings_write_atomic,
        .format = bsp_settings_format,
    },
    .console = {
        .init = bsp_console_init,
        .exec = bsp_console_exec,
    },
    .display = {
        .start = bsp_display_start,
        .get_input_dev = bsp_display_get_input_dev,
        .backlight_on = bsp_display_backlight_on,
        .set_brightness = bsp_display_brightness_set,
        .get_status = bsp_display_get_status,
        .aod_enable = bsp_display_aod_enable,
        .aod_disable = bsp_display_aod_disable,
        .lock = bsp_display_lock,
        .unlock = bsp_display_unlock,
    },
    .sdcard = {
        .mount = bsp_sdcard_mount,
        .unmount = bsp_sdcard_unmount,
        .is_mounted = api_sdcard_is_mounted,
    },
    .wifi = {
        .init = bsp_wifi_init,
        .scan = bsp_wifi_scan,
        .connect = bsp_wifi_connect,
        .disconnect = bsp_wifi_disconnect,
        .get_status = bsp_wifi_get_status,
        .get_saved_networks = bsp_wifi_get_saved_networks,
        .forget_network = bsp_wifi_forget_network,
    },
    .audio = {
        .init = bsp_audio_init,
        .speaker_init = bsp_audio_codec_speaker_init,
        .microphone_init = bsp_audio_codec_microphone_init,
        .standby = bsp_audio_standby,
        .set_volume = bsp_audio_set_volume,
        .play_tone = bsp_audio_play_tone,
    },
    .rtc = {
        .init = bsp_rtc_init,
        .get_time = bsp_rtc_get_time,
        .set_time = bsp_rtc_set_time,
        .get_oscillator_stop_flag = bsp_rtc_get_oscillator_stop_flag,
        .set_daily_alarm = bsp_rtc_set_daily_alarm,
        .poll_alarm = bsp_rtc_poll_alarm,
    },
    .invoke = api_invoke,
};

const bsp_api_t *bsp_api_get(void)
{
    return &s_api;
}

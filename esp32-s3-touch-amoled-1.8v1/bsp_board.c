#include "esp_log.h"

#include "bsp/board.h"

static const char *TAG = "bsp_board";
static bool s_initialized;
static bool s_display_started;

esp_err_t bsp_board_init(void)
{
    if (s_initialized) {
        return ESP_OK;
    }

    esp_err_t ret = bsp_power_init();
    if (ret != ESP_OK) {
        return ret;
    }
    bsp_board_revision_t revision = BSP_BOARD_REV_UNKNOWN;
    ret = bsp_board_detect_revision(&revision);
    if (ret != ESP_OK) {
        return ret;
    }
    if (revision != BSP_BOARD_REV_V1) {
        ESP_LOGE(TAG, "Board revision %u is not supported by the SH8601 display path",
                 (unsigned)revision);
        return ESP_ERR_NOT_SUPPORTED;
    }
    ret = bsp_settings_mount();
    if (ret != ESP_OK) {
        return ret;
    }
    if (!s_display_started) {
        if (bsp_display_start() == NULL) {
            return ESP_FAIL;
        }
        s_display_started = true;
    }
    ret = bsp_telemetry_start(1000);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "Start telemetry failed: %s", esp_err_to_name(ret));
        return ret;
    }

    s_initialized = true;
    return ESP_OK;
}

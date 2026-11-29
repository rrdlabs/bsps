/*
 * Board Support Package for the Waveshare ESP32-S3-Touch-AMOLED-1.8 (V1).
 *
 * Hardware abstraction layer for the exact panel used by Soulbyte:
 *   - 368x448 SH8601 QSPI AMOLED (init sequence + brightness via 0x51)
 *   - FT3168/FT5x06 capacitive touch over I2C
 *   - TCA9554PWR IO expander on the shared I2C bus
 *   - ES8311 codec + NS4150B power amplifier on I2S
 *   - 1-bit SDMMC microSD slot
 *   - AXP2101 PMU reachable through bsp_i2c_get_handle()
 *
 * The register sequences, bus flags and LVGL draw-buffer strategy are kept
 * byte-for-byte identical to the proven Soulbyte bring-up. On top of the
 * upstream Waveshare BSP this adds the cold-boot touch retry, the small
 * DMA-capable LVGL draw buffer and the RGB565_SWAPPED colour path required by
 * the SH8601 under LVGL 9, all of which are needed for a glitch-free panel.
 *
 * Derived from the Apache-2.0 licensed Waveshare ESP32 components
 * (bsp/esp32_s3_touch_amoled_1_8).
 */

#include <assert.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>

#include "esp_err.h"
#include "esp_log.h"
#include "esp_check.h"
#include "esp_heap_caps.h"
#include "esp_rom_sys.h"

#include "esp_lcd_panel_ops.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_io_additions.h"
#include "esp_lcd_touch.h"

#include "driver/gpio.h"
#include "driver/i2c_master.h"
#include "driver/i2s_std.h"
#include "driver/sdmmc_host.h"

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "esp_vfs_fat.h"
#include "esp_spiffs.h"

#include "esp_lcd_sh8601.h"
#include "esp_lcd_touch_ft5x06.h"

#include "esp_codec_dev_defaults.h"

#include "bsp/esp32_s3_touch_amoled_1_8.h"
#include "bsp/audio.h"
#include "bsp/display.h"
#include "bsp/touch.h"
#include "bsp_err_check.h"

static const char *TAG = "ESP32-S3-Touch-AMOLED-1.8";

static i2c_master_bus_handle_t i2c_handle = NULL; // I2C Handle
static bool i2c_initialized = false;
static esp_io_expander_handle_t io_expander = NULL; // IO expander tca9554 handle
static lv_indev_t *disp_indev = NULL;
sdmmc_card_t *bsp_sdcard = NULL; // Global uSD card handler
static esp_lcd_touch_handle_t tp = NULL;
static esp_lcd_panel_handle_t panel_handle = NULL; // LCD panel handle
static esp_lcd_panel_io_handle_t io_handle = NULL;
static lv_display_t *display_handle = NULL;
static int display_brightness_percent = -1;
static bool display_is_enabled = false;
static bool display_is_sleeping = false;
static lv_disp_rotation_t display_rotation = LV_DISP_ROT_NONE;

#define BSP_DISPLAY_AOD_SHIFT_INTERVAL_MS (60 * 1000)
#define BSP_DISPLAY_AOD_SHIFT_COUNT       9

static lv_timer_t *aod_shift_timer = NULL;
static lv_obj_t *aod_content_root = NULL;
static int32_t aod_content_x = 0;
static int32_t aod_content_y = 0;
static uint8_t aod_shift_index = 0;

static const int8_t aod_shift_offsets[BSP_DISPLAY_AOD_SHIFT_COUNT][2] = {
    { 2,  0},
    { 2,  2},
    { 0,  2},
    {-2,  2},
    {-2,  0},
    {-2, -2},
    { 0, -2},
    { 2, -2},
    { 0,  0},
};

static i2s_chan_handle_t i2s_tx_chan = NULL;
static i2s_chan_handle_t i2s_rx_chan = NULL;
static const audio_codec_data_if_t *i2s_data_if = NULL; /* Codec data interface */
static esp_codec_dev_handle_t speaker_codec_dev = NULL;
static esp_codec_dev_handle_t microphone_codec_dev = NULL;
static bool speaker_mute_saved = false;
static bool speaker_mute_saved_valid = false;
static bool speaker_codec_mute_saved_valid = false;
static int speaker_amp_level_saved = 0;

#define BSP_I2S_GPIO_CFG       \
    {                          \
        .mclk = BSP_I2S_MCLK,  \
        .bclk = BSP_I2S_SCLK,  \
        .ws = BSP_I2S_LCLK,    \
        .dout = BSP_I2S_DOUT,  \
        .din = BSP_I2S_DSIN,   \
        .invert_flags = {      \
            .mclk_inv = false, \
            .bclk_inv = false, \
            .ws_inv = false,   \
        },                     \
    }

static const sh8601_lcd_init_cmd_t lcd_init_cmds[] = {
    {0x11, (uint8_t[]){0x00}, 0, 120},
    {0x44, (uint8_t[]){0x01, 0xD1}, 2, 0},
    {0x35, (uint8_t[]){0x00}, 1, 0},
    {0x53, (uint8_t[]){0x20}, 1, 10},
    {0x2A, (uint8_t[]){0x00, 0x00, 0x01, 0x6F}, 4, 0},
    {0x2B, (uint8_t[]){0x00, 0x00, 0x01, 0xBF}, 4, 0},
    {0x51, (uint8_t[]){0x00}, 1, 10},
    {0x29, (uint8_t[]){0x00}, 0, 10},
    {0x51, (uint8_t[]){0xFF}, 1, 0},
};

#define BSP_I2S_DUPLEX_MONO_CFG(_sample_rate)                                                        \
    {                                                                                                \
        .clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(_sample_rate),                                         \
        .slot_cfg = I2S_STD_PHILIP_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_MONO), \
        .gpio_cfg = BSP_I2S_GPIO_CFG,                                                                \
    }

/**************************************************************************************************
 *
 * I2C
 *
 **************************************************************************************************/
esp_err_t bsp_i2c_init(void)
{
    /* I2C was initialized before */
    if (i2c_initialized) {
        return ESP_OK;
    }

    i2c_master_bus_config_t i2c_bus_conf = {
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .sda_io_num = BSP_I2C_SDA,
        .scl_io_num = BSP_I2C_SCL,
        .i2c_port = BSP_I2C_NUM,
        /* The TCA9554/FT3168 on this panel need the same pull-ups and input
         * filtering the standalone HAL bus used; without them the expander
         * ACKs a probe but stalls during register access. */
        .glitch_ignore_cnt = 7,
        .flags.enable_internal_pullup = true,
    };
    BSP_ERROR_CHECK_RETURN_ERR(i2c_new_master_bus(&i2c_bus_conf, &i2c_handle));

    i2c_initialized = true;

    return ESP_OK;
}

esp_err_t bsp_i2c_deinit(void)
{
    if (!i2c_initialized || i2c_handle == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    BSP_ERROR_CHECK_RETURN_ERR(i2c_del_master_bus(i2c_handle));
    i2c_initialized = false;
    i2c_handle = NULL;
    return ESP_OK;
}

i2c_master_bus_handle_t bsp_i2c_get_handle(void)
{
    bsp_i2c_init();
    return i2c_handle;
}

/**************************************************************************************************
 *
 * SPIFFS
 *
 **************************************************************************************************/
esp_err_t bsp_spiffs_mount(void)
{
    esp_vfs_spiffs_conf_t conf = {
        .base_path = CONFIG_BSP_SPIFFS_MOUNT_POINT,
        .partition_label = CONFIG_BSP_SPIFFS_PARTITION_LABEL,
        .max_files = CONFIG_BSP_SPIFFS_MAX_FILES,
#ifdef CONFIG_BSP_SPIFFS_FORMAT_ON_MOUNT_FAIL
        .format_if_mount_failed = true,
#else
        .format_if_mount_failed = false,
#endif
    };

    esp_err_t ret_val = esp_vfs_spiffs_register(&conf);

    BSP_ERROR_CHECK_RETURN_ERR(ret_val);

    size_t total = 0, used = 0;
    ret_val = esp_spiffs_info(conf.partition_label, &total, &used);
    if (ret_val != ESP_OK) {
        ESP_LOGE(TAG, "Failed to get SPIFFS partition information (%s)", esp_err_to_name(ret_val));
    } else {
        ESP_LOGI(TAG, "Partition size: total: %u, used: %u",
                 (unsigned)total, (unsigned)used);
    }

    return ret_val;
}

esp_err_t bsp_spiffs_unmount(void)
{
    return esp_vfs_spiffs_unregister(CONFIG_BSP_SPIFFS_PARTITION_LABEL);
}

/**************************************************************************************************
 *
 * uSD card (1-bit SDMMC)
 *
 **************************************************************************************************/
esp_err_t bsp_sdcard_mount(void)
{
    if (bsp_sdcard != NULL) {
        return ESP_OK;
    }

    const esp_vfs_fat_sdmmc_mount_config_t mount_config = {
#ifdef CONFIG_BSP_SD_FORMAT_ON_MOUNT_FAIL
        .format_if_mount_failed = true,
#else
        .format_if_mount_failed = false,
#endif
        .max_files = 5,
        .allocation_unit_size = 16 * 1024};

    const sdmmc_host_t host = SDMMC_HOST_DEFAULT();
    const sdmmc_slot_config_t slot_config = {
        .clk = BSP_SD_CLK,
        .cmd = BSP_SD_CMD,
        .d0 = BSP_SD_D0,
        .d1 = GPIO_NUM_NC,
        .d2 = GPIO_NUM_NC,
        .d3 = GPIO_NUM_NC,
        .d4 = GPIO_NUM_NC,
        .d5 = GPIO_NUM_NC,
        .d6 = GPIO_NUM_NC,
        .d7 = GPIO_NUM_NC,
        .cd = SDMMC_SLOT_NO_CD,
        .wp = SDMMC_SLOT_NO_WP,
        .width = 1,
        .flags = 0,
    };

/* IDF 6.1 renamed FATFS_LONG_FILENAMES to the FATFS_LFN_* mode choice. */
#if defined(CONFIG_FATFS_LONG_FILENAMES)
    /* legacy config retained */
#elif !defined(CONFIG_FATFS_LFN_HEAP) && !defined(CONFIG_FATFS_LFN_STACK)
    ESP_LOGW(TAG, "Warning: Long filenames on SD card are disabled in menuconfig!");
#endif

    return esp_vfs_fat_sdmmc_mount(BSP_SD_MOUNT_POINT, &host, &slot_config, &mount_config, &bsp_sdcard);
}

esp_err_t bsp_sdcard_unmount(void)
{
    if (bsp_sdcard == NULL) {
        return ESP_OK;
    }
    esp_err_t ret = esp_vfs_fat_sdcard_unmount(BSP_SD_MOUNT_POINT, bsp_sdcard);
    if (ret == ESP_OK) {
        bsp_sdcard = NULL;
    }
    return ret;
}

/**************************************************************************************************
 *
 * I2S audio + ES8311 codec
 *
 **************************************************************************************************/
esp_err_t bsp_audio_init(const i2s_std_config_t *i2s_config)
{
    if (i2s_tx_chan && i2s_rx_chan) {
        /* Audio was initialized before */
        return ESP_OK;
    }
    if (i2s_tx_chan != NULL || i2s_rx_chan != NULL || i2s_data_if != NULL) {
        ESP_LOGE(TAG, "Audio initialization is in a partial state");
        return ESP_ERR_INVALID_STATE;
    }

    /* Setup I2S peripheral */
    i2s_chan_config_t chan_cfg = I2S_CHANNEL_DEFAULT_CONFIG(CONFIG_BSP_I2S_NUM, I2S_ROLE_MASTER);
    chan_cfg.auto_clear = true; // Auto clear the legacy data in the DMA buffer
    esp_err_t ret = i2s_new_channel(&chan_cfg, &i2s_tx_chan, &i2s_rx_chan);
    if (ret != ESP_OK) {
        i2s_tx_chan = NULL;
        i2s_rx_chan = NULL;
        return ret;
    }

    /* Setup I2S channels */
    const i2s_std_config_t std_cfg_default = BSP_I2S_DUPLEX_MONO_CFG(22050);
    const i2s_std_config_t *p_i2s_cfg = &std_cfg_default;
    if (i2s_config != NULL) {
        p_i2s_cfg = i2s_config;
    }

    if (i2s_tx_chan != NULL) {
        ret = i2s_channel_init_std_mode(i2s_tx_chan, p_i2s_cfg);
        if (ret == ESP_OK) {
            ret = i2s_channel_enable(i2s_tx_chan);
        }
    }

    if (ret == ESP_OK && i2s_rx_chan != NULL) {
        ret = i2s_channel_init_std_mode(i2s_rx_chan, p_i2s_cfg);
        if (ret == ESP_OK) {
            ret = i2s_channel_enable(i2s_rx_chan);
        }
    }
    if (ret != ESP_OK) {
        if (i2s_rx_chan != NULL) {
            (void)i2s_channel_disable(i2s_rx_chan);
            (void)i2s_del_channel(i2s_rx_chan);
            i2s_rx_chan = NULL;
        }
        if (i2s_tx_chan != NULL) {
            (void)i2s_channel_disable(i2s_tx_chan);
            (void)i2s_del_channel(i2s_tx_chan);
            i2s_tx_chan = NULL;
        }
        return ret;
    }

    audio_codec_i2s_cfg_t i2s_cfg = {
        .port = CONFIG_BSP_I2S_NUM,
        .tx_handle = i2s_tx_chan,
        .rx_handle = i2s_rx_chan,
    };
    i2s_data_if = audio_codec_new_i2s_data(&i2s_cfg);
    if (i2s_data_if == NULL) {
        (void)i2s_channel_disable(i2s_rx_chan);
        (void)i2s_del_channel(i2s_rx_chan);
        (void)i2s_channel_disable(i2s_tx_chan);
        (void)i2s_del_channel(i2s_tx_chan);
        i2s_rx_chan = NULL;
        i2s_tx_chan = NULL;
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

esp_codec_dev_handle_t bsp_audio_codec_speaker_init(void)
{
    if (speaker_codec_dev != NULL) {
        return speaker_codec_dev;
    }

    if (i2s_data_if == NULL) {
        if (bsp_i2c_init() != ESP_OK || bsp_audio_init(NULL) != ESP_OK) {
            return NULL;
        }
    }
    if (i2s_data_if == NULL || i2c_handle == NULL) {
        return NULL;
    }

    const audio_codec_gpio_if_t *gpio_if = audio_codec_new_gpio();
    if (gpio_if == NULL) {
        return NULL;
    }

    audio_codec_i2c_cfg_t i2c_cfg = {
        .port = BSP_I2C_NUM,
        .addr = ES8311_CODEC_DEFAULT_ADDR,
        .bus_handle = i2c_handle,
    };
    const audio_codec_ctrl_if_t *i2c_ctrl_if = audio_codec_new_i2c_ctrl(&i2c_cfg);
    if (i2c_ctrl_if == NULL) {
        audio_codec_delete_gpio_if(gpio_if);
        return NULL;
    }

    esp_codec_dev_hw_gain_t gain = {
        .pa_voltage = 5.0,
        .codec_dac_voltage = 3.3,
    };

    es8311_codec_cfg_t es8311_cfg = {
        .ctrl_if = i2c_ctrl_if,
        .gpio_if = gpio_if,
        .codec_mode = ESP_CODEC_DEV_TYPE_OUT,
        .pa_pin = BSP_POWER_AMP_IO,
        .pa_reverted = false,
        .master_mode = false,
        .use_mclk = true,
        .digital_mic = false,
        .invert_mclk = false,
        .invert_sclk = false,
        .hw_gain = gain,
    };
    const audio_codec_if_t *es8311_dev = es8311_codec_new(&es8311_cfg);
    if (es8311_dev == NULL) {
        audio_codec_delete_ctrl_if(i2c_ctrl_if);
        audio_codec_delete_gpio_if(gpio_if);
        return NULL;
    }

    esp_codec_dev_cfg_t codec_dev_cfg = {
        .dev_type = ESP_CODEC_DEV_TYPE_IN_OUT,
        .codec_if = es8311_dev,
        .data_if = i2s_data_if,
    };
    speaker_codec_dev = esp_codec_dev_new(&codec_dev_cfg);
    if (speaker_codec_dev == NULL) {
        audio_codec_delete_codec_if(es8311_dev);
        audio_codec_delete_ctrl_if(i2c_ctrl_if);
        audio_codec_delete_gpio_if(gpio_if);
    }
    return speaker_codec_dev;
}

esp_err_t bsp_audio_power_save(bool enable)
{
    if (enable) {
        if (speaker_mute_saved_valid) {
            return ESP_OK;
        }

        bool was_muted = false;
        bool codec_was_open = speaker_codec_dev != NULL;
        if (codec_was_open) {
            int codec_ret = esp_codec_dev_get_out_mute(speaker_codec_dev, &was_muted);
            if (codec_ret == ESP_CODEC_DEV_WRONG_STATE) {
                codec_was_open = false;
            } else if (codec_ret != ESP_CODEC_DEV_OK) {
                return ESP_FAIL;
            }
        }
        speaker_amp_level_saved = gpio_get_level(BSP_POWER_AMP_IO);
        esp_err_t gpio_ret = gpio_set_direction(BSP_POWER_AMP_IO, GPIO_MODE_OUTPUT);
        if (gpio_ret != ESP_OK) {
            return gpio_ret;
        }
        speaker_mute_saved = was_muted;
        speaker_codec_mute_saved_valid = codec_was_open;
        if (codec_was_open && !was_muted &&
            esp_codec_dev_set_out_mute(speaker_codec_dev, true) != 0) {
            (void)gpio_set_level(BSP_POWER_AMP_IO, speaker_amp_level_saved);
            speaker_codec_mute_saved_valid = false;
            return ESP_FAIL;
        }
        gpio_ret = gpio_set_level(BSP_POWER_AMP_IO, 0);
        if (gpio_ret != ESP_OK) {
            if (codec_was_open && !was_muted) {
                (void)esp_codec_dev_set_out_mute(speaker_codec_dev, false);
            }
            speaker_codec_mute_saved_valid = false;
            return gpio_ret;
        }
        speaker_mute_saved_valid = true;
        return ESP_OK;
    }

    if (!speaker_mute_saved_valid) {
        return ESP_OK;
    }
    if (speaker_codec_mute_saved_valid && speaker_codec_dev != NULL) {
        int codec_ret = esp_codec_dev_set_out_mute(speaker_codec_dev, speaker_mute_saved);
        if (codec_ret != ESP_CODEC_DEV_OK && codec_ret != ESP_CODEC_DEV_WRONG_STATE) {
            return ESP_FAIL;
        }
    }
    esp_err_t gpio_ret = gpio_set_level(BSP_POWER_AMP_IO, speaker_amp_level_saved);
    if (gpio_ret != ESP_OK) {
        return gpio_ret;
    }

    speaker_mute_saved_valid = false;
    speaker_codec_mute_saved_valid = false;
    return ESP_OK;
}

esp_err_t bsp_audio_standby(void)
{
    esp_err_t codec_ret = ESP_OK;
    if (speaker_codec_dev != NULL && esp_codec_dev_close(speaker_codec_dev) != 0) {
        codec_ret = ESP_FAIL;
    }
    if (microphone_codec_dev != NULL && esp_codec_dev_close(microphone_codec_dev) != 0) {
        codec_ret = ESP_FAIL;
    }
    speaker_mute_saved_valid = false;
    speaker_codec_mute_saved_valid = false;

    ESP_RETURN_ON_ERROR(gpio_set_direction(BSP_POWER_AMP_IO, GPIO_MODE_OUTPUT),
                        TAG, "Configure speaker amplifier shutdown GPIO failed");
    ESP_RETURN_ON_ERROR(gpio_set_level(BSP_POWER_AMP_IO, 0),
                        TAG, "Disable speaker amplifier failed");
    return codec_ret;
}

esp_codec_dev_handle_t bsp_audio_codec_microphone_init(void)
{
    if (microphone_codec_dev != NULL) {
        return microphone_codec_dev;
    }

    if (i2s_data_if == NULL) {
        if (bsp_i2c_init() != ESP_OK || bsp_audio_init(NULL) != ESP_OK) {
            return NULL;
        }
    }
    if (i2s_data_if == NULL || i2c_handle == NULL) {
        return NULL;
    }

    const audio_codec_gpio_if_t *gpio_if = audio_codec_new_gpio();
    if (gpio_if == NULL) {
        return NULL;
    }

    audio_codec_i2c_cfg_t i2c_cfg = {
        .port = BSP_I2C_NUM,
        .addr = ES8311_CODEC_DEFAULT_ADDR,
        .bus_handle = i2c_handle,
    };
    const audio_codec_ctrl_if_t *i2c_ctrl_if = audio_codec_new_i2c_ctrl(&i2c_cfg);
    if (i2c_ctrl_if == NULL) {
        audio_codec_delete_gpio_if(gpio_if);
        return NULL;
    }

    esp_codec_dev_hw_gain_t gain = {
        .pa_voltage = 5.0,
        .codec_dac_voltage = 3.3,
    };

    es8311_codec_cfg_t es8311_cfg = {
        .ctrl_if = i2c_ctrl_if,
        .gpio_if = gpio_if,
        .codec_mode = ESP_CODEC_DEV_WORK_MODE_BOTH,
        .pa_pin = BSP_POWER_AMP_IO,
        .pa_reverted = false,
        .master_mode = false,
        .use_mclk = true,
        .digital_mic = false,
        .invert_mclk = false,
        .invert_sclk = false,
        .hw_gain = gain,
    };

    const audio_codec_if_t *es8311_dev = es8311_codec_new(&es8311_cfg);
    if (es8311_dev == NULL) {
        audio_codec_delete_ctrl_if(i2c_ctrl_if);
        audio_codec_delete_gpio_if(gpio_if);
        return NULL;
    }

    esp_codec_dev_cfg_t codec_es8311_dev_cfg = {
        .dev_type = ESP_CODEC_DEV_TYPE_IN,
        .codec_if = es8311_dev,
        .data_if = i2s_data_if,
    };
    microphone_codec_dev = esp_codec_dev_new(&codec_es8311_dev_cfg);
    if (microphone_codec_dev == NULL) {
        audio_codec_delete_codec_if(es8311_dev);
        audio_codec_delete_ctrl_if(i2c_ctrl_if);
        audio_codec_delete_gpio_if(gpio_if);
    }
    return microphone_codec_dev;
}

esp_err_t bsp_audio_set_volume(int volume_percent)
{
    if (volume_percent < 0 || volume_percent > 100) {
        return ESP_ERR_INVALID_ARG;
    }
    esp_codec_dev_handle_t speaker = bsp_audio_codec_speaker_init();
    if (speaker == NULL) {
        return ESP_FAIL;
    }
    int current_volume = 0;
    int volume_state = esp_codec_dev_get_out_vol(speaker, &current_volume);
    if (volume_state == ESP_CODEC_DEV_OK) {
        return esp_codec_dev_set_out_vol(speaker, volume_percent) == ESP_CODEC_DEV_OK
                   ? ESP_OK
                   : ESP_FAIL;
    }
    if (volume_state != ESP_CODEC_DEV_WRONG_STATE) {
        return ESP_FAIL;
    }

    esp_codec_dev_sample_info_t sample_info = {
        .bits_per_sample = 16,
        .channel = 1,
        .sample_rate = 22050,
    };
    if (esp_codec_dev_open(speaker, &sample_info) != ESP_CODEC_DEV_OK) {
        return ESP_ERR_INVALID_STATE;
    }
    esp_err_t result = esp_codec_dev_set_out_vol(speaker, volume_percent) == ESP_CODEC_DEV_OK
                           ? ESP_OK
                           : ESP_FAIL;
    if (esp_codec_dev_close(speaker) != ESP_CODEC_DEV_OK && result == ESP_OK) {
        result = ESP_FAIL;
    }
    return result;
}

esp_err_t bsp_audio_play_tone(uint32_t frequency_hz, uint32_t duration_ms)
{
    if (frequency_hz < 50 || frequency_hz > 10000 ||
        duration_ms == 0 || duration_ms > 3000) {
        return ESP_ERR_INVALID_ARG;
    }

    esp_codec_dev_handle_t speaker = bsp_audio_codec_speaker_init();
    if (speaker == NULL) {
        return ESP_FAIL;
    }

    esp_codec_dev_sample_info_t sample_info = {
        .bits_per_sample = 16,
        .channel = 1,
        .sample_rate = 22050,
    };
    if (esp_codec_dev_open(speaker, &sample_info) != ESP_CODEC_DEV_OK) {
        return ESP_ERR_INVALID_STATE;
    }

    esp_err_t result = ESP_OK;
    int16_t samples[256];
    const uint32_t total_samples = (22050U * duration_ms) / 1000U;
    uint32_t sample_index = 0;
    float phase = 0.0f;
    const float phase_increment = 6.28318530718f * (float)frequency_hz / 22050.0f;
    while (sample_index < total_samples) {
        uint32_t count = total_samples - sample_index;
        if (count > sizeof(samples) / sizeof(samples[0])) {
            count = sizeof(samples) / sizeof(samples[0]);
        }
        for (uint32_t i = 0; i < count; ++i) {
            samples[i] = (int16_t)(sinf(phase) * 4096.0f);
            phase += phase_increment;
            if (phase >= 6.28318530718f) {
                phase -= 6.28318530718f;
            }
        }
        if (esp_codec_dev_write(speaker, samples, (int)(count * sizeof(samples[0]))) !=
            ESP_CODEC_DEV_OK) {
            result = ESP_FAIL;
            break;
        }
        sample_index += count;
    }

    if (esp_codec_dev_close(speaker) != ESP_CODEC_DEV_OK && result == ESP_OK) {
        result = ESP_FAIL;
    }
    return result;
}

/**************************************************************************************************
 *
 * Display: SH8601 QSPI AMOLED
 *
 **************************************************************************************************/
#define LCD_CMD_BITS (8)
#define LCD_PARAM_BITS (8)
#define LVGL_TICK_PERIOD_MS (CONFIG_BSP_DISPLAY_LVGL_TICK)
#define LVGL_MAX_SLEEP_MS (CONFIG_BSP_DISPLAY_LVGL_MAX_SLEEP)

esp_err_t bsp_display_brightness_init(void)
{
    return bsp_display_brightness_set(50);
}

esp_err_t bsp_display_brightness_set(int brightness_percent)
{
    if (panel_handle == NULL) {
        ESP_LOGE(TAG, "Panel handle is not initialized");
        return ESP_ERR_INVALID_STATE;
    }

    if (brightness_percent < 0 || brightness_percent > 100) {
        ESP_LOGE(TAG, "Invalid brightness percentage. Should be between 0 and 100.");
        return ESP_ERR_INVALID_ARG;
    }

    uint8_t brightness = (uint8_t)(brightness_percent * 255 / 100);

    uint32_t lcd_cmd = 0x51;
    lcd_cmd &= 0xff;
    lcd_cmd <<= 8;
    lcd_cmd |= 0x02 << 24;
    uint8_t param = brightness;
    esp_err_t ret = esp_lcd_panel_io_tx_param(io_handle, lcd_cmd, &param, 1);
    if (ret == ESP_OK) {
        display_brightness_percent = brightness_percent;
    }
    return ret;
}

esp_err_t bsp_display_get_status(bsp_display_status_t *status)
{
    if (status == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    *status = (bsp_display_status_t) {
        .initialized = panel_handle != NULL,
        .enabled = display_is_enabled,
        .sleeping = display_is_sleeping,
        .aod_shift_enabled = aod_shift_timer != NULL,
        .brightness_percent = display_brightness_percent,
        .rotation = (uint8_t)display_rotation,
    };
    return ESP_OK;
}

esp_err_t bsp_display_set_enabled(bool enabled)
{
    if (panel_handle == NULL) {
        ESP_LOGE(TAG, "Panel handle is not initialized");
        return ESP_ERR_INVALID_STATE;
    }

    esp_err_t ret = esp_lcd_panel_disp_on_off(panel_handle, enabled);
    if (ret == ESP_OK) {
        display_is_enabled = enabled;
        if (enabled) {
            display_is_sleeping = false;
        }
    }
    return ret;
}

esp_err_t bsp_display_enter_sleep(void)
{
    if (panel_handle == NULL || io_handle == NULL) {
        ESP_LOGE(TAG, "Panel handle is not initialized");
        return ESP_ERR_INVALID_STATE;
    }

    ESP_RETURN_ON_ERROR(esp_lcd_panel_disp_on_off(panel_handle, false),
                        TAG, "Turn off SH8601 failed");
    const uint32_t sleep_in_cmd = 0x10 | (0x02 << 24);
    ESP_RETURN_ON_ERROR(esp_lcd_panel_io_tx_param(io_handle, sleep_in_cmd, NULL, 0),
                        TAG, "Send SH8601 sleep-in command failed");
    esp_rom_delay_us(120 * 1000);
    display_is_enabled = false;
    display_is_sleeping = true;
    return ESP_OK;
}

esp_err_t bsp_display_exit_sleep(void)
{
    if (panel_handle == NULL) {
        ESP_LOGE(TAG, "Panel handle is not initialized");
        return ESP_ERR_INVALID_STATE;
    }

    ESP_RETURN_ON_ERROR(esp_lcd_panel_init(panel_handle), TAG, "Reinitialize SH8601 failed");
    esp_rom_delay_us(120 * 1000);
    esp_err_t ret = esp_lcd_panel_disp_on_off(panel_handle, true);
    if (ret == ESP_OK) {
        display_is_enabled = true;
        display_is_sleeping = false;
    }
    return ret;
}

esp_err_t bsp_display_backlight_off(void)
{
    ESP_LOGI(TAG, "Backlight off");
    return bsp_display_brightness_set(0);
}

esp_err_t bsp_display_backlight_on(void)
{
    ESP_LOGI(TAG, "Backlight on");
    return bsp_display_brightness_set(100);
}

esp_err_t bsp_display_new(const bsp_display_config_t *config, esp_lcd_panel_handle_t *ret_panel, esp_lcd_panel_io_handle_t *ret_io)
{
    ESP_LOGI(TAG, "Initialize SPI bus");
    const spi_bus_config_t buscfg = SH8601_PANEL_BUS_QSPI_CONFIG(BSP_LCD_PCLK,
                                                                 BSP_LCD_DATA0,
                                                                 BSP_LCD_DATA1,
                                                                 BSP_LCD_DATA2,
                                                                 BSP_LCD_DATA3,
                                                                 BSP_LCD_H_RES * BSP_LCD_V_RES * BSP_LCD_BITS_PER_PIXEL / 8);
    ESP_RETURN_ON_ERROR(spi_bus_initialize(BSP_LCD_SPI_NUM, &buscfg, SPI_DMA_CH_AUTO),
                        TAG, "Initialize display SPI bus failed");

    const esp_lcd_panel_io_spi_config_t io_config = SH8601_PANEL_IO_QSPI_CONFIG(BSP_LCD_CS, NULL, NULL);

    sh8601_vendor_config_t vendor_config = {
        .init_cmds = lcd_init_cmds,
        .init_cmds_size = sizeof(lcd_init_cmds) / sizeof(lcd_init_cmds[0]),
        .flags = {
            .use_qspi_interface = 1,
        },
    };
    ESP_RETURN_ON_ERROR(esp_lcd_new_panel_io_spi((esp_lcd_spi_bus_handle_t)BSP_LCD_SPI_NUM,
                                                 &io_config, &io_handle),
                        TAG, "Create display panel IO failed");
    const esp_lcd_panel_dev_config_t panel_config = {
        .reset_gpio_num = BSP_LCD_RST,
        /* The WIKI instructs LV_COLOR_16_SWAP=1, the Arduino flush uses
         * draw16bitBeRGBBitmap(), and the native ESP-IDF colour-bar example
         * pairs LCD_RGB_ELEMENT_ORDER_RGB with SPI_SWAP_DATA_TX(). All three
         * mean the panel expects big-endian RGB565. The RGB565_SWAPPED LVGL
         * format in bsp_display_lcd_init() performs the equivalent swap. */
        .rgb_ele_order = LCD_RGB_ELEMENT_ORDER_RGB,
        .bits_per_pixel = BSP_LCD_BITS_PER_PIXEL,
        .vendor_config = &vendor_config,
    };
    ESP_RETURN_ON_ERROR(esp_lcd_new_panel_sh8601(io_handle, &panel_config, &panel_handle),
                        TAG, "Create SH8601 panel failed");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_reset(panel_handle), TAG, "Reset SH8601 panel failed");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_init(panel_handle), TAG, "Initialize SH8601 panel failed");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_disp_on_off(panel_handle, true),
                        TAG, "Turn on SH8601 display failed");
    display_is_enabled = true;
    display_is_sleeping = false;

    if (ret_panel) {
        *ret_panel = panel_handle;
    }
    if (ret_io) {
        *ret_io = io_handle;
    }
    return ESP_OK;
}

/**************************************************************************************************
 *
 * Touch: FT3168 / FT5x06
 *
 **************************************************************************************************/
esp_err_t bsp_touch_new(const bsp_touch_config_t *config, esp_lcd_touch_handle_t *ret_touch)
{
    /* Initialize I2C */
    BSP_ERROR_CHECK_RETURN_ERR(bsp_i2c_init());

    /* Initialize touch */
    const esp_lcd_touch_config_t tp_cfg = {
        .x_max = BSP_LCD_H_RES,
        .y_max = BSP_LCD_V_RES,
        .rst_gpio_num = BSP_LCD_TOUCH_RST, // Shared with LCD reset
        .int_gpio_num = BSP_LCD_TOUCH_INT,
        .levels = {
            .reset = 0,
            .interrupt = 0,
        },
        .flags = {
            .swap_xy = 0,
            .mirror_x = 0,
            .mirror_y = 0,
        },
    };
    esp_lcd_panel_io_handle_t tp_io_handle = NULL;
    esp_lcd_panel_io_i2c_config_t tp_io_config = ESP_LCD_TOUCH_IO_I2C_FT5x06_CONFIG();
    tp_io_config.scl_speed_hz = CONFIG_BSP_I2C_CLK_SPEED_HZ;
    ESP_RETURN_ON_ERROR(esp_lcd_new_panel_io_i2c(i2c_handle, &tp_io_config, &tp_io_handle), TAG, "");
    return esp_lcd_touch_new_i2c_ft5x06(tp_io_handle, &tp_cfg, ret_touch);
}

/**************************************************************************************************
 *
 * IO expander: TCA9554
 *
 **************************************************************************************************/
esp_io_expander_handle_t bsp_io_expander_init(void)
{
    BSP_ERROR_CHECK_RETURN_ERR(bsp_i2c_init());
    if (!io_expander) {
        BSP_ERROR_CHECK_RETURN_NULL(esp_io_expander_new_i2c_tca9554(i2c_handle, BSP_IO_EXPANDER_I2C_ADDRESS, &io_expander));
    }
    return io_expander;
}

/**************************************************************************************************
 *
 * LVGL glue
 *
 **************************************************************************************************/
static lv_display_t *bsp_display_lcd_init(void)
{
    bsp_display_config_t disp_config = {0};

    BSP_ERROR_CHECK_RETURN_NULL(bsp_display_new(&disp_config, &panel_handle, &io_handle));

    int buffer_size = 0;
#if CONFIG_BSP_DISPLAY_LVGL_AVOID_TEAR
    buffer_size = BSP_LCD_H_RES * BSP_LCD_V_RES;
#else
    /* Small DMA-capable draw buffer: a 100-line PSRAM buffer needed a
     * per-flush internal temp copy that exhausted DMA heap and corrupted
     * alternate scanlines on the SH8601. */
    buffer_size = BSP_LCD_H_RES * CONFIG_BSP_LCD_RGB_BOUNCE_BUFFER_HEIGHT;
#endif /* CONFIG_BSP_DISPLAY_LVGL_AVOID_TEAR */

    const lvgl_port_display_cfg_t disp_cfg = {
        .io_handle = io_handle,
        .panel_handle = panel_handle,
        .buffer_size = buffer_size,

        .monochrome = false,
        .hres = BSP_LCD_H_RES,
        .vres = BSP_LCD_V_RES,
#if LVGL_VERSION_MAJOR >= 9
        /* The scene compositor stores its canvas as RGB565_SWAPPED and performs
         * exactly one byte swap in its logical -> canvas blit. Keep the LVGL
         * display in the same format so the flush callback sends big-endian
         * RGB565 directly to the SH8601. */
        .color_format = LV_COLOR_FORMAT_RGB565_SWAPPED,
#endif

        .rotation = {
            .swap_xy = false,
            .mirror_x = false,
            .mirror_y = false,
        },
        .flags = {
            .sw_rotate = true,
            /* An explicitly DMA-capable, aligned draw buffer avoids
             * esp_lvgl_port's per-flush temp copy, which exhausted the
             * internal DMA heap and produced alternating corrupted slices. */
            .buff_dma = true,
            .buff_spiram = false,
#if CONFIG_BSP_DISPLAY_LVGL_FULL_REFRESH
            .full_refresh = 1,
#elif CONFIG_BSP_DISPLAY_LVGL_DIRECT_MODE
            .direct_mode = 1,
#endif
#if LVGL_VERSION_MAJOR >= 9
            /* The swap happens once, in scene_renderer's blit and in LVGL's
             * RGB565_SWAPPED rendering. Enabling esp_lvgl_port's swap_bytes as
             * well would double-swap and rotate the channels. */
            .swap_bytes = false,
#endif
        }};
    const lvgl_port_display_rgb_cfg_t rgb_cfg = {
        .flags = {
#if CONFIG_BSP_LCD_RGB_BOUNCE_BUFFER_MODE
            .bb_mode = 1,
#else
            .bb_mode = 0,
#endif
#if CONFIG_BSP_DISPLAY_LVGL_AVOID_TEAR
            .avoid_tearing = true,
#else
            .avoid_tearing = false,
#endif
        }};

#if CONFIG_BSP_LCD_RGB_BOUNCE_BUFFER_MODE
    ESP_LOGW(TAG, "CONFIG_BSP_LCD_RGB_BOUNCE_BUFFER_MODE");
#endif

    return lvgl_port_add_disp_rgb(&disp_cfg, &rgb_cfg);
}

static void bsp_display_aod_shift_cb(lv_timer_t *timer)
{
    (void)timer;

    aod_shift_index = (aod_shift_index + 1) % BSP_DISPLAY_AOD_SHIFT_COUNT;
    lv_obj_set_pos(aod_content_root,
                   aod_content_x + aod_shift_offsets[aod_shift_index][0],
                   aod_content_y + aod_shift_offsets[aod_shift_index][1]);
}

esp_err_t bsp_display_aod_enable(lv_obj_t *content_root)
{
    if (display_handle == NULL) {
        ESP_LOGE(TAG, "Display must be initialized before enabling AOD");
        return ESP_ERR_INVALID_STATE;
    }
    if (content_root == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (aod_shift_timer != NULL) {
        ESP_LOGE(TAG, "AOD is already enabled");
        return ESP_ERR_INVALID_STATE;
    }

    aod_content_x = lv_obj_get_x(content_root);
    aod_content_y = lv_obj_get_y(content_root);
    aod_content_root = content_root;
    aod_shift_index = 0;
    aod_shift_timer = lv_timer_create(bsp_display_aod_shift_cb,
                                      BSP_DISPLAY_AOD_SHIFT_INTERVAL_MS, NULL);
    if (aod_shift_timer == NULL) {
        aod_content_root = NULL;
        ESP_LOGE(TAG, "Failed to create AOD shift timer");
        return ESP_ERR_NO_MEM;
    }

    lv_obj_set_pos(aod_content_root,
                   aod_content_x + aod_shift_offsets[aod_shift_index][0],
                   aod_content_y + aod_shift_offsets[aod_shift_index][1]);
    return ESP_OK;
}

esp_err_t bsp_display_aod_disable(void)
{
    if (aod_shift_timer != NULL) {
#if LVGL_VERSION_MAJOR >= 9
        lv_timer_delete(aod_shift_timer);
#else
        lv_timer_del(aod_shift_timer);
#endif
        aod_shift_timer = NULL;
    }

    if (aod_content_root != NULL) {
        lv_obj_set_pos(aod_content_root, aod_content_x, aod_content_y);
        aod_content_root = NULL;
    }

    aod_shift_index = 0;
    return ESP_OK;
}

static lv_indev_t *bsp_display_indev_init(lv_display_t *disp)
{
    /* FT5x06 occasionally fails its first I2C probe after a cold reset.
     * Retry briefly, then let the display come up without touch instead of
     * aborting the whole firmware. */
    esp_err_t touch_err = ESP_FAIL;
    for (int attempt = 0; attempt < 3 && touch_err != ESP_OK; ++attempt) {
        touch_err = bsp_touch_new(NULL, &tp);
        if (touch_err != ESP_OK) {
            vTaskDelay(pdMS_TO_TICKS(50));
        }
    }
    if (touch_err != ESP_OK) {
        ESP_LOGW(TAG, "Touch controller unavailable (%s); display only",
                 esp_err_to_name(touch_err));
        return NULL;
    }

    /* Add touch input (for selected screen) */
    const lvgl_port_touch_cfg_t touch_cfg = {
        .disp = disp,
        .handle = tp,
    };

    return lvgl_port_add_touch(&touch_cfg);
}

/**************************************************************************************************
 *
 * Display Function
 *
 **************************************************************************************************/
lv_display_t *bsp_display_start(void)
{
    bsp_display_cfg_t cfg = {
        .lvgl_port_cfg = ESP_LVGL_PORT_INIT_CONFIG(),
        .buffer_size = BSP_LCD_DRAW_BUFF_SIZE,
        .double_buffer = BSP_LCD_DRAW_BUFF_DOUBLE,
        .flags = {
            .buff_dma = false,
            .buff_spiram = true,
        }};
    /* Keep the renderer on APP_CPU so PRO_CPU idle/Wi-Fi work is not starved. */
    cfg.lvgl_port_cfg.task_affinity = 1;
    return bsp_display_start_with_config(&cfg);
}

lv_display_t *bsp_display_start_with_config(const bsp_display_cfg_t *cfg)
{
    lv_display_t *disp = NULL;

    assert(cfg != NULL);
    ESP_LOGI(TAG, "DMA heap before display: free=%u largest=%u (buf=%u)",
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA),
             (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA),
             (unsigned)cfg->buffer_size);
    BSP_ERROR_CHECK_RETURN_NULL(lvgl_port_init(&cfg->lvgl_port_cfg));

    BSP_NULL_CHECK(disp = bsp_display_lcd_init(), NULL);
    display_handle = disp;

    disp_indev = bsp_display_indev_init(disp);
    if (disp_indev == NULL) {
        ESP_LOGW(TAG, "No touch input device; continuing with display only");
    }

    BSP_ERROR_CHECK_RETURN_NULL(bsp_display_brightness_init());

    return disp;
}

lv_indev_t *bsp_display_get_input_dev(void)
{
    return disp_indev;
}

void bsp_display_rotate(lv_display_t *disp, lv_disp_rotation_t rotation)
{
    lv_disp_set_rotation(disp, rotation);
    if (disp == display_handle) {
        display_rotation = rotation;
    }
}

bool bsp_display_lock(uint32_t timeout_ms)
{
    return lvgl_port_lock(timeout_ms);
}

void bsp_display_unlock(void)
{
    lvgl_port_unlock();
}

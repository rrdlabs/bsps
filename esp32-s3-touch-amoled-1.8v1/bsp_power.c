#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

#include "esp_check.h"
#include "esp_log.h"
#include "esp_pm.h"
#include "esp_sleep.h"
#include "esp_rom_sys.h"

#include "driver/gpio.h"
#include "driver/i2c_master.h"
#include "driver/rtc_io.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "ulp_riscv.h"

#include "bsp/audio.h"
#include "bsp/config.h"
#include "bsp/display.h"
#include "bsp/esp32_s3_touch_amoled_1_8.h"
#include "bsp/power.h"
#include "bsp/settings.h"
#include "bsp/telemetry.h"
#include "ulp_bsp_power.h"

extern const uint8_t ulp_bsp_power_bin_start[] asm("_binary_ulp_bsp_power_bin_start");
extern const uint8_t ulp_bsp_power_bin_end[] asm("_binary_ulp_bsp_power_bin_end");

static const char *TAG = "bsp_power";

#define AXP2101_REG_STATUS0       0x00
#define AXP2101_REG_STATUS1       0x01
#define AXP2101_REG_SHUTDOWN      0x10
#define AXP2101_REG_CHARGE_CONTROL 0x18
#define AXP2101_REG_BACKUP_CHARGE_TERMINATION 0x6A
#define AXP2101_REG_SLEEP_CTRL    0x26
#define AXP2101_REG_LDO_ENABLE    0x90
#define AXP2101_REG_BAT_VOLT_H    0x34
#define AXP2101_REG_VBUS_VOLT_H   0x38
#define AXP2101_REG_SYSTEM_VOLT_H 0x3A
#define AXP2101_REG_IRQ_ENABLE1   0x41
#define AXP2101_REG_IRQ_STATUS1   0x49
#define AXP2101_IRQ_PKEY_SHORT    0x08
#define AXP2101_IRQ_PKEY_LONG     0x04
#define AXP2101_CHARGE_ENABLE     0x02
#define BSP_BATTERY_SAVER_CAP_PERCENT 85
#define BSP_BATTERY_SAVER_RESUME_PERCENT 80
#define BSP_BATTERY_SAVER_CHECK_INTERVAL_TICKS pdMS_TO_TICKS(5000)
#define BSP_LOW_BATTERY_WARNING_PERCENT 5
#define AXP2101_LDOS_ACTIVE       0x3F
#define AXP2101_LDOS_AOD          0x2B
#define AXP2101_LDOS_EXPANDER     0x01
#define TCA9554_OUTPUT_ACTIVE     0x07
#define TCA9554_OUTPUT_SLEEP      0x00
#define BSP_SLEEP_WAKE_GPIO       GPIO_NUM_0
#define BSP_SLEEP_GRACE_US        ((uint64_t)BSP_CONFIG_POWER_SLEEP_GRACE_SECONDS * 1000000ULL)
#define BSP_BATTERY_MONITOR_INTERVAL_TICKS \
    pdMS_TO_TICKS(BSP_CONFIG_POWER_BATTERY_MONITOR_INTERVAL_SECONDS * 1000)
#if BSP_CONFIG_POWER_DEEP_SLEEP
#define BSP_ULP_SAMPLE_PERIOD_US  ((uint32_t)BSP_CONFIG_POWER_ULP_SAMPLE_INTERVAL_SECONDS * 1000000UL)
#endif

static i2c_master_dev_handle_t pmu_device = NULL;
static esp_io_expander_handle_t expander_handle = NULL;
static bool pmu_initialized = false;
static bool touch_wakeup_enabled = false;
static bool sleep_wakeup_enabled = false;
static bool display_sleeping = false;
#if BSP_CONFIG_POWER_DEEP_SLEEP
static bool ulp_started = false;
#endif
static bsp_power_mode_t current_mode = BSP_PWR_ACTIVE;
static lv_obj_t *aod_content = NULL;
static int active_brightness_percent = -1;
static TaskHandle_t battery_monitor_task = NULL;
static bool battery_monitor_started = false;
static bsp_power_shutdown_prepare_cb_t battery_shutdown_prepare_cb = NULL;
static void *battery_shutdown_prepare_ctx = NULL;

static bool wakeup_causes_include(uint32_t causes, esp_sleep_wakeup_cause_t cause)
{
    return (causes & (1U << cause)) != 0;
}

static void battery_monitor_task_main(void *arg);
static esp_err_t power_off(void);

static esp_err_t pmu_read(uint8_t reg, uint8_t *value)
{
    return i2c_master_transmit_receive(pmu_device, &reg, sizeof(reg),
                                       value, sizeof(*value), 1000);
}

static esp_err_t pmu_write(uint8_t reg, uint8_t value)
{
    const uint8_t data[] = {reg, value};
    return i2c_master_transmit(pmu_device, data, sizeof(data), 1000);
}

static esp_err_t parse_brightness_setting(const char *text, int *brightness_percent)
{
    if (text == NULL || brightness_percent == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    char *end = NULL;
    long parsed = strtol(text, &end, 10);
    if (end == text || parsed < 0 || parsed > 100) {
        return ESP_ERR_INVALID_RESPONSE;
    }
    while (*end == ' ' || *end == '\t' || *end == '\r' || *end == '\n') {
        ++end;
    }
    if (*end != '\0') {
        return ESP_ERR_INVALID_RESPONSE;
    }
    *brightness_percent = (int)parsed;
    return ESP_OK;
}

static esp_err_t write_brightness_setting(int brightness_percent)
{
    char text[5];
    int length = snprintf(text, sizeof(text), "%d\n", brightness_percent);
    if (length < 0 || (size_t)length >= sizeof(text)) {
        return ESP_FAIL;
    }
    return bsp_settings_write_atomic(BSP_SETTINGS_DISPLAY_BRIGHTNESS_PATH,
                                     text, (size_t)length);
}

static esp_err_t load_brightness_setting(int fallback_percent, int *brightness_percent)
{
    ESP_RETURN_ON_ERROR(bsp_settings_mount(), TAG, "Mount settings for brightness restore failed");

    char text[8];
    esp_err_t ret = bsp_settings_read_file(BSP_SETTINGS_DISPLAY_BRIGHTNESS_PATH,
                                           text, sizeof(text), NULL);
    if (ret == ESP_ERR_NOT_FOUND) {
        int initial = fallback_percent >= 0 && fallback_percent <= 100
                          ? fallback_percent
                          : 50;
        ESP_RETURN_ON_ERROR(write_brightness_setting(initial),
                            TAG, "Initialize stored display brightness failed");
        *brightness_percent = initial;
        ESP_LOGI(TAG, "Initialized stored display brightness to %d%%", initial);
        return ESP_OK;
    }
    ESP_RETURN_ON_ERROR(ret, TAG, "Read stored display brightness failed");
    ESP_RETURN_ON_ERROR(parse_brightness_setting(text, brightness_percent),
                        TAG, "Stored display brightness is invalid");
    return ESP_OK;
}

static esp_err_t save_brightness_before_transition(void)
{
    int brightness = active_brightness_percent;
    if (current_mode != BSP_PWR_AOD || brightness < 0) {
        bsp_display_status_t status;
        ESP_RETURN_ON_ERROR(bsp_display_get_status(&status), TAG, "Read display status failed");
        if (status.brightness_percent < 0) {
            return ESP_ERR_INVALID_STATE;
        }
        brightness = status.brightness_percent;
    }

    ESP_RETURN_ON_ERROR(bsp_settings_mount(), TAG, "Mount settings to save brightness failed");

    char text[8];
    int stored_brightness = -1;
    esp_err_t ret = bsp_settings_read_file(BSP_SETTINGS_DISPLAY_BRIGHTNESS_PATH,
                                           text, sizeof(text), NULL);
    if (ret == ESP_OK) {
        ret = parse_brightness_setting(text, &stored_brightness);
        if (ret != ESP_OK) {
            ESP_LOGE(TAG, "Stored display brightness is invalid; refusing to overwrite it");
            return ret;
        }
    } else if (ret != ESP_ERR_NOT_FOUND) {
        ESP_LOGE(TAG, "Read stored display brightness failed: %s", esp_err_to_name(ret));
        return ret;
    }

    if (stored_brightness != brightness) {
        ESP_RETURN_ON_ERROR(write_brightness_setting(brightness),
                            TAG, "Persist current display brightness failed");
        ESP_LOGI(TAG, "Saved display brightness %d%% before power transition", brightness);
    }
    active_brightness_percent = brightness;
    return ESP_OK;
}

static esp_err_t expander_set_outputs(uint8_t value)
{
    if (expander_handle == NULL) {
        expander_handle = bsp_io_expander_init();
        if (expander_handle == NULL) {
            return ESP_FAIL;
        }
    }

    return esp_io_expander_set_level(expander_handle, 0x07, value != 0);
}

static esp_err_t pmu_update_bits(uint8_t reg, uint8_t mask, uint8_t value)
{
    uint8_t current = 0;
    ESP_RETURN_ON_ERROR(pmu_read(reg, &current), TAG, "Read PMU register 0x%02x failed", reg);
    current = (current & (uint8_t)~mask) | (value & mask);
    return pmu_write(reg, current);
}

static esp_err_t configure_backup_battery_charger(void)
{
#if BSP_CONFIG_POWER_BACKUP_BATTERY_CHARGER
    ESP_RETURN_ON_ERROR(pmu_write(AXP2101_REG_BACKUP_CHARGE_TERMINATION, 0x04),
                        TAG, "Set 3.0 V backup-cell charge termination failed");
    ESP_RETURN_ON_ERROR(pmu_update_bits(AXP2101_REG_CHARGE_CONTROL, 0x04, 0x04),
                        TAG, "Enable 100 uA backup-cell charging failed");
    ESP_LOGW(TAG, "AXP2101 backup-cell charging enabled for a rechargeable cell");
#endif
    return ESP_OK;
}

static esp_err_t pmu_read_voltage(uint8_t high_reg, uint16_t *millivolts)
{
    uint8_t high = 0;
    uint8_t low = 0;
    ESP_RETURN_ON_ERROR(pmu_read(high_reg, &high), TAG, "Read PMU voltage high byte failed");
    ESP_RETURN_ON_ERROR(pmu_read(high_reg + 1, &low), TAG, "Read PMU voltage low byte failed");
    *millivolts = ((uint16_t)(high & 0x1F) << 8) | low;
    return ESP_OK;
}

static uint8_t battery_percent_for_user(uint8_t raw_percent)
{
#if BSP_CONFIG_POWER_BATTERY_SAVER
    uint16_t mapped_percent = ((uint16_t)raw_percent * 100 +
                               BSP_BATTERY_SAVER_CAP_PERCENT / 2) /
                              BSP_BATTERY_SAVER_CAP_PERCENT;
    return mapped_percent > 100 ? 100 : (uint8_t)mapped_percent;
#else
    return raw_percent;
#endif
}

static esp_err_t battery_saver_update(const bsp_power_telemetry_t *telemetry)
{
#if BSP_CONFIG_POWER_BATTERY_SAVER
    if (!telemetry->vbus_connected) {
        return ESP_OK;
    }

    uint8_t charge_control = 0;
    ESP_RETURN_ON_ERROR(pmu_read(AXP2101_REG_CHARGE_CONTROL, &charge_control),
                        TAG, "Read charger control failed");
    if (telemetry->battery_percent_raw >= BSP_BATTERY_SAVER_CAP_PERCENT &&
        (charge_control & AXP2101_CHARGE_ENABLE) != 0) {
        ESP_LOGI(TAG, "Battery reached %u%%; pausing AXP2101 charging",
                 telemetry->battery_percent_raw);
        return pmu_write(AXP2101_REG_CHARGE_CONTROL,
                         charge_control & (uint8_t)~AXP2101_CHARGE_ENABLE);
    }
    if (telemetry->battery_percent_raw <= BSP_BATTERY_SAVER_RESUME_PERCENT &&
        (charge_control & AXP2101_CHARGE_ENABLE) == 0) {
        ESP_LOGI(TAG, "Battery fell to %u%%; resuming AXP2101 charging",
                 telemetry->battery_percent_raw);
        return pmu_write(AXP2101_REG_CHARGE_CONTROL,
                         charge_control | AXP2101_CHARGE_ENABLE);
    }
#else
    (void)telemetry;
#endif
    return ESP_OK;
}

static esp_err_t configure_cpu_power(bool active)
{
#if defined(CONFIG_PM_ENABLE) && CONFIG_PM_ENABLE
    const esp_pm_config_t config = {
        .max_freq_mhz = 240,
        .min_freq_mhz = active ? 240 : 80,
        .light_sleep_enable = !active,
    };
    return esp_pm_configure(&config);
#else
    (void)active;
    return ESP_ERR_NOT_SUPPORTED;
#endif
}

static esp_err_t touch_wakeup_enable(void)
{
    if (touch_wakeup_enabled) {
        return ESP_OK;
    }

    ESP_RETURN_ON_ERROR(gpio_wakeup_enable(BSP_LCD_TOUCH_INT, GPIO_INTR_LOW_LEVEL),
                        TAG, "Enable touch GPIO wake failed");
    esp_err_t ret = esp_sleep_enable_gpio_wakeup();
    if (ret != ESP_OK) {
        (void)gpio_wakeup_disable(BSP_LCD_TOUCH_INT);
        return ret;
    }
    touch_wakeup_enabled = true;
    return ESP_OK;
}

static esp_err_t sleep_wakeup_enable(void)
{
    if (sleep_wakeup_enabled) {
        return ESP_OK;
    }

    const gpio_config_t wake_gpio_config = {
        .pin_bit_mask = 1ULL << BSP_SLEEP_WAKE_GPIO,
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    ESP_RETURN_ON_ERROR(gpio_config(&wake_gpio_config), TAG, "Configure BOOT wake GPIO failed");
    ESP_RETURN_ON_ERROR(gpio_wakeup_enable(BSP_SLEEP_WAKE_GPIO, GPIO_INTR_LOW_LEVEL),
                        TAG, "Enable BOOT GPIO wake failed");
    esp_err_t ret = esp_sleep_enable_gpio_wakeup();
    if (ret != ESP_OK) {
        (void)gpio_wakeup_disable(BSP_SLEEP_WAKE_GPIO);
        return ret;
    }
    sleep_wakeup_enabled = true;
    return ESP_OK;
}

static esp_err_t touch_wakeup_disable(void)
{
    if (!touch_wakeup_enabled) {
        return ESP_OK;
    }

    ESP_RETURN_ON_ERROR(gpio_wakeup_disable(BSP_LCD_TOUCH_INT),
                        TAG, "Disable touch GPIO wake failed");
    touch_wakeup_enabled = false;
    return ESP_OK;
}

static esp_err_t sleep_wakeup_disable(void)
{
    if (!sleep_wakeup_enabled) {
        return ESP_OK;
    }

    ESP_RETURN_ON_ERROR(gpio_wakeup_disable(BSP_SLEEP_WAKE_GPIO),
                        TAG, "Disable BOOT GPIO wake failed");
    sleep_wakeup_enabled = false;
    return ESP_OK;
}

static esp_err_t peripheral_rails_disable(void)
{
    ESP_RETURN_ON_ERROR(pmu_write(AXP2101_REG_LDO_ENABLE, AXP2101_LDOS_EXPANDER),
                        TAG, "Keep TCA9554 rail on while shutting down display rails failed");
    esp_rom_delay_us(5 * 1000);
    ESP_RETURN_ON_ERROR(expander_set_outputs(TCA9554_OUTPUT_SLEEP),
                        TAG, "Drive display and touch outputs low failed");
    return pmu_write(AXP2101_REG_LDO_ENABLE, 0x00);
}

static esp_err_t apply_active_mode(void)
{
    bsp_display_status_t display_status;
    ESP_RETURN_ON_ERROR(bsp_display_get_status(&display_status),
                        TAG, "Read display status before ACTIVE failed");
    int fallback_brightness = active_brightness_percent >= 0
                                  ? active_brightness_percent
                                  : display_status.brightness_percent;
    if (display_sleeping && active_brightness_percent < 0) {
        fallback_brightness = -1;
    }
    int restore_brightness = 0;
    ESP_RETURN_ON_ERROR(load_brightness_setting(fallback_brightness, &restore_brightness),
                        TAG, "Load stored display brightness for ACTIVE failed");

    esp_err_t ret = pmu_write(AXP2101_REG_LDO_ENABLE, AXP2101_LDOS_ACTIVE);
    if (ret != ESP_OK) {
        return ret;
    }
    esp_rom_delay_us(20 * 1000);

    ret = expander_set_outputs(TCA9554_OUTPUT_ACTIVE);
    if (ret != ESP_OK) {
        return ret;
    }
    esp_rom_delay_us(10 * 1000);

    ret = pmu_update_bits(AXP2101_REG_SLEEP_CTRL, 0x01, 0x00);
    if (ret != ESP_OK) {
        return ret;
    }

    if (!bsp_display_lock(0)) {
        return ESP_ERR_INVALID_STATE;
    }

    ret = bsp_display_aod_disable();
    if (ret == ESP_OK && display_sleeping) {
        ret = bsp_display_exit_sleep();
        if (ret == ESP_OK) {
            display_sleeping = false;
        }
    }
    if (ret == ESP_OK) {
        ret = bsp_display_set_enabled(true);
    }
    if (ret == ESP_OK) {
        ret = bsp_display_brightness_set(restore_brightness);
    }
    bsp_display_unlock();
    if (ret != ESP_OK) {
        return ret;
    }

    ret = bsp_audio_power_save(false);
    if (ret != ESP_OK) {
        return ret;
    }
    ret = touch_wakeup_disable();
    if (ret != ESP_OK) {
        return ret;
    }
    ret = sleep_wakeup_disable();
    if (ret != ESP_OK) {
        return ret;
    }
    ret = configure_cpu_power(true);
    if (ret != ESP_OK) {
        return ret;
    }

    current_mode = BSP_PWR_ACTIVE;
    aod_content = NULL;
    active_brightness_percent = restore_brightness;
    bsp_telemetry_notify_power_mode_changed();
    return ESP_OK;
}

static void recover_active_after_error(void)
{
    esp_err_t ret = sleep_wakeup_disable();
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "Power-mode rollback could not disable button wake: %s", esp_err_to_name(ret));
    }

    ret = pmu_update_bits(AXP2101_REG_SLEEP_CTRL, 0x01, 0x00);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "Power-mode rollback could not clear PMU sleep: %s", esp_err_to_name(ret));
    }

    ret = apply_active_mode();
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "Power-mode rollback could not restore active state: %s", esp_err_to_name(ret));
    }
}

static esp_err_t enter_light_sleep(void)
{
    ESP_RETURN_ON_ERROR(save_brightness_before_transition(),
                        TAG, "Save display brightness before SLEEP failed");

    if (!bsp_display_lock(0)) {
        return ESP_ERR_INVALID_STATE;
    }

    esp_err_t ret = bsp_display_aod_disable();
    if (ret == ESP_OK) {
        ret = bsp_display_brightness_set(0);
    }
    if (ret == ESP_OK) {
        ret = bsp_display_enter_sleep();
        if (ret == ESP_OK) {
            display_sleeping = true;
        }
    }
    bsp_display_unlock();
    if (ret != ESP_OK) {
        return ret;
    }

    ret = bsp_audio_standby();
    if (ret != ESP_OK) {
        recover_active_after_error();
        return ret;
    }

    current_mode = BSP_PWR_SLEEP;
    bsp_telemetry_notify_power_mode_changed();
    ret = bsp_sdcard_unmount();
    if (ret != ESP_OK) {
        recover_active_after_error();
        return ret;
    }

    ret = touch_wakeup_disable();
    if (ret != ESP_OK) {
        recover_active_after_error();
        return ret;
    }

    ret = sleep_wakeup_enable();
    if (ret != ESP_OK) {
        recover_active_after_error();
        return ret;
    }
    if (gpio_get_level(BSP_SLEEP_WAKE_GPIO) == 0) {
        ESP_LOGW(TAG, "BOOT wake GPIO is already active; refusing immediate wake loop");
        recover_active_after_error();
        return ESP_ERR_INVALID_STATE;
    }
    ret = esp_sleep_enable_timer_wakeup(BSP_SLEEP_GRACE_US);
    if (ret != ESP_OK) {
        recover_active_after_error();
        return ret;
    }
    ret = peripheral_rails_disable();
    if (ret != ESP_OK) {
        recover_active_after_error();
        return ret;
    }
    ret = pmu_update_bits(AXP2101_REG_SLEEP_CTRL, 0x01, 0x01);
    if (ret != ESP_OK) {
        recover_active_after_error();
        return ret;
    }
    ret = configure_cpu_power(false);
    if (ret != ESP_OK) {
        recover_active_after_error();
        return ret;
    }

    ESP_LOGI(TAG, "Entering light sleep for %d seconds; GPIO0 wakes early",
             BSP_CONFIG_POWER_SLEEP_GRACE_SECONDS);
    ret = esp_light_sleep_start();
    uint32_t wake_causes = esp_sleep_get_wakeup_causes();

    esp_err_t wake_disable_ret = sleep_wakeup_disable();
    if (wake_disable_ret != ESP_OK) {
        ESP_LOGE(TAG, "Failed to disable button wake after sleep: %s", esp_err_to_name(wake_disable_ret));
    }
    esp_err_t timer_disable_ret = esp_sleep_disable_wakeup_source(ESP_SLEEP_WAKEUP_TIMER);
    if (timer_disable_ret != ESP_OK) {
        ESP_LOGE(TAG, "Failed to disable grace timer wake: %s", esp_err_to_name(timer_disable_ret));
    }
    esp_err_t gpio_source_disable_ret = esp_sleep_disable_wakeup_source(ESP_SLEEP_WAKEUP_GPIO);
    if (gpio_source_disable_ret != ESP_OK) {
        ESP_LOGE(TAG, "Failed to disable light-sleep GPIO wake source: %s",
                 esp_err_to_name(gpio_source_disable_ret));
    }
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "Light sleep failed: %s", esp_err_to_name(ret));
    }

#if BSP_CONFIG_POWER_DEEP_SLEEP
    if (ret == ESP_OK && wake_disable_ret == ESP_OK && timer_disable_ret == ESP_OK &&
        gpio_source_disable_ret == ESP_OK &&
        wakeup_causes_include(wake_causes, ESP_SLEEP_WAKEUP_TIMER) &&
        !wakeup_causes_include(wake_causes, ESP_SLEEP_WAKEUP_GPIO)) {
        ESP_LOGI(TAG, "Light-sleep grace period expired; starting ULP battery monitoring");
        ret = rtc_gpio_init(BSP_SLEEP_WAKE_GPIO);
        if (ret == ESP_OK) {
            ret = rtc_gpio_set_direction(BSP_SLEEP_WAKE_GPIO, RTC_GPIO_MODE_INPUT_ONLY);
        }
        if (ret == ESP_OK) {
            ret = rtc_gpio_pulldown_dis(BSP_SLEEP_WAKE_GPIO);
        }
        if (ret == ESP_OK) {
            ret = rtc_gpio_pullup_en(BSP_SLEEP_WAKE_GPIO);
        }
        if (ret == ESP_OK) {
            ret = esp_sleep_enable_ext0_wakeup(BSP_SLEEP_WAKE_GPIO, 0);
        }
        if (ret == ESP_OK) {
            ret = ulp_riscv_load_binary(ulp_bsp_power_bin_start,
                                        ulp_bsp_power_bin_end - ulp_bsp_power_bin_start);
        }
        if (ret == ESP_OK) {
            ulp_battery_percent = 0;
            ulp_battery_valid = 0;
            ulp_battery_read_error = 0;
            ulp_low_battery_wake = 0;
            ulp_low_battery_threshold = BSP_CONFIG_POWER_ULP_LOW_BATTERY_THRESHOLD;
            ret = ulp_set_wakeup_period(0, BSP_ULP_SAMPLE_PERIOD_US);
        }
        if (ret == ESP_OK) {
            ret = esp_sleep_enable_ulp_wakeup();
        }
        if (ret == ESP_OK) {
            ret = ulp_riscv_run();
            ulp_started = ret == ESP_OK;
        }
        if (ret == ESP_OK) {
            ESP_LOGI(TAG, "Entering deep sleep; BOOT or low battery will wake and reboot the application");
            esp_deep_sleep_start();
            ret = ESP_FAIL;
        }
        ESP_LOGE(TAG, "Could not enter ULP deep sleep: %s", esp_err_to_name(ret));
        (void)esp_sleep_disable_wakeup_source(ESP_SLEEP_WAKEUP_EXT0);
        (void)esp_sleep_disable_wakeup_source(ESP_SLEEP_WAKEUP_ULP);
        if (ulp_started) {
            ulp_riscv_timer_stop();
            ulp_riscv_reset();
            ulp_started = false;
        }
        recover_active_after_error();
        return ret;
    }
#else
    if (ret == ESP_OK && wake_disable_ret == ESP_OK && timer_disable_ret == ESP_OK &&
        gpio_source_disable_ret == ESP_OK &&
        wakeup_causes_include(wake_causes, ESP_SLEEP_WAKEUP_TIMER) &&
        !wakeup_causes_include(wake_causes, ESP_SLEEP_WAKEUP_GPIO)) {
        ESP_LOGI(TAG, "Light-sleep grace period expired; remaining in light sleep (deep sleep disabled)");
        ret = sleep_wakeup_enable();
        while (ret == ESP_OK) {
            ret = esp_light_sleep_start();
            wake_causes = esp_sleep_get_wakeup_causes();
            if (ret != ESP_OK || wakeup_causes_include(wake_causes, ESP_SLEEP_WAKEUP_GPIO)) {
                break;
            }
            ESP_LOGW(TAG, "Unexpected wake from extended light sleep (0x%08x); sleeping again",
                     (unsigned int)wake_causes);
        }

        wake_disable_ret = sleep_wakeup_disable();
        gpio_source_disable_ret = esp_sleep_disable_wakeup_source(ESP_SLEEP_WAKEUP_GPIO);
        if (wake_disable_ret != ESP_OK) {
            ESP_LOGE(TAG, "Failed to disable button wake after extended light sleep: %s",
                     esp_err_to_name(wake_disable_ret));
        }
        if (gpio_source_disable_ret != ESP_OK) {
            ESP_LOGE(TAG, "Failed to disable extended light-sleep GPIO wake source: %s",
                     esp_err_to_name(gpio_source_disable_ret));
        }
    }
#endif

    esp_err_t pmu_ret = pmu_update_bits(AXP2101_REG_SLEEP_CTRL, 0x01, 0x00);
    if (pmu_ret != ESP_OK) {
        ESP_LOGE(TAG, "Failed to clear PMU sleep mode: %s", esp_err_to_name(pmu_ret));
    }
    if (pmu_ret == ESP_OK) {
        pmu_ret = pmu_write(AXP2101_REG_LDO_ENABLE, AXP2101_LDOS_ACTIVE);
        if (pmu_ret != ESP_OK) {
            ESP_LOGE(TAG, "Failed to restore AXP2101 peripheral rails: %s", esp_err_to_name(pmu_ret));
        } else {
            esp_rom_delay_us(20 * 1000);
            esp_err_t expander_ret = expander_set_outputs(TCA9554_OUTPUT_ACTIVE);
            if (expander_ret != ESP_OK) {
                ESP_LOGE(TAG, "Failed to restore TCA9554 outputs: %s", esp_err_to_name(expander_ret));
                pmu_ret = expander_ret;
            } else {
                esp_rom_delay_us(10 * 1000);
            }
        }
    }

    esp_err_t restore_ret = apply_active_mode();
    if (restore_ret != ESP_OK) {
        ESP_LOGE(TAG, "Failed to restore active mode after wake: %s", esp_err_to_name(restore_ret));
        return restore_ret;
    }
    if (wake_disable_ret != ESP_OK) {
        return wake_disable_ret;
    }
    if (pmu_ret != ESP_OK) {
        return pmu_ret;
    }
    if (timer_disable_ret != ESP_OK) {
        return timer_disable_ret;
    }
    if (gpio_source_disable_ret != ESP_OK) {
        return gpio_source_disable_ret;
    }
    if (ret != ESP_OK) {
        return ret;
    }
    if (!wakeup_causes_include(wake_causes, ESP_SLEEP_WAKEUP_GPIO)) {
        return ESP_ERR_INVALID_STATE;
    }
    return ret;
}

static esp_err_t power_off(void)
{
    esp_err_t first_error = ESP_OK;
    bool sd_was_mounted = bsp_sdcard != NULL;
    esp_err_t ret = save_brightness_before_transition();
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "Save display brightness before power-off failed: %s", esp_err_to_name(ret));
        first_error = ret;
    }

    ret = bsp_telemetry_stop();
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "Stop telemetry before power-off failed: %s", esp_err_to_name(ret));
        return ret;
    }
    ret = bsp_sdcard_unmount();
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "Unmount SD card before power-off failed: %s", esp_err_to_name(ret));
        esp_err_t restart_ret = bsp_telemetry_start(1000);
        if (restart_ret != ESP_OK) {
            ESP_LOGE(TAG, "Restart telemetry after failed shutdown preparation failed: %s",
                     esp_err_to_name(restart_ret));
        }
        return ret;
    }

    if (bsp_display_lock(1000)) {
        ret = bsp_display_aod_disable();
        if (ret != ESP_OK) {
            ESP_LOGE(TAG, "Disable AOD before power-off failed: %s", esp_err_to_name(ret));
            first_error = ret;
        }
        ret = bsp_display_brightness_set(0);
        if (ret != ESP_OK) {
            ESP_LOGE(TAG, "Set display brightness to zero before power-off failed: %s",
                     esp_err_to_name(ret));
            if (first_error == ESP_OK) {
                first_error = ret;
            }
        }
        ret = bsp_display_enter_sleep();
        if (ret == ESP_OK) {
            display_sleeping = true;
        } else {
            ESP_LOGE(TAG, "Put display into sleep before power-off failed: %s", esp_err_to_name(ret));
            if (first_error == ESP_OK) {
                first_error = ret;
            }
        }
        bsp_display_unlock();
    } else {
        ESP_LOGE(TAG, "Timed out acquiring display lock before power-off");
        first_error = ESP_ERR_TIMEOUT;
    }

    ret = bsp_audio_standby();
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "Put audio codec into standby before power-off failed: %s", esp_err_to_name(ret));
        if (first_error == ESP_OK) {
            first_error = ret;
        }
    }

    ret = bsp_settings_unmount();
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "Unmount settings filesystem before power-off failed: %s",
                 esp_err_to_name(ret));
        if (first_error == ESP_OK) {
            first_error = ret;
        }
        recover_active_after_error();
        if (sd_was_mounted) {
            esp_err_t mount_ret = bsp_sdcard_mount();
            if (mount_ret != ESP_OK) {
                ESP_LOGE(TAG, "Remount SD card after failed shutdown failed: %s",
                         esp_err_to_name(mount_ret));
            }
        }
        esp_err_t restart_ret = bsp_telemetry_start(1000);
        if (restart_ret != ESP_OK) {
            ESP_LOGE(TAG, "Restart telemetry after failed shutdown failed: %s",
                     esp_err_to_name(restart_ret));
        }
        return ret;
    }

    ret = peripheral_rails_disable();
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "Disable display, touch, and peripheral rails before power-off failed: %s",
                 esp_err_to_name(ret));
        if (first_error == ESP_OK) {
            first_error = ret;
        }
    }

    ret = pmu_update_bits(AXP2101_REG_SHUTDOWN, 0x01, 0x01);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "AXP2101 shutdown command failed: %s", esp_err_to_name(ret));
        if (first_error == ESP_OK) {
            first_error = ret;
        }
    } else {
        current_mode = BSP_PWR_OFF;
    }
    return first_error;
}

esp_err_t bsp_power_init(void)
{
    if (pmu_initialized) {
        return ESP_OK;
    }

    ESP_RETURN_ON_ERROR(bsp_i2c_init(), TAG, "Initialize I2C bus failed");

    const i2c_device_config_t config = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = BSP_AXP2101_I2C_ADDRESS,
        .scl_speed_hz = CONFIG_BSP_I2C_CLK_SPEED_HZ,
    };
    const uint8_t rail_voltages[][2] = {
        {0x92, 0x1C},
        {0x93, 0x1C},
        {0x94, 0x19},
        {0x95, 0x0D},
        {0x96, 0x07},
        {0x97, 0x17},
    };
    if (pmu_device == NULL) {
        i2c_master_bus_handle_t bus = bsp_i2c_get_handle();
        if (bus == NULL) {
            return ESP_ERR_INVALID_STATE;
        }
        ESP_RETURN_ON_ERROR(i2c_master_bus_add_device(bus, &config, &pmu_device),
                            TAG, "Add AXP2101 to I2C bus failed");
    }
    for (size_t i = 0; i < sizeof(rail_voltages) / sizeof(rail_voltages[0]); ++i) {
        ESP_RETURN_ON_ERROR(pmu_write(rail_voltages[i][0], rail_voltages[i][1]),
                            TAG, "Configure AXP2101 rail voltage failed");
    }
    ESP_RETURN_ON_ERROR(pmu_write(AXP2101_REG_LDO_ENABLE, AXP2101_LDOS_ACTIVE),
                        TAG, "Enable active-mode AXP2101 rails failed");
    esp_rom_delay_us(20 * 1000);
    ESP_RETURN_ON_ERROR(pmu_update_bits(AXP2101_REG_IRQ_ENABLE1,
                                       AXP2101_IRQ_PKEY_SHORT | AXP2101_IRQ_PKEY_LONG,
                                       AXP2101_IRQ_PKEY_SHORT | AXP2101_IRQ_PKEY_LONG),
                        TAG, "Enable AXP2101 power-key interrupts failed");
    ESP_RETURN_ON_ERROR(configure_backup_battery_charger(),
                        TAG, "Configure AXP2101 backup-cell charger failed");

    expander_handle = bsp_io_expander_init();
    if (expander_handle == NULL) {
        return ESP_FAIL;
    }
    ESP_RETURN_ON_ERROR(expander_set_outputs(TCA9554_OUTPUT_ACTIVE),
                        TAG, "Preload TCA9554 output levels failed");
    ESP_RETURN_ON_ERROR(esp_io_expander_set_dir(expander_handle, 0x07, IO_EXPANDER_OUTPUT),
                        TAG, "Configure TCA9554 display/touch outputs failed");

    pmu_initialized = true;
    return ESP_OK;
}

static void battery_monitor_task_main(void *arg)
{
    (void)arg;

    for (;;) {
        TickType_t next_sample_interval = BSP_BATTERY_MONITOR_INTERVAL_TICKS;
        bsp_power_telemetry_t telemetry;
        esp_err_t ret = bsp_power_get_telemetry(&telemetry);
        if (ret != ESP_OK) {
            ESP_LOGE(TAG, "Runtime battery sample failed: %s", esp_err_to_name(ret));
        } else {
            esp_err_t saver_ret = battery_saver_update(&telemetry);
            if (saver_ret != ESP_OK) {
                ESP_LOGE(TAG, "Update battery-saver charging state failed: %s",
                         esp_err_to_name(saver_ret));
            }
#if BSP_CONFIG_POWER_BATTERY_SAVER
            if (telemetry.vbus_connected &&
                telemetry.battery_percent_raw >= BSP_BATTERY_SAVER_RESUME_PERCENT) {
                next_sample_interval = BSP_BATTERY_SAVER_CHECK_INTERVAL_TICKS;
            }
#endif

            if (telemetry.battery_percent_raw <= BSP_CONFIG_POWER_LOW_BATTERY_THRESHOLD &&
                !telemetry.vbus_connected && !telemetry.charging) {
                ESP_LOGW(TAG, "Battery at %u%%; notifying application and shutting down",
                         telemetry.battery_percent_raw);
                bsp_power_telemetry_t warning_telemetry = telemetry;
                warning_telemetry.battery_percent = BSP_LOW_BATTERY_WARNING_PERCENT;
                ret = battery_shutdown_prepare_cb(&warning_telemetry,
                                                  battery_shutdown_prepare_ctx);
                if (ret != ESP_OK) {
                    ESP_LOGE(TAG, "Application shutdown preparation reported failure: %s",
                             esp_err_to_name(ret));
                }

                ret = power_off();
                if (ret != ESP_OK) {
                    ESP_LOGE(TAG, "Forced low-battery power-off reported an error: %s",
                             esp_err_to_name(ret));
                }
                battery_monitor_task = NULL;
                vTaskDelete(NULL);
            }
        }

        vTaskDelay(next_sample_interval);
    }
}

esp_err_t bsp_power_battery_monitor_start(bsp_power_shutdown_prepare_cb_t prepare_cb,
                                         void *user_ctx)
{
    if (prepare_cb == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    ESP_RETURN_ON_ERROR(bsp_power_init(), TAG, "Initialize power manager before battery monitoring failed");
    if (battery_monitor_started) {
        return ESP_ERR_INVALID_STATE;
    }

    battery_monitor_started = true;
    battery_shutdown_prepare_cb = prepare_cb;
    battery_shutdown_prepare_ctx = user_ctx;
    BaseType_t task_created = xTaskCreate(battery_monitor_task_main, "bsp_battery",
                                          4096, NULL, 5, &battery_monitor_task);
    if (task_created != pdPASS) {
        battery_monitor_started = false;
        battery_monitor_task = NULL;
        battery_shutdown_prepare_cb = NULL;
        battery_shutdown_prepare_ctx = NULL;
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

esp_err_t bsp_power_set_mode(bsp_power_mode_t mode, lv_obj_t *requested_aod_content)
{
    if (mode < BSP_PWR_ACTIVE || mode > BSP_PWR_OFF) {
        return ESP_ERR_INVALID_ARG;
    }

    ESP_RETURN_ON_ERROR(bsp_power_init(), TAG, "Initialize power manager failed");

    switch (mode) {
    case BSP_PWR_ACTIVE:
        return apply_active_mode();

    case BSP_PWR_AOD: {
        if (requested_aod_content == NULL) {
            return ESP_ERR_INVALID_ARG;
        }
        ESP_RETURN_ON_ERROR(save_brightness_before_transition(),
                            TAG, "Save active display brightness before AOD failed");
        if (!bsp_display_lock(0)) {
            return ESP_ERR_INVALID_STATE;
        }

        esp_err_t ret = ESP_OK;
        if (aod_content != requested_aod_content || current_mode != BSP_PWR_AOD) {
            ret = bsp_display_aod_disable();
            if (ret == ESP_OK) {
                ret = bsp_display_aod_enable(requested_aod_content);
            }
        }
        if (ret == ESP_OK) {
            ret = bsp_display_set_enabled(true);
        }
        if (ret == ESP_OK) {
            ret = bsp_display_brightness_set(BSP_CONFIG_DISPLAY_AOD_BRIGHTNESS);
        }
        bsp_display_unlock();
        if (ret != ESP_OK) {
            recover_active_after_error();
            return ret;
        }

        ret = bsp_audio_power_save(true);
        if (ret != ESP_OK) {
            recover_active_after_error();
            return ret;
        }
        ret = pmu_write(AXP2101_REG_LDO_ENABLE, AXP2101_LDOS_AOD);
        if (ret != ESP_OK) {
            recover_active_after_error();
            return ret;
        }
        esp_rom_delay_us(20 * 1000);
        ret = expander_set_outputs(TCA9554_OUTPUT_ACTIVE);
        if (ret != ESP_OK) {
            recover_active_after_error();
            return ret;
        }
        ret = pmu_update_bits(AXP2101_REG_SLEEP_CTRL, 0x01, 0x00);
        if (ret != ESP_OK) {
            recover_active_after_error();
            return ret;
        }
        if (bsp_display_get_input_dev() != NULL) {
            ret = touch_wakeup_enable();
            if (ret != ESP_OK) {
                recover_active_after_error();
                return ret;
            }
        }
        ret = configure_cpu_power(false);
        if (ret != ESP_OK) {
            recover_active_after_error();
            return ret;
        }
        current_mode = BSP_PWR_AOD;
        aod_content = requested_aod_content;
        bsp_telemetry_notify_power_mode_changed();
        return ESP_OK;
    }

    case BSP_PWR_SLEEP:
        return enter_light_sleep();

    case BSP_PWR_OFF:
        return power_off();
    }

    return ESP_ERR_INVALID_ARG;
}

esp_err_t bsp_power_get_telemetry(bsp_power_telemetry_t *telemetry)
{
    if (telemetry == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    ESP_RETURN_ON_ERROR(bsp_power_init(), TAG, "Initialize power manager failed");

    uint8_t reg = 0;
    ESP_RETURN_ON_ERROR(pmu_read(0xA4, &reg), TAG, "Read battery percentage failed");
    telemetry->battery_percent_raw = reg & 0x7F;
    if (telemetry->battery_percent_raw > 100) {
        return ESP_ERR_INVALID_RESPONSE;
    }
    telemetry->battery_percent = battery_percent_for_user(telemetry->battery_percent_raw);
    ESP_RETURN_ON_ERROR(pmu_read_voltage(AXP2101_REG_BAT_VOLT_H, &telemetry->battery_mv),
                        TAG, "Read battery voltage failed");
    ESP_RETURN_ON_ERROR(pmu_read_voltage(AXP2101_REG_VBUS_VOLT_H, &telemetry->vbus_mv),
                        TAG, "Read VBUS voltage failed");
    ESP_RETURN_ON_ERROR(pmu_read_voltage(AXP2101_REG_SYSTEM_VOLT_H, &telemetry->system_mv),
                        TAG, "Read system voltage failed");
    ESP_RETURN_ON_ERROR(pmu_read(AXP2101_REG_STATUS0, &reg), TAG, "Read PMU status 0 failed");
    telemetry->vbus_connected = (reg & 0x20) != 0;
    ESP_RETURN_ON_ERROR(pmu_read(AXP2101_REG_STATUS1, &reg), TAG, "Read PMU status 1 failed");
    telemetry->charge_state = reg & 0x07;
    telemetry->charging = telemetry->charge_state >= 1 && telemetry->charge_state <= 3;
    return ESP_OK;
}

esp_err_t bsp_power_get_mode(bsp_power_mode_t *mode)
{
    if (mode == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!pmu_initialized) {
        return ESP_ERR_INVALID_STATE;
    }
    *mode = current_mode;
    return ESP_OK;
}

esp_err_t bsp_power_get_aod_brightness_for_battery(uint8_t battery_percent,
                                                  uint8_t *brightness_percent)
{
    if (battery_percent > 100 || brightness_percent == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    *brightness_percent = battery_percent <= BSP_CONFIG_DISPLAY_AOD_LOW_BATTERY_THRESHOLD
                              ? BSP_CONFIG_DISPLAY_AOD_LOW_BATTERY_BRIGHTNESS
                              : BSP_CONFIG_DISPLAY_AOD_BRIGHTNESS;
    return ESP_OK;
}

esp_err_t bsp_power_get_wake_info(bsp_power_wake_info_t *info)
{
    if (info == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    *info = (bsp_power_wake_info_t) {
        .reason = BSP_POWER_WAKE_NONE,
        .battery_sample_valid = false,
        .battery_percent = 0,
    };

    uint32_t causes = esp_sleep_get_wakeup_causes();
    if (wakeup_causes_include(causes, ESP_SLEEP_WAKEUP_EXT0)) {
        info->reason = BSP_POWER_WAKE_BUTTON;
    } else if (wakeup_causes_include(causes, ESP_SLEEP_WAKEUP_ULP)) {
        info->reason = ulp_low_battery_wake != 0
                           ? BSP_POWER_WAKE_LOW_BATTERY
                           : BSP_POWER_WAKE_NONE;
    } else {
        return ESP_OK;
    }

    if (ulp_battery_valid != 0 && ulp_battery_percent <= 100) {
        info->battery_sample_valid = true;
        info->battery_percent = (uint8_t)ulp_battery_percent;
    }
    info->battery_monitor_error = ulp_battery_read_error != 0;
    return ESP_OK;
}

esp_err_t bsp_power_poll_button(bsp_power_button_event_t *event)
{
    if (event == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    *event = BSP_POWER_BUTTON_NONE;
    ESP_RETURN_ON_ERROR(bsp_power_init(), TAG, "Initialize power manager failed");

    uint8_t irq_status = 0;
    ESP_RETURN_ON_ERROR(pmu_read(AXP2101_REG_IRQ_STATUS1, &irq_status),
                        TAG, "Read power-key IRQ status failed");
    irq_status &= AXP2101_IRQ_PKEY_SHORT | AXP2101_IRQ_PKEY_LONG;
    if (irq_status == 0) {
        return ESP_OK;
    }

    ESP_RETURN_ON_ERROR(pmu_write(AXP2101_REG_IRQ_STATUS1, irq_status),
                        TAG, "Clear power-key IRQ status failed");
    *event = (irq_status & AXP2101_IRQ_PKEY_LONG) != 0
                 ? BSP_POWER_BUTTON_LONG_PRESS
                 : BSP_POWER_BUTTON_SHORT_PRESS;
    return ESP_OK;
}

esp_err_t bsp_power_handle_button(bsp_power_button_event_t event, lv_obj_t *requested_aod_content)
{
    switch (event) {
    case BSP_POWER_BUTTON_NONE:
        return ESP_OK;
    case BSP_POWER_BUTTON_SHORT_PRESS:
        if (current_mode == BSP_PWR_AOD) {
            return bsp_power_set_mode(BSP_PWR_ACTIVE, NULL);
        }
        if (requested_aod_content != NULL) {
            return bsp_power_set_mode(BSP_PWR_AOD, requested_aod_content);
        }
        return bsp_power_set_mode(BSP_PWR_SLEEP, NULL);
    case BSP_POWER_BUTTON_LONG_PRESS:
        return bsp_power_set_mode(BSP_PWR_OFF, NULL);
    default:
        return ESP_ERR_INVALID_ARG;
    }
}

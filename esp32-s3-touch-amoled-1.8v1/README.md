# BSP: Waveshare ESP32-S3-Touch-AMOLED-1.8 (V1)

Self-contained ESP-IDF board support package for the **Waveshare
ESP32-S3-Touch-AMOLED-1.8 (hardware revision V1 only, the variant board V2 has diffrent display and touch components and therefore is not supported by the support package version - however a future update may bring compatability for both boards. )**. It is the exact hardware
abstraction layer used by the Soulbyte firmware, packaged so it can be dropped
into any future ESP-IDF project.

| Feature | Hardware | Driver |
|---|---|---|
| Display | 368×448 SH8601 QSPI AMOLED | `waveshare/esp_lcd_sh8601` |
| Touch | FT3168 / FT5x06 capacitive | `espressif/esp_lcd_touch_ft5x06` |
| IO expander | TCA9554PWR | `esp_io_expander_tca9554` |
| Audio out | ES8311 codec + NS4150B PA | `esp_codec_dev` |
| Audio in | ES8311 ADC (analog mic) | `esp_codec_dev` |
| Storage | 1-bit SDMMC microSD | ESP-IDF `sdmmc` + `fatfs` |
| Power/PMU | AXP2101 (address `0x34`) | via `bsp_i2c_get_handle()` |
| RTC | PCF85063A (address `0x51`) | `waveshare/pcf85063a` |
| IMU | QMI8658 (address `0x6A` or `0x6B`) | `waveshare/qmi8658` |
| Graphics | LVGL 8 / 9 | `esp_lvgl_port` |
| AOD burn-in prevention | App-selected LVGL content | BSP content-container pixel shifting |
| Power modes | AXP2101 + ESP-IDF PM | `bsp/power.h` |

Target: **ESP32-S3** (8 MB octal PSRAM, 16 MB flash on the reference board).

## Documentation

The README is the fast entry point. The detailed guides are:

- [Documentation index](./docs/index.md) — guide map and repository conventions.
- [Getting started](./docs/getting-started.md) — add the component, configure,
  build, flash, and start the display.
- [Display and AOD](./docs/display-and-aod.md) — LVGL locking, raw panel use,
  brightness, color format, and burn-in shifting.
- [Power management](./docs/power-management.md) — power modes, AXP2101 rails,
  five-minute grace period, opt-in ULP deep-sleep monitoring, wake reporting,
  runtime low-battery shutdown hook, and caveats.
- [Peripheral APIs](./docs/peripherals.md) — I2C, touch, audio, storage, and
  their initialization and ownership rules, plus the Wi-Fi manager and
  interactive/programmatic console.
- [Development and troubleshooting](./docs/development.md) — component
  structure, build checks, common failures, and hardware validation checklist.

## Pinout

```
I2C   SCL=GPIO14  SDA=GPIO15
I2S   MCLK=GPIO16 BCLK=GPIO9  WS=GPIO45 DOUT=GPIO8 DIN=GPIO10 PA=GPIO46
LCD   CS=GPIO12   PCLK=GPIO11 D0=GPIO4 D1=GPIO5 D2=GPIO6 D3=GPIO7
TOUCH INT=GPIO21  RST=NC (shared with LCD reset)
SD    CLK=GPIO2   CMD=GPIO1  D0=GPIO3
```

## Adding the component to a project

This component lives in a directory whose name is the component name. Add its
parent to `EXTRA_COMPONENT_DIRS` in the project `CMakeLists.txt`:

```cmake
cmake_minimum_required(VERSION 3.16)

set(EXTRA_COMPONENT_DIRS "${CMAKE_CURRENT_LIST_DIR}/../bsps")

include($ENV{IDF_PATH}/tools/cmake/project.cmake)
idf_build_set_property(
    BOOTLOADER_EXTRA_COMPONENT_DIRS
    "${CMAKE_CURRENT_LIST_DIR}/../bsps/esp32-s3-touch-amoled-1.8v1/bootloader_components/boot_splash"
    APPEND
)
project(my_project)
```

The bootloader splash is a separate ESP-IDF bootloader component, so include
its directory in `BOOTLOADER_EXTRA_COMPONENT_DIRS` before `project()`, as
shown above (adjust the path to your BSP location). It uses bit-banged I2C
for early AXP2101/TCA9554PWR setup and SPI2 QSPI at 40 MHz for the SH8601;
it has no heap or FreeRTOS dependency. The bootloader displays the splash for
about 3.5 seconds and enters ROM download mode if GPIO0 is held low when the
splash completes. Applications can request download mode at the next reboot
with `bsp_bootloader_request_download_mode()`; the request is one-shot. The
example project already enables this component.

Then require it from `main` (or any component):

```cmake
idf_component_register(SRCS "main.c" INCLUDE_DIRS "." REQUIRES esp32-s3-touch-amoled-1.8v1)
```

> **Note on the directory name.** ESP-IDF derives a component's name from its
> directory name, and the Component Manager's dependency-name validator only
> accepts letters, digits, `_` and `-`. The folder keeps the human-readable
> board name (`1.8`), so reference it via `EXTRA_COMPONENT_DIRS` + `REQUIRES`
> as shown above. If you intend to publish this to a registry or list it under
> `dependencies:` in an `idf_component.yml`, rename the folder to a
> dot-free name (e.g. `esp32_s3_touch_amoled_1_8_v1`).

Alternatively copy/symlink the whole `esp32-s3-touch-amoled-1.8v1` folder into
your project's `components/` directory.

## Quick start

```c
#include "bsp/esp-bsp.h"
#include "lvgl.h"

void app_main(void)
{
    // Optional: mount the microSD card.
    bsp_sdcard_mount();

    // Display + touch + LVGL task (368x448).
    lv_display_t *disp = bsp_display_start();
    bsp_display_backlight_on();

    bsp_display_lock(0);
    lv_obj_t *label = lv_label_create(lv_screen_active());
    lv_label_set_text(label, "Hello AMOLED");
    lv_obj_center(label);
    bsp_display_unlock();
}
```

Audio:

```c
esp_codec_dev_handle_t spk = bsp_audio_codec_speaker_init();
esp_codec_dev_handle_t mic = bsp_audio_codec_microphone_init();
```

## API summary

Include `bsp/esp-bsp.h` (pulls in the board header). Split headers are also
available: `bsp/display.h`, `bsp/touch.h`, `bsp/audio.h`.
For a single typed facade and `invoke()` router, include `bsp_api.h`.

- `bsp_i2c_init() / bsp_i2c_deinit() / bsp_i2c_get_handle()`
- `bsp_display_start() / bsp_display_start_with_config()`
- `bsp_display_new()` (raw esp_lcd panel, no LVGL)
- `bsp_display_brightness_set() / bsp_display_backlight_on() / _off()`
- `bsp_display_lock() / bsp_display_unlock() / bsp_display_rotate() / bsp_display_get_status()`
- `bsp_display_aod_enable() / bsp_display_aod_disable()`
- `bsp_power_init() / bsp_power_set_mode()`
- `bsp_power_get_telemetry() / bsp_power_get_wake_info() / bsp_power_get_mode() / bsp_power_poll_button() / bsp_power_handle_button()`
- `bsp_board_probe_devices() / bsp_board_poll_io_events()`
- `bsp_imu_init() / bsp_imu_read() / bsp_imu_set_wake_on_motion()`
- `bsp_rtc_init() / bsp_rtc_get_oscillator_stop_flag() / bsp_rtc_get_time() / bsp_rtc_set_time() / bsp_rtc_set_daily_alarm() / bsp_rtc_poll_alarm()`
- `bsp_touch_new()`
- `bsp_io_expander_init()`
- `bsp_audio_init() / bsp_audio_codec_speaker_init() / bsp_audio_codec_microphone_init() / bsp_audio_power_save() / bsp_audio_standby()`
- `bsp_sdcard_mount() / bsp_sdcard_unmount()`
- `bsp_spiffs_mount() / bsp_spiffs_unmount()`
- `bsp_settings_mount() / bsp_settings_unmount() / bsp_settings_read_file() / bsp_settings_write_atomic() / bsp_settings_format() / bsp_factory_reset()`
- `bsp_wifi_init() / bsp_wifi_scan() / bsp_wifi_connect() / bsp_wifi_connect_saved() / bsp_wifi_disconnect() / bsp_wifi_get_status() / bsp_wifi_get_saved_networks() / bsp_wifi_forget_network()`
- `bsp_console_init() / bsp_console_exec() / bsp_console_set_ui_sink()`
- `bsp_telemetry_start() / bsp_telemetry_get() / bsp_telemetry_to_json()`
- `bsp_board_init() / bsp_api_get() / bsp_api_t.invoke()`

## Required project configuration

The defaults below are what makes the panel and DMA path reliable. Put them in
the project's `sdkconfig.defaults`:

```ini
CONFIG_IDF_TARGET="esp32s3"
CONFIG_ESPTOOLPY_FLASHSIZE_16MB=y

# Octal PSRAM
CONFIG_SPIRAM=y
CONFIG_SPIRAM_MODE_OCT=y
CONFIG_SPIRAM_SPEED_80M=y
CONFIG_SPIRAM_USE_MALLOC=y

# USB Serial/JTAG console
CONFIG_ESP_CONSOLE_USB_SERIAL_JTAG=y

# 1 ms tick for smooth LVGL animation
CONFIG_FREERTOS_HZ=1000

# Small DMA-capable LVGL draw buffer (component default is 8 too)
CONFIG_BSP_LCD_RGB_BOUNCE_BUFFER_HEIGHT=8

# Long filenames on the microSD card
CONFIG_FATFS_LFN_HEAP=y
```

The component's own `Kconfig` exposes `BSP_*` options under
*Component config → Board Support Package*.

## Display colour path (important)

The SH8601 expects **big-endian RGB565**. Under LVGL 9 this BSP selects
`LV_COLOR_FORMAT_RGB565_SWAPPED` for the display and disables
`esp_lvgl_port`'s `swap_bytes`, so exactly one byte swap happens. Do not enable
`CONFIG_LV_COLOR_16_SWAP` style double-swapping on top of this, or colours will
be rotated.

The draw buffer is intentionally small and DMA-capable (`buff_dma = true`,
`buff_spiram = false`) to avoid `esp_lvgl_port`'s per-flush stack/PSRAM copy,
which exhausts the internal DMA heap and corrupts alternate scanlines on this
panel.

## AOD pixel-shift burn-in prevention

The app remains responsible for rendering its AOD screen and choosing which
items are visible. Put those items under a dedicated LVGL container, then call
`bsp_display_aod_enable(container)` while holding the BSP display lock. The BSP
shifts that container by up to 2 pixels in different directions, once per
minute. Call `bsp_display_aod_disable()` (also under the display lock) before
removing the container; this stops the timer and restores its original position.

Keep the content within a 2-pixel margin so shifts do not clip important
elements. The container must not be managed by a layout while AOD is enabled.
The AOD API does not change brightness or enter a hardware low-power state;
the application controls those separately.

```c
/* aod_content is the app-owned container holding the chosen AOD widgets. */
bsp_display_lock(0);
ESP_ERROR_CHECK(bsp_display_aod_enable(aod_content));
bsp_display_unlock();

/* When leaving AOD, disable before deleting or replacing aod_content. */
bsp_display_lock(0);
ESP_ERROR_CHECK(bsp_display_aod_disable());
bsp_display_unlock();
```

## Power modes

Include `bsp/power.h` (also included by `bsp/esp-bsp.h`). Call mode changes
from application task context without holding the LVGL lock:

```c
ESP_ERROR_CHECK(bsp_power_init());
ESP_ERROR_CHECK(bsp_power_set_mode(BSP_PWR_ACTIVE, NULL)); /* CPU fixed at 240 MHz */

/* aod_content contains only the items the app wants visible in AOD. */
ESP_ERROR_CHECK(bsp_power_set_mode(BSP_PWR_AOD, aod_content));

/* GPIO0 wakes light sleep. Deep sleep is opt-in via CONFIG_BSP_POWER_DEEP_SLEEP;
   by default the BSP remains in light sleep after the 5-minute grace period. */
ESP_ERROR_CHECK(bsp_power_set_mode(BSP_PWR_SLEEP, NULL));

/* Flush app-owned files/configuration before this; normally does not return. */
ESP_ERROR_CHECK(bsp_power_set_mode(BSP_PWR_OFF, NULL));
```

ACTIVE configures the ESP32-S3 CPU frequency at 240 MHz. AOD uses 80–240 MHz DFS,
enables automatic light sleep during idle periods, lowers SH8601 brightness
(default 10%, configurable as `BSP_DISPLAY_AOD_BRIGHTNESS`), shifts the supplied
LVGL container, and mutes the speaker while preserving its prior mute/amp state. SLEEP/OFF close
the BSP-owned codec streams into standby; streams must be reopened after
returning to ACTIVE. `CONFIG_PM_ENABLE` and FreeRTOS tickless idle are enabled by the
BSP Kconfig option.

SLEEP sends SH8601 display-off and sleep-in, disables panel rails, safely drives
the TCA9554 LCD and touch reset/enable outputs low while the expander remains
powered, then disables all peripheral LDOs in register `0x90` (DCDC1 remains on
for the ESP32-S3). The device waits in light sleep for five minutes by default.
The active-low BOOT button on GPIO0 wakes it during the grace period; the BSP
restores the rails and panel and returns to ACTIVE. By default, after the grace
period the BSP remains in light sleep until BOOT wakes it. Set
`CONFIG_BSP_POWER_DEEP_SLEEP=y` to opt in to starting the ULP-RISC-V battery
monitor and entering deep sleep after the grace period. The ULP bit-bangs the
AXP2101 I2C interface on the board's RTC-capable GPIO15 (SDA) and GPIO14 (SCL),
sampling battery percentage (`0xA4`) once per minute by default. A valid sample
at or below 5% wakes the main CPU; GPIO0 also wakes it. Both deep-sleep wake
paths restart the application rather than returning through
`bsp_power_set_mode()`.

Call `bsp_power_get_wake_info()` early after boot to distinguish a BOOT-button
wake from a low-battery wake and retrieve the latest ULP battery sample when
available when deep sleep is enabled. `battery_monitor_error` reports a failed
PMU I2C sample. Tune the grace period, sample interval, and low-battery threshold
with `BSP_POWER_SLEEP_GRACE_SECONDS` (default 300),
`BSP_POWER_ULP_SAMPLE_INTERVAL_SECONDS` (default 60), and
`BSP_POWER_ULP_LOW_BATTERY_THRESHOLD` (default 5). Keep the PMU I2C pins
available for the ULP while asleep. Unmount the SD card and stop
application-owned Wi-Fi/audio before SLEEP; ALDO2 is disabled.

OFF sends the AXP2101 shutdown bit after turning off the panel and muting the
speaker. Flush app-owned storage before calling it. A connected USB VBUS may
cause the PMU to restart, depending on board configuration.

The telemetry API reads battery percentage, battery/VBUS/system voltage and
charge state. Poll `bsp_power_poll_button()` from an application task and pass
its result to `bsp_power_handle_button(event, aod_content)`: short press toggles
ACTIVE/AOD (or enters SLEEP when no AOD container is supplied), and long press
requests OFF. The BSP does not assume a power-button IRQ GPIO mapping.

```c
bsp_power_wake_info_t wake_info;
ESP_ERROR_CHECK(bsp_power_get_wake_info(&wake_info));
if (wake_info.reason == BSP_POWER_WAKE_LOW_BATTERY) {
    /* Handle the battery-monitor wake before normal startup. */
}
```

AXP2101 LDO voltages use the supplied board map: ALDO1/2 = 3.3 V, ALDO3 =
3.0 V, ALDO4 = 1.8 V, BLDO1 = 1.2 V and BLDO2 = 2.8 V. ACTIVE enables `0x3F`
in LDO register `0x90`; AOD enables `0x2B`; SLEEP and OFF set it to `0x00`.
The BSP keeps DCDC1 enabled until the AXP2101 hard-shutdown command. It does
not modify DCDC register `0x80`.

The TCA9554 initialization preloads output value `0x07` before configuring
EXIO0-2 as outputs, keeping LCD reset, LCD enable and touch reset released
without toggling the other expander pins. In SLEEP/OFF, after panel rails are
disabled, those three outputs are driven low. Audio power saving mutes the
initialized ES8311 speaker output and drives the direct GPIO46 amplifier
shutdown pin low; the previous mute/amp state is restored on ACTIVE.

## License

Apache-2.0. Derived from the Waveshare ESP32 components BSP; see `NOTICE`.

# BSP: Waveshare ESP32-S3-Touch-AMOLED-1.8 (V1)

Self-contained ESP-IDF board support package for the **Waveshare
ESP32-S3-Touch-AMOLED-1.8 (hardware revision V1)**. It is the exact hardware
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
| Graphics | LVGL 8 / 9 | `esp_lvgl_port` |

Target: **ESP32-S3** (8 MB octal PSRAM, 16 MB flash on the reference board).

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
project(my_project)
```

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

- `bsp_i2c_init() / bsp_i2c_deinit() / bsp_i2c_get_handle()`
- `bsp_display_start() / bsp_display_start_with_config()`
- `bsp_display_new()` (raw esp_lcd panel, no LVGL)
- `bsp_display_brightness_set() / bsp_display_backlight_on() / _off()`
- `bsp_display_lock() / bsp_display_unlock() / bsp_display_rotate()`
- `bsp_touch_new()`
- `bsp_io_expander_init()`
- `bsp_audio_init() / bsp_audio_codec_speaker_init() / bsp_audio_codec_microphone_init()`
- `bsp_sdcard_mount() / bsp_sdcard_unmount()`
- `bsp_spiffs_mount() / bsp_spiffs_unmount()`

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

## License

Apache-2.0. Derived from the Waveshare ESP32 components BSP; see `NOTICE`.

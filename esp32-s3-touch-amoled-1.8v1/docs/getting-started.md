# Getting started

This guide adds the BSP as an ESP-IDF component and brings up the display,
touch, and LVGL.

## Requirements

- Waveshare ESP32-S3-Touch-AMOLED-1.8 V1 hardware.
- ESP-IDF `>=5.3` with ESP32-S3 target support.
- A USB data connection for flashing and serial output.
- An application project using CMake and the ESP-IDF component manager.

The BSP declares its component-managed drivers in `idf_component.yml`. Resolve
dependencies with the component manager when configuring the application; do
not copy the BSP sources into an application source directory.

## Add the component

If the BSP directory is adjacent to the application, add its parent to
`EXTRA_COMPONENT_DIRS` in the project-level `CMakeLists.txt`:

```cmake
cmake_minimum_required(VERSION 3.16)

set(EXTRA_COMPONENT_DIRS "${CMAKE_CURRENT_LIST_DIR}/../bsps")

include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(my_board_app)
```

In the application component, declare the BSP dependency:

```cmake
idf_component_register(
    SRCS "main.c"
    INCLUDE_DIRS "."
    REQUIRES esp32-s3-touch-amoled-1.8v1
)
```

The BSP folder name contains a dot (`1.8`). ESP-IDF can use it as an extra
component directory, but registry dependency names permit only letters,
digits, `_`, and `-`. For registry publication, rename the component folder to
a dot-free name and update the component requirement accordingly.

## Configure the application

Set the target to ESP32-S3 and enable the board settings appropriate to the
reference hardware. These are representative defaults; choose flash/PSRAM
settings that match the actual module:

```ini
CONFIG_IDF_TARGET="esp32s3"
CONFIG_ESPTOOLPY_FLASHSIZE_16MB=y

CONFIG_SPIRAM=y
CONFIG_SPIRAM_MODE_OCT=y
CONFIG_SPIRAM_SPEED_80M=y
CONFIG_SPIRAM_USE_MALLOC=y

CONFIG_ESP_CONSOLE_USB_SERIAL_JTAG=y
CONFIG_FREERTOS_HZ=1000
CONFIG_BSP_LCD_RGB_BOUNCE_BUFFER_HEIGHT=8
CONFIG_FATFS_LFN_HEAP=y
```

The BSP Kconfig menu is **Component config → Board Support Package**. Important
options are summarized in [development and troubleshooting](./development.md)
and the sleep-specific options in [power management](./power-management.md).

## Start LVGL and create a screen

For an application that wants the BSP's standard power, settings, display and
telemetry services, the global facade can initialize them together:

```c
#include "bsp_api.h"

void app_main(void)
{
    const bsp_api_t *bsp = bsp_api_get();
    ESP_ERROR_CHECK(bsp->init());

    char json[768];
    ESP_ERROR_CHECK(bsp->invoke("telemetry.json", NULL, json, sizeof(json)));
    /* Continue with application UI initialization. */
}
```

This convenience initializer starts LVGL and the telemetry event loop, and
mounts `/settings`. It deliberately does not mount the SD card, start Wi-Fi, or
claim the serial REPL; those have application-specific ownership and may be
started through the relevant interface. Applications using this initializer
must not call `bsp_display_start()` a second time.

Applications that need complete control can continue to initialize individual
services directly:

```c
#include "bsp/esp-bsp.h"
#include "lvgl.h"

void app_main(void)
{
    lv_display_t *display = bsp_display_start();
    if (display == NULL) {
        return; /* Replace with application logging/error policy. */
    }

    ESP_ERROR_CHECK(bsp_display_backlight_on());

    if (!bsp_display_lock(0)) {
        return;
    }

#if LVGL_VERSION_MAJOR >= 9
    lv_obj_t *screen = lv_screen_active();
#else
    lv_obj_t *screen = lv_scr_act();
#endif

    lv_obj_t *label = lv_label_create(screen);
    lv_label_set_text(label, "Hello AMOLED");
    lv_obj_center(label);

    bsp_display_unlock();
}
```

`bsp_display_start()` initializes the display/touch path and starts the LVGL
handling task. It does not mean the screen must be at full brightness; set
brightness separately. Check every return value in production code and route
errors through the application's logging/recovery policy.

## Build and flash

From the application directory, use the normal ESP-IDF workflow:

```sh
idf.py set-target esp32s3
idf.py build
idf.py -p PORT flash monitor
```

Replace `PORT` with the serial port for the board. The BSP repository includes
a minimal `examples/hello_amoled` project; it can be configured and built from
that directory with the same commands.

The component's CMake build embeds its ULP-RISC-V battery-monitor program.
Power management defaults on, so the project should retain the ULP component
and reserve RTC slow memory as configured by ESP-IDF. A build that excludes
ULP support is not equivalent to a working SLEEP implementation.

## Next steps

- Add an app-owned screen container and follow [Display and AOD](./display-and-aod.md)
  before using AOD mode.
- Read [Power management](./power-management.md) before invoking SLEEP or OFF.
- Initialize optional storage or audio only when the application needs it;
  their setup and cleanup are described in [Peripheral APIs](./peripherals.md).

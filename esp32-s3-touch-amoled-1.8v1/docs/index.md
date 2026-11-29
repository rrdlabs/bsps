# BSP documentation

This documentation describes the Waveshare ESP32-S3-Touch-AMOLED-1.8 **V1**
board support package (BSP), its public interfaces, and integration into an
ESP-IDF application.

## Guides

1. [Getting started](./getting-started.md): dependency setup, configuration,
   build/flash commands, and a first display.
2. [Display and AOD](./display-and-aod.md): LVGL use, display control, color
   handling, and stationary-content shifting.
3. [Power management](./power-management.md): ACTIVE/AOD/SLEEP/OFF modes,
   board rail map, sleep sequence, ULP battery monitoring, and wake data.
4. [Peripheral APIs](./peripherals.md): shared I2C, touch gestures, audio,
   RTC, IMU, board probing, SD card, SPIFFS, and IO expander.
5. [Development and troubleshooting](./development.md): project layout,
   build procedure, diagnostic tips, and hardware verification.

The [README](../README.md) contains the project summary, pinout, component
registration example, and a compact API overview. Public declarations in
`include/bsp/` are the authoritative API contract; this guide explains usage
and board behavior around those APIs.

## Supported board and software

| Property | Support |
|---|---|
| Board | Waveshare ESP32-S3-Touch-AMOLED-1.8, hardware V1 |
| SoC | ESP32-S3 |
| Display | 368 × 448 SH8601 QSPI AMOLED |
| Touch | FT3168 / FT5x06 capacitive controller |
| Power management | AXP2101 PMU |
| I/O expander | TCA9554PWR |
| RTC | PCF85063A |
| IMU | QMI8658 |
| Audio | ES8311 codec and NS4150B speaker amplifier |
| Storage | 1-bit SDMMC microSD and optional SPIFFS partition |
| Graphics | LVGL 8 or 9 through `esp_lvgl_port` |
| ESP-IDF | `>=5.3`, as declared in `idf_component.yml` |

The BSP can identify V1 versus V2 from the touch-controller I2C address using
`bsp_board_detect_revision()`. This is not equivalent to V2 hardware support:
the current display and touch initialization paths remain for the V1
SH8601/FT3168-family combination.

The I2C probe API reports which known devices acknowledge on the bus. It does
not identify the display panel or detect the board revision; this BSP targets
V1 only.

## Important behavior in one page

- The application owns the UI. The BSP supplies panel/touch initialization
  and shifts one app-selected LVGL container for AOD burn-in mitigation.
- LVGL calls must be serialized with `bsp_display_lock()` and
  `bsp_display_unlock()`.
- `BSP_PWR_SLEEP` is a staged transition: light-sleep grace (300 seconds by
  default), then ULP-monitored deep sleep if not cancelled by BOOT.
- Deep sleep restarts the application on wake. It does not resume the stack
  frame that called `bsp_power_set_mode()`.
- The ULP uses GPIO14/15 as a bit-banged PMU I2C bus. Keep those pins and the
  electrical bus available while asleep; validate the bus on the actual board.
- AOD and power-saving functions do not replace application-level lifecycle
  management. Flush files, stop network/audio workloads, and unmount SD before
  requesting sleep or shutdown.

## Conventions

- Examples use `ESP_ERROR_CHECK()` to make setup failures visible. Production
  applications may instead handle each returned `esp_err_t` explicitly.
- Functions returning handles generally report initialization failure as
  `NULL`; check them before use.
- Paths such as `BSP_SD_MOUNT_POINT` and `BSP_SPIFFS_MOUNT_POINT` are Kconfig
  controlled and should be used instead of hard-coding mount directories.
- Register values and pin mappings in the power guide reflect the board
  information supplied for this BSP. Confirm electrical assumptions against
  the schematic and the exact board revision before changing rail sequencing.

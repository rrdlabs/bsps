# Development and troubleshooting

## Repository structure

| Path | Role |
|---|---|
| `CMakeLists.txt` | ESP-IDF component registration, dependencies, and ULP embedding |
| `Kconfig` | BSP configuration options |
| `idf_component.yml` | ESP-IDF and managed driver dependencies |
| `esp32_s3_touch_amoled_1_8.c` | Board drivers and display/audio/storage glue |
| `bsp_power.c` | AXP2101, power modes, sleep sequencing, wake reporting |
| `bsp_sensors.c` | RTC/IMU drivers, I2C device probing, expander event polling |
| `ulp/battery_monitor.c` | ULP-RISC-V periodic battery reader |
| `include/bsp/` | Public headers |
| `priv_include/` | Internal helpers |
| `examples/hello_amoled/` | Display, gesture, sensor, power telemetry, and expander diagnostics |
| `docs/` | User and developer guides |

Keep application policy in the application. The BSP should handle board
initialization and board-specific control while exposing failures to callers.

## Build the example

From the repository root, activate the ESP-IDF environment configured for the
project, then build the example:

```sh
cd examples/hello_amoled
idf.py set-target esp32s3
idf.py build
```

To flash and monitor:

```sh
idf.py -p PORT flash monitor
```

The BSP component has an embedded ULP-RISC-V target. A successful full build
should compile `ulp/battery_monitor.c`, link its ULP binary, and compile the
`esp32-s3-touch-amoled-1.8v1` component. If using a component-only build,
inspect the generated build system for the BSP target name instead of assuming
the application main component compiles.

## Configuration areas

The BSP Kconfig options group around:

- Shared I2C peripheral index and bus speed.
- SPIFFS and microSD mount points, limits, and optional format behavior.
- AOD brightness and display/LVGL buffer sizing.
- AOD low-battery brightness recommendation threshold and level.
- ESP-IDF power management and tickless idle.
- Sleep grace interval, ULP sample interval, and low-battery wake threshold.
- I2S peripheral index.

The hardware reference defaults assume an ESP32-S3 module with octal PSRAM and
16 MB flash. Verify the module variant before using those values.

## Troubleshooting

### Display is black

1. Confirm this is V1 hardware and that the SH8601 driver dependency resolved.
2. Check return values from `bsp_display_start()` and brightness setup.
3. Confirm panel enable/reset expander initialization and ALDO rail state.
4. Confirm the application calls `bsp_display_backlight_on()` or sets
   brightness explicitly.
5. Avoid power transitions during panel initialization.

### Colors look wrong

The panel path is RGB565 with a deliberate byte-order swap. Avoid enabling a
second RGB565 swap in LVGL or the display port. See
[Display and AOD](./display-and-aod.md).

### LVGL crashes or objects move unexpectedly

Serialize application LVGL operations using the BSP display lock. Keep AOD
containers alive and unmanaged by a layout while the shift timer is enabled.
Disable the shift before deleting or replacing the container.

### Component manager or CMake cannot resolve the BSP

Use the repository's parent directory in `EXTRA_COMPONENT_DIRS`, and spell
the component name exactly as its directory (`esp32-s3-touch-amoled-1.8v1`).
If using a registry-style dependency, rename the folder to remove the period
and update references.

### ULP compile or link errors

1. Confirm ESP-IDF is at least the version required by the component manifest.
2. Confirm ULP-RISC-V support is enabled and that the component CMake invokes
   `ulp_embed_binary()`.
3. Check that ULP RTC slow memory reservation is nonzero and large enough.
4. Confirm generated ULP symbol names match the selected `ulp_app_name`.

The installed toolchain must include the RISC-V ULP compiler as well as the
main Xtensa compiler.

### Deep sleep wakes but wake info is empty

Wake info is retained state and is most useful when queried early after boot.
`BSP_POWER_WAKE_NONE` is expected for ordinary resets, timer boots, or any
cause other than configured GPIO0/ULP wake. A button wake does not necessarily
have a battery sample. Check `battery_sample_valid` before using its
percentage.

### ULP reports a read error or does not wake at threshold

The low-power program bit-bangs the shared PMU bus. Verify GPIO14/15 are not
claimed by another peripheral, that PMU rails remain available, and that SDA
and SCL have valid high levels during deep sleep. Confirm the board revision
and pull-up path. Use the main CPU telemetry API to compare the PMU battery
register while awake. Do not interpret a bus error as a valid battery value.

### SD card behaves unexpectedly around sleep

Close file descriptors and unmount before SLEEP. The SD bus uses GPIO1–3,
including GPIO2/3 that overlap ESP32-S3 RTC-capable pin choices used by some
ULP peripherals; this BSP avoids the ULP hardware I2C pin pair by bit-banging
GPIO14/15.

## Hardware validation checklist

Software compilation does not verify electrical behavior. Before shipping,
test the actual board and document the results:

- Verify panel wake/reinitialization after SLEEP cancellation by GPIO0.
- Verify the five-minute timer path enters deep sleep (shorten the Kconfig
  value for controlled testing, respecting its configured minimum).
- Verify BOOT GPIO0 wakes deep sleep and the app reports button wake.
- Verify ULP reads AXP2101 register `0xA4` repeatedly and retains valid values.
- Safely test low-battery threshold wake without discharging the battery
  dangerously; use a controlled bench setup or test fixture.
- Measure idle/sleep current and confirm the intended AXP2101 rails are off.
- Check I2C line levels and pull-up behavior during ULP operation.
- Confirm SD is unmounted and application Wi-Fi/audio workloads stop before
  SLEEP.
- Test power transitions with USB VBUS disconnected and connected.
- Confirm application state that must survive deep sleep is persisted.
- Verify RTC and IMU presence with `bsp_board_probe_devices()` and validate
  their read/alarm paths on the board before relying on them.
- Treat TCA9554 PMU/RTC/IMU inputs as awake-only polling signals; they are not
  verified SoC deep-sleep wake routes.

## Reporting issues

Include board revision, ESP-IDF version, target configuration, the exact API
sequence, relevant serial logs, and whether the problem reproduces in the
minimal example. Do not include Wi-Fi credentials, private keys, or other
secrets in logs or bug reports.

# Peripheral APIs

The umbrella include is:

```c
#include "bsp/esp-bsp.h"
```

It includes the board interfaces and power API. Smaller headers are available
for display, touch, audio, power, and sensor interfaces.

## Shared I2C bus

The board routes I2C to SCL GPIO14 and SDA GPIO15. The bus is shared by the
TCA9554PWR expander, FT3168/FT5x06 touch controller, ES8311 codec, and AXP2101
PMU. The BSP selects the peripheral with `CONFIG_BSP_I2C_NUM` (default 1) and
uses 400 kHz by default when `CONFIG_BSP_I2C_FAST_MODE` is enabled.

```c
ESP_ERROR_CHECK(bsp_i2c_init());
i2c_master_bus_handle_t bus = bsp_i2c_get_handle();
if (bus == NULL) {
    /* Handle unavailable bus. */
}
```

Avoid adding duplicate device handles or changing shared bus timing without
coordinating with all devices. The ULP battery monitor also uses these physical
pins during deep sleep.

`bsp_board_probe_devices()` probes known addresses and returns a bitmask of
devices that acknowledged. For a touch-based revision probe, call
`bsp_board_detect_revision()` before starting the display:

```c
bsp_board_revision_t revision;
ESP_ERROR_CHECK(bsp_board_detect_revision(&revision));
switch (revision) {
case BSP_BOARD_REV_V1:
    /* FT3168-family touch at 0x38 */
    break;
case BSP_BOARD_REV_V2:
    /* CST816-family touch at 0x15 */
    break;
default:
    /* No unique touch-controller response; do not assume a revision. */
    break;
}
```

The detector initializes the power manager (enabling rails and releasing the
TCA9554 touch reset), waits 50 ms, and probes the touch addresses. It reports
`BSP_BOARD_REV_UNKNOWN` if neither or both addresses respond. This is a
touch-controller-based revision hint, not a display identification check:
the display is on QSPI, and this BSP currently initializes the V1 SH8601 only.
Detecting V2 does not make the CO5300 display or CST816 touch path supported.

## RTC and IMU

The QMI8658 IMU and PCF85063A RTC use the shared bus. Initialize them
explicitly and handle `ESP_ERR_NOT_FOUND` if an optional device is absent:

```c
if (bsp_imu_init() == ESP_OK) {
    bsp_imu_sample_t sample;
    ESP_ERROR_CHECK(bsp_imu_read(&sample)); /* acceleration mg; gyro degrees/s */
}

if (bsp_rtc_init() == ESP_OK) {
    bool oscillator_stopped = false;
    ESP_ERROR_CHECK(bsp_rtc_get_oscillator_stop_flag(&oscillator_stopped));
    if (oscillator_stopped) {
        /* RTC time is untrusted; synchronize from NTP when available. */
    }

    bsp_rtc_datetime_t time;
    ESP_ERROR_CHECK(bsp_rtc_get_time(&time));
    ESP_ERROR_CHECK(bsp_rtc_set_daily_alarm(7, 30, 0));
}
```

RTC years accepted by the BSP are 1970–2069. A daily alarm matches
hour/minute/second and ignores day/weekday. `bsp_rtc_poll_alarm()` reports and
clears the latched alarm flag. Neither the RTC alarm nor IMU motion detector is
configured as a SoC deep-sleep wake source.

Check `bsp_rtc_get_oscillator_stop_flag()` during boot after `bsp_rtc_init()`.
When it returns true, the PCF85063A OS flag indicates that the oscillator
stopped, commonly because backup power was lost; treat the clock as invalid and
resynchronize it (for example, from NTP). Reading the flag does not clear it;
setting the clock through `bsp_rtc_set_time()` writes the seconds register and
clears the OS flag.

`bsp_imu_set_wake_on_motion()` configures the driver's motion detector. The
board maps IMU_INT to TCA9554 EXIO6; use `bsp_board_poll_io_events()` to read
the raw EXIO4-EXIO6 levels in `input_level_mask`. PMU and RTC interrupt lines
are active-low according to the supplied board mapping; the IMU interrupt
polarity must be verified before interpreting its level. These are snapshots,
not queued events or edge counts, and are unavailable when the expander rail is
off.

## Touch

The default `bsp_display_start()` path initializes touch and makes it
available to LVGL. Retrieve its input device with
`bsp_display_get_input_dev()`. If using `bsp_touch_new()` directly, keep its
`esp_lcd_touch_handle_t` lifetime under application control and delete it with
the `esp_lcd_touch` API when finished.

Touch is not powered during SLEEP and therefore cannot wake the device from
that mode. AOD's touch wake, when configured, only applies while the touch
controller rail remains on.

## Audio

Initialize I2S and the ES8311 codec before opening playback or capture:

```c
ESP_ERROR_CHECK(bsp_audio_init(NULL)); /* Default mono, duplex, 16-bit, 22050 Hz. */

esp_codec_dev_handle_t speaker = bsp_audio_codec_speaker_init();
if (speaker == NULL) {
    /* Handle speaker initialization failure. */
}

esp_codec_dev_handle_t microphone = bsp_audio_codec_microphone_init();
if (microphone == NULL) {
    /* Handle microphone initialization failure. */
}
```

Use `esp_codec_dev` APIs to configure, open, read/write, and close codec
streams. The speaker amplifier control is GPIO46. `bsp_audio_power_save(true)`
temporarily mutes the speaker and disables the amplifier; passing false
restores the previous state. `bsp_audio_standby()` closes the BSP-owned speaker
and microphone codec handles and drives GPIO46 low. The handles remain
allocated and can be reopened later; call from application task context after
stopping app-owned audio work. SLEEP and OFF use this standby path.

The BSP header documents that there is no general audio deinitialization API.
If the application owns additional I2S resources, release them using the
appropriate ESP-IDF/codec lifecycle APIs.

## IO expander

`bsp_io_expander_init()` returns the TCA9554 handle or `NULL`. During power
manager initialization, EXIO0–EXIO2 are configured as outputs for LCD reset,
LCD enable, and touch reset. The BSP only changes those three bits for
sleep/wake sequencing; avoid independently changing them while the BSP owns
power transitions.

The remaining pins are inputs as configured by the expander. The polling API
uses the supplied board mapping EXIO4–EXIO6 for PMU, RTC, and IMU status; do
not use them as deep-sleep wake sources.

## microSD

The microSD slot uses 1-bit SDMMC: CLK GPIO2, CMD GPIO1, D0 GPIO3.

```c
ESP_ERROR_CHECK(bsp_sdcard_mount());
/* Use BSP_SD_MOUNT_POINT with standard file APIs. */
ESP_ERROR_CHECK(bsp_sdcard_unmount());
```

`bsp_sdcard` exposes the mounted `sdmmc_card_t` pointer. Check that the card
was mounted before dereferencing it. Unmount before SLEEP: SD pins/cards may
otherwise back-power rails or interfere with the board's low-power behavior.

Formatting on mount failure is disabled by default. Keep it disabled unless
the application intentionally accepts data loss on a failed mount. Mount
point and format policy are configurable through the BSP Kconfig options.

## SPIFFS

SPIFFS is mounted from the partition whose label is
`CONFIG_BSP_SPIFFS_PARTITION_LABEL` (default `storage`) at
`CONFIG_BSP_SPIFFS_MOUNT_POINT` (default `/spiffs`):

```c
ESP_ERROR_CHECK(bsp_spiffs_mount());

FILE *file = fopen(BSP_SPIFFS_MOUNT_POINT "/settings.txt", "w");
if (file != NULL) {
    fputs("ready\n", file);
    fclose(file);
}

ESP_ERROR_CHECK(bsp_spiffs_unmount());
```

Mount/unmount errors must be checked. Automatic formatting is disabled by
default; enabling format-on-mount-failure can permanently erase the partition.
Flush and close files before unmounting or entering OFF.

## Persistent settings (LittleFS)

The example's custom 16 MiB partition table reserves a dedicated 256 KiB
`settings_store` partition (data subtype `spiffs`) and mounts it at `/settings`.
The current example map uses 256 KiB; switching from an older partition map
relocates the app and storage partitions, so back up persistent settings before
flashing a repartitioned device.
The BSP settings API uses LittleFS and leaves mounting explicit:

```c
ESP_ERROR_CHECK(bsp_settings_mount());

const char config[] = "{\"theme\":\"dark\"}";
ESP_ERROR_CHECK(bsp_settings_write_atomic("config.json", config, sizeof(config) - 1));

char config_buf[512];
size_t config_len = 0;
ESP_ERROR_CHECK(bsp_settings_read_file("config.json", config_buf,
                                       sizeof(config_buf), &config_len));
ESP_LOGI("app", "Loaded %u bytes from %s", (unsigned)config_len,
         BSP_SETTINGS_CONFIG_PATH);
```

Absolute paths beneath `/settings` are also accepted, but `.` and `..`
components are rejected. The read helper always NUL-terminates and returns
`ESP_ERR_INVALID_SIZE` rather than silently truncating. Atomic writes use a
same-directory `.tmp` file, check write/flush/fsync/close, then rename it over
the target without first deleting the old file. Close application-owned files
before unmounting. `BSP_PWR_OFF` attempts to unmount this filesystem before
issuing PMU shutdown; make sure your application has finished writes and closed
all handles before requesting power-off.

Mount failures never trigger formatting. `bsp_settings_format()` erases the
partition and is available only while unmounted; call it only for an explicit
settings-only reset. `bsp_factory_reset()` unmounts and formats `settings_store`,
erases the entire default NVS partition (including Wi-Fi credentials and
application NVS values), then restarts the device. It returns an error and does
not reboot if an erase step fails; if NVS erase fails after LittleFS formatting,
the settings partition is already erased. Close files and stop all NVS users
before calling it. It does not erase the SD card, firmware, or OTA partitions.

The BSP does not automatically synchronize settings with the SD card;
applications can mirror the internal file after the atomic write and apply
their own conflict policy.

## Wi-Fi station manager

The Wi-Fi manager provides station initialization, synchronous scanning,
connection/status APIs, and a five-network most-recently-connected list stored
atomically in `settings_store`:

```c
ESP_ERROR_CHECK(bsp_wifi_init());

bsp_wifi_scan_result_t scan_results[12];
size_t scan_count = 0;
ESP_ERROR_CHECK(bsp_wifi_scan(scan_results, 12, &scan_count));

/* Password can be an empty string for an open network. */
ESP_ERROR_CHECK(bsp_wifi_connect("example-network", "your-password", 30000));

bsp_wifi_status_t status;
ESP_ERROR_CHECK(bsp_wifi_get_status(&status));
```

`bsp_wifi_scan()` blocks until the scan completes and returns up to the
provided capacity, strongest results first. Credentials are saved only after
the station receives an IP address. Successful networks are moved to the front
of the MRU list and older entries are discarded once five are stored.
`bsp_wifi_get_saved_networks()` lists SSIDs without exposing passwords;
`bsp_wifi_connect_saved()` connects by current list index, and
`bsp_wifi_forget_network()` removes one saved SSID. A failed credential write
disconnects the station and returns the storage error. Apps should check every
API result and call the manager from task context.

The manager owns the default Wi-Fi station interface and registers handlers on
ESP-IDF's default event loop. Initialize the default network interface and
event loop only once in the application; do not create a second default station
interface. The manager does not auto-connect on boot; the application can list
and try saved networks explicitly. Saved passwords are stored as plaintext in
the LittleFS settings partition. Use flash encryption and secure boot where
physical extraction is in scope. `bsp_factory_reset()` erases these credentials
along with the settings partition and default NVS.

## Console

The BSP console registers device commands and optionally starts a line-edited
REPL over the application's configured stdio (USB-Serial-JTAG in the example
configuration). `bsp_console_exec()` runs the same registered commands and
captures output for an LVGL terminal or WebUI:

```c
ESP_ERROR_CHECK(bsp_console_init(true)); /* false: no serial REPL */

char output[512];
int command_result = 0;
esp_err_t err = bsp_console_exec("axp status", output, sizeof(output),
                                 &command_result);
if (err == ESP_OK && command_result == 0) {
    /* Append output to an app-owned terminal widget while holding LVGL lock. */
}
```

The REPL task and `bsp_console_exec()` share a mutex around dispatch because
ESP-IDF's command parser uses a shared command-line buffer. Do not initialize a
second ESP console or start another REPL. The optional UI sink is called only
for programmatic executions and runs in the caller's task after the command
returns; copy its text if it must outlive the callback.

Registered commands are `help`, `free`, `reboot`, `factory-reset confirm`,
`settings cat config.json`, `settings format confirm`, `axp status`,
`power status|active|sleep|off`, and `wifi status|scan|saved|disconnect`.
Formatting and factory reset are destructive and require the literal
`confirm` argument; factory reset also erases all default NVS, including Wi-Fi
credentials. `power sleep` and `power off` may block or stop execution, and
`reboot` restarts immediately. Commands are parsed by `esp_console`; no shell,
pipes, or arbitrary command execution are provided.

## Error handling and resource ownership

- Most peripheral setup functions return `esp_err_t`; check the result and
  report it in application logs.
- Functions that return a handle use `NULL` for initialization failure.
- The BSP owns the shared bus, default display, and default input path once
  initialized. Do not delete those resources unless using a custom/raw setup
  with an explicitly documented cleanup sequence.
- Close files, unmount storage, and stop active streams before power-state
  transitions.
- Factory reset erases all default NVS data, not just BSP preferences.

## Unified telemetry and API facade

Include `bsp_api.h` when an application wants one stable entry point. The
facade provides typed interfaces for board initialization, power, telemetry,
settings, console, display, audio and RTC, plus a small string endpoint router.
For example:

```c
const bsp_api_t *bsp = bsp_api_get();
ESP_ERROR_CHECK(bsp->init());

char json[768];
ESP_ERROR_CHECK(bsp->invoke("telemetry.json", NULL, json, sizeof(json)));
```

`bsp->init()` initializes the power/I2C path, mounts `/settings`, starts the
V1 display/LVGL path and starts telemetry at 1 Hz. It does not mount SD, start
Wi-Fi, or claim a serial console. It is not a V2 panel initializer: the current
display implementation supports the V1 SH8601 only.

The telemetry worker caches power, RTC, IMU, Wi-Fi, SD, heap, uptime and
temperature data in a mutex-protected `bsp_telemetry_t`. Each poll posts
`BSP_EVENT_TELEMETRY_UPDATED`; VBUS, low-battery, SD-mount, power-button and
IMU movement edges also post the corresponding `BSP_EVENTS` IDs. The button
event bus consumes `bsp_power_poll_button()` while telemetry is running, so
applications should subscribe to its events instead of polling that same
button API concurrently. The movement event is a coarse acceleration-change
heuristic, not a calibrated gesture classifier. Fields with a corresponding
`*_valid` flag must be treated as unavailable when the flag is false.

Wi-Fi status queries do not start the radio. An uninitialized manager reports
a valid disconnected state; telemetry never starts Wi-Fi on its own. Initialize
the Wi-Fi manager explicitly if the application wants scan/connect behavior.

Supported `invoke` endpoints include `telemetry.json`, `power.mode`,
`display.bright`, `audio.vol`, `audio.beep`, `settings.read`,
`settings.write`, and `console.exec`. Settings writes use
`"relative/path\nfile contents"` as their argument. AOD mode needs the
application-owned LVGL content root and should be selected with the typed
`power.set_mode` function; the string router cannot supply that object.
`audio.beep` expects `"frequency_hz,duration_ms"` and obtains exclusive access
to the speaker stream for the duration of the cue.

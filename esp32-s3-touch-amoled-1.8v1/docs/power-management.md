# Power management

Power APIs are declared in [`power.h`](../include/bsp/power.h). The BSP uses
the AXP2101 at I2C address `0x34`, TCA9554PWR at `0x20`, direct amplifier
shutdown GPIO46, ESP-IDF power management, and ULP-RISC-V for battery sampling
during deep sleep.

## Power-mode summary

| Mode | Display and peripherals | CPU/power behavior | Exit behavior |
|---|---|---|---|
| `BSP_PWR_ACTIVE` | Display on at the saved user brightness; touch and configured peripherals available | CPU frequency fixed at 240 MHz | Normal operation |
| `BSP_PWR_AOD` | App-selected display content; low configured brightness; speaker muted | DFS from 80 to 240 MHz; automatic light sleep when idle; AOD rail mask | App requests another mode or touch may wake automatic light sleep |
| `BSP_PWR_SLEEP` | Panel sleeps; touch and peripheral LDOs disabled | Light-sleep grace; deep sleep is opt-in | BOOT wakes light sleep; if enabled, BOOT/ULP wakes deep sleep and reboots the app |
| `BSP_PWR_OFF` | Panel and peripheral rails disabled; codec/amp in standby | AXP2101 shutdown command | Board/PMU-dependent power-on sequence |

ACTIVE's 240 MHz setting configures ESP-IDF's CPU frequency behavior; it does
not mean both cores are forcibly pinned to application work. AOD's minimum
frequency is 80 MHz and its maximum is 240 MHz.

## Initialize and change modes

`bsp_power_set_mode()` initializes the power manager if needed. Explicit
initialization is also available and is useful when reading telemetry:

```c
ESP_ERROR_CHECK(bsp_power_init());
ESP_ERROR_CHECK(bsp_power_set_mode(BSP_PWR_ACTIVE, NULL));

/* aod_root is the LVGL container holding the app's chosen AOD widgets. */
ESP_ERROR_CHECK(bsp_power_set_mode(BSP_PWR_AOD, aod_root));
```

`bsp_power_get_mode()` returns the last successfully applied software mode.
It does not read back PMU rails. To make a battery-aware AOD choice, get
telemetry and pass its percentage to `bsp_power_get_aod_brightness_for_battery()`;
apply the returned level using `bsp_display_brightness_set()` when appropriate
for the application's UI policy.

Call the API from application task context and never while holding the LVGL
mutex. SLEEP and OFF are disruptive transitions: stop network activity, flush
data, and close SD files before requesting them. The BSP puts audio in standby
and unmounts SD; OFF also stops telemetry and unmounts `/settings`. An SD
unmount failure aborts the transition rather than cutting its power.

### ACTIVE

ACTIVE enables all six mapped peripheral LDOs (`0x3F` in AXP2101 register
`0x90`), releases the display/touch expander outputs, restores a sleeping
panel, restores any saved AOD mute/amp state, restores the stored user
brightness, and fixes the CPU at 240 MHz. The brightness is stored as an
integer percentage in `/settings/display_brightness`; if there is no saved
value yet, the BSP preserves the current initialized display brightness (or
uses 50% if the display has not set one). It does not reopen codec streams
closed for SLEEP.

Before entering AOD, SLEEP, or OFF, the BSP compares the current user brightness
with the stored value and atomically updates the settings file if it changed.
When leaving AOD, it preserves the user brightness from before AOD rather than
mistaking the temporary low AOD brightness for the user's preferred level.
Thus, returning to ACTIVE restores the previous brightness instead of forcing
100%. Applications can still change brightness with
`bsp_display_brightness_set()`; the latest ACTIVE brightness is persisted at
the next power-mode transition. The settings partition must be mounted
successfully for these transitions.

### AOD

AOD requires a non-NULL app-owned LVGL container and an initialized LVGL
display. It sets brightness from `CONFIG_BSP_DISPLAY_AOD_BRIGHTNESS` (default
10%), enables the AOD burn-in shift, applies LDO mask `0x2B`, and saves/mutes
an initialized speaker. The shift sequence is described in
[Display and AOD](./display-and-aod.md).

`bsp_audio_power_save()` preserves and restores the speaker's prior mute and
GPIO46 amplifier state. SLEEP and OFF call `bsp_audio_standby()`, which closes
the BSP-owned codec streams (entering the ES8311 driver's suspend path) and
forces the amplifier shutdown low. Closed streams remain allocated and can be
reopened after returning to application operation.

`bsp_power_get_aod_brightness_for_battery()` returns a brightness recommendation
from current battery percentage, using the configured AOD brightness above the
low-battery threshold and a separate lower level at or below it. It does not
read telemetry or change brightness automatically; applications can apply the
recommendation when their own battery policy refreshes.

### SLEEP: light sleep and optional ULP deep sleep

`BSP_PWR_SLEEP` enters panel sleep, closes the codec streams into standby,
unmounts SD, and disables peripheral rails. It then waits in light sleep for
`CONFIG_BSP_POWER_SLEEP_GRACE_SECONDS` (default **300 seconds / 5 minutes**).

- If BOOT GPIO0 wakes the CPU during the grace, the BSP restores ACTIVE and
  `bsp_power_set_mode()` returns.
- By default, after the grace period expires, the BSP remains in light sleep
  until BOOT GPIO0 wakes it. The transition to deep sleep is disabled unless
  `CONFIG_BSP_POWER_DEEP_SLEEP` is enabled in menuconfig.
- With deep sleep enabled, when the timer expires the BSP configures RTC GPIO0
  wake, loads and starts the ULP program, enables ULP wake, and enters deep
  sleep.
- In deep sleep, the ULP samples AXP2101 battery percentage from register
  `0xA4` every `CONFIG_BSP_POWER_ULP_SAMPLE_INTERVAL_SECONDS` (default 60).
- A valid sample at or below `CONFIG_BSP_POWER_ULP_LOW_BATTERY_THRESHOLD`
  (default 5%) wakes the main CPU. BOOT GPIO0 also wakes it.
- A deep-sleep wake resets the main application. It does not return through
  the blocking SLEEP call.

The ULP reads PMU I2C over GPIO15 (SDA) and GPIO14 (SCL) using RTC GPIO
bit-banging because the hardware RTC I2C controller's pin choices do not match
this board's PMU bus. The normal I2C controller and any other owner of these
pins must be idle before deep sleep. The ULP code has bounded clock-stretch
waits and reports failed reads in retained state; it does not treat an invalid
read as a low-battery event.

Call `bsp_power_get_wake_info()` early during startup, before entering another
SLEEP cycle:

```c
#include "esp_log.h"
#include "bsp/power.h"

bsp_power_wake_info_t wake;
ESP_ERROR_CHECK(bsp_power_get_wake_info(&wake));

if (wake.reason == BSP_POWER_WAKE_LOW_BATTERY) {
    /* Show a warning, reduce work, or perform a controlled shutdown. */
}
if (wake.battery_sample_valid) {
    ESP_LOGI("app", "Last ULP battery sample: %u%%", wake.battery_percent);
}
if (wake.battery_monitor_error) {
    ESP_LOGW("app", "ULP could not read the PMU battery register");
}
```

The sample fields are valid only when `battery_sample_valid` is true. A button
wake can have no ULP battery sample. Other reset causes produce
`BSP_POWER_WAKE_NONE`.

The transition turns off the peripheral rails, including the display and
touch rails. During the initial transition, the TCA9554 rail is briefly kept
on so its LCD/touch outputs can be driven low before the expander itself is
unpowered. DCDC1 remains on to supply the ESP32-S3; the BSP does not modify
AXP2101 DCDC register `0x80`.

### OFF

OFF turns off the panel, puts the codec and amplifier into standby, disables peripheral rails, and
sets the AXP2101 shutdown bit. It normally does not return. Flush application
storage and stop peripherals before calling it. Behavior when USB VBUS is
connected is PMU/board dependent.

### Runtime low-battery shutdown

The runtime monitor is opt-in. Start it after initializing the app's UI and
storage and after preparing the callback's context:

```c
static esp_err_t prepare_for_low_battery_shutdown(
    const bsp_power_telemetry_t *telemetry, void *user_ctx)
{
    app_show_low_battery_warning(telemetry->battery_percent, user_ctx);
    return app_flush_pending_writes(user_ctx);
}

ESP_ERROR_CHECK(bsp_power_battery_monitor_start(
    prepare_for_low_battery_shutdown, app_context));
```

The monitor samples the AXP2101 immediately and then every
`CONFIG_BSP_POWER_BATTERY_MONITOR_INTERVAL_SECONDS` (default 60 seconds). At or
below `CONFIG_BSP_POWER_LOW_BATTERY_THRESHOLD` (default 10%), when neither
charging nor connected to VBUS, it calls the application hook synchronously
from its own FreeRTOS task. The hook is the app's opportunity to warn the user
at **5%** and synchronously flush/commit application data before returning.
The callback's `telemetry.battery_percent_raw` retains the actual PMU reading
(for example, 10% at the shutdown reserve). It must not call
`bsp_power_set_mode()`. After the hook returns, the BSP proceeds with
`BSP_PWR_OFF` even if the hook reports a flush error; that error is logged
because a depleted battery cannot guarantee continued runtime. Keep the hook
bounded and avoid waiting for work that depends on the monitor task itself.

This service can be started only once and has no stop API. It does not start
automatically from `bsp_power_init()`, so applications that do not register the
callback do not get background polling or automatic shutdown.

#### Optional 85% battery saver

Enable `CONFIG_BSP_POWER_BATTERY_SAVER` to have the runtime monitor pause
AXP2101 charging at or above **85% raw charge** and resume it at or below 80%
(hysteresis prevents charge toggling around the cap). The PMU charger control
is left unchanged between 80% and 85%, and charging control is only adjusted
while VBUS is present. This setting is off by default and has no effect until
`bsp_power_battery_monitor_start()` is called. While connected to VBUS and at
or above 80%, the monitor increases its sampling frequency to once every five
seconds to reduce overshoot. This is a software SOC-based cap; actual stopping
point depends on the accuracy and update rate of the PMU's reported charge.

With the option enabled, general telemetry maps raw 0–85% to user-facing 0–100%
and clamps higher raw readings to 100%. `battery_percent_raw` always contains
the AXP2101 reading. The low-battery callback intentionally reports 5% in
`battery_percent` while retaining the real reading in `battery_percent_raw`.

## Board rail map used by this BSP

The following values are configured during `bsp_power_init()`. The mode mask
is written to LDO-enable register `0x90`.

| AXP2101 rail | Voltage register/value | ACTIVE `0x3F` | AOD `0x2B` | SLEEP |
|---|---:|:---:|:---:|:---:|
| ALDO1 | `0x92 = 0x1C` (3.3 V) | On | On | Off |
| ALDO2 | `0x93 = 0x1C` (3.3 V) | On | On | Off |
| ALDO3 | `0x94 = 0x19` (3.0 V) | On | Off | Off |
| ALDO4 | `0x95 = 0x0D` (1.8 V) | On | On | Off |
| BLDO1 | `0x96 = 0x07` (1.2 V) | On | Off | Off |
| BLDO2 | `0x97 = 0x17` (2.8 V) | On | On | Off |

The table follows the board-specific mapping provided for this BSP. Confirm
rail consumers and sequencing on the exact hardware before using these values
on another board.

The TCA9554 initialization preloads output `0x07` before setting EXIO0–EXIO2
as outputs. These are LCD reset, LCD enable, and touch reset. Other expander
pins are not part of this BSP's output mask. The speaker amplifier shutdown
pin is ESP32-S3 GPIO46, not an expander pin.

## Telemetry and PMU button events

`bsp_power_get_telemetry()` reads battery percentage, battery voltage, VBUS
voltage, system voltage, VBUS-present state, and charging state. Check its
`esp_err_t`; a failed I2C transaction means the output should not be treated as
a complete fresh reading.

Runtime monitor settings are `CONFIG_BSP_POWER_LOW_BATTERY_THRESHOLD` (default
10%) and `CONFIG_BSP_POWER_BATTERY_MONITOR_INTERVAL_SECONDS` (default 60
seconds; battery-saver polling increases to five seconds near the cap).
`CONFIG_BSP_POWER_BATTERY_SAVER` enables the optional 85% charge cap and
user-facing percentage remap; it is disabled by default.
`CONFIG_BSP_POWER_BACKUP_BATTERY_CHARGER` enables the AXP2101 100 uA backup
charger with 3.0 V termination; it is disabled by default and must only be
enabled when a compatible rechargeable backup cell is installed. Never enable
it for a non-rechargeable CR coin cell.

`bsp_power_poll_button()` polls and clears short-/long-press IRQ status in the
AXP2101. It is not an interrupt callback and should be called periodically
from an application task. The PMU button event path is separate from the
GPIO0 BOOT wake path.

`bsp_power_handle_button()` supplies an optional default policy: a short press
toggles ACTIVE/AOD when an AOD container is provided, or enters SLEEP when
there is no container; a long press requests OFF. Applications may implement
their own policy using the events instead.

## Kconfig options

The same BSP power and AOD settings can be overridden at compile time through
[`config.h`](../include/bsp/config.h). Set the corresponding `BSP_CONFIG_*`
macro there (or pass it as a compiler definition) to override its Kconfig
value; rebuild the BSP and application afterward. For example:

```c
#define BSP_CONFIG_POWER_DEEP_SLEEP 1
#define BSP_CONFIG_POWER_BATTERY_SAVER 1
/* Only for a compatible rechargeable backup cell; never a CR coin cell. */
#define BSP_CONFIG_POWER_BACKUP_BATTERY_CHARGER 0
```

Deep sleep still requires `CONFIG_BSP_POWER_MANAGEMENT` enabled in ESP-IDF
configuration. The charger switch defaults off for safety.

| Option | Default | Range | Purpose |
|---|---:|---:|---|
| `CONFIG_BSP_POWER_MANAGEMENT` | On | Boolean | Enables PM/FreeRTOS tickless idle |
| `CONFIG_BSP_POWER_DEEP_SLEEP` | Off | Boolean | Opts into ULP battery monitoring and deep sleep after the grace period |
| `CONFIG_BSP_POWER_SLEEP_GRACE_SECONDS` | 300 | 60–3600 s | Light-sleep grace before optional deep sleep |
| `CONFIG_BSP_POWER_LOW_BATTERY_THRESHOLD` | 10 | 1–50% | Runtime shutdown reserve that triggers the application hook |
| `CONFIG_BSP_POWER_BATTERY_MONITOR_INTERVAL_SECONDS` | 60 | 5–3600 s | Runtime battery sample interval |
| `CONFIG_BSP_POWER_BATTERY_SAVER` | Off | Boolean | Opts into 85% battery charge cap and user-facing percentage remap |
| `CONFIG_BSP_POWER_BACKUP_BATTERY_CHARGER` | Off | Boolean | Opts into AXP2101 backup-cell charging; rechargeable cell only |
| `CONFIG_BSP_POWER_ULP_SAMPLE_INTERVAL_SECONDS` | 60 | 10–3600 s | ULP battery sample period |
| `CONFIG_BSP_POWER_ULP_LOW_BATTERY_THRESHOLD` | 5 | 1–50% | Battery threshold that wakes the main CPU |
| `CONFIG_BSP_DISPLAY_AOD_BRIGHTNESS` | 10 | 1–100% | SH8601 brightness used in AOD |
| `CONFIG_BSP_DISPLAY_AOD_LOW_BATTERY_THRESHOLD` | 20 | 1–100% | Battery level at which the optional AOD helper switches recommendations |
| `CONFIG_BSP_DISPLAY_AOD_LOW_BATTERY_BRIGHTNESS` | 5 | 1–100% | Brightness recommendation at/below the low-battery threshold |

## Operational cautions

- Deep sleep wake is a reset/reboot. Persist any app state needed after wake
  outside ordinary RAM.
- Validate the RTC GPIO handoff, I2C pull-up behavior, and SDA/SCL line levels
  on the board during deep sleep. The GPIO bit-bang implementation has not
  been proven on every hardware revision or electrical configuration.
- Keep GPIO14/15 free of other use in deep sleep. Do not leave an application
  I2C transaction running as the CPU enters sleep.
- The ULP samples the PMU percentage register, not battery voltage; use the
  main CPU telemetry API for voltage and charger details.
- Test rail restoration and panel reinitialization on the physical board
  before shipping a product using SLEEP.

#include "bsp/console.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_console.h"
#include "esp_err.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_system.h"
#include "linenoise/linenoise.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

#include "bsp/power.h"
#include "bsp/settings.h"
#include "bsp/wifi.h"

static const char *TAG = "bsp_console";

#define BSP_CONSOLE_MAX_CMDLINE_LENGTH 256
#define BSP_CONSOLE_OUTPUT_LIMIT 4096

static SemaphoreHandle_t s_console_mutex;
static bool s_initialized;
static bool s_serial_repl_started;
static bsp_console_output_cb_t s_ui_sink;
static void *s_ui_sink_ctx;

static void console_repl_task(void *arg)
{
    (void)arg;
    for (;;) {
        char *line = linenoise("bsp> ");
        if (line == NULL) {
            vTaskDelay(pdMS_TO_TICKS(10));
            continue;
        }

        if (line[0] != '\0') {
            linenoiseHistoryAdd(line);
            if (xSemaphoreTake(s_console_mutex, portMAX_DELAY) == pdTRUE) {
                int command_result = 0;
                esp_err_t ret = esp_console_run(line, &command_result);
                if (ret == ESP_ERR_NOT_FOUND) {
                    printf("Unrecognized command\n");
                } else if (ret == ESP_OK && command_result != 0) {
                    printf("Command returned non-zero error code: %d\n", command_result);
                } else if (ret != ESP_OK && ret != ESP_ERR_INVALID_ARG) {
                    printf("Console error: %s\n", esp_err_to_name(ret));
                }
                xSemaphoreGive(s_console_mutex);
            }
        }
        linenoiseFree(line);
    }
}

static int command_free(int argc, char **argv)
{
    (void)argc;
    (void)argv;
    printf("Internal heap: %u bytes\n",
           (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
    printf("PSRAM free: %u bytes\n",
           (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
    printf("Minimum free heap: %u bytes\n",
           (unsigned)esp_get_minimum_free_heap_size());
    return 0;
}

static int command_reboot(int argc, char **argv)
{
    if (argc != 1) {
        printf("Usage: reboot\n");
        return 1;
    }
    printf("Rebooting\n");
    fflush(stdout);
    esp_restart();
    return 0;
}

static int command_factory_reset(int argc, char **argv)
{
    if (argc != 2 || strcmp(argv[1], "confirm") != 0) {
        printf("Usage: factory-reset confirm\n");
        printf("Erases settings_store and all default NVS data, then restarts\n");
        return 1;
    }
    printf("Erasing settings_store and default NVS, then restarting\n");
    fflush(stdout);
    esp_err_t ret = bsp_factory_reset();
    printf("Factory reset failed: %s\n", esp_err_to_name(ret));
    return 1;
}

static int command_settings(int argc, char **argv)
{
    if (argc == 3 && strcmp(argv[1], "cat") == 0 &&
        strcmp(argv[2], "config.json") == 0) {
        esp_err_t ret = bsp_settings_mount();
        if (ret != ESP_OK) {
            printf("Mount settings failed: %s\n", esp_err_to_name(ret));
            return 1;
        }

        char buffer[2048];
        size_t length = 0;
        ret = bsp_settings_read_file("config.json", buffer, sizeof(buffer), &length);
        if (ret != ESP_OK) {
            printf("Read config.json failed: %s\n", esp_err_to_name(ret));
            return 1;
        }
        fwrite(buffer, 1, length, stdout);
        printf("\n");
        return 0;
    }
    if (argc == 3 && strcmp(argv[1], "format") == 0 &&
        strcmp(argv[2], "confirm") == 0) {
        esp_err_t ret = bsp_settings_unmount();
        if (ret == ESP_OK) {
            ret = bsp_settings_format();
        }
        printf("Settings format: %s\n", esp_err_to_name(ret));
        return ret == ESP_OK ? 0 : 1;
    }
    printf("Usage: settings cat config.json | settings format confirm\n");
    return 1;
}

static int command_axp(int argc, char **argv)
{
    if (argc != 2 || strcmp(argv[1], "status") != 0) {
        printf("Usage: axp status\n");
        return 1;
    }

    bsp_power_telemetry_t telemetry;
    esp_err_t ret = bsp_power_get_telemetry(&telemetry);
    if (ret != ESP_OK) {
        printf("Read AXP2101 telemetry failed: %s\n", esp_err_to_name(ret));
        return 1;
    }
    printf("Battery: %u%% (raw %u%%), %u mV\n",
           telemetry.battery_percent, telemetry.battery_percent_raw,
           telemetry.battery_mv);
    printf("VBUS: %s, %u mV; system: %u mV; charging: %s (state %u)\n",
           telemetry.vbus_connected ? "present" : "absent",
           telemetry.vbus_mv, telemetry.system_mv,
           telemetry.charging ? "yes" : "no", telemetry.charge_state);
    return 0;
}

static int command_power(int argc, char **argv)
{
    if (argc != 2) {
        printf("Usage: power status|active|sleep|off\n");
        return 1;
    }
    if (strcmp(argv[1], "status") == 0) {
        bsp_power_mode_t mode;
        esp_err_t ret = bsp_power_get_mode(&mode);
        if (ret != ESP_OK) {
            printf("Read power mode failed: %s\n", esp_err_to_name(ret));
            return 1;
        }
        static const char *const names[] = {"ACTIVE", "AOD", "SLEEP", "OFF"};
        if ((unsigned)mode >= sizeof(names) / sizeof(names[0])) {
            printf("Power mode: unknown (%d)\n", mode);
            return 1;
        }
        printf("Power mode: %s\n", names[mode]);
        return 0;
    }

    bsp_power_mode_t requested_mode;
    if (strcmp(argv[1], "active") == 0) {
        requested_mode = BSP_PWR_ACTIVE;
    } else if (strcmp(argv[1], "sleep") == 0) {
        requested_mode = BSP_PWR_SLEEP;
    } else if (strcmp(argv[1], "off") == 0) {
        requested_mode = BSP_PWR_OFF;
    } else {
        printf("Usage: power status|active|sleep|off\n");
        return 1;
    }

    printf("Requesting power mode %s\n", argv[1]);
    fflush(stdout);
    esp_err_t ret = bsp_power_set_mode(requested_mode, NULL);
    if (ret != ESP_OK) {
        printf("Power transition failed: %s\n", esp_err_to_name(ret));
        return 1;
    }
    return 0;
}

static int command_wifi(int argc, char **argv)
{
    if (argc != 2) {
        printf("Usage: wifi status|scan|saved|disconnect\n");
        return 1;
    }
    if (strcmp(argv[1], "status") == 0) {
        bsp_wifi_status_t status;
        esp_err_t ret = bsp_wifi_get_status(&status);
        if (ret != ESP_OK) {
            printf("Read Wi-Fi status failed: %s\n", esp_err_to_name(ret));
            return 1;
        }
        if (!status.connected) {
            printf("Wi-Fi: disconnected\n");
        } else {
            printf("Wi-Fi: connected to %s, RSSI %d dBm, IPv4 %u.%u.%u.%u\n",
                   status.ssid, status.rssi,
                   (unsigned)(status.ipv4_addr & 0xFF),
                   (unsigned)((status.ipv4_addr >> 8) & 0xFF),
                   (unsigned)((status.ipv4_addr >> 16) & 0xFF),
                   (unsigned)((status.ipv4_addr >> 24) & 0xFF));
        }
        return 0;
    }
    if (strcmp(argv[1], "disconnect") == 0) {
        esp_err_t ret = bsp_wifi_disconnect();
        if (ret != ESP_OK) {
            printf("Wi-Fi disconnect failed: %s\n", esp_err_to_name(ret));
            return 1;
        }
        printf("Wi-Fi disconnected\n");
        return 0;
    }
    if (strcmp(argv[1], "saved") == 0) {
        bsp_wifi_saved_network_t networks[BSP_WIFI_MAX_SAVED_NETWORKS];
        size_t count = 0;
        esp_err_t ret = bsp_wifi_get_saved_networks(networks,
                                                     BSP_WIFI_MAX_SAVED_NETWORKS,
                                                     &count);
        if (ret != ESP_OK) {
            printf("Read saved Wi-Fi networks failed: %s\n", esp_err_to_name(ret));
            return 1;
        }
        for (size_t i = 0; i < count; ++i) {
            printf("%u: %s\n", (unsigned)i, networks[i].ssid);
        }
        if (count == 0) {
            printf("No saved Wi-Fi networks\n");
        }
        return 0;
    }
    if (strcmp(argv[1], "scan") == 0) {
        bsp_wifi_scan_result_t results[12];
        size_t count = 0;
        esp_err_t ret = bsp_wifi_scan(results,
                                      sizeof(results) / sizeof(results[0]),
                                      &count);
        if (ret != ESP_OK) {
            printf("Wi-Fi scan failed: %s\n", esp_err_to_name(ret));
            return 1;
        }
        for (size_t i = 0; i < count; ++i) {
            printf("%2u: %-32s RSSI %4d dBm channel %2u auth %d\n",
                   (unsigned)i, results[i].ssid, results[i].rssi,
                   results[i].channel, results[i].authmode);
        }
        printf("%u access point(s)\n", (unsigned)count);
        return 0;
    }
    printf("Usage: wifi status|scan|saved|disconnect\n");
    return 1;
}

static esp_err_t register_commands(void)
{
    const esp_console_cmd_t commands[] = {
        {.command = "free", .help = "Show internal and PSRAM heap", .func = command_free},
        {.command = "reboot", .help = "Restart the device", .func = command_reboot},
        {.command = "factory-reset", .help = "Erase settings and NVS; requires 'confirm'", .func = command_factory_reset},
        {.command = "settings", .help = "Read config or format settings with confirmation", .func = command_settings},
        {.command = "axp", .help = "Show AXP2101 power telemetry", .func = command_axp},
        {.command = "power", .help = "Query or change BSP power mode", .func = command_power},
        {.command = "wifi", .help = "Scan or inspect station and saved-network state", .func = command_wifi},
    };

    for (size_t i = 0; i < sizeof(commands) / sizeof(commands[0]); ++i) {
        esp_err_t ret = esp_console_cmd_register(&commands[i]);
        if (ret != ESP_OK) {
            ESP_LOGE(TAG, "Register command %s failed: %s",
                     commands[i].command, esp_err_to_name(ret));
            return ret;
        }
    }
    return ESP_OK;
}

esp_err_t bsp_console_init(bool start_serial_repl)
{
    if (s_initialized) {
        return s_serial_repl_started == start_serial_repl
                   ? ESP_OK
                   : ESP_ERR_INVALID_STATE;
    }
    if (s_console_mutex == NULL) {
        s_console_mutex = xSemaphoreCreateMutex();
        if (s_console_mutex == NULL) {
            return ESP_ERR_NO_MEM;
        }
    }

    esp_console_config_t config = ESP_CONSOLE_CONFIG_DEFAULT();
    config.max_cmdline_length = BSP_CONSOLE_MAX_CMDLINE_LENGTH;
    esp_err_t ret = esp_console_init(&config);
    if (ret != ESP_OK) {
        return ret;
    }
    ret = esp_console_register_help_command();
    if (ret == ESP_OK) {
        ret = register_commands();
    }
    if (ret != ESP_OK) {
        esp_console_deinit();
        return ret;
    }

    if (start_serial_repl) {
        linenoiseSetCompletionCallback(esp_console_get_completion);
        linenoiseSetHintsCallback((linenoiseHintsCallback *)esp_console_get_hint);
        linenoiseSetMultiLine(1);
        if (linenoiseSetMaxLineLen(BSP_CONSOLE_MAX_CMDLINE_LENGTH) < 0 ||
            linenoiseHistorySetMaxLen(32) == 0) {
            esp_console_deinit();
            return ESP_FAIL;
        }
        (void)linenoiseProbe();
        if (linenoiseIsDumbMode()) {
            ESP_LOGW(TAG, "Terminal lacks escape-sequence support; line editing may be limited");
        }

        BaseType_t task_result = xTaskCreate(console_repl_task, "bsp_console_repl",
                                             4096, NULL, 2, NULL);
        if (task_result != pdPASS) {
            esp_console_deinit();
            return ESP_ERR_NO_MEM;
        }
        s_serial_repl_started = true;
    }

    s_initialized = true;
    return ESP_OK;
}

esp_err_t bsp_console_exec(const char *cmdline, char *out_buf, size_t out_size,
                           int *cmd_ret)
{
    if (cmdline == NULL || (out_buf == NULL && out_size != 0) ||
        (out_buf != NULL && out_size == 0)) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!s_initialized || s_console_mutex == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    if (strnlen(cmdline, BSP_CONSOLE_MAX_CMDLINE_LENGTH) >=
        BSP_CONSOLE_MAX_CMDLINE_LENGTH) {
        return ESP_ERR_INVALID_SIZE;
    }
    if (xSemaphoreTake(s_console_mutex, portMAX_DELAY) != pdTRUE) {
        return ESP_ERR_TIMEOUT;
    }

    char *captured_text = NULL;
    size_t captured_length = 0;
    FILE *capture_stream = open_memstream(&captured_text, &captured_length);
    if (capture_stream == NULL) {
        xSemaphoreGive(s_console_mutex);
        return ESP_ERR_NO_MEM;
    }

    FILE *original_stdout = stdout;
    FILE *original_stderr = stderr;
    fflush(original_stdout);
    fflush(original_stderr);
    stdout = capture_stream;
    stderr = capture_stream;

    int command_result = 0;
    esp_err_t ret = esp_console_run(cmdline, &command_result);
    if (ret == ESP_ERR_NOT_FOUND) {
        fprintf(stderr, "Unrecognized command\n");
    } else if (ret != ESP_OK && ret != ESP_ERR_INVALID_ARG) {
        fprintf(stderr, "Console error: %s\n", esp_err_to_name(ret));
    }
    fflush(capture_stream);
    stdout = original_stdout;
    stderr = original_stderr;
    if (fclose(capture_stream) != 0 && ret == ESP_OK) {
        ret = ESP_FAIL;
    }

    if (out_buf != NULL) {
        size_t copy_length = captured_length < out_size - 1
                                 ? captured_length
                                 : out_size - 1;
        if (copy_length > BSP_CONSOLE_OUTPUT_LIMIT) {
            copy_length = BSP_CONSOLE_OUTPUT_LIMIT;
        }
        memcpy(out_buf, captured_text, copy_length);
        out_buf[copy_length] = '\0';
    }

    bsp_console_output_cb_t sink = s_ui_sink;
    void *sink_ctx = s_ui_sink_ctx;
    if (cmd_ret != NULL) {
        *cmd_ret = command_result;
    }
    xSemaphoreGive(s_console_mutex);

    if (sink != NULL && captured_text != NULL && captured_length != 0) {
        sink(captured_text, sink_ctx);
    }
    free(captured_text);
    return ret;
}

esp_err_t bsp_console_set_ui_sink(bsp_console_output_cb_t callback, void *user_ctx)
{
    if (!s_initialized || s_console_mutex == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    if (xSemaphoreTake(s_console_mutex, portMAX_DELAY) != pdTRUE) {
        return ESP_ERR_TIMEOUT;
    }
    s_ui_sink = callback;
    s_ui_sink_ctx = user_ctx;
    xSemaphoreGive(s_console_mutex);
    return ESP_OK;
}

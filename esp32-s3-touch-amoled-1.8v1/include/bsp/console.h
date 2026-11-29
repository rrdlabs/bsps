#pragma once

#include <stdbool.h>
#include <stddef.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef void (*bsp_console_output_cb_t)(const char *text, void *user_ctx);

/**
 * @brief Initialize the BSP console and optionally start the USB-Serial-JTAG REPL.
 *
 * When start_serial_repl is false, commands remain available through
 * bsp_console_exec(). The default ESP event loop must already exist if another
 * component owns it; this API does not initialize network services.
 */
esp_err_t bsp_console_init(bool start_serial_repl);

/**
 * @brief Run one registered command and capture its stdout/stderr output.
 *
 * out_buf may be NULL only when out_size is zero. Captured output is truncated
 * to fit and always NUL-terminated when out_buf is provided. cmd_ret receives
 * the command function's return code; the function return is the esp_console
 * parser/dispatch status.
 */
esp_err_t bsp_console_exec(const char *cmdline, char *out_buf, size_t out_size,
                           int *cmd_ret);

/**
 * @brief Set an optional sink invoked with output from bsp_console_exec().
 *
 * The callback runs in the caller's task after execution completes and must
 * copy any text it needs to retain.
 */
esp_err_t bsp_console_set_ui_sink(bsp_console_output_cb_t callback, void *user_ctx);

#ifdef __cplusplus
}
#endif

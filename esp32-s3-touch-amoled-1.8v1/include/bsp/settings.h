#pragma once

#include <stdbool.h>
#include <stddef.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

#define BSP_SETTINGS_PARTITION "settings_store"
#define BSP_SETTINGS_MOUNT_POINT "/settings"
#define BSP_SETTINGS_CONFIG_PATH BSP_SETTINGS_MOUNT_POINT "/config.json"
#define BSP_SETTINGS_DISPLAY_BRIGHTNESS_PATH "display_brightness"

/**
 * @brief Mount the dedicated LittleFS settings partition at /settings.
 *
 * Mounting is idempotent. A failed mount never formats the partition.
 */
esp_err_t bsp_settings_mount(void);

/**
 * @brief Unmount the settings filesystem.
 *
 * Close all open settings files before unmounting. Unmounting an already
 * unmounted filesystem succeeds.
 */
esp_err_t bsp_settings_unmount(void);

/**
 * @brief Check whether a relative settings path exists.
 *
 * @return true only when the filesystem is mounted and the path exists.
 */
bool bsp_settings_exists(const char *rel_path);

/**
 * @brief Read a settings file and NUL-terminate the returned data.
 *
 * @param rel_path Path relative to /settings; a leading slash is also accepted.
 * @param buf Destination buffer.
 * @param buf_size Destination buffer size, including space for the NUL.
 * @param out_len Optional number of bytes read, excluding the NUL.
 *
 * @return ESP_ERR_INVALID_SIZE if the file does not fit in the buffer.
 */
esp_err_t bsp_settings_read_file(const char *rel_path, char *buf, size_t buf_size,
                                 size_t *out_len);

/**
 * @brief Atomically replace a settings file using a temporary file and rename.
 *
 * Parent directories are created as needed. Do not have another writer update
 * the same path concurrently.
 */
esp_err_t bsp_settings_write_atomic(const char *rel_path, const void *data, size_t len);

/**
 * @brief Format the settings partition.
 *
 * This permanently erases settings and is permitted only while unmounted.
 */
esp_err_t bsp_settings_format(void);

/**
 * @brief Erase settings_store and the complete default NVS partition, then reboot.
 *
 * This permanently deletes LittleFS settings and all default NVS entries,
 * including application and Wi-Fi credentials. It does not erase the SD card,
 * firmware, or OTA partitions. Close all settings files and stop any code that
 * uses NVS before calling. On successful erase the device restarts; an error
 * is returned without rebooting.
 */
esp_err_t bsp_factory_reset(void);

#ifdef __cplusplus
}
#endif

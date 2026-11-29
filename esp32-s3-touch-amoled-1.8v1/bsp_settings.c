#include "bsp/settings.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "esp_check.h"
#include "esp_littlefs.h"
#include "esp_log.h"
#include "esp_system.h"
#include "nvs_flash.h"

static const char *TAG = "bsp_settings";
static bool s_mounted;

#define BSP_SETTINGS_PATH_MAX 256

static esp_err_t build_full_path(char *dst, size_t dst_size, const char *rel_path)
{
    if (dst == NULL || dst_size == 0 || rel_path == NULL || rel_path[0] == '\0') {
        return ESP_ERR_INVALID_ARG;
    }

    while (*rel_path == '/') {
        ++rel_path;
    }
    if (*rel_path == '\0') {
        return ESP_ERR_INVALID_ARG;
    }

    const char *component = rel_path;
    for (const char *cursor = rel_path;; ++cursor) {
        if (*cursor == '/' || *cursor == '\0') {
            size_t component_len = (size_t)(cursor - component);
            if (component_len == 0 ||
                (component_len == 1 && component[0] == '.') ||
                (component_len == 2 && component[0] == '.' && component[1] == '.') ||
                memchr(component, '\\', component_len) != NULL) {
                return ESP_ERR_INVALID_ARG;
            }
            if (*cursor == '\0') {
                break;
            }
            component = cursor + 1;
        }
    }

    int written = snprintf(dst, dst_size, "%s/%s", BSP_SETTINGS_MOUNT_POINT, rel_path);
    if (written < 0 || (size_t)written >= dst_size) {
        return ESP_ERR_INVALID_SIZE;
    }
    return ESP_OK;
}

static esp_err_t ensure_parent_directories(const char *path)
{
    char parent[BSP_SETTINGS_PATH_MAX];
    size_t path_len = strnlen(path, sizeof(parent));
    if (path_len == sizeof(parent)) {
        return ESP_ERR_INVALID_SIZE;
    }
    memcpy(parent, path, path_len + 1);

    char *last_slash = strrchr(parent, '/');
    if (last_slash == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    *last_slash = '\0';

    for (char *cursor = parent + 1; *cursor != '\0'; ++cursor) {
        if (*cursor != '/') {
            continue;
        }
        *cursor = '\0';
        if (mkdir(parent, 0775) != 0 && errno != EEXIST) {
            ESP_LOGE(TAG, "Create directory %s failed: errno=%d", parent, errno);
            return ESP_FAIL;
        }
        *cursor = '/';
    }
    if (mkdir(parent, 0775) != 0 && errno != EEXIST) {
        ESP_LOGE(TAG, "Create directory %s failed: errno=%d", parent, errno);
        return ESP_FAIL;
    }
    return ESP_OK;
}

esp_err_t bsp_settings_mount(void)
{
    if (s_mounted) {
        return ESP_OK;
    }

    const esp_vfs_littlefs_conf_t conf = {
        .base_path = BSP_SETTINGS_MOUNT_POINT,
        .partition_label = BSP_SETTINGS_PARTITION,
        .format_if_mount_failed = false,
        .dont_mount = false,
    };
    esp_err_t ret = esp_vfs_littlefs_register(&conf);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "Mount partition %s at %s failed: %s",
                 BSP_SETTINGS_PARTITION, BSP_SETTINGS_MOUNT_POINT, esp_err_to_name(ret));
        return ret;
    }

    s_mounted = true;
    size_t total = 0;
    size_t used = 0;
    ret = esp_littlefs_info(BSP_SETTINGS_PARTITION, &total, &used);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "Get LittleFS information failed: %s", esp_err_to_name(ret));
        esp_err_t unregister_ret = esp_vfs_littlefs_unregister(BSP_SETTINGS_PARTITION);
        if (unregister_ret == ESP_OK) {
            s_mounted = false;
        } else {
            ESP_LOGE(TAG, "Unmount after info failure failed: %s", esp_err_to_name(unregister_ret));
        }
        return ret;
    }

    ESP_LOGI(TAG, "Mounted %s at %s (%u/%u bytes used)",
             BSP_SETTINGS_PARTITION, BSP_SETTINGS_MOUNT_POINT,
             (unsigned)used, (unsigned)total);
    return ESP_OK;
}

esp_err_t bsp_settings_unmount(void)
{
    if (!s_mounted) {
        return ESP_OK;
    }

    esp_err_t ret = esp_vfs_littlefs_unregister(BSP_SETTINGS_PARTITION);
    if (ret == ESP_OK) {
        s_mounted = false;
    } else {
        ESP_LOGE(TAG, "Unmount partition %s failed: %s",
                 BSP_SETTINGS_PARTITION, esp_err_to_name(ret));
    }
    return ret;
}

bool bsp_settings_exists(const char *rel_path)
{
    if (!s_mounted) {
        return false;
    }

    char path[BSP_SETTINGS_PATH_MAX];
    if (build_full_path(path, sizeof(path), rel_path) != ESP_OK) {
        return false;
    }
    struct stat status;
    return stat(path, &status) == 0;
}

esp_err_t bsp_settings_read_file(const char *rel_path, char *buf, size_t buf_size,
                                 size_t *out_len)
{
    if (out_len != NULL) {
        *out_len = 0;
    }
    if (!s_mounted) {
        return ESP_ERR_INVALID_STATE;
    }
    if (buf == NULL || buf_size == 0) {
        return ESP_ERR_INVALID_ARG;
    }

    char path[BSP_SETTINGS_PATH_MAX];
    ESP_RETURN_ON_ERROR(build_full_path(path, sizeof(path), rel_path),
                        TAG, "Invalid settings path");

    FILE *file = fopen(path, "rb");
    if (file == NULL) {
        ESP_LOGE(TAG, "Open %s for reading failed: errno=%d", path, errno);
        return errno == ENOENT ? ESP_ERR_NOT_FOUND : ESP_FAIL;
    }

    esp_err_t ret = ESP_OK;
    size_t length = 0;
    if (fseek(file, 0, SEEK_END) != 0) {
        ret = ESP_FAIL;
    } else {
        long file_size = ftell(file);
        if (file_size < 0) {
            ret = ESP_FAIL;
        } else if ((unsigned long)file_size >= buf_size) {
            ret = ESP_ERR_INVALID_SIZE;
        } else if (fseek(file, 0, SEEK_SET) != 0) {
            ret = ESP_FAIL;
        } else {
            length = fread(buf, 1, (size_t)file_size, file);
            if (length != (size_t)file_size || ferror(file)) {
                ret = ESP_FAIL;
            } else {
                buf[length] = '\0';
            }
        }
    }
    if (fclose(file) != 0 && ret == ESP_OK) {
        ret = ESP_FAIL;
    }
    if (ret == ESP_OK && out_len != NULL) {
        *out_len = length;
    } else if (ret != ESP_OK) {
        ESP_LOGE(TAG, "Read %s failed: %s", path, esp_err_to_name(ret));
    }
    return ret;
}

esp_err_t bsp_settings_write_atomic(const char *rel_path, const void *data, size_t len)
{
    if (!s_mounted) {
        return ESP_ERR_INVALID_STATE;
    }
    if (data == NULL && len != 0) {
        return ESP_ERR_INVALID_ARG;
    }

    char path[BSP_SETTINGS_PATH_MAX];
    ESP_RETURN_ON_ERROR(build_full_path(path, sizeof(path), rel_path),
                        TAG, "Invalid settings path");
    ESP_RETURN_ON_ERROR(ensure_parent_directories(path), TAG, "Create settings path failed");

    char temp_path[BSP_SETTINGS_PATH_MAX + sizeof(".tmp")];
    int temp_path_len = snprintf(temp_path, sizeof(temp_path), "%s.tmp", path);
    if (temp_path_len < 0 || (size_t)temp_path_len >= sizeof(temp_path)) {
        return ESP_ERR_INVALID_SIZE;
    }

    FILE *file = fopen(temp_path, "wb");
    if (file == NULL) {
        ESP_LOGE(TAG, "Open temporary file %s failed: errno=%d", temp_path, errno);
        return ESP_FAIL;
    }

    esp_err_t ret = ESP_OK;
    size_t written = len == 0 ? 0 : fwrite(data, 1, len, file);
    if (written != len || fflush(file) != 0) {
        ret = ESP_FAIL;
    }
    if (ret == ESP_OK && fsync(fileno(file)) != 0) {
        ret = ESP_FAIL;
    }
    if (fclose(file) != 0 && ret == ESP_OK) {
        ret = ESP_FAIL;
    }
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "Flush temporary file %s failed: errno=%d", temp_path, errno);
        unlink(temp_path);
        return ret;
    }

    if (rename(temp_path, path) != 0) {
        ESP_LOGE(TAG, "Replace %s from %s failed: errno=%d", path, temp_path, errno);
        unlink(temp_path);
        return ESP_FAIL;
    }
    return ESP_OK;
}

esp_err_t bsp_settings_format(void)
{
    if (s_mounted) {
        return ESP_ERR_INVALID_STATE;
    }
    return esp_littlefs_format(BSP_SETTINGS_PARTITION);
}

esp_err_t bsp_factory_reset(void)
{
    ESP_LOGW(TAG, "Factory reset requested: erasing settings_store and default NVS");

    ESP_RETURN_ON_ERROR(bsp_settings_unmount(), TAG, "Unmount settings before factory reset failed");
    ESP_RETURN_ON_ERROR(bsp_settings_format(), TAG, "Format settings partition failed");
    ESP_RETURN_ON_ERROR(nvs_flash_erase(), TAG, "Erase default NVS partition failed");

    ESP_LOGW(TAG, "Factory reset complete; restarting");
    esp_restart();
}

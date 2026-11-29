#pragma once

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

#define BSP_BOOTLOADER_DOWNLOAD_REQUEST_MAGIC 0xB007D00DU

/**
 * @brief Request ROM download mode on the next reset.
 *
 * The request is consumed by the optional BSP bootloader splash component.
 * The caller must reboot after this function returns ESP_OK.
 */
esp_err_t bsp_bootloader_request_download_mode(void);

/**
 * @brief Clear a pending ROM download-mode request.
 */
esp_err_t bsp_bootloader_clear_download_mode_request(void);

#ifdef __cplusplus
}
#endif

#include "bsp/bootloader.h"

#include "soc/rtc_cntl_reg.h"
#include "soc/soc.h"

esp_err_t bsp_bootloader_request_download_mode(void)
{
    REG_WRITE(RTC_CNTL_STORE0_REG, BSP_BOOTLOADER_DOWNLOAD_REQUEST_MAGIC);
    return ESP_OK;
}

esp_err_t bsp_bootloader_clear_download_mode_request(void)
{
    REG_WRITE(RTC_CNTL_STORE0_REG, 0);
    return ESP_OK;
}

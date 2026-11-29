# Waveshare ESP32-S3-Touch-AMOLED-1.8 (V1) Board Support Package.
#
# The public headers (#include "bsp/esp-bsp.h") pull in LVGL and esp_lvgl_port,
# so those components are exposed transitively through the manifest's
# "public: true" flags. The explicit REQUIRES below mirror what the
# implementation needs directly and are proven against ESP-IDF 6.1.
idf_component_register(
    SRCS "esp32_s3_touch_amoled_1_8.c" "bsp_power.c" "bsp_sensors.c" "bsp_settings.c" "bsp_wifi.c" "bsp_console.c" "bsp_telemetry.c" "bsp_board.c" "bsp_api.c" "bsp_bootloader.c"
    INCLUDE_DIRS "include" "include/bsp"
    PRIV_INCLUDE_DIRS "priv_include"
    REQUIRES driver esp_driver_i2c esp_driver_gpio esp_driver_i2s esp_driver_sdmmc esp_lcd esp_pm esp_hw_support esp_rom esp_event esp_netif esp_wifi ulp espressif__esp_lcd_touch
    PRIV_REQUIRES esp_timer esp_driver_tsens spiffs esp_psram fatfs console joltwallet__littlefs nvs_flash waveshare__qmi8658 waveshare__pcf85063a
)

set(ulp_app_name ulp_bsp_power)
set(ulp_riscv_sources "ulp/battery_monitor.c")
set(ulp_exp_dep_srcs "bsp_power.c")
ulp_embed_binary(${ulp_app_name} "${ulp_riscv_sources}" "${ulp_exp_dep_srcs}")

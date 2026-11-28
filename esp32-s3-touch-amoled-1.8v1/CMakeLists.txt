# Waveshare ESP32-S3-Touch-AMOLED-1.8 (V1) Board Support Package.
#
# The public headers (#include "bsp/esp-bsp.h") pull in LVGL and esp_lvgl_port,
# so those components are exposed transitively through the manifest's
# "public: true" flags. The explicit REQUIRES below mirror what the
# implementation needs directly and are proven against ESP-IDF 6.1.
idf_component_register(
    SRCS "esp32_s3_touch_amoled_1_8.c"
    INCLUDE_DIRS "include" "include/bsp"
    PRIV_INCLUDE_DIRS "priv_include"
    REQUIRES driver esp_driver_i2c esp_driver_gpio esp_driver_i2s esp_lcd espressif__esp_lcd_touch
    PRIV_REQUIRES esp_timer spiffs esp_psram fatfs
)

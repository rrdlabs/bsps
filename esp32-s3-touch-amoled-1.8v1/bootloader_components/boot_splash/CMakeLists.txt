idf_component_register(
    SRCS "bootloader_splash.c"
    INCLUDE_DIRS "../../include"
    REQUIRES esp_rom esp_hal_gpio esp_hal_gpspi soc
)

idf_component_register(
    SRCS
        sdcard_init.c
    INCLUDE_DIRS .
    REQUIRES esp_hw_support fatfs freertos esp_driver_sdmmc esp_driver_gpio
)


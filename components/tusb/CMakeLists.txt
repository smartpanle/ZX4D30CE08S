set(requires custom_board fatfs wear_levelling esp_partition espressif__usb)

idf_component_register(
    SRC_DIRS .
    INCLUDE_DIRS .
    REQUIRES ${requires}
)
# main：LCD/Touch + LVGL + (lv_demo_benchmark | Brookesia) + SDCard + Debug
#
# 重要：idf_component_register 若同时写 SRCS 与 SRC_DIRS，SRC_DIRS 会被忽略（仅编 SRCS）。
# 因此这里用 SRCS 显式列出 main.c、network、以及（可选）brookesia 整棵子树。

set(main_requires
    hw_init
    qmsd_utils
    tusb
    sdcard_custom
    debug_terminal
    storage_nvs
    qmsd_network
    custom_board
    joltwallet__littlefs
    # esp_brookesia
    esp_http_client
    lwip
)

set(main_srcs main.c)
file(GLOB network_srcs "network/*.c")
list(APPEND main_srcs ${network_srcs})

set(main_includes . network)

if(CONFIG_EXAMPLE_MAIN_UI_BROOKESIA)
    list(APPEND main_requires espressif__esp_brookesia esp_lcd)
    list(APPEND main_includes brookesia)
    file(GLOB_RECURSE brookesia_srcs
        "brookesia/*.c"
        "brookesia/*.cpp")
    list(FILTER brookesia_srcs EXCLUDE REGEX "copy\\.cpp$")
    list(APPEND main_srcs ${brookesia_srcs})
endif()

idf_component_register(
    SRCS ${main_srcs}
    INCLUDE_DIRS ${main_includes}
    REQUIRES ${main_requires}
)

if(CONFIG_EXAMPLE_MAIN_UI_BROOKESIA)
    target_compile_options(${COMPONENT_LIB} PRIVATE -Wno-missing-field-initializers)
endif()

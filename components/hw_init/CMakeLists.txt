set(srcs
    "hw_init.c"
    "lcd/lcd_backlight.c"
    "input/touch_init.c"
    "input/touch_rotation_helper.c"
    "input/knob_init.c"
    "helpers/lcd_orientation_helper.c"
    "lcd/lcd_init_rgb.c"
)

set(include_dirs "." "lcd" "input" "helpers")

set(component_requires driver esp_lcd esp_lvgl_adapter esp_driver_ledc i2c_bus custom_board esp_lcd_touch_cst3240)

idf_component_register(
    SRCS ${srcs}
    INCLUDE_DIRS ${include_dirs}
    REQUIRES ${component_requires}
)
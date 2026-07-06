/*
 * SPDX-FileCopyrightText: 2024 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <stdbool.h>
#include "esp_log.h"
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_panel_io.h"
#include "esp_lv_adapter_display.h"
#include "driver/gpio.h"
#include "sdkconfig.h"

#ifdef __cplusplus
extern "C" {
#endif

#define HW_LCD_H_RES    800
#define HW_LCD_V_RES    480

#define HW_USE_TOUCH    1
#define HW_USE_ENCODER  0

esp_err_t hw_lcd_init(esp_lcd_panel_handle_t *panel_handle,
                      esp_lcd_panel_io_handle_t *io_handle,
                      esp_lv_adapter_tear_avoid_mode_t tear_avoid_mode,
                      esp_lv_adapter_rotation_t rotation);
esp_err_t hw_lcd_deinit(void);
int hw_lcd_get_te_gpio(void);

#if HW_USE_TOUCH
#include "esp_lcd_touch.h"

esp_err_t hw_touch_init(esp_lcd_touch_handle_t *touch_handle,
                        esp_lv_adapter_rotation_t rotation);

#endif

#if HW_USE_ENCODER
#include "iot_knob.h"
#include "iot_button.h"

const knob_config_t *hw_knob_get_config(void);
button_handle_t hw_knob_get_button(void);

#endif

uint32_t hw_lcd_get_bus_freq_hz(void);
uint8_t hw_lcd_get_bus_data_lines(void);
uint8_t hw_lcd_get_bits_per_pixel(void);

/**
 * @brief 初始化背光 GPIO/LEDC（各 lcd_init 在适当时机调用；BOARD_PIN_BLED 为 NC 时直接返回 OK）。
 */
esp_err_t hw_board_backlight_init(void);

/**
 * @brief 设置背光亮度 0–100（%）。PWM 下映射 LEDC 占空比；GPIO 下仅 0 关 / 非 0 开。
 */
esp_err_t hw_board_backlight_set_percent(uint8_t brightness_percent);

/**
 * @brief 全亮(100%)或全关(0%)，等价于 hw_board_backlight_set_percent。
 */
esp_err_t hw_board_backlight_set(bool on);

/**
 * @brief 获取背光输出状态。
 */
bool hw_board_backlight_get_output(void);

/**
 * @brief 获取背光亮度 0–100（%）。
 */
uint8_t hw_board_backlight_get_percent(void);

#ifdef __cplusplus
}
#endif

/*
 * SPDX-FileCopyrightText: 2025 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include "driver/i2c_master.h"
#include <stdbool.h>
#include "esp_log.h"
#include "esp_check.h"
#include "hw_init.h"
#include "input/touch_rotation_helper.h"
#include "i2c_device.h"

#if HW_USE_TOUCH

#define HW_TOUCH_I2C_SDA_PIN                (GPIO_NUM_14)
#define HW_TOUCH_I2C_SCL_PIN                (GPIO_NUM_15)
#define HW_TOUCH_INT_PIN                    (GPIO_NUM_0)
#define HW_TOUCH_RST_PIN                    (GPIO_NUM_1)

#include "esp_lcd_touch_cst3240.h"
#define HW_LCD_TOUCH_RST                (HW_TOUCH_RST_PIN)
#define HW_LCD_TOUCH_INT                (HW_TOUCH_INT_PIN)
#define HW_I2C_SDA                      (HW_TOUCH_I2C_SDA_PIN)
#define HW_I2C_SCL                      (HW_TOUCH_I2C_SCL_PIN)
#define TOUCH_CONTROLLER_NAME           "CST3240"
#define TOUCH_CONTROLLER_TYPE_CST3240   1

#define TOUCH_ROTATION_TYPE             TOUCH_ROTATION_MIPI_DSI

#define HW_I2C_NUM                          (I2C_NUM_0)
#define HW_I2C_CLK_SPEED_HZ                 (400000)

static const char *TAG = "hw_touch_init";
static i2c_master_bus_handle_t s_touch_i2c_bus = NULL;
static I2CDevice_t s_touch_i2c_device = NULL;

static esp_err_t hw_touch_i2c_init(void)
{
    if (s_touch_i2c_bus) {
        return ESP_OK;
    }

    if (s_touch_i2c_device == NULL) {
        s_touch_i2c_device = i2c_malloc_device(HW_I2C_NUM, HW_I2C_SDA, HW_I2C_SCL, HW_I2C_CLK_SPEED_HZ, 0x5A);
    }
    ESP_RETURN_ON_FALSE(s_touch_i2c_device, ESP_FAIL, TAG, "i2c_bus init failed");

    s_touch_i2c_bus = i2c_dev_get_bus_handle(HW_I2C_NUM);
    if (!s_touch_i2c_bus) {
#if defined(TOUCH_CONTROLLER_TYPE_ILI2130) || defined(TOUCH_CONTROLLER_TYPE_CST3240)
        /* 这两类驱动走 i2c_device(driver_data) 直接收发，不依赖 panel_io/bus_handle */
        ESP_LOGW(TAG, "i2c bus handle is NULL, continue with i2c_device backend");
#else
        ESP_RETURN_ON_FALSE(false, ESP_FAIL, TAG, "get i2c bus handle failed");
#endif
    }

    return ESP_OK;
}

esp_err_t hw_touch_init(esp_lcd_touch_handle_t *ret_touch, esp_lv_adapter_rotation_t rotation)
{
    ESP_LOGI(TAG, "Initializing touch controller (%s)", TOUCH_CONTROLLER_NAME);

    ESP_RETURN_ON_ERROR(hw_touch_i2c_init(), TAG, "hw_touch_i2c_init failed");

    bool swap_xy = false;
    bool mirror_x = false;
    bool mirror_y = false;
    touch_get_rotation_flags(TOUCH_ROTATION_TYPE, rotation, &swap_xy, &mirror_x, &mirror_y);


    const esp_lcd_touch_config_t tp_cfg = {
        .x_max = HW_LCD_H_RES,
        .y_max = HW_LCD_V_RES,
        .rst_gpio_num = HW_LCD_TOUCH_RST,
        .int_gpio_num = HW_LCD_TOUCH_INT,
        .levels = {
            .reset = 0,
            .interrupt = 0,
        },
        .flags = {
            .swap_xy = swap_xy,
            .mirror_x = mirror_x,
            .mirror_y = mirror_y,
        },
        .interrupt_callback = NULL,
        .driver_data = s_touch_i2c_device,
    };

    ESP_LOGI(TAG,
             "esp_lcd_touch cfg: rotation=%d swap_xy=%d mirror_x=%d mirror_y=%d x_max=%u y_max=%u (ILI2130: 坐标先按 Get_Panel/0x21 缩放，再应用 flags)",
             (int)rotation,
             (int)tp_cfg.flags.swap_xy,
             (int)tp_cfg.flags.mirror_x,
             (int)tp_cfg.flags.mirror_y,
             (unsigned)tp_cfg.x_max,
             (unsigned)tp_cfg.y_max);

    /* Initialize touch controller based on type */
    if (i2c_device_change_addr(s_touch_i2c_device, ESP_LCD_TOUCH_IO_I2C_CST3240_ADDRESS) != I2C_OK) {
        ESP_LOGE(TAG, "i2c_device_change_addr failed");
        return ESP_FAIL;
    }
    if (i2c_device_set_reg_bits(s_touch_i2c_device, I2C_REG_16BIT_BIG) != I2C_OK) {
        ESP_LOGE(TAG, "i2c_device_set_reg_bits failed");
        return ESP_FAIL;
    }
    return esp_lcd_touch_new_i2c_cst3240(NULL, &tp_cfg, ret_touch);
}

#endif

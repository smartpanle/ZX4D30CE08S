/*
 * SPDX-FileCopyrightText: 2024 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: CC0-1.0
 */

#include "hw_init.h"

#include "esp_lcd_panel_rgb.h"
#include "driver/gpio.h"
#include "custom_board.h"
#include "esp_log.h"
#include "esp_check.h"
#include "sdkconfig.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "hw_lcd_init";

typedef struct {
    gpio_num_t pclk;
    gpio_num_t hsync;
    gpio_num_t vsync;
    gpio_num_t de;
    gpio_num_t disp_en;
    gpio_num_t data[16]; /* RGB565: D1..D11 + D13..D17 */
} hw_rgb_lcd_pins_t;

static const hw_rgb_lcd_pins_t s_rgb_pins = {
    .pclk = LCD_PCLK_GPIO,
    .hsync = LCD_HSYNC_GPIO,
    .vsync = LCD_VSYNC_GPIO,
    .de = LCD_DE_GPIO,
    .disp_en = LCD_DISP_EN_GPIO,
    .data = {
        LCD_D1_GPIO,
        LCD_D2_GPIO,
        LCD_D3_GPIO,
        LCD_D4_GPIO,
        LCD_D5_GPIO,
        LCD_D6_GPIO,
        LCD_D7_GPIO,
        LCD_D8_GPIO,
        LCD_D9_GPIO,
        LCD_D10_GPIO,
        LCD_D11_GPIO,
        LCD_D13_GPIO,
        LCD_D14_GPIO,
        LCD_D15_GPIO,
        LCD_D16_GPIO,
        LCD_D17_GPIO,
    },
};

static esp_err_t rgb_set_display_enable(bool on)
{
    if (s_rgb_pins.disp_en < 0) {
        return ESP_OK;
    }
    return gpio_set_level(s_rgb_pins.disp_en, on ? 1 : 0);
}

static esp_err_t rgb_touch_reset_pulse(void)
{
    if (TP_I2C_RST_PIN < 0) {
        return ESP_OK;
    }
    ESP_RETURN_ON_ERROR(gpio_set_level(TP_I2C_RST_PIN, 0), TAG, "tp rst low failed");
    vTaskDelay(pdMS_TO_TICKS(10));
    ESP_RETURN_ON_ERROR(gpio_set_level(TP_I2C_RST_PIN, 1), TAG, "tp rst high failed");
    vTaskDelay(pdMS_TO_TICKS(1300));
    return ESP_OK;
}

/** 背光 / DISP_EN / 触摸相关 GPIO */
static void hw_rgb_lcd_init_gpio(void)
{
    if (LCD_BL_PIN >= 0) {
        ESP_ERROR_CHECK(hw_board_backlight_init());
        ESP_ERROR_CHECK(hw_board_backlight_set_percent(0));
    }

    if (s_rgb_pins.disp_en >= 0) {
        gpio_config_t disp_cfg = {
            .pin_bit_mask = 1ULL << s_rgb_pins.disp_en,
            .mode = GPIO_MODE_OUTPUT,
            .pull_up_en = GPIO_PULLUP_DISABLE,
            .pull_down_en = GPIO_PULLDOWN_DISABLE,
            .intr_type = GPIO_INTR_DISABLE,
        };
        ESP_ERROR_CHECK(gpio_config(&disp_cfg));
        ESP_ERROR_CHECK(rgb_set_display_enable(true));
    }

    if (TP_I2C_RST_PIN != GPIO_NUM_NC) {
        gpio_config_t tp_rst_cfg = {
            .pin_bit_mask = 1ULL << (unsigned)TP_I2C_RST_PIN,
            .mode = GPIO_MODE_OUTPUT,
            .pull_up_en = GPIO_PULLUP_DISABLE,
            .pull_down_en = GPIO_PULLDOWN_DISABLE,
            .intr_type = GPIO_INTR_DISABLE,
        };
        ESP_ERROR_CHECK(gpio_config(&tp_rst_cfg));
        ESP_ERROR_CHECK(gpio_set_level(TP_I2C_RST_PIN, 1));
    }

    if (TP_I2C_INT_PIN != GPIO_NUM_NC) {
        gpio_config_t tp_int_cfg = {
            .pin_bit_mask = 1ULL << (unsigned)TP_I2C_INT_PIN,
            .mode = GPIO_MODE_INPUT,
            .pull_up_en = GPIO_PULLUP_DISABLE,
            .pull_down_en = GPIO_PULLDOWN_DISABLE,
            .intr_type = GPIO_INTR_DISABLE,
        };
        ESP_ERROR_CHECK(gpio_config(&tp_int_cfg));
    }

    ESP_ERROR_CHECK(rgb_touch_reset_pulse());
}

/* LCD size */
#define EXAMPLE_LCD_H_RES (800)
#define EXAMPLE_LCD_V_RES (480)


#define HW_LCD_PIXEL_CLOCK_HZ                   (25 * 1000 * 1000)
#define HW_LCD_HSYNC                            (4)
#define HW_LCD_HBP                              (8)
#define HW_LCD_HFP                              (8)
#define HW_LCD_VSYNC                            (4)
#define HW_LCD_VBP                              (8)
#define HW_LCD_VFP                              (8)

#define HW_LCD_DATA_WIDTH                       (16)
#define HW_LCD_BIT_PER_PIXEL                    (16)
#define HW_LCD_BOUNCE_BUFFER_HEIGHT             (30)

static esp_lcd_panel_handle_t s_panel_handle;

esp_err_t hw_lcd_init(esp_lcd_panel_handle_t *panel_handle, esp_lcd_panel_io_handle_t *io_handle, esp_lv_adapter_tear_avoid_mode_t tear_avoid_mode, esp_lv_adapter_rotation_t rotation)
{
    ESP_LOGI(TAG, "hw_lcd_init");

    const hw_rgb_lcd_pins_t *pins = &s_rgb_pins;
    hw_rgb_lcd_init_gpio();


    /* ZX4D30CE40S RGB 16bit 走 D1..D11 + D13..D17，D0/D12 需要固定拉高 */
    gpio_config_t io_conf = {
        .intr_type = GPIO_INTR_DISABLE,
        .mode = GPIO_MODE_OUTPUT,
        .pin_bit_mask = (1ULL << LCD_D0_GPIO) | (1ULL << LCD_D12_GPIO),
        .pull_up_en = GPIO_PULLUP_ENABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
    };
    ESP_ERROR_CHECK(gpio_config(&io_conf));
    ESP_ERROR_CHECK(gpio_set_level(LCD_D0_GPIO, 1));
    ESP_ERROR_CHECK(gpio_set_level(LCD_D12_GPIO, 1));

    ESP_LOGI(TAG, "Initialize RGB panel");
    esp_lcd_rgb_panel_config_t panel_conf = {
        .clk_src = LCD_CLK_SRC_PLL160M,
        .dma_burst_size = 64,
        .data_width = HW_LCD_DATA_WIDTH,
        .in_color_format = LCD_COLOR_FMT_RGB565,
        .out_color_format = LCD_COLOR_FMT_RGB565,
        .de_gpio_num = pins->de,
        .pclk_gpio_num = pins->pclk,
        .vsync_gpio_num = pins->vsync,
        .hsync_gpio_num = pins->hsync,
        .disp_gpio_num = pins->disp_en,
        .data_gpio_nums = {
            pins->data[0],
            pins->data[1],
            pins->data[2],
            pins->data[3],
            pins->data[4],
            pins->data[5],
            pins->data[6],
            pins->data[7],
            pins->data[8],
            pins->data[9],
            pins->data[10],
            pins->data[11],
            pins->data[12],
            pins->data[13],
            pins->data[14],
            pins->data[15],
        },
        .timings = {
            .pclk_hz = HW_LCD_PIXEL_CLOCK_HZ,
            .h_res = HW_LCD_H_RES,
            .v_res = HW_LCD_V_RES,
            .hsync_back_porch = HW_LCD_HBP,
            .hsync_front_porch = HW_LCD_HFP,
            .hsync_pulse_width = HW_LCD_HSYNC,
            .vsync_back_porch = HW_LCD_VBP,
            .vsync_front_porch = HW_LCD_VFP,
            .vsync_pulse_width = HW_LCD_VSYNC,
            .flags = {
                .pclk_active_neg = true,
            },
        },
        /* 帧缓冲在 PSRAM：开启 bounce buffer，由驱动在内部 SRAM 分配双缓冲，CPU 分段从 PSRAM 拷到 bounce 再 DMA，带宽更稳 */
        .flags.fb_in_psram = 1,
        .flags.bb_invalidate_cache = 1,
        .num_fbs = esp_lv_adapter_get_required_frame_buffer_count(tear_avoid_mode, rotation),
        .bounce_buffer_size_px = HW_LCD_H_RES * HW_LCD_BOUNCE_BUFFER_HEIGHT,
    };
    ESP_ERROR_CHECK(esp_lcd_new_rgb_panel(&panel_conf, &s_panel_handle));
    // ESP_ERROR_CHECK(esp_lcd_panel_reset(s_panel_handle));
    ESP_ERROR_CHECK(esp_lcd_panel_init(s_panel_handle));

    *panel_handle = s_panel_handle;
    if (io_handle) {
        *io_handle = NULL;
    }

    ESP_LOGI(TAG, "Turning on LCD backlight (%d%%)", CONFIG_CUSTOM_BOARD_LCD_DEFAULT_BRIGHTNESS);
    ESP_ERROR_CHECK(hw_board_backlight_set_percent(CONFIG_CUSTOM_BOARD_LCD_DEFAULT_BRIGHTNESS));

    return ESP_OK;
}

esp_err_t hw_lcd_deinit(void)
{
    if (s_panel_handle) {
        /* 有些lcd面板可以通过寄存器关闭显示 */
        esp_lcd_panel_disp_on_off(s_panel_handle, false);
        /* 删除lcd面板 */
        esp_lcd_panel_del(s_panel_handle);
        s_panel_handle = NULL;
    }

    return ESP_OK;
}

int hw_lcd_get_te_gpio(void)
{
    return GPIO_NUM_NC;
}

uint32_t hw_lcd_get_bus_freq_hz(void)
{
    return 0;
}

uint8_t hw_lcd_get_bus_data_lines(void)
{
    return HW_LCD_DATA_WIDTH;
}

uint8_t hw_lcd_get_bits_per_pixel(void)
{
    return HW_LCD_BIT_PER_PIXEL;
}

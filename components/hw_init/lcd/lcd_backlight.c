/*
 * SPDX-License-Identifier: Apache-2.0
 * 板级 LCD 背光：GPIO 开关或 LEDC PWM（固定频率，亮度 0–100% → 占空比）。
 */

#include "hw_init.h"
#include "custom_board.h"
#include "driver/gpio.h"
#include "esp_check.h"
#include "esp_log.h"
#include "sdkconfig.h"

#if CONFIG_CUSTOM_BOARD_LCD_BACKLIGHT_PWM
#include "driver/ledc.h"
#endif

static const char *TAG = "lcd_backlight";

static bool s_backlight_output = false;
static uint8_t s_backlight_percent = 100;

#define BL_GPIO_PIN LCD_BL_PIN
/** PWM 频率固定，避免 menuconfig 与 EMI/频闪折中重复配置 */
#define LCD_BACKLIGHT_PWM_FREQ_HZ 1000U

#if CONFIG_CUSTOM_BOARD_LCD_BACKLIGHT_PWM
#define BL_LEDC_MODE    LEDC_LOW_SPEED_MODE
#define BL_LEDC_TIMER   LEDC_TIMER_1
#define BL_LEDC_CHANNEL LEDC_CHANNEL_1
#define BL_LEDC_RES     LEDC_TIMER_10_BIT
#define BL_DUTY_MAX     ((1U << 10) - 1U)

/*
 * 不少背光 boost/恒流在某一占空比以下直接关断，以上又很快饱和，纯线性 0–100% 会在
 * 某一 UI 百分比两侧出现「灭 / 亮」跳变。将 1..99% 映射到 [占空比膝点, BL_DUTY_MAX]。
 * 若仍偏亮或低端仍跳，可改此百分数（实测你板约在满占空比 30~40% 为界，故取 38）。
 */
#define BL_PWM_DUTY_KNEE_PCT 38U

static uint32_t brightness_pct_to_duty(uint8_t pct)
{
    if (pct == 0) {
        return 0;
    }
    if (pct >= 100) {
        return BL_DUTY_MAX;
    }
    const uint32_t d_knee = (BL_DUTY_MAX * BL_PWM_DUTY_KNEE_PCT) / 100U;
    if (d_knee >= BL_DUTY_MAX) {
        return BL_DUTY_MAX;
    }
    return d_knee + (uint32_t)(((uint64_t)(BL_DUTY_MAX - d_knee) * (uint64_t)pct) / 100U);
}
#endif

static bool s_inited;

esp_err_t hw_board_backlight_init(void)
{
    if (BL_GPIO_PIN < 0) {
        return ESP_OK;
    }
    if (s_inited) {
        return ESP_OK;
    }

#if CONFIG_CUSTOM_BOARD_LCD_BACKLIGHT_PWM
    ledc_timer_config_t tcfg = {
        .speed_mode = BL_LEDC_MODE,
        .duty_resolution = BL_LEDC_RES,
        .timer_num = BL_LEDC_TIMER,
        .freq_hz = LCD_BACKLIGHT_PWM_FREQ_HZ,
        .clk_cfg = LEDC_AUTO_CLK,
    };
    ESP_RETURN_ON_ERROR(ledc_timer_config(&tcfg), TAG, "ledc timer cfg failed");

    ledc_channel_config_t ccfg = {
        .gpio_num = BL_GPIO_PIN,
        .speed_mode = BL_LEDC_MODE,
        .channel = BL_LEDC_CHANNEL,
        .intr_type = LEDC_INTR_DISABLE,
        .timer_sel = BL_LEDC_TIMER,
        .duty = 0,
        .hpoint = 0,
        /* 未勾选 menuconfig 时 IDF 6 可能不生成该宏，不能直接用 CONFIG_* 标识符 */
        .flags = {.output_invert =
#if defined(CONFIG_CUSTOM_BOARD_LCD_BACKLIGHT_PWM_INVERT) && CONFIG_CUSTOM_BOARD_LCD_BACKLIGHT_PWM_INVERT
                      1
#else
                      0
#endif
                  },
    };
    ESP_RETURN_ON_ERROR(ledc_channel_config(&ccfg), TAG, "ledc channel cfg failed");
#else
    gpio_config_t bl_cfg = {
        .pin_bit_mask = 1ULL << BL_GPIO_PIN,
        .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    ESP_RETURN_ON_ERROR(gpio_config(&bl_cfg), TAG, "backlight gpio cfg failed");
#endif
    s_inited = true;
    return ESP_OK;
}

esp_err_t hw_board_backlight_set_percent(uint8_t brightness_percent)
{
    if (BL_GPIO_PIN < 0) {
        return ESP_OK;
    }
    if (brightness_percent > 100) {
        brightness_percent = 100;
    }

    if (!s_inited) {
        ESP_RETURN_ON_ERROR(hw_board_backlight_init(), TAG, "backlight init");
    }

#if CONFIG_CUSTOM_BOARD_LCD_BACKLIGHT_PWM
    uint32_t duty = brightness_pct_to_duty(brightness_percent);
    ESP_RETURN_ON_ERROR(ledc_set_duty(BL_LEDC_MODE, BL_LEDC_CHANNEL, duty), TAG, "ledc_set_duty failed");
    ESP_RETURN_ON_ERROR(ledc_update_duty(BL_LEDC_MODE, BL_LEDC_CHANNEL), TAG, "ledc_update_duty failed");
#else
    const bool on = brightness_percent > 0;
    bool level;
#if CONFIG_CUSTOM_BOARD_LCD_BACKLIGHT_GPIO_ACTIVE_HIGH
    level = on;
#elif CONFIG_CUSTOM_BOARD_LCD_BACKLIGHT_GPIO_ACTIVE_LOW
    level = !on;
#else
    level = on;
#endif
    ESP_RETURN_ON_ERROR(gpio_set_level(BL_GPIO_PIN, level ? 1 : 0), TAG, "gpio_set_level failed");
#endif
    s_backlight_output = brightness_percent > 0;
    s_backlight_percent = brightness_percent;
    return ESP_OK;
}

uint8_t hw_board_backlight_get_percent(void) {
    return s_backlight_percent;
}

bool hw_board_backlight_get_output(void) {
    return s_backlight_output;
}

esp_err_t hw_board_backlight_set(bool on)
{
    s_backlight_output = on;
    return hw_board_backlight_set_percent(on ? 100 : 0);
}

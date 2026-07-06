/*
 * SPDX-FileCopyrightText: 2025 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include <stdint.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_check.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "esp_log.h"
#include "esp_err.h"
#include "esp_lv_adapter.h"
#include "esp_heap_caps.h"
#include "esp_littlefs.h"
#include "sd_pwr_ctrl_by_on_chip_ldo.h"
#include "sd_pwr_ctrl_interface.h"
#include "hw_init.h"
#include "lvgl.h"

#include "nvs_flash.h"
#include "debug_terminal.h"
#include "sdcard_init.h"
#include "storage_nvs.h"
#include "qmsd_utils.h"
#include "custom_board.h"
#include "qmsd_network.h"
#include "tusb_composite.h"
#include "lv_demos.h"

#define TAG "main"
#define MOUNT_POINT "/sdcard"

#ifndef APP_DEBUG_TOUCH_CURSOR
#define APP_DEBUG_TOUCH_CURSOR 0
#endif

/* 调试终端收到一行时的处理 */
static void debug_terminal_on_line(const char *line);
static void littlefs_init(void);
static void connect_success_cb(void);
static esp_err_t app_ldo_init(void);
static esp_err_t app_ldo_set_mv(uint32_t mv);

static sd_pwr_ctrl_handle_t s_ldo_handle = NULL;
static lv_display_t *s_bsp_disp = NULL;
static lv_indev_t *s_bsp_touch = NULL;

/* 获取配置的旋转 */
static esp_lv_adapter_rotation_t get_configured_rotation(void)
{
#if CONFIG_EXAMPLE_DISPLAY_ROTATION_0
    return ESP_LV_ADAPTER_ROTATE_0;
#elif CONFIG_EXAMPLE_DISPLAY_ROTATION_90
    return ESP_LV_ADAPTER_ROTATE_90;
#elif CONFIG_EXAMPLE_DISPLAY_ROTATION_180
    return ESP_LV_ADAPTER_ROTATE_180;
#elif CONFIG_EXAMPLE_DISPLAY_ROTATION_270
    return ESP_LV_ADAPTER_ROTATE_270;
#else
    return ESP_LV_ADAPTER_ROTATE_0;
#endif
}

static void littlefs_init(void)
{
    esp_vfs_littlefs_conf_t conf = {
        .base_path = "/littlefs",
        .partition_label = "res",
        .format_if_mount_failed = true,
        .dont_mount = false,
    };

    esp_err_t ret = esp_vfs_littlefs_register(&conf);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "littlefs register failed: %s", esp_err_to_name(ret));
        return;
    }

    size_t total = 0;
    size_t used = 0;
    ret = esp_littlefs_info(conf.partition_label, &total, &used);
    if (ret == ESP_OK) {
        ESP_LOGI(TAG, "LittleFS mounted: total=%u used=%u", (unsigned)total, (unsigned)used);
    } else {
        ESP_LOGW(TAG, "littlefs info failed: %s", esp_err_to_name(ret));
    }
}

static void connect_success_cb(void)
{
    ESP_LOGI(TAG, "network connected");
}

static esp_err_t app_ldo_set_mv(uint32_t mv)
{
    if (!s_ldo_handle) {
        return ESP_ERR_INVALID_STATE;
    }
    ESP_RETURN_ON_ERROR(sd_pwr_ctrl_set_io_voltage(s_ldo_handle, mv), TAG, "set ldo voltage failed");
    ESP_LOGI(TAG, "LDO voltage set to %" PRIu32 " mV", mv);
    return ESP_OK;
}

static esp_err_t app_ldo_init(void)
{
#if CONFIG_EXAMPLE_SD_PWR_CTRL_LDO_INTERNAL_IO
    if (s_ldo_handle) {
        return ESP_OK;
    }
    sd_pwr_ctrl_ldo_config_t ldo_cfg = {
        .ldo_chan_id = CONFIG_EXAMPLE_SD_PWR_CTRL_LDO_IO_ID,
    };
    ESP_RETURN_ON_ERROR(sd_pwr_ctrl_new_on_chip_ldo(&ldo_cfg, &s_ldo_handle), TAG, "create ldo handle failed");
    return app_ldo_set_mv(3300);
#else
    ESP_LOGI(TAG, "LDO internal control disabled by menuconfig");
    return ESP_OK;
#endif
}

static void wifi_init(void)
{
    gpio_config_t config = {
        .pin_bit_mask = 1ULL << WIFI_EN_PIN,
        .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    gpio_config(&config);
    gpio_set_level(WIFI_EN_PIN, 1);
    vTaskDelay(pdMS_TO_TICKS(100));
    // gpio_set_level(WIFI_EN_PIN, 0);
    // vTaskDelay(pdMS_TO_TICKS(100));
    // gpio_set_level(WIFI_EN_PIN, 1);
    // vTaskDelay(pdMS_TO_TICKS(500));
}

static void sdcard_pwr_enable(void)
{
    gpio_config_t config = {
        .pin_bit_mask = 1ULL << SD_PWR_EN_PIN,
        .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    gpio_config(&config);
    gpio_set_level(SD_PWR_EN_PIN, 0);
}

// esp_hosted_init()
// esp_hosted_deinit()
void app_main(void)
{
    esp_log_level_set("*", ESP_LOG_INFO);
    /* 设置RPC日志级别 */
    esp_log_level_set("rpc_core", ESP_LOG_WARN);
    ESP_ERROR_CHECK(app_ldo_init());
#if CONFIG_EXAMPLE_SD_PWR_CTRL_LDO_INTERNAL_IO
    sdcard_register_shared_ldo_handle(s_ldo_handle);
#endif

    esp_err_t ret = nvs_flash_init();
    if (ret == ESP_ERR_NVS_NO_FREE_PAGES || ret == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        ret = nvs_flash_init();
    }
    ESP_ERROR_CHECK(ret);

    printf("APP DEMO Start, version: %s\n", SOFT_VERSION);
    storage_nvs_init();
    littlefs_init();
    (void)connect_success_cb;
    /* esp-hosted 会去自动拉高wifi的power */
    // wifi_init();

    /* esp-hosted 初始化 */
    extern void esp_hosted_init(void);
    esp_hosted_init();

    /* SD 挂载：ESP-Hosted 在 constructor 里已 sdmmc_host_init（SDIO），sdcard_init 内用 dummy init 共享主机；
     * 与启动顺序无关。 */
    sdcard_pwr_enable();
    if (sdcard_init(MOUNT_POINT) != ESP_OK) {
        ESP_LOGW(TAG, "SD card init failed, continue in degraded mode (SD features disabled)");
    }
    sdcard_hotplug_monitor_start(MOUNT_POINT);

    /* 启动网络 */
    qmsd_network_start(connect_success_cb);

    // Initialize display_panel panel
    esp_lcd_panel_handle_t display_panel = NULL;            // 屏幕句柄
    esp_lcd_touch_handle_t display_touch_handle = NULL;     // 触摸句柄
    esp_lcd_panel_io_handle_t display_io_handle = NULL;     // 屏幕 IO 句柄
    esp_lv_adapter_rotation_t rotation = get_configured_rotation(); // 旋转角度

/* 获取撕裂避免模式 */
    esp_lv_adapter_tear_avoid_mode_t tear_avoid_mode = ESP_LV_ADAPTER_TEAR_AVOID_MODE_DEFAULT_RGB;      // 默认撕裂避免模式为双缓冲

    /* 初始化屏幕 */
    ESP_ERROR_CHECK(hw_lcd_init(&display_panel, &display_io_handle, tear_avoid_mode, rotation));
/* 触摸：仅在此处 init，LVGL 侧用 esp_lv_adapter_register_touch（不在 lvgl_ppa_blend 里重复注册） */
#if HW_USE_TOUCH
    if (hw_touch_init(&display_touch_handle, rotation) != ESP_OK) {
        ESP_LOGE(TAG, "hw_touch_init failed");
    }
#endif

    esp_lv_adapter_config_t adapter_cfg = ESP_LV_ADAPTER_DEFAULT_CONFIG();
    adapter_cfg.task_stack_size = 1024 * 12;
    adapter_cfg.task_priority = 10;
    adapter_cfg.task_core_id = tskNO_AFFINITY;
    adapter_cfg.tick_period_ms = 5;
    adapter_cfg.task_min_delay_ms = 1;
    adapter_cfg.task_max_delay_ms = 500;
    adapter_cfg.stack_in_psram = true;
    ESP_ERROR_CHECK(esp_lv_adapter_init(&adapter_cfg));
    ESP_ERROR_CHECK(esp_lv_adapter_start());
    
    /* 关 PPA 可避免首次 display_bridge_get_hw_resource() 里 PPA/DMA 重路径与 INT WDT 争用 */
    lv_display_t *disp = NULL;
    esp_lv_adapter_display_config_t display_config = ESP_LV_ADAPTER_DISPLAY_RGB_DEFAULT_CONFIG(
        display_panel, display_io_handle, HW_LCD_H_RES, HW_LCD_V_RES, rotation);
    disp = esp_lv_adapter_register_display(&display_config);
    if (!disp) {
        printf("register display_panel failed\n");
        return;
    }
    s_bsp_disp = disp;
#if HW_USE_TOUCH
    if (display_touch_handle) {
        esp_lv_adapter_touch_config_t touch_cfg = ESP_LV_ADAPTER_TOUCH_DEFAULT_CONFIG(disp, display_touch_handle);
        lv_indev_t *touch_indev = esp_lv_adapter_register_touch(&touch_cfg);
        ESP_ERROR_CHECK(touch_indev ? ESP_OK : ESP_FAIL);
        s_bsp_touch = touch_indev;
#if APP_DEBUG_TOUCH_CURSOR
    if (touch_indev && esp_lv_adapter_lock(-1) == ESP_OK) {
        lv_obj_t *cursor = lv_obj_create(lv_screen_active());
        lv_obj_set_size(cursor, 10, 10);
        lv_obj_set_style_bg_color(cursor, lv_color_hex(0xFF0000), 0);
        lv_obj_set_style_bg_opa(cursor, LV_OPA_COVER, 0);
        lv_obj_set_style_border_width(cursor, 0, 0);
        lv_obj_set_style_radius(cursor, LV_RADIUS_CIRCLE, 0);
        lv_obj_clear_flag(cursor, LV_OBJ_FLAG_SCROLLABLE);
        lv_indev_set_cursor(touch_indev, cursor);
        esp_lv_adapter_unlock();
    }
#endif
    }
#endif
    if (esp_lv_adapter_lock(-1) == ESP_OK) {
        lv_display_set_default(disp);
        lv_demo_benchmark();
        esp_lv_adapter_unlock();
    } else {
        ESP_LOGE(TAG, "esp_lv_adapter_lock failed, skip main UI");
    }

    if (!tinyusb_get_init_status()) {
        tinyusb_task_init();
    }

    /* 调试终端：监控串口输入，支持 jpg pause/resume/reset、help */
    debug_terminal_set_line_callback(debug_terminal_on_line);
    (void)debug_terminal_init(1024 * 12, 3);

    while (1) {
        vTaskDelay(pdMS_TO_TICKS(1000));
    }
}

/* 解析调试终端命令：单字符 + 字符串，风格参考 handle_console_input */
static void debug_terminal_on_line(const char *line) {
    if (!line) {
        return;
    }
    // 去掉末尾换行
    char buf[128];
    strncpy(buf, line, sizeof(buf) - 1);
    buf[sizeof(buf) - 1] = '\0';
    buf[strcspn(buf, "\r\n")] = '\0';

    // 空行直接返回
    if (buf[0] == '\0')
        return;

    /* ========= 单字符命令 ========= */
    if (buf[1] == '\0') {   // 只有 1 个字符
        char c = buf[0];
        switch (c) {
        case 'm':
            qmsd_debug_heap_print(MALLOC_CAP_INTERNAL, 0);  /* 打印内部内存使用情况 */
            qmsd_debug_heap_print(MALLOC_CAP_SPIRAM, 0);    /* 打印外置PSRAM内存使用情况 */
            qmsd_debug_dma_heap_print(0);                  /* DMA 能力堆（与上两者不同） */
            return;
        case 't':
            qmsd_debug_task_print(0);   /* 打印任务使用情况 */
            return;
        case 'e':
            ESP_LOGW(TAG, "erase wifiCfg");
            storage_nvs_erase_key("wifiCfg");
            vTaskDelay(pdMS_TO_TICKS(1000));
            ESP_LOGW(TAG, "restart");
            esp_restart();
            return;
        case 'k':
            ESP_LOGW(TAG, "network_http_probe");
            extern void network_http_probe(void);
            network_http_probe();
            return;
        case 'l':
            ESP_LOGW(TAG, "sntp_init_time");
            extern void sntp_init_time(void);
            sntp_init_time();
            return;
        default:
            ESP_LOGI(TAG, "unknown char cmd: '%c'", c);
            return;
        }
    }
    ESP_LOGI(TAG, "unknown cmd: \"%s\"", buf);
}

/*
 * SPDX-FileCopyrightText: 2025
 * SPDX-License-Identifier: Apache-2.0
 *
 * 调试终端：从 stdin 读入一行，去掉首尾空白，调用回调。
 * 支持 \r / \n 作为行结束。
 */
#include "debug_terminal.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"
#include <stdio.h>
#include <string.h>
#include <ctype.h>

#define TAG "debug_term"

#define DEBUG_TERMINAL_LINE_MAX  128

static debug_terminal_line_cb_t s_line_cb = NULL;
static TaskHandle_t s_task_handle = NULL;

void debug_terminal_set_line_callback(debug_terminal_line_cb_t cb)
{
    s_line_cb = cb;
}

static void debug_terminal_task(void *arg)
{
    (void)arg;
    char buf[DEBUG_TERMINAL_LINE_MAX + 1];

    ESP_LOGI(TAG, "debug terminal ready (line max %d)", DEBUG_TERMINAL_LINE_MAX);

    while (1) {
        if (fgets(buf, sizeof(buf), stdin)) {
            s_line_cb(buf);
        }
        vTaskDelay(pdMS_TO_TICKS(10));
    }
}

int debug_terminal_init(size_t stack_size, unsigned priority)
{
    if (s_task_handle != NULL) {
        ESP_LOGW(TAG, "already inited");
        return 0;
    }
    BaseType_t ok = xTaskCreate(debug_terminal_task, "debug_term", stack_size, NULL, priority, &s_task_handle);
    if (ok != pdPASS) {
        ESP_LOGE(TAG, "xTaskCreate failed");
        return -1;
    }
    return 0;
}

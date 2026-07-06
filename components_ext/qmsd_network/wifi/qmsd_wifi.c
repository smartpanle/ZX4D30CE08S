#include "qmsd_wifi.h"

#include <stdbool.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_check.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_wifi.h"

static const char *TAG = "qmsd_wifi";
static const uint32_t WIFI_INIT_RETRY_DELAY_MS = 500;
static const uint32_t WIFI_INIT_RETRY_MAX = 30;
static bool g_wifi_init = false;
static bool g_sta_netif_created = false;
static bool g_ap_netif_created = false;

void qmsd_wifi_init()
{
    /* 初始化wifi */
    (void)qmsd_wifi_ensure_init();
}

/* 确保wifi初始化 */
esp_err_t qmsd_wifi_ensure_init(void)
{
    if (g_wifi_init) {
        return ESP_OK;
    }

    /* 初始化netif */
    ESP_RETURN_ON_ERROR(esp_netif_init(), TAG, "esp_netif_init failed");
    /* 创建默认事件循环 */
    esp_err_t ret = esp_event_loop_create_default();
    if (ret != ESP_OK && ret != ESP_ERR_INVALID_STATE) {
        ESP_LOGE(TAG, "create default event loop failed: %s", esp_err_to_name(ret));
        return ret;
    }

    /* 初始化wifi配置 */
    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    esp_err_t wifi_ret = ESP_FAIL;
    for (uint32_t retry = 0; retry < WIFI_INIT_RETRY_MAX; retry++) {
        wifi_ret = esp_wifi_init(&cfg);
        if (wifi_ret == ESP_OK) {
            break;
        }
        ESP_LOGW(TAG, "esp_wifi_init retry %u/%u failed: %s",
                 (unsigned)(retry + 1), (unsigned)WIFI_INIT_RETRY_MAX, esp_err_to_name(wifi_ret));
        vTaskDelay(pdMS_TO_TICKS(WIFI_INIT_RETRY_DELAY_MS));
    }
    ESP_RETURN_ON_ERROR(wifi_ret, TAG, "esp_wifi_init failed");
    g_wifi_init = true;
    return ESP_OK;
}

/* 确保sta netif创建 */
static esp_err_t qmsd_wifi_ensure_sta_netif(void)
{
    if (!g_sta_netif_created) {
        /* 创建sta netif */
        esp_netif_t *netif = esp_netif_create_default_wifi_sta();
        ESP_RETURN_ON_FALSE(netif != NULL, ESP_ERR_NO_MEM, TAG, "create sta netif failed");
        g_sta_netif_created = true;
    }
    return ESP_OK;
}

static esp_err_t qmsd_wifi_ensure_ap_netif(void)
{
    if (!g_ap_netif_created) {
        /* 创建ap netif */
        esp_netif_t *netif = esp_netif_create_default_wifi_ap();
        ESP_RETURN_ON_FALSE(netif != NULL, ESP_ERR_NO_MEM, TAG, "create ap netif failed");
        g_ap_netif_created = true;
    }
    return ESP_OK;
}

/* 确保wifi模式 */
esp_err_t qmsd_wifi_ensure_mode(wifi_mode_t mode)
{
    /* 确保wifi初始化 */
    ESP_RETURN_ON_ERROR(qmsd_wifi_ensure_init(), TAG, "wifi ensure init failed");
    /* 确保sta netif创建 */
    if (mode == WIFI_MODE_STA || mode == WIFI_MODE_APSTA) {
        ESP_RETURN_ON_ERROR(qmsd_wifi_ensure_sta_netif(), TAG, "ensure sta netif failed");
    }
    /* 确保ap netif创建 */
    if (mode == WIFI_MODE_AP || mode == WIFI_MODE_APSTA) {
        ESP_RETURN_ON_ERROR(qmsd_wifi_ensure_ap_netif(), TAG, "ensure ap netif failed");
    }

    /* 获取当前wifi模式 */
    wifi_mode_t current_mode = WIFI_MODE_NULL;
    esp_err_t ret = esp_wifi_get_mode(&current_mode);
    if (ret == ESP_OK && current_mode != mode) {
        /* 切换wifi模式 */
        ESP_LOGI(TAG, "switch wifi mode: %d -> %d", current_mode, mode);
        ESP_RETURN_ON_ERROR(esp_wifi_set_mode(mode), TAG, "set mode failed");
    } else if (ret == ESP_ERR_WIFI_NOT_INIT) {
        /* 初始化wifi模式 */
        ESP_RETURN_ON_ERROR(esp_wifi_set_mode(mode), TAG, "set initial mode failed");
    } else if (ret != ESP_OK) {
        /* 获取wifi模式失败 */
        ESP_LOGE(TAG, "get mode failed: %s", esp_err_to_name(ret));
        return ret;
    }

    /* 启动wifi */
    ret = esp_wifi_start();
    if (ret != ESP_OK && ret != ESP_ERR_WIFI_CONN) {
        ESP_LOGE(TAG, "esp_wifi_start failed: %s", esp_err_to_name(ret));
        return ret;
    }
    return ESP_OK;
}

/* 应用sta配置 */
esp_err_t qmsd_wifi_apply_sta_config(const wifi_config_t *conf, wifi_bandwidth_t bandwidth)
{
    ESP_RETURN_ON_FALSE(conf != NULL, ESP_ERR_INVALID_ARG, TAG, "sta config is null");
    /* 应用sta配置 */
    ESP_RETURN_ON_ERROR(esp_wifi_set_config(WIFI_IF_STA, conf), TAG, "set sta config failed");
    /* 应用sta带宽 */
    ESP_RETURN_ON_ERROR(esp_wifi_set_bandwidth(WIFI_IF_STA, bandwidth), TAG, "set sta bandwidth failed");
    return ESP_OK;
}

/* 应用ap配置 */
esp_err_t qmsd_wifi_apply_ap_config(const wifi_config_t *conf)
{
    ESP_RETURN_ON_FALSE(conf != NULL, ESP_ERR_INVALID_ARG, TAG, "ap config is null");
    /* 应用ap配置 */
    ESP_RETURN_ON_ERROR(esp_wifi_set_config(WIFI_IF_AP, conf), TAG, "set ap config failed");
    return ESP_OK;
}

/* 连接sta */
esp_err_t qmsd_wifi_connect_sta(void)
{
    return esp_wifi_connect();
}

/* 断开sta */
esp_err_t qmsd_wifi_disconnect_sta(void)
{
    return esp_wifi_disconnect();
}

/* 禁用softap路径 */
esp_err_t qmsd_wifi_disable_softap_path(void)
{
    wifi_mode_t mode = WIFI_MODE_NULL;
    /* 获取当前wifi模式 */
    ESP_RETURN_ON_ERROR(esp_wifi_get_mode(&mode), TAG, "get mode failed");
    /* 如果当前wifi模式为APSTA或AP，则切换到STA模式 */
    if (mode == WIFI_MODE_APSTA || mode == WIFI_MODE_AP) {
        /* 切换到STA模式 */
        ESP_LOGI(TAG, "disable softap path, switch to STA mode");
        ESP_RETURN_ON_ERROR(esp_wifi_set_mode(WIFI_MODE_STA), TAG, "set sta mode failed");
    }
    return ESP_OK;
}

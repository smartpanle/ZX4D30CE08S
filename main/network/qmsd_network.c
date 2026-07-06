#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <inttypes.h>
#include <time.h>
#include <sys/socket.h>
#include <netdb.h>
#include <arpa/inet.h>

#include "sdkconfig.h"
#include "esp_log.h"
#include "esp_http_client.h"
#include "esp_system.h"
#include "esp_random.h"
#include "esp_sntp.h"
#include "nvs_flash.h"
#include "esp_wifi.h"

#include "qmsd_network.h"
#include "qmsd_prov_wifi.h"
#include "qmsd_utils.h"
#include "qmsd_wifi.h"
#include "qmsd_wifi_sta.h"
#include "storage_nvs.h"

#define TAG "qmsd.net"

wifi_config_t* wifi_cfg = NULL;

#define QMSD_SOFTAP_DEFAULT_PASS ""
#define QMSD_HTTP_PROBE_URL "http://connectivitycheck.gstatic.com/generate_204"
#define QMSD_SNTP_SYNC_POLL_MS    500


/* 初始化时间（用于获取准确的时间） */
void sntp_init_time(void)
{
    static const char *sntp_servers[] = {
        "ntp1.aliyun.com",
        "ntp2.aliyun.com",
        "time1.cloud.tencent.com",
        "time2.cloud.tencent.com",
        "ntp.ntsc.ac.cn",
        "pool.ntp.org",

    };
    /* 连接成功后进行一次 SNTP 同步（阻塞等待，直到成功） */
    if (esp_sntp_enabled()) {
        esp_sntp_stop();
    }
    esp_sntp_setoperatingmode(SNTP_OPMODE_POLL);
    /* 优先国内可用性更高的 NTP，降低 UDP/跨境链路导致的超时概率 */
    for (size_t i = 0; i < sizeof(sntp_servers) / sizeof(sntp_servers[0]); i++) {
        esp_sntp_setservername((int)i, (char *)sntp_servers[i]);
    }
    esp_sntp_init();

    /* 等到 COMPLETED，或系统时间已经达到有效区间（容忍 SNTP 状态机未及时更新） */
    uint32_t waited_ms = 0;
    sntp_sync_status_t last_status = esp_sntp_get_sync_status();
    ESP_LOGI(TAG, "SNTP start waiting: status=%d", (int)last_status);
    while (1) {
        time_t now_check = time(NULL);
        sntp_sync_status_t cur = esp_sntp_get_sync_status();
        if (cur == SNTP_SYNC_STATUS_COMPLETED || now_check > 1700000000) {
            break;
        }
        vTaskDelay(pdMS_TO_TICKS(QMSD_SNTP_SYNC_POLL_MS));
        waited_ms += QMSD_SNTP_SYNC_POLL_MS;
        cur = esp_sntp_get_sync_status();
        if (cur != last_status) {
            ESP_LOGW(TAG, "SNTP status changed: %d -> %d (elapsed=%ums)",
                     (int)last_status, (int)cur, (unsigned)waited_ms);
            last_status = cur;
        }
        if ((waited_ms % 5000) == 0) {
            ESP_LOGW(TAG, "SNTP still waiting (status=%d, elapsed=%ums)",
                     (int)cur, (unsigned)waited_ms);
        }
    }

    time_t now = time(NULL);
    if (now > 1700000000) {
        qmsd_time_set_timezone_cst_8();
        struct tm *tm_now = localtime(&now);
        if (tm_now) {
            ESP_LOGI(TAG, "SNTP time synced: %04d-%02d-%02d %02d:%02d:%02d (elapsed=%ums)",
                     tm_now->tm_year + 1900, tm_now->tm_mon + 1, tm_now->tm_mday,
                     tm_now->tm_hour, tm_now->tm_min, tm_now->tm_sec, (unsigned)waited_ms);
        } else {
            ESP_LOGI(TAG, "SNTP time synced (epoch=%ld, elapsed=%ums)", (long)now, (unsigned)waited_ms);
        }
    } else {
        ESP_LOGW(TAG, "SNTP not ready and time invalid (epoch=%ld, elapsed=%ums, status=%d)",
                 (long)now, (unsigned)waited_ms, (int)esp_sntp_get_sync_status());
    }
}

/* 进行HTTP探测（用于检查网络是否正常） */
void network_http_probe(void)
{
    esp_http_client_config_t cfg = {
        .url = QMSD_HTTP_PROBE_URL,
        .method = HTTP_METHOD_GET,
        .timeout_ms = 5000,
    };
    esp_http_client_handle_t client = esp_http_client_init(&cfg);
    if (!client) {
        ESP_LOGW(TAG, "HTTP probe init failed");
        return;
    }

    esp_err_t err = esp_http_client_perform(client);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "HTTP probe failed: %s", esp_err_to_name(err));
    } else {
        int status = esp_http_client_get_status_code(client);
        int len = esp_http_client_get_content_length(client);
        ESP_LOGI(TAG, "HTTP probe ok: status=%d content_length=%d url=%s", status, len, QMSD_HTTP_PROBE_URL);
    }

    esp_http_client_cleanup(client);
}

static void softap_to_sta_guard_delay(void)
{
    uint32_t delay_ms = 500 + (esp_random() % 501);
    ESP_LOGI(TAG, "SoftAP->STA guard delay: %" PRIu32 " ms", delay_ms);
    vTaskDelay(pdMS_TO_TICKS(delay_ms));
}

static void network_notify(const char *event)
{
    ESP_LOGI(TAG, "network notify: %s", event);
}

static esp_err_t apply_runtime_wifi_cfg(const wifi_config_t *cfg)
{
    if (!cfg) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!wifi_cfg) {
        wifi_cfg = calloc(1, sizeof(wifi_config_t));
        if (!wifi_cfg) {
            return ESP_ERR_NO_MEM;
        }
    }
    memcpy(wifi_cfg, cfg, sizeof(wifi_config_t));
    return ESP_OK;
}

static void wifi_cfg_via_blufi_task(void* arg) {
    network_notify("not_bind");
    qmsd_wifi_sta_set_reconnect_times(4, 4, 4);

    char device_name[32] = {0};
    snprintf(device_name, sizeof(device_name), "QM-%s", qmsd_get_device_mac_id());
    qmsd_prov_blufi_start(device_name);
    wifi_config_t wifi_config;
    while (qmsd_prov_blufi_get_result(&wifi_config, portMAX_DELAY) != ESP_OK) {
        if (qmsd_wifi_sta_wait_connect(0) == STA_CONNECT_FAILED) {
            switch (qmsd_wifi_sta_get_failed_reason()) {
                case WIFI_REASON_AUTH_EXPIRE:
                case WIFI_REASON_4WAY_HANDSHAKE_TIMEOUT:
                case WIFI_REASON_AUTH_FAIL:
                case WIFI_REASON_ASSOC_FAIL:
                case WIFI_REASON_HANDSHAKE_TIMEOUT:
                case WIFI_REASON_MIC_FAILURE:
                    network_notify("wifi_sta_auth_failed");
                    break;
                case WIFI_REASON_NO_AP_FOUND:
                    network_notify("wifi_ap_not_found");
                    break;
                default:
                    network_notify("wifi_failed");
                    break;
            }
            qmsd_wifi_sta_clear_connect_status();
        }
        vTaskDelay(pdMS_TO_TICKS(100));
    }
    qmsd_prov_blufi_deinit();

    if (storage_nvs_write_blob("wifiCfg", &wifi_config, sizeof(wifi_config_t)) != ESP_OK) {
        ESP_LOGE(TAG, "WiFi配置写入失败");
    }
    if (apply_runtime_wifi_cfg(&wifi_config) != ESP_OK) {
        ESP_LOGE(TAG, "WiFi配置更新到运行时失败");
        network_notify("wifi_cfg_runtime_apply_failed");
        return;
    }

    network_notify("wifi_connect");
    ESP_LOGI(TAG, "Provision done, continue without reboot");
}

static void wifi_cfg_via_softap_task(void)
{
    network_notify("not_bind");
    qmsd_wifi_sta_set_reconnect_times(4, 4, 4);

    char device_name[32] = {0};
    snprintf(device_name, sizeof(device_name), "QM-%s", qmsd_get_device_mac_id());

    ESP_LOGI(TAG, "Start SoftAP provisioning, ssid=%s", device_name);
    esp_err_t err = qmsd_prov_softap_start(device_name, QMSD_SOFTAP_DEFAULT_PASS, device_name);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "SoftAP provisioning start failed: %s", esp_err_to_name(err));
        network_notify("softap_start_failed");
        return;
    }

    wifi_config_t wifi_config = {0};
    while (qmsd_prov_ap_get_result(&wifi_config, pdMS_TO_TICKS(200)) != ESP_OK) {
        if (qmsd_wifi_sta_get_status() == STA_CONNECT_FAILED) {
            ESP_LOGE(TAG, "wifi stack unavailable while waiting softap result");
            network_notify("wifi_stack_unavailable");
            (void)qmsd_prov_ap_stop();
            return;
        }
        vTaskDelay(pdMS_TO_TICKS(100));
    }

    (void)qmsd_prov_ap_stop();
    softap_to_sta_guard_delay();

    if (storage_nvs_write_blob("wifiCfg", &wifi_config, sizeof(wifi_config_t)) != ESP_OK) {
        ESP_LOGE(TAG, "WiFi配置写入失败");
    }
    if (apply_runtime_wifi_cfg(&wifi_config) != ESP_OK) {
        ESP_LOGE(TAG, "WiFi配置更新到运行时失败");
        network_notify("wifi_cfg_runtime_apply_failed");
        return;
    }

    network_notify("wifi_connect");
    ESP_LOGI(TAG, "Provision done, continue without reboot");
}

static void wifi_cfg_via_provision_task(void)
{
#if CONFIG_IDF_TARGET_ESP32P4
    wifi_cfg_via_softap_task();
#else
    wifi_cfg_via_blufi_task(NULL);
#endif
}

bool qmsd_network_get_need_bind() {
    uint32_t len = sizeof(wifi_config_t);
    if (storage_nvs_read_blob("wifiCfg", (void**)&wifi_cfg, &len) != ESP_OK) {
        return true;
    }
    return false;
}

bool qmsd_network_get_connected() {
    if (qmsd_wifi_sta_get_status() != STA_CONNECTED) {
        return false;
    }
    return true;
}

void qmsd_network_task(void* arg) {
    uint8_t g_wifi_need_cfg = 0;
    qmsd_network_connect_success_cb_t success_cb = (qmsd_network_connect_success_cb_t)arg;
    // 初始化wifi
    qmsd_wifi_init();
    qmsd_wifi_sta_init();

    /* 获取是否需要绑定 */
    g_wifi_need_cfg = qmsd_network_get_need_bind();
    if (g_wifi_need_cfg) {

        /* 通过provision任务绑定 */
        wifi_cfg_via_provision_task();
        if (!wifi_cfg) {
            ESP_LOGE(TAG, "Provision finished but wifi_cfg is NULL");
            network_notify("wifi_cfg_invalid");
            vTaskDelete(NULL);
            return;
        }
    }
    
    qmsd_wifi_sta_set_reconnect_times(-1, -1, -1);
    uint32_t connect_start_ticks = xTaskGetTickCount();
    qmsd_wifi_sta_connect(wifi_cfg, WIFI_BW20, 0);

    while (qmsd_wifi_sta_get_status() != STA_CONNECTED) {
        if (connect_start_ticks && xTaskGetTickCount() - connect_start_ticks > pdMS_TO_TICKS(10000)) {
            network_notify("wifi_server_error");
            connect_start_ticks = 0;
        }
        vTaskDelay(pdMS_TO_TICKS(100));
    }

    /* esp_wifi_remote + SDIO：刚连上时中断/总线仍很忙，立刻回调易触发 INT WDT；稍延时再通知 */
    vTaskDelay(pdMS_TO_TICKS(150));

    /* 通知上层连接成功 */
    network_notify("connect_success");
    if (success_cb) {
        success_cb();
    }

    /* 进行HTTP探测（用于检查网络是否正常） */
    // network_http_probe();
    /* 初始化时间（用于获取准确的时间） */
    // sntp_init_time();


    vTaskDelete(NULL);
}

void qmsd_network_start(qmsd_network_connect_success_cb_t cb) {
    qmsd_thread_create(qmsd_network_task, "qmsd_network_task", 4 * 1024, cb, 5, NULL, 0, 1);
}


// 为1302的ota网络初始化
void qmsd_network_ota_task(void* arg) {
    ESP_LOGI(TAG, "Starting 1302 OTA network task");
    uint8_t g_wifi_need_cfg = 0;
    qmsd_network_connect_success_cb_t success_cb = (qmsd_network_connect_success_cb_t)arg;
    
    // 初始化wifi
    qmsd_wifi_init();
    qmsd_wifi_sta_init();
    
    g_wifi_need_cfg = qmsd_network_get_need_bind();
    if (g_wifi_need_cfg) {
        wifi_cfg_via_provision_task();
        if (!wifi_cfg) {
            ESP_LOGE(TAG, "Provision finished but wifi_cfg is NULL");
            vTaskDelete(NULL);
            return;
        }
    }
    
    // 设置无限重连
    qmsd_wifi_sta_set_reconnect_times(-1, -1, -1);
    uint32_t connect_start_ticks = xTaskGetTickCount();
    qmsd_wifi_sta_connect(wifi_cfg, WIFI_BW20, 0);

    // 等待初次连接成功
    while (qmsd_wifi_sta_get_status() != STA_CONNECTED) {
        if (connect_start_ticks && xTaskGetTickCount() - connect_start_ticks > pdMS_TO_TICKS(10000)) {
            ESP_LOGW(TAG, "WiFi connection timeout, retrying...");
            connect_start_ticks = xTaskGetTickCount();
        }
        vTaskDelay(pdMS_TO_TICKS(100));
    }

    vTaskDelay(pdMS_TO_TICKS(150));

    ESP_LOGI(TAG, "WiFi connected successfully for OTA");
    network_http_probe();
    sntp_init_time();
    if (success_cb) {
        success_cb();
    }
    
    // 保持任务运行，监控WiFi连接状态
    ESP_LOGI(TAG, "Monitoring WiFi connection during OTA...");
    while (1) {
        if (qmsd_wifi_sta_get_status() != STA_CONNECTED) {
            ESP_LOGW(TAG, "WiFi disconnected during OTA, waiting for reconnection...");
            // 等待重连
            while (qmsd_wifi_sta_get_status() != STA_CONNECTED) {
                vTaskDelay(pdMS_TO_TICKS(1000));
            }
            ESP_LOGI(TAG, "WiFi reconnected");
        }
        vTaskDelay(pdMS_TO_TICKS(5000));  // 每5秒检查一次WiFi状态
    }
}

void qmsd_network_start_for_ota(qmsd_network_connect_success_cb_t cb) {
    qmsd_thread_create(qmsd_network_ota_task, "qmsd_network_ota_task", 4 * 1024, cb, 5, NULL, 0, 1);
}

esp_err_t qmsd_network_stop(void)
{
    esp_err_t ret = ESP_OK;

    /* 停止可能存在的配网通道，避免残留任务继续操作 Wi-Fi */
#if CONFIG_IDF_TARGET_ESP32P4
    (void)qmsd_prov_ap_stop();
#else
    (void)qmsd_prov_blufi_deinit();
#endif

    /* 断开 STA，防止保持连接态 */
    qmsd_wifi_sta_disconnect();

    if (esp_sntp_enabled()) {
        esp_sntp_stop();
    }

    esp_err_t err = esp_wifi_stop();
    if (err != ESP_OK && err != ESP_ERR_WIFI_NOT_INIT && err != ESP_ERR_WIFI_NOT_STARTED) {
        ESP_LOGW(TAG, "esp_wifi_stop failed: %s", esp_err_to_name(err));
        ret = err;
    }

    err = esp_wifi_deinit();
    if (err != ESP_OK && err != ESP_ERR_WIFI_NOT_INIT) {
        ESP_LOGW(TAG, "esp_wifi_deinit failed: %s", esp_err_to_name(err));
        if (ret == ESP_OK) {
            ret = err;
        }
    }

    ESP_LOGI(TAG, "network stopped for low power");
    return ret;
}

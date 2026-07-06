#include <stdio.h>
#include <string.h>
#include <inttypes.h>
#include <stdlib.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <freertos/event_groups.h>

#include <esp_wifi.h>
#include <esp_event.h>
#include <esp_log.h>
#include <esp_check.h>

#include "qmsd_wifi_sta.h"
#include "qmsd_wifi.h"

#define TAG "qmsd_wifi_sta"

#define QMSD_WIFI_STA_NOT_CONNECT     BIT0
#define QMSD_WIFI_STA_CONNECTED       BIT1
#define QMSD_WIFI_STA_CONNECTING      BIT2
#define QMSD_WIFI_STA_CONNECT_FAILED  BIT3
#define QMSD_WIFI_STA_RECONNECTED     BIT4
#define FAST_RETRY_COUNT              8
#define FAST_RETRY_DELAY_MS           400
#define RETRY_BACKOFF_MAX_MS          15000

/*
 * Workaround for intermittent interrupt WDT around connect_success on esp_wifi_remote path:
 * don't switch back to MIN_MODEM immediately after GOT_IP unless explicitly enabled.
 */
#ifndef QMSD_WIFI_STA_RESTORE_PS_AFTER_GOT_IP
#define QMSD_WIFI_STA_RESTORE_PS_AFTER_GOT_IP 0
#endif

#ifndef QMSD_WIFI_STA_RESTORE_PS_DELAY_MS
#define QMSD_WIFI_STA_RESTORE_PS_DELAY_MS 3000
#endif

static int32_t auth_num = 4;
static int32_t ap_not_found_num = 10;
static int32_t other_num = -1;
static wifi_config_t sta_config;
static wifi_err_reason_t disconnect_reason = 0;
static EventGroupHandle_t qmsd_wifi_event_group = NULL;
static char g_ip_addr[30];
static bool s_sta_event_registered = false;
static bool s_sta_ps_for_connect = false;
static TimerHandle_t s_sta_ps_restore_timer = NULL;

static const char *qmsd_wifi_reason_to_name(uint8_t reason)
{
    switch (reason) {
        case WIFI_REASON_AUTH_EXPIRE: return "AUTH_EXPIRE";
        case WIFI_REASON_4WAY_HANDSHAKE_TIMEOUT: return "4WAY_HANDSHAKE_TIMEOUT";
        case WIFI_REASON_AUTH_FAIL: return "AUTH_FAIL";
        case WIFI_REASON_ASSOC_FAIL: return "ASSOC_FAIL";
        case WIFI_REASON_HANDSHAKE_TIMEOUT: return "HANDSHAKE_TIMEOUT";
        case WIFI_REASON_MIC_FAILURE: return "MIC_FAILURE";
        case WIFI_REASON_NO_AP_FOUND: return "NO_AP_FOUND";
        case WIFI_REASON_ASSOC_LEAVE: return "ASSOC_LEAVE";
        case WIFI_REASON_BEACON_TIMEOUT: return "BEACON_TIMEOUT";
        case WIFI_REASON_CONNECTION_FAIL: return "CONNECTION_FAIL";
        default: return "UNKNOWN";
    }
}

static uint32_t qmsd_wifi_sta_reconnect_delay_ms(int32_t connect_num)
{
    if (connect_num <= FAST_RETRY_COUNT) {
        return FAST_RETRY_DELAY_MS;
    }
    uint32_t delay_ms = 1000;
    int32_t backoff_steps = connect_num - FAST_RETRY_COUNT - 1;
    while (backoff_steps-- > 0 && delay_ms < RETRY_BACKOFF_MAX_MS) {
        delay_ms <<= 1;
        if (delay_ms > RETRY_BACKOFF_MAX_MS) {
            delay_ms = RETRY_BACKOFF_MAX_MS;
            break;
        }
    }
    return delay_ms;
}

static esp_err_t qmsd_wifi_sta_try_lock_bssid_and_channel(wifi_config_t *cfg)
{
    if (!cfg || cfg->sta.ssid[0] == '\0') {
        return ESP_ERR_INVALID_ARG;
    }

    uint16_t ap_num = 0;
    esp_err_t ret = esp_wifi_scan_start(NULL, true);
    if (ret != ESP_OK) {
        ESP_LOGW(TAG, "scan before connect failed: %s", esp_err_to_name(ret));
        return ret;
    }

    ret = esp_wifi_scan_get_ap_num(&ap_num);
    if (ret != ESP_OK || ap_num == 0) {
        ESP_LOGW(TAG, "scan result empty, ap_num=%u ret=%s", (unsigned)ap_num, esp_err_to_name(ret));
        return ret == ESP_OK ? ESP_FAIL : ret;
    }

    wifi_ap_record_t *records = calloc(ap_num, sizeof(wifi_ap_record_t));
    if (!records) {
        return ESP_ERR_NO_MEM;
    }
    uint16_t number = ap_num;
    ret = esp_wifi_scan_get_ap_records(&number, records);
    if (ret != ESP_OK) {
        free(records);
        ESP_LOGW(TAG, "get scan records failed: %s", esp_err_to_name(ret));
        return ret;
    }

    bool found = false;
    int8_t best_rssi = -127;
    uint16_t best_idx = 0;
    for (uint16_t i = 0; i < number; i++) {
        if (strcmp((const char *)records[i].ssid, (const char *)cfg->sta.ssid) == 0) {
            if (!found || records[i].rssi > best_rssi) {
                found = true;
                best_rssi = records[i].rssi;
                best_idx = i;
            }
        }
    }

    if (found) {
        cfg->sta.bssid_set = true;
        memcpy(cfg->sta.bssid, records[best_idx].bssid, sizeof(cfg->sta.bssid));
        cfg->sta.channel = records[best_idx].primary;
        ESP_LOGI(TAG,
                 "Lock AP by scan: ssid=%s bssid=%02x:%02x:%02x:%02x:%02x:%02x ch=%u rssi=%d auth=%d",
                 (char *)cfg->sta.ssid,
                 cfg->sta.bssid[0], cfg->sta.bssid[1], cfg->sta.bssid[2],
                 cfg->sta.bssid[3], cfg->sta.bssid[4], cfg->sta.bssid[5],
                 (unsigned)cfg->sta.channel, (int)records[best_idx].rssi, (int)records[best_idx].authmode);
    } else {
        cfg->sta.bssid_set = false;
        cfg->sta.channel = 0;
        ESP_LOGW(TAG, "No exact SSID match in scan, fallback to SSID-only connect: %s", (char *)cfg->sta.ssid);
    }

    free(records);
    return ESP_OK;
}

/* 调整sta配置 */
static void qmsd_wifi_sta_tune_config(wifi_config_t *cfg)
{
    if (!cfg) {
        return;
    }
    /* 提高与混合WPA2/WPA3路由器的兼容性 */
    cfg->sta.threshold.authmode = WIFI_AUTH_OPEN;
    cfg->sta.pmf_cfg.capable = true;
    cfg->sta.pmf_cfg.required = false;
}

/* 准备连接ps */
static void qmsd_wifi_sta_prepare_connect_ps(void)
{
    if (s_sta_ps_for_connect) {
        return;
    }
    esp_err_t ret = esp_wifi_set_ps(WIFI_PS_NONE);
    if (ret == ESP_OK) {
        s_sta_ps_for_connect = true;
        ESP_LOGI(TAG, "STA connect boost: set WIFI_PS_NONE");
    } else {
        ESP_LOGW(TAG, "set WIFI_PS_NONE failed: %s", esp_err_to_name(ret));
    }
}

/* 切换到 WIFI_PS_MIN_MODEM（低功耗模式） */
static void qmsd_wifi_sta_restore_default_ps(void)
{
    if (!s_sta_ps_for_connect) {
        return;
    }
    esp_err_t ret = esp_wifi_set_ps(WIFI_PS_MIN_MODEM);
    if (ret == ESP_OK) {
        s_sta_ps_for_connect = false;
        ESP_LOGI(TAG, "STA connected: restore WIFI_PS_MIN_MODEM");
    } else {
        ESP_LOGW(TAG, "restore WIFI_PS_MIN_MODEM failed: %s", esp_err_to_name(ret));
    }
}

static void qmsd_wifi_sta_restore_ps_timer_cb(TimerHandle_t xTimer)
{
    (void)xTimer;
    qmsd_wifi_sta_restore_default_ps();
}

static void qmsd_wifi_sta_schedule_restore_ps(void)
{
#if QMSD_WIFI_STA_RESTORE_PS_AFTER_GOT_IP
    if (s_sta_ps_restore_timer == NULL) {
        s_sta_ps_restore_timer = xTimerCreate("wifi_ps_restore",
                                              pdMS_TO_TICKS(QMSD_WIFI_STA_RESTORE_PS_DELAY_MS),
                                              pdFALSE,
                                              NULL,
                                              qmsd_wifi_sta_restore_ps_timer_cb);
        if (s_sta_ps_restore_timer == NULL) {
            ESP_LOGW(TAG, "create restore-ps timer failed, keep WIFI_PS_NONE");
            return;
        }
    } else {
        xTimerStop(s_sta_ps_restore_timer, 0);
    }

    if (xTimerStart(s_sta_ps_restore_timer, 0) != pdPASS) {
        ESP_LOGW(TAG, "start restore-ps timer failed, keep WIFI_PS_NONE");
    } else {
        ESP_LOGI(TAG, "Schedule restore WIFI_PS_MIN_MODEM after %d ms", QMSD_WIFI_STA_RESTORE_PS_DELAY_MS);
    }
#else
    ESP_LOGW(TAG, "Keep WIFI_PS_NONE after GOT_IP (restore disabled by workaround)");
#endif
}

static void qmsd_wifi_sta_set_status(qmsd_wifi_status_t status) {
    if (qmsd_wifi_event_group == NULL) {
        return ;
    }
    EventBits_t set_bits = 0x00;
    switch (status) {
        case STA_NOT_CONNECTED:
            set_bits = QMSD_WIFI_STA_NOT_CONNECT;
            break;
        case STA_CONNECTED:
            set_bits = QMSD_WIFI_STA_CONNECTED;
            break;
        case STA_CONNECTING:
            set_bits = QMSD_WIFI_STA_CONNECTING;
            break;
        case STA_CONNECT_FAILED:
            set_bits = QMSD_WIFI_STA_CONNECT_FAILED;
            break;
        case STA_RECONNECT:
            set_bits = QMSD_WIFI_STA_RECONNECTED;
            break;
    }

    xEventGroupClearBits(qmsd_wifi_event_group, 0xffffff);
    xEventGroupSetBits(qmsd_wifi_event_group, set_bits);
}

qmsd_wifi_status_t qmsd_wifi_sta_get_status() {
    if (qmsd_wifi_event_group == NULL) {
        return STA_NOT_CONNECTED;
    }

    EventBits_t bits = xEventGroupGetBits(qmsd_wifi_event_group);
    
    if (bits & QMSD_WIFI_STA_NOT_CONNECT) {
        return STA_NOT_CONNECTED;
    }

    if (bits & QMSD_WIFI_STA_CONNECTING) {
        return STA_CONNECTING;
    }

    if (bits & QMSD_WIFI_STA_CONNECTED) {
        return STA_CONNECTED;
    }

    if (bits & QMSD_WIFI_STA_CONNECT_FAILED) {
        return STA_CONNECT_FAILED;
    }

    if (bits & QMSD_WIFI_STA_RECONNECTED) {
        return STA_RECONNECT;
    }
    return STA_CONNECTING;
}

static void qmsd_wifi_connect_timer(TimerHandle_t xTimer) {
    (void)qmsd_wifi_connect_sta();
    xTimerDelete(xTimer, portMAX_DELAY);
}

static void qmsd_wifi_sta_event_handler(void *arg, esp_event_base_t event_base, int32_t event_id, void *event_data) {
    static int32_t connect_num = 0;
    /* wifi事件处理函数 */
    if (event_base == WIFI_EVENT && event_id == WIFI_EVENT_STA_START) {
        // Onle sta start
    } else if (event_base == IP_EVENT && event_id == IP_EVENT_STA_GOT_IP) {
        ip_event_got_ip_t *event = (ip_event_got_ip_t *) event_data;
        ESP_LOGI(TAG, "Connected with IP Address:" IPSTR, IP2STR(&event->ip_info.ip));
        qmsd_wifi_sta_schedule_restore_ps();
        sprintf(g_ip_addr, IPSTR, IP2STR(&event->ip_info.ip));
        esp_event_post(QMSD_WIFI_EVENT, QMSD_WIFI_EVENT_CONNECT, NULL, 0, pdMS_TO_TICKS(10));
        qmsd_wifi_sta_set_status(STA_CONNECTED);
        connect_num = 0;
    } else if (event_base == WIFI_EVENT && event_id == WIFI_EVENT_STA_DISCONNECTED) {
        wifi_event_sta_disconnected_t *disconnected = (wifi_event_sta_disconnected_t*) event_data;
        ESP_LOGE(TAG, "Disconnect reason: %d(%s)", disconnected->reason, qmsd_wifi_reason_to_name(disconnected->reason));
        disconnect_reason = disconnected->reason;
        connect_num += 1;
        switch (disconnected->reason) {
            case WIFI_REASON_AUTH_EXPIRE:
            case WIFI_REASON_4WAY_HANDSHAKE_TIMEOUT:
            case WIFI_REASON_AUTH_FAIL:
            case WIFI_REASON_ASSOC_FAIL:
            case WIFI_REASON_HANDSHAKE_TIMEOUT:
            case WIFI_REASON_MIC_FAILURE: {
                ESP_LOGE(TAG, "STA Auth Error");
                if (connect_num <= auth_num || auth_num < 0) {
                    ESP_LOGI(TAG, "Disconnected. Connecting to the AP (%" PRIi32 ") again...", connect_num);
                    qmsd_wifi_sta_set_status(STA_RECONNECT);
                } else {
                    connect_num = 0;
                    qmsd_wifi_sta_set_status(STA_CONNECT_FAILED);
                    esp_event_post(QMSD_WIFI_EVENT, QMSD_WIFI_EVENT_DISCONNECT, event_data, sizeof(wifi_event_sta_disconnected_t), pdMS_TO_TICKS(10));
                }
                break;
            }
            case WIFI_REASON_NO_AP_FOUND: {
                ESP_LOGE(TAG, "STA AP Not found");
                if (connect_num <= ap_not_found_num || ap_not_found_num < 0) {
                    ESP_LOGI(TAG, "Disconnected. Connecting to the AP (%" PRIi32 ") again...", connect_num);
                    qmsd_wifi_sta_set_status(STA_RECONNECT);
                } else {
                    qmsd_wifi_sta_set_status(STA_CONNECT_FAILED);
                    esp_event_post(QMSD_WIFI_EVENT, QMSD_WIFI_EVENT_DISCONNECT, event_data, sizeof(wifi_event_sta_disconnected_t), pdMS_TO_TICKS(10));
                    connect_num = 0;
                }
                break;
            }
            case WIFI_REASON_ASSOC_LEAVE:
            default: {
                if (qmsd_wifi_sta_get_status() == STA_NOT_CONNECTED) {
                    connect_num = 0;
                    return ;
                }
                if (connect_num <= other_num || other_num < 0) {
                    ESP_LOGI(TAG, "Disconnected. Connecting to the AP (%" PRIi32 ") again...", connect_num);
                    qmsd_wifi_sta_set_status(STA_RECONNECT);
                } else {
                    esp_event_post(QMSD_WIFI_EVENT, QMSD_WIFI_EVENT_DISCONNECT, event_data, sizeof(wifi_event_sta_disconnected_t), pdMS_TO_TICKS(10));
                    qmsd_wifi_sta_set_status(STA_CONNECT_FAILED);
                    connect_num = 0;
                }
            }
        }

        if (connect_num % 10 == 0) {
            ESP_LOGW(TAG, "STA reconnect too many times, keep retrying without global wifi restart");
        }

        if (connect_num > 0) {
            uint32_t time_ms = qmsd_wifi_sta_reconnect_delay_ms(connect_num);
            qmsd_wifi_sta_prepare_connect_ps();
            vTaskDelay(pdMS_TO_TICKS(100));
            ESP_LOGI(TAG, "reconnect schedule: attempt=%" PRIi32 " delay=%" PRIu32 "ms", connect_num, time_ms);
            TimerHandle_t timer = xTimerCreate("wifi_re", pdMS_TO_TICKS(time_ms), false, NULL, qmsd_wifi_connect_timer);
            if (timer == NULL) {
                ESP_LOGE(TAG, "xTimerCreate wifi_re failed");
                return;
            }
            if (xTimerStart(timer, 10) != pdPASS) {
                ESP_LOGE(TAG, "xTimerStart wifi_re failed");
                xTimerDelete(timer, 0);
            }
        }
    } else if (event_base == WIFI_EVENT && event_id == WIFI_EVENT_AP_STACONNECTED) {
        wifi_event_ap_staconnected_t *event = (wifi_event_ap_staconnected_t *)event_data;
        ESP_LOGI(TAG, "SoftAP client connected: %02x:%02x:%02x:%02x:%02x:%02x, aid=%u",
                 event->mac[0], event->mac[1], event->mac[2],
                 event->mac[3], event->mac[4], event->mac[5],
                 (unsigned)event->aid);
    }
}

void qmsd_wifi_sta_init() {
    if (qmsd_wifi_event_group) {
        return ;
    }

    /* 初始化wifi事件组 */
    qmsd_wifi_event_group = xEventGroupCreate();
    if (qmsd_wifi_event_group == NULL) {
        ESP_LOGE(TAG, "create event group failed");
        return;
    }

    /* 确保wifi初始化 */
    esp_err_t ret = qmsd_wifi_ensure_init();
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "wifi ensure init failed: %s", esp_err_to_name(ret));
        qmsd_wifi_sta_set_status(STA_CONNECT_FAILED);
        return;
    }

    /* 确保wifi模式为STA */
    ret = qmsd_wifi_ensure_mode(WIFI_MODE_STA);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "wifi ensure STA mode failed: %s", esp_err_to_name(ret));
        qmsd_wifi_sta_set_status(STA_CONNECT_FAILED);
        return;
    }

    /* 注册wifi事件处理函数 */
    if (!s_sta_event_registered) {
        ret = esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, &qmsd_wifi_sta_event_handler, NULL);
        if (ret != ESP_OK) {
            ESP_LOGE(TAG, "register WIFI_EVENT failed: %s", esp_err_to_name(ret));
            qmsd_wifi_sta_set_status(STA_CONNECT_FAILED);
            return;
        }
        /* 注册ip事件处理函数 */
        ret = esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, &qmsd_wifi_sta_event_handler, NULL);
        if (ret != ESP_OK) {
            ESP_LOGE(TAG, "register IP_EVENT failed: %s", esp_err_to_name(ret));
            qmsd_wifi_sta_set_status(STA_CONNECT_FAILED);
            return;
        }
        s_sta_event_registered = true;
    }
    /* 设置sta连接状态为未连接 */
    qmsd_wifi_sta_set_status(STA_NOT_CONNECTED);
}

/* 连接sta */
qmsd_wifi_status_t qmsd_wifi_sta_connect(wifi_config_t* conf, wifi_bandwidth_t bandwidth, uint32_t timeout) {
    if (conf == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    /* 如果sta事件组未创建，则初始化sta事件组 */
    if (qmsd_wifi_event_group == NULL) {
        qmsd_wifi_sta_init();
    }

    /* 如果sta事件组未创建，则返回连接失败 */
    if (qmsd_wifi_event_group == NULL) {
        return STA_CONNECT_FAILED;
    }

    /* 获取当前wifi模式 */
    wifi_mode_t mode = 0;
    /* 获取wifi模式 */
    esp_err_t ret = esp_wifi_get_mode(&mode);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "get wifi mode failed: %s", esp_err_to_name(ret));
        qmsd_wifi_sta_set_status(STA_CONNECT_FAILED);
        return STA_CONNECT_FAILED;
    }
    wifi_mode_t target_mode = (mode == WIFI_MODE_AP || mode == WIFI_MODE_APSTA) ? WIFI_MODE_APSTA : WIFI_MODE_STA;
    /* 确保目标wifi模式 */
    ret = qmsd_wifi_ensure_mode(target_mode);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "ensure target mode failed: %s", esp_err_to_name(ret));
        qmsd_wifi_sta_set_status(STA_CONNECT_FAILED);
        return STA_CONNECT_FAILED;
    }

    /* 如果sta已连接，则返回已连接 */
    if (qmsd_wifi_sta_get_status() == STA_CONNECTED) {
        return STA_CONNECTED;
    }

    wifi_config_t tuned_conf = {0};
    /* 复制sta配置 */
    memcpy(&tuned_conf, conf, sizeof(tuned_conf));
    /* 调整sta配置 */
    qmsd_wifi_sta_tune_config(&tuned_conf);
    /* 锁定bssid和channel */
    (void)qmsd_wifi_sta_try_lock_bssid_and_channel(&tuned_conf);
    /* 打印sta配置 */
    ESP_LOGI(TAG, "Connect target SSID=%s, auth_th=%d, pmf(capable=%d required=%d)",
             (char *)tuned_conf.sta.ssid,
             (int)tuned_conf.sta.threshold.authmode,
             (int)tuned_conf.sta.pmf_cfg.capable,
             (int)tuned_conf.sta.pmf_cfg.required);
    ESP_LOGI(TAG, "Connect target BSSID lock=%d ch=%u bssid=%02x:%02x:%02x:%02x:%02x:%02x",
             (int)tuned_conf.sta.bssid_set, (unsigned)tuned_conf.sta.channel,
             tuned_conf.sta.bssid[0], tuned_conf.sta.bssid[1], tuned_conf.sta.bssid[2],
             tuned_conf.sta.bssid[3], tuned_conf.sta.bssid[4], tuned_conf.sta.bssid[5]);

    ret = qmsd_wifi_apply_sta_config(&tuned_conf, bandwidth);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "apply sta config failed: %s", esp_err_to_name(ret));
        qmsd_wifi_sta_set_status(STA_CONNECT_FAILED);
        return STA_CONNECT_FAILED;
    }
    qmsd_wifi_sta_set_status(STA_CONNECTING);
    qmsd_wifi_sta_prepare_connect_ps();
    vTaskDelay(pdMS_TO_TICKS(100));
    ret = qmsd_wifi_connect_sta();
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "sta connect failed: %s", esp_err_to_name(ret));
        qmsd_wifi_sta_set_status(STA_CONNECT_FAILED);
        return STA_CONNECT_FAILED;
    }
    memcpy(&sta_config, &tuned_conf, sizeof(wifi_config_t));
    xEventGroupWaitBits(qmsd_wifi_event_group,  QMSD_WIFI_STA_CONNECTED | QMSD_WIFI_STA_CONNECT_FAILED, false, false, pdMS_TO_TICKS(timeout));
    return qmsd_wifi_sta_get_status();
}

/* 清除sta连接状态 */
void qmsd_wifi_sta_clear_connect_status() {
    if (qmsd_wifi_event_group == NULL) {
        return ;
    }
    xEventGroupClearBits(qmsd_wifi_event_group, QMSD_WIFI_STA_CONNECTED | QMSD_WIFI_STA_CONNECT_FAILED);
}

/* 重连sta */
esp_err_t qmsd_wifi_sta_reconnect() {
    qmsd_wifi_sta_set_status(STA_RECONNECT);
    ESP_RETURN_ON_ERROR(qmsd_wifi_connect_sta(), TAG, "sta reconnect failed");
    return ESP_OK;
}

/* 断开sta连接 */
void qmsd_wifi_sta_disconnect() {
    qmsd_wifi_sta_set_status(STA_NOT_CONNECTED);
    (void)qmsd_wifi_disconnect_sta();
}

/* 等待sta连接 */
qmsd_wifi_status_t qmsd_wifi_sta_wait_connect(uint32_t timeout) {
    if (qmsd_wifi_event_group == NULL) {
        return STA_NOT_CONNECTED;
    }
    xEventGroupWaitBits(qmsd_wifi_event_group, QMSD_WIFI_STA_CONNECTED | QMSD_WIFI_STA_CONNECT_FAILED, false, false, pdMS_TO_TICKS(timeout));
    return qmsd_wifi_sta_get_status();
}

/* 等待sta连接成功 */
qmsd_wifi_status_t qmsd_wifi_sta_wait_connect_success(uint32_t timeout) {
    if (qmsd_wifi_event_group == NULL) {
        return STA_NOT_CONNECTED;
    }
    xEventGroupWaitBits(qmsd_wifi_event_group, QMSD_WIFI_STA_CONNECTED, false, false, pdMS_TO_TICKS(timeout));
    return qmsd_wifi_sta_get_status();
}

/* 设置sta重连次数（<0时，会一直重连） */
void qmsd_wifi_sta_set_reconnect_times(int32_t auth, int32_t ap_not_found, int32_t other) {
    auth_num = auth;
    ap_not_found_num = ap_not_found;
    other_num = other;
}

/* 获取sta rssi（信号强度） */
int8_t qmsd_wifi_sta_get_rssi() {
    if (qmsd_wifi_sta_get_status() != STA_CONNECTED) {
        return -127;
    }

    wifi_ap_record_t ap_info;
    esp_wifi_sta_get_ap_info(&ap_info);
    return ap_info.rssi;
}

/* 获取sta ip地址 */
const char *qmsd_wifi_sta_get_ip() {
    return g_ip_addr;
}

/* 获取sta配置 */
qmsd_wifi_status_t qmsd_wifi_sta_get_config(wifi_config_t* config) {
    if (config != NULL) {
        memcpy(config, &sta_config, sizeof(wifi_config_t));
    }
    return qmsd_wifi_sta_get_status();
}

/* 获取sta连接失败原因 */
wifi_err_reason_t qmsd_wifi_sta_get_failed_reason() {
    return disconnect_reason;
}

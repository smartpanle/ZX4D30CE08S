#pragma once

#include "esp_err.h"
#include "esp_wifi_types.h"

#define QMSD_WIFI_EVENT "qmsd_wifi_event"

typedef enum {
    QMSD_WIFI_EVENT_CONNECT = WIFI_EVENT_MAX + 1,
    QMSD_WIFI_EVENT_DISCONNECT,
} qmsd_wifi_event_t;

#ifdef __cplusplus
extern "C" {
#endif

void qmsd_wifi_init();
esp_err_t qmsd_wifi_ensure_init(void);
esp_err_t qmsd_wifi_ensure_mode(wifi_mode_t mode);
esp_err_t qmsd_wifi_apply_sta_config(const wifi_config_t *conf, wifi_bandwidth_t bandwidth);
esp_err_t qmsd_wifi_apply_ap_config(const wifi_config_t *conf);
esp_err_t qmsd_wifi_connect_sta(void);
esp_err_t qmsd_wifi_disconnect_sta(void);
esp_err_t qmsd_wifi_disable_softap_path(void);

#ifdef __cplusplus
}
#endif

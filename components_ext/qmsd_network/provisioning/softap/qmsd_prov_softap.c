#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <freertos/event_groups.h>

#include <esp_wifi.h>
#include <esp_event.h>
#include <esp_log.h>
#include <esp_netif.h>
#include <esp_http_server.h>
#include "nvs_flash.h"
#include "lwip/err.h"
#include "lwip/sockets.h"
#include "lwip/sys.h"
#include <lwip/netdb.h>
#include <lwip/inet.h>
#include "cJSON.h"

#include "qmsd_utils.h"
#include "qmsd_wifi_sta.h"
#include "qmsd_wifi.h"

/* Captive portal HTML: 0 = 中文, 1 = English. Override at build: -DQMSD_PROV_SOFTAP_PORTAL_ENGLISH=1 */
#ifndef QMSD_PROV_SOFTAP_PORTAL_ENGLISH
#define QMSD_PROV_SOFTAP_PORTAL_ENGLISH 0
#endif

static const char *TAG  = "qmsd_softap";
QueueHandle_t ssid_queue;                       // SSID队列
TaskHandle_t scan_handle;                       // 扫描任务句柄
static bool g_prov_ap_start = false;            // 配网状态
static QueueHandle_t wifi_queue;                // WiFi配置队列
const char* g_device_id = NULL;                 // 设备ID
static httpd_handle_t s_http_server = NULL;     // HTTP服务器
static TaskHandle_t s_dns_task_handle = NULL;   // DNS任务句柄
#define PROV_TASK_STOP_WAIT_MS 1500             // 配网任务停止等待时间
/* DHCP option 114 与 302 Location 共用；由 prov_ap_dhcp 写入，lwIP 长期持有指针 */
static char s_captiveportal_uri[48];

#if QMSD_PROV_SOFTAP_PORTAL_ENGLISH
static const char *const softap_html =
"<!doctype html><html><head><meta charset='utf-8'>"
"<meta name='viewport' content='width=device-width,initial-scale=1'>"
"<title>Wi-Fi Setup</title>"
"<style>"
"body{margin:0;background:#f4f6f8;color:#1f2937;font-family:Arial,sans-serif;}"
".wrap{max-width:560px;margin:24px auto;padding:0 14px;}"
".card{background:#fff;border:1px solid #e5e7eb;border-radius:10px;padding:16px 14px;box-shadow:0 1px 3px rgba(0,0,0,.06);}"
"h2{margin:0 0 8px 0;font-size:22px;}p{margin:0 0 14px 0;color:#6b7280;}"
".row{margin:10px 0;}.label{display:block;font-size:13px;color:#6b7280;margin-bottom:6px;}"
"select,input{width:100%;height:40px;border:1px solid #d1d5db;border-radius:8px;padding:0 10px;box-sizing:border-box;}"
".btns{display:flex;gap:10px;margin-top:14px;}"
"button{height:38px;border:0;border-radius:8px;padding:0 14px;cursor:pointer;}"
".primary{background:#2563eb;color:#fff;}.ghost{background:#e5e7eb;color:#111827;}"
"#status{margin-top:12px;padding:10px;border-radius:8px;background:#f9fafb;border:1px solid #e5e7eb;font-size:13px;white-space:pre-wrap;}"
".tip{margin-top:10px;color:#6b7280;font-size:12px;}"
"</style></head><body>"
"<div class='wrap'><div class='card'>"
"<h2>Wi-Fi Setup</h2>"
"<p id='dev'>Loading device info...</p>"
"<div class='row'><label class='label'>Network</label><select id='ssid'></select></div>"
"<div class='row'><label class='label'>Password</label><input id='pwd' type='password' placeholder='Wi-Fi password'></div>"
"<div class='btns'><button class='ghost' onclick='scan()'>Scan</button><button class='primary' onclick='cfg()'>Submit</button></div>"
"<div id='status'>Waiting...</div>"
"<div class='tip'>If this page does not open automatically, open http://192.168.4.1/</div>"
"</div></div>"
"<script>"
"function setStatus(v){document.getElementById('status').textContent=v;}"
"async function scan(){"
"try{setStatus('Scanning for Wi-Fi...');"
"const r=await fetch('/scan');const j=await r.json();"
"document.getElementById('dev').textContent='Device ID: '+(j.deviceId||'-');"
"const s=document.getElementById('ssid');s.innerHTML='';"
"(j.ssidList||[]).forEach(v=>{const o=document.createElement('option');o.value=v;o.textContent=v;s.appendChild(o);});"
"if(!s.options.length){const o=document.createElement('option');o.value='';o.textContent='(No networks found)';s.appendChild(o);}"
"setStatus('Scan done');"
"}catch(e){setStatus('Scan failed: '+e.message);}}"
"async function cfg(){"
"const ssid=document.getElementById('ssid').value||'';"
"const pwd=document.getElementById('pwd').value||'';"
"if(!ssid){setStatus('Please select a Wi-Fi network');return;}"
"try{setStatus('Submitting...');"
"const r=await fetch('/config',{method:'POST',headers:{'Content-Type':'application/json'},body:JSON.stringify({ssid:ssid,password:pwd})});"
"const j=await r.json();"
"const st=+j.status;const dsc=String(j.describe||'');"
"let line;if(st===0){line=(dsc.toLowerCase()==='ok'||!dsc)?'Submitted successfully. The device will connect to Wi-Fi shortly.':'Success: '+dsc;}"
"else{const L=dsc.toLowerCase();const M={'oom':'Memory error. Please retry.','wifi queue invalid':'Service busy. Please try again.','invalid body':'Invalid request.','recv failed':'Transfer interrupted. Please retry.','json parse failed':'Bad request format.','ssid/password missing':'SSID or password missing.','ssid empty':'Please select a Wi-Fi network.'};"
"line='Submit failed: '+(M[L]||(dsc?dsc:'Error code '+String(st)));}"
"setStatus(line);"
"}catch(e){setStatus('Submit failed: '+e.message);}}"
"scan();"
"</script></body></html>";
#else
static const char *const softap_html =
"<!doctype html><html><head><meta charset='utf-8'>"
"<meta name='viewport' content='width=device-width,initial-scale=1'>"
"<title>Wi-Fi Provision</title>"
"<style>"
"body{margin:0;background:#f4f6f8;color:#1f2937;font-family:Arial,sans-serif;}"
".wrap{max-width:560px;margin:24px auto;padding:0 14px;}"
".card{background:#fff;border:1px solid #e5e7eb;border-radius:10px;padding:16px 14px;box-shadow:0 1px 3px rgba(0,0,0,.06);}"
"h2{margin:0 0 8px 0;font-size:22px;}p{margin:0 0 14px 0;color:#6b7280;}"
".row{margin:10px 0;}.label{display:block;font-size:13px;color:#6b7280;margin-bottom:6px;}"
"select,input{width:100%;height:40px;border:1px solid #d1d5db;border-radius:8px;padding:0 10px;box-sizing:border-box;}"
".btns{display:flex;gap:10px;margin-top:14px;}"
"button{height:38px;border:0;border-radius:8px;padding:0 14px;cursor:pointer;}"
".primary{background:#2563eb;color:#fff;}.ghost{background:#e5e7eb;color:#111827;}"
"#status{margin-top:12px;padding:10px;border-radius:8px;background:#f9fafb;border:1px solid #e5e7eb;font-size:13px;white-space:pre-wrap;}"
".tip{margin-top:10px;color:#6b7280;font-size:12px;}"
"</style></head><body>"
"<div class='wrap'><div class='card'>"
"<h2>Wi-Fi 配网</h2>"
"<p id='dev'>正在获取设备信息...</p>"
"<div class='row'><label class='label'>选择 Wi-Fi</label><select id='ssid'></select></div>"
"<div class='row'><label class='label'>Wi-Fi 密码</label><input id='pwd' type='password' placeholder='请输入密码'></div>"
"<div class='btns'><button class='ghost' onclick='scan()'>扫描热点</button><button class='primary' onclick='cfg()'>提交配置</button></div>"
"<div id='status'>等待操作...</div>"
"<div class='tip'>提示：若页面未自动弹出，可手动访问 http://192.168.4.1/</div>"
"</div></div>"
"<script>"
"function setStatus(v){document.getElementById('status').textContent=v;}"
"async function scan(){"
"try{setStatus('正在扫描附近 Wi-Fi ...');"
"const r=await fetch('/scan');const j=await r.json();"
"document.getElementById('dev').textContent='设备ID: '+(j.deviceId||'-');"
"const s=document.getElementById('ssid');s.innerHTML='';"
"(j.ssidList||[]).forEach(v=>{const o=document.createElement('option');o.value=v;o.textContent=v;s.appendChild(o);});"
"if(!s.options.length){const o=document.createElement('option');o.value='';o.textContent='(未扫描到热点)';s.appendChild(o);}"
"setStatus('扫描完成');"
"}catch(e){setStatus('扫描失败: '+e.message);}}"
"async function cfg(){"
"const ssid=document.getElementById('ssid').value||'';"
"const pwd=document.getElementById('pwd').value||'';"
"if(!ssid){setStatus('请先选择 Wi-Fi');return;}"
"try{setStatus('正在提交配置 ...');"
"const r=await fetch('/config',{method:'POST',headers:{'Content-Type':'application/json'},body:JSON.stringify({ssid:ssid,password:pwd})});"
"const j=await r.json();"
"const st=+j.status;const dsc=String(j.describe||'');"
"let line;if(st===0){line=(dsc.toLowerCase()==='ok'||!dsc)?'提交成功，设备将连接所选 Wi-Fi':'成功：'+dsc;}"
"else{const L=dsc.toLowerCase();const M={'oom':'内存不足，请稍后重试。','wifi queue invalid':'配网服务不可用，请稍后重试。','invalid body':'请求无效。','recv failed':'数据接收中断，请重试。','json parse failed':'无法解析请求。','ssid/password missing':'缺少 SSID 或密码。','ssid empty':'请先选择 Wi-Fi。'};"
"line='提交失败：'+(M[L]||(dsc?('原因：'+dsc):('错误代码 '+String(st))));}"
"setStatus(line);"
"}catch(e){setStatus('提交失败: '+e.message);}}"
"scan();"
"</script></body></html>";
#endif

static void http_send_json(httpd_req_t *req, cJSON *json)
{
    char *out = cJSON_PrintUnformatted(json);
    if (!out) {
        httpd_resp_set_status(req, "500 Internal Server Error");
        httpd_resp_sendstr(req, "{\"status\":1,\"describe\":\"oom\"}");
        return;
    }
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    httpd_resp_set_hdr(req, "Connection", "close");
    httpd_resp_sendstr(req, out);
    free(out);
}

static void http_redirect_to_root(httpd_req_t *req)
{
    const char *loc = (s_captiveportal_uri[0] != '\0') ? s_captiveportal_uri : "http://192.168.4.1/";
    httpd_resp_set_status(req, "302 Found");
    httpd_resp_set_hdr(req, "Location", loc);
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    httpd_resp_set_hdr(req, "Connection", "close");
    /* 部分 iOS/浏览器对「仅 Location、零正文」的 302 处理较弱，给短正文更利于触发门户检测 */
    httpd_resp_send(req, "Redirect\r\n", HTTPD_RESP_USE_STRLEN);
}

static esp_err_t http_send_error_json(httpd_req_t *req, int code, const char *msg)
{
    cJSON *out = cJSON_CreateObject();
    if (!out) {
        httpd_resp_set_status(req, "500 Internal Server Error");
        httpd_resp_sendstr(req, "{\"status\":1,\"describe\":\"oom\"}");
        return ESP_FAIL;
    }
    cJSON_AddNumberToObject(out, "status", code);
    cJSON_AddStringToObject(out, "describe", msg ? msg : "error");
    http_send_json(req, out);
    cJSON_Delete(out);
    return ESP_FAIL;
}
static esp_err_t http_root_get_handler(httpd_req_t *req)
{
    httpd_resp_set_type(req, "text/html");
    httpd_resp_set_hdr(req, "Connection", "close");
    httpd_resp_send(req, softap_html, HTTPD_RESP_USE_STRLEN);
    return ESP_OK;
}

static esp_err_t http_captive_redirect_handler(httpd_req_t *req)
{
    http_redirect_to_root(req);
    return ESP_OK;
}

static esp_err_t http_health_get_handler(httpd_req_t *req)
{
    cJSON *out_json = cJSON_CreateObject();
    if (!out_json) {
        return http_send_error_json(req, 1, "oom");
    }
    cJSON_AddNumberToObject(out_json, "status", 0);
    cJSON_AddStringToObject(out_json, "describe", "");
    cJSON_AddBoolToObject(out_json, "provisioning", g_prov_ap_start);
    cJSON_AddStringToObject(out_json, "deviceId", g_device_id ? g_device_id : "");
    cJSON_AddNumberToObject(out_json, "wifiQueueDepth", wifi_queue ? (int)uxQueueMessagesWaiting(wifi_queue) : -1);
    cJSON_AddNumberToObject(out_json, "ssidQueueDepth", ssid_queue ? (int)uxQueueMessagesWaiting(ssid_queue) : -1);
    http_send_json(req, out_json);
    cJSON_Delete(out_json);
    return ESP_OK;
}

static esp_err_t http_scan_get_handler(httpd_req_t *req)
{
    cJSON *out_json = cJSON_CreateObject();
    if (!out_json) {
        return http_send_error_json(req, 1, "oom");
    }

    /* 队列里已有上一轮扫描结果则直接返回，避免手机 captive 反复触发 4s+ 阻塞扫描 */
    cJSON *resolutions = NULL;
    if (ssid_queue && uxQueueMessagesWaiting(ssid_queue) > 0) {
        (void)xQueueReceive(ssid_queue, &resolutions, 0);
    }
    if (!resolutions) {
        if (scan_handle) {
            vTaskResume(scan_handle);
        }
        if (!ssid_queue || xQueueReceive(ssid_queue, &resolutions, pdMS_TO_TICKS(7000)) != pdTRUE || !resolutions) {
            cJSON_AddNumberToObject(out_json, "status", 1);
            cJSON_AddStringToObject(out_json, "describe", "scan timeout");
            cJSON_AddStringToObject(out_json, "deviceId", g_device_id ? g_device_id : "");
            cJSON_AddItemToObject(out_json, "ssidList", cJSON_CreateArray());
            http_send_json(req, out_json);
            cJSON_Delete(out_json);
            return ESP_OK;
        }
    }

    cJSON_AddNumberToObject(out_json, "status", 0);
    cJSON_AddStringToObject(out_json, "describe", "");
    cJSON_AddStringToObject(out_json, "deviceId", g_device_id ? g_device_id : "");
    cJSON_AddItemToObject(out_json, "ssidList", resolutions);
    http_send_json(req, out_json);
    cJSON_Delete(out_json);
    return ESP_OK;
}

static esp_err_t http_config_post_handler(httpd_req_t *req)
{
    if (!wifi_queue) {
        return http_send_error_json(req, 2, "wifi queue invalid");
    }

    int total_len = req->content_len;
    if (total_len <= 0 || total_len > 512) {
        return http_send_error_json(req, 3, "invalid body");
    }

    char *buf = calloc(1, total_len + 1);
    if (!buf) {
        return http_send_error_json(req, 1, "oom");
    }

    int recv_len = 0;
    while (recv_len < total_len) {
        int ret = httpd_req_recv(req, buf + recv_len, total_len - recv_len);
        if (ret <= 0) {
            free(buf);
            return http_send_error_json(req, 4, "recv failed");
        }
        recv_len += ret;
    }

    cJSON *root = cJSON_Parse(buf);
    free(buf);
    if (!root) {
        return http_send_error_json(req, 5, "json parse failed");
    }

    cJSON *ssid_json = cJSON_GetObjectItem(root, "ssid");
    cJSON *password_json = cJSON_GetObjectItem(root, "password");
    if (!cJSON_IsString(ssid_json) || !cJSON_IsString(password_json)) {
        cJSON_Delete(root);
        return http_send_error_json(req, 6, "ssid/password missing");
    }
    if (ssid_json->valuestring[0] == '\0') {
        cJSON_Delete(root);
        return http_send_error_json(req, 7, "ssid empty");
    }

    ESP_LOGI(TAG, "HTTP config received: ssid=%s", ssid_json->valuestring);

    wifi_config_t wifi_config = {0};
    strlcpy((char *)wifi_config.sta.ssid, ssid_json->valuestring, sizeof(wifi_config.sta.ssid));
    strlcpy((char *)wifi_config.sta.password, password_json->valuestring, sizeof(wifi_config.sta.password));
    xQueueOverwrite(wifi_queue, &wifi_config);
    cJSON_Delete(root);

    httpd_resp_set_type(req, "application/json");
    httpd_resp_sendstr(req, "{\"status\":0,\"describe\":\"ok\"}");
    return ESP_OK;
}

static esp_err_t start_http_server(void)
{
    if (s_http_server) {
        return ESP_OK;
    }

    httpd_config_t config = HTTPD_DEFAULT_CONFIG();
    /* 门户场景：手机/App 常带超长 Cookie/User-Agent；长 URL+query 也常见，默认 512 易触发 431 / 解析失败 */
    config.max_req_hdr_len = 4096;
    config.max_uri_len = 1024;
    config.server_port = 80;
    config.stack_size = 8192;
    /* root/scan/health/config + 各平台探测路径 + 通配 */
    config.max_uri_handlers = 20;
    /* Keep socket usage conservative to avoid accept(23) under lwIP limits. */
    config.max_open_sockets = 4;
    config.backlog_conn = 2;
    config.lru_purge_enable = true;
    config.recv_wait_timeout = 5;
    config.send_wait_timeout = 5;
    config.keep_alive_enable = false;
    config.uri_match_fn = httpd_uri_match_wildcard;

    esp_err_t err = httpd_start(&s_http_server, &config);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "httpd_start failed: %s", esp_err_to_name(err));
        return err;
    }

    httpd_uri_t root = {
        .uri = "/",
        .method = HTTP_GET,
        .handler = http_root_get_handler,
        .user_ctx = NULL,
    };
    httpd_uri_t scan = {
        .uri = "/scan",
        .method = HTTP_GET,
        .handler = http_scan_get_handler,
        .user_ctx = NULL,
    };
    httpd_uri_t health = {
        .uri = "/health",
        .method = HTTP_GET,
        .handler = http_health_get_handler,
        .user_ctx = NULL,
    };
    httpd_uri_t config_uri = {
        .uri = "/config",
        .method = HTTP_POST,
        .handler = http_config_post_handler,
        .user_ctx = NULL,
    };
    httpd_uri_t generate_204 = {
        .uri = "/generate_204",
        .method = HTTP_GET,
        .handler = http_captive_redirect_handler,
        .user_ctx = NULL,
    };
    httpd_uri_t gen_204 = {
        .uri = "/gen_204",
        .method = HTTP_GET,
        .handler = http_captive_redirect_handler,
        .user_ctx = NULL,
    };
    httpd_uri_t hotspot_detect = {
        .uri = "/hotspot-detect.html",
        .method = HTTP_GET,
        .handler = http_captive_redirect_handler,
        .user_ctx = NULL,
    };
    httpd_uri_t ncsi = {
        .uri = "/ncsi.txt",
        .method = HTTP_GET,
        .handler = http_captive_redirect_handler,
        .user_ctx = NULL,
    };
    httpd_uri_t connecttest = {
        .uri = "/connecttest.txt",
        .method = HTTP_GET,
        .handler = http_captive_redirect_handler,
        .user_ctx = NULL,
    };
    /* iOS：除 /hotspot-detect.html 外还会请求该路径（DNS 劫持到本机后路径命中即可） */
    httpd_uri_t apple_lib_success = {
        .uri = "/library/test/success.html",
        .method = HTTP_GET,
        .handler = http_captive_redirect_handler,
        .user_ctx = NULL,
    };
    /* Android / 部分 OEM：除 gstatic /gen_204 外的常见探测页 */
    httpd_uri_t connectivitycheck_html = {
        .uri = "/connectivitycheck.html",
        .method = HTTP_GET,
        .handler = http_captive_redirect_handler,
        .user_ctx = NULL,
    };
    /* Firefox / 部分 WebView：detectportal.firefox.com 等域名解析到本机后路径为 /success.txt */
    httpd_uri_t mozilla_success_txt = {
        .uri = "/success.txt",
        .method = HTTP_GET,
        .handler = http_captive_redirect_handler,
        .user_ctx = NULL,
    };
    /* 通配：必须用 HTTP_ANY。手机/SDK 常对随机路径发 POST/PUT（如 /amdc/...），仅注册 GET 会得到 405，无法 302 到配网页 */
    httpd_uri_t wildcard = {
        .uri = "/*",
        .method = HTTP_ANY,
        .handler = http_captive_redirect_handler,
        .user_ctx = NULL,
    };
    httpd_register_uri_handler(s_http_server, &root);
    httpd_register_uri_handler(s_http_server, &health);
    httpd_register_uri_handler(s_http_server, &scan);
    httpd_register_uri_handler(s_http_server, &config_uri);
    httpd_register_uri_handler(s_http_server, &generate_204);
    httpd_register_uri_handler(s_http_server, &gen_204);
    httpd_register_uri_handler(s_http_server, &hotspot_detect);
    httpd_register_uri_handler(s_http_server, &ncsi);
    httpd_register_uri_handler(s_http_server, &connecttest);
    httpd_register_uri_handler(s_http_server, &apple_lib_success);
    httpd_register_uri_handler(s_http_server, &connectivitycheck_html);
    httpd_register_uri_handler(s_http_server, &mozilla_success_txt);
    httpd_register_uri_handler(s_http_server, &wildcard);

    ESP_LOGI(TAG, "http provisioning server started (portal url from dhcp)");
    return ESP_OK;
}

/**
 * 新版 ESP-IDF 默认不在 SoftAP DHCP 里下发 DNS(option 6)，手机会用系统/Private DNS，
 * 查询不会打到本机 :53，DNS 劫持形同虚设。此处显式下发「DNS=本机 AP IP」并尽量设置 option 114。
 */
static esp_err_t prov_ap_dhcp_set_dns_and_captive_uri(void)
{
    esp_netif_t *ap = esp_netif_get_handle_from_ifkey("WIFI_AP_DEF");
    if (!ap) {
        ESP_LOGW(TAG, "WIFI_AP_DEF missing, skip dhcp dns/captive-uri");
        return ESP_ERR_NOT_FOUND;
    }

    esp_netif_ip_info_t ip_info = {0};
    for (int i = 0; i < 20; i++) {
        if (esp_netif_get_ip_info(ap, &ip_info) == ESP_OK && ip_info.ip.addr != 0) {
            break;
        }
        vTaskDelay(pdMS_TO_TICKS(30));
    }
    if (ip_info.ip.addr == 0) {
        ESP_LOGW(TAG, "AP IP not ready, skip dhcp dns/captive-uri");
        return ESP_ERR_TIMEOUT;
    }

    esp_netif_dns_info_t dns = {0};
    dns.ip.type = IPADDR_TYPE_V4;
    dns.ip.u_addr.ip4 = ip_info.ip;
    esp_err_t e = esp_netif_set_dns_info(ap, ESP_NETIF_DNS_MAIN, &dns);
    if (e != ESP_OK) {
        ESP_LOGW(TAG, "esp_netif_set_dns_info: %s", esp_err_to_name(e));
    }

    e = esp_netif_dhcps_stop(ap);
    if (e != ESP_OK && e != ESP_ERR_ESP_NETIF_DHCP_ALREADY_STOPPED) {
        ESP_LOGW(TAG, "esp_netif_dhcps_stop: %s", esp_err_to_name(e));
    }

    uint8_t offer_dns = 1;
    e = esp_netif_dhcps_option(ap, ESP_NETIF_OP_SET, ESP_NETIF_DOMAIN_NAME_SERVER, &offer_dns, sizeof(offer_dns));
    if (e != ESP_OK) {
        ESP_LOGW(TAG, "dhcps_option DOMAIN_NAME_SERVER: %s", esp_err_to_name(e));
    }

    char ipstr[16];
    esp_ip4addr_ntoa(&ip_info.ip, ipstr, sizeof(ipstr));
    snprintf(s_captiveportal_uri, sizeof(s_captiveportal_uri), "http://%s/", ipstr);
    e = esp_netif_dhcps_option(ap, ESP_NETIF_OP_SET, ESP_NETIF_CAPTIVEPORTAL_URI,
                               s_captiveportal_uri, (uint32_t)strlen(s_captiveportal_uri));
    if (e != ESP_OK) {
        ESP_LOGD(TAG, "dhcps_option CAPTIVEPORTAL_URI (optional): %s", esp_err_to_name(e));
    }

    e = esp_netif_dhcps_start(ap);
    if (e != ESP_OK) {
        ESP_LOGE(TAG, "esp_netif_dhcps_start: %s", esp_err_to_name(e));
        return e;
    }
    ESP_LOGI(TAG, "dhcp: offer DNS=%s + captive URI %s", ipstr, s_captiveportal_uri);
    return ESP_OK;
}

/* 扫描等会导致 SoftAP 重启，DHCP 选项会恢复默认；每次 AP_START 再下发 DNS/114 */
static bool s_wifi_ap_start_hooked;
static volatile bool s_dhcp_reap_busy;

/* 避免在默认事件任务里长时间 vTaskDelay（prov_ap_dhcp 会等 AP IP） */
static void softap_dhcp_reapply_task(void *arg)
{
    (void)arg;
    esp_err_t e = prov_ap_dhcp_set_dns_and_captive_uri();
    if (e != ESP_OK) {
        ESP_LOGW(TAG, "dhcp reapply task: %s", esp_err_to_name(e));
    }
    s_dhcp_reap_busy = false;
    vTaskDelete(NULL);
}

static void softap_on_wifi_ap_start(void *arg, esp_event_base_t base, int32_t event_id, void *data)
{
    (void)arg;
    (void)base;
    (void)data;
    if (event_id == WIFI_EVENT_AP_START && g_prov_ap_start) {
        if (s_dhcp_reap_busy) {
            return;
        }
        s_dhcp_reap_busy = true;
        if (xTaskCreate(softap_dhcp_reapply_task, "dhcp_reap", 3072, NULL, 5, NULL) != pdPASS) {
            s_dhcp_reap_busy = false;
            ESP_LOGW(TAG, "dhcp_reap task create failed, reapply in event ctx");
            (void)prov_ap_dhcp_set_dns_and_captive_uri();
        }
    }
}

/* 启动失败时撤销 HTTP/DNS/队列/事件钩（不切换 WiFi 模式，由调用方处理） */
static void prov_softap_undo_runtime_setup(void)
{
    g_prov_ap_start = false;
    if (s_wifi_ap_start_hooked) {
        (void)esp_event_handler_unregister(WIFI_EVENT, WIFI_EVENT_AP_START, softap_on_wifi_ap_start);
        s_wifi_ap_start_hooked = false;
    }
    if (s_http_server) {
        httpd_stop(s_http_server);
        s_http_server = NULL;
    }
    if (s_dns_task_handle) {
        uint32_t wait_ms = 0;
        while (s_dns_task_handle && wait_ms < PROV_TASK_STOP_WAIT_MS) {
            vTaskDelay(pdMS_TO_TICKS(20));
            wait_ms += 20;
        }
        if (s_dns_task_handle) {
            vTaskDelete(s_dns_task_handle);
            s_dns_task_handle = NULL;
        }
    }
    if (wifi_queue) {
        vQueueDelete(wifi_queue);
        wifi_queue = NULL;
    }
    if (ssid_queue) {
        cJSON *json_delete = NULL;
        if (xQueueReceive(ssid_queue, &json_delete, 0) == pdTRUE) {
            cJSON_Delete(json_delete);
        }
        vQueueDelete(ssid_queue);
        ssid_queue = NULL;
    }
}

static size_t dns_build_response(const uint8_t *req, size_t req_len, uint8_t *resp, size_t resp_cap, uint32_t ap_ipv4_addr)
{
    if (!req || !resp || req_len < 12 || resp_cap < 64) {
        return 0;
    }
    size_t qname_end = 12;
    while (qname_end < req_len && req[qname_end] != 0) {
        qname_end++;
    }
    if (qname_end + 4 >= req_len) {
        return 0;
    }
    size_t question_len = (qname_end - 12) + 1 + 4;
    if (12 + question_len + 16 > resp_cap) {
        return 0;
    }

    uint16_t qtype = ((uint16_t)req[qname_end + 1] << 8) | req[qname_end + 2];
    /* AAAA：不伪造 AAAA，返回无应答 NOERROR，促使客户端回落到 A 查询 */
    if (qtype == 28) {
        memset(resp, 0, resp_cap);
        resp[0] = req[0];
        resp[1] = req[1];
        resp[2] = 0x81;
        resp[3] = 0x80;
        resp[4] = req[4];
        resp[5] = req[5];
        resp[6] = 0x00;
        resp[7] = 0x00;
        resp[8] = 0x00;
        resp[9] = 0x00;
        resp[10] = 0x00;
        resp[11] = 0x00;
        memcpy(resp + 12, req + 12, question_len);
        return 12 + question_len;
    }

    memset(resp, 0, resp_cap);
    resp[0] = req[0];
    resp[1] = req[1];
    resp[2] = 0x81;
    resp[3] = 0x80;
    resp[4] = req[4];
    resp[5] = req[5];
    resp[6] = 0x00;
    resp[7] = 0x01;

    memcpy(resp + 12, req + 12, question_len);
    size_t off = 12 + question_len;
    resp[off++] = 0xC0;
    resp[off++] = 0x0C;
    resp[off++] = 0x00;
    resp[off++] = 0x01;
    resp[off++] = 0x00;
    resp[off++] = 0x01;
    resp[off++] = 0x00;
    resp[off++] = 0x00;
    resp[off++] = 0x00;
    resp[off++] = 0x3C;
    resp[off++] = 0x00;
    resp[off++] = 0x04;
    memcpy(resp + off, &ap_ipv4_addr, 4);
    off += 4;
    return off;
}

static void dns_captive_server_task(void *arg)
{
    (void)arg;
    int sockfd = -1;
    struct sockaddr_in server_addr = {
        .sin_family = AF_INET,
        .sin_port = htons(53),
        .sin_addr.s_addr = htonl(INADDR_ANY),
    };
    sockfd = socket(AF_INET, SOCK_DGRAM, IPPROTO_IP);
    if (sockfd < 0) {
        ESP_LOGE(TAG, "dns socket create failed, errno=%d", errno);
        vTaskDelete(NULL);
        return;
    }
    if (bind(sockfd, (struct sockaddr *)&server_addr, sizeof(server_addr)) < 0) {
        ESP_LOGE(TAG, "dns bind failed, errno=%d", errno);
        close(sockfd);
        vTaskDelete(NULL);
        return;
    }

    /* 不宜过大：配网结束 g=false 后须尽快退出循环，否则会拖住 teardown 与 UI */
    struct timeval timeout = { .tv_sec = 0, .tv_usec = 250000 };
    setsockopt(sockfd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
    ESP_LOGI(TAG, "dns captive server started on :53");

    uint32_t ap_dns_a = inet_addr("192.168.4.1");
    esp_netif_t *ap_netif = esp_netif_get_handle_from_ifkey("WIFI_AP_DEF");
    if (ap_netif) {
        esp_netif_ip_info_t ipi;
        if (esp_netif_get_ip_info(ap_netif, &ipi) == ESP_OK && ipi.ip.addr != 0) {
            ap_dns_a = ipi.ip.addr;
        }
    }

    while (g_prov_ap_start) {
        uint8_t req_buf[512];
        uint8_t resp_buf[512];
        struct sockaddr_in from = {0};
        socklen_t from_len = sizeof(from);
        int n = recvfrom(sockfd, req_buf, sizeof(req_buf), 0, (struct sockaddr *)&from, &from_len);
        if (n <= 0) {
            continue;
        }
        size_t resp_len = dns_build_response(req_buf, (size_t)n, resp_buf, sizeof(resp_buf), ap_dns_a);
        if (resp_len > 0) {
            sendto(sockfd, resp_buf, resp_len, 0, (struct sockaddr *)&from, from_len);
        }
    }
    close(sockfd);
    ESP_LOGI(TAG, "dns captive server stopped");
    s_dns_task_handle = NULL;
    vTaskDelete(NULL);
}

static void udp_server_task(void *pvParameters) {
    esp_err_t err     = ESP_FAIL;
    char *rx_buffer   = malloc(128);
    socklen_t socklen = sizeof(struct sockaddr_in);
    struct sockaddr_in client_addr = {0};
    struct sockaddr_in server_addr = {
        .sin_addr.s_addr = htonl(INADDR_ANY),
        .sin_family      = AF_INET,
        .sin_port        = htons(8266),
    };

    int udp_server_sockfd = socket(AF_INET, SOCK_DGRAM, IPPROTO_IP);
    QMSD_ERROR_GOTO(udp_server_sockfd < 0, EXIT, "Unable to create socket, errno %d, err_str: %s", errno, strerror(errno));

    err = bind(udp_server_sockfd, (struct sockaddr *)&server_addr, sizeof(server_addr));
    QMSD_ERROR_GOTO(err < 0, EXIT, "Socket unable to bind: errno %d, err_str: %s", errno, strerror(errno));

    ESP_LOGI(TAG, "Socket bound, port %d", 8266);
    uint8_t scan_first = 1;
    while (g_prov_ap_start) {
        cJSON *recv_json = NULL;
        cJSON *recv_cmd_json = NULL;
        cJSON *out_json = NULL;
        char *out_data = NULL;
        char *out_data_2 = NULL;
        fd_set read_fd;
        struct timeval timeout = {.tv_sec = 1,};
        FD_ZERO(&read_fd);
        FD_SET(udp_server_sockfd, &read_fd);
        err = select(udp_server_sockfd + 1, &read_fd, NULL, NULL, &timeout);
        QMSD_ERROR_GOTO(err < 0, EXIT, "recvfrom failed, errno %d, err_str: %s", errno, strerror(errno));
        QMSD_ERROR_CONTINUE(err == 0 || !FD_ISSET(udp_server_sockfd, &read_fd), "");
        memset(rx_buffer, 0, 128);
        int len = recvfrom(udp_server_sockfd, rx_buffer, 128, 0, (struct sockaddr *)&client_addr, &socklen);
        QMSD_ERROR_GOTO(len < 0, EXIT, "recvfrom failed, errno %d, err_str: %s", errno, strerror(errno));
        ESP_LOGI(TAG, "recvfrom, data: %s", rx_buffer);

        recv_json = cJSON_Parse(rx_buffer);
        if (recv_json == NULL) {
            continue;
        }
        recv_cmd_json = cJSON_GetObjectItem(recv_json, "cmd");
        if (recv_cmd_json == NULL || !cJSON_IsNumber(recv_cmd_json) || !FD_ISSET(udp_server_sockfd, &read_fd)) {
            cJSON_Delete(recv_json);
            continue;
        }

        out_json = cJSON_CreateObject();
        if (out_json == NULL) {
            cJSON_Delete(recv_json);
            continue;
        }
        cJSON_AddNumberToObject(out_json, "status", 0x00);
        cJSON_AddStringToObject(out_json, "describe", "");
        if (recv_cmd_json->valueint == 0x81) {
            if (scan_first) {
                scan_first = 0;
            } else {
                vTaskResume(scan_handle);
            }
            cJSON *resolutions;
            xQueueReceive(ssid_queue, &resolutions, portMAX_DELAY);
            cJSON_AddNumberToObject(out_json, "cmd", 0x01);
            cJSON_AddItemToObject(out_json, "ssidList", resolutions);
        } else if (recv_cmd_json->valueint == 0x82) {
            cJSON* ssid_json = cJSON_GetObjectItem(recv_json, "ssid");
            cJSON* password_json = cJSON_GetObjectItem(recv_json, "password");
            if (ssid_json == NULL || password_json == NULL) {
                cJSON_AddNumberToObject(out_json, "status", 0x01);
                cJSON_AddStringToObject(out_json, "describe", "SSID或password未找到");
            } else {
                wifi_config_t wifi_config = {0};
                ESP_LOGI(TAG, "Got SSID and password, ssid: %s, password: %s", ssid_json->valuestring, password_json->valuestring);
                memcpy(wifi_config.sta.ssid, ssid_json->valuestring, strlen(ssid_json->valuestring) + 1);
                memcpy(wifi_config.sta.password, password_json->valuestring, strlen(password_json->valuestring) + 1);
                xQueueSend(wifi_queue, &wifi_config, 0);
            }
            cJSON_AddNumberToObject(out_json, "cmd", 0x02);
            cJSON_AddStringToObject(out_json, "deviceId", g_device_id);
        } else {
            cJSON_AddNumberToObject(out_json, "status", 0x01);
            cJSON_AddStringToObject(out_json, "describe", "未支持指令");
        }
        out_data = cJSON_Print(out_json);
        if (out_data == NULL) {
            cJSON_Delete(out_json);
            cJSON_Delete(recv_json);
            continue;
        }
        for (uint8_t i = 0; i < 3; i++) {
            sendto(udp_server_sockfd, out_data, strlen(out_data), 0, (struct sockaddr *)&client_addr, sizeof(client_addr));
            vTaskDelay(pdMS_TO_TICKS(100));
        }

        if (recv_cmd_json->valueint == 0x81) {
            cJSON_AddNumberToObject(out_json, "cmd", 0x02);
            cJSON_AddStringToObject(out_json, "deviceId", g_device_id);
            out_data_2 = cJSON_Print(out_json);
            if (out_data_2 != NULL) {
                for (uint8_t i = 0; i < 3; i++) {
                    sendto(udp_server_sockfd, out_data_2, strlen(out_data_2), 0, (struct sockaddr *)&client_addr, sizeof(client_addr));
                    vTaskDelay(pdMS_TO_TICKS(100));
                }
            }
        }

        free(out_data);
        out_data = NULL;
        if (out_data_2 != NULL) {
            free(out_data_2);
            out_data_2 = NULL;
        }
        cJSON_Delete(out_json);
        out_json = NULL;
        cJSON_Delete(recv_json);
        recv_json = NULL;
    }

EXIT:
    if (udp_server_sockfd != -1) {
        ESP_LOGI(TAG, "Shutting down socket");
        shutdown(udp_server_sockfd, 0);
        close(udp_server_sockfd);
    }
    if (rx_buffer != NULL) {
        free(rx_buffer);
        rx_buffer = NULL;
    }

    vTaskDelete(NULL);
}

static void wifi_scan(void *pvParameters) {
    ESP_LOGI(TAG, "Scan start");
    while (g_prov_ap_start) {
        uint16_t number = 20;
        uint16_t ap_count = 0;
        wifi_ap_record_t ap_info[20] = {0};
        esp_err_t err = ESP_FAIL;
        /* 配网结束与扫描并发时，可能在进入 blocking scan 前就应退出 */
        if (!g_prov_ap_start) {
            break;
        }
        wifi_mode_t mode = WIFI_MODE_NULL;
        esp_err_t mode_err = esp_wifi_get_mode(&mode);
        if (mode_err != ESP_OK) {
            ESP_LOGW(TAG, "esp_wifi_get_mode failed: %s", esp_err_to_name(mode_err));
        }

        wifi_scan_config_t scan_cfg = {
            .ssid = NULL,
            .bssid = NULL,
            .channel = 0,
            .show_hidden = false,
            .scan_type = WIFI_SCAN_TYPE_ACTIVE,
            .scan_time.active.min = 100,
            .scan_time.active.max = 300,
        };
        for (int retry = 0; retry < 3; retry++) {
            if (!g_prov_ap_start) {
                err = ESP_ERR_INVALID_STATE;
                break;
            }
            err = esp_wifi_scan_start(&scan_cfg, true);
            if (err != ESP_OK) {
                ESP_LOGW(TAG, "esp_wifi_scan_start retry %d failed: %s", retry + 1, esp_err_to_name(err));
                vTaskDelay(pdMS_TO_TICKS(200));
                continue;
            }
            err = esp_wifi_scan_get_ap_num(&ap_count);
            if (err != ESP_OK) {
                ESP_LOGW(TAG, "esp_wifi_scan_get_ap_num retry %d failed: %s", retry + 1, esp_err_to_name(err));
                vTaskDelay(pdMS_TO_TICKS(200));
                continue;
            }
            if (ap_count > number) {
                ap_count = number;
            }
            number = ap_count;
            err = esp_wifi_scan_get_ap_records(&number, ap_info);
            if (err != ESP_OK) {
                ESP_LOGW(TAG, "esp_wifi_scan_get_ap_records retry %d failed: %s", retry + 1, esp_err_to_name(err));
                vTaskDelay(pdMS_TO_TICKS(200));
                continue;
            }
            /* Prefer actual filled record count returned by API. */
            ap_count = number;
            break;
        }
        if (err != ESP_OK) {
            ap_count = 0;
        }
        ESP_LOGI(TAG, "Scan done: mode=%d err=%s total=%u", (int)mode, esp_err_to_name(err), ap_count);
        cJSON *resolutions = cJSON_CreateArray();
        for (int i = 0; (i < 20) && (i < ap_count); i++) {
            cJSON *n = cJSON_CreateString((char *)ap_info[i].ssid);
            cJSON_AddItemToArray(resolutions, n);
        }

        if (xQueueSend(ssid_queue, &resolutions, 0) == pdFALSE) {
            cJSON *json_delete;
            if (xQueueReceive(ssid_queue, &json_delete, 0) == pdTRUE) {
                cJSON_Delete(json_delete);
            }
            xQueueSend(ssid_queue, &resolutions, 0);
        }

        if (!g_prov_ap_start) {
            break;
        }
        vTaskSuspend(NULL);
    }
    ESP_LOGI(TAG, "wifi scan task exit");
    scan_handle = NULL;
    vTaskDelete(NULL);
}

esp_err_t qmsd_prov_softap_start(const char* ssid, const char* password, const char* device_id) {
    if (g_prov_ap_start) {
        return ESP_OK;
    }
    /* 确保wifi初始化 */
    esp_err_t err = qmsd_wifi_ensure_init();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "wifi ensure init failed: %s", esp_err_to_name(err));
        return err;
    }
    g_device_id = device_id;
    wifi_config_t wifi_config = {
        .ap = {
            .max_connection = 5,
        },
    };

    strlcpy((char *) wifi_config.ap.ssid, ssid, sizeof(wifi_config.ap.ssid));

    if (strlen(password) == 0) {
        memset(wifi_config.ap.password, 0, sizeof(wifi_config.ap.password));
        wifi_config.ap.authmode = WIFI_AUTH_OPEN;
    } else {
        strlcpy((char *) wifi_config.ap.password, password, sizeof(wifi_config.ap.password));
        wifi_config.ap.authmode = WIFI_AUTH_WPA_WPA2_PSK;
    }

    /* P4 + ESP-Hosted：纯 WIFI_MODE_AP 下从机 scan RPC 会失败(日志常见 0x21e/ESP_FAIL)，配网页依赖扫描列表须用 APSTA。
     * STA 侧可不主动 esp_wifi_connect，仅保留接口供扫描；配网结束仍由 qmsd_wifi_disable_softap_path 切回 STA。 */
    err = qmsd_wifi_ensure_mode(WIFI_MODE_APSTA);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "set apsta mode failed: %s", esp_err_to_name(err));
        return err;
    }
    /* 应用AP配置 */
    err = qmsd_wifi_apply_ap_config(&wifi_config);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "set ap config failed: %s", esp_err_to_name(err));
        return err;
    }

    (void)prov_ap_dhcp_set_dns_and_captive_uri();

    ssid_queue = xQueueCreate(1, sizeof(cJSON *));
    wifi_queue = xQueueCreate(1, sizeof(wifi_config_t));
    if (!ssid_queue || !wifi_queue) {
        ESP_LOGE(TAG, "queue create failed");
        if (ssid_queue) {
            vQueueDelete(ssid_queue);
            ssid_queue = NULL;
        }
        if (wifi_queue) {
            vQueueDelete(wifi_queue);
            wifi_queue = NULL;
        }
        return ESP_ERR_NO_MEM;
    }

    if (start_http_server() != ESP_OK) {
        ESP_LOGE(TAG, "start http server failed");
        vQueueDelete(wifi_queue);
        wifi_queue = NULL;
        vQueueDelete(ssid_queue);
        ssid_queue = NULL;
        return ESP_FAIL;
    }

    /* 须先于 DNS/扫描任务置位，否则子任务 while(g_prov_ap_start) 首判为假会立刻退出 */
    g_prov_ap_start = true;

    /* 与 LVGL 同核易抢时间片；配网期放 core0 */
    if (xTaskCreatePinnedToCore(dns_captive_server_task, "dns_captive", 3 * 1024, NULL, 5, &s_dns_task_handle, 0) != pdPASS) {
        ESP_LOGE(TAG, "dns task create failed");
        g_prov_ap_start = false;
        httpd_stop(s_http_server);
        s_http_server = NULL;
        vQueueDelete(wifi_queue);
        wifi_queue = NULL;
        vQueueDelete(ssid_queue);
        ssid_queue = NULL;
        return ESP_FAIL;
    }

    if (!s_wifi_ap_start_hooked) {
        esp_err_t re = esp_event_handler_register(WIFI_EVENT, WIFI_EVENT_AP_START, softap_on_wifi_ap_start, NULL);
        if (re != ESP_OK) {
            ESP_LOGW(TAG, "WIFI_EVENT_AP_START register failed: %s", esp_err_to_name(re));
        } else {
            s_wifi_ap_start_hooked = true;
        }
    }

    /* UDP 配网服务器 */
    // xTaskCreatePinnedToCore(udp_server_task, "test task",  4 * 1024, NULL, 5, NULL, 1);
    scan_handle = NULL;
    if (xTaskCreatePinnedToCore(wifi_scan, "wifi scan", 4 * 1024, NULL, 5, &scan_handle, 0) != pdPASS) {
        ESP_LOGE(TAG, "wifi scan task create failed");
        prov_softap_undo_runtime_setup();
        return ESP_FAIL;
    }

    ESP_LOGI(TAG, "softap provisioning started: ssid=%s", ssid);
    return ESP_OK;
}

esp_err_t qmsd_prov_ap_stop() {
    esp_err_t err = ESP_OK;

    if (s_wifi_ap_start_hooked) {
        (void)esp_event_handler_unregister(WIFI_EVENT, WIFI_EVENT_AP_START, softap_on_wifi_ap_start);
        s_wifi_ap_start_hooked = false;
    }

    /* 先停 HTTP：captive 阶段手机会高频打 80，与后续 WiFi 切 STA 并发易拖垮同核上的 LVGL */
    if (s_http_server) {
        httpd_stop(s_http_server);
        s_http_server = NULL;
    }

    g_prov_ap_start = false;

    /* 打断阻塞式 esp_wifi_scan_start(true)，否则扫描任务占着栈/逻辑，切模式易抖 */
    esp_err_t sr = esp_wifi_scan_stop();
    if (sr != ESP_OK && sr != ESP_ERR_WIFI_NOT_INIT && sr != ESP_ERR_WIFI_NOT_STARTED) {
        ESP_LOGD(TAG, "prov_ap_stop esp_wifi_scan_stop: %s", esp_err_to_name(sr));
    }
    if (scan_handle) {
        vTaskResume(scan_handle);
    }

    /* 再关 AP 侧 WiFi；内部仍会 scan_stop，重复调用无害 */
    err = qmsd_wifi_disable_softap_path();

    if (scan_handle) {
        uint32_t wait_ms = 0;
        while (scan_handle && wait_ms < PROV_TASK_STOP_WAIT_MS) {
            vTaskDelay(pdMS_TO_TICKS(20));
            wait_ms += 20;
        }
        if (scan_handle) {
            ESP_LOGW(TAG, "wifi scan task not exited in time, force delete");
            vTaskDelete(scan_handle);
            scan_handle = NULL;
        }
    }
    if (s_dns_task_handle) {
        /* DNS recv 约 250ms 周期检查 g_prov_ap_start，此处已 false，很快退出 */
        uint32_t wait_ms = 0;
        while (s_dns_task_handle && wait_ms < PROV_TASK_STOP_WAIT_MS) {
            vTaskDelay(pdMS_TO_TICKS(20));
            wait_ms += 20;
        }
        if (s_dns_task_handle) {
            ESP_LOGW(TAG, "dns task not exited in time, force delete");
            vTaskDelete(s_dns_task_handle);
            s_dns_task_handle = NULL;
        }
    }
    if (wifi_queue) {
        vQueueDelete(wifi_queue);
        wifi_queue = NULL;
    }
    if (ssid_queue) {
        cJSON *json_delete = NULL;
        if (xQueueReceive(ssid_queue, &json_delete, 0) == pdTRUE) {
            cJSON_Delete(json_delete);
        }
        vQueueDelete(ssid_queue);
        ssid_queue = NULL;
    }
    ESP_LOGI(TAG, "softap provisioning stopped");
    return err;
}

esp_err_t qmsd_prov_ap_get_result(wifi_config_t* wifi_config, uint32_t timeout) {
    if (g_prov_ap_start == false) {
        return ESP_FAIL;
    }

    QMSD_PARAM_CHECK(wifi_config);
    if (xQueuePeek(wifi_queue, wifi_config, timeout)) {
        vTaskDelay(pdMS_TO_TICKS(400));
        return ESP_OK;
    }

    return ESP_ERR_TIMEOUT;
}

/**
 * @file net_blufi.c
 * @brief BluFi 事件与 Wi-Fi STA 配网逻辑（对接微信小程序 / EspBlufi）。
 */
#include "net_blufi.h"
#include "blufi_priv.h"

#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"

#include "esp_event.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_netif.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "esp_blufi_api.h"
#include "esp_blufi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#define WIFI_CONN_MAX_RETRY 5
#define WIFI_SCAN_AUTH_THRESHOLD WIFI_AUTH_WPA2_PSK
#define BLUFI_EVENT_QUEUE_LENGTH 24
#define BLUFI_SCAN_MAX_APS 32

typedef struct {
    uint32_t generation;
    int kind; /* 0: BluFi, 1: Wi-Fi, 2: IP */
    int32_t id;
    esp_blufi_cb_param_t param;
    union {
        wifi_event_sta_connected_t connected;
        wifi_event_sta_disconnected_t disconnected;
        ip_event_got_ip_t ip;
    } wifi;
    uint8_t bytes[64];
} blufi_work_t;

static QueueHandle_t s_work;
static StaticQueue_t s_work_control;
static uint8_t* s_work_storage;
static uint32_t s_generation;
static bool s_accepting;
static bool s_overflow;
static net_blufi_wake_fn s_wake_cb;
static bool s_success;

static bool accepting(void) {
    return __atomic_load_n(&s_accepting, __ATOMIC_ACQUIRE);
}
static void post_work(blufi_work_t* work) {
    if (!accepting()) { return; }
    work->generation = __atomic_load_n(&s_generation, __ATOMIC_ACQUIRE);
    if (!s_work || xQueueSend(s_work, work, 0) != pdTRUE) {
        __atomic_store_n(&s_overflow, true, __ATOMIC_RELEASE);
    }
    if (s_wake_cb) { s_wake_cb(); }
}


static bool s_active;
static bool s_handlers;
static bool s_ble_connected;
static bool s_sta_connected;
static bool s_sta_got_ip;
static bool s_sta_is_connecting;
static uint8_t s_wifi_retry;
/* Owner-only monotonic deadline: no timer callback can cross provisioning sessions. */
static int64_t s_wifi_retry_due_us;
static uint8_t s_sta_bssid[6];
static uint8_t s_sta_ssid[32];
static int s_sta_ssid_len;
static wifi_config_t s_sta_config;
static esp_blufi_extra_info_t s_sta_conn_info;
static net_blufi_status_fn s_status_cb;
static net_blufi_wifi_ready_fn s_wifi_ready_cb;

static void status(const char* text);
static void record_conn_info(int rssi, uint8_t reason);
static void report_wifi_status(void);
static void schedule_wifi_retry(void);
static void on_wifi(void* arg, esp_event_base_t base, int32_t id, void* data);

static bool ensure_handlers(void) {
    if (s_handlers) {
        return true;
    }
    esp_err_t wifi_error = esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, on_wifi, NULL);
    esp_err_t ip_error = esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, on_wifi, NULL);
    if (wifi_error != ESP_OK || ip_error != ESP_OK) {
        BLUFI_ERROR(
            "event handler registration failed wifi=%s ip=%s", esp_err_to_name(wifi_error),
            esp_err_to_name(ip_error)
        );
        if (wifi_error == ESP_OK) {
            esp_event_handler_unregister(WIFI_EVENT, ESP_EVENT_ANY_ID, on_wifi);
        }
        if (ip_error == ESP_OK) {
            esp_event_handler_unregister(IP_EVENT, IP_EVENT_STA_GOT_IP, on_wifi);
        }
        return false;
    }
    s_handlers = true;
    return true;
}

static void process_retry(void) {
    if (s_active && s_sta_is_connecting && !s_sta_connected) {
        if (s_wifi_retry >= WIFI_CONN_MAX_RETRY - 1) {
            s_sta_is_connecting = false;
            record_conn_info(-128, 255);
            report_wifi_status();
            status("连路由器失败");
            return;
        }
        s_wifi_retry++;
        esp_err_t error = esp_wifi_connect();
        BLUFI_INFO("delayed WiFi retry %u/%u: %s", (unsigned)s_wifi_retry,
                   (unsigned)WIFI_CONN_MAX_RETRY, esp_err_to_name(error));
        schedule_wifi_retry();
    }
}

static void schedule_wifi_retry(void) {
    s_wifi_retry_due_us = esp_timer_get_time() + 1500000;
}

static void status(const char* text) {
    if (s_status_cb) {
        s_status_cb(text);
    }
}

static bool ensure_wifi(void) {
    if (!ensure_handlers()) { return false; }
    if (s_wifi_ready_cb && !s_wifi_ready_cb()) {
        status("WiFi启动失败");
        return false;
    }
    return true;
}

static void record_conn_info(int rssi, uint8_t reason) {
    memset(&s_sta_conn_info, 0, sizeof(s_sta_conn_info));
    if (s_sta_is_connecting) {
        s_sta_conn_info.sta_max_conn_retry_set = true;
        s_sta_conn_info.sta_max_conn_retry = WIFI_CONN_MAX_RETRY;
    } else {
        s_sta_conn_info.sta_conn_rssi_set = true;
        s_sta_conn_info.sta_conn_rssi = (int8_t)rssi;
        s_sta_conn_info.sta_conn_end_reason_set = true;
        s_sta_conn_info.sta_conn_end_reason = reason;
    }
}

static void wifi_connect(void) {
    if (!ensure_wifi()) {
        return;
    }
    s_wifi_retry = 0;
    s_sta_is_connecting = true;
    record_conn_info(-128, 255);
    esp_wifi_connect();
    schedule_wifi_retry();
}

static bool wifi_connect_saved(void) {
    /* Called only after a handset explicitly requests current Wi-Fi status. */
    if (!ensure_wifi()) { return false; }
    wifi_ap_record_t ap;
    memset(&ap, 0, sizeof(ap));
    if (esp_wifi_sta_get_ap_info(&ap) == ESP_OK) {
        return true;
    }
    wifi_config_t saved;
    memset(&saved, 0, sizeof(saved));
    if (esp_wifi_get_config(WIFI_IF_STA, &saved) != ESP_OK || saved.sta.ssid[0] == 0) {
        BLUFI_INFO("no saved WiFi credentials");
        return false;
    }
    s_sta_config = saved;
    BLUFI_INFO("connect saved WiFi SSID=%s", (const char*)saved.sta.ssid);
    wifi_connect();
    return true;
}

static bool read_sta_ip(esp_netif_ip_info_t* out) {
    esp_netif_t* nif = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
    if (!nif || esp_netif_get_ip_info(nif, out) != ESP_OK || out->ip.addr == 0) {
        return false;
    }
    return true;
}

static void send_ip_custom(const esp_netif_ip_info_t* ip) {
    char msg[48];
    snprintf(msg, sizeof(msg), "OK IP=" IPSTR, IP2STR(&ip->ip));
    esp_blufi_send_custom_data((uint8_t*)msg, (int)strlen(msg));
}

/** 按网卡真实状态上报，避免内部标志停在「连接中」时小程序一直看到状态 2。 */
static void report_wifi_status(void) {
    if (!s_ble_connected) {
        return;
    }
    wifi_mode_t mode = WIFI_MODE_STA;
    esp_wifi_get_mode(&mode);

    wifi_ap_record_t ap;
    memset(&ap, 0, sizeof(ap));
    bool linked = esp_wifi_sta_get_ap_info(&ap) == ESP_OK;
    esp_netif_ip_info_t ip;
    memset(&ip, 0, sizeof(ip));
    bool has_ip = read_sta_ip(&ip);

    if (linked) {
        s_sta_connected = true;
        s_sta_is_connecting = false;
        memcpy(s_sta_bssid, ap.bssid, 6);
        memcpy(s_sta_ssid, ap.ssid, sizeof(s_sta_ssid));
        s_sta_ssid_len = (int)strnlen((char*)ap.ssid, sizeof(s_sta_ssid));
    }
    s_sta_connected = linked;
    s_sta_got_ip = has_ip;
    if (has_ip) {
        s_sta_got_ip = true;
        s_sta_connected = true;
        s_sta_is_connecting = false;
    }

    BLUFI_INFO(
        "wifi report linked=%d has_ip=%d conn_flag=%d connecting=%d ip=" IPSTR,
        (int)linked, (int)has_ip, (int)s_sta_connected, (int)s_sta_is_connecting, IP2STR(&ip.ip)
    );

    if (s_sta_connected) {
        esp_blufi_extra_info_t info;
        char ip_text[16];
        memset(&info, 0, sizeof(info));
        memset(ip_text, 0, sizeof(ip_text));
        memcpy(info.sta_bssid, s_sta_bssid, 6);
        info.sta_bssid_set = true;
        info.sta_ssid = s_sta_ssid;
        info.sta_ssid_len = s_sta_ssid_len;
        /* 标准状态包没有 IP 字段。把地址放进 sta_passwd，小程序从同一包取出。 */
        if (has_ip) {
            snprintf(ip_text, sizeof(ip_text), IPSTR, IP2STR(&ip.ip));
            info.sta_passwd = (uint8_t*)ip_text;
            info.sta_passwd_len = (int)strlen(ip_text);
        }
        esp_blufi_send_wifi_conn_report(
            mode, has_ip ? ESP_BLUFI_STA_CONN_SUCCESS : ESP_BLUFI_STA_NO_IP, 0, &info
        );
        if (has_ip) {
            send_ip_custom(&ip);
        }
    } else if (s_sta_is_connecting) {
        esp_blufi_send_wifi_conn_report(mode, ESP_BLUFI_STA_CONNECTING, 0, &s_sta_conn_info);
    } else {
        esp_blufi_send_wifi_conn_report(mode, ESP_BLUFI_STA_CONN_FAIL, 0, &s_sta_conn_info);
    }
}

static void process_wifi(esp_event_base_t base, int32_t id, void* data) {
    if (!s_active) {
        return;
    }
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_CONNECTED) {
        wifi_event_sta_connected_t* event = (wifi_event_sta_connected_t*)data;
        memcpy(s_sta_bssid, event->bssid, 6);
        s_sta_ssid_len = event->ssid_len > sizeof(s_sta_ssid) ? sizeof(s_sta_ssid) : event->ssid_len;
        memset(s_sta_ssid, 0, sizeof(s_sta_ssid));
        memcpy(s_sta_ssid, event->ssid, s_sta_ssid_len);
        s_sta_connected = true;
        s_sta_is_connecting = false;
        s_wifi_retry = 0;
        s_wifi_retry_due_us = 0;
        status("已连路由器");
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        wifi_event_sta_disconnected_t* event = (wifi_event_sta_disconnected_t*)data;
        s_sta_connected = false;
        s_sta_got_ip = false;
        memset(s_sta_ssid, 0, sizeof(s_sta_ssid));
        memset(s_sta_bssid, 0, sizeof(s_sta_bssid));
        s_sta_ssid_len = 0;
        if (s_sta_is_connecting) {
            record_conn_info(event->rssi, event->reason);
            schedule_wifi_retry();
            status("重试连接中");
        } else {
            s_sta_is_connecting = false;
            record_conn_info(event->rssi, event->reason);
            report_wifi_status();
            status("连路由器失败");
        }
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_SCAN_DONE) {
        uint16_t ap_count = BLUFI_SCAN_MAX_APS;
        wifi_ap_record_t* ap_list = heap_caps_malloc(
            BLUFI_SCAN_MAX_APS * sizeof(*ap_list), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        esp_blufi_ap_record_t* blufi_list = heap_caps_calloc(
            BLUFI_SCAN_MAX_APS, sizeof(*blufi_list), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (!ap_list || !blufi_list) {
            esp_wifi_clear_ap_list();
            free(ap_list);
            free(blufi_list);
            esp_blufi_send_error_info(ESP_BLUFI_WIFI_SCAN_FAIL);
            status("扫描内存不足");
            return;
        }
        esp_err_t result = esp_wifi_scan_get_ap_records(&ap_count, ap_list);
        /* Also release records omitted by the bounded result limit. */
        esp_wifi_clear_ap_list();
        if (result == ESP_OK) {
            for (uint16_t i = 0; i < ap_count; i++) {
                blufi_list[i].rssi = ap_list[i].rssi;
                memcpy(blufi_list[i].ssid, ap_list[i].ssid, sizeof(ap_list[i].ssid));
            }
            if (s_ble_connected) {
                result = esp_blufi_send_wifi_list(ap_count, blufi_list);
            }
        }
        free(ap_list);
        free(blufi_list);
        if (result != ESP_OK) {
            esp_blufi_send_error_info(ESP_BLUFI_WIFI_SCAN_FAIL);
            status("发送WiFi列表失败");
        } else {
            status(ap_count ? "已发送WiFi列表" : "未扫到热点");
        }
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        ip_event_got_ip_t* ev = (ip_event_got_ip_t*)data;
        s_sta_got_ip = true;
        s_sta_is_connecting = false;
        report_wifi_status();
        /* 小程序侧友好提示：自定义数据带上 IP */
        char msg[48];
        snprintf(msg, sizeof(msg), "OK IP=" IPSTR, IP2STR(&ev->ip_info.ip));
        if (s_ble_connected) {
            esp_blufi_send_custom_data((uint8_t*)msg, (int)strlen(msg));
        }
        s_success = true;
        status("配网成功");
        BLUFI_INFO("got ip " IPSTR " report sent", IP2STR(&ev->ip_info.ip));
    }
}

static void process_event(esp_blufi_cb_event_t event, esp_blufi_cb_param_t* param) {
    switch (event) {
        case ESP_BLUFI_EVENT_INIT_FINISH:
            BLUFI_INFO("init finish, start adv");
            esp_blufi_adv_start();
            status("等待手机连接");
            break;
        case ESP_BLUFI_EVENT_DEINIT_FINISH:
            BLUFI_INFO("deinit finish");
            break;
        case ESP_BLUFI_EVENT_BLE_CONNECT:
            s_ble_connected = true;
            esp_blufi_adv_stop();
            status("手机已连接");
            break;
        case ESP_BLUFI_EVENT_BLE_DISCONNECT:
            s_ble_connected = false;
            if (s_active) {
                esp_blufi_adv_start();
                status("手机已断开");
            }
            break;
        case ESP_BLUFI_EVENT_SET_WIFI_OPMODE:
            if (!ensure_wifi()) {
                break;
            }
            esp_wifi_set_mode(param->wifi_mode.op_mode);
            status("已设WiFi模式");
            break;
        case ESP_BLUFI_EVENT_REQ_CONNECT_TO_AP:
            status("正在连路由器");
            if (!ensure_wifi()) {
                break;
            }
            esp_wifi_disconnect();
            wifi_connect();
            break;
        case ESP_BLUFI_EVENT_REQ_DISCONNECT_FROM_AP:
            s_sta_is_connecting = false;
            s_wifi_retry_due_us = 0;
            if (ensure_wifi()) {
                esp_wifi_disconnect();
            }
            break;
        case ESP_BLUFI_EVENT_REPORT_ERROR:
            esp_blufi_send_error_info(param->report_error.state);
            break;
        case ESP_BLUFI_EVENT_GET_WIFI_STATUS:
            if (!s_sta_connected && !s_sta_is_connecting && wifi_connect_saved()) {
                status("连接已保存WiFi");
            }
            report_wifi_status();
            /* 已有 IP 时补发自定义数据，方便小程序检测并进入书单 */
            if (s_sta_got_ip && s_ble_connected) {
                esp_netif_ip_info_t ip_info;
                esp_netif_t* nif = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
                if (nif && esp_netif_get_ip_info(nif, &ip_info) == ESP_OK) {
                    char msg[48];
                    snprintf(msg, sizeof(msg), "OK IP=" IPSTR, IP2STR(&ip_info.ip));
                    esp_blufi_send_custom_data((uint8_t*)msg, (int)strlen(msg));
                }
            }
            break;
        case ESP_BLUFI_EVENT_RECV_SLAVE_DISCONNECT_BLE:
            esp_blufi_disconnect();
            break;
        case ESP_BLUFI_EVENT_RECV_STA_BSSID:
            if (!ensure_wifi()) {
                break;
            }
            memcpy(s_sta_config.sta.bssid, param->sta_bssid.bssid, 6);
            s_sta_config.sta.bssid_set = 1;
            esp_wifi_set_config(WIFI_IF_STA, &s_sta_config);
            break;
        case ESP_BLUFI_EVENT_RECV_STA_SSID:
            if (param->sta_ssid.ssid_len > sizeof(s_sta_config.sta.ssid)) {
                esp_blufi_send_error_info(ESP_BLUFI_DATA_FORMAT_ERROR);
                break;
            }
            if (!ensure_wifi()) {
                break;
            }
            s_sta_config.sta.bssid_set = false;
            memset(s_sta_config.sta.ssid, 0, sizeof(s_sta_config.sta.ssid));
            memcpy(s_sta_config.sta.ssid, param->sta_ssid.ssid, param->sta_ssid.ssid_len);
            if (param->sta_ssid.ssid_len < sizeof(s_sta_config.sta.ssid)) {
                s_sta_config.sta.ssid[param->sta_ssid.ssid_len] = '\0';
            }
            esp_wifi_set_config(WIFI_IF_STA, &s_sta_config);
            status("收到SSID");
            break;
        case ESP_BLUFI_EVENT_RECV_STA_PASSWD:
            if (param->sta_passwd.passwd_len > sizeof(s_sta_config.sta.password)) {
                esp_blufi_send_error_info(ESP_BLUFI_DATA_FORMAT_ERROR);
                break;
            }
            if (!ensure_wifi()) {
                break;
            }
            memcpy(s_sta_config.sta.password, param->sta_passwd.passwd, param->sta_passwd.passwd_len);
            if (param->sta_passwd.passwd_len < sizeof(s_sta_config.sta.password)) {
                s_sta_config.sta.password[param->sta_passwd.passwd_len] = '\0';
            }
            s_sta_config.sta.threshold.authmode = WIFI_SCAN_AUTH_THRESHOLD;
            esp_wifi_set_config(WIFI_IF_STA, &s_sta_config);
            status("收到WiFi密码");
            break;
        case ESP_BLUFI_EVENT_GET_WIFI_LIST: {
            wifi_scan_config_t scan = {
                .ssid = NULL,
                .bssid = NULL,
                .channel = 0,
                .show_hidden = false,
            };
            status("扫描WiFi中");
            if (!ensure_wifi() || esp_wifi_scan_start(&scan, false) != ESP_OK) {
                esp_blufi_send_error_info(ESP_BLUFI_WIFI_SCAN_FAIL);
            }
            break;
        }
        case ESP_BLUFI_EVENT_RECV_CUSTOM_DATA:
            BLUFI_INFO("custom data len=%u", (unsigned)param->custom_data.data_len);
            break;
        default:
            break;
    }
}

/* SDK callbacks only copy bounded data. Wi-Fi and application state belong to radio. */
static void on_wifi(void* arg, esp_event_base_t base, int32_t id, void* data) {
    (void)arg;
    if (!accepting()) { return; }
    blufi_work_t work = {.kind = base == IP_EVENT ? 2 : 1, .id = id};
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_CONNECTED) {
        work.wifi.connected = *(wifi_event_sta_connected_t*)data;
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        work.wifi.disconnected = *(wifi_event_sta_disconnected_t*)data;
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        work.wifi.ip = *(ip_event_got_ip_t*)data;
    } else if (!(base == WIFI_EVENT && id == WIFI_EVENT_SCAN_DONE)) {
        return;
    }
    post_work(&work);
}

static void event_callback(esp_blufi_cb_event_t event, esp_blufi_cb_param_t* param) {
    if (event == ESP_BLUFI_EVENT_INIT_FINISH) {
        net_blufi_host_profile_event(true, param->init_finish.state == ESP_BLUFI_INIT_OK);
    } else if (event == ESP_BLUFI_EVENT_DEINIT_FINISH) {
        net_blufi_host_profile_event(false, true);
    }
    if (!accepting()) { return; }
    /* Security must be ready before the peer can send its next protocol packet. */
    if (event == ESP_BLUFI_EVENT_BLE_CONNECT && blufi_security_init() != ESP_OK) {
        __atomic_store_n(&s_overflow, true, __ATOMIC_RELEASE);
        if (s_wake_cb) { s_wake_cb(); }
        return;
    }
    if (event == ESP_BLUFI_EVENT_BLE_DISCONNECT) { blufi_security_deinit(); }
    blufi_work_t work = {.kind = 0, .id = event};
    if (param) { work.param = *param; }
    if (event == ESP_BLUFI_EVENT_RECV_STA_SSID) {
        if (param->sta_ssid.ssid_len > 32) {
            work.id = ESP_BLUFI_EVENT_REPORT_ERROR;
            work.param.report_error.state = ESP_BLUFI_DATA_FORMAT_ERROR;
        } else {
            memcpy(work.bytes, param->sta_ssid.ssid, param->sta_ssid.ssid_len);
        }
    } else if (event == ESP_BLUFI_EVENT_RECV_STA_PASSWD) {
        if (param->sta_passwd.passwd_len > sizeof(work.bytes)) {
            work.id = ESP_BLUFI_EVENT_REPORT_ERROR;
            work.param.report_error.state = ESP_BLUFI_DATA_FORMAT_ERROR;
        } else {
            memcpy(work.bytes, param->sta_passwd.passwd, param->sta_passwd.passwd_len);
        }
    }
    post_work(&work);
}

void net_blufi_set_wake_cb(net_blufi_wake_fn cb) { s_wake_cb = cb; }

static bool process_overflow(void) {
    if (!__atomic_exchange_n(&s_overflow, false, __ATOMIC_ACQ_REL)) { return false; }
    net_blufi_stop();
    status("配网事件过载，请重试");
    return true;
}

void net_blufi_process(void) {
    if (s_active && !net_blufi_host_healthy()) {
        net_blufi_stop();
        status("蓝牙协议异常，请重试");
        return;
    }
    if (process_overflow()) { return; }
    blufi_work_t work;
    /* A continuously replenished peer queue must not starve cancellation/control requests. */
    for (unsigned processed = 0; processed < BLUFI_EVENT_QUEUE_LENGTH; processed++) {
        if (!s_active || process_overflow()) { return; }
        if (!s_work || xQueueReceive(s_work, &work, 0) != pdTRUE) { break; }
        if (work.generation != __atomic_load_n(&s_generation, __ATOMIC_ACQUIRE)) { continue; }
        if (work.kind == 0) {
            if (work.id == ESP_BLUFI_EVENT_RECV_STA_SSID) {
                work.param.sta_ssid.ssid = work.bytes;
            } else if (work.id == ESP_BLUFI_EVENT_RECV_STA_PASSWD) {
                work.param.sta_passwd.passwd = work.bytes;
            }
            process_event((esp_blufi_cb_event_t)work.id, &work.param);
        } else {
            process_wifi(work.kind == 2 ? IP_EVENT : WIFI_EVENT, work.id, &work.wifi);
        }
    }
    if (!s_active || process_overflow()) { return; }
    if (s_wifi_retry_due_us && esp_timer_get_time() >= s_wifi_retry_due_us) {
        s_wifi_retry_due_us = 0;
        process_retry();
    }
    if (s_work && uxQueueMessagesWaiting(s_work) && s_wake_cb) { s_wake_cb(); }
}

static esp_blufi_callbacks_t s_callbacks = {
    .event_cb = event_callback,
    .negotiate_data_handler = blufi_dh_negotiate_data_handler,
    .encrypt_func = blufi_aes_encrypt,
    .decrypt_func = blufi_aes_decrypt,
    .checksum_func = blufi_crc_checksum,
};

void net_blufi_set_status_cb(net_blufi_status_fn cb) {
    s_status_cb = cb;
}

void net_blufi_set_wifi_ready_cb(net_blufi_wifi_ready_fn cb) {
    s_wifi_ready_cb = cb;
}

bool net_blufi_active(void) {
    return s_active;
}

bool net_blufi_start(const char* device_name) {
    if (s_active) {
        return true;
    }
    if (!s_work) {
        s_work_storage = heap_caps_malloc(BLUFI_EVENT_QUEUE_LENGTH * sizeof(blufi_work_t),
                                         MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (!s_work_storage) { status("配网队列内存不足"); return false; }
        s_work = xQueueCreateStatic(BLUFI_EVENT_QUEUE_LENGTH, sizeof(blufi_work_t),
                                   s_work_storage, &s_work_control);
        if (!s_work) { free(s_work_storage); s_work_storage = NULL; return false; }
    }
    xQueueReset(s_work);
    __atomic_add_fetch(&s_generation, 1, __ATOMIC_ACQ_REL);
    __atomic_store_n(&s_overflow, false, __ATOMIC_RELEASE);
    blufi_security_prepare();
    __atomic_store_n(&s_accepting, true, __ATOMIC_RELEASE);
    memset(&s_sta_config, 0, sizeof(s_sta_config));
    s_success = false;
    s_ble_connected = false;
    s_sta_connected = false;
    s_sta_got_ip = false;
    s_sta_is_connecting = false;
    s_wifi_retry = 0;
    s_wifi_retry_due_us = 0;
    record_conn_info(-128, 255);

    net_blufi_set_device_name(device_name);
    status("启动中");

    esp_err_t err = net_blufi_host_and_cb_init(&s_callbacks);
    if (err != ESP_OK) {
        BLUFI_ERROR("host init %s", esp_err_to_name(err));
        __atomic_store_n(&s_accepting, false, __ATOMIC_RELEASE);
        blufi_security_deinit();
        xQueueReset(s_work);
        status("BluFi启动失败");
        return false;
    }

    s_active = true;
    net_blufi_process();
    BLUFI_INFO("BluFi started name=%s ver=%04x", device_name ? device_name : "", esp_blufi_get_version());
    return s_active;
}

bool net_blufi_connect_saved(void) {
    if (!s_active || s_sta_connected || s_sta_is_connecting) {
        return s_sta_connected || s_sta_is_connecting;
    }
    return wifi_connect_saved();
}

void net_blufi_stop(void) {
    if (!s_active) {
        return;
    }
    __atomic_store_n(&s_accepting, false, __ATOMIC_RELEASE);
    s_active = false;
    __atomic_add_fetch(&s_generation, 1, __ATOMIC_ACQ_REL);
    s_wifi_retry_due_us = 0;
    s_ble_connected = false;
    s_sta_is_connecting = false;
    esp_wifi_scan_stop();
    esp_wifi_clear_ap_list();
    esp_err_t result = net_blufi_host_deinit();
    /* No SDK callback can retain the context after successful host/BTC shutdown. */
    if (result == ESP_OK) { blufi_security_deinit(); }
    if (s_work) { xQueueReset(s_work); }
    if (result != ESP_OK) {
        status("蓝牙停止超时，请重启");
    } else {
        status(s_success ? "配网成功" : "已取消");
    }
    BLUFI_INFO("BluFi stopped");
}

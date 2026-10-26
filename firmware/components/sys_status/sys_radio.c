/**
 * @file sys_radio.c
 * @brief Wi-Fi STA、NimBLE 广播开关，以及 BluFi 蓝牙配网（微信小程序 / EspBlufi）。
 *        ESP32-S3 只有 BLE，没有经典蓝牙。
 */
#include "sys_radio.h"

#include <stdio.h>
#include <string.h>
#include <sys/stat.h>

#include <esp_heap_caps.h>
#include <esp_event.h>
#include <esp_log.h>
#include <esp_mac.h>
#include <esp_netif.h>
#include <esp_wifi.h>
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
#include <freertos/queue.h>
#include <freertos/event_groups.h>
#include <freertos/task.h>
#include <nvs_flash.h>
#include <sdkconfig.h>

#include "sdcard_fs.h"
#include "font_render.h"
#include "net_http.h"
#include "net_blufi.h"

#if CONFIG_BT_NIMBLE_ENABLED
#include "esp_bt.h"
#include <sys/queue.h>
#include "host/ble_hs.h"
#include "host/ble_hs_stop.h"
#include "host/util/util.h"
#include "nimble/nimble_port.h"
#include "nimble/nimble_port_freertos.h"
#include "services/gap/ble_svc_gap.h"
#endif

static const char* TAG = "sys_radio";

static bool s_wifi_pref;
static bool s_bt_pref;
static bool s_wifi_up;
static bool s_bt_up;
static bool s_suspended;
static bool s_net_ready;
static bool s_wifi_inited;
static uint8_t s_wifi_retry_count;
static bool s_prov_active;
static bool s_prov_starting; /* start BluFi 过程中，避免 STA_START 抢连空配置 */

/* 冷启动握住「当时能拿到的最大连续 DMA」；开书 / 启配网前释放。 */
#define BLUFI_HOLD_TARGET (120 * 1024)
#define BLUFI_HOLD_MIN (64 * 1024)
/* Bound abandoned provisioning sessions, independently of UI/button activity. */
#define BLUFI_SESSION_TIMEOUT_US (180LL * 1000000)
static void* s_blufi_hold;
static size_t s_blufi_hold_bytes;
static char s_wifi_text[24] = "关";
static char s_bt_text[24] = "关";
/* BLUFI_ + 12 位 MAC 十六进制，便于小程序按名无感匹配 */
static char s_prov_name[24] = "BLUFI_------------";
static char s_prov_status[64] = "未开始";
static uint32_t s_prov_seq;
static char s_saver_dir[64];
static int s_saver_min = 60;

/* 按键任务的栈在 PSRAM。Wi-Fi / 蓝牙初始化会关 cache，此时不能跑在片外栈上，否则会复位。 */
static TaskHandle_t s_worker;
/* Queue and internal stack are retained; no allocation at radio-mode transitions. */
enum { RADIO_QUEUE_LEN = 24, RADIO_RESULTS = 32,
       CMD_SLEEP = 7, CMD_SUSPEND = 8, CMD_RESUME = 9, CMD_SAVER = 10,
       MSG_WIFI = 100, MSG_BLUFI = 101 };
typedef struct {
    int kind;
    uint32_t request_id;
    int32_t event_id;
    bool ip_event;
    uint8_t reason;
    esp_netif_ip_info_t ip;
    char dir[64];
    int minutes;
    bool dir_set;
} radio_message_t;
typedef struct { uint32_t id; bool completed; bool ok; } radio_result_t;
static QueueHandle_t s_commands;
static StaticQueue_t s_queue_control;
static uint8_t s_queue_storage[RADIO_QUEUE_LEN * sizeof(radio_message_t)];
static StaticTask_t s_worker_control;
static StackType_t s_worker_stack[8192 / sizeof(StackType_t)];
static portMUX_TYPE s_state_lock = portMUX_INITIALIZER_UNLOCKED;
static radio_result_t s_results[RADIO_RESULTS];
static uint32_t s_next_id;
static sys_radio_snapshot_t s_snapshot;
static bool s_busy;
static bool s_event_overflow;
static bool s_initialized;
static bool s_http_stop_pending;
static bool s_resume_requested;
static uint32_t s_cancel_suspend_through;
static int64_t s_pairing_until_us;
static int64_t s_prov_deadline_us;
static char s_saved_saver_dir[64];
static int s_saved_saver_min = 60;
static bool s_bt_fault;

static bool wifi_start(void);
static bool wifi_stop_full(void);
static bool wifi_sleep(void);
static bool bt_start(void);
static void bt_stop(void);
static bool prov_start(void);
static void prov_stop(void);
static void ensure_transfer(void);
static void reclaim_for_radio(void);
static void ensure_blufi_callbacks(void);
static bool run_radio(int kind);
static bool submit_message(radio_message_t* message, uint32_t* request_id);
static void publish_state(void);
static void radio_worker(void* arg);
static void load_pref(void);
static void fill_prov_name(void);
static void save_pref(void);
static void handle_wifi(const radio_message_t* message);
static bool wifi_apply_ip_text(void);
static void worker_wake(void) {
    if (s_commands) {
        radio_message_t message = {.kind = MSG_BLUFI};
        (void)xQueueSend(s_commands, &message, 0); /* 100ms owner poll is the fallback. */
    }
}

static void prov_set_status(const char* text) {
    snprintf(s_prov_status, sizeof(s_prov_status), "%s", text ? text : "");
    s_prov_seq++;
}

static void reclaim_for_radio(void) {
    ESP_LOGI(
        TAG, "reclaim internal=%uKB largest=%uKB",
        (unsigned)(heap_caps_get_free_size(MALLOC_CAP_INTERNAL) / 1024),
        (unsigned)(heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL) / 1024)
    );
}

void sys_radio_blufi_hold_release(void) {
    if (!s_blufi_hold) {
        return;
    }
    heap_caps_free(s_blufi_hold);
    s_blufi_hold = NULL;
    s_blufi_hold_bytes = 0;
    ESP_LOGI(
        TAG, "blufi hold released internal=%uKB largest=%uKB dma_largest=%uKB",
        (unsigned)(heap_caps_get_free_size(MALLOC_CAP_INTERNAL) / 1024),
        (unsigned)(heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL) / 1024),
        (unsigned)(heap_caps_get_largest_free_block(MALLOC_CAP_DMA) / 1024)
    );
}

void sys_radio_blufi_hold_acquire(void) {
    if (s_blufi_hold) {
        return;
    }
    /*
     * 本机冷启动最大连续 DMA 常只有 ~92KB，固定申请 120KB 会失败。
     * 改为：在 [MIN, TARGET] 内按 largest 能拿多少拿多少，留给 Controller。
     */
    size_t largest = heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA);
    if (largest < 1024) {
        largest = heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL);
    }
    size_t want = BLUFI_HOLD_TARGET;
    if (largest > 4096 && want + 4096 > largest) {
        want = largest - 4096;
    }
    if (want < BLUFI_HOLD_MIN) {
        ESP_LOGW(
            TAG, "blufi hold skip (largest=%uKB < min %uKB)", (unsigned)(largest / 1024),
            (unsigned)(BLUFI_HOLD_MIN / 1024)
        );
        return;
    }
    s_blufi_hold = heap_caps_malloc(want, MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA);
    if (!s_blufi_hold) {
        s_blufi_hold = heap_caps_malloc(want, MALLOC_CAP_INTERNAL);
    }
    if (s_blufi_hold) {
        s_blufi_hold_bytes = want;
        ESP_LOGI(TAG, "blufi hold acquired %uKB (largest was %uKB)", (unsigned)(want / 1024),
                 (unsigned)(largest / 1024));
    } else {
        s_blufi_hold_bytes = 0;
        ESP_LOGW(
            TAG, "blufi hold acquire fail want=%uKB largest=%uKB dma=%uKB", (unsigned)(want / 1024),
            (unsigned)(heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL) / 1024),
            (unsigned)(heap_caps_get_largest_free_block(MALLOC_CAP_DMA) / 1024)
        );
    }
}

/** 配网专用：卸 FreeType + 字形缓存，尽量凑出连续内部块给 NimBLE。 */
static void reclaim_for_blufi(void) {
    font_render_park_for_radio();
    reclaim_for_radio();
}

static void ensure_transfer(void) {
    if (!s_wifi_up) {
        return;
    }
    /* BLE must be fully gone before HTTP creates its task/buffers. */
    if (s_prov_active || net_blufi_active() || !net_blufi_resources_released() ||
        s_http_stop_pending || net_http_stopping()) {
        return;
    }
    if (net_http_running()) {
        return;
    }
    wifi_ap_record_t ap;
    if (s_suspended || esp_wifi_sta_get_ap_info(&ap) != ESP_OK || !wifi_apply_ip_text()) return;
    reclaim_for_radio();
    net_http_start();
    if (!net_http_running()) {
        ESP_LOGW(TAG, "http still down after reclaim");
    }
}

static void cfg_path(char* out, size_t n) {
    snprintf(out, n, "%s/sdr", sdcard_fs_mount_point());
    mkdir(out, 0775);
    snprintf(out, n, "%s/sdr/system.cfg", sdcard_fs_mount_point());
}

static void save_pref(void) {
    if (!sdcard_fs_is_mounted()) {
        return;
    }
    char path[128];
    cfg_path(path, sizeof(path));
    FILE* f = fopen(path, "w");
    if (!f) {
        return;
    }
    fprintf(
        f, "wifi=%d\nbt=%d\nsaver_min=%d\nsaver_dir=%s\n", s_wifi_pref ? 1 : 0, s_bt_pref ? 1 : 0,
        s_saver_min > 0 ? s_saver_min : 60, s_saver_dir
    );
    fclose(f);
}

static void load_pref(void) {
    s_wifi_pref = false;
    s_bt_pref = false;
    s_saver_dir[0] = 0;
    s_saver_min = 60;
    if (!sdcard_fs_is_mounted()) {
        return;
    }
    char path[128];
    cfg_path(path, sizeof(path));
    FILE* f = fopen(path, "r");
    if (!f) {
        return;
    }
    char line[160];
    while (fgets(line, sizeof(line), f)) {
        int v = 0;
        if (sscanf(line, "wifi=%d", &v) == 1) {
            s_wifi_pref = v != 0;
        } else if (sscanf(line, "bt=%d", &v) == 1) {
            s_bt_pref = v != 0;
        } else if (sscanf(line, "saver_min=%d", &v) == 1 && v > 0 && v <= 24 * 60) {
            s_saver_min = v;
        } else if (strncmp(line, "saver_dir=", 10) == 0) {
            char* p = line + 10;
            size_t n = strcspn(p, "\r\n");
            if (n >= sizeof(s_saver_dir)) {
                n = sizeof(s_saver_dir) - 1;
            }
            memcpy(s_saver_dir, p, n);
            s_saver_dir[n] = 0;
        }
    }
    fclose(f);
}

static bool ensure_nvs(void) {
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        nvs_flash_erase();
        err = nvs_flash_init();
    }
    return err == ESP_OK;
}

static bool ensure_net(void) {
    if (s_net_ready) {
        return true;
    }
    if (esp_netif_init() != ESP_OK) {
        return false;
    }
    /* 默认事件环可能已由别处创建 */
    esp_err_t err = esp_event_loop_create_default();
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
        return false;
    }
    if (!esp_netif_get_handle_from_ifkey("WIFI_STA_DEF")) {
        esp_netif_create_default_wifi_sta();
    }
    s_net_ready = true;
    return true;
}

static void fill_prov_name(void) {
    uint8_t mac[6] = {0};
    /* Wi-Fi 可能已卸掉腾 RAM，优先用 eFuse MAC */
    if (esp_read_mac(mac, ESP_MAC_WIFI_STA) != ESP_OK) {
        esp_wifi_get_mac(WIFI_IF_STA, mac);
    }
    /* 完整 STA MAC 写入广播名，小程序可按名识别并自动连接 */
    snprintf(
        s_prov_name, sizeof(s_prov_name), "BLUFI_%02X%02X%02X%02X%02X%02X", mac[0], mac[1], mac[2],
        mac[3], mac[4], mac[5]
    );
}

void sys_radio_refresh_prov_name(void) {
    /* The eFuse-derived name is immutable and prepared by sys_radio_init. */
    sys_radio_init();
}

static void on_blufi_status(const char* text) {
    prov_set_status(text);
}

/* Default event-loop callbacks never stop HTTP, write SD or initialize radio. */
static void on_wifi(void* arg, esp_event_base_t base, int32_t id, void* data) {
    (void)arg;
    radio_message_t message = {.kind = MSG_WIFI, .event_id = id, .ip_event = base == IP_EVENT};
    if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP && data) {
        message.ip = ((ip_event_got_ip_t*)data)->ip_info;
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED && data) {
        message.reason = ((wifi_event_sta_disconnected_t*)data)->reason;
    }
    if (!s_commands || xQueueSend(s_commands, &message, 0) != pdTRUE) {
        __atomic_store_n(&s_event_overflow, true, __ATOMIC_RELEASE);
    }
    worker_wake();
}

static void handle_wifi(const radio_message_t* message) {
    int32_t id = message->event_id;
    if (!message->ip_event && id == WIFI_EVENT_STA_START) {
        if (s_wifi_up && !s_prov_active && !s_prov_starting) esp_wifi_connect();
    } else if (!message->ip_event && id == WIFI_EVENT_STA_DISCONNECTED) {
        /* Intentional stop does not reconnect: worker clears s_wifi_up first. */
        if (!net_http_stop()) s_http_stop_pending = true;
        if (!s_prov_active && !s_prov_starting && s_wifi_pref && s_wifi_up && s_wifi_retry_count < 5) {
            s_wifi_retry_count++;
            snprintf(s_wifi_text, sizeof(s_wifi_text), "重连%u/5", (unsigned)s_wifi_retry_count);
            esp_wifi_connect();
        } else if (!s_prov_active && !s_prov_starting && s_wifi_up) {
            snprintf(s_wifi_text, sizeof(s_wifi_text), "未连接");
        }
    } else if (message->ip_event && id == IP_EVENT_STA_GOT_IP && s_wifi_up) {
        /* Re-read current IP rather than acting on an event queued before stop/restart. */
        if (!wifi_apply_ip_text()) return;
        s_wifi_pref = true;
        s_wifi_retry_count = 0;
        save_pref();
        if (s_prov_active) prov_set_status("配网成功");
        else ensure_transfer();
    }
}

static bool wifi_ensure_inited(void) {
    if (s_wifi_inited) {
        return true;
    }
    reclaim_for_radio();
    if (!ensure_nvs() || !ensure_net()) {
        return false;
    }
    static bool s_handlers;
    if (!s_handlers) {
        esp_err_t a = esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, on_wifi, NULL);
        esp_err_t b = esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, on_wifi, NULL);
        if (a != ESP_OK || b != ESP_OK) {
            if (a == ESP_OK) esp_event_handler_unregister(WIFI_EVENT, ESP_EVENT_ANY_ID, on_wifi);
            if (b == ESP_OK) esp_event_handler_unregister(IP_EVENT, IP_EVENT_STA_GOT_IP, on_wifi);
            return false;
        }
        ensure_blufi_callbacks();
        s_handlers = true;
    }
    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    esp_err_t err = esp_wifi_init(&cfg);
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
        unsigned kb = (unsigned)(heap_caps_get_free_size(MALLOC_CAP_INTERNAL) / 1024);
        ESP_LOGW(TAG, "wifi init fail %s internal=%uKB largest=%uKB", esp_err_to_name(err), kb,
                 (unsigned)(heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL) / 1024));
        return false;
    }
    err = esp_wifi_set_storage(WIFI_STORAGE_FLASH);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "wifi storage flash failed: %s", esp_err_to_name(err));
        esp_wifi_deinit();
        return false;
    }
    esp_wifi_set_mode(WIFI_MODE_STA);
    esp_wifi_set_ps(WIFI_PS_MIN_MODEM);
    s_wifi_inited = true;
    return true;
}

/** BluFi 扫网/连 AP 时再挂 Wi-Fi，避免和 BLE 控制器抢启动瞬间的内部 RAM。 */
static bool blufi_wifi_ready(void) {
    if (!wifi_ensure_inited()) {
        return false;
    }
    if (!s_wifi_up) {
        if (esp_wifi_start() != ESP_OK) {
            return false;
        }
        s_wifi_up = true;
    }
    snprintf(s_wifi_text, sizeof(s_wifi_text), "配网中");
    return true;
}

static void ensure_blufi_callbacks(void) {
    static bool s_cbs;
    if (s_cbs) {
        return;
    }
    net_blufi_set_status_cb(on_blufi_status);
    net_blufi_set_wake_cb(worker_wake);
    net_blufi_set_wifi_ready_cb(blufi_wifi_ready);
    s_cbs = true;
}

static bool wifi_apply_ip_text(void) {
    esp_netif_t* netif = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
    esp_netif_ip_info_t ip = {0};
    if (netif && esp_netif_get_ip_info(netif, &ip) == ESP_OK && ip.ip.addr != 0) {
        snprintf(s_wifi_text, sizeof(s_wifi_text), IPSTR, IP2STR(&ip.ip));
        return true;
    }
    return false;
}

static bool wifi_start(void) {
    if (s_wifi_up) {
        if (wifi_apply_ip_text()) {
            ensure_transfer();
        }
        return true;
    }
    if (s_prov_active) {
        snprintf(s_wifi_text, sizeof(s_wifi_text), "配网中");
        return false;
    }
    /* 阅读返回后常见：驱动仍在，只需 start，避免再次 wifi_init 抢内部 RAM */
    if (!s_wifi_inited) {
        if (!wifi_ensure_inited()) {
            unsigned kb = (unsigned)(heap_caps_get_free_size(MALLOC_CAP_INTERNAL) / 1024);
            snprintf(s_wifi_text, sizeof(s_wifi_text), "不足%uK", kb);
            return false;
        }
    }
    wifi_config_t saved = {0};
    if (esp_wifi_get_config(WIFI_IF_STA, &saved) != ESP_OK || saved.sta.ssid[0] == 0) {
        snprintf(s_wifi_text, sizeof(s_wifi_text), "未配网");
        ESP_LOGW(TAG, "no saved WiFi credentials");
        return false;
    }
    ESP_LOGI(TAG, "connect saved WiFi SSID=%s", (const char*)saved.sta.ssid);
    s_wifi_retry_count = 0;
    if (esp_wifi_start() != ESP_OK) {
        snprintf(s_wifi_text, sizeof(s_wifi_text), "失败");
        return false;
    }
    s_wifi_up = true;
    snprintf(s_wifi_text, sizeof(s_wifi_text), "连接中");
    ESP_LOGI(TAG, "wifi started, waiting for ip (inited_keep=%d)", (int)s_wifi_inited);

    return true; /* DHCP result arrives through the owner queue; never block UI for 8 seconds. */
}

/** 阅读挂起：停 HTTP + stop STA，保留 wifi 驱动，回来只需 start。 */
static bool wifi_sleep(void) {
    if (!net_http_stop()) { s_http_stop_pending = true; return false; }
    if (s_wifi_up) {
        s_wifi_up = false;
        esp_wifi_disconnect();
        esp_wifi_stop();
        ESP_LOGI(TAG, "wifi sleep (driver kept)");
    }
    return true;
}

/** 用户关闭：完全释放 Wi-Fi，并把文案强制置「关」，避免卡在「不足xxK」。 */
static bool wifi_stop_full(void) {
    if (!net_http_stop()) { s_http_stop_pending = true; return false; }
    if (s_prov_active) {
        prov_stop();
        if (!net_blufi_resources_released()) return false;
    }
    s_wifi_up = false;
    if (s_wifi_inited) {
        esp_wifi_stop();
        if (s_wifi_inited) {
            esp_err_t err = esp_wifi_deinit();
            if (err != ESP_OK && err != ESP_ERR_WIFI_NOT_INIT) {
                ESP_LOGW(TAG, "wifi deinit %s", esp_err_to_name(err));
                return false;
            }
        }
    }
    s_wifi_up = false;
    s_wifi_inited = false;
    snprintf(s_wifi_text, sizeof(s_wifi_text), "关");
    ESP_LOGI(TAG, "wifi full stop");
    return true;
}

#if CONFIG_BT_NIMBLE_ENABLED
static uint8_t s_own_addr_type;
enum { BT_READY = BIT0, BT_STOPPED = BIT1, BT_EXITED = BIT2, BT_ERROR = BIT3 };
static StaticEventGroup_t s_bt_lifecycle_storage;
static EventGroupHandle_t s_bt_lifecycle;
static TaskHandle_t s_bt_host;
static bool s_bt_exit;
static bool s_bt_stopping;
static struct ble_hs_stop_listener s_bt_stop_listener;

static int gap_event(struct ble_gap_event* event, void* arg) {
    (void)arg;
    if (!__atomic_load_n(&s_bt_stopping, __ATOMIC_ACQUIRE) &&
        (event->type == BLE_GAP_EVENT_DISCONNECT || event->type == BLE_GAP_EVENT_ADV_COMPLETE)) {
        struct ble_gap_adv_params adv = {0};
        adv.conn_mode = BLE_GAP_CONN_MODE_NON;
        adv.disc_mode = BLE_GAP_DISC_MODE_GEN;
        ble_gap_adv_start(s_own_addr_type, NULL, BLE_HS_FOREVER, &adv, gap_event, NULL);
    }
    return 0;
}

static void ble_advertise(void) {
    struct ble_hs_adv_fields fields;
    memset(&fields, 0, sizeof(fields));
    fields.flags = BLE_HS_ADV_F_DISC_GEN | BLE_HS_ADV_F_BREDR_UNSUP;
    const char* name = ble_svc_gap_device_name();
    fields.name = (uint8_t*)name;
    fields.name_len = strlen(name);
    fields.name_is_complete = 1;
    if (ble_gap_adv_set_fields(&fields) != 0) {
        xEventGroupSetBits(s_bt_lifecycle, BT_ERROR);
        return;
    }

    struct ble_gap_adv_params adv = {0};
    adv.conn_mode = BLE_GAP_CONN_MODE_NON;
    adv.disc_mode = BLE_GAP_DISC_MODE_GEN;
    int rc = ble_gap_adv_start(s_own_addr_type, NULL, BLE_HS_FOREVER, &adv, gap_event, NULL);
    xEventGroupSetBits(s_bt_lifecycle, rc ? BT_ERROR : BT_READY);
}

static void on_sync(void) {
    if (ble_hs_id_infer_auto(0, &s_own_addr_type) != 0) {
        xEventGroupSetBits(s_bt_lifecycle, BT_ERROR);
        return;
    }
    ble_advertise();
}

static void on_reset(int reason) {
    ESP_LOGW(TAG, "ble reset %d", reason);
    xEventGroupSetBits(s_bt_lifecycle, BT_ERROR);
}

static void host_task(void* param) {
    (void)param;
    while (!__atomic_load_n(&s_bt_exit, __ATOMIC_ACQUIRE)) {
        struct ble_npl_event* event = ble_npl_eventq_get(nimble_port_get_dflt_eventq(), pdMS_TO_TICKS(100));
        if (event) ble_npl_event_run(event);
    }
    xEventGroupSetBits(s_bt_lifecycle, BT_EXITED);
    vTaskDelete(NULL);
}

static bool bt_start(void) {
    if (s_bt_up) {
        return true;
    }
    if (s_prov_active) {
        snprintf(s_bt_text, sizeof(s_bt_text), "配网中");
        return false;
    }
    if (s_bt_fault || !net_blufi_resources_released()) {
        snprintf(s_bt_text, sizeof(s_bt_text), "需重启");
        return false;
    }
    if (!ensure_nvs()) {
        snprintf(s_bt_text, sizeof(s_bt_text), "失败");
        return false;
    }
    if (!s_bt_lifecycle) s_bt_lifecycle = xEventGroupCreateStatic(&s_bt_lifecycle_storage);
    xEventGroupClearBits(s_bt_lifecycle, BT_READY | BT_STOPPED | BT_EXITED | BT_ERROR);
    __atomic_store_n(&s_bt_exit, false, __ATOMIC_RELEASE);
    __atomic_store_n(&s_bt_stopping, false, __ATOMIC_RELEASE);
    esp_err_t init_error = nimble_port_init();
    if (init_error != ESP_OK) {
        s_bt_fault = esp_bt_controller_get_status() != ESP_BT_CONTROLLER_STATUS_IDLE;
        unsigned kb = (unsigned)(heap_caps_get_free_size(MALLOC_CAP_INTERNAL) / 1024);
        snprintf(s_bt_text, sizeof(s_bt_text), "%s", s_bt_fault ? "需重启" : "蓝牙初始化失败");
        ESP_LOGW(TAG, "ble init %s internal=%uKB", esp_err_to_name(init_error), kb);
        return false;
    }
    ble_hs_cfg.reset_cb = on_reset;
    ble_hs_cfg.sync_cb = on_sync;
    ble_svc_gap_device_name_set("epdiy");
    ble_svc_gap_init();
    if (xTaskCreatePinnedToCore(host_task, "ble_advert", CONFIG_BT_NIMBLE_HOST_TASK_STACK_SIZE,
                               NULL, configMAX_PRIORITIES - 4, &s_bt_host, NIMBLE_CORE) != pdPASS) {
        if (nimble_port_deinit() != ESP_OK) s_bt_fault = true;
        s_bt_host = NULL;
        snprintf(s_bt_text, sizeof(s_bt_text), "%s", s_bt_fault ? "需重启" : "任务内存不足");
        return false;
    }
    s_bt_up = true;
    EventBits_t bits = xEventGroupWaitBits(s_bt_lifecycle, BT_READY | BT_ERROR, pdFALSE, pdFALSE, pdMS_TO_TICKS(5000));
    if (!(bits & BT_READY) || (bits & BT_ERROR)) {
        bt_stop();
        snprintf(s_bt_text, sizeof(s_bt_text), "%s", s_bt_fault ? "需重启" : "蓝牙启动超时");
        return false;
    }
    snprintf(s_bt_text, sizeof(s_bt_text), "开");
    ESP_LOGI(TAG, "ble advertising epdiy");
    return true;
}

static void bt_stopped(int status, void* arg) {
    (void)arg;
    xEventGroupSetBits(s_bt_lifecycle, status ? BT_ERROR : BT_STOPPED);
}

static void bt_stop(void) {
    if (!s_bt_up || s_bt_fault) return;
    __atomic_store_n(&s_bt_stopping, true, __ATOMIC_RELEASE);
    int rc = ble_hs_stop(&s_bt_stop_listener, bt_stopped, NULL);
    if (rc == BLE_HS_EALREADY) xEventGroupSetBits(s_bt_lifecycle, BT_STOPPED);
    else if (rc != 0 && rc != BLE_HS_EBUSY) {
        s_bt_fault = true;
        snprintf(s_bt_text, sizeof(s_bt_text), "需重启");
        return;
    }
    EventBits_t bits = xEventGroupWaitBits(s_bt_lifecycle, BT_STOPPED, pdFALSE, pdTRUE, pdMS_TO_TICKS(5000));
    if (!(bits & BT_STOPPED)) { s_bt_fault = true; return; }
    __atomic_store_n(&s_bt_exit, true, __ATOMIC_RELEASE);
    bits = xEventGroupWaitBits(s_bt_lifecycle, BT_EXITED, pdFALSE, pdTRUE, pdMS_TO_TICKS(5000));
    if (!(bits & BT_EXITED) || nimble_port_deinit() != ESP_OK) { s_bt_fault = true; return; }
    s_bt_host = NULL;
    s_bt_up = false;
    snprintf(s_bt_text, sizeof(s_bt_text), "关");
}
#else
static bool bt_start(void) {
    snprintf(s_bt_text, sizeof(s_bt_text), "未编译");
    return false;
}
static void bt_stop(void) {
    snprintf(s_bt_text, sizeof(s_bt_text), "关");
}
#endif

static bool prov_start(void) {
    if (s_prov_active) {
        return true;
    }
    prov_set_status("启动中");
    ensure_blufi_callbacks();
    if (!ensure_nvs()) {
        prov_set_status("存储初始化失败");
        return false;
    }

    /* 停传书 / 简单广播 / FreeType，把内部 DRAM 尽量腾给 BluFi */
    if (!net_http_stop()) { s_http_stop_pending = true; return false; }
    if (s_bt_up) {
        bt_stop();
        if (s_bt_up || s_bt_fault) return false;
    }
    if (!net_blufi_resources_released()) {
        prov_set_status("蓝牙未安全停止，请重启");
        return false;
    }
    if (net_blufi_active()) {
        net_blufi_stop();
    }
    reclaim_for_blufi();

    /*
     * BluFi 要大块内部 DRAM。先卸 Wi-Fi，只起 BLE；
     * 等手机扫网/下发密码时再经 blufi_wifi_ready 挂回 Wi-Fi。
     */
    if (s_wifi_up || s_wifi_inited) {
        ESP_LOGI(TAG, "prov: tear down wifi to free internal DRAM for BluFi");
        if (!wifi_stop_full()) return false;
    }
    reclaim_for_blufi();
#if CONFIG_BT_NIMBLE_ENABLED
    /* S3 无经典蓝牙，释放 Controller 里经典模式预留，给 BLE 腾连续内部块 */
    {
        esp_err_t rel = esp_bt_controller_mem_release(ESP_BT_MODE_CLASSIC_BT);
        ESP_LOGI(TAG, "classic BT mem_release: %s", esp_err_to_name(rel));
    }
#endif
    {
        unsigned free_kb = (unsigned)(heap_caps_get_free_size(MALLOC_CAP_INTERNAL) / 1024);
        unsigned largest_kb = (unsigned)(heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL) / 1024);
        unsigned dma_kb = (unsigned)(heap_caps_get_largest_free_block(MALLOC_CAP_DMA) / 1024);
        ESP_LOGI(
            TAG, "prov pre-blufi internal=%uKB largest=%uKB dma_largest=%uKB", free_kb, largest_kb,
            dma_kb
        );
    }

    /* 把开机预留的连续块交还给堆，供 NimBLE Controller 一次申请 */
    sys_radio_blufi_hold_release();
    {
        unsigned free_kb = (unsigned)(heap_caps_get_free_size(MALLOC_CAP_INTERNAL) / 1024);
        unsigned largest_kb = (unsigned)(heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL) / 1024);
        unsigned dma_kb = (unsigned)(heap_caps_get_largest_free_block(MALLOC_CAP_DMA) / 1024);
        ESP_LOGI(
            TAG, "prov after-hold-release internal=%uKB largest=%uKB dma_largest=%uKB", free_kb,
            largest_kb, dma_kb
        );
    }

    fill_prov_name();

    s_prov_starting = true;
    bool ok = net_blufi_start(s_prov_name);
    s_prov_starting = false;
    if (!ok) {
        unsigned kb = (unsigned)(heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL) / 1024);
        unsigned dma_kb = (unsigned)(heap_caps_get_largest_free_block(MALLOC_CAP_DMA) / 1024);
        ESP_LOGE(TAG, "blufi start fail largest=%uKB dma=%uKB", kb, dma_kb);
        if (!net_blufi_resources_released()) {
            prov_set_status("蓝牙清理超时，请重启");
        } else {
            prov_set_status("蓝牙启动失败，可重试");
        }
        return false;
    }

    s_prov_active = true;
    s_pairing_until_us = 0;
    s_prov_deadline_us = esp_timer_get_time() + BLUFI_SESSION_TIMEOUT_US;
    net_http_set_pairing_enabled(true);
    snprintf(s_wifi_text, sizeof(s_wifi_text), "配网中");
    /* status 可能已被 INIT_FINISH 写成「等待手机连接」 */
    if (strcmp(s_prov_status, "启动中") == 0) {
        prov_set_status("等待手机连接");
    } else {
        s_prov_seq++;
    }
    ESP_LOGI(TAG, "BluFi provisioning name=%s", s_prov_name);
    return true;
}

static void prov_stop(void) {
    s_prov_deadline_us = 0;
    if (!s_prov_active && !net_blufi_active()) {
        s_prov_starting = false;
        return;
    }
    bool succeeded = strcmp(s_prov_status, "配网成功") == 0;
    if (net_blufi_active()) {
        net_blufi_stop();
    }
    bool released = net_blufi_resources_released();
    if (!released) prov_set_status("蓝牙清理超时，请重启");
    else if (succeeded) prov_set_status("配网成功");
    s_prov_active = false;
    /* HTTP starts only after BLE is gone, so phone token pairing needs a short window. */
    s_pairing_until_us = succeeded && released
        ? esp_timer_get_time() + 120LL * 1000000 : 0;
    net_http_set_pairing_enabled(s_pairing_until_us != 0);
    s_bt_up = false;
    s_prov_starting = false;
    if (released && strcmp(s_prov_status, "配网成功") != 0) {
        prov_set_status("已取消");
    }
    ESP_LOGI(TAG, "BluFi provisioning stopped");
}

static void publish_state(void) {
    sys_radio_snapshot_t next;
    memset(&next, 0, sizeof(next));
    next.wifi_on = s_wifi_pref;
    next.bt_on = s_bt_pref;
    next.wifi_started = s_wifi_up;
    next.bt_started = s_bt_up;
    next.prov_active = s_prov_active;
    next.busy = s_busy;
    next.prov_seq = s_prov_seq;
    next.resources_released = net_blufi_resources_released() && !s_bt_up && !s_bt_fault;
    snprintf(next.wifi_text, sizeof(next.wifi_text), "%s", s_wifi_text);
    snprintf(next.bt_text, sizeof(next.bt_text), "%s", s_bt_text);
    snprintf(next.prov_name, sizeof(next.prov_name), "%s", s_prov_name);
    snprintf(next.prov_status, sizeof(next.prov_status), "%s", s_prov_status);
    portENTER_CRITICAL(&s_state_lock);
    next.state_seq = s_snapshot.state_seq;
    if (memcmp(&next, &s_snapshot, sizeof(next)) != 0) next.state_seq++;
    s_snapshot = next;
    memcpy(s_saved_saver_dir, s_saver_dir, sizeof(s_saved_saver_dir));
    s_saved_saver_min = s_saver_min;
    portEXIT_CRITICAL(&s_state_lock);
}

void sys_radio_snapshot(sys_radio_snapshot_t* out) {
    if (!out) return;
    portENTER_CRITICAL(&s_state_lock);
    *out = s_snapshot;
    portEXIT_CRITICAL(&s_state_lock);
}

uint32_t sys_radio_state_seq(void) {
    sys_radio_snapshot_t state;
    sys_radio_snapshot(&state);
    return state.state_seq;
}

static void finish_request(uint32_t id, bool ok) {
    if (!id) return;
    portENTER_CRITICAL(&s_state_lock);
    radio_result_t* result = &s_results[id % RADIO_RESULTS];
    if (result->id == id) { result->completed = true; result->ok = ok; }
    portEXIT_CRITICAL(&s_state_lock);
}

bool sys_radio_request_result(uint32_t request_id, bool* completed, bool* ok) {
    if (!request_id) return false;
    portENTER_CRITICAL(&s_state_lock);
    radio_result_t result = s_results[request_id % RADIO_RESULTS];
    portEXIT_CRITICAL(&s_state_lock);
    if (result.id != request_id) return false;
    if (completed) *completed = result.completed;
    if (ok) *ok = result.ok;
    return true;
}

/* Called during application initialization, before any event handler is registered.
 * Static queue/task storage remains internal even with PSRAM malloc enabled. */
void sys_radio_init(void) {
    if (s_initialized) return;
    load_pref();
    fill_prov_name();
    snprintf(s_wifi_text, sizeof(s_wifi_text), "%s", s_wifi_pref ? "待启" : "关");
    snprintf(s_bt_text, sizeof(s_bt_text), "%s", s_bt_pref ? "待启" : "关");
    s_commands = xQueueCreateStatic(RADIO_QUEUE_LEN, sizeof(radio_message_t), s_queue_storage, &s_queue_control);
    s_initialized = true;
    publish_state();
    s_worker = xTaskCreateStatic(radio_worker, "radio", sizeof(s_worker_stack), NULL, 4,
                               s_worker_stack, &s_worker_control);
    configASSERT(s_worker);
}

static bool submit_message(radio_message_t* message, uint32_t* request_id) {
    if (!s_worker || !s_commands) return false;
    portENTER_CRITICAL(&s_state_lock);
    uint32_t id = ++s_next_id;
    if (!id) id = ++s_next_id;
    message->request_id = id;
    radio_result_t* result = &s_results[id % RADIO_RESULTS];
    /* Never overwrite an outstanding request, even with concurrent submitters. */
    if (result->id && !result->completed) {
        portEXIT_CRITICAL(&s_state_lock);
        return false;
    }
    *result = (radio_result_t){.id = id};
    portEXIT_CRITICAL(&s_state_lock);
    if (xQueueSend(s_commands, message, 0) != pdTRUE) {
        finish_request(id, false);
        return false;
    }
    if (request_id) *request_id = id;
    worker_wake();
    return true;
}

bool sys_radio_request(sys_radio_request_t request, uint32_t* request_id) {
    if ((request < SYS_RADIO_WIFI_ON || request > SYS_RADIO_PROV_STOP) && request != SYS_RADIO_SUSPEND) return false;
    radio_message_t message = {.kind = request};
    return submit_message(&message, request_id);
}

static bool run_radio(int kind) {
    radio_message_t message = {.kind = kind};
    uint32_t id;
    if (!submit_message(&message, &id)) return false;
    TickType_t start = xTaskGetTickCount();
    do {
        bool done = false, ok = false;
        if (!sys_radio_request_result(id, &done, &ok)) return false;
        if (done) return ok;
        vTaskDelay(pdMS_TO_TICKS(20));
    } while ((TickType_t)(xTaskGetTickCount() - start) < pdMS_TO_TICKS(30000));
    /* A late completion keeps its own ID; it can never satisfy the next waiter. */
    return false;
}

static bool suspend_owner(void) {
    if (s_suspended) return true;
    if (s_prov_active || net_blufi_active()) prov_stop();
    if (!net_blufi_resources_released() || s_bt_fault) return false;
    if (s_wifi_up || s_wifi_inited) {
        if (!wifi_sleep()) return false;
        if (heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL) < 96 * 1024 && !wifi_stop_full()) return false;
    }
    if (s_bt_up) bt_stop();
    if (s_bt_up || s_bt_fault) return false;
    s_suspended = true;
    snprintf(s_wifi_text, sizeof(s_wifi_text), "%s", s_wifi_pref ? "待启" : "关");
    snprintf(s_bt_text, sizeof(s_bt_text), "%s", s_bt_pref ? "待启" : "关");
    return true;
}

static bool execute_request(const radio_message_t* message) {
    switch (message->kind) {
    case SYS_RADIO_WIFI_ON: {
        s_wifi_pref = true;
        bool ok = s_suspended || wifi_start();
        if (!ok) s_wifi_pref = false;
        save_pref();
        return ok;
    }
    case SYS_RADIO_WIFI_OFF:
        s_wifi_pref = false;
        save_pref();
        return wifi_stop_full();
    case SYS_RADIO_BT_ON: {
        s_bt_pref = true;
        bool ok = s_suspended || bt_start();
        if (!ok) s_bt_pref = false;
        save_pref();
        return ok;
    }
    case SYS_RADIO_BT_OFF:
        s_bt_pref = false;
        save_pref();
        bt_stop();
        return !s_bt_up && !s_bt_fault;
    case SYS_RADIO_PROV_START:
        s_suspended = false;
        return prov_start();
    case SYS_RADIO_PROV_STOP:
        prov_stop();
        if (!net_blufi_resources_released()) return false;
        ensure_transfer();
        return true;
    case CMD_SLEEP:
        return wifi_sleep();
    case CMD_SUSPEND:
        return suspend_owner();
    case CMD_RESUME:
        s_suspended = false;
        if (s_wifi_pref && !wifi_start()) return false;
        if (s_bt_pref && !bt_start()) return false;
        return true;
    case CMD_SAVER:
        if (message->dir_set) snprintf(s_saver_dir, sizeof(s_saver_dir), "%s", message->dir);
        if (message->minutes > 0 && message->minutes <= 24 * 60) s_saver_min = message->minutes;
        save_pref();
        return true;
    default:
        return false;
    }
}

static bool needs_http_stopped(int kind) {
    return kind == SYS_RADIO_WIFI_OFF || kind == SYS_RADIO_PROV_START ||
           kind == CMD_SLEEP || kind == CMD_SUSPEND;
}

static void radio_worker(void* arg) {
    (void)arg;
    radio_message_t pending = {0};
    TickType_t pending_since = 0;
    for (;;) {
        /* All BluFi callbacks enqueue; only this task may touch Wi-Fi/HTTP lifecycle. */
        net_blufi_process();
        if (s_prov_active && s_prov_deadline_us && esp_timer_get_time() >= s_prov_deadline_us) {
            bool succeeded = strcmp(s_prov_status, "配网成功") == 0;
            prov_stop();
            if (!succeeded) {
                /* A timeout must never open pairing or restart HTTP. */
                s_pairing_until_us = 0;
                net_http_set_pairing_enabled(false);
                if (net_blufi_resources_released() && net_http_stop_ready()) {
                    (void)wifi_stop_full();
                    prov_set_status("配网超时，请重试");
                } else {
                    prov_set_status("配网超时，资源未释放请重启");
                }
            } else {
                ensure_transfer();
            }
        }
        if (s_pairing_until_us && esp_timer_get_time() >= s_pairing_until_us) {
            s_pairing_until_us = 0;
            net_http_set_pairing_enabled(false);
        }
        if (__atomic_load_n(&s_resume_requested, __ATOMIC_ACQUIRE) &&
            (!pending.request_id || pending.kind == CMD_SUSPEND)) {
            if (pending.request_id) {
                finish_request(pending.request_id, false);
                pending = (radio_message_t){0};
                s_busy = false;
            }
            __atomic_store_n(&s_resume_requested, false, __ATOMIC_RELEASE);
            radio_message_t resume = {.kind = CMD_RESUME};
            (void)execute_request(&resume);
        }
        if (s_prov_active && !net_blufi_active()) {
            s_prov_active = false;
            s_prov_starting = false;
            net_http_set_pairing_enabled(false);
            s_pairing_until_us = 0;
            s_prov_deadline_us = 0;
            /* Roll back Wi-Fi after protocol overload/reset; retain any quarantined live host. */
            if (net_blufi_resources_released() && net_http_stop_ready()) (void)wifi_stop_full();
        }
        if (s_http_stop_pending) {
            (void)net_http_stop(); /* Retries a failed allocation of the HTTP cleanup task. */
            if (net_http_stop_ready()) {
                s_http_stop_pending = false;
                if (!pending.request_id) ensure_transfer();
            }
        }
        if (__atomic_exchange_n(&s_event_overflow, false, __ATOMIC_ACQ_REL)) {
            /* Reconcile from the driver, instead of treating a dropped event as readiness. */
            wifi_ap_record_t ap;
            if (s_wifi_up && esp_wifi_sta_get_ap_info(&ap) == ESP_OK && wifi_apply_ip_text()) {
                if (!s_prov_active) ensure_transfer();
            } else if (!net_http_stop()) s_http_stop_pending = true;
        }
        radio_message_t message;
        if (xQueueReceive(s_commands, &message, pdMS_TO_TICKS(100)) == pdTRUE) {
            if (message.kind == MSG_WIFI) {
                handle_wifi(&message);
            } else if (message.kind != MSG_BLUFI) {
                /* Stop/cancel can supersede a start waiting for a stalled transfer. */
                bool stop = message.kind == SYS_RADIO_PROV_STOP || message.kind == SYS_RADIO_WIFI_OFF;
                if (pending.request_id && stop) {
                    finish_request(pending.request_id, false);
                    pending = (radio_message_t){0};
                }
                uint32_t cancelled = __atomic_load_n(&s_cancel_suspend_through, __ATOMIC_ACQUIRE);
                bool cancelled_suspend = message.kind == CMD_SUSPEND && cancelled &&
                    (int32_t)(message.request_id - cancelled) <= 0;
                if (cancelled_suspend || pending.request_id) {
                    finish_request(message.request_id, false);
                } else if (needs_http_stopped(message.kind) && !net_http_stop()) {
                    s_http_stop_pending = true;
                    pending = message;
                    pending_since = xTaskGetTickCount();
                    s_busy = true;
                    if (message.kind == SYS_RADIO_PROV_START) prov_set_status("正在停止传输");
                } else {
                    s_busy = true;
                    publish_state();
                    bool ok = execute_request(&message);
                    s_busy = false;
                    publish_state();
                    finish_request(message.request_id, ok);
                }
            }
        }
        if (pending.request_id) {
            if (net_http_stop_ready()) {
                s_http_stop_pending = false;
                bool ok = execute_request(&pending);
                uint32_t completed_id = pending.request_id;
                pending = (radio_message_t){0};
                s_busy = false;
                publish_state();
                finish_request(completed_id, ok);
            } else if ((TickType_t)(xTaskGetTickCount() - pending_since) > pdMS_TO_TICKS(30000)) {
                /* Never free Wi-Fi while a transfer still owns it. User can cancel/retry. */
                if (pending.kind == SYS_RADIO_PROV_START) prov_set_status("传输未结束，请稍后重试");
                finish_request(pending.request_id, false);
                pending = (radio_message_t){0};
                s_busy = false;
            }
        }
        publish_state();
    }
}

bool sys_radio_wifi_on(void) { sys_radio_snapshot_t s; sys_radio_snapshot(&s); return s.wifi_on; }
bool sys_radio_bt_on(void) { sys_radio_snapshot_t s; sys_radio_snapshot(&s); return s.bt_on; }
bool sys_radio_wifi_started(void) { sys_radio_snapshot_t s; sys_radio_snapshot(&s); return s.wifi_started; }
bool sys_radio_bt_started(void) { sys_radio_snapshot_t s; sys_radio_snapshot(&s); return s.bt_started; }
bool sys_radio_prov_active(void) { sys_radio_snapshot_t s; sys_radio_snapshot(&s); return s.prov_active; }
bool sys_radio_resources_released(void) { sys_radio_snapshot_t s; sys_radio_snapshot(&s); return s.resources_released; }
uint32_t sys_radio_prov_seq(void) { sys_radio_snapshot_t s; sys_radio_snapshot(&s); return s.prov_seq; }
/* Legacy pointer getters are for the single UI owner. New concurrent consumers use snapshot(). */
const char* sys_radio_wifi_text(void) { static char text[24]; sys_radio_snapshot_t s; sys_radio_snapshot(&s); memcpy(text, s.wifi_text, sizeof(text)); return text; }
const char* sys_radio_bt_text(void) { static char text[24]; sys_radio_snapshot_t s; sys_radio_snapshot(&s); memcpy(text, s.bt_text, sizeof(text)); return text; }
const char* sys_radio_prov_name(void) { static char text[24]; sys_radio_snapshot_t s; sys_radio_snapshot(&s); memcpy(text, s.prov_name, sizeof(text)); return text; }
const char* sys_radio_prov_status(void) { static char text[64]; sys_radio_snapshot_t s; sys_radio_snapshot(&s); memcpy(text, s.prov_status, sizeof(text)); return text; }
const char* sys_radio_prov_pop(void) { return ""; }
bool sys_radio_set_wifi(bool on) { return run_radio(on ? SYS_RADIO_WIFI_ON : SYS_RADIO_WIFI_OFF); }
bool sys_radio_set_bt(bool on) { return run_radio(on ? SYS_RADIO_BT_ON : SYS_RADIO_BT_OFF); }
bool sys_radio_start_prov(void) { return run_radio(SYS_RADIO_PROV_START); }
void sys_radio_stop_prov(void) { (void)run_radio(SYS_RADIO_PROV_STOP); }
bool sys_radio_suspend(void) { return run_radio(CMD_SUSPEND); }
void sys_radio_resume(void) {
    /* Cancel both a pending suspend and any older suspend still waiting in the queue. */
    portENTER_CRITICAL(&s_state_lock);
    __atomic_store_n(&s_cancel_suspend_through, s_next_id, __ATOMIC_RELEASE);
    __atomic_store_n(&s_resume_requested, true, __ATOMIC_RELEASE);
    portEXIT_CRITICAL(&s_state_lock);
    worker_wake();
}

void sys_radio_saver_get(char* dir, size_t n, int* minutes) {
    /* Saver preferences are short, nonsecret; use the same publication lock as state. */
    portENTER_CRITICAL(&s_state_lock);
    if (dir && n > 0) snprintf(dir, n, "%s", s_saved_saver_dir);
    if (minutes) *minutes = s_saved_saver_min > 0 ? s_saved_saver_min : 60;
    portEXIT_CRITICAL(&s_state_lock);
}
void sys_radio_saver_set(const char* dir, int minutes) {
    radio_message_t message = {.kind = CMD_SAVER, .minutes = minutes, .dir_set = dir != NULL};
    if (dir) snprintf(message.dir, sizeof(message.dir), "%s", dir);
    (void)submit_message(&message, NULL);
}

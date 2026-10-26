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
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
#include <freertos/task.h>
#include <nvs_flash.h>
#include <sdkconfig.h>

#include "sdcard_fs.h"
#include "font_render.h"
#include "net_http.h"
#include "net_blufi.h"

#if CONFIG_BT_NIMBLE_ENABLED
#include "esp_bt.h"
#include "host/ble_hs.h"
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
static void* s_blufi_hold;
static size_t s_blufi_hold_bytes;
static char s_wifi_text[24] = "关";
static char s_bt_text[24] = "关";
/* BLUFI_ + 12 位 MAC 十六进制，便于小程序按名无感匹配 */
static char s_prov_name[24] = "BLUFI_------------";
static char s_prov_status[40] = "未开始";
static uint32_t s_prov_seq;
static char s_saver_dir[64];
static int s_saver_min = 60;

/* 按键任务的栈在 PSRAM。Wi-Fi / 蓝牙初始化会关 cache，此时不能跑在片外栈上，否则会复位。 */
static TaskHandle_t s_worker;
static SemaphoreHandle_t s_done;
static int s_kind;
static bool s_ok;

static bool wifi_start(void);
static void wifi_stop_full(void);
static void wifi_sleep(void);
static bool bt_start(void);
static void bt_stop(void);
static bool prov_start(void);
static void prov_stop(void);
static void ensure_transfer(void);
static void reclaim_for_radio(void);
static void ensure_blufi_callbacks(void);
static bool run_radio(int kind);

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
    /* 配网未成功前不占 HTTP；成功后可边保持 BluFi 边上传输书 */
    if (s_prov_active && strcmp(s_prov_status, "配网成功") != 0) {
        return;
    }
    if (net_http_running()) {
        return;
    }
    reclaim_for_radio();
    net_http_start();
    if (!net_http_running()) {
        ESP_LOGW(TAG, "http still down after reclaim");
    }
}

static void radio_worker(void* arg) {
    (void)arg;
    for (;;) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        s_ok = true;
        if (s_kind == 1) {
            s_ok = wifi_start();
        } else if (s_kind == 2) {
            wifi_stop_full();
        } else if (s_kind == 3) {
            s_ok = bt_start();
        } else if (s_kind == 4) {
            bt_stop();
        } else if (s_kind == 5) {
            s_ok = prov_start();
        } else if (s_kind == 6) {
            prov_stop();
        } else if (s_kind == 7) {
            wifi_sleep();
        }
        xSemaphoreGive(s_done);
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
    fill_prov_name();
    /* 配网页会先画再卸 EPD；文案按稳态写，失败时 start_prov 会改成具体错误 */
    if (!s_prov_active) {
        snprintf(s_prov_status, sizeof(s_prov_status), "等待手机连接");
        s_prov_seq++;
    }
}

static void on_blufi_status(const char* text) {
    prov_set_status(text);
}

static void on_wifi(void* arg, esp_event_base_t base, int32_t id, void* data) {
    (void)arg;
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_START) {
        /* BluFi 配网过程中由小程序下发凭据后再 connect，绝不能在这里自动 connect */
        if (!s_prov_active && !s_prov_starting) {
            esp_wifi_connect();
        }
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        wifi_event_sta_disconnected_t* ev = (wifi_event_sta_disconnected_t*)data;
        net_http_stop();
        if (s_prov_active) {
            /* 配网中途断线多为换 AP / 扫网，不提示失败 */
        } else if (!s_prov_starting && s_wifi_pref && s_wifi_up && s_wifi_retry_count < 5) {
            s_wifi_retry_count++;
            snprintf(s_wifi_text, sizeof(s_wifi_text), "重连%u/5", (unsigned)s_wifi_retry_count);
            ESP_LOGW(
                TAG, "wifi disconnected reason=%u, retry %u/5", (unsigned)ev->reason,
                (unsigned)s_wifi_retry_count
            );
            esp_wifi_connect();
        } else if (!s_prov_starting) {
            snprintf(s_wifi_text, sizeof(s_wifi_text), "未连接");
        }
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        ip_event_got_ip_t* ev = (ip_event_got_ip_t*)data;
        snprintf(s_wifi_text, sizeof(s_wifi_text), IPSTR, IP2STR(&ev->ip_info.ip));
        s_wifi_pref = true;
        s_wifi_retry_count = 0;
        save_pref();
        if (s_prov_active) {
            /* net_blufi 会先向手机上报成功；此处只改状态，退出配网页再停 BLE */
            prov_set_status("配网成功");
        }
        ensure_transfer();
        ESP_LOGI(TAG, "got ip " IPSTR, IP2STR(&ev->ip_info.ip));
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
        esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, on_wifi, NULL);
        esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, on_wifi, NULL);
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

    for (int i = 0; i < 80; i++) {
        if (wifi_apply_ip_text()) {
            ensure_transfer();
            ESP_LOGI(TAG, "wifi up text=%s http=%d", s_wifi_text, (int)net_http_running());
            return true;
        }
        vTaskDelay(pdMS_TO_TICKS(100));
    }
    snprintf(s_wifi_text, sizeof(s_wifi_text), "开");
    return true;
}

/** 阅读挂起：停 HTTP + stop STA，保留 wifi 驱动，回来只需 start。 */
static void wifi_sleep(void) {
    net_http_stop();
    if (s_wifi_up) {
        esp_wifi_disconnect();
        esp_wifi_stop();
        s_wifi_up = false;
        ESP_LOGI(TAG, "wifi sleep (driver kept)");
    }
}

/** 用户关闭：完全释放 Wi-Fi，并把文案强制置「关」，避免卡在「不足xxK」。 */
static void wifi_stop_full(void) {
    if (s_prov_active) {
        prov_stop();
    }
    net_http_stop();
    if (s_wifi_up || s_wifi_inited) {
        esp_wifi_stop();
        if (s_wifi_inited) {
            esp_err_t err = esp_wifi_deinit();
            if (err != ESP_OK && err != ESP_ERR_WIFI_NOT_INIT) {
                ESP_LOGW(TAG, "wifi deinit %s", esp_err_to_name(err));
            }
        }
    }
    s_wifi_up = false;
    s_wifi_inited = false;
    snprintf(s_wifi_text, sizeof(s_wifi_text), "关");
    ESP_LOGI(TAG, "wifi full stop");
}

#if CONFIG_BT_NIMBLE_ENABLED
static uint8_t s_own_addr_type;

static int gap_event(struct ble_gap_event* event, void* arg) {
    (void)arg;
    if (event->type == BLE_GAP_EVENT_DISCONNECT || event->type == BLE_GAP_EVENT_ADV_COMPLETE) {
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
    ble_gap_adv_set_fields(&fields);

    struct ble_gap_adv_params adv = {0};
    adv.conn_mode = BLE_GAP_CONN_MODE_NON;
    adv.disc_mode = BLE_GAP_DISC_MODE_GEN;
    ble_gap_adv_start(s_own_addr_type, NULL, BLE_HS_FOREVER, &adv, gap_event, NULL);
    snprintf(s_bt_text, sizeof(s_bt_text), "开");
}

static void on_sync(void) {
    ble_hs_id_infer_auto(0, &s_own_addr_type);
    ble_advertise();
}

static void on_reset(int reason) {
    ESP_LOGW(TAG, "ble reset %d", reason);
}

static void host_task(void* param) {
    (void)param;
    nimble_port_run();
    nimble_port_freertos_deinit();
}

static bool bt_start(void) {
    if (s_bt_up) {
        return true;
    }
    if (s_prov_active) {
        snprintf(s_bt_text, sizeof(s_bt_text), "配网中");
        return false;
    }
    if (!ensure_nvs()) {
        snprintf(s_bt_text, sizeof(s_bt_text), "失败");
        return false;
    }
    if (nimble_port_init() != ESP_OK) {
        unsigned kb = (unsigned)(heap_caps_get_free_size(MALLOC_CAP_INTERNAL) / 1024);
        snprintf(s_bt_text, sizeof(s_bt_text), "不足%uK", kb);
        ESP_LOGW(TAG, "ble init nomem internal=%uKB", kb);
        return false;
    }
    ble_hs_cfg.reset_cb = on_reset;
    ble_hs_cfg.sync_cb = on_sync;
    ble_svc_gap_device_name_set("epdiy");
    ble_svc_gap_init();
    nimble_port_freertos_init(host_task);
    s_bt_up = true;
    snprintf(s_bt_text, sizeof(s_bt_text), "开");
    ESP_LOGI(TAG, "ble advertising epdiy");
    return true;
}

static void bt_stop(void) {
    if (!s_bt_up) {
        return;
    }
    int rc = nimble_port_stop();
    if (rc == 0) {
        nimble_port_deinit();
    }
    s_bt_up = false;
    snprintf(s_bt_text, sizeof(s_bt_text), "关");
    ESP_LOGI(TAG, "ble stopped");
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
    net_http_stop();
    if (s_bt_up) {
        bt_stop();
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
        wifi_stop_full();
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
        /* 有足够连续块时多半是 HCI/控制器初始化失败，勿一律报「内存不足」 */
        if (kb >= 96 && dma_kb >= 96) {
            snprintf(s_prov_status, sizeof(s_prov_status), "蓝牙初始化失败");
        } else {
            snprintf(s_prov_status, sizeof(s_prov_status), "连续不足%uK 请重启再配", kb);
        }
        s_prov_seq++;
        return false;
    }

    s_prov_active = true;
    net_http_set_pairing_enabled(true);
    vTaskDelay(pdMS_TO_TICKS(700));
    if (net_blufi_connect_saved()) {
        ESP_LOGI(TAG, "provisioning: saved WiFi auto-connect requested");
    }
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
    if (!s_prov_active && !net_blufi_active()) {
        s_prov_starting = false;
        return;
    }
    if (net_blufi_active()) {
        net_blufi_stop();
    }
    s_prov_active = false;
    net_http_set_pairing_enabled(false);
    s_bt_up = false;
    s_prov_starting = false;
    if (strcmp(s_prov_status, "配网成功") != 0) {
        prov_set_status("已取消");
    }
    ESP_LOGI(TAG, "BluFi provisioning stopped");
}

void sys_radio_init(void) {
    load_pref();
    snprintf(s_wifi_text, sizeof(s_wifi_text), s_wifi_pref ? "待启" : "关");
    snprintf(s_bt_text, sizeof(s_bt_text), s_bt_pref ? "待启" : "关");
}

bool sys_radio_wifi_on(void) {
    return s_wifi_pref;
}
bool sys_radio_bt_on(void) {
    return s_bt_pref;
}
bool sys_radio_wifi_started(void) {
    return s_wifi_up;
}
bool sys_radio_bt_started(void) {
    return s_bt_up;
}
const char* sys_radio_wifi_text(void) {
    if (s_wifi_up && !s_prov_active) {
        wifi_apply_ip_text();
    } else if (s_wifi_pref && !s_wifi_up && !s_prov_active && !s_prov_starting) {
        snprintf(s_wifi_text, sizeof(s_wifi_text), "待启");
    }
    return s_wifi_text;
}
const char* sys_radio_bt_text(void) {
    if (s_bt_pref && !s_bt_up && !s_prov_active) {
        snprintf(s_bt_text, sizeof(s_bt_text), "待启");
    }
    return s_bt_text;
}

static bool run_radio(int kind) {
    if (!s_worker) {
        s_done = xSemaphoreCreateBinary();
        if (!s_done || xTaskCreate(radio_worker, "radio", 8192, NULL, 4, &s_worker) != pdPASS) {
            ESP_LOGE(TAG, "radio task failed");
            return false;
        }
    }
    s_kind = kind;
    xTaskNotifyGive(s_worker);
    if (xSemaphoreTake(s_done, pdMS_TO_TICKS(30000)) != pdTRUE) {
        return false;
    }
    return s_ok;
}

bool sys_radio_set_wifi(bool on) {
    if (!on) {
        /* 关闭必须总能退出「不足/失败」卡死态 */
        s_wifi_pref = false;
        save_pref();
        if (s_suspended) {
            snprintf(s_wifi_text, sizeof(s_wifi_text), "关");
            return true;
        }
        run_radio(2); /* full stop；内部强制文案为「关」 */
        snprintf(s_wifi_text, sizeof(s_wifi_text), "关");
        s_wifi_up = false;
        return true;
    }

    s_wifi_pref = true;
    save_pref();
    if (s_suspended) {
        snprintf(s_wifi_text, sizeof(s_wifi_text), "开");
        return true;
    }
    bool ok = run_radio(1);
    if (!ok) {
        /* 打开失败：回滚偏好，避免界面一直以为已开却打不开/关不掉 */
        s_wifi_pref = false;
        save_pref();
    }
    return ok;
}

bool sys_radio_set_bt(bool on) {
    s_bt_pref = on;
    save_pref();
    if (s_suspended) {
        snprintf(s_bt_text, sizeof(s_bt_text), on ? "开" : "关");
        return true;
    }
    return run_radio(on ? 3 : 4);
}

bool sys_radio_start_prov(void) {
    if (s_suspended) {
        s_suspended = false;
    }
    return run_radio(5);
}

void sys_radio_stop_prov(void) {
    run_radio(6);
}

bool sys_radio_prov_active(void) {
    return s_prov_active;
}

const char* sys_radio_prov_name(void) {
    return s_prov_name;
}

const char* sys_radio_prov_pop(void) {
    return "";
}

const char* sys_radio_prov_status(void) {
    return s_prov_status;
}

uint32_t sys_radio_prov_seq(void) {
    return s_prov_seq;
}

void sys_radio_suspend(void) {
    if (s_suspended) {
        return;
    }
    bool wifi = s_wifi_pref;
    bool bt = s_bt_pref;
    if (s_prov_active || net_blufi_active()) {
        run_radio(6);
    }
    /*
     * 阅读优先：先轻睡眠；若内部最大连续块仍偏小，再完全 deinit。
     * 开着 Wi-Fi 驱动时解压大 EPUB（圣经）容易解不出章 →「没有正文」。
     */
    if (s_wifi_up || s_wifi_inited) {
        run_radio(7);
        size_t largest = heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL);
        if (largest < 96 * 1024) {
            ESP_LOGW(TAG, "reading needs RAM, full wifi stop (largest=%uKB)", (unsigned)(largest / 1024));
            reclaim_for_radio();
            run_radio(2);
        }
    }
    if (s_bt_up) {
        run_radio(4);
    }
    s_wifi_pref = wifi;
    s_bt_pref = bt;
    if (wifi) {
        snprintf(s_wifi_text, sizeof(s_wifi_text), "开");
    }
    if (bt) {
        snprintf(s_bt_text, sizeof(s_bt_text), "开");
    }
    s_suspended = true;
}

void sys_radio_resume(void) {
    if (!s_suspended) {
        if (s_wifi_pref && !s_wifi_up) {
            run_radio(1);
        }
        if (s_bt_pref && !s_bt_up) {
            run_radio(3);
        }
        return;
    }
    s_suspended = false;
    if (s_wifi_pref) {
        run_radio(1);
    }
    if (s_bt_pref) {
        run_radio(3);
    }
}

void sys_radio_saver_get(char* dir, size_t n, int* minutes) {
    if (dir && n > 0) {
        snprintf(dir, n, "%s", s_saver_dir);
    }
    if (minutes) {
        *minutes = s_saver_min > 0 ? s_saver_min : 60;
    }
}

void sys_radio_saver_set(const char* dir, int minutes) {
    if (dir) {
        snprintf(s_saver_dir, sizeof(s_saver_dir), "%s", dir);
    }
    if (minutes > 0 && minutes <= 24 * 60) {
        s_saver_min = minutes;
    }
    save_pref();
}

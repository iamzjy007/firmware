/** BluFi host lifecycle. All entry points run on the radio owner. */
#include "blufi_priv.h"

#include <stdio.h>
#include <string.h>

#include "esp_log.h"
#include "esp_bt.h"
#include "esp_blufi.h"
#include "btc/btc_task.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/event_groups.h"
#include "nimble/nimble_port.h"
#include "host/ble_hs.h"
#include "host/ble_hs_stop.h"
#include "host/util/util.h"
#include "services/gap/ble_svc_gap.h"
#include "services/gatt/ble_svc_gatt.h"

#define HOST_READY BIT0
#define HOST_EXITED BIT1
#define HOST_STOPPED BIT2
#define PROFILE_STOPPED BIT3
#define HOST_ERROR BIT4
#define HOST_TIMEOUT_MS 5000

static char s_dev_name[32] = "BLUFI_DEVICE";
static bool s_controller_up;
static bool s_host_up;
static bool s_btc_up;
static bool s_profile_requested;
static bool s_quarantined;
static bool s_resources_released = true;
static bool s_exit_host;
static TaskHandle_t s_host_task;
static StaticEventGroup_t s_lifecycle_storage;
static EventGroupHandle_t s_lifecycle;
static struct ble_hs_stop_listener s_stop_listener;

void net_blufi_set_device_name(const char* name) {
    if (name && name[0]) { snprintf(s_dev_name, sizeof(s_dev_name), "%s", name); }
}

void ble_store_config_init(void);

void net_blufi_host_profile_event(bool initialized, bool ok) {
    if (s_lifecycle) {
        xEventGroupSetBits(s_lifecycle, initialized ? (ok ? HOST_READY : HOST_ERROR) : PROFILE_STOPPED);
    }
}

static void blufi_on_reset(int reason) {
    BLUFI_ERROR("ble reset reason=%d", reason);
    xEventGroupSetBits(s_lifecycle, HOST_ERROR);
}

static void blufi_on_sync(void) {
    esp_err_t result = esp_blufi_profile_init();
    if (result == ESP_OK) { s_profile_requested = true; }
    else { xEventGroupSetBits(s_lifecycle, HOST_ERROR); }
}

static void blufi_host_task(void* param) {
    (void)param;
    /* Same event pump as nimble_port_run, but shutdown can be bounded and observed. */
    while (!__atomic_load_n(&s_exit_host, __ATOMIC_ACQUIRE)) {
        struct ble_npl_event* event = ble_npl_eventq_get(nimble_port_get_dflt_eventq(),
                                                       pdMS_TO_TICKS(100));
        if (event) { ble_npl_event_run(event); }
    }
    xEventGroupSetBits(s_lifecycle, HOST_EXITED);
    vTaskDelete(NULL);
}

static void host_stopped(int status, void* arg) {
    (void)arg;
    xEventGroupSetBits(s_lifecycle, status ? HOST_ERROR : HOST_STOPPED);
}

static esp_err_t blufi_controller_init(void) {
    esp_bt_controller_config_t cfg = BT_CONTROLLER_INIT_CONFIG_DEFAULT();
    esp_err_t result = esp_bt_controller_init(&cfg);
    if (result != ESP_OK) { return result; }
    result = esp_bt_controller_enable(ESP_BT_MODE_BLE);
    if (result != ESP_OK) {
        if (esp_bt_controller_deinit() != ESP_OK) {
            s_quarantined = true;
            __atomic_store_n(&s_resources_released, false, __ATOMIC_RELEASE);
        }
        return result;
    }
    s_controller_up = true;
    __atomic_store_n(&s_resources_released, false, __ATOMIC_RELEASE);
    return ESP_OK;
}

static void blufi_controller_deinit(void) {
    if (!s_controller_up) { return; }
    esp_err_t disabled = esp_bt_controller_disable();
    esp_err_t deinit = disabled == ESP_OK ? esp_bt_controller_deinit() : disabled;
    if (deinit != ESP_OK) {
        BLUFI_ERROR("controller shutdown %s", esp_err_to_name(deinit));
        s_quarantined = true;
        return;
    }
    s_controller_up = false;
}

esp_err_t net_blufi_host_deinit(void) {
    if (s_quarantined) { return ESP_ERR_INVALID_STATE; }
    if (s_host_task) {
        int result = ble_hs_stop(&s_stop_listener, host_stopped, NULL);
        if (result == BLE_HS_EALREADY) {
            xEventGroupSetBits(s_lifecycle, HOST_STOPPED);
        } else if (result != 0 && result != BLE_HS_EBUSY) {
            s_quarantined = true;
            return ESP_FAIL;
        }
        EventBits_t bits = xEventGroupWaitBits(s_lifecycle, HOST_STOPPED, pdFALSE, pdTRUE,
                                              pdMS_TO_TICKS(HOST_TIMEOUT_MS));
        if (!(bits & HOST_STOPPED)) {
            /* Keep in-use resources intact; a timed-out stop must never free a live host. */
            s_quarantined = true;
            return ESP_ERR_TIMEOUT;
        }
        __atomic_store_n(&s_exit_host, true, __ATOMIC_RELEASE);
        bits = xEventGroupWaitBits(s_lifecycle, HOST_EXITED, pdFALSE, pdTRUE,
                                   pdMS_TO_TICKS(HOST_TIMEOUT_MS));
        if (!(bits & HOST_EXITED)) { s_quarantined = true; return ESP_ERR_TIMEOUT; }
        s_host_task = NULL;
    }
    if (s_btc_up && s_profile_requested) {
        esp_err_t result = esp_blufi_profile_deinit();
        if (result == ESP_OK) {
            EventBits_t bits = xEventGroupWaitBits(s_lifecycle, PROFILE_STOPPED, pdFALSE, pdTRUE,
                                                  pdMS_TO_TICKS(HOST_TIMEOUT_MS));
            if (!(bits & PROFILE_STOPPED)) { s_quarantined = true; return ESP_ERR_TIMEOUT; }
        } else {
            s_quarantined = true;
            return result;
        }
        s_profile_requested = false;
    }
    if (s_btc_up) {
        esp_blufi_btc_deinit();
        s_btc_up = false;
    }
    if (s_host_up) {
        esp_blufi_gatt_svr_deinit();
        esp_err_t result = esp_nimble_deinit();
        if (result != ESP_OK) { s_quarantined = true; return result; }
        s_host_up = false;
    }
    blufi_controller_deinit();
    if (!s_quarantined) {
        __atomic_store_n(&s_resources_released, true, __ATOMIC_RELEASE);
    }
    return s_quarantined ? ESP_FAIL : ESP_OK;
}

bool net_blufi_resources_released(void) {
    return __atomic_load_n(&s_resources_released, __ATOMIC_ACQUIRE);
}

bool net_blufi_host_healthy(void) {
    return !s_quarantined && s_lifecycle && !(xEventGroupGetBits(s_lifecycle) & HOST_ERROR);
}

static esp_err_t net_blufi_host_init(void) {
    if (s_quarantined || s_host_up || s_controller_up) { return ESP_ERR_INVALID_STATE; }
    if (!s_lifecycle) { s_lifecycle = xEventGroupCreateStatic(&s_lifecycle_storage); }
    xEventGroupClearBits(s_lifecycle, HOST_READY | HOST_EXITED | HOST_STOPPED | PROFILE_STOPPED | HOST_ERROR);
    __atomic_store_n(&s_exit_host, false, __ATOMIC_RELEASE);
    esp_err_t result = blufi_controller_init();
    if (result != ESP_OK) { return result; }
    result = esp_nimble_init();
    if (result != ESP_OK) {
        blufi_controller_deinit();
        if (!s_quarantined) { __atomic_store_n(&s_resources_released, true, __ATOMIC_RELEASE); }
        return result;
    }
    s_host_up = true;
    ble_hs_cfg.reset_cb = blufi_on_reset;
    ble_hs_cfg.sync_cb = blufi_on_sync;
    ble_hs_cfg.gatts_register_cb = esp_blufi_gatt_svr_register_cb;
    ble_hs_cfg.store_status_cb = ble_store_util_status_rr;
    ble_hs_cfg.sm_io_cap = 4;
    ble_hs_cfg.sm_sc = 0;
    if (esp_blufi_gatt_svr_init() != 0) {
        net_blufi_host_deinit();
        return ESP_FAIL;
    }
#if CONFIG_BT_NIMBLE_GAP_SERVICE
    if (ble_svc_gap_device_name_set(s_dev_name) != 0) {
        net_blufi_host_deinit();
        return ESP_FAIL;
    }
#endif
    ble_store_config_init();
    /* The public void wrapper asserts on allocation failure. Preserve its status instead. */
    if (btc_init() != BT_STATUS_SUCCESS) {
        btc_deinit();
        net_blufi_host_deinit();
        return ESP_ERR_NO_MEM;
    }
    s_btc_up = true;
    /* Check the actual FreeRTOS allocation; older esp_nimble_enable ignores this result. */
    if (xTaskCreatePinnedToCore(blufi_host_task, "nimble_host", CONFIG_BT_NIMBLE_HOST_TASK_STACK_SIZE,
                               NULL, configMAX_PRIORITIES - 4, &s_host_task, NIMBLE_CORE) != pdPASS) {
        s_host_task = NULL;
        net_blufi_host_deinit();
        return ESP_ERR_NO_MEM;
    }
    EventBits_t bits = xEventGroupWaitBits(s_lifecycle, HOST_READY | HOST_ERROR, pdFALSE, pdFALSE,
                                          pdMS_TO_TICKS(HOST_TIMEOUT_MS));
    if (!(bits & HOST_READY) || (bits & HOST_ERROR)) {
        net_blufi_host_deinit();
        return ESP_ERR_TIMEOUT;
    }
    return ESP_OK;
}

esp_err_t net_blufi_host_and_cb_init(esp_blufi_callbacks_t* callbacks) {
    esp_err_t result = esp_blufi_register_callbacks(callbacks);
    return result == ESP_OK ? net_blufi_host_init() : result;
}

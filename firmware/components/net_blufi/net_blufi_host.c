/**
 * @file net_blufi_host.c
 * @brief NimBLE BluFi host 初始化（基于 ESP-IDF blufi 示例）。
 */
#include "blufi_priv.h"

#include <stdio.h>
#include <string.h>

#include "esp_log.h"
#include "esp_bt.h"
#include "esp_blufi.h"

#include "nimble/nimble_port.h"
#include "nimble/nimble_port_freertos.h"
#include "host/ble_hs.h"
#include "host/util/util.h"
#include "services/gap/ble_svc_gap.h"
#include "services/gatt/ble_svc_gatt.h"

static char s_dev_name[32] = "BLUFI_DEVICE";
static bool s_controller_up;

void net_blufi_set_device_name(const char* name) {
    if (name && name[0]) {
        snprintf(s_dev_name, sizeof(s_dev_name), "%s", name);
    }
}

void ble_store_config_init(void);

static void blufi_on_reset(int reason) {
    BLUFI_ERROR("ble reset reason=%d", reason);
}

static void blufi_on_sync(void) {
    esp_blufi_profile_init();
}

static void blufi_host_task(void* param) {
    (void)param;
    BLUFI_INFO("BLE host task started");
    nimble_port_run();
    nimble_port_freertos_deinit();
}

/* 官方 BluFi 示例：必须先 controller_init/enable，再 esp_nimble_init；否则 VHCI 注册失败 → hci inits failed */
static esp_err_t blufi_controller_init(void) {
    if (s_controller_up) {
        return ESP_OK;
    }
    esp_bt_controller_config_t cfg = BT_CONTROLLER_INIT_CONFIG_DEFAULT();
    esp_err_t err = esp_bt_controller_init(&cfg);
    if (err != ESP_OK) {
        BLUFI_ERROR("controller init %s", esp_err_to_name(err));
        return err;
    }
    err = esp_bt_controller_enable(ESP_BT_MODE_BLE);
    if (err != ESP_OK) {
        BLUFI_ERROR("controller enable %s", esp_err_to_name(err));
        esp_bt_controller_deinit();
        return err;
    }
    s_controller_up = true;
    return ESP_OK;
}

static void blufi_controller_deinit(void) {
    if (!s_controller_up) {
        return;
    }
    esp_err_t err = esp_bt_controller_disable();
    if (err != ESP_OK) {
        BLUFI_ERROR("controller disable %s", esp_err_to_name(err));
    }
    err = esp_bt_controller_deinit();
    if (err != ESP_OK) {
        BLUFI_ERROR("controller deinit %s", esp_err_to_name(err));
    }
    s_controller_up = false;
}

static esp_err_t net_blufi_host_init(void) {
    esp_err_t err = blufi_controller_init();
    if (err != ESP_OK) {
        return err;
    }

    err = esp_nimble_init();
    if (err) {
        BLUFI_ERROR("esp_nimble_init %s", esp_err_to_name(err));
        blufi_controller_deinit();
        return ESP_FAIL;
    }

    ble_hs_cfg.reset_cb = blufi_on_reset;
    ble_hs_cfg.sync_cb = blufi_on_sync;
    ble_hs_cfg.gatts_register_cb = esp_blufi_gatt_svr_register_cb;
    ble_hs_cfg.store_status_cb = ble_store_util_status_rr;
    ble_hs_cfg.sm_io_cap = 4;
    ble_hs_cfg.sm_sc = 0;

    int rc = esp_blufi_gatt_svr_init();
    if (rc != 0) {
        BLUFI_ERROR("gatt_svr_init rc=%d", rc);
        esp_nimble_deinit();
        blufi_controller_deinit();
        return ESP_FAIL;
    }

#if CONFIG_BT_NIMBLE_GAP_SERVICE
    rc = ble_svc_gap_device_name_set(s_dev_name);
    if (rc != 0) {
        BLUFI_ERROR("set name rc=%d", rc);
    }
#endif

    ble_store_config_init();
    esp_blufi_btc_init();

    err = esp_nimble_enable(blufi_host_task);
    if (err) {
        BLUFI_ERROR("esp_nimble_enable %s", esp_err_to_name(err));
        esp_blufi_btc_deinit();
        esp_nimble_deinit();
        blufi_controller_deinit();
        return ESP_FAIL;
    }
    return ESP_OK;
}

esp_err_t net_blufi_host_deinit(void) {
    esp_blufi_gatt_svr_deinit();
    esp_err_t ret = nimble_port_stop();
    if (ret == ESP_OK) {
        esp_nimble_deinit();
    }
    ret = esp_blufi_profile_deinit();
    esp_blufi_btc_deinit();
    blufi_controller_deinit();
    return ret;
}

esp_err_t net_blufi_host_and_cb_init(esp_blufi_callbacks_t* callbacks) {
    esp_err_t ret = esp_blufi_register_callbacks(callbacks);
    if (ret) {
        BLUFI_ERROR("register_callbacks %s", esp_err_to_name(ret));
        return ret;
    }
    return net_blufi_host_init();
}

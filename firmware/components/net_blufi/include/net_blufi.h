/**
 * @file net_blufi.h
 * @brief ESP BluFi（与微信小程序 / EspBlufi App 互通）Wi-Fi 配网。
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef void (*net_blufi_status_fn)(const char* text);
typedef void (*net_blufi_wake_fn)(void);
/** 按需拉起 Wi-Fi（扫网/连 AP 前调用）。返回 false 表示起不来。 */
typedef bool (*net_blufi_wifi_ready_fn)(void);

void net_blufi_set_status_cb(net_blufi_status_fn cb);
void net_blufi_set_wifi_ready_cb(net_blufi_wifi_ready_fn cb);
/** SDK callbacks wake the owner; only the radio owner may drain work or start/stop. */
void net_blufi_set_wake_cb(net_blufi_wake_fn cb);
void net_blufi_process(void);

/**
 * 启动 BluFi 广播。可先不启 Wi-Fi；扫网/连 AP 时再经 wifi_ready 回调挂载。
 * @param device_name 广播名，建议 BLUFI_ + 12 位 MAC
 */
bool net_blufi_start(const char* device_name);

bool net_blufi_connect_saved(void);

void net_blufi_stop(void);

bool net_blufi_active(void);
/** False after a timed-out shutdown: keep display/font/HTTP parked until reboot. */
bool net_blufi_resources_released(void);

#ifdef __cplusplus
}
#endif

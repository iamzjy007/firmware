/**
 * @file sys_radio.h
 * @brief 系统设置里的 Wi-Fi / 蓝牙开关，以及 BluFi 蓝牙配网（微信小程序 / EspBlufi）。
 *
 * 偏好写在 SD 的 sdr/system.cfg。
 * - 打开 Wi-Fi 并拿到 IP → 自动开局域网传书 HTTP
 * - 阅读中 → 只 stop Wi-Fi（保留驱动），并关掉 HTTP
 * - 系统设置关 Wi-Fi → 完全 deinit
 * - 蓝牙配网 → ESP BluFi（服务 UUID FFFF），设备名 BLUFI_XXXX
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

void sys_radio_init(void);

typedef enum {
    SYS_RADIO_WIFI_ON = 1,
    SYS_RADIO_WIFI_OFF,
    SYS_RADIO_BT_ON,
    SYS_RADIO_BT_OFF,
    SYS_RADIO_PROV_START,
    SYS_RADIO_PROV_STOP,
    SYS_RADIO_SUSPEND = 8,
} sys_radio_request_t;

typedef struct {
    bool wifi_on;
    bool bt_on;
    bool wifi_started;
    bool bt_started;
    bool prov_active;
    bool busy;
    bool resources_released;
    char wifi_text[24];
    char bt_text[24];
    char prov_name[24];
    char prov_status[64];
    uint32_t prov_seq;
    uint32_t state_seq;
} sys_radio_snapshot_t;

/** Nonblocking submission. No filesystem or radio work runs on the caller. */
bool sys_radio_request(sys_radio_request_t request, uint32_t* request_id);
/** False means unknown/expired ID. A command result does not mean DHCP completed. */
bool sys_radio_request_result(uint32_t request_id, bool* completed, bool* ok);
/** Coherent copy for UI/other tasks. Prefer this to the legacy string pointers. */
void sys_radio_snapshot(sys_radio_snapshot_t* out);
uint32_t sys_radio_state_seq(void);
/** False after a bounded BLE shutdown fails; do not restore EPD/fonts or open books. */
bool sys_radio_resources_released(void);

/**
 * 冷启动场景预留：开机尽早占住一块连续 INTERNAL/DMA，供 BluFi。
 * 开大书前必须 release，避免影响解压水位；配网 start 直前也会 release 交给控制器。
 * 预留不能替代资源预算；配网失败必须回滚并上报，不承诺固定连续块大小。
 */
void sys_radio_blufi_hold_acquire(void);
void sys_radio_blufi_hold_release(void);

bool sys_radio_wifi_on(void);
bool sys_radio_bt_on(void);
/** 射频是否已实际拉起（偏好为开但未 start 时为 false）。 */
bool sys_radio_wifi_started(void);
bool sys_radio_bt_started(void);

/** 底栏用的短状态：关 / 待启 / 开 / IP / 连接中 / 未配网 / 不足xxK */
const char* sys_radio_wifi_text(void);
const char* sys_radio_bt_text(void);

bool sys_radio_set_wifi(bool on);
bool sys_radio_set_bt(bool on);

/** False: radio/transfer did not stop; caller must not begin heavy allocation. */
bool sys_radio_suspend(void);
/** 按偏好拉起 Wi-Fi/BT。开机与进设置不要自动调用，以免碎片化片内堆导致 BluFi 失败。 */
void sys_radio_resume(void);

/** 屏保目录（SD 根下的文件夹名）和轮询间隔（分钟，默认 60）。dir 传 NULL 则只改时间。 */
void sys_radio_saver_get(char* dir, size_t n, int* minutes);
void sys_radio_saver_set(const char* dir, int minutes);

/**
 * BluFi 蓝牙配网（兼容安信可微信小程序 / 乐鑫 EspBlufi）。
 * 设备名见 sys_radio_prov_name()，格式 BLUFI_ + 12 位 STA MAC（无冒号），供小程序无感匹配。
 * 无需 PoP（BluFi 用 DH 协商，小程序可明文配网）。
 */
/** 仅刷新广播名（及未启动时的提示文案），不启 BLE；供配网页先画再 epd_deinit。 */
void sys_radio_refresh_prov_name(void);
bool sys_radio_start_prov(void);
void sys_radio_stop_prov(void);
bool sys_radio_prov_active(void);
const char* sys_radio_prov_name(void);
/** 兼容旧 UI：返回空串（BluFi 不用 PoP）。 */
const char* sys_radio_prov_pop(void);
const char* sys_radio_prov_status(void);
/** 状态变更序号，UI 可轮询以刷新墨水屏。 */
uint32_t sys_radio_prov_seq(void);

#ifdef __cplusplus
}
#endif

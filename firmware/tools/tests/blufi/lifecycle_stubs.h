#pragma once
#include "sdk_stubs.h"
#define BIT0 1u
#define BIT1 2u
#define BIT2 4u
#define BIT3 8u
#define BIT4 16u
#define pdPASS 1
#define configMAX_PRIORITIES 25
#define CONFIG_BT_NIMBLE_HOST_TASK_STACK_SIZE 4096
#define CONFIG_BT_NIMBLE_GAP_SERVICE 1
#define NIMBLE_CORE 0
#define ESP_ERR_TIMEOUT 0x107
#define ESP_BT_MODE_BLE 1
#define BT_STATUS_SUCCESS 0
#define BLE_HS_EALREADY 2
#define BLE_HS_EBUSY 3
#define BT_CONTROLLER_INIT_CONFIG_DEFAULT() ((esp_bt_controller_config_t){0})
typedef int esp_bt_controller_config_t;
typedef void* TaskHandle_t;
typedef uint32_t EventBits_t;
typedef struct {EventBits_t bits;} StaticEventGroup_t;
typedef StaticEventGroup_t* EventGroupHandle_t;
struct ble_npl_event {int dummy;};
struct ble_npl_eventq {int dummy;};
struct ble_hs_stop_listener {int dummy;};
struct {
 void(*reset_cb)(int),(*sync_cb)(void),(*gatts_register_cb)(void),(*store_status_cb)(void);
 int sm_io_cap,sm_sc;
} ble_hs_cfg;
static EventGroupHandle_t xEventGroupCreateStatic(StaticEventGroup_t* g){g->bits=0;return g;}
static EventBits_t xEventGroupSetBits(EventGroupHandle_t g,EventBits_t b){g->bits|=b;return g->bits;}
static void xEventGroupClearBits(EventGroupHandle_t g,EventBits_t b){g->bits&=~b;}
static EventBits_t xEventGroupGetBits(EventGroupHandle_t g){return g->bits;}
static EventBits_t xEventGroupWaitBits(EventGroupHandle_t,EventBits_t,int,int,unsigned);
static int xTaskCreatePinnedToCore(void(*)(void*),const char*,unsigned,void*,int,TaskHandle_t*,int);
static void vTaskDelete(void* task){(void)task;}
static struct ble_npl_eventq* nimble_port_get_dflt_eventq(void){return NULL;}
static struct ble_npl_event* ble_npl_eventq_get(struct ble_npl_eventq* q,unsigned wait){(void)q;(void)wait;return NULL;}
static void ble_npl_event_run(struct ble_npl_event* event){(void)event;}
static int esp_bt_controller_init(const esp_bt_controller_config_t* c){(void)c;return 0;}
static int esp_bt_controller_enable(int m){(void)m;return 0;}
static int esp_bt_controller_disable(void){return 0;}
static int esp_bt_controller_deinit(void){return 0;}
static int esp_nimble_init(void){return 0;}
static int esp_nimble_deinit(void);
static void esp_blufi_gatt_svr_deinit(void){}
static int esp_blufi_gatt_svr_init(void){return 0;}
static int ble_svc_gap_device_name_set(const char* n){(void)n;return 0;}
static void esp_blufi_gatt_svr_register_cb(void){}
static void ble_store_util_status_rr(void){}
static int esp_blufi_register_callbacks(esp_blufi_callbacks_t* c){(void)c;return 0;}
static int esp_blufi_profile_init(void);
static int esp_blufi_profile_deinit(void);
static int ble_hs_stop(struct ble_hs_stop_listener*,void(*)(int,void*),void*);
static int btc_init(void);
static void btc_deinit(void);
static void esp_blufi_btc_deinit(void);

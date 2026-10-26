#pragma once
#include <stdint.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <assert.h>
#define ESP_OK 0
#define ESP_FAIL -1
#define ESP_ERR_NO_MEM 0x101
#define ESP_ERR_INVALID_STATE 0x103
#define MALLOC_CAP_SPIRAM 1
#define MALLOC_CAP_8BIT 2
#define ESP_LOGI(tag, fmt, ...) do {(void)(tag); if (0) printf(fmt, ##__VA_ARGS__);} while (0)
#define ESP_LOGE(tag, fmt, ...) do {(void)(tag); if (0) printf(fmt, ##__VA_ARGS__);} while (0)
#define pdTRUE 1
#define pdFALSE 0
#define pdMS_TO_TICKS(ms) (ms)
#define portMAX_DELAY 0xffffffffu
#define WIFI_EVENT ((void*)1)
#define IP_EVENT ((void*)2)
#define ESP_EVENT_ANY_ID -1
#define WIFI_EVENT_STA_CONNECTED 1
#define WIFI_EVENT_STA_DISCONNECTED 2
#define WIFI_EVENT_SCAN_DONE 3
#define IP_EVENT_STA_GOT_IP 4
#define WIFI_AUTH_WPA2_PSK 3
#define WIFI_IF_STA 0
#define WIFI_MODE_STA 1
#define IPSTR "%u.%u.%u.%u"
#define IP2STR(ip) ((unsigned)((ip)->addr ? 192 : 0)),168u,1u,2u
#define ESP_BLUFI_INIT_OK 0
#define ESP_BLUFI_STA_CONN_SUCCESS 0
#define ESP_BLUFI_STA_NO_IP 1
#define ESP_BLUFI_STA_CONNECTING 2
#define ESP_BLUFI_STA_CONN_FAIL 3
#define ESP_BLUFI_DATA_FORMAT_ERROR 4
#define ESP_BLUFI_WIFI_SCAN_FAIL 5
typedef int esp_err_t;
typedef void* esp_event_base_t;
typedef int wifi_mode_t;
typedef int esp_blufi_error_state_t;
typedef struct { uint32_t addr; } ip4_addr_t;
typedef struct { ip4_addr_t ip; } esp_netif_ip_info_t;
typedef struct { esp_netif_ip_info_t ip_info; } ip_event_got_ip_t;
typedef struct {} esp_netif_t;
typedef struct { uint8_t bssid[6],ssid[33]; uint8_t ssid_len; } wifi_event_sta_connected_t;
typedef struct { int rssi; uint8_t reason; } wifi_event_sta_disconnected_t;
typedef struct { uint8_t bssid[6], ssid[33]; int rssi; } wifi_ap_record_t;
typedef struct { uint8_t ssid[33]; int rssi; } esp_blufi_ap_record_t;
typedef struct { struct { uint8_t bssid[6], ssid[32], password[64]; bool bssid_set; struct {int authmode;} threshold; } sta; } wifi_config_t;
typedef struct { uint8_t* ssid; uint8_t* bssid; int channel; bool show_hidden; } wifi_scan_config_t;
typedef struct {
 bool sta_max_conn_retry_set,sta_conn_rssi_set,sta_conn_end_reason_set,sta_bssid_set;
 int sta_max_conn_retry,sta_conn_rssi,sta_conn_end_reason;
 uint8_t sta_bssid[6],*sta_ssid,*sta_passwd;
 int sta_ssid_len,sta_passwd_len;
} esp_blufi_extra_info_t;
typedef enum {
 ESP_BLUFI_EVENT_INIT_FINISH, ESP_BLUFI_EVENT_DEINIT_FINISH, ESP_BLUFI_EVENT_BLE_CONNECT,
 ESP_BLUFI_EVENT_BLE_DISCONNECT, ESP_BLUFI_EVENT_SET_WIFI_OPMODE, ESP_BLUFI_EVENT_REQ_CONNECT_TO_AP,
 ESP_BLUFI_EVENT_REQ_DISCONNECT_FROM_AP, ESP_BLUFI_EVENT_REPORT_ERROR, ESP_BLUFI_EVENT_GET_WIFI_STATUS,
 ESP_BLUFI_EVENT_RECV_SLAVE_DISCONNECT_BLE, ESP_BLUFI_EVENT_RECV_STA_BSSID,
 ESP_BLUFI_EVENT_RECV_STA_SSID, ESP_BLUFI_EVENT_RECV_STA_PASSWD, ESP_BLUFI_EVENT_GET_WIFI_LIST,
 ESP_BLUFI_EVENT_RECV_CUSTOM_DATA
} esp_blufi_cb_event_t;
typedef union {
 struct {int state;} init_finish,report_error;
 struct {int op_mode;} wifi_mode;
 struct {uint8_t bssid[6];} sta_bssid;
 struct {uint8_t* ssid; unsigned ssid_len;} sta_ssid;
 struct {uint8_t* passwd; unsigned passwd_len;} sta_passwd;
 struct {uint8_t* data; unsigned data_len;} custom_data;
} esp_blufi_cb_param_t;
typedef struct {
 void (*event_cb)(esp_blufi_cb_event_t,esp_blufi_cb_param_t*);
 void (*negotiate_data_handler)(uint8_t*,int,uint8_t**,int*,bool*);
 int (*encrypt_func)(uint8_t,uint8_t*,int),(*decrypt_func)(uint8_t,uint8_t*,int);
 uint16_t (*checksum_func)(uint8_t,uint8_t*,int);
} esp_blufi_callbacks_t;
typedef struct { unsigned length,size,head,count; uint8_t* bytes; } StaticQueue_t;
typedef StaticQueue_t* QueueHandle_t;
static QueueHandle_t xQueueCreateStatic(unsigned length,unsigned size,uint8_t* bytes,StaticQueue_t* q) {
 *q=(StaticQueue_t){.length=length,.size=size,.bytes=bytes}; return q;
}
static int xQueueSend(QueueHandle_t q,const void* item,unsigned wait) {
 (void)wait; if(q->count==q->length)return pdFALSE;
 memcpy(q->bytes+((q->head+q->count)%q->length)*q->size,item,q->size); q->count++; return pdTRUE;
}
static int xQueueReceive(QueueHandle_t q,void* item,unsigned wait) {
 (void)wait; if(!q->count)return pdFALSE;
 memcpy(item,q->bytes+q->head*q->size,q->size);q->head=(q->head+1)%q->length;q->count--;return pdTRUE;
}
static void xQueueReset(QueueHandle_t q){q->head=q->count=0;}
static unsigned uxQueueMessagesWaiting(QueueHandle_t q){return q->count;}
static int64_t mock_time_us;
static int64_t esp_timer_get_time(void){return mock_time_us;}
static int allocation_fail;
static void* heap_caps_malloc(size_t size,int caps){(void)caps;if(allocation_fail){allocation_fail--;return NULL;}return malloc(size);}
static void* heap_caps_calloc(size_t n,size_t size,int caps){(void)caps;if(allocation_fail){allocation_fail--;return NULL;}return calloc(n,size);}
typedef void* esp_timer_handle_t;
typedef struct {void(*callback)(void*);const char* name;} esp_timer_create_args_t;
static int esp_timer_create(const esp_timer_create_args_t* a,esp_timer_handle_t* h){(void)a;*h=(void*)3;return 0;}
static int esp_timer_stop(esp_timer_handle_t h){(void)h;return 0;}
static int esp_timer_start_once(esp_timer_handle_t h,uint64_t us){(void)h;(void)us;return 0;}
static const char* esp_err_to_name(int err){(void)err;return "mock";}
static int esp_event_handler_register(void* base,int id,void(*fn)(void*,void*,int32_t,void*),void* arg){(void)base;(void)id;(void)fn;(void)arg;return 0;}
static int esp_event_handler_unregister(void* base,int id,void(*fn)(void*,void*,int32_t,void*)){(void)base;(void)id;(void)fn;return 0;}
static int driver_records=200,clear_count,scan_limit,send_list_count,error_count,host_stop_count,security_free_count,wifi_ready_count,wifi_connect_count;
static bool got_ip,linked,mock_host_stopped;
static wifi_config_t last_config;
static int esp_wifi_connect(void){wifi_connect_count++;return 0;}
static int esp_wifi_disconnect(void){return 0;}
static int esp_wifi_set_mode(int mode){(void)mode;return 0;}
static int esp_wifi_get_mode(int* mode){*mode=WIFI_MODE_STA;return 0;}
static int esp_wifi_set_config(int interface,const wifi_config_t* config){(void)interface;last_config=*config;return 0;}
static int esp_wifi_get_config(int interface,wifi_config_t* config){(void)interface;*config=last_config;return 0;}
static int esp_wifi_sta_get_ap_info(wifi_ap_record_t* ap){memset(ap,0,sizeof(*ap));strcpy((char*)ap->ssid,"connected");return linked?0:-1;}
static int esp_wifi_scan_start(const wifi_scan_config_t* scan,bool blocking){(void)scan;(void)blocking;return 0;}
static int esp_wifi_scan_stop(void){return 0;}
static int esp_wifi_clear_ap_list(void){clear_count++;driver_records=0;return 0;}
static int esp_wifi_scan_get_ap_records(uint16_t* count,wifi_ap_record_t* records){scan_limit=*count;if(*count>driver_records)*count=driver_records;memset(records,0,*count*sizeof(*records));return 0;}
static esp_netif_t* esp_netif_get_handle_from_ifkey(const char* key){(void)key;return (void*)4;}
static int esp_netif_get_ip_info(esp_netif_t* interface,esp_netif_ip_info_t* ip){(void)interface;ip->ip.addr=got_ip;return 0;}
static int esp_blufi_send_custom_data(uint8_t* data,int length){(void)data;(void)length;return 0;}
static int esp_blufi_send_wifi_conn_report(int mode,int state,int softap,const esp_blufi_extra_info_t* info){(void)mode;(void)state;(void)softap;(void)info;return 0;}
static int esp_blufi_send_wifi_list(int count,esp_blufi_ap_record_t* list){(void)list;send_list_count=count;return 0;}
static int esp_blufi_send_error_info(int error){(void)error;error_count++;return 0;}
static int esp_blufi_get_version(void){return 1;}
static void esp_blufi_adv_start(void){}
static void esp_blufi_adv_stop(void){}
static void esp_blufi_disconnect(void){}

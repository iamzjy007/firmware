/* Exercise the production protocol owner and SDK callback bridge with bounded queues. */
#include "sdk_stubs.h"
#include "../../../components/net_blufi/net_blufi.c"

static char last_status[96];
static int host_start_result;
static bool replenish;
static void status_cb(const char* text){snprintf(last_status,sizeof(last_status),"%s",text);}
static bool wifi_ready(void){
 wifi_ready_count++;
 if (replenish) {
  esp_blufi_cb_param_t param={.wifi_mode.op_mode=WIFI_MODE_STA};
  event_callback(ESP_BLUFI_EVENT_SET_WIFI_OPMODE,&param);
 }
 return true;
}
void blufi_security_prepare(void){}
esp_err_t blufi_security_init(void){return 0;}
void blufi_security_deinit(void){security_free_count++;}
void blufi_dh_negotiate_data_handler(uint8_t* d,int l,uint8_t** o,int* n,bool* f){(void)d;(void)l;(void)o;(void)n;(void)f;}
int blufi_aes_encrypt(uint8_t i,uint8_t* d,int l){(void)i;(void)d;return l;}
int blufi_aes_decrypt(uint8_t i,uint8_t* d,int l){(void)i;(void)d;return l;}
uint16_t blufi_crc_checksum(uint8_t i,uint8_t* d,int l){(void)i;(void)d;(void)l;return 0;}
void net_blufi_set_device_name(const char* name){(void)name;}
void net_blufi_host_profile_event(bool initialized,bool ok){(void)initialized;(void)ok;}
bool net_blufi_host_healthy(void){return true;}
esp_err_t net_blufi_host_and_cb_init(esp_blufi_callbacks_t* callbacks){
 mock_host_stopped=false;
 esp_blufi_cb_param_t param={.init_finish.state=ESP_BLUFI_INIT_OK};
 if(host_start_result==0)callbacks->event_cb(ESP_BLUFI_EVENT_INIT_FINISH,&param);
 return host_start_result;
}
esp_err_t net_blufi_host_deinit(void){host_stop_count++;mock_host_stopped=true;return 0;}
bool net_blufi_resources_released(void){return mock_host_stopped;}

static void event(esp_blufi_cb_event_t id){esp_blufi_cb_param_t p={0};event_callback(id,&p);}
static void start(void){assert(net_blufi_start("test"));event(ESP_BLUFI_EVENT_BLE_CONNECT);net_blufi_process();}
int main(void){
 net_blufi_set_status_cb(status_cb);net_blufi_set_wifi_ready_cb(wifi_ready);
 start();assert(wifi_ready_count==0);puts("PASS: BLE startup and connection do not eagerly initialize Wi-Fi");
 uint8_t ssid[]="original";
 esp_blufi_cb_param_t p={.sta_ssid={.ssid=ssid,.ssid_len=8}};
 event_callback(ESP_BLUFI_EVENT_RECV_STA_SSID,&p);memset(ssid,'X',8);
 assert(wifi_ready_count==0);net_blufi_process();
 assert(!strcmp((char*)last_config.sta.ssid,"original"));puts("PASS: callback credentials copied and dispatched only by owner");
 driver_records=200;clear_count=0;send_list_count=0;
 on_wifi(NULL,WIFI_EVENT,WIFI_EVENT_SCAN_DONE,NULL);net_blufi_process();
 assert(scan_limit==32&&send_list_count==32&&clear_count==1&&driver_records==0);puts("PASS: crowded scans bounded to 32 and driver records released");
 allocation_fail=1;clear_count=0;driver_records=200;
 on_wifi(NULL,WIFI_EVENT,WIFI_EVENT_SCAN_DONE,NULL);net_blufi_process();
 assert(clear_count==1&&driver_records==0&&error_count);puts("PASS: scan allocation failure releases driver records");
 linked=got_ip=true;ip_event_got_ip_t ip={.ip_info.ip.addr=1};
 on_wifi(NULL,IP_EVENT,IP_EVENT_STA_GOT_IP,&ip);net_blufi_process();net_blufi_stop();
 assert(!strcmp(last_status,"配网成功")&&mock_host_stopped);puts("PASS: successful result survives shutdown");
 int prior=wifi_ready_count;event(ESP_BLUFI_EVENT_GET_WIFI_STATUS);net_blufi_process();assert(wifi_ready_count==prior);
 puts("PASS: callbacks after shutdown cannot restart Wi-Fi");
 linked=got_ip=false;start();
 for(int i=0;i<BLUFI_EVENT_QUEUE_LENGTH+1;i++)event(ESP_BLUFI_EVENT_GET_WIFI_STATUS);
 prior=wifi_ready_count;net_blufi_process();assert(!net_blufi_active()&&wifi_ready_count==prior);
 assert(strstr(last_status,"过载"));puts("PASS: overload fails closed without executing queued Wi-Fi actions");
 start();event(ESP_BLUFI_EVENT_GET_WIFI_STATUS);net_blufi_stop();start();
 prior=wifi_ready_count;net_blufi_process();assert(wifi_ready_count==prior);net_blufi_stop();
 puts("PASS: shutdown and restart discard the previous generation");
 start();prior=wifi_ready_count;replenish=true;event(ESP_BLUFI_EVENT_SET_WIFI_OPMODE);
 net_blufi_process();assert(wifi_ready_count-prior==BLUFI_EVENT_QUEUE_LENGTH);
 assert(uxQueueMessagesWaiting(s_work)==1);replenish=false;net_blufi_stop();
 puts("PASS: continuously replenished peer queue yields after one bounded batch");
 start();s_sta_is_connecting=true;s_sta_connected=false;s_wifi_retry=0;schedule_wifi_retry();
 prior=wifi_connect_count;mock_time_us+=1499999;net_blufi_process();assert(wifi_connect_count==prior);
 mock_time_us++;net_blufi_process();assert(wifi_connect_count==prior+1);
 puts("PASS: owner retries only after the monotonic deadline");
 net_blufi_stop();start();prior=wifi_connect_count;mock_time_us+=2000000;net_blufi_process();
 assert(wifi_connect_count==prior);net_blufi_stop();
 puts("PASS: stop and restart cannot inherit an old retry deadline");
 host_start_result=ESP_ERR_NO_MEM;assert(!net_blufi_start("failed")&&!net_blufi_active());
 puts("PASS: failed host initialization does not report active");
 return 0;
}

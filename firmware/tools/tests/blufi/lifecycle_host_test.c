#include "lifecycle_stubs.h"
#include "../../../components/net_blufi/net_blufi_host.c"
static bool fail_task,fail_btc,fail_profile,timeout_stop;
static int host_frees,btc_frees;
void ble_store_config_init(void){}
static int btc_init(void){return fail_btc?1:0;}
static void btc_deinit(void){btc_frees++;}
static void esp_blufi_btc_deinit(void){btc_deinit();}
static int esp_nimble_deinit(void){host_frees++;return 0;}
static int esp_blufi_profile_init(void){if(fail_profile)return ESP_FAIL;net_blufi_host_profile_event(true,true);return 0;}
static int esp_blufi_profile_deinit(void){net_blufi_host_profile_event(false,true);return 0;}
static int xTaskCreatePinnedToCore(void(*fn)(void*),const char* n,unsigned stack,void* arg,int priority,TaskHandle_t* task,int core){
 (void)fn;(void)n;(void)stack;(void)arg;(void)priority;(void)core;
 if (fail_task) { return 0; }
 *task=(void*)5;blufi_on_sync();return pdPASS;
}
static int ble_hs_stop(struct ble_hs_stop_listener* l,void(*cb)(int,void*),void* arg){
 (void)l;if(!timeout_stop)cb(0,arg);return 0;
}
static EventBits_t xEventGroupWaitBits(EventGroupHandle_t g,EventBits_t bits,int clear,int all,unsigned wait){
 (void)clear;(void)all;(void)wait;
 if((bits&HOST_EXITED)&&__atomic_load_n(&s_exit_host,__ATOMIC_ACQUIRE))g->bits|=HOST_EXITED;
 return g->bits;
}
int main(int argc,char** argv){
 assert(argc==2);esp_blufi_callbacks_t callbacks={0};
 if(!strcmp(argv[1],"task")){
  fail_task=true;assert(net_blufi_host_and_cb_init(&callbacks)==ESP_ERR_NO_MEM);
  assert(net_blufi_resources_released()&&host_frees==1&&btc_frees==1);
  puts("PASS: actual task allocation failure rolls back without false success");
 }else if(!strcmp(argv[1],"btc")){
  fail_btc=true;assert(net_blufi_host_and_cb_init(&callbacks)==ESP_ERR_NO_MEM);
  assert(net_blufi_resources_released()&&host_frees==1&&btc_frees==1);
  puts("PASS: BTC allocation failure is returned and released instead of asserted");
 }else if(!strcmp(argv[1],"profile")){
  fail_profile=true;assert(net_blufi_host_and_cb_init(&callbacks)==ESP_ERR_TIMEOUT);
  assert(net_blufi_resources_released()&&host_frees==1&&btc_frees==1);
  puts("PASS: profile startup error waits for safe host exit and rolls back");
 }else if(!strcmp(argv[1],"timeout")){
  assert(net_blufi_host_and_cb_init(&callbacks)==ESP_OK);
  timeout_stop=true;assert(net_blufi_host_deinit()==ESP_ERR_TIMEOUT);
  assert(!net_blufi_resources_released()&&host_frees==0&&btc_frees==0);
  assert(net_blufi_host_and_cb_init(&callbacks)==ESP_ERR_INVALID_STATE);
  puts("PASS: stop timeout retains live resources and quarantines restart");
 }else{
  assert(net_blufi_host_and_cb_init(&callbacks)==ESP_OK);
  assert(!net_blufi_resources_released());
  assert(net_blufi_host_deinit()==ESP_OK&&net_blufi_resources_released());
  assert(host_frees==1&&btc_frees==1);
  assert(net_blufi_host_and_cb_init(&callbacks)==ESP_OK);
  assert(net_blufi_host_deinit()==ESP_OK&&net_blufi_resources_released());
  puts("PASS: complete startup/shutdown is repeatable");
 }
 return 0;
}

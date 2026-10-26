#include "security_stubs.h"
#include "../../../components/net_blufi/blufi_security.c"
void btc_blufi_report_error(esp_blufi_error_state_t error){(void)error;protocol_errors++;}
static void* encrypt_thread(void* arg){(void)arg;uint8_t data[16]={0};assert(blufi_aes_encrypt(1,data,16)==16);return NULL;}
static void* deinit_thread(void* arg){(void)arg;blufi_security_deinit();return NULL;}
int main(void){
 blufi_security_prepare();assert(blufi_security_init()==ESP_OK);
 uint8_t unnegotiated[16]={0};assert(blufi_aes_encrypt(1,unnegotiated,16)==-1);
 blufi_sec->key_ready=true; /* Isolate teardown synchronization after successful negotiation. */
 pthread_t crypt,release;pthread_create(&crypt,NULL,encrypt_thread,NULL);
 pthread_mutex_lock(&sync_mutex);while(!crypt_entered)pthread_cond_wait(&sync_cond,&sync_mutex);
 track_deinit=true;pthread_mutex_unlock(&sync_mutex);
 pthread_create(&release,NULL,deinit_thread,NULL);
 pthread_mutex_lock(&sync_mutex);while(!deinit_attempt)pthread_cond_wait(&sync_cond,&sync_mutex);
 assert(aes_frees==0);allow_crypto=true;pthread_cond_broadcast(&sync_cond);pthread_mutex_unlock(&sync_mutex);
 pthread_join(crypt,NULL);pthread_join(release,NULL);assert(aes_frees==1);
 uint8_t encrypted[16]={0};assert(blufi_aes_encrypt(1,encrypted,16)==-1);
 puts("PASS: security teardown waits for in-flight crypto and rejects post-stop crypto");
 track_deinit=false;assert(blufi_security_init()==ESP_OK);
 uint8_t* output=(void*)1;int output_len=99;bool need_free=true;
 uint8_t invalid[]={SEC_TYPE_DH_PARAM_LEN,0xff,0xff};
 blufi_dh_negotiate_data_handler(invalid,sizeof(invalid),&output,&output_len,&need_free);
 assert(output==NULL&&output_len==0&&!need_free&&protocol_errors==1);
 puts("PASS: malformed DH length leaves no output and reports an error");
 uint8_t length[]={SEC_TYPE_DH_PARAM_LEN,0,3};uint8_t params[]={SEC_TYPE_DH_PARAM_DATA,1,2,3};
 blufi_dh_negotiate_data_handler(length,sizeof(length),&output,&output_len,&need_free);
 blufi_dh_negotiate_data_handler(params,sizeof(params),&output,&output_len,&need_free);
 assert(output&&output_len==128&&!need_free);blufi_security_deinit();
 for(int i=0;i<output_len;i++)assert(output[i]==0x55);
 puts("PASS: negotiated reply remains valid after context teardown");
 return 0;
}

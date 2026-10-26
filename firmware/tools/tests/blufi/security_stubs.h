#pragma once
#include "sdk_stubs.h"
#include <pthread.h>
#define ESP_BLUFI_INIT_SECURITY_ERROR 10
#define ESP_BLUFI_DH_PARAM_ERROR 11
#define ESP_BLUFI_DH_MALLOC_ERROR 12
#define ESP_BLUFI_READ_PARAM_ERROR 13
#define ESP_BLUFI_MAKE_PUBLIC_ERROR 14
#define ESP_BLUFI_CALC_MD5_ERROR 15
#define MBEDTLS_AES_ENCRYPT 1
#define MBEDTLS_AES_DECRYPT 0
typedef pthread_mutex_t StaticSemaphore_t;
typedef pthread_mutex_t* SemaphoreHandle_t;
typedef struct {int ready;} mbedtls_aes_context;
typedef struct {int len;} mbedtls_dhm_context;
static bool deinit_attempt,crypt_entered,allow_crypto,track_deinit;
static int aes_frees,protocol_errors;
static pthread_mutex_t sync_mutex=PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t sync_cond=PTHREAD_COND_INITIALIZER;
static SemaphoreHandle_t xSemaphoreCreateMutexStatic(StaticSemaphore_t* storage){pthread_mutex_init(storage,NULL);return storage;}
static int xSemaphoreTake(SemaphoreHandle_t lock,unsigned wait){
 (void)wait;
 pthread_mutex_lock(&sync_mutex);
 if(track_deinit){deinit_attempt=true;pthread_cond_broadcast(&sync_cond);}
 pthread_mutex_unlock(&sync_mutex);
 pthread_mutex_lock(lock);return 1;
}
static void xSemaphoreGive(SemaphoreHandle_t lock){pthread_mutex_unlock(lock);}
static void esp_fill_random(unsigned char* output,size_t length){memset(output,0xa5,length);}
static void mbedtls_dhm_init(mbedtls_dhm_context* ctx){ctx->len=0;}
static void mbedtls_dhm_free(mbedtls_dhm_context* ctx){ctx->len=0;}
static void mbedtls_aes_init(mbedtls_aes_context* ctx){ctx->ready=1;}
static void mbedtls_aes_free(mbedtls_aes_context* ctx){ctx->ready=0;aes_frees++;}
static int mbedtls_dhm_read_params(mbedtls_dhm_context* ctx,uint8_t** p,uint8_t* end){(void)p;(void)end;ctx->len=128;return 0;}
static int mbedtls_dhm_get_len(const mbedtls_dhm_context* ctx){return ctx->len;}
static int mbedtls_dhm_make_public(mbedtls_dhm_context* ctx,int len,uint8_t* output,int capacity,int(*random)(void*,unsigned char*,size_t),void* state){
 (void)ctx;(void)len;(void)random;(void)state;memset(output,0x55,capacity);return 0;
}
static int mbedtls_dhm_calc_secret(mbedtls_dhm_context* ctx,uint8_t* output,int capacity,size_t* length,int(*random)(void*,unsigned char*,size_t),void* state){
 (void)ctx;(void)random;(void)state;memset(output,0xaa,capacity);*length=16;return 0;
}
static int mbedtls_md5(const uint8_t* input,size_t length,uint8_t* output){(void)input;(void)length;memset(output,0x5a,16);return 0;}
static int mbedtls_aes_setkey_enc(mbedtls_aes_context* ctx,const uint8_t* key,unsigned bits){(void)ctx;(void)key;(void)bits;return 0;}
static int mbedtls_aes_crypt_cfb128(mbedtls_aes_context* ctx,int mode,size_t length,size_t* offset,uint8_t* iv,const uint8_t* input,uint8_t* output){
 (void)mode;(void)length;(void)offset;(void)iv;(void)input;(void)output;
 pthread_mutex_lock(&sync_mutex);crypt_entered=true;pthread_cond_broadcast(&sync_cond);
 while(!allow_crypto)pthread_cond_wait(&sync_cond,&sync_mutex);
 assert(ctx->ready==1);pthread_mutex_unlock(&sync_mutex);return 0;
}
static uint16_t esp_crc16_be(uint16_t seed,const uint8_t* data,size_t length){(void)data;(void)length;return seed;}

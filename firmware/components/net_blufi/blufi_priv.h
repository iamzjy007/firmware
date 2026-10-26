#pragma once

#include "esp_err.h"
#include "esp_blufi_api.h"

#define BLUFI_TAG "net_blufi"
#define BLUFI_INFO(fmt, ...)  ESP_LOGI(BLUFI_TAG, fmt, ##__VA_ARGS__)
#define BLUFI_ERROR(fmt, ...) ESP_LOGE(BLUFI_TAG, fmt, ##__VA_ARGS__)

void blufi_dh_negotiate_data_handler(uint8_t* data, int len, uint8_t** output_data, int* output_len, bool* need_free);
int blufi_aes_encrypt(uint8_t iv8, uint8_t* crypt_data, int crypt_len);
int blufi_aes_decrypt(uint8_t iv8, uint8_t* crypt_data, int crypt_len);
uint16_t blufi_crc_checksum(uint8_t iv8, uint8_t* data, int len);

void blufi_security_prepare(void);
esp_err_t blufi_security_init(void);
void blufi_security_deinit(void);

esp_err_t net_blufi_host_and_cb_init(esp_blufi_callbacks_t* callbacks);
esp_err_t net_blufi_host_deinit(void);
void net_blufi_set_device_name(const char* name);
void net_blufi_host_profile_event(bool initialized, bool ok);
bool net_blufi_host_healthy(void);

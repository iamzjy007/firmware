#include <stdio.h>
#include <stdbool.h>
#include "driver/gpio.h"
#include "esp_psram.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "sdkconfig.h"
#if !CONFIG_IDF_TARGET_ESP32S3 || CONFIG_BOARD_SELLER_V7_PWR_EN_GPIO!=46 || !CONFIG_SPIRAM_MODE_OCT || CONFIG_SPIRAM_SPEED != 80 || CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ != 240 || !CONFIG_APP_MODE_SCAN_DRY
#error This probe is only for the GPIO46-active-high S3 N16R8 seller V7 board
#endif
bool qy_dry_run(void);
static bool epd_off(void) {
    const gpio_num_t pin = GPIO_NUM_46;
    gpio_hold_dis(pin);
    // Preload the latch before enabling the output. Enable readback on this pad.
    if (gpio_set_level(pin,0)!=ESP_OK) return false;
    const gpio_config_t cfg = {.pin_bit_mask=1ULL<<46, .mode=GPIO_MODE_INPUT_OUTPUT,
       .pull_up_en=GPIO_PULLUP_DISABLE, .pull_down_en=GPIO_PULLDOWN_ENABLE,
       .intr_type=GPIO_INTR_DISABLE};
    if(gpio_config(&cfg)!=ESP_OK || gpio_set_level(pin,0)!=ESP_OK) return false;
    return gpio_get_level(pin)==0;
}
void app_main(void) {
    if(!epd_off()){puts("QY,STOP,GPIO46");return;}
#ifdef CONFIG_APP_BUILD_TYPE_RAM
    const char *variant="RAM";
#else
    const char *variant="FLASH";
#endif
    printf("QY,SELLER_V7,%s,GPIO46=LOW,PSRAM=%u,UART=115200\n",variant,
        (unsigned)esp_psram_get_size());
    if(!esp_psram_is_initialized() || esp_psram_get_size()!=8*1024*1024) {
        puts("QY,STOP,PSRAM");return;
    }
    fflush(stdout);
    vTaskDelay(pdMS_TO_TICKS(700));
    if(gpio_get_level(GPIO_NUM_46)!=0){puts("QY,STOP,GPIO46");return;}
    int64_t begin=esp_timer_get_time();
    bool ok=qy_dry_run();
    int off=gpio_get_level(GPIO_NUM_46)==0;
    printf("QY,elapsed_ms=%u,GPIO46=%s\n",(unsigned)((esp_timer_get_time()-begin)/1000),off?"LOW":"ERROR");
    printf("QY,internal_test=%s,physical_timing=NOT_TESTED\n",ok&&off?"OK":"FAIL");
    fflush(stdout);
}

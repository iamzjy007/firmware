// Low-voltage factory bring-up. Deliberately never enables the EPD high rails.
// This is separate from, and does not replace, the existing seller-board app.
#include <stdio.h>
#include <inttypes.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "driver/gpio.h"
#include "driver/i2c_master.h"
#include "driver/spi_common.h"
#include "driver/sdspi_host.h"
#include "esp_adc/adc_oneshot.h"
#include "esp_log.h"
#include "esp_sleep.h"
#include "esp_timer.h"
#include "esp_vfs_fat.h"
#include "sdmmc_cmd.h"
#include "cap1206.h"

static const char *TAG="touch5_test";
static i2c_master_dev_handle_t pca;
static esp_err_t pca_write(uint8_t reg,uint8_t value) {
    uint8_t data[]={reg,value};return i2c_master_transmit(pca,data,2,100);
}
static void sd_test(void) {
    sdmmc_host_t host=SDSPI_HOST_DEFAULT();host.max_freq_khz=10000;
    spi_bus_config_t bus={.mosi_io_num=19,.miso_io_num=3,.sclk_io_num=46,
        .quadwp_io_num=-1,.quadhd_io_num=-1,.max_transfer_sz=4096};
    ESP_ERROR_CHECK(spi_bus_initialize(host.slot,&bus,SDSPI_DEFAULT_DMA));
    sdspi_device_config_t slot=SDSPI_DEVICE_CONFIG_DEFAULT();slot.gpio_cs=0;slot.host_id=host.slot;
    esp_vfs_fat_sdmmc_mount_config_t mount={.format_if_mount_failed=false,.max_files=2,.allocation_unit_size=16384};
    sdmmc_card_t *card=NULL;
    esp_err_t err=esp_vfs_fat_sdspi_mount("/sd",&host,&slot,&mount,&card);
    if (err==ESP_OK) {
        sdmmc_card_print_info(stdout,card);
        ESP_ERROR_CHECK(esp_vfs_fat_sdcard_unmount("/sd",card));
    } else ESP_LOGW(TAG,"SD absent or mount failed: %s (no format performed)",esp_err_to_name(err));
    ESP_ERROR_CHECK(spi_bus_free(host.slot));
}
static void battery_test(void) {
    adc_oneshot_unit_handle_t adc;
    adc_oneshot_unit_init_cfg_t unit={.unit_id=ADC_UNIT_1};
    ESP_ERROR_CHECK(adc_oneshot_new_unit(&unit,&adc));
    adc_oneshot_chan_cfg_t cfg={.bitwidth=ADC_BITWIDTH_12,.atten=ADC_ATTEN_DB_12};
    ESP_ERROR_CHECK(adc_oneshot_config_channel(adc,ADC_CHANNEL_0,&cfg)); // GPIO1
    int raw=0;ESP_ERROR_CHECK(adc_oneshot_read(adc,ADC_CHANNEL_0,&raw));
    ESP_LOGI(TAG,"Battery GPIO1 raw=%d; calibrated millivolts must be multiplied by 830/150",raw);
    ESP_ERROR_CHECK(adc_oneshot_del_unit(adc));
}
static const char *key_name(uint8_t key) {
    switch (key) {
      case 0x02:return "PREV";case 0x04:return "NEXT";case 0x08:return "OK";
      case 0x10:return "BACK";case 0x20:return "HOME/WAKE";default:return "NONE/MULTI";
    }
}
void app_main(void) {
    i2c_master_bus_handle_t bus;
    i2c_master_bus_config_t cfg={.i2c_port=I2C_NUM_0,.sda_io_num=39,.scl_io_num=40,
        .clk_source=I2C_CLK_SRC_DEFAULT,.glitch_ignore_cnt=7};
    ESP_ERROR_CHECK(i2c_new_master_bus(&cfg,&bus));
    ESP_ERROR_CHECK(i2c_master_probe(bus,0x20,100));
    i2c_device_config_t pcfg={.dev_addr_length=I2C_ADDR_BIT_LEN_7,.device_address=0x20,.scl_speed_hz=100000};
    ESP_ERROR_CHECK(i2c_master_bus_add_device(bus,&pcfg,&pca));
    // Set output latches BEFORE directions. OE/MODE/PWRUP/VCOM_CTRL/WAKEUP low.
    ESP_ERROR_CHECK(pca_write(2,0));ESP_ERROR_CHECK(pca_write(3,0));
    ESP_ERROR_CHECK(pca_write(6,0));ESP_ERROR_CHECK(pca_write(7,0xc0));
    ESP_LOGI(TAG,"PCA9535 found; all EPD controls OFF. Keep panel disconnected for first test.");
    cap1206_t touch={0};ESP_ERROR_CHECK(cap1206_init(&touch,bus,0x20));
    ESP_LOGI(TAG,"CAP1206-1 found at 0x28. Do not touch while calibration settles.");
    gpio_config_t irq={.pin_bit_mask=1ULL<<TOUCH5_IRQ_GPIO,.mode=GPIO_MODE_INPUT};
    ESP_ERROR_CHECK(gpio_config(&irq));
    sd_test();battery_test();vTaskDelay(pdMS_TO_TICKS(600));
    uint8_t candidate=0,stable=0;int64_t changed=0,pressed=0;bool long_sent=false;
    bool discard_until_release=esp_sleep_get_wakeup_cause()==ESP_SLEEP_WAKEUP_EXT1;
    while (true) {
        uint8_t raw=0,noise=0;
        ESP_ERROR_CHECK(cap1206_read(&touch,&raw,&noise));
        int64_t now=esp_timer_get_time()/1000;
        // Reject multiple fingers and noisy measurements; require 40ms stability.
        if (noise || (raw && (raw&(raw-1)))) raw=0;
        if (discard_until_release) {if (!raw)discard_until_release=false;else raw=0;}
        if (raw!=candidate) {candidate=raw;changed=now;}
        if (now-changed>=40 && stable!=candidate) {
            if (stable && !long_sent)ESP_LOGI(TAG,"SHORT %s",key_name(stable));
            stable=candidate;pressed=now;long_sent=false;
            if(stable)ESP_LOGI(TAG,"DOWN %s",key_name(stable));
        }
        if (stable && !long_sent && now-pressed>=2000) {
            long_sent=true;ESP_LOGI(TAG,"LONG %s",key_name(stable));
            if(stable==0x20) {
                // Enter sleep after release so the triggering touch cannot
                // immediately wake the ESP32 again.
                do {vTaskDelay(pdMS_TO_TICKS(30));ESP_ERROR_CHECK(cap1206_read(&touch,&raw,NULL));} while(raw);
                ESP_ERROR_CHECK(cap1206_standby_home(&touch));
                ESP_ERROR_CHECK(esp_sleep_enable_ext1_wakeup(1ULL<<TOUCH5_IRQ_GPIO,ESP_EXT1_WAKEUP_ANY_LOW));
                vTaskDelay(pdMS_TO_TICKS(160));
                if(gpio_get_level(TOUCH5_IRQ_GPIO)==0) {ESP_ERROR_CHECK(cap1206_active(&touch));stable=0;continue;}
                ESP_LOGI(TAG,"Deep sleep; HOME wakes. EPD rails remain OFF.");
                esp_deep_sleep_start();
            }
        }
        vTaskDelay(pdMS_TO_TICKS(20));
    }
}

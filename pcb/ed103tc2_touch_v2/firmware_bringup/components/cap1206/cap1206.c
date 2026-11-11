#include "cap1206.h"
#include "esp_check.h"

static const char *TAG = "cap1206";
static esp_err_t rd(cap1206_t *c, uint8_t r, uint8_t *v) {
    return i2c_master_transmit_receive(c->dev, &r, 1, v, 1, 100);
}
static esp_err_t wr(cap1206_t *c, uint8_t r, uint8_t v) {
    uint8_t data[] = {r, v};
    return i2c_master_transmit(c->dev, data, sizeof(data), 100);
}
esp_err_t cap1206_init(cap1206_t *c, i2c_master_bus_handle_t bus, uint8_t threshold) {
    if (!c || !bus || !threshold || threshold > 127) return ESP_ERR_INVALID_ARG;
    i2c_device_config_t cfg = {.dev_addr_length=I2C_ADDR_BIT_LEN_7,
        .device_address=0x28, .scl_speed_hz=100000};
    ESP_RETURN_ON_ERROR(i2c_master_bus_add_device(bus, &cfg, &c->dev),TAG,"add device");
    uint8_t product, manufacturer;
    esp_err_t err=rd(c,0xfd,&product);
    if (err==ESP_OK) err=rd(c,0xfe,&manufacturer);
    if (err!=ESP_OK || product!=0x67 || manufacturer!=0x5d) {
        i2c_master_bus_rm_device(c->dev); c->dev=NULL;
        return err==ESP_OK ? ESP_ERR_NOT_FOUND : err;
    }
    ESP_RETURN_ON_ERROR(wr(c,0x00,0),TAG,"active");
    ESP_RETURN_ON_ERROR(wr(c,0x1f,0x2f),TAG,"sensitivity default");
    ESP_RETURN_ON_ERROR(wr(c,0x21,TOUCH5_ACTIVE_MASK),TAG,"five inputs");
    ESP_RETURN_ON_ERROR(wr(c,0x27,TOUCH5_ACTIVE_MASK),TAG,"five interrupts");
    ESP_RETURN_ON_ERROR(wr(c,0x28,0),TAG,"software repeats");
    ESP_RETURN_ON_ERROR(wr(c,0x2a,0x80),TAG,"block multi-touch");
    for (int ch=1; ch<=5; ++ch)
        ESP_RETURN_ON_ERROR(wr(c,0x30+ch,threshold),TAG,"threshold");
    ESP_RETURN_ON_ERROR(wr(c,0x26,TOUCH5_ACTIVE_MASK),TAG,"recalibrate");
    return ESP_OK;
}
esp_err_t cap1206_read(cap1206_t *c, uint8_t *keys, uint8_t *noise) {
    if (!c || !c->dev || !keys) return ESP_ERR_INVALID_ARG;
    uint8_t ctrl;
    ESP_RETURN_ON_ERROR(rd(c,0x00,&ctrl),TAG,"control");
    // Clear latched status before polling so released keys do not remain stuck.
    ESP_RETURN_ON_ERROR(wr(c,0x00,ctrl & ~1u),TAG,"clear interrupt");
    ESP_RETURN_ON_ERROR(rd(c,0x03,keys),TAG,"status");
    *keys &= TOUCH5_ACTIVE_MASK;
    if (noise) ESP_RETURN_ON_ERROR(rd(c,0x0a,noise),TAG,"noise");
    return ESP_OK;
}
esp_err_t cap1206_active(cap1206_t *c) {
    return wr(c,0x00,0);
}
esp_err_t cap1206_standby_home(cap1206_t *c) {
    ESP_RETURN_ON_ERROR(wr(c,0x40,TOUCH5_WAKE_MASK),TAG,"home-only standby");
    // One sample, 320us sampling, 140ms standby scan period. This is a
    // bring-up starting point, not a measured whole-device current guarantee.
    ESP_RETURN_ON_ERROR(wr(c,0x41,0x03),TAG,"standby scan");
    ESP_RETURN_ON_ERROR(wr(c,0x42,0x02),TAG,"standby sensitivity");
    ESP_RETURN_ON_ERROR(wr(c,0x43,0x20),TAG,"standby threshold");
    return wr(c,0x00,0x20); // STBY bit5, not DSLEEP (which disables sensing).
}

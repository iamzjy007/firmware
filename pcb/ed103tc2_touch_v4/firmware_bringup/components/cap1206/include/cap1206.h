#pragma once
#include <stdint.h>
#include "driver/i2c_master.h"
#include "esp_err.h"

#define TOUCH5_ACTIVE_MASK 0x3e
#define TOUCH5_WAKE_MASK   0x20
#define TOUCH5_IRQ_GPIO    20

typedef struct { i2c_master_dev_handle_t dev; } cap1206_t;
// The caller owns the I2C bus. Share the SAME handle with EPDiy, not a second
// driver instance on the same GPIOs. Thresholds require overlay-specific tuning.
esp_err_t cap1206_init(cap1206_t *cap, i2c_master_bus_handle_t bus, uint8_t threshold);
esp_err_t cap1206_read(cap1206_t *cap, uint8_t *keys, uint8_t *noise);
esp_err_t cap1206_active(cap1206_t *cap);
esp_err_t cap1206_standby_home(cap1206_t *cap);

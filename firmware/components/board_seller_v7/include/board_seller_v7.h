/**
 * @file board_seller_v7.h
 * @brief 卖家版 epdiy V7 开发板（ESP32-S3 R8N16，无 PCA9555）板级定义。
 *
 * 用法：
 *   epd_init(&epd_board_seller_v7, &ED103TC2, EPD_LUT_64K);
 */
#pragma once

#include <stdbool.h>
#include "epd_board.h"

#ifdef __cplusplus
extern "C" {
#endif

/// 板级定义对象，传给 epd_init()。
extern const EpdBoardDefinition epd_board_seller_v7;

/// 上电后 TPS65185 是否在 I2C 上应答（仅在 CONFIG_BOARD_SELLER_V7_USE_TPS_I2C 打开时才可能为 true）。
bool board_seller_v7_tps_present(void);

/// 当前板级记录的 VCOM 设定值（mV，正值表示 -x.xx V）。
int board_seller_v7_get_vcom_mv(void);

/** 强制拉低 PWR_EN 并 gpio_hold，退出配网后灭白灯。 */
void board_seller_v7_force_poweroff(void);

#ifdef __cplusplus
}
#endif

/**
 * @file display_ed103tc2.h
 * @brief E Ink ED103TC2（10.3" 1872x1404, Carta 1200, 16-bit 并口）屏定义。
 *
 * 用法：
 *   epd_init(&epd_board_seller_v7, &ED103TC2, EPD_LUT_64K);
 *
 * 波形、总线速度、镜像等由 menuconfig -> "ED103TC2 10.3-inch display" 配置。
 */
#pragma once

#include "epd_display.h"

#ifdef __cplusplus
extern "C" {
#endif

extern const EpdDisplay_t ED103TC2;

/// 返回当前编译选中的波形名字（用于串口打印）。
const char* ed103tc2_waveform_name(void);

#ifdef __cplusplus
}
#endif

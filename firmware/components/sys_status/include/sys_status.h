/**
 * @file sys_status.h
 * @brief 书单状态栏：时钟 + 电池电量。
 */
#pragma once

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/** 初始化电池 ADC（可重复调用）。失败也不影响时钟显示。 */
void sys_status_init(void);

/**
 * 格式化为 "HH:MM  NN%"；无有效电量时为 "HH:MM  --%"。
 * 系统时间未校准时 HH:MM 用上电运行时间。
 */
void sys_status_format(char* buf, size_t buflen);

#ifdef __cplusplus
}
#endif

/**
 * @file buttons_adc.h
 * @brief 卖家板 IO19 电阻分压三键（ADC）扫描。
 *
 * 实测：键3→UP(917) 键2→DOWN(1883) 键1→SELECT(2629)
 * 短按在松开时触发；长按在按住超过阈值后触发一次（不再触发短按）。
 * 长按之后若继续按住 UP/DOWN，会按间隔重复调用 on_repeat。
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    BTN_NONE = 0,
    BTN_UP,
    BTN_DOWN,
    BTN_SELECT,
} buttons_id_t;

typedef void (*buttons_event_cb_t)(buttons_id_t id, void* user);

typedef struct {
    buttons_event_cb_t on_press;      // 短按（松开且未达长按）
    buttons_event_cb_t on_long_press; // 长按一次，可为 NULL
    buttons_event_cb_t on_repeat;     // 长按后按住 UP/DOWN 的连发，可为 NULL
    buttons_event_cb_t on_release;    // 松开，可为 NULL
    void* user;
} buttons_adc_config_t;

bool buttons_adc_start(const buttons_adc_config_t* cfg);

int buttons_adc_last_raw(void);

buttons_id_t buttons_adc_current(void);

const char* buttons_id_name(buttons_id_t id);

#ifdef __cplusplus
}
#endif

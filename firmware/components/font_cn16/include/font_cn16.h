/**
 * @file font_cn16.h
 * @brief 16x16 点阵中英文字体，可按像素字号最近邻放大绘制。
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/** 可选字号档位见 font_render；内置点阵也可放大。 */
#define FONT_CN16_PX_MIN 20
#define FONT_CN16_PX_MAX 72
#define FONT_CN16_PX_DEFAULT 50

bool font_cn16_init(void);
void font_cn16_deinit(void);
bool font_cn16_ready(void);

int font_cn16_get_px(void);
/** 设置字号，自动夹到 [MIN,MAX] 且为偶数优先；返回实际字号。 */
int font_cn16_set_px(int px);
/** 增大/减小一档（档位：20,24,28,32,36,40,48）。返回实际字号。 */
int font_cn16_bump_px(int delta_steps);

int font_cn16_line_height(void);
int font_cn16_glyph_width(uint32_t codepoint);

int font_cn16_draw_utf8(
    uint8_t* fb,
    int cursor_x,
    int cursor_y,
    int max_x,
    int max_y,
    const char* utf8,
    uint8_t fg_color
);

int font_cn16_draw_line(
    uint8_t* fb, int x, int y, int max_x, const char* utf8, uint8_t fg_color
);

#ifdef __cplusplus
}
#endif

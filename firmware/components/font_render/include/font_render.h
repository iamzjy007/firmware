/**
 * @file font_render.h
 * @brief 统一文字渲染：默认 Flash 内置雅黑，也可改用 SD 上的 TTF。
 *
 * 字号是运行时样式参数，不会为每个字号再生成一份字库占用 Flash。
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define FONT_RENDER_PX_DEFAULT 50
#define FONT_RENDER_PX_MIN 20
#define FONT_RENDER_PX_MAX 72

bool font_render_init(void);
void font_render_deinit(void);

/** 加载 SD 上的 .ttf/.otf；失败保留原字体。成功后默认字号可再 set。 */
bool font_render_load_file(const char* path);

/** 回到 Flash 内置雅黑（会加载 FreeType；开书前再调，避免开机碎片化片内堆）。 */
void font_render_use_builtin(void);

/** 释放字形缓存等可再生内存，保留当前字体。开新书前调用。 */
void font_render_purge_cache(void);

/**
 * 蓝牙配网前最大腾内存：卸掉 FreeType（含内置雅黑/SD 字体），改用点阵字。
 * 配网结束后调用 font_render_unpark_after_radio() 恢复。
 */
void font_render_park_for_radio(void);
void font_render_unpark_after_radio(void);

bool font_render_is_ttf(void);
const char* font_render_name(void);  // 当前字体显示名

int font_render_get_px(void);
int font_render_set_px(int px);
int font_render_bump_px(int delta_steps);

int font_render_line_height(void);
int font_render_glyph_width(uint32_t codepoint);

int font_render_draw_line(
    uint8_t* fb, int x, int y, int max_x, const char* utf8, uint8_t fg_color
);

#ifdef __cplusplus
}
#endif

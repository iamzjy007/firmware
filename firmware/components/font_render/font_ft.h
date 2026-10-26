/**
 * @file font_ft.h
 * @brief FreeType 内部接口（font_render 使用）。
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

bool font_ft_load(const char* path, int pixel_height);
bool font_ft_load_mem(const uint8_t* data, size_t len, int pixel_height, const char* name);
void font_ft_unload(void);
/** 丢掉字形/字宽缓存，保留已加载的字体文件。换书前可回收约 1MB+。 */
void font_ft_purge_cache(void);
/** 当前 SD 字体路径；内置字体或未加载时返回 NULL。 */
const char* font_ft_path(void);
bool font_ft_ok(void);
bool font_ft_set_px(int pixel_height);
int font_ft_get_px(void);
int font_ft_line_height(void);
int font_ft_glyph_width(uint32_t codepoint);
int font_ft_draw_line(uint8_t* fb, int x, int y, int max_x, const char* utf8, uint8_t fg);
const char* font_ft_name(void);

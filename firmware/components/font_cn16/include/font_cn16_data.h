#pragma once
#include <stdint.h>
#include <stddef.h>
#ifdef __cplusplus
extern "C" {
#endif
#define FONT_CN16_SIZE 16
#define FONT_CN16_GLYPH_BYTES 32
extern const uint16_t font_cn16_count;
extern const uint16_t font_cn16_codepoints[];
/* EMBED_FILES: font_cn16_bitmaps.bin */
extern const uint8_t _binary_font_cn16_bitmaps_bin_start[];
extern const uint8_t _binary_font_cn16_bitmaps_bin_end[];
#ifdef __cplusplus
}
#endif

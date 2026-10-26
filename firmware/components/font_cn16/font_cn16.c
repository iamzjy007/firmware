/**
 * @file font_cn16.c
 * @brief 16x16 点阵 + 最近邻缩放到当前字号。
 */
#include "font_cn16.h"
#include "font_cn16_data.h"

#include <stdlib.h>
#include <string.h>
#include <esp_log.h>
#include "epdiy.h"

static const char* TAG = "font_cn16";
static const uint8_t* s_bitmaps;
static bool s_ready;
static int s_px = FONT_CN16_PX_DEFAULT;

static const int s_steps[] = { 20, 24, 28, 32, 36, 40, 44, 48, 50, 56, 64, 72 };
#define N_STEPS ((int)(sizeof(s_steps) / sizeof(s_steps[0])))

bool font_cn16_ready(void) {
    return s_ready;
}

int font_cn16_get_px(void) {
    return s_px;
}

static int clamp_to_step(int px) {
    int best = s_steps[0];
    int best_d = abs(px - best);
    for (int i = 1; i < N_STEPS; i++) {
        int d = abs(px - s_steps[i]);
        if (d < best_d) {
            best_d = d;
            best = s_steps[i];
        }
    }
    return best;
}

int font_cn16_set_px(int px) {
    s_px = clamp_to_step(px);
    ESP_LOGI(TAG, "font px=%d", s_px);
    return s_px;
}

int font_cn16_bump_px(int delta_steps) {
    int idx = 0;
    for (int i = 0; i < N_STEPS; i++) {
        if (s_steps[i] == s_px) {
            idx = i;
            break;
        }
    }
    idx += delta_steps;
    if (idx < 0) {
        idx = 0;
    }
    if (idx >= N_STEPS) {
        idx = N_STEPS - 1;
    }
    s_px = s_steps[idx];
    ESP_LOGI(TAG, "font px=%d (step %d)", s_px, idx);
    return s_px;
}

int font_cn16_line_height(void) {
    return s_px + (s_px / 5) + 2;
}

int font_cn16_glyph_width(uint32_t codepoint) {
    return (codepoint < 0x80) ? (s_px / 2) : s_px;
}

bool font_cn16_init(void) {
    if (s_ready) {
        return true;
    }
    s_bitmaps = _binary_font_cn16_bitmaps_bin_start;
    size_t n = (size_t)(_binary_font_cn16_bitmaps_bin_end - _binary_font_cn16_bitmaps_bin_start);
    size_t need = (size_t)font_cn16_count * FONT_CN16_GLYPH_BYTES;
    if (n < need) {
        ESP_LOGE(TAG, "embed size %u < need %u", (unsigned)n, (unsigned)need);
        return false;
    }
    s_px = FONT_CN16_PX_DEFAULT;
    s_ready = true;
    ESP_LOGI(TAG, "ready: %u glyphs, default px=%d", font_cn16_count, s_px);
    return true;
}

void font_cn16_deinit(void) {
    s_ready = false;
    s_bitmaps = NULL;
}

static int find_glyph(uint32_t cp) {
    int lo = 0, hi = (int)font_cn16_count - 1;
    while (lo <= hi) {
        int mid = (lo + hi) / 2;
        uint16_t v = font_cn16_codepoints[mid];
        if (v == cp) {
            return mid;
        }
        if (v < cp) {
            lo = mid + 1;
        } else {
            hi = mid - 1;
        }
    }
    return -1;
}

static uint32_t utf8_next(const char** p) {
    const uint8_t* s = (const uint8_t*)*p;
    if (*s == 0) {
        return 0;
    }
    uint32_t cp;
    if (s[0] < 0x80) {
        cp = s[0];
        *p += 1;
    } else if ((s[0] & 0xE0) == 0xC0 && s[1]) {
        cp = ((s[0] & 0x1F) << 6) | (s[1] & 0x3F);
        *p += 2;
    } else if ((s[0] & 0xF0) == 0xE0 && s[1] && s[2]) {
        cp = ((s[0] & 0x0F) << 12) | ((s[1] & 0x3F) << 6) | (s[2] & 0x3F);
        *p += 3;
    } else if ((s[0] & 0xF8) == 0xF0 && s[1] && s[2] && s[3]) {
        cp = ((s[0] & 0x07) << 18) | ((s[1] & 0x3F) << 12) | ((s[2] & 0x3F) << 6) | (s[3] & 0x3F);
        *p += 4;
    } else {
        cp = '?';
        *p += 1;
    }
    return cp;
}

static int sample_bit(const uint8_t* bm, int sx, int sy) {
    if (sx < 0 || sx >= 16 || sy < 0 || sy >= 16) {
        return 0;
    }
    uint8_t b = bm[sy * 2 + (sx / 8)];
    return (b & (0x80 >> (sx % 8))) ? 1 : 0;
}

static void draw_cp(uint8_t* fb, int x, int y, uint32_t cp, uint8_t fg) {
    int gi = find_glyph(cp);
    if (gi < 0) {
        gi = find_glyph((uint32_t)'?');
    }
    if (gi < 0) {
        return;
    }
    const uint8_t* bm = &s_bitmaps[(size_t)gi * FONT_CN16_GLYPH_BYTES];
    int dst_w = font_cn16_glyph_width(cp);
    int src_w = (cp < 0x80) ? 8 : 16;
    for (int dy = 0; dy < s_px; dy++) {
        int sy = dy * 16 / s_px;
        for (int dx = 0; dx < dst_w; dx++) {
            int sx = dx * src_w / dst_w;
            if (sample_bit(bm, sx, sy)) {
                epd_draw_pixel(x + dx, y + dy, fg, fb);
            }
        }
    }
}

int font_cn16_draw_line(uint8_t* fb, int x, int y, int max_x, const char* utf8, uint8_t fg_color) {
    if (!s_ready || !utf8) {
        return x;
    }
    const char* p = utf8;
    while (*p) {
        uint32_t cp = utf8_next(&p);
        if (cp == 0) {
            break;
        }
        int adv = font_cn16_glyph_width(cp);
        if (x + adv > max_x) {
            break;
        }
        draw_cp(fb, x, y, cp, fg_color);
        x += adv;
    }
    return x;
}

int font_cn16_draw_utf8(
    uint8_t* fb, int cursor_x, int cursor_y, int max_x, int max_y, const char* utf8, uint8_t fg_color
) {
    if (!s_ready || !utf8) {
        return cursor_y;
    }
    int x = cursor_x;
    int y = cursor_y;
    int left = cursor_x;
    int lh = font_cn16_line_height();
    const char* p = utf8;
    while (*p) {
        if (y + s_px > max_y) {
            break;
        }
        uint32_t cp = utf8_next(&p);
        if (cp == 0) {
            break;
        }
        if (cp == '\n') {
            x = left;
            y += lh;
            continue;
        }
        if (cp == '\r') {
            continue;
        }
        int adv = font_cn16_glyph_width(cp);
        if (x + adv > max_x) {
            x = left;
            y += lh;
            if (y + s_px > max_y) {
                break;
            }
        }
        draw_cp(fb, x, y, cp, fg_color);
        x += adv;
    }
    return y + lh;
}

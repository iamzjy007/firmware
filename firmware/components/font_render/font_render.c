/**
 * @file font_render.c
 * 默认字体是 Flash 里的雅黑子集，按目标字号描边。点阵只在黑体打不开时备用。
 */
#include "font_render.h"
#include "font_ft.h"
#include "font_cn16.h"

#include <stdlib.h>
#include <string.h>

#include <esp_heap_caps.h>
#include <esp_log.h>

extern const uint8_t _binary_heiti_subset_otf_start[];
extern const uint8_t _binary_heiti_subset_otf_end[];

static const char* TAG = "font_render";
static bool s_use_ft;
static char s_builtin_name[] = "内置雅黑";
/** park_for_radio 时记下的 SD 字体路径，unpark 时恢复 */
static char s_parked_path[160];
static int s_parked_px;
static bool s_parked;

static const int s_steps[] = { 20, 24, 28, 32, 36, 40, 44, 48, 50, 56, 64, 72 };
#define N_STEPS ((int)(sizeof(s_steps) / sizeof(s_steps[0])))

static int nearest_step(int px) {
    int best = s_steps[0], best_d = abs(px - best);
    for (int i = 1; i < N_STEPS; i++) {
        int d = abs(px - s_steps[i]);
        if (d < best_d) {
            best_d = d;
            best = s_steps[i];
        }
    }
    return best;
}

static bool load_builtin_heiti(int px) {
    const uint8_t* bin = _binary_heiti_subset_otf_start;
    size_t n = (size_t)(_binary_heiti_subset_otf_end - bin);
    if (n < 16 || !font_ft_load_mem(bin, n, px, s_builtin_name)) {
        ESP_LOGW(TAG, "builtin heiti failed, keep bitmap");
        s_use_ft = false;
        return false;
    }
    s_use_ft = true;
    return true;
}

bool font_render_init(void) {
    s_use_ft = false;
    if (!font_cn16_init()) {
        return false;
    }
    font_cn16_set_px(FONT_RENDER_PX_DEFAULT);
    if (load_builtin_heiti(FONT_RENDER_PX_DEFAULT)) {
        ESP_LOGI(TAG, "init builtin FreeType in PSRAM, default px=%d", FONT_RENDER_PX_DEFAULT);
    } else {
        ESP_LOGW(TAG, "init bitmap fallback, default px=%d", FONT_RENDER_PX_DEFAULT);
    }
    return true;
}

void font_render_deinit(void) {
    font_ft_unload();
    s_use_ft = false;
    font_cn16_deinit();
}

bool font_render_load_file(const char* path) {
    int px = FONT_RENDER_PX_DEFAULT;
    if (!font_ft_load(path, px)) {
        ESP_LOGW(TAG, "load failed: %s", path);
        return false;
    }
    s_use_ft = true;
    return true;
}

void font_render_use_builtin(void) {
    int px = FONT_RENDER_PX_DEFAULT;
    if (s_use_ft && font_ft_ok()) {
        px = font_ft_get_px();
    } else if (font_cn16_ready()) {
        px = font_cn16_get_px();
    }
    font_ft_unload();
    s_use_ft = false;
    font_cn16_set_px(px);
    load_builtin_heiti(px);
}

void font_render_purge_cache(void) {
    font_ft_purge_cache();
}

void font_render_park_for_radio(void) {
    /*
     * reclaim_for_blufi / enter_prov 可能各调一次。
     * 第二次若清空 s_parked_path，退出配网就无法恢复 SD 字体。
     */
    if (s_parked) {
        if (font_ft_ok()) {
            font_ft_unload();
            s_use_ft = false;
        } else {
            font_ft_purge_cache();
        }
        ESP_LOGI(
            TAG, "park already (restore=%s) int=%uKB largest=%uKB",
            s_parked_path[0] ? s_parked_path : "builtin",
            (unsigned)(heap_caps_get_free_size(MALLOC_CAP_INTERNAL) / 1024),
            (unsigned)(heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL) / 1024)
        );
        return;
    }

    s_parked_path[0] = 0;
    s_parked_px = font_render_get_px();
    if (s_parked_px < FONT_RENDER_PX_MIN) {
        s_parked_px = FONT_RENDER_PX_DEFAULT;
    }
    const char* path = font_ft_path();
    if (path && path[0]) {
        strncpy(s_parked_path, path, sizeof(s_parked_path) - 1);
        s_parked_path[sizeof(s_parked_path) - 1] = 0;
    }
    font_ft_unload();
    s_use_ft = false;
    if (font_cn16_ready()) {
        font_cn16_set_px(s_parked_px > 32 ? 32 : s_parked_px);
    }
    s_parked = true;
    ESP_LOGI(
        TAG, "parked for radio (restore=%s px=%d) int=%uKB largest=%uKB",
        s_parked_path[0] ? s_parked_path : "builtin", s_parked_px,
        (unsigned)(heap_caps_get_free_size(MALLOC_CAP_INTERNAL) / 1024),
        (unsigned)(heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL) / 1024)
    );
}

void font_render_unpark_after_radio(void) {
    if (!s_parked) {
        return;
    }
    s_parked = false;
    int px = s_parked_px > 0 ? s_parked_px : FONT_RENDER_PX_DEFAULT;
    if (s_parked_path[0] && font_ft_load(s_parked_path, px)) {
        s_use_ft = true;
        ESP_LOGI(TAG, "unpark restored SD font %s @%dpx", s_parked_path, px);
    } else if (load_builtin_heiti(px)) {
        ESP_LOGI(TAG, "unpark restored builtin heiti @%dpx", px);
    } else {
        font_cn16_set_px(px);
        s_use_ft = false;
        ESP_LOGW(TAG, "unpark fallback bitmap @%dpx", px);
    }
    s_parked_path[0] = 0;
    s_parked_px = 0;
}

bool font_render_is_ttf(void) {
    return s_use_ft && font_ft_ok();
}

const char* font_render_name(void) {
    if (font_render_is_ttf()) {
        return font_ft_name();
    }
    return "点阵字";
}

int font_render_get_px(void) {
    return font_render_is_ttf() ? font_ft_get_px() : font_cn16_get_px();
}

int font_render_set_px(int px) {
    px = nearest_step(px);
    if (px < FONT_RENDER_PX_MIN) {
        px = FONT_RENDER_PX_MIN;
    }
    if (px > FONT_RENDER_PX_MAX) {
        px = FONT_RENDER_PX_MAX;
    }
    if (font_render_is_ttf()) {
        font_ft_set_px(px);
    } else {
        font_cn16_set_px(px);
    }
    return font_render_get_px();
}

int font_render_bump_px(int delta_steps) {
    int cur = font_render_get_px();
    int idx = 0;
    for (int i = 0; i < N_STEPS; i++) {
        if (s_steps[i] == cur) {
            idx = i;
            break;
        }
        if (s_steps[i] < cur) {
            idx = i;
        }
    }
    idx += delta_steps;
    if (idx < 0) {
        idx = 0;
    }
    if (idx >= N_STEPS) {
        idx = N_STEPS - 1;
    }
    return font_render_set_px(s_steps[idx]);
}

int font_render_line_height(void) {
    return font_render_is_ttf() ? font_ft_line_height() : font_cn16_line_height();
}

int font_render_glyph_width(uint32_t codepoint) {
    return font_render_is_ttf() ? font_ft_glyph_width(codepoint) : font_cn16_glyph_width(codepoint);
}

int font_render_draw_line(uint8_t* fb, int x, int y, int max_x, const char* utf8, uint8_t fg_color) {
    if (font_render_is_ttf()) {
        return font_ft_draw_line(fb, x, y, max_x, utf8, fg_color);
    }
    return font_cn16_draw_line(fb, x, y, max_x, utf8, fg_color);
}

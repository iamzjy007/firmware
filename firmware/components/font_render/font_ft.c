/**
 * @file font_ft.c
 * @brief FreeType：优先把字体放进 PSRAM，并缓存已栅格化的字形。
 */
#include "font_ft.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include <esp_heap_caps.h>
#include <esp_log.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

#include <ft2build.h>
#include FT_FREETYPE_H
#include FT_MODULE_H

#include "epdiy.h"

static const char* TAG = "font_ft";

typedef struct {
    FILE* fp;
} ft_file_ctx_t;

static FT_Library s_lib;
static FT_Face s_face;
static FT_StreamRec s_stream;
static ft_file_ctx_t* s_file_ctx;
static int s_px;
static bool s_ok;
static char s_path[160];
static char s_name[96];
static uint8_t* s_font_mem;
static size_t s_font_mem_len;
static bool s_font_owned;

static void* ft_psram_alloc(FT_Memory memory, long size) {
    (void)memory;
    if (size <= 0) {
        return NULL;
    }
    return heap_caps_malloc((size_t)size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
}

static void ft_psram_free(FT_Memory memory, void* block) {
    (void)memory;
    free(block);
}

static void* ft_psram_realloc(FT_Memory memory, long cur_size, long new_size, void* block) {
    (void)memory;
    (void)cur_size;
    if (new_size <= 0) {
        free(block);
        return NULL;
    }
    return heap_caps_realloc(block, (size_t)new_size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
}

static struct FT_MemoryRec_ s_ft_memory = {
    .user = NULL,
    .alloc = ft_psram_alloc,
    .free = ft_psram_free,
    .realloc = ft_psram_realloc,
};

#define GLYPH_SLOTS 4096
#define ADV_SLOTS 8192
#define GLYPH_ARENA (1024 * 1024)
#define GLYPH_LOAD (FT_LOAD_RENDER | FT_LOAD_TARGET_MONO | FT_LOAD_MONOCHROME)

typedef struct {
    uint32_t cp;
    uint16_t px;
    int16_t adv;
    int16_t left;
    int16_t top;
    uint16_t w;
    uint16_t h;
    uint32_t off;
} glyph_cache_t;

static glyph_cache_t* s_slots;
static uint8_t* s_arena;
static uint32_t s_arena_used;
static int s_cache_px;

bool font_ft_ok(void) {
    return s_ok;
}

const char* font_ft_name(void) {
    return s_name;
}

int font_ft_get_px(void) {
    return s_px;
}

static void log_heap(const char* when) {
    ESP_LOGI(
        TAG, "%s heap: int=%uKB psram=%uKB stack_hwm=%u", when,
        (unsigned)(heap_caps_get_free_size(MALLOC_CAP_INTERNAL) / 1024),
        (unsigned)(heap_caps_get_free_size(MALLOC_CAP_SPIRAM) / 1024),
        (unsigned)uxTaskGetStackHighWaterMark(NULL)
    );
}

typedef struct {
    uint32_t cp;
    int16_t adv;
    uint16_t px;
} adv_slot_t;

static adv_slot_t* s_adv;

static void cache_reset(void) {
    s_arena_used = 0;
    s_cache_px = 0;
    if (s_slots) {
        memset(s_slots, 0, sizeof(glyph_cache_t) * GLYPH_SLOTS);
    }
    if (s_adv) {
        memset(s_adv, 0, sizeof(adv_slot_t) * ADV_SLOTS);
    }
}

void font_ft_purge_cache(void) {
    free(s_slots);
    s_slots = NULL;
    free(s_arena);
    s_arena = NULL;
    free(s_adv);
    s_adv = NULL;
    s_arena_used = 0;
    s_cache_px = 0;
    ESP_LOGI(
        TAG, "glyph cache purged psram_free=%uKB largest=%uKB",
        (unsigned)(heap_caps_get_free_size(MALLOC_CAP_SPIRAM) / 1024),
        (unsigned)(heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM) / 1024)
    );
}

static bool cache_ready(void) {
    if (s_slots && s_arena) {
        return true;
    }
    if (!s_slots) {
        s_slots = (glyph_cache_t*)heap_caps_calloc(
            GLYPH_SLOTS, sizeof(glyph_cache_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT
        );
    }
    if (!s_arena) {
        s_arena = (uint8_t*)heap_caps_malloc(GLYPH_ARENA, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    }
    if (!s_slots || !s_arena) {
        ESP_LOGW(TAG, "glyph cache alloc failed");
        return false;
    }
    return true;
}

static uint32_t hash_cp(uint32_t cp) {
    return (cp * 2654435761u) & (GLYPH_SLOTS - 1);
}

static void fb_pixel(uint8_t* fb, int x, int y, uint8_t color) {
    int w = epd_width();
    int h = epd_height();
    if ((unsigned)x >= (unsigned)w || (unsigned)y >= (unsigned)h) {
        return;
    }
    uint8_t* p = &fb[(size_t)y * (size_t)(w / 2) + (size_t)(x >> 1)];
    if (x & 1) {
        *p = (uint8_t)((*p & 0x0F) | (color & 0xF0));
    } else {
        *p = (uint8_t)((*p & 0xF0) | (color >> 4));
    }
}

static void blit_cached(uint8_t* fb, int pen_x, int pen_y, const glyph_cache_t* e, uint8_t fg) {
    if (!e || e->w == 0 || e->h == 0 || e->off == 0xFFFFFFFFu || !s_arena) {
        return;
    }
    int x0 = pen_x + e->left;
    int y0 = pen_y - e->top;
    int pitch = ((int)e->w + 7) / 8;
    const uint8_t* bits = s_arena + e->off;
    bool direct = epd_get_rotation() == EPD_ROT_LANDSCAPE;
    uint8_t color = fg;
    for (int row = 0; row < (int)e->h; row++) {
        const uint8_t* src = bits + (size_t)row * (size_t)pitch;
        for (int col = 0; col < (int)e->w; col++) {
            uint8_t bit = src[col >> 3];
            if ((bit & (uint8_t)(0x80 >> (col & 7))) == 0) {
                continue;
            }
            int x = x0 + col;
            int y = y0 + row;
            if (direct) {
                fb_pixel(fb, x, y, color);
            } else {
                epd_draw_pixel(x, y, color, fb);
            }
        }
    }
}

static bool store_bitmap(glyph_cache_t* slot) {
    FT_GlyphSlot g = s_face->glyph;
    FT_Bitmap* bm = &g->bitmap;
    slot->adv = (int16_t)(g->advance.x >> 6);
    slot->left = (int16_t)g->bitmap_left;
    slot->top = (int16_t)g->bitmap_top;
    slot->w = 0;
    slot->h = 0;
    slot->off = 0xFFFFFFFFu;
    if (!bm->buffer || bm->width == 0 || bm->rows == 0) {
        return true;
    }
    if (bm->width > 256 || bm->rows > 256) {
        return false;
    }
    uint32_t pitch = (bm->width + 7) / 8;
    uint32_t nbytes = pitch * bm->rows;
    if (!s_arena || s_arena_used + nbytes > GLYPH_ARENA) {
        return false;
    }
    uint8_t* dst = s_arena + s_arena_used;
    memset(dst, 0, nbytes);
    for (unsigned row = 0; row < bm->rows; row++) {
        for (unsigned col = 0; col < bm->width; col++) {
            bool on = false;
            if (bm->pixel_mode == FT_PIXEL_MODE_MONO) {
                uint8_t byte = bm->buffer[row * (unsigned)bm->pitch + (col >> 3)];
                on = (byte & (uint8_t)(0x80 >> (col & 7))) != 0;
            } else if (bm->pixel_mode == FT_PIXEL_MODE_GRAY) {
                on = bm->buffer[row * (unsigned)bm->pitch + col] >= 80;
            }
            if (!on) {
                continue;
            }
            dst[(size_t)row * pitch + (col >> 3)] |= (uint8_t)(0x80 >> (col & 7));
        }
    }
    slot->off = s_arena_used;
    slot->w = (uint16_t)bm->width;
    slot->h = (uint16_t)bm->rows;
    s_arena_used += nbytes;
    return true;
}

static void recycle_glyphs(void) {
    /* A bounded epoch cache avoids permanent misses after a long CJK book.
     * Width entries are independent and need not be discarded. */
    memset(s_slots, 0, sizeof(glyph_cache_t) * GLYPH_SLOTS);
    s_arena_used = 0;
}

static glyph_cache_t* cache_glyph(uint32_t cp, bool* loaded) {
    *loaded = false;
    if (!s_ok || !s_face || !cache_ready()) {
        return NULL;
    }
    if (s_cache_px != s_px) {
        cache_reset();
        s_cache_px = s_px;
    }
    uint32_t i = hash_cp(cp);
    glyph_cache_t* empty = NULL;
    for (int n = 0; n < 48; n++) {
        glyph_cache_t* e = &s_slots[i];
        if (e->px == 0) {
            empty = e;
            break;
        }
        if (e->cp == cp && e->px == (uint16_t)s_px) {
            return e;
        }
        i = (i + 1) & (GLYPH_SLOTS - 1);
    }
    if (!empty) {
        recycle_glyphs();
        empty = &s_slots[hash_cp(cp)];
    }
    if (FT_Load_Char(s_face, cp, GLYPH_LOAD) != 0) {
        return NULL;
    }
    *loaded = true;
    FT_Bitmap* bm = &s_face->glyph->bitmap;
    size_t bytes = ((size_t)bm->width + 7u) / 8u * bm->rows;
    if (bytes <= GLYPH_ARENA && s_arena_used + bytes > GLYPH_ARENA) {
        recycle_glyphs();
        empty = &s_slots[hash_cp(cp)];
    }
    if (!store_bitmap(empty)) {
        return NULL;
    }
    empty->cp = cp;
    empty->px = (uint16_t)s_px;
    return empty;
}

static unsigned long FT_Stream_IoFunc_mem(
    FT_Stream stream, unsigned long offset, unsigned char* buffer, unsigned long count
) {
    if (!s_font_mem || offset > s_font_mem_len) {
        return count == 0 ? 1 : 0;
    }
    if (count == 0) {
        return 0;
    }
    if (offset + count > s_font_mem_len) {
        count = (unsigned long)(s_font_mem_len - offset);
    }
    memcpy(buffer, s_font_mem + offset, count);
    (void)stream;
    return count;
}

static void FT_Stream_CloseFunc_mem(FT_Stream stream) {
    (void)stream;
}

static unsigned long FT_Stream_IoFunc_file(
    FT_Stream stream, unsigned long offset, unsigned char* buffer, unsigned long count
) {
    ft_file_ctx_t* ctx = (ft_file_ctx_t*)stream->descriptor.pointer;
    if (!ctx || !ctx->fp) {
        return 0;
    }
    /* count==0：仅 seek，成功返回 0 */
    if (count == 0) {
        return fseek(ctx->fp, (long)offset, SEEK_SET) != 0 ? 1 : 0;
    }
    if (fseek(ctx->fp, (long)offset, SEEK_SET) != 0) {
        return 0;
    }
    return (unsigned long)fread(buffer, 1, count, ctx->fp);
}

static void FT_Stream_CloseFunc_file(FT_Stream stream) {
    ft_file_ctx_t* ctx = (ft_file_ctx_t*)stream->descriptor.pointer;
    if (ctx) {
        if (ctx->fp) {
            fclose(ctx->fp);
            ctx->fp = NULL;
        }
        free(ctx);
        stream->descriptor.pointer = NULL;
    }
}

static void clear_face(void) {
    if (s_face) {
        FT_Done_Face(s_face);
        s_face = NULL;
        /* Done_Face 已 close stream 并 free ctx */
        s_file_ctx = NULL;
    }
    /* 仅在尚未交给 FT_Open_Face 时手动关 */
    if (s_file_ctx) {
        if (s_file_ctx->fp) {
            fclose(s_file_ctx->fp);
            s_file_ctx->fp = NULL;
        }
        free(s_file_ctx);
        s_file_ctx = NULL;
    }
    memset(&s_stream, 0, sizeof(s_stream));
    s_ok = false;
    s_name[0] = 0;
    if (s_font_mem && s_font_owned) {
        free(s_font_mem);
    }
    s_font_mem = NULL;
    s_font_mem_len = 0;
    s_font_owned = false;
    cache_reset();
}

static bool ensure_library(void) {
    if (s_lib) {
        return true;
    }
    FT_Error err = FT_New_Library(&s_ft_memory, &s_lib);
    if (err) {
        ESP_LOGE(TAG, "FT_New_Library(PSRAM) err=%d", (int)err);
        s_lib = NULL;
        return false;
    }
    FT_Add_Default_Modules(s_lib);
    ESP_LOGI(TAG, "FT_New_Library PSRAM ok");
    return true;
}

static bool open_current_stream(int pixel_height, const char* label, long nbytes) {
    if (!ensure_library()) {
        clear_face();
        return false;
    }

    FT_Open_Args args;
    memset(&args, 0, sizeof(args));
    args.flags = FT_OPEN_STREAM;
    args.stream = &s_stream;

    ESP_LOGI(TAG, "FT_Open_Face ...");
    FT_Error err = FT_Open_Face(s_lib, &args, 0, &s_face);
    /*
     * FT_OPEN_STREAM：无论成败，stream 生命周期都由 FreeType 接管
     * （失败时会 close；成功时在 Done_Face 时 close）。禁止再 free ctx。
     */
    s_file_ctx = NULL;
    if (err) {
        ESP_LOGE(TAG, "FT_Open_Face FAILED err=%d label=%s", (int)err, label ? label : "?");
        log_heap("after Open_Face fail");
        s_face = NULL;
        clear_face();
        return false;
    }

    ESP_LOGI(
        TAG, "FT_Open_Face OK faces=%ld glyphs=%ld family='%s' style='%s'", (long)s_face->num_faces,
        (long)s_face->num_glyphs, s_face->family_name ? s_face->family_name : "?",
        s_face->style_name ? s_face->style_name : "?"
    );
    log_heap("after Open_Face");

    err = FT_Select_Charmap(s_face, FT_ENCODING_UNICODE);
    if (err) {
        ESP_LOGW(TAG, "FT_Select_Charmap UNICODE err=%d (continue)", (int)err);
    }

    err = FT_Set_Pixel_Sizes(s_face, 0, (FT_UInt)pixel_height);
    if (err) {
        ESP_LOGE(TAG, "FT_Set_Pixel_Sizes %d", (int)err);
        clear_face();
        return false;
    }

    err = FT_Load_Char(s_face, (FT_ULong)'A', GLYPH_LOAD);
    if (err) {
        ESP_LOGE(TAG, "probe FT_Load_Char('A') FAILED err=%d", (int)err);
        clear_face();
        return false;
    }
    ESP_LOGI(
        TAG, "probe 'A' ok bitmap %ux%u mode=%d", (unsigned)s_face->glyph->bitmap.width,
        (unsigned)s_face->glyph->bitmap.rows, (int)s_face->glyph->bitmap.pixel_mode
    );

    const char* shown = label ? label : "font";
    strncpy(s_name, shown, sizeof(s_name) - 1);
    s_name[sizeof(s_name) - 1] = 0;
    s_px = pixel_height;
    s_ok = true;
    const char* where = "sd";
    if (s_font_mem) {
        where = s_font_owned ? "psram" : "flash";
    }
    log_heap("after load");
    ESP_LOGI(TAG, "loaded %s @ %dpx (%s, file %ld bytes)", s_name, s_px, where, nbytes);
    return true;
}

bool font_ft_load(const char* path, int pixel_height) {
    if (!path || pixel_height < 8) {
        return false;
    }
    clear_face();
    log_heap("before load");

    struct stat st;
    if (stat(path, &st) != 0 || st.st_size <= 0) {
        ESP_LOGE(TAG, "stat failed: %s", path);
        return false;
    }
    ESP_LOGI(TAG, "open %s size=%ld", path, (long)st.st_size);

    FILE* fp = fopen(path, "rb");
    if (!fp) {
        ESP_LOGE(TAG, "fopen failed: %s", path);
        return false;
    }

    /* 读文件头，确认是否为 TTF/OTF 魔数（非 FreeType 也能先判断） */
    unsigned char magic[4] = { 0 };
    if (fread(magic, 1, 4, fp) != 4) {
        ESP_LOGE(TAG, "read magic failed");
        fclose(fp);
        return false;
    }
    rewind(fp);
    ESP_LOGI(
        TAG, "magic %02X %02X %02X %02X (00 01 00 00=ttf, OTTO=otf, ttcf=ttc)", magic[0], magic[1],
        magic[2], magic[3]
    );

    size_t free_psram = heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
    bool resident = false;
    if ((size_t)st.st_size <= 5 * 1024 * 1024 &&
        (size_t)st.st_size + 2 * 1024 * 1024 < free_psram) {
        uint8_t* mem = (uint8_t*)heap_caps_malloc((size_t)st.st_size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (mem && fread(mem, 1, (size_t)st.st_size, fp) == (size_t)st.st_size) {
            s_font_mem = mem;
            s_font_mem_len = (size_t)st.st_size;
            s_font_owned = true;
            resident = true;
            ESP_LOGI(
                TAG, "font in PSRAM %ld bytes (psram free was %uKB)", (long)st.st_size,
                (unsigned)(free_psram / 1024)
            );
        } else if (mem) {
            free(mem);
        }
    }
    if (!resident) {
        ESP_LOGW(
            TAG, "font stays on SD %ld bytes (psram free %uKB)", (long)st.st_size,
            (unsigned)(free_psram / 1024)
        );
        rewind(fp);
        s_file_ctx = (ft_file_ctx_t*)calloc(1, sizeof(ft_file_ctx_t));
        if (!s_file_ctx) {
            fclose(fp);
            return false;
        }
        s_file_ctx->fp = fp;
        fp = NULL;
    } else {
        fclose(fp);
        fp = NULL;
    }

    memset(&s_stream, 0, sizeof(s_stream));
    s_stream.base = NULL;
    s_stream.size = (unsigned long)st.st_size;
    s_stream.pos = 0;
    if (resident) {
        s_stream.read = FT_Stream_IoFunc_mem;
        s_stream.close = FT_Stream_CloseFunc_mem;
    } else {
        s_stream.descriptor.pointer = s_file_ctx;
        s_stream.read = FT_Stream_IoFunc_file;
        s_stream.close = FT_Stream_CloseFunc_file;
    }

    strncpy(s_path, path, sizeof(s_path) - 1);
    s_path[sizeof(s_path) - 1] = 0;
    const char* slash = strrchr(path, '/');
    return open_current_stream(pixel_height, slash ? slash + 1 : path, (long)st.st_size);
}

bool font_ft_load_mem(const uint8_t* data, size_t len, int pixel_height, const char* name) {
    if (!data || len < 16 || pixel_height < 8) {
        return false;
    }
    clear_face();
    s_font_mem = (uint8_t*)data;
    s_font_mem_len = len;
    s_font_owned = false;
    memset(&s_stream, 0, sizeof(s_stream));
    s_stream.size = (unsigned long)len;
    s_stream.read = FT_Stream_IoFunc_mem;
    s_stream.close = FT_Stream_CloseFunc_mem;
    s_path[0] = 0;
    return open_current_stream(pixel_height, name ? name : "builtin", (long)len);
}

void font_ft_unload(void) {
    font_ft_purge_cache();
    clear_face();
    if (s_lib) {
        FT_Done_Library(s_lib);
        s_lib = NULL;
        ESP_LOGI(TAG, "FT_Done_Library");
        log_heap("after FT unload");
    }
}

const char* font_ft_path(void) {
    return s_path[0] ? s_path : NULL;
}

bool font_ft_set_px(int pixel_height) {
    if (!s_ok || !s_face || pixel_height < 8) {
        return false;
    }
    FT_Error err = FT_Set_Pixel_Sizes(s_face, 0, (FT_UInt)pixel_height);
    if (err) {
        return false;
    }
    s_px = pixel_height;
    cache_reset();
    s_cache_px = s_px;
    return true;
}

int font_ft_line_height(void) {
    if (!s_ok || !s_face) {
        return s_px + 8;
    }
    int asc = s_face->size->metrics.ascender >> 6;
    int desc = -(s_face->size->metrics.descender >> 6);
    int h = asc + desc + 4;
    return h > s_px ? h : (s_px + 4);
}

static uint32_t utf8_next(const char** p) {
    const uint8_t* s = (const uint8_t*)*p;
    if (!s[0]) {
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

int font_ft_glyph_width(uint32_t cp) {
    if (!s_ok || !s_face) {
        return s_px / 2;
    }
    if (!s_adv) {
        s_adv = (adv_slot_t*)heap_caps_calloc(ADV_SLOTS, sizeof(adv_slot_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    }
    if (s_cache_px != s_px) {
        cache_reset();
        s_cache_px = s_px;
    }
    if (s_adv) {
        uint32_t i = (cp * 2654435761u) & (ADV_SLOTS - 1);
        for (int n = 0; n < 32; n++) {
            adv_slot_t* e = &s_adv[i];
            if (e->px == 0) {
                /* 只取字宽，不栅格化。全书统计页码时每个字都渲染会慢到几分钟。 */
                if (FT_Load_Char(s_face, cp, FT_LOAD_NO_BITMAP | FT_LOAD_TARGET_LIGHT) != 0) {
                    return s_px / 2;
                }
                int adv = (int)(s_face->glyph->advance.x >> 6);
                if (adv <= 0) {
                    adv = s_px / 2;
                }
                e->cp = cp;
                e->px = (uint16_t)s_px;
                e->adv = (int16_t)adv;
                return adv;
            }
            if (e->cp == cp && e->px == (uint16_t)s_px) {
                return e->adv > 0 ? e->adv : s_px / 2;
            }
            i = (i + 1) & (ADV_SLOTS - 1);
        }
    }
    if (FT_Load_Char(s_face, cp, FT_LOAD_NO_BITMAP | FT_LOAD_TARGET_LIGHT) != 0) {
        return s_px / 2;
    }
    int adv = (int)(s_face->glyph->advance.x >> 6);
    return adv > 0 ? adv : s_px / 2;
}

static void blit_glyph(uint8_t* fb, int pen_x, int pen_y, uint8_t fg) {
    FT_GlyphSlot g = s_face->glyph;
    FT_Bitmap* bm = &g->bitmap;
    if (bm->width == 0 || bm->rows == 0 || bm->width > 256 || bm->rows > 256) {
        return;
    }
    int x0 = pen_x + g->bitmap_left;
    int y0 = pen_y - g->bitmap_top;
    for (unsigned row = 0; row < bm->rows; row++) {
        for (unsigned col = 0; col < bm->width; col++) {
            uint8_t cov;
            if (bm->pixel_mode == FT_PIXEL_MODE_GRAY) {
                cov = bm->buffer[row * bm->pitch + col];
            } else if (bm->pixel_mode == FT_PIXEL_MODE_MONO) {
                uint8_t byte = bm->buffer[row * bm->pitch + (col >> 3)];
                cov = (byte & (0x80 >> (col & 7))) ? 255 : 0;
            } else {
                continue;
            }
            if (cov < 128) {
                continue;
            }
            epd_draw_pixel(x0 + (int)col, y0 + (int)row, fg, fb);
        }
    }
}

int font_ft_draw_line(uint8_t* fb, int x, int y, int max_x, const char* utf8, uint8_t fg) {
    if (!s_ok || !utf8 || !s_face) {
        return x;
    }
    int baseline = y + (s_face->size->metrics.ascender >> 6);
    const char* p = utf8;
    int pen = x;
    while (*p) {
        uint32_t cp = utf8_next(&p);
        if (!cp) {
            break;
        }
        bool loaded = false;
        glyph_cache_t* e = cache_glyph(cp, &loaded);
        int adv = e ? e->adv : 0;
        if (!e) {
            if (!loaded && FT_Load_Char(s_face, cp, GLYPH_LOAD) != 0) {
                continue;
            }
            adv = (int)(s_face->glyph->advance.x >> 6);
        }
        if (adv <= 0) {
            adv = s_px / 2;
        }
        if (pen + adv > max_x) {
            break;
        }
        if (e) {
            blit_cached(fb, pen, baseline, e, fg);
        } else {
            blit_glyph(fb, pen, baseline, fg);
        }
        pen += adv;
    }
    return pen;
}

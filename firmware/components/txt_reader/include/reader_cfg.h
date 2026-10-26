/**
 * @file reader_cfg.h
 * @brief 阅读排版配置。
 *
 * 条目对齐 KOReader crereader（defaults.lua / creoptions.lua）：
 * 字号、行距百分比、页边距、对齐、词间距，以及「本书设置 / 全局默认」。
 * 正文重排对应 KOReader 的 txt_preformatted：自动、保留换行、按空行分段。
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    READER_ALIGN_LEFT = 0,
    READER_ALIGN_JUSTIFY = 1,
    READER_ALIGN_CENTER = 2,
} reader_align_t;

typedef enum {
    READER_FLOW_AUTO = 0,   /* 按行长判断：西文硬换行则拼接，中文一行一段则保留 */
    READER_FLOW_KEEP = 1,   /* 源换行即换行 */
    READER_FLOW_BLANK = 2,  /* 仅空行分段，单换行拼进同一段 */
} reader_flow_t;

typedef enum {
    READER_BOOKMARK_UNKNOWN = 0,
    READER_BOOKMARK_TXT = 1,
    READER_BOOKMARK_EPUB = 2,
    READER_BOOKMARK_EPB = 3,
} reader_bookmark_kind_t;

#define READER_BOOKMARK_SCHEMA 2u

typedef enum {
    READER_ITEM_TOC = 0,
    READER_ITEM_FONT,
    READER_ITEM_LINE,
    READER_ITEM_MARGIN,
    READER_ITEM_ALIGN,
    READER_ITEM_INDENT,
    READER_ITEM_WORD,
    READER_ITEM_FLOW,
    READER_ITEM_DARK,
    READER_ITEM_FULLREF,   /* 每 N 页做一次 GC16 全刷清残影，0 关 */
    READER_ITEM_REFRESH,   /* 动作：立刻全刷一次 */
    READER_ITEM_PAGE,
    READER_ITEM_PCT,
    READER_ITEM_SAVE,
    READER_ITEM_RESET,
    READER_ITEM_COUNT
} reader_item_t;

typedef struct {
    int font_px;
    int line_pct;     /* 100 = 字体自然行高 */
    int margin_h;
    int margin_t;
    int margin_b;
    int align;        /* reader_align_t */
    int indent_em;    /* 0 或 2，段首缩进 */
    int word_pct;     /* 100 = 字体空格宽度 */
    int flow;         /* reader_flow_t */
    int dark;         /* 1 = 本书深色；系统全局深色开时仍强制深色 */
    int full_every;   /* 翻页 N 次自动 GC16 全刷；0 关 */
    int rotation;     /* 0 横 / 1 竖 / 2 横反 / 3 竖反（EpdRotation），全局项 */
    uint32_t offset;  /* TXT/EPB 全文偏移；旧格式 EPUB 为 12+20 bit 打包位置 */
    uint32_t bookmark_schema;
    reader_bookmark_kind_t bookmark_kind;
    uint32_t epub_spine;
    uint32_t epub_offset; /* 独立的完整章内偏移，不截断为 20 bit */
    bool bookmark_legacy; /* offset-only 文件；首次明确设置位置后升级 */
} reader_cfg_t;

void reader_cfg_set_text_position(reader_cfg_t* cfg, reader_bookmark_kind_t kind, uint32_t offset);
void reader_cfg_set_epub_position(reader_cfg_t* cfg, uint32_t spine, uint32_t offset);
/** Decode legacy EPUB bookmarks only when the caller knows this is an EPUB. */
bool reader_cfg_get_epub_position(const reader_cfg_t* cfg, uint32_t* spine, uint32_t* offset);

/** 阅读方向的显示名 */
const char* reader_cfg_rotation_name(int rotation);

void reader_cfg_set_defaults(reader_cfg_t* cfg);
void reader_cfg_sanitize(reader_cfg_t* cfg);

bool reader_cfg_load_global(reader_cfg_t* cfg);
bool reader_cfg_save_global(const reader_cfg_t* cfg);
bool reader_cfg_load_book(const char* book_name, reader_cfg_t* cfg);
bool reader_cfg_save_book(const char* book_name, const reader_cfg_t* cfg);

const char* reader_cfg_item_name(int item);
void reader_cfg_format_value(const reader_cfg_t* cfg, int item, char* buf, size_t buflen);
bool reader_cfg_is_action(int item);

/** 切换非动作项。dir 为 +1 或 -1，到头即停。 */
bool reader_cfg_cycle(reader_cfg_t* cfg, int item, int dir);

#ifdef __cplusplus
}
#endif

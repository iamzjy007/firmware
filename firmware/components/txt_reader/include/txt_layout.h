/**
 * @file txt_layout.h
 * @brief TXT 分页排版。
 *
 * 中日韩按字折行，拉丁文按空格折行；避头尾标点。
 * 两端对齐时西文拉空格，汉字行每字间隙最多加 2px（避免 CrossPoint 里那种汉字间被撑开的空隙）。
 * fb 传 NULL 时只测量，不画字。
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "reader_cfg.h"

#ifdef __cplusplus
extern "C" {
#endif

/** 抽样判断是不是「每行大约 40–120 字节」的西文硬换行。 */
bool txt_doc_prefer_join(const char* text, size_t len);

/**
 * 从 start 画一页，返回下一页字节偏移。
 * join_wrapped 仅在 cfg->flow == READER_FLOW_AUTO 时生效。
 */
size_t txt_layout_draw_page(
    uint8_t* fb,
    const char* text,
    size_t text_len,
    size_t start,
    int view_w,
    int view_h,
    const reader_cfg_t* cfg,
    bool join_wrapped
);

/** 当前位置本身是页起点时，返回上一页起点；已经在开头则返回 0。 */
size_t txt_layout_page_before(
    const char* text,
    size_t text_len,
    size_t page_start,
    int view_w,
    int view_h,
    const reader_cfg_t* cfg,
    bool join_wrapped
);

#ifdef __cplusplus
}
#endif

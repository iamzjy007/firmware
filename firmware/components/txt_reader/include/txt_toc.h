/**
 * @file txt_toc.h
 * @brief TXT 章节目录。
 *
 * 识别「第…章/节/回/卷/集」、序章/楔子/前言/后记，以及 Chapter N。
 * 行过长的正文不会当成标题（与 Papyrix / CrossPoint 的 TXT 目录同一思路）。
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define TXT_TOC_MAX 240
/** 与 EPUB_TOC_TITLE 对齐：目录行可画到屏右，勿在存储层过早截断。 */
#define TXT_TOC_TITLE 128

typedef struct {
    uint32_t offset;
    char title[TXT_TOC_TITLE];
} txt_chapter_t;

int txt_toc_collect(const char* text, size_t len, txt_chapter_t* out, int max_out);

/**
 * 增量扫描回调：line_off 为章节行在 text 中的偏移，title 为去掉首尾空白的 UTF-8 标题。
 * 返回 false 停止扫描。
 */
typedef bool (*txt_toc_emit_fn)(void* user, size_t line_off, const char* title, size_t title_len);

/**
 * 扫描 text 中的完整行（最后一个没有 \n 的行留给下一块，final 时一并处理）。
 * 返回已处理到的字节数，即下一块应从 text+返回值 处接续；该位置必是行首。
 */
size_t txt_toc_scan(const char* text, size_t len, bool final, txt_toc_emit_fn emit, void* user);

/** 按 UTF-8 字符边界截断复制标题到 dst（dst_n 含结尾 NUL）。 */
void txt_toc_copy_title(char* dst, size_t dst_n, const char* s, size_t n);

#ifdef __cplusplus
}
#endif

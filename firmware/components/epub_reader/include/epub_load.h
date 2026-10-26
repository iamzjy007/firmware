/**
 * @file epub_load.h
 * @brief 把 EPUB 抽成 UTF-8 纯文本，供现有 TXT 排版直接翻页。
 *
 * 只走 spine 顺序解压 xhtml、去掉标签。不排 HTML、不解码图片。
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/** 目录标题字节上限（UTF-8）。约可铺满常见墨水屏一行，避免右半空白却被截断。 */
#define EPUB_TOC_TITLE 128
/** 双语圣经等细目录可超过 2k 条；1024 曾因扩容失败被截断。 */
#define EPUB_TOC_MAX 4096
/** 单章页表上限（页起点数组长度） */
#define EPUB_PAGES_MAX 4096

typedef struct {
    uint32_t offset;
    char title[EPUB_TOC_TITLE];
} epub_chapter_t;

typedef struct epub_book epub_book_t;

/** 只解析目录和 spine，不把正文全部解压。失败返回 NULL。 */
epub_book_t* epub_open(const char* path);
void epub_close(epub_book_t* book);
/**
 * 关掉 ZIP（释放中央目录等大块内存）。下次 epub_spine_file 会按需再打开。
 * 大书解析完或 UI 已拷走目录后应尽早调用，避免换书时 PSRAM 碎片/不足。
 */
void epub_release_zip(epub_book_t* book);
/** UI 已把目录拷到自己的缓冲后可释放 book 内 toc，省下最高约数百 KB。 */
void epub_release_toc(epub_book_t* book);
/** Interrupt in-flight legacy extractions. Later attempts are unaffected.
 * New background jobs should use their own cancellation callback below. */
void epub_cancel_extract(void);
int epub_spine_count(const epub_book_t* book);

/**
 * 填写目录。chaps[i].offset 是 spine 序号，不是字节偏移。
 * @return 条目数
 */
int epub_fill_toc(const epub_book_t* book, epub_chapter_t* chaps, int chap_max);
/** 逐条读目录，免去调用方再开一份 EPUB_TOC_MAX 的临时数组。 */
int epub_toc_count(const epub_book_t* book);
bool epub_toc_get(const epub_book_t* book, int i, uint32_t* spine, char* title, size_t title_n);

/**
 * 确保第 index 章的纯文本缓存（无头部 UTF-8 文件）存在，路径写入 path。
 * 首次调用时流式解压 → 去标签 → 落盘，峰值内存与章节大小无关；之后直接命中。
 * 该文件可直接交给 txt_source 按需分页阅读。空章或失败返回 false。
 */
bool epub_spine_file(epub_book_t* book, int index, char* path, size_t path_n, uint32_t* out_len);
/** Return true to cancel this extraction. Checked before work, between ZIP
 * output chunks, and before publication. A cancelled temporary file is aborted;
 * book remains valid and a subsequent attempt may retry. Calls for a given
 * book must remain serialized by its owner. */
typedef bool (*epub_extract_cancel_fn)(void* user);
bool epub_spine_file_ex(
    epub_book_t* book, int index, char* path, size_t path_n, uint32_t* out_len,
    epub_extract_cancel_fn cancel, void* user
);

/** 兼容接口：整章读进 PSRAM，调用方 free。空章或失败返回 NULL。 */
char* epub_load_spine(epub_book_t* book, int index, size_t* out_len);

/**
 * 按排版指纹读本章页起点。正文缓存与页表分开：
 * 字体、边距等变化只让页表失效，正文不用重解。
 * 文件缺失或读坏返回 false，调用方现算并 epub_save_pages。
 */
bool epub_load_pages(
    epub_book_t* book, int index, uint32_t layout, uint32_t text_len, uint32_t* offs, int max_n, int* out_n
);
bool epub_save_pages(
    epub_book_t* book, int index, uint32_t layout, uint32_t text_len, const uint32_t* offs, int n
);

/** 只读本章页数。页表不存在或排版指纹不符时返回 false。 */
bool epub_spine_page_count(epub_book_t* book, int index, uint32_t layout, int* out_n);

/**
 * 全书每章页数。counts 长度为 nspine。
 * 指纹或章数不符、文件损坏时返回 false，调用方补齐后 epub_save_book_pages。
 */
bool epub_load_book_pages(epub_book_t* book, uint32_t layout, uint16_t* counts, int nspine);
bool epub_save_book_pages(epub_book_t* book, uint32_t layout, const uint16_t* counts, int nspine);

const char* epub_last_error(void);
bool epub_last_truncated(void);

#ifdef __cplusplus
}
#endif

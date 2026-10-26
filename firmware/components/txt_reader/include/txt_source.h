/**
 * @file txt_source.h
 * @brief 大 TXT 的按需分页加载（demand paging）。
 *
 * 借操作系统的思路：文件是后备存储，PSRAM 里只放「解码窗口」；
 *  - 坐标统一用源文件字节偏移（类似虚拟地址），书签、目录、页表都用它，与编码无关；
 *  - 窗口 = 源区间 [lo,hi) 解码成 UTF-8 的映像（驻留页），命中直接排版，缺页才读卡；
 *  - 窗口起点落在行首：\n 不会出现在 GBK/UTF-8 多字节序列内部，是天然同步点，
 *    非自同步的 GBK 也能从文件中间安全解码；
 *  - 源偏移 <-> UTF-8 偏移不保存源字节：GBK 看 UTF-8 首字节是否 <0x80（1:1 或 2:n），
 *    UTF-16 看 UTF-8 长度是否为 4（4:4 或 2:n），UTF-8 恒等；配 4KB 锚点表快速定位；
 *  - SD 读经 8KB 内部 DMA 缓冲：sdmmc 对 PSRAM 目标会退化为逐扇区单块读，慢一个量级。
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "reader_cfg.h"
#include "txt_toc.h"

#ifdef __cplusplus
extern "C" {
#endif

/** 前台窗口覆盖的源字节数；一页正文最坏 ~40KB，加回看余量足够。 */
#define TXT_WIN_SPAN (128 * 1024)
/** 排版一页前要求 start 前至少驻留的字节（上一页回溯需要 ~3.2KB）。 */
#define TXT_WIN_BACK 4096
/**
 * 排版一页前要求 start 后至少驻留的字节：最小字号 20px 一屏约 63 行 × 160 单元 × 3 字节 ≈ 30KB，
 * 40KB 覆盖最坏情况。
 */
#define TXT_WIN_FWD (40 * 1024)
/** 后台顺序统计每批开始前的前向余量；批内每页再检查一次，缺页就结束本批让锁外去读卡。 */
#define TXT_WIN_FWD_BG (40 * 1024)

typedef enum {
    TXT_ENC_UTF8 = 0,
    TXT_ENC_GBK,
    TXT_ENC_UTF16LE,
    TXT_ENC_UTF16BE,
} txt_enc_t;

/** 文件级信息，只读，可被多个窗口共享。 */
typedef struct {
    char path[160];
    uint32_t size;      /* 文件字节数 */
    uint32_t body;      /* 正文起点（跳过 BOM） */
    uint32_t mtime;
    txt_enc_t enc;
    bool join_wrapped;  /* 采样判定的西文硬换行，交给 txt_layout */
} txt_source_t;

/** 解码窗口：源区间 [lo,hi) 的 UTF-8 视图。 */
typedef struct {
    int fd;
    char* utf8;
    uint32_t cap;
    uint32_t ulen;
    uint32_t lo;
    uint32_t hi;
    uint32_t span;
    uint32_t* anc_s;    /* 锚点：源偏移 */
    uint32_t* anc_u;    /* 锚点：对应 UTF-8 偏移 */
    int anc_n;
    int anc_cap;
    uint32_t tick;      /* LRU */
    bool loaded;
    bool overflow;
    uint8_t pend[4];    /* 解码跨块残余 */
    int pend_n;
    uint32_t cur;       /* 解码游标（源偏移） */
    uint32_t next_anchor;
} txt_window_t;

/** 前台文档：一个源 + 双窗口 LRU。 */
typedef struct {
    txt_source_t src;
    txt_window_t* win[2];
    uint32_t tick;
    bool open;
    bool cache_use;
} txt_doc_t;

/* ---- 源 ---- */

/** 打开并探测编码（BOM / GBK / UTF-16 启发），不读正文。 */
bool txt_source_open(txt_source_t* src, const char* path);
/** 已知编码（如 EPUB 章节缓存恒为 UTF-8）时跳过探测。 */
bool txt_source_open_as(txt_source_t* src, const char* path, txt_enc_t enc);
const char* txt_source_enc_name(txt_enc_t enc);

/* ---- 窗口（后台任务可自建） ---- */

txt_window_t* txt_window_create(const txt_source_t* src, uint32_t span);
void txt_window_destroy(txt_window_t* w);
/** 换到另一个源文件（复用已分配的缓冲）。 */
bool txt_window_rebind(txt_window_t* w, const txt_source_t* src);

/** 从 lo 开始装载 span 字节。synced=false 时先向后找到最近行首再装载。 */
bool txt_window_load(txt_window_t* w, const txt_source_t* src, uint32_t lo, bool synced);
bool txt_window_covers(
    const txt_window_t* w, const txt_source_t* src, uint32_t start, uint32_t back, uint32_t fwd
);
/** 确保 [start-back, start+fwd) 驻留（按文件边界裁剪），缺页则重新装载。 */
bool txt_window_ensure(
    txt_window_t* w, const txt_source_t* src, uint32_t start, uint32_t back, uint32_t fwd
);
/** 顺序扫描版：只留最小回看，整窗尽量放在 start 之后，重载次数最少。 */
bool txt_window_ensure_seq(txt_window_t* w, const txt_source_t* src, uint32_t start, uint32_t fwd);

/** 源偏移 -> 窗口 UTF-8 偏移；s 落在字符中间时对齐到字符起点，写入 *aligned。 */
uint32_t txt_window_s2u(
    const txt_window_t* w, const txt_source_t* src, uint32_t s, uint32_t* aligned
);
uint32_t txt_window_u2s(const txt_window_t* w, const txt_source_t* src, uint32_t u);

/** 在窗口上排版一页，返回下一页源偏移；到文件尾返回 src->size。 */
uint32_t txt_window_draw_page(
    txt_window_t* w,
    const txt_source_t* src,
    uint8_t* fb,
    uint32_t start,
    int view_w,
    int view_h,
    const reader_cfg_t* cfg
);
uint32_t txt_window_page_before(
    txt_window_t* w,
    const txt_source_t* src,
    uint32_t start,
    int view_w,
    int view_h,
    const reader_cfg_t* cfg
);
/** off 之前最近的行首（含 off 本身为行首的情况）；找不到返回 body。 */
uint32_t txt_window_line_start(txt_window_t* w, const txt_source_t* src, uint32_t off);

/* ---- 前台文档 ---- */

bool txt_doc_open(txt_doc_t* d, const char* path);
/** 已知编码打开；join_wrapped 直接指定，不采样。 */
bool txt_doc_open_as(txt_doc_t* d, const char* path, txt_enc_t enc, bool join_wrapped);
void txt_doc_close(txt_doc_t* d);
uint32_t txt_doc_draw_page(
    txt_doc_t* d, uint8_t* fb, uint32_t start, int view_w, int view_h, const reader_cfg_t* cfg
);
uint32_t txt_doc_page_before(
    txt_doc_t* d, uint32_t start, int view_w, int view_h, const reader_cfg_t* cfg
);
uint32_t txt_doc_line_start(txt_doc_t* d, uint32_t off);
/** 把任意偏移对齐到字符起点（旧书签 / 进度跳转用）。 */
uint32_t txt_doc_align(txt_doc_t* d, uint32_t off);

/* ---- SD 上的索引缓存（.epdiy/ttoc、.epdiy/tpg） ---- */

/** Valid cache count (including zero), or -1 for a missing/invalid cache. */
int txt_toc_cache_count(const txt_source_t* src);
bool txt_toc_cache_load(const txt_source_t* src, txt_chapter_t* out, int max_out, int* out_n);
bool txt_toc_cache_save(const txt_source_t* src, const txt_chapter_t* chaps, int n);
bool txt_pages_cache_load(
    const txt_source_t* src, uint32_t layout, uint32_t* offs, int max_n, int* out_n
);
bool txt_pages_cache_save(const txt_source_t* src, uint32_t layout, const uint32_t* offs, int n);

#ifdef __cplusplus
}
#endif

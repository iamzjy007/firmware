/**
 * @file sdcard_fs.h
 * @brief 卖家板 TF 卡 SPI 挂载（DAT0=1 CLK=2 CMD=38 CS=0）。
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define SDCARD_MAX_BOOKS 64
#define SDCARD_MAX_FONTS 32
/** FAT 长文件名最长 255；需留足以免截断丢失 .epub/.txt 后缀 */
#define SDCARD_NAME_MAX 256

typedef struct {
    char name[SDCARD_NAME_MAX];
    char path[384];
    uint32_t size;
    uint32_t mtime; /* 文件修改时间（Unix 秒），列表显示用 */
} sdcard_book_t;

typedef sdcard_book_t sdcard_font_t;

bool sdcard_fs_mount(void);
void sdcard_fs_unmount(void);
bool sdcard_fs_is_mounted(void);
const char* sdcard_fs_mount_point(void);

int sdcard_fs_list_dir(const char* rel);

/** 扫描 books/（或 Books/），填充条目。失败返回 -1。 */
int sdcard_fs_scan_books(sdcard_book_t* out, int max_out);

/** 扫描 fonts/（或 Fonts/），仅 .ttf/.otf/.ttc。失败返回 -1。 */
int sdcard_fs_scan_fonts(sdcard_font_t* out, int max_out);

/** 解析/创建 books 目录绝对路径。成功返回 true。 */
bool sdcard_fs_books_dir(char* out, size_t n);

/** 校验书名（禁止路径穿越，仅允许 .txt/.epub/.epb）。 */
bool sdcard_fs_book_name_ok(const char* name);

/** 拼出 books 下某书的绝对路径。 */
bool sdcard_fs_book_path(const char* name, char* out, size_t n);

/** 删除 books 下指定文件名。成功返回 true。 */
bool sdcard_fs_delete_book(const char* name);

#ifdef __cplusplus
}
#endif

/**
 * @file gbk_utf8.h
 */
#pragma once
#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/** 猜测是否更像 GBK（非 UTF-8）。 */
bool text_looks_like_gbk(const uint8_t* data, size_t len);

/**
 * 将 GBK/GB2312 转为 UTF-8。
 * @return 写入 out 的字节数（不含 NUL），失败 -1
 */
int gbk_to_utf8(const uint8_t* src, size_t src_len, char* out, size_t out_cap);

/**
 * 若是 GBK 则转换到新缓冲（PSRAM），否则复制；调用方 free。
 * 输出保证 NUL 结尾的 UTF-8。
 */
char* text_load_as_utf8(const uint8_t* data, size_t len, size_t* out_len);

#ifdef __cplusplus
}
#endif

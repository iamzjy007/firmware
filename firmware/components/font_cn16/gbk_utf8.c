/**
 * @file gbk_utf8.c
 * @brief GBK → UTF-8（用于 SD 上中文 TXT）。
 */
#include "gbk_utf8.h"

#include <stdlib.h>
#include <string.h>
#include <esp_heap_caps.h>

extern const uint16_t gbk_to_unicode[];

static int gbk_index(uint8_t qh, uint8_t ql) {
    if (qh < 0x81 || qh > 0xFE || ql < 0x40 || ql == 0x7F || ql > 0xFE) {
        return -1;
    }
    int trail = (ql < 0x7F) ? (ql - 0x40) : (ql - 0x41);
    return (qh - 0x81) * 190 + trail;
}

static size_t utf8_encode(uint32_t cp, char* out) {
    if (cp < 0x80) {
        out[0] = (char)cp;
        return 1;
    }
    if (cp < 0x800) {
        out[0] = (char)(0xC0 | (cp >> 6));
        out[1] = (char)(0x80 | (cp & 0x3F));
        return 2;
    }
    out[0] = (char)(0xE0 | (cp >> 12));
    out[1] = (char)(0x80 | ((cp >> 6) & 0x3F));
    out[2] = (char)(0x80 | (cp & 0x3F));
    return 3;
}

bool text_looks_like_gbk(const uint8_t* data, size_t len) {
    if (len >= 3 && data[0] == 0xEF && data[1] == 0xBB && data[2] == 0xBF) {
        return false;
    }
    size_t i = 0;
    int bad_utf = 0, ok_utf = 0, gbk_pairs = 0;
    while (i < len) {
        uint8_t c = data[i];
        if (c < 0x80) {
            i++;
            ok_utf++;
            continue;
        }
        if ((c & 0xE0) == 0xC0 && i + 1 < len && (data[i + 1] & 0xC0) == 0x80) {
            i += 2;
            ok_utf++;
            continue;
        }
        if ((c & 0xF0) == 0xE0 && i + 2 < len && (data[i + 1] & 0xC0) == 0x80 &&
            (data[i + 2] & 0xC0) == 0x80) {
            i += 3;
            ok_utf++;
            continue;
        }
        if (c >= 0x81 && i + 1 < len) {
            int idx = gbk_index(c, data[i + 1]);
            if (idx >= 0 && gbk_to_unicode[idx] != 0) {
                gbk_pairs++;
                i += 2;
                continue;
            }
        }
        bad_utf++;
        i++;
    }
    if (gbk_pairs > ok_utf / 2 && gbk_pairs > 4) {
        return true;
    }
    if (bad_utf > 8 && gbk_pairs > bad_utf) {
        return true;
    }
    return false;
}

int gbk_to_utf8(const uint8_t* src, size_t src_len, char* out, size_t out_cap) {
    size_t o = 0;
    size_t i = 0;
    while (i < src_len) {
        uint8_t c = src[i];
        uint32_t cp;
        if (c < 0x80) {
            cp = c;
            i++;
        } else if (i + 1 < src_len) {
            int idx = gbk_index(c, src[i + 1]);
            if (idx < 0 || gbk_to_unicode[idx] == 0) {
                cp = '?';
                i++;
            } else {
                cp = gbk_to_unicode[idx];
                i += 2;
            }
        } else {
            cp = '?';
            i++;
        }
        char tmp[4];
        size_t n = utf8_encode(cp, tmp);
        if (o + n + 1 > out_cap) {
            break;
        }
        memcpy(out + o, tmp, n);
        o += n;
    }
    if (o < out_cap) {
        out[o] = 0;
    }
    return (int)o;
}

char* text_load_as_utf8(const uint8_t* data, size_t len, size_t* out_len) {
    size_t skip = 0;
    if (len >= 3 && data[0] == 0xEF && data[1] == 0xBB && data[2] == 0xBF) {
        skip = 3;
    }
    const uint8_t* p = data + skip;
    size_t n = len - skip;
    bool as_gbk = text_looks_like_gbk(p, n);

    size_t cap = as_gbk ? (n * 3 + 4) : (n + 4);
    char* out = (char*)heap_caps_malloc(cap, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!out) {
        out = (char*)malloc(cap);
    }
    if (!out) {
        return NULL;
    }
    if (as_gbk) {
        int w = gbk_to_utf8(p, n, out, cap);
        if (out_len) {
            *out_len = (size_t)((w > 0) ? w : 0);
        }
    } else {
        memcpy(out, p, n);
        out[n] = 0;
        if (out_len) {
            *out_len = n;
        }
    }
    return out;
}

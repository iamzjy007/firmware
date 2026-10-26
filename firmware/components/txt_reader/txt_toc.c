/**
 * @file txt_toc.c
 */
#include "txt_toc.h"

#include <stdbool.h>
#include <string.h>

static int utf8_decode(const char* s, const char* end, uint32_t* cp) {
    const uint8_t* p = (const uint8_t*)s;
    const uint8_t* e = (const uint8_t*)end;
    if (p >= e) {
        return 0;
    }
    if (p[0] < 0x80) {
        *cp = p[0];
        return 1;
    }
    if ((p[0] & 0xE0) == 0xC0 && p + 1 < e && (p[1] & 0xC0) == 0x80) {
        *cp = ((uint32_t)(p[0] & 0x1F) << 6) | (p[1] & 0x3F);
        return 2;
    }
    if ((p[0] & 0xF0) == 0xE0 && p + 2 < e && (p[1] & 0xC0) == 0x80 && (p[2] & 0xC0) == 0x80) {
        *cp = ((uint32_t)(p[0] & 0x0F) << 12) | ((uint32_t)(p[1] & 0x3F) << 6) | (p[2] & 0x3F);
        return 3;
    }
    if ((p[0] & 0xF8) == 0xF0 && p + 3 < e && (p[1] & 0xC0) == 0x80 && (p[2] & 0xC0) == 0x80 &&
        (p[3] & 0xC0) == 0x80) {
        *cp = ((uint32_t)(p[0] & 0x07) << 18) | ((uint32_t)(p[1] & 0x3F) << 12) |
              ((uint32_t)(p[2] & 0x3F) << 6) | (p[3] & 0x3F);
        return 4;
    }
    *cp = '?';
    return 1;
}

static bool starts_with_ascii_ci(const char* s, const char* e, const char* lit) {
    while (*lit) {
        if (s >= e) {
            return false;
        }
        char c = *s;
        if (c >= 'A' && c <= 'Z') {
            c = (char)(c - 'A' + 'a');
        }
        if (c != *lit) {
            return false;
        }
        s++;
        lit++;
    }
    return true;
}

static bool is_space_cp(uint32_t cp) {
    return cp == ' ' || cp == '\t' || cp == 0x3000 || cp == 0x00A0 || cp == 0xFEFF;
}

static bool match_key(const uint32_t* cps, int n, uint32_t a, uint32_t b) {
    if (n < 2 || cps[0] != a || cps[1] != b) {
        return false;
    }
    if (n == 2) {
        return true;
    }
    uint32_t c = cps[2];
    return is_space_cp(c) || c == 0xFF1A || c == ':' || c == 0x3000;
}

static bool is_chapter_line(const char* s, const char* e) {
    uint32_t cps[24];
    int n = 0;
    const char* p = s;
    int total = 0;
    while (p < e) {
        uint32_t cp = 0;
        int k = utf8_decode(p, e, &cp);
        if (k <= 0) {
            break;
        }
        if (n < 24) {
            cps[n++] = cp;
        }
        total++;
        p += k;
        if (total > 36) {
            return false;
        }
    }
    if (total < 2 || n < 1) {
        return false;
    }

    if (cps[0] == 0x7B2C) {
        int limit = n < 12 ? n : 12;
        for (int i = 1; i < limit; i++) {
            if (cps[i] == 0x7AE0 || cps[i] == 0x8282 || cps[i] == 0x56DE || cps[i] == 0x5377 ||
                cps[i] == 0x96C6) {
                return true;
            }
        }
        return false;
    }

    if (match_key(cps, n, 0x5E8F, 0x7AE0) || match_key(cps, n, 0x6954, 0x5B50) ||
        match_key(cps, n, 0x524D, 0x8A00) || match_key(cps, n, 0x540E, 0x8BB0) ||
        match_key(cps, n, 0x5C3E, 0x58F0) || match_key(cps, n, 0x756A, 0x5916) ||
        match_key(cps, n, 0x5F15, 0x5B50)) {
        return true;
    }

    if (starts_with_ascii_ci(s, e, "chapter")) {
        const char* r = s + 7;
        if (r >= e) {
            return true;
        }
        char c = *r;
        return c == ' ' || c == '\t' || (c >= '0' && c <= '9');
    }
    return false;
}

static void copy_title(char* dst, size_t dst_n, const char* s, const char* e) {
    size_t o = 0;
    const char* p = s;
    while (p < e && o + 1 < dst_n) {
        uint32_t cp = 0;
        int k = utf8_decode(p, e, &cp);
        if (k <= 0) {
            break;
        }
        if (o + (size_t)k >= dst_n) {
            break;
        }
        memcpy(dst + o, p, (size_t)k);
        o += (size_t)k;
        p += k;
    }
    dst[o] = 0;
}

size_t txt_toc_scan(const char* text, size_t len, bool final, txt_toc_emit_fn emit, void* user) {
    if (!text || !emit) {
        return len;
    }
    size_t i = 0;
    while (i < len) {
        size_t line = i;
        const char* nl = memchr(text + i, '\n', len - i);
        if (!nl && !final) {
            break; /* 行不完整，留给下一块 */
        }
        size_t j = nl ? (size_t)(nl - text) : len;
        const char* s = text + line;
        const char* e = text + j;
        if (e > s && e[-1] == '\r') {
            e--;
        }
        while (s < e) {
            uint32_t cp = 0;
            int k = utf8_decode(s, e, &cp);
            if (k <= 0 || !is_space_cp(cp)) {
                break;
            }
            s += k;
        }
        size_t nbytes = (size_t)(e - s);
        if (nbytes >= 2 && nbytes <= 120 && is_chapter_line(s, e)) {
            if (!emit(user, line, s, nbytes)) {
                return nl ? j + 1 : len;
            }
        }
        i = nl ? j + 1 : len;
    }
    return i;
}

typedef struct {
    txt_chapter_t* out;
    int max_out;
    int count;
} collect_ctx_t;

static bool collect_emit(void* user, size_t line_off, const char* title, size_t title_len) {
    collect_ctx_t* c = (collect_ctx_t*)user;
    if (c->count >= c->max_out) {
        return false;
    }
    c->out[c->count].offset = (uint32_t)line_off;
    copy_title(c->out[c->count].title, TXT_TOC_TITLE, title, title + title_len);
    c->count++;
    return c->count < c->max_out;
}

int txt_toc_collect(const char* text, size_t len, txt_chapter_t* out, int max_out) {
    if (!text || !out || max_out <= 0) {
        return 0;
    }
    collect_ctx_t c = { .out = out, .max_out = max_out, .count = 0 };
    txt_toc_scan(text, len, true, collect_emit, &c);
    return c.count;
}

void txt_toc_copy_title(char* dst, size_t dst_n, const char* s, size_t n) {
    copy_title(dst, dst_n, s, s + n);
}

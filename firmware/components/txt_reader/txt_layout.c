/**
 * @file txt_layout.c
 */
#include "txt_layout.h"

#include <string.h>

#include "font_render.h"

#define TXT_LINE_MAX 160

typedef struct {
    uint32_t cp;
    uint32_t off;
    int16_t w;
    uint8_t is_space;
    uint8_t stretch;
} cell_t;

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

static int utf8_encode(uint32_t cp, char* out) {
    if (cp < 0x80) {
        out[0] = (char)cp;
        return 1;
    }
    if (cp < 0x800) {
        out[0] = (char)(0xC0 | (cp >> 6));
        out[1] = (char)(0x80 | (cp & 0x3F));
        return 2;
    }
    if (cp < 0x10000) {
        out[0] = (char)(0xE0 | (cp >> 12));
        out[1] = (char)(0x80 | ((cp >> 6) & 0x3F));
        out[2] = (char)(0x80 | (cp & 0x3F));
        return 3;
    }
    out[0] = (char)(0xF0 | (cp >> 18));
    out[1] = (char)(0x80 | ((cp >> 12) & 0x3F));
    out[2] = (char)(0x80 | ((cp >> 6) & 0x3F));
    out[3] = (char)(0x80 | (cp & 0x3F));
    return 4;
}

static bool is_cjk(uint32_t cp) {
    return (cp >= 0x2E80 && cp <= 0x9FFF) || (cp >= 0xF900 && cp <= 0xFAFF) ||
           (cp >= 0xFF00 && cp <= 0xFFEF);
}

static bool is_space_cp(uint32_t cp) {
    return cp == ' ' || cp == '\t' || cp == 0x3000 || cp == 0x00A0;
}

static bool no_break_before(uint32_t cp) {
    switch (cp) {
    case ',':
    case '.':
    case '!':
    case '?':
    case ';':
    case ':':
    case ')':
    case ']':
    case '}':
    case 0xFF0C:
    case 0x3002:
    case 0xFF01:
    case 0xFF1F:
    case 0x3001:
    case 0xFF1B:
    case 0xFF1A:
    case 0x201D:
    case 0x2019:
    case 0x300D:
    case 0x300F:
    case 0x300B:
    case 0xFF09:
    case 0x3011:
    case 0x2026:
    case 0x2014:
    case 0x00B7:
    case 0x30FB:
        return true;
    default:
        return false;
    }
}

static bool no_break_after(uint32_t cp) {
    switch (cp) {
    case '(':
    case '[':
    case '{':
    case 0x201C:
    case 0x2018:
    case 0x300C:
    case 0x300E:
    case 0x300A:
    case 0xFF08:
    case 0x3010:
        return true;
    default:
        return false;
    }
}

static int space_width(const reader_cfg_t* cfg) {
    int w = font_render_glyph_width(' ');
    if (w <= 0) {
        w = font_render_get_px() / 3;
    }
    int pct = cfg->word_pct > 0 ? cfg->word_pct : 100;
    w = w * pct / 100;
    if (w < 1) {
        w = 1;
    }
    return w;
}

static int glyph_width(uint32_t cp, const reader_cfg_t* cfg) {
    if (cp == ' ' || cp == 0x00A0) {
        return space_width(cfg);
    }
    if (cp == '\t') {
        return space_width(cfg) * 2;
    }
    if (cp == 0x3000) {
        int em = font_render_glyph_width(0x3000);
        if (em <= 0) {
            em = font_render_get_px();
        }
        return em;
    }
    int w = font_render_glyph_width(cp);
    if (w <= 0) {
        w = font_render_get_px() / 2;
        if (w < 1) {
            w = 1;
        }
    }
    return w;
}

static void draw_cp(uint8_t* fb, int x, int y, int max_x, uint32_t cp) {
    if (!fb || is_space_cp(cp)) {
        return;
    }
    char one[5];
    int n = utf8_encode(cp, one);
    one[n] = 0;
    font_render_draw_line(fb, x, y, max_x, one, 0x00);
}

static bool joining(const reader_cfg_t* cfg, bool join_wrapped) {
    if (cfg->flow == READER_FLOW_BLANK) {
        return true;
    }
    if (cfg->flow == READER_FLOW_AUTO) {
        return join_wrapped;
    }
    return false;
}

static bool at_para_start(const char* text, size_t start, bool join) {
    if (start == 0) {
        return true;
    }
    if (text[start - 1] != '\n') {
        return false;
    }
    if (!join) {
        return true;
    }
    size_t j = start - 1;
    if (j > 0 && text[j - 1] == '\r') {
        j--;
    }
    if (j == 0) {
        return true;
    }
    return text[j - 1] == '\n';
}

bool txt_doc_prefer_join(const char* text, size_t len) {
    if (!text || len < 32) {
        return false;
    }
    size_t sample = len > 65536 ? 65536 : len;
    /* 中日韩文本没有「西文硬换行」问题，一行一段照原样保留 */
    {
        size_t k = 0;
        int cjk = 0, total = 0;
        while (k < sample && total < 4000) {
            uint32_t cp = 0;
            int n = utf8_decode(text + k, text + sample, &cp);
            if (n <= 0) {
                break;
            }
            k += (size_t)n;
            if (cp > ' ') {
                total++;
                if (is_cjk(cp)) {
                    cjk++;
                }
            }
        }
        if (total > 0 && cjk * 5 >= total) {
            return false;
        }
    }
    size_t i = 0;
    int lines = 0;
    int mid = 0;
    int very_long = 0;
    int chars = 0;
    while (i < sample && lines < 400) {
        size_t j = i;
        while (j < sample && text[j] != '\n') {
            j++;
        }
        size_t n = j - i;
        if (n > 0 && text[j - 1] == '\r') {
            n--;
        }
        if (n > 0) {
            lines++;
            chars += (int)n;
            if (n >= 40 && n <= 120) {
                mid++;
            }
            if (n > 180) {
                very_long++;
            }
        }
        if (j >= sample || text[j] != '\n') {
            break;
        }
        i = j + 1;
    }
    if (lines < 12) {
        return false;
    }
    if (very_long * 5 > lines) {
        return false;
    }
    if (mid * 5 >= lines * 3) {
        return true;
    }
    int avg = chars / lines;
    return avg >= 50 && avg <= 110 && very_long == 0;
}

static int break_index(const cell_t* cells, int n, uint32_t incoming) {
    /* 从行尾找空格断点。空格后若是汉字（如「创1:7 神…」），不要在这里断，
     * 否则短标签独占一行、汉字整段落到下一行；改为在汉字之间断。 */
    for (int i = n - 1; i >= 1; i--) {
        if (!cells[i - 1].is_space) {
            continue;
        }
        uint32_t after = (i < n) ? cells[i].cp : incoming;
        if (is_cjk(after)) {
            continue;
        }
        return i;
    }
    for (int i = n; i >= 1; i--) {
        uint32_t left = cells[i - 1].cp;
        uint32_t right = (i < n) ? cells[i].cp : incoming;
        if (no_break_after(left) || no_break_before(right)) {
            continue;
        }
        if (is_cjk(left) || is_cjk(right)) {
            return i;
        }
    }
    return n;
}

size_t txt_layout_draw_page(
    uint8_t* fb,
    const char* text,
    size_t text_len,
    size_t start,
    int view_w,
    int view_h,
    const reader_cfg_t* cfg,
    bool join_wrapped
) {
    if (!text || !cfg || start >= text_len) {
        return text_len;
    }
    if (view_w < 16 || view_h < 16) {
        return start + 1;
    }

    int px = font_render_get_px();
    if (px < 8) {
        px = 8;
    }
    int natural = font_render_line_height();
    if (natural < px) {
        natural = px;
    }
    int pct = cfg->line_pct > 0 ? cfg->line_pct : 100;
    int lh = natural * pct / 100;
    if (lh < px) {
        lh = px;
    }

    int margin_h = cfg->margin_h;
    if (margin_h < 0) {
        margin_h = 0;
    }
    if (margin_h * 2 > view_w - px * 2) {
        margin_h = (view_w - px * 2) / 2;
        if (margin_h < 0) {
            margin_h = 0;
        }
    }
    int x_left = margin_h;
    int x_right = view_w - margin_h;
    int y = cfg->margin_t > 0 ? cfg->margin_t : 0;
    int max_y = view_h - (cfg->margin_b > 0 ? cfg->margin_b : 0);
    if (max_y < y + px) {
        max_y = y + px;
    }

    bool join = joining(cfg, join_wrapped);
    const char* begin = text;
    const char* end = text + text_len;
    const char* p = text + start;
    bool para_first = at_para_start(text, start, join);
    bool any = false;

    while (p < end && y + px <= max_y) {
        cell_t cells[TXT_LINE_MAX];
        int n = 0;
        int width = 0;
        bool ended_by_newline = false;
        bool ended_by_page_break = false;
        bool extra_gap = false;
        const char* line_mark = p;

        int em = font_render_glyph_width((uint32_t)0x3000);
        if (em <= 0) {
            em = px;
        }
        int indent = (para_first && cfg->indent_em >= 2) ? em * 2 : 0;
        int budget = x_right - x_left - indent;
        if (budget < px) {
            budget = px;
        }

        if (para_first && cfg->indent_em >= 2) {
            while (p < end) {
                uint32_t cp = 0;
                int k = utf8_decode(p, end, &cp);
                if (k <= 0 || !is_space_cp(cp)) {
                    break;
                }
                p += k;
            }
        }

        while (p < end && n < TXT_LINE_MAX) {
            uint32_t cp = 0;
            int k = utf8_decode(p, end, &cp);
            if (k <= 0) {
                p = end;
                break;
            }
            if (cp == 0) {
                p += k;
                continue;
            }
            if (cp == '\r') {
                p += k;
                continue;
            }
            if (cp == '\f') {
                p += k;
                if (n == 0 && !any) {
                    para_first = true;
                    continue;
                }
                ended_by_page_break = true;
                break;
            }
            if (cp == '\n') {
                const char* q = p + k;
                if (q < end && *q == '\r') {
                    q++;
                }
                bool second = (q < end && *q == '\n');
                if (join && !second) {
                    uint32_t next = 0;
                    if (q < end) {
                        utf8_decode(q, end, &next);
                    }
                    bool prev_cjk = (n > 0 && is_cjk(cells[n - 1].cp));
                    bool next_cjk = is_cjk(next);
                    bool need_space = n > 0 && !prev_cjk && !next_cjk && !cells[n - 1].is_space &&
                                      next != ' ' && next != '\n' && next != 0;
                    if (need_space) {
                        int sw = space_width(cfg);
                        if (width + sw > budget) {
                            break;
                        }
                        cells[n].cp = ' ';
                        cells[n].off = (uint32_t)(p - begin);
                        cells[n].w = (int16_t)sw;
                        cells[n].is_space = 1;
                        cells[n].stretch = 1;
                        width += sw;
                        n++;
                    }
                    p = q;
                    continue;
                }
                p = q;
                if (second) {
                    p++;
                    if (p < end && *p == '\r') {
                        p++;
                    }
                    extra_gap = true;
                }
                ended_by_newline = true;
                break;
            }

            if (!para_first && n == 0 && is_space_cp(cp)) {
                p += k;
                continue;
            }

            int gw = glyph_width(cp, cfg);
            if (n > 0 && width + gw > budget) {
                if (no_break_before(cp) && width + gw <= budget + px / 2 && n < TXT_LINE_MAX) {
                    cells[n].cp = cp;
                    cells[n].off = (uint32_t)(p - begin);
                    cells[n].w = (int16_t)gw;
                    cells[n].is_space = 0;
                    cells[n].stretch = 0;
                    width += gw;
                    n++;
                    p += k;
                    break;
                }
                int keep = break_index(cells, n, cp);
                if (keep < n) {
                    p = begin + cells[keep].off;
                    n = keep;
                    width = 0;
                    for (int i = 0; i < n; i++) {
                        width += cells[i].w;
                    }
                }
                break;
            }

            if (n == 0 && gw > budget) {
                cells[n].cp = cp;
                cells[n].off = (uint32_t)(p - begin);
                cells[n].w = (int16_t)gw;
                cells[n].is_space = is_space_cp(cp) ? 1 : 0;
                cells[n].stretch = 0;
                n = 1;
                width = gw;
                p += k;
                break;
            }

            cells[n].cp = cp;
            cells[n].off = (uint32_t)(p - begin);
            cells[n].w = (int16_t)gw;
            cells[n].is_space = is_space_cp(cp) ? 1 : 0;
            cells[n].stretch = 0;
            if (n > 0) {
                if (cells[n - 1].is_space) {
                    cells[n - 1].stretch = 1;
                } else if (is_cjk(cells[n - 1].cp) && is_cjk(cp) && !no_break_before(cp) &&
                           !no_break_after(cells[n - 1].cp)) {
                    cells[n - 1].stretch = 1;
                }
            }
            width += gw;
            n++;
            p += k;
        }

        while (n > 0 && cells[n - 1].is_space) {
            width -= cells[n - 1].w;
            n--;
        }
        if (n > 0) {
            cells[n - 1].stretch = 0;
        }

        if (n == 0) {
            if (ended_by_page_break) {
                return (size_t)(p - text);
            }
            if (ended_by_newline) {
                y += lh;
                if (extra_gap) {
                    y += lh;
                }
                para_first = true;
                any = true;
                continue;
            }
            if (p == line_mark && p < end) {
                uint32_t cp = 0;
                int k = utf8_decode(p, end, &cp);
                p += (k > 0) ? k : 1;
            }
            continue;
        }

        int extra = 0;
        int gaps = 0;
        if (cfg->align == READER_ALIGN_JUSTIFY && !ended_by_newline && n > 1) {
            for (int i = 0; i < n; i++) {
                if (cells[i].stretch) {
                    gaps++;
                }
            }
            extra = budget - width;
            if (extra < 0) {
                extra = 0;
            }
            /* 中文行也要把剩余宽度全部分到字缝，否则右边会多出一截空白 */
        }

        int x = x_left + indent;
        if (cfg->align == READER_ALIGN_CENTER) {
            int slack = budget - width;
            if (slack > 0) {
                x += slack / 2;
            }
            extra = 0;
            gaps = 0;
        }
        int add = (gaps > 0) ? extra / gaps : 0;
        int rem = (gaps > 0) ? extra % gaps : 0;
        for (int i = 0; i < n; i++) {
            draw_cp(fb, x, y, x_right, cells[i].cp);
            x += cells[i].w;
            if (cells[i].stretch && gaps > 0) {
                x += add;
                if (rem > 0) {
                    x++;
                    rem--;
                }
            }
        }

        y += lh;
        if (extra_gap) {
            y += lh;
        }
        para_first = ended_by_newline;
        any = true;
        if (ended_by_page_break) {
            return (size_t)(p - text);
        }
    }

    if (!any && p == text + start && p < end) {
        uint32_t cp = 0;
        int k = utf8_decode(p, end, &cp);
        p += (k > 0) ? k : 1;
    }
    return (size_t)(p - text);
}

size_t txt_layout_page_before(
    const char* text,
    size_t text_len,
    size_t page_start,
    int view_w,
    int view_h,
    const reader_cfg_t* cfg,
    bool join_wrapped
) {
    if (!text || page_start == 0 || page_start > text_len) {
        return 0;
    }
    size_t window = 3000;
    if (page_start < window) {
        window = page_start;
    }
    size_t origin = page_start - window;
    if (origin > 0) {
        size_t snap = origin;
        size_t limit = origin > 180 ? origin - 180 : 0;
        while (snap > limit && text[snap - 1] != '\n') {
            snap--;
        }
        if (snap > 0 && text[snap - 1] == '\n') {
            origin = snap;
        }
    }
    size_t p = origin;
    size_t prev = origin;
    int guard = 0;
    while (p < page_start && guard < 48) {
        size_t n = txt_layout_draw_page(NULL, text, text_len, p, view_w, view_h, cfg, join_wrapped);
        if (n <= p) {
            break;
        }
        if (n == page_start) {
            return p;
        }
        if (n > page_start) {
            return prev;
        }
        prev = p;
        p = n;
        guard++;
    }
    return prev < page_start ? prev : 0;
}

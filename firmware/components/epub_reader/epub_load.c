/**
 * @file epub_load.c
 * @brief EPUB → 纯文本。
 *
 * 结构参照 atomic14 的 Epub（container.xml → OPF spine → 按章解压）。
 * 目录优先 EPUB3 nav，其次 toc.ncx，最后用各章标题。
 * 正文只做标签剥离和实体解码，翻页交给 TXT 排版，避免 HTML 排版开销。
 */
#include "epub_load.h"
#include "storage_txn.h"

#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdatomic.h>
#include <sys/stat.h>
#include <unistd.h>

#include <esp_heap_caps.h>
#include <esp_log.h>
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

#define MINIZ_NO_ZLIB_COMPATIBLE_NAMES
#include "miniz.h"

static const char* TAG = "epub";

#define TEXT_MAX (2 * 1024 * 1024)
#define MAX_ITEMS 2048
#define MAX_SPINE 2048

static const char* s_err = "";
static atomic_uint s_extract_cancel_generation;

void epub_cancel_extract(void) {
    atomic_fetch_add_explicit(&s_extract_cancel_generation, 1u, memory_order_relaxed);
}
static bool s_trunc = false;

const char* epub_last_error(void) {
    return s_err ? s_err : "";
}

bool epub_last_truncated(void) {
    return s_trunc;
}

static void* zip_alloc(void* opaque, size_t items, size_t size) {
    (void)opaque;
    if (items == 0 || size == 0 || items > (SIZE_MAX / size)) {
        return NULL;
    }
    size_t n = items * size;
    return heap_caps_malloc(n, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
}

static void zip_free(void* opaque, void* address) {
    (void)opaque;
    free(address);
}

static void* zip_realloc(void* opaque, void* address, size_t items, size_t size) {
    (void)opaque;
    if (items == 0 || size == 0 || items > (SIZE_MAX / size)) {
        free(address);
        return NULL;
    }
    size_t n = items * size;
    return heap_caps_realloc(address, n, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
}

static void* psram_alloc(size_t n) {
    /* Book data must never consume radio/controller INTERNAL fallback space. */
    return heap_caps_malloc(n, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
}

static char ascii_lower(char c) {
    if (c >= 'A' && c <= 'Z') {
        return (char)(c - 'A' + 'a');
    }
    return c;
}

static bool ends_ci(const char* s, const char* ext) {
    size_t ns = strlen(s);
    size_t ne = strlen(ext);
    if (ns < ne) {
        return false;
    }
    for (size_t i = 0; i < ne; i++) {
        if (ascii_lower(s[ns - ne + i]) != ascii_lower(ext[i])) {
            return false;
        }
    }
    return true;
}

static bool name_is(const char* name, size_t nlen, const char* lit) {
    size_t i = 0;
    for (; lit[i]; i++) {
        if (i >= nlen || ascii_lower(name[i]) != lit[i]) {
            return false;
        }
    }
    return i == nlen;
}

/**
 * 文本输出缓冲。三种用法：
 *  - fixed：固定小缓冲（标题提取），满了就停；
 *  - fd>=0：流式落盘，缓冲满就 write 出去，正文多大都只占一个 8KB 内部缓冲；
 *  - 其他：PSRAM 里按需倍增（只剩 nav 标题等小段在用）。
 * 只回看最后一个字符（last），所以落盘后不需要保留已写内容。
 */
typedef struct {
    char* buf;
    size_t len;
    size_t cap;
    bool full;
    bool fixed;
    int fd;
    storage_txn_t* txn;
    bool io_err;
    size_t total;
    char last;
} text_buf_t;

static bool tb_flush(text_buf_t* t) {
    if (t->fd < 0 || t->len == 0) {
        return true;
    }
    if (t->txn) {
        if (!storage_txn_write(t->txn, t->buf, t->len)) {
            t->io_err = true;
            t->full = true;
            return false;
        }
        t->len = 0;
        return true;
    }
    size_t done = 0;
    while (done < t->len) {
        ssize_t w = write(t->fd, t->buf + done, t->len - done);
        if (w <= 0) {
            t->io_err = true;
            t->full = true;
            return false;
        }
        done += (size_t)w;
    }
    t->len = 0;
    return true;
}

static bool tb_reserve(text_buf_t* t, size_t need) {
    if (t->len + need + 1 <= t->cap) {
        return true;
    }
    if (t->fixed) {
        t->full = true;
        return false;
    }
    if (t->fd >= 0) {
        return tb_flush(t) && (need + 1 <= t->cap);
    }
    if (t->full) {
        return false;
    }
    size_t nc = t->cap ? t->cap : 65536;
    while (nc < t->len + need + 1) {
        if (nc >= TEXT_MAX) {
            break;
        }
        nc *= 2;
    }
    if (nc > TEXT_MAX) {
        nc = TEXT_MAX;
    }
    if (t->len + need + 1 > nc) {
        t->full = true;
        s_trunc = true;
        return false;
    }
    char* p = (char*)heap_caps_realloc(t->buf, nc, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!p) {
        t->full = true;
        s_trunc = true;
        return false;
    }
    t->buf = p;
    t->cap = nc;
    return true;
}

static void tb_add(text_buf_t* t, const char* s, size_t n) {
    if (n == 0 || t->full) {
        return;
    }
    if (!tb_reserve(t, n)) {
        return;
    }
    memcpy(t->buf + t->len, s, n);
    t->len += n;
    t->total += n;
    t->last = s[n - 1];
    if (t->len < t->cap) {
        t->buf[t->len] = 0;
    }
}

static void tb_add_ch(text_buf_t* t, char c) {
    tb_add(t, &c, 1);
}

static void tb_nl(text_buf_t* t) {
    if (t->total == 0 || t->last == '\n') {
        return;
    }
    tb_add_ch(t, '\n');
}

static void tb_space(text_buf_t* t) {
    if (t->total == 0 || t->last == ' ' || t->last == '\n') {
        return;
    }
    tb_add_ch(t, ' ');
}

static void tb_init_fixed(text_buf_t* t, char* buf, size_t cap) {
    memset(t, 0, sizeof(*t));
    t->buf = buf;
    t->cap = cap;
    t->fixed = true;
    t->fd = -1;
}

static void utf8_add(text_buf_t* t, uint32_t cp) {
    char tmp[4];
    int n = 0;
    if (cp < 0x20 || cp == 0x7F) {
        return;
    }
    if (cp == 0xA0 || cp == 0x3000) {
        tb_space(t);
        return;
    }
    if (cp < 0x80) {
        tmp[0] = (char)cp;
        n = 1;
    } else if (cp < 0x800) {
        tmp[0] = (char)(0xC0 | (cp >> 6));
        tmp[1] = (char)(0x80 | (cp & 0x3F));
        n = 2;
    } else if (cp < 0x10000) {
        tmp[0] = (char)(0xE0 | (cp >> 12));
        tmp[1] = (char)(0x80 | ((cp >> 6) & 0x3F));
        tmp[2] = (char)(0x80 | (cp & 0x3F));
        n = 3;
    } else if (cp <= 0x10FFFF) {
        tmp[0] = (char)(0xF0 | (cp >> 18));
        tmp[1] = (char)(0x80 | ((cp >> 12) & 0x3F));
        tmp[2] = (char)(0x80 | ((cp >> 6) & 0x3F));
        tmp[3] = (char)(0x80 | (cp & 0x3F));
        n = 4;
    }
    if (n) {
        tb_add(t, tmp, (size_t)n);
    }
}

static int hex_val(char c) {
    if (c >= '0' && c <= '9') {
        return c - '0';
    }
    if (c >= 'a' && c <= 'f') {
        return c - 'a' + 10;
    }
    if (c >= 'A' && c <= 'F') {
        return c - 'A' + 10;
    }
    return -1;
}

static void url_decode(char* s) {
    char* r = s;
    char* w = s;
    while (*r) {
        if (r[0] == '%' && hex_val(r[1]) >= 0 && hex_val(r[2]) >= 0) {
            *w++ = (char)((hex_val(r[1]) << 4) | hex_val(r[2]));
            r += 3;
        } else if (r[0] == '+') {
            *w++ = ' ';
            r++;
        } else {
            *w++ = *r++;
        }
    }
    *w = 0;
}

static void path_join(char* out, size_t n, const char* dir, const char* href) {
    char rel[192];
    snprintf(rel, sizeof(rel), "%s", href ? href : "");
    char* hash = strchr(rel, '#');
    if (hash) {
        *hash = 0;
    }
    char* q = strchr(rel, '?');
    if (q) {
        *q = 0;
    }
    url_decode(rel);
    for (char* p = rel; *p; p++) {
        if (*p == '\\') {
            *p = '/';
        }
    }
    while (rel[0] == '/') {
        memmove(rel, rel + 1, strlen(rel));
    }
    char joined[320];
    if (rel[0] == 0) {
        snprintf(joined, sizeof(joined), "%s", dir ? dir : "");
    } else if (!dir || !dir[0] || strstr(rel, "://")) {
        snprintf(joined, sizeof(joined), "%s", rel);
    } else {
        snprintf(joined, sizeof(joined), "%s%s", dir, rel);
    }

    char* parts[40];
    int np = 0;
    char* save = NULL;
    char* tok = strtok_r(joined, "/", &save);
    while (tok && np < 40) {
        if (tok[0] == 0 || strcmp(tok, ".") == 0) {
            tok = strtok_r(NULL, "/", &save);
            continue;
        }
        if (strcmp(tok, "..") == 0) {
            if (np > 0) {
                np--;
            }
        } else {
            parts[np++] = tok;
        }
        tok = strtok_r(NULL, "/", &save);
    }
    out[0] = 0;
    for (int i = 0; i < np; i++) {
        if (i) {
            strncat(out, "/", n - strlen(out) - 1);
        }
        strncat(out, parts[i], n - strlen(out) - 1);
    }
}

static bool attr_get(const char* tag, const char* end, const char* key, char* out, size_t out_n) {
    size_t klen = strlen(key);
    const char* p = tag;
    while (p + klen + 2 < end) {
        if ((p == tag || p[-1] == ' ' || p[-1] == '\n' || p[-1] == '\t' || p[-1] == '\r') &&
            strncmp(p, key, klen) == 0 && p[klen] == '=') {
            char quote = p[klen + 1];
            if (quote != '"' && quote != '\'') {
                p++;
                continue;
            }
            const char* v = p + klen + 2;
            const char* e = v;
            while (e < end && *e != quote) {
                e++;
            }
            size_t n = (size_t)(e - v);
            if (n >= out_n) {
                n = out_n - 1;
            }
            memcpy(out, v, n);
            out[n] = 0;
            return true;
        }
        p++;
    }
    return false;
}

static void tag_name(const char* p, const char* end, char* name, size_t name_n) {
    if (p < end && *p == '/') {
        p++;
    }
    while (p < end && (*p == ' ' || *p == '\t')) {
        p++;
    }
    const char* colon = NULL;
    const char* s = p;
    while (p < end && *p != ' ' && *p != '\t' && *p != '\r' && *p != '\n' && *p != '>' && *p != '/') {
        if (*p == ':') {
            colon = p + 1;
        }
        p++;
    }
    if (colon && colon < p) {
        s = colon;
    }
    size_t n = (size_t)(p - s);
    if (n >= name_n) {
        n = name_n - 1;
    }
    for (size_t i = 0; i < n; i++) {
        name[i] = ascii_lower(s[i]);
    }
    name[n] = 0;
}

/*
 * manifest 条目的字符串都放进一个字符串池（偏移 0 是空串），
 * 原先每条 280B 定长 × 2048 条 = 570KB 的 meta 结构，现在 ~40KB + OPF 大小。
 */
typedef struct {
    uint32_t id;
    uint32_t href;
    uint32_t media;
    uint32_t props;
} item_t;

typedef struct {
    item_t items[MAX_ITEMS];
    int nitems;
    int16_t spine[MAX_SPINE];
    int nspine;
    char opf_dir[256];
    char ncx_href[160];
    char nav_href[160];
    char* pool;
    size_t pool_len;
    size_t pool_cap;
} meta_t;

static const char* pool_str(const meta_t* m, uint32_t off) {
    return (m->pool && off < m->pool_len) ? m->pool + off : "";
}

static uint32_t pool_add(meta_t* m, const char* s) {
    size_t n = strlen(s);
    if (n == 0 || !m->pool) {
        return 0;
    }
    if (m->pool_len + n + 1 > m->pool_cap) {
        size_t need = m->pool_len + n + 1;
        size_t nc = m->pool_cap ? m->pool_cap * 2 : 65536;
        if (nc < need) {
            nc = need + 4096;
        }
        if (nc > 2 * 1024 * 1024) {
            return 0;
        }
        char* p = (char*)heap_caps_realloc(m->pool, nc, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (!p) {
            return 0;
        }
        m->pool = p;
        m->pool_cap = nc;
    }
    uint32_t off = (uint32_t)m->pool_len;
    memcpy(m->pool + off, s, n + 1);
    m->pool_len += n + 1;
    return off;
}

static bool meta_init(meta_t* m, size_t pool_hint) {
    memset(m, 0, sizeof(*m));
    /* 不要按 OPF 全长预留：双语圣经 OPF 很大，会与 ZIP 中央目录叠峰 */
    size_t cap = pool_hint;
    if (cap < 64 * 1024) {
        cap = 64 * 1024;
    }
    if (cap > 256 * 1024) {
        cap = 256 * 1024;
    }
    m->pool_cap = cap;
    m->pool = (char*)psram_alloc(m->pool_cap);
    if (!m->pool) {
        return false;
    }
    m->pool[0] = 0;
    m->pool_len = 1;
    return true;
}

static void meta_free(meta_t* m) {
    if (m) {
        free(m->pool);
        free(m);
    }
}

#define ITEM_ID(m, it) pool_str((m), (it)->id)
#define ITEM_HREF(m, it) pool_str((m), (it)->href)
#define ITEM_MEDIA(m, it) pool_str((m), (it)->media)
#define ITEM_PROPS(m, it) pool_str((m), (it)->props)

static int find_zip(mz_zip_archive* zip, const char* want) {
    if (!want || !want[0]) {
        return -1;
    }
    int idx = mz_zip_reader_locate_file(zip, want, NULL, 0);
    if (idx >= 0) {
        return idx;
    }
    mz_uint n = mz_zip_reader_get_num_files(zip);
    size_t lw = strlen(want);
    for (mz_uint i = 0; i < n; i++) {
        char name[256];
        if (mz_zip_reader_get_filename(zip, i, name, sizeof(name)) == 0) {
            continue;
        }
        if (strcmp(name, want) == 0) {
            return (int)i;
        }
        /* 大小写不敏感整路径 */
        size_t ln = strlen(name);
        if (ln == lw) {
            size_t k = 0;
            for (; k < ln; k++) {
                if (ascii_lower(name[k]) != ascii_lower(want[k])) {
                    break;
                }
            }
            if (k == ln) {
                return (int)i;
            }
        }
        if (lw && ln >= lw) {
            const char* tail = name + ln - lw;
            size_t k = 0;
            for (; k < lw; k++) {
                if (ascii_lower(tail[k]) != ascii_lower(want[k])) {
                    break;
                }
            }
            if (k == lw && (ln == lw || name[ln - lw - 1] == '/')) {
                return (int)i;
            }
        }
    }
    const char* base = strrchr(want, '/');
    base = base ? base + 1 : want;
    size_t lb = strlen(base);
    if (lb == 0) {
        return -1;
    }
    for (mz_uint i = 0; i < n; i++) {
        char name[256];
        if (mz_zip_reader_get_filename(zip, i, name, sizeof(name)) == 0) {
            continue;
        }
        const char* nb = strrchr(name, '/');
        nb = nb ? nb + 1 : name;
        size_t nbl = strlen(nb);
        if (nbl != lb) {
            continue;
        }
        size_t k = 0;
        for (; k < lb; k++) {
            if (ascii_lower(nb[k]) != ascii_lower(base[k])) {
                break;
            }
        }
        if (k == lb) {
            return (int)i;
        }
    }
    return -1;
}

typedef struct {
    FILE* fp;
    uint8_t* bounce;
} zip_io_t;

/* SPI DMA 不能直接写 PSRAM，先读进内部 RAM 再拷贝 */
static size_t zip_bounce_read(void* opaque, mz_uint64 file_ofs, void* pBuf, size_t n) {
    zip_io_t* io = (zip_io_t*)opaque;
    if (!io || !io->fp || !io->bounce || fseek(io->fp, (long)file_ofs, SEEK_SET) != 0) {
        return 0;
    }
    uint8_t* dst = (uint8_t*)pBuf;
    size_t left = n;
    while (left) {
        size_t chunk = left > 4096 ? 4096 : left;
        if (fread(io->bounce, 1, chunk, io->fp) != chunk) {
            return n - left;
        }
        memcpy(dst, io->bounce, chunk);
        dst += chunk;
        left -= chunk;
    }
    return n;
}

static char* extract_file(mz_zip_archive* zip, const char* want, size_t* out_len, size_t limit) {
    int idx = find_zip(zip, want);
    if (idx < 0) {
        return NULL;
    }
    mz_zip_archive_file_stat st;
    if (!mz_zip_reader_file_stat(zip, (mz_uint)idx, &st)) {
        return NULL;
    }
    if (st.m_is_encrypted || st.m_uncomp_size == 0 || st.m_uncomp_size > limit) {
        ESP_LOGW(TAG, "skip %s size=%u enc=%d", want, (unsigned)st.m_uncomp_size, (int)st.m_is_encrypted);
        return NULL;
    }
    char* buf = (char*)psram_alloc((size_t)st.m_uncomp_size + 64);
    if (!buf) {
        return NULL;
    }
    if (!mz_zip_reader_extract_to_mem(zip, (mz_uint)idx, buf, (size_t)st.m_uncomp_size, 0)) {
        ESP_LOGE(TAG, "extract fail %s uncomp=%u err=%d", want, (unsigned)st.m_uncomp_size, (int)mz_zip_get_last_error(zip));
        free(buf);
        return NULL;
    }
    buf[st.m_uncomp_size] = 0;
    if (out_len) {
        *out_len = (size_t)st.m_uncomp_size;
    }
    return buf;
}

static const char* find_ci(const char* s, const char* end, const char* lit) {
    size_t n = strlen(lit);
    for (const char* p = s; p + n <= end; p++) {
        size_t i = 0;
        for (; i < n; i++) {
            if (ascii_lower(p[i]) != lit[i]) {
                break;
            }
        }
        if (i == n) {
            return p;
        }
    }
    return NULL;
}

static bool is_block_tag(const char* name) {
    return name_is(name, strlen(name), "p") || name_is(name, strlen(name), "div") ||
           name_is(name, strlen(name), "li") || name_is(name, strlen(name), "tr") ||
           name_is(name, strlen(name), "br") || name_is(name, strlen(name), "hr") ||
           name_is(name, strlen(name), "h1") || name_is(name, strlen(name), "h2") ||
           name_is(name, strlen(name), "h3") || name_is(name, strlen(name), "h4") ||
           name_is(name, strlen(name), "h5") || name_is(name, strlen(name), "h6") ||
           name_is(name, strlen(name), "blockquote") || name_is(name, strlen(name), "section") ||
           name_is(name, strlen(name), "article");
}

static bool is_heading(const char* name) {
    return name_is(name, strlen(name), "h1") || name_is(name, strlen(name), "h2") ||
           name_is(name, strlen(name), "h3") || name_is(name, strlen(name), "title");
}

static void copy_title(char* title, const char* s, size_t n) {
    if (!title || title[0]) {
        return;
    }
    while (n && (*s == ' ' || *s == '\n' || *s == '\t' || *s == '\r')) {
        s++;
        n--;
    }
    size_t w = 0;
    while (n && w + 1 < EPUB_TOC_TITLE) {
        if (*s == '\n' || *s == '\r' || *s == '\t') {
            break;
        }
        title[w++] = *s++;
        n--;
    }
    while (w && title[w - 1] == ' ') {
        w--;
    }
    title[w] = 0;
}

/**
 * HTML → 文本的可续跑状态机。整章不必在内存里：解压回调每来一块就喂一块，
 * 块尾不完整的标签/实体/多字节字符留到下一块（carry），
 * 超长的注释、script/style/svg 用「等 closer」模式逐块跳过。
 */
#define HTML_CARRY_MAX (16 * 1024)

typedef struct {
    text_buf_t* out;
    char* title;
    bool capture;
    char cap[EPUB_TOC_TITLE];
    size_t capn;
    bool bom_done;
    char closer[24];   /* 非空：跳过模式，直到遇到该串 */
    int closer_skip;   /* 匹配后额外跳过的字节数 */
    char* work;        /* carry + 新块 的拼接缓冲（PSRAM） */
    size_t wcap;
    size_t carry_n;
} html_st_t;

static void html_set_skip(html_st_t* st, const char* closer, int skip) {
    snprintf(st->closer, sizeof(st->closer), "%.23s", closer);
    st->closer_skip = skip;
}

/** 进入跳过模式时的返回值：把 closer 长度-1 个尾字节留给下一块，保证跨块也能匹配。 */
static size_t html_skip_ret(const char* html, const char* from, const char* end, size_t closer_len) {
    const char* keep = end - (closer_len > 1 ? closer_len - 1 : 0);
    if (keep < from) {
        keep = from;
    }
    return (size_t)(keep - html);
}

/**
 * 处理 html[0..len)。返回已消费字节数；未消费的尾部由调用方留到下一块。
 * final=true 时全部消费。
 */
static size_t html_run(html_st_t* st, const char* html, size_t len, bool final) {
    text_buf_t* out = st->out;
    char* title = st->title;
    char* cap = st->cap;
#define capture (st->capture)
#define capn (st->capn)
    const char* p = html;
    const char* end = html + len;
    if (!st->bom_done) {
        if (len < 3 && !final) {
            return 0;
        }
        if (len >= 3 && (uint8_t)p[0] == 0xEF && (uint8_t)p[1] == 0xBB && (uint8_t)p[2] == 0xBF) {
            p += 3;
        }
        st->bom_done = true;
    }

    while (p < end && !out->full) {
        if (*p != '<') {
            if (*p == '&') {
                const char* semi = p + 1;
                while (semi < end && semi < p + 12 && *semi != ';' && *semi != '<') {
                    semi++;
                }
                if (semi >= end && !final && (size_t)(end - p) < 12) {
                    goto need_more;
                }
                uint32_t cp = 0;
                bool known = false;
                if (semi < end && *semi == ';') {
                    size_t n = (size_t)(semi - (p + 1));
                    if (p[1] == '#' && (p[2] == 'x' || p[2] == 'X')) {
                        cp = 0;
                        known = true;
                        for (size_t i = 3; i < n + 1; i++) {
                            int h = hex_val(p[i]);
                            if (h < 0) {
                                known = false;
                                break;
                            }
                            cp = (cp << 4) | (uint32_t)h;
                        }
                    } else if (p[1] == '#') {
                        cp = 0;
                        known = n > 1;
                        for (size_t i = 2; i < n + 1; i++) {
                            if (p[i] < '0' || p[i] > '9') {
                                known = false;
                                break;
                            }
                            cp = cp * 10u + (uint32_t)(p[i] - '0');
                        }
                    } else if (n == 3 && strncmp(p + 1, "amp", 3) == 0) {
                        cp = '&';
                        known = true;
                    } else if (n == 2 && strncmp(p + 1, "lt", 2) == 0) {
                        cp = '<';
                        known = true;
                    } else if (n == 2 && strncmp(p + 1, "gt", 2) == 0) {
                        cp = '>';
                        known = true;
                    } else if (n == 4 && strncmp(p + 1, "quot", 4) == 0) {
                        cp = '"';
                        known = true;
                    } else if (n == 4 && strncmp(p + 1, "apos", 4) == 0) {
                        cp = '\'';
                        known = true;
                    } else if (n == 4 && strncmp(p + 1, "nbsp", 4) == 0) {
                        cp = ' ';
                        known = true;
                    } else if (n == 5 && strncmp(p + 1, "mdash", 5) == 0) {
                        cp = 0x2014;
                        known = true;
                    } else if (n == 5 && strncmp(p + 1, "ndash", 5) == 0) {
                        cp = 0x2013;
                        known = true;
                    } else if (n == 6 && strncmp(p + 1, "hellip", 6) == 0) {
                        cp = 0x2026;
                        known = true;
                    } else if (n == 5 && strncmp(p + 1, "ldquo", 5) == 0) {
                        cp = 0x201C;
                        known = true;
                    } else if (n == 5 && strncmp(p + 1, "rdquo", 5) == 0) {
                        cp = 0x201D;
                        known = true;
                    }
                }
                if (known) {
                    if (capture) {
                        if (cp == ' ') {
                        if (capn && cap[capn - 1] != ' ' && capn + 1 < EPUB_TOC_TITLE) {
                            cap[capn++] = ' ';
                        }
                    } else if (cp >= 0x20 && cp < 0x80 && capn + 1 < EPUB_TOC_TITLE) {
                        cap[capn++] = (char)cp;
                    } else if (cp >= 0x80 && capn + 3 < EPUB_TOC_TITLE) {
                        char tmp[5];
                        text_buf_t one;
                        tb_init_fixed(&one, tmp, sizeof(tmp));
                        utf8_add(&one, cp);
                        if (capn + one.len < EPUB_TOC_TITLE) {
                            memcpy(cap + capn, tmp, one.len);
                            capn += one.len;
                        }
                    }
                    } else if (cp == ' ' || cp == '\t') {
                        tb_space(out);
                    } else {
                        utf8_add(out, cp);
                    }
                    p = semi + 1;
                    continue;
                }
            }
            unsigned char c = (unsigned char)*p;
            if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
                if (capture) {
                    if (capn && cap[capn - 1] != ' ' && capn + 1 < EPUB_TOC_TITLE) {
                        cap[capn++] = ' ';
                    }
                } else {
                    tb_space(out);
                }
                p++;
                continue;
            }
            if (capture) {
                if (capn + 1 < EPUB_TOC_TITLE) {
                    cap[capn++] = (char)*p;
                }
                p++;
                continue;
            }
            if (c < 0x80) {
                tb_add_ch(out, (char)c);
                p++;
            } else {
                int need = 1;
                if ((c & 0xE0) == 0xC0) {
                    need = 2;
                } else if ((c & 0xF0) == 0xE0) {
                    need = 3;
                } else if ((c & 0xF8) == 0xF0) {
                    need = 4;
                }
                if (p + need > end) {
                    if (!final) {
                        goto need_more;
                    }
                    break;
                }
                tb_add(out, p, (size_t)need);
                p += need;
            }
            continue;
        }

        if (p + 4 > end && !final) {
            goto need_more; /* 可能是 <!-- 的开头 */
        }
        if (p + 4 <= end && p[1] == '!' && p[2] == '-' && p[3] == '-') {
            const char* e = find_ci(p + 4, end, "-->");
            if (!e) {
                if (!final) {
                    html_set_skip(st, "-->", 3);
                    return html_skip_ret(html, p + 4, end, 3);
                }
                p = end;
                continue;
            }
            p = e + 3;
            continue;
        }
        const char* gt = memchr(p, '>', (size_t)(end - p));
        if (!gt) {
            if (!final) {
                goto need_more;
            }
            break;
        }
        bool closing = (p + 1 < end && p[1] == '/');
        char name[24];
        tag_name(p + 1, gt, name, sizeof(name));
        if (!closing && (name_is(name, strlen(name), "script") || name_is(name, strlen(name), "style") ||
                         name_is(name, strlen(name), "svg"))) {
            char closer[32];
            snprintf(closer, sizeof(closer), "</%.20s", name);
            const char* e = find_ci(gt + 1, end, closer);
            if (!e) {
                if (!final) {
                    html_set_skip(st, closer, 0);
                    return html_skip_ret(html, gt + 1, end, strlen(closer));
                }
                p = end;
                continue;
            }
            p = e;
            continue;
        }
        if (is_heading(name) && !closing) {
            if (capture && capn) {
                cap[capn] = 0;
                copy_title(title, cap, capn);
            }
            capture = title && !title[0];
            capn = 0;
            tb_nl(out);
        } else if (is_heading(name) && closing) {
            if (capture) {
                cap[capn] = 0;
                copy_title(title, cap, capn);
                capture = false;
                capn = 0;
            }
            tb_nl(out);
        } else if (is_block_tag(name)) {
            tb_nl(out);
        }
        p = gt + 1;
    }
    if (final) {
        if (capture && capn) {
            cap[capn] = 0;
            copy_title(title, cap, capn);
        }
        tb_nl(out);
        return len;
    }
    return (size_t)(p - html);
need_more:
    return (size_t)(p - html);
#undef capture
#undef capn
}

/** 喂一块数据。工作缓冲按需增长；返回 false 仅在内存不足时。 */
static bool html_feed(html_st_t* st, const char* data, size_t n, bool final) {
    size_t need = st->carry_n + n + 1;
    if (need > st->wcap) {
        size_t nc = need + 8192;
        char* p = (char*)heap_caps_realloc(st->work, nc, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (!p) {
            return false;
        }
        st->work = p;
        st->wcap = nc;
    }
    if (n) {
        memcpy(st->work + st->carry_n, data, n);
    }
    size_t wn = st->carry_n + n;
    st->carry_n = 0;
    size_t pos = 0;
    for (;;) {
        if (st->closer[0]) {
            size_t cl = strlen(st->closer);
            const char* e = find_ci(st->work + pos, st->work + wn, st->closer);
            if (!e) {
                if (final) {
                    st->closer[0] = 0;
                    pos = wn;
                    break;
                }
                size_t keep = wn - pos;
                if (keep > cl - 1) {
                    keep = cl - 1;
                }
                memmove(st->work, st->work + wn - keep, keep);
                st->carry_n = keep;
                return true;
            }
            pos = (size_t)(e - st->work) + (size_t)st->closer_skip;
            st->closer[0] = 0;
        }
        pos += html_run(st, st->work + pos, wn - pos, final);
        if (st->closer[0] && !final) {
            continue; /* 刚进入跳过模式，用上面的匹配把剩余尾字节处理掉 */
        }
        break;
    }
    if (st->out->full || final) {
        st->carry_n = 0;
        return true;
    }
    size_t rest = wn - pos;
    if (rest > HTML_CARRY_MAX) {
        /* 超长标签或实体：直接丢弃，跳到下一个 '>' */
        if (st->work[pos] == '<') {
            html_set_skip(st, ">", 1);
        }
        st->carry_n = 0;
        return true;
    }
    if (rest && pos) {
        memmove(st->work, st->work + pos, rest);
    }
    st->carry_n = rest;
    return true;
}

static void html_st_free(html_st_t* st) {
    free(st->work);
    st->work = NULL;
    st->wcap = 0;
    st->carry_n = 0;
}

/** 一次性版本（nav 标题等小段）。 */
static void html_to_text(const char* html, size_t len, text_buf_t* out, char* title) {
    html_st_t st;
    memset(&st, 0, sizeof(st));
    st.out = out;
    st.title = title;
    html_run(&st, html, len, true);
}

typedef struct {
    epub_chapter_t* toc;
    int n;
    int cap;
} toc_build_t;

static bool toc_push(toc_build_t* b, uint32_t off, const char* title) {
    if (!b || !title || !title[0] || b->n >= EPUB_TOC_MAX) {
        return false;
    }
    if (b->n > 0 && b->toc[b->n - 1].offset == off && strcmp(b->toc[b->n - 1].title, title) == 0) {
        return true;
    }
    if (b->n >= b->cap) {
        /* 倍增失败时改小步扩容：否则会卡在 1024（下一档 2048×132B 分配失败） */
        int nc = b->cap ? b->cap * 2 : 64;
        if (nc > EPUB_TOC_MAX) {
            nc = EPUB_TOC_MAX;
        }
        epub_chapter_t* p = NULL;
        while (nc > b->cap) {
            p = (epub_chapter_t*)psram_alloc((size_t)nc * sizeof(*p));
            if (p) {
                break;
            }
            if (nc - b->cap <= 64) {
                break; /* The minimum step failed; do not retry it forever. */
            }
            int step = (nc - b->cap) / 2;
            if (step < 64) {
                step = 64;
            }
            nc = b->cap + step;
            if (nc > EPUB_TOC_MAX) {
                nc = EPUB_TOC_MAX;
            }
            if (nc <= b->cap) {
                break;
            }
        }
        if (!p) {
            ESP_LOGW(
                TAG, "toc grow failed at %d free_psram=%uKB largest=%uKB", b->n,
                (unsigned)(heap_caps_get_free_size(MALLOC_CAP_SPIRAM) / 1024),
                (unsigned)(heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM) / 1024)
            );
            return false;
        }
        if (b->toc) {
            memcpy(p, b->toc, (size_t)b->n * sizeof(*p));
            free(b->toc);
        }
        memset(p + b->n, 0, (size_t)(nc - b->n) * sizeof(*p));
        b->toc = p;
        b->cap = nc;
    }
    b->toc[b->n].offset = off;
    snprintf(b->toc[b->n].title, EPUB_TOC_TITLE, "%s", title);
    b->n++;
    return true;
}

static int spine_index_for_href(meta_t* m, const char* dir, const char* href) {
    char path[192];
    path_join(path, sizeof(path), dir, href);
    /* nav/ncx 常带 #锚点；不剥掉会匹配失败，末章 TOC 对不上 spine */
    char* cut = strpbrk(path, "#?");
    if (cut) {
        *cut = 0;
    }
    for (int i = 0; i < m->nspine; i++) {
        const char* ih = ITEM_HREF(m, &m->items[m->spine[i]]);
        if (strcmp(ih, path) == 0) {
            return i;
        }
    }
    const char* base = strrchr(path, '/');
    base = base ? base + 1 : path;
    for (int i = 0; i < m->nspine; i++) {
        const char* ih = ITEM_HREF(m, &m->items[m->spine[i]]);
        const char* ib = strrchr(ih, '/');
        ib = ib ? ib + 1 : ih;
        if (base[0] && strcmp(ib, base) == 0) {
            return i;
        }
    }
    return -1;
}

static void dir_of(const char* path, char* dir, size_t n) {
    snprintf(dir, n, "%s", path ? path : "");
    char* slash = strrchr(dir, '/');
    if (slash) {
        slash[1] = 0;
    } else {
        dir[0] = 0;
    }
}

static void parse_nav_points(
    const char* xml, size_t len, meta_t* m, const char* dir, toc_build_t* toc
) {
    const char* p = xml;
    const char* end = xml + len;
    while (p < end && toc->n < EPUB_TOC_MAX) {
        const char* np = find_ci(p, end, "<navpoint");
        const char* anchor = find_ci(p, end, "<a ");
        const char* use = NULL;
        bool is_a = false;
        if (np && (!anchor || np < anchor)) {
            use = np;
        } else if (anchor) {
            use = anchor;
            is_a = true;
        }
        if (!use) {
            break;
        }
        const char* gt = memchr(use, '>', (size_t)(end - use));
        if (!gt) {
            break;
        }
        char href[160];
        href[0] = 0;
        if (is_a) {
            attr_get(use, gt, "href", href, sizeof(href));
        }
        const char* region_end = end;
        const char* next = find_ci(gt + 1, end, is_a ? "<a " : "<navpoint");
        if (next) {
            region_end = next;
        }
        if (!is_a) {
            const char* content = find_ci(gt + 1, region_end, "<content");
            if (content) {
                const char* cgt = memchr(content, '>', (size_t)(region_end - content));
                if (cgt) {
                    attr_get(content, cgt, "src", href, sizeof(href));
                }
            }
        }
        char title[EPUB_TOC_TITLE];
        title[0] = 0;
        if (is_a) {
            const char* te = find_ci(gt + 1, region_end, "</a");
            if (te && te > gt + 1) {
                text_buf_t tmp;
                tb_init_fixed(&tmp, title, sizeof(title) - 1);
                title[0] = 0;
                html_to_text(gt + 1, (size_t)(te - (gt + 1)), &tmp, NULL);
                if (tmp.len >= sizeof(title)) {
                    tmp.len = sizeof(title) - 1;
                }
                title[tmp.len] = 0;
                for (char* c = title; *c; c++) {
                    if (*c == '\n') {
                        *c = 0;
                        break;
                    }
                }
            }
        } else {
            const char* text = find_ci(gt + 1, region_end, "<text");
            if (text) {
                const char* tgt = memchr(text, '>', (size_t)(region_end - text));
                const char* tend = tgt ? find_ci(tgt + 1, region_end, "</text") : NULL;
                if (tgt && tend && tend > tgt + 1) {
                    copy_title(title, tgt + 1, (size_t)(tend - (tgt + 1)));
                }
            }
        }
        if (href[0] && title[0]) {
            int si = spine_index_for_href(m, dir, href);
            if (si >= 0) {
                if (!toc_push(toc, (uint32_t)si, title)) {
                    ESP_LOGW(TAG, "toc stop at %d while parsing nav", toc->n);
                    break;
                }
            }
        }
        p = gt + 1;
    }
}

static bool parse_container(const char* xml, char* opf, size_t n) {
    const char* p = xml;
    const char* end = xml + strlen(xml);
    while (p < end) {
        const char* tag = find_ci(p, end, "<rootfile");
        if (!tag) {
            return false;
        }
        const char* gt = memchr(tag, '>', (size_t)(end - tag));
        if (!gt) {
            return false;
        }
        char media[64];
        char full[192];
        media[0] = 0;
        full[0] = 0;
        attr_get(tag, gt, "media-type", media, sizeof(media));
        attr_get(tag, gt, "full-path", full, sizeof(full));
        if (full[0] && (!media[0] || strstr(media, "oebps-package"))) {
            for (char* c = full; *c; c++) {
                if (*c == '\\') {
                    *c = '/';
                }
            }
            snprintf(opf, n, "%s", full);
            return true;
        }
        p = gt + 1;
    }
    return false;
}

static uint32_t id_hash(const char* s) {
    uint32_t h = 2166136261u;
    for (; *s; s++) {
        h ^= (unsigned char)*s;
        h *= 16777619u;
    }
    return h;
}

static void parse_opf(const char* xml, meta_t* m) {
    const char* end = xml + strlen(xml);
    char toc_id[40];
    toc_id[0] = 0;
    int16_t* id_slot = (int16_t*)psram_alloc(4096 * sizeof(int16_t));
    if (id_slot) {
        for (int i = 0; i < 4096; i++) {
            id_slot[i] = -1;
        }
    }
    for (int pass = 0; pass < 2; pass++) {
        const char* p = xml;
        while (p < end) {
            const char* lt = memchr(p, '<', (size_t)(end - p));
            if (!lt) {
                break;
            }
            const char* gt = memchr(lt, '>', (size_t)(end - lt));
            if (!gt) {
                break;
            }
            char name[24];
            tag_name(lt + 1, gt, name, sizeof(name));
            if (pass == 0 && name_is(name, strlen(name), "item") && m->nitems < MAX_ITEMS) {
                item_t* it = &m->items[m->nitems];
                memset(it, 0, sizeof(*it));
                char id[40];
                char href[160];
                char full[160];
                char media[48];
                char props[32];
                id[0] = href[0] = full[0] = media[0] = props[0] = 0;
                attr_get(lt, gt, "id", id, sizeof(id));
                attr_get(lt, gt, "href", href, sizeof(href));
                attr_get(lt, gt, "media-type", media, sizeof(media));
                attr_get(lt, gt, "properties", props, sizeof(props));
                path_join(full, sizeof(full), m->opf_dir, href);
                if (id[0] && full[0]) {
                    it->id = pool_add(m, id);
                    it->href = pool_add(m, full);
                    it->media = pool_add(m, media);
                    it->props = pool_add(m, props);
                    if (id_slot) {
                        uint32_t h = id_hash(id) & 4095u;
                        for (int n = 0; n < 4096; n++) {
                            int s = (int)((h + (uint32_t)n) & 4095u);
                            if (id_slot[s] < 0) {
                                id_slot[s] = (int16_t)m->nitems;
                                break;
                            }
                        }
                    }
                    m->nitems++;
                }
            } else if (pass == 1 && name_is(name, strlen(name), "itemref") && m->nspine < MAX_SPINE) {
                char idref[40];
                if (attr_get(lt, gt, "idref", idref, sizeof(idref))) {
                    int found = -1;
                    if (id_slot && idref[0]) {
                        uint32_t h = id_hash(idref) & 4095u;
                        for (int n = 0; n < 4096 && found < 0; n++) {
                            int s = (int)((h + (uint32_t)n) & 4095u);
                            int ix = id_slot[s];
                            if (ix < 0) {
                                break;
                            }
                            if (strcmp(ITEM_ID(m, &m->items[ix]), idref) == 0) {
                                found = ix;
                            }
                        }
                    }
                    if (found < 0) {
                        for (int i = 0; i < m->nitems; i++) {
                            if (strcmp(ITEM_ID(m, &m->items[i]), idref) == 0) {
                                found = i;
                                break;
                            }
                        }
                    }
                    if (found >= 0) {
                        m->spine[m->nspine++] = (int16_t)found;
                    }
                }
            } else if (pass == 0 && name_is(name, strlen(name), "spine")) {
                attr_get(lt, gt, "toc", toc_id, sizeof(toc_id));
            }
            p = gt + 1;
        }
    }
    for (int i = 0; i < m->nitems; i++) {
        item_t* it = &m->items[i];
        const char* href = ITEM_HREF(m, it);
        if (strstr(ITEM_MEDIA(m, it), "dtbncx") || ends_ci(href, ".ncx") ||
            (toc_id[0] && strcmp(ITEM_ID(m, it), toc_id) == 0)) {
            snprintf(m->ncx_href, sizeof(m->ncx_href), "%s", href);
        }
        if (strstr(ITEM_PROPS(m, it), "nav")) {
            snprintf(m->nav_href, sizeof(m->nav_href), "%s", href);
        }
    }
    free(id_slot);
}

static bool html_media(const meta_t* m, const item_t* it) {
    if (strstr(ITEM_MEDIA(m, it), "html")) {
        return true;
    }
    const char* href = ITEM_HREF(m, it);
    return ends_ci(href, ".xhtml") || ends_ci(href, ".html") || ends_ci(href, ".htm");
}

static void basename_title(const char* href, char* title) {
    const char* b = strrchr(href, '/');
    b = b ? b + 1 : href;
    snprintf(title, EPUB_TOC_TITLE, "%s", b);
    char* cut = strpbrk(title, "#?");
    if (cut) {
        *cut = 0;
    }
    char* dot = strrchr(title, '.');
    if (dot) {
        *dot = 0;
    }
}

struct epub_book {
    char path[192];
    char idx_path[192];
    char ch_dir[192];
    uint32_t epub_size;
    uint32_t href_off;
    mz_zip_archive* zip;
    zip_io_t io;
    bool zip_open;
    int nspine;
    char (*href)[160];
    int ntoc;
    epub_chapter_t* toc;
    bool cache_use;
};

typedef struct {
    char magic[8];
    uint32_t epub_size;
    uint32_t epub_mtime;
    uint32_t nspine;
    uint32_t ntoc;
    uint32_t href_off;
} idx_hdr_t;

typedef struct {
    uint32_t spine;
    char title[EPUB_TOC_TITLE];
} idx_toc_t;

static bool open_zip(mz_zip_archive* zip, zip_io_t* io, const char* path) {
    memset(io, 0, sizeof(*io));
    io->fp = fopen(path, "rb");
    io->bounce = (uint8_t*)heap_caps_malloc(4096, MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA);
    if (!io->bounce) {
        io->bounce = (uint8_t*)psram_alloc(4096);
    }
    if (!io->fp || !io->bounce || fseek(io->fp, 0, SEEK_END) != 0) {
        return false;
    }
    long zsize = ftell(io->fp);
    zip->m_pRead = zip_bounce_read;
    zip->m_pIO_opaque = io;
    if (zsize <= 0 || !mz_zip_reader_init(zip, (mz_uint64)zsize, 0)) {
        return false;
    }
    return true;
}

static uint32_t path_key(const char* s) {
    uint32_t h = 2166136261u;
    for (const unsigned char* p = (const unsigned char*)s; *p; p++) {
        h ^= *p;
        h *= 16777619u;
    }
    return h;
}

static void cache_prepare(epub_book_t* book, const char* path, uint32_t size) {
    snprintf(book->path, sizeof(book->path), "%s", path);
    book->epub_size = size;
    const char* slash = strchr(path + 1, '/');
    char root[64];
    if (slash) {
        snprintf(root, sizeof(root), "%.*s/.epdiy", (int)(slash - path), path);
    } else {
        snprintf(root, sizeof(root), "/fs/.epdiy");
    }
    mkdir(root, 0777);
    char sub[80];
    snprintf(sub, sizeof(sub), "%s/idx", root);
    mkdir(sub, 0777);
    snprintf(sub, sizeof(sub), "%s/ch", root);
    mkdir(sub, 0777);
    snprintf(sub, sizeof(sub), "%s/pg", root);
    mkdir(sub, 0777);
    uint32_t key = path_key(path);
    snprintf(book->idx_path, sizeof(book->idx_path), "%s/idx/%08x.idx", root, (unsigned)key);
    snprintf(book->ch_dir, sizeof(book->ch_dir), "%s/ch/%08x", root, (unsigned)key);
    mkdir(book->ch_dir, 0777);
}

static bool load_idx(epub_book_t* book) {
    storage_txn_recover_path(book->idx_path);
    FILE* f = fopen(book->idx_path, "rb");
    if (!f) {
        return false;
    }
    idx_hdr_t hdr;
    struct stat st;
    struct stat cache_st;
    epub_chapter_t* toc = NULL;
    if (fread(&hdr, sizeof(hdr), 1, f) != 1 || memcmp(hdr.magic, "EPDIX06", 8) != 0 ||
        hdr.epub_size != book->epub_size || stat(book->path, &st) != 0 ||
        (uint32_t)st.st_mtime != hdr.epub_mtime || hdr.nspine == 0 || hdr.nspine > MAX_SPINE ||
        hdr.ntoc > EPUB_TOC_MAX ||
        hdr.href_off != sizeof(hdr) + (size_t)hdr.ntoc * sizeof(idx_toc_t) ||
        fstat(fileno(f), &cache_st) != 0 ||
        (uint64_t)cache_st.st_size != (uint64_t)hdr.href_off + (uint64_t)hdr.nspine * 160u) {
        goto invalid;
    }
    if (hdr.ntoc > 0) {
        toc = (epub_chapter_t*)psram_alloc(hdr.ntoc * sizeof(*toc));
        if (!toc) {
            fclose(f);
            return false;
        }
    }
    for (uint32_t i = 0; i < hdr.ntoc; i++) {
        idx_toc_t rec;
        if (fread(&rec, sizeof(rec), 1, f) != 1 || rec.spine >= hdr.nspine ||
            !memchr(rec.title, 0, sizeof(rec.title))) {
            goto invalid;
        }
        toc[i].offset = rec.spine;
        memcpy(toc[i].title, rec.title, sizeof(toc[i].title));
    }
    fclose(f);
    free(book->toc);
    book->toc = toc;
    book->nspine = (int)hdr.nspine;
    book->ntoc = (int)hdr.ntoc;
    book->href_off = hdr.href_off;
    ESP_LOGI(TAG, "idx cache hit spine=%d toc=%d", book->nspine, book->ntoc);
    return true;
invalid:
    free(toc);
    fclose(f);
    remove(book->idx_path);
    return false;
}

static bool save_idx(epub_book_t* book) {
    if (!book->href || book->nspine <= 0) {
        return false;
    }
    storage_txn_t* txn = storage_txn_begin(book->idx_path);
    if (!txn) {
        return false;
    }
    idx_hdr_t hdr;
    memset(&hdr, 0, sizeof(hdr));
    memcpy(hdr.magic, "EPDIX06", 8);
    hdr.epub_size = book->epub_size;
    struct stat st;
    hdr.epub_mtime = (stat(book->path, &st) == 0) ? (uint32_t)st.st_mtime : 0;
    hdr.nspine = (uint32_t)book->nspine;
    hdr.ntoc = (uint32_t)book->ntoc;
    hdr.href_off = (uint32_t)(sizeof(hdr) + (size_t)book->ntoc * sizeof(idx_toc_t));
    bool ok = storage_txn_write(txn, &hdr, sizeof(hdr));
    for (int i = 0; ok && i < book->ntoc; i++) {
        idx_toc_t rec;
        memset(&rec, 0, sizeof(rec));
        rec.spine = book->toc[i].offset;
        snprintf(rec.title, sizeof(rec.title), "%s", book->toc[i].title);
        ok = storage_txn_write(txn, &rec, sizeof(rec));
    }
    if (ok) {
        ok = storage_txn_write(txn, book->href, (size_t)book->nspine * 160u);
    }
    if (!ok) {
        storage_txn_abort(txn);
        return false;
    }
    if (!storage_txn_commit(txn)) {
        return false;
    }
    book->href_off = hdr.href_off;
    ESP_LOGI(TAG, "idx cache write %s spine=%d", book->idx_path, book->nspine);
    return true;
}

static bool read_href(epub_book_t* book, int index, char* href, size_t n) {
    if (book->href) {
        snprintf(href, n, "%s", book->href[index]);
        return href[0] != 0;
    }
    FILE* f = fopen(book->idx_path, "rb");
    if (!f) {
        return false;
    }
    if (fseek(f, (long)(book->href_off + (uint32_t)index * 160), SEEK_SET) != 0) {
        fclose(f);
        return false;
    }
    char tmp[160];
    memset(tmp, 0, sizeof(tmp));
    bool ok = fread(tmp, 1, 160, f) == 160;
    fclose(f);
    if (!ok) {
        return false;
    }
    tmp[159] = 0;
    snprintf(href, n, "%s", tmp);
    return href[0] != 0;
}

/* 章节纯文本缓存：无头部的 UTF-8 文件，可直接交给 txt_source 按需分页 */
static void chapter_path(const epub_book_t* book, int index, char* out, size_t n) {
    snprintf(out, n, "%.180s/%04d.u8", book->ch_dir, index);
}

typedef struct {
    html_st_t html;
    bool mem_fail;
    int64_t yielded_at;
    epub_extract_cancel_fn cancel;
    void* cancel_user;
    unsigned cancel_generation;
    bool cancelled;
} chapter_ctx_t;

static bool chapter_cancelled(chapter_ctx_t* c) {
    if (!c->cancelled) {
        c->cancelled = c->cancel ? c->cancel(c->cancel_user) :
            atomic_load_explicit(&s_extract_cancel_generation, memory_order_relaxed) != c->cancel_generation;
    }
    return c->cancelled;
}

static void close_zip(mz_zip_archive* zip, zip_io_t* io);

static size_t on_html_chunk(void* opaque, mz_uint64 file_ofs, const void* buf, size_t n) {
    (void)file_ofs;
    chapter_ctx_t* c = (chapter_ctx_t*)opaque;
    if (chapter_cancelled(c) || c->mem_fail || c->html.out->io_err) {
        return 0;
    }
    if (!html_feed(&c->html, (const char*)buf, n, false)) {
        c->mem_fail = true;
        return 0;
    }
    int64_t now = esp_timer_get_time();
    if (now - c->yielded_at >= 20000) {
        c->yielded_at = now;
        vTaskDelay(1);
    }
    return c->html.out->io_err ? 0 : n;
}

static void release_zip(epub_book_t* book) {
    if (!book) {
        return;
    }
    close_zip(book->zip, &book->io);
    book->zip_open = false;
    if (book->zip) {
        memset(book->zip, 0, sizeof(*book->zip));
    }
}

void epub_release_zip(epub_book_t* book) {
    release_zip(book);
}

void epub_release_toc(epub_book_t* book) {
    if (!book) {
        return;
    }
    free(book->toc);
    book->toc = NULL;
    book->ntoc = 0;
}

/** 解析完成后把 toc 收成实际条数，避免长期占着 EPUB_TOC_MAX 满表。 */
static void shrink_toc(epub_book_t* book) {
    if (!book || !book->toc || book->ntoc <= 0) {
        if (book && book->toc && book->ntoc <= 0) {
            free(book->toc);
            book->toc = NULL;
        }
        return;
    }
    if (book->ntoc >= EPUB_TOC_MAX) {
        return;
    }
    size_t bytes = (size_t)book->ntoc * sizeof(epub_chapter_t);
    epub_chapter_t* slim = (epub_chapter_t*)psram_alloc(bytes);
    if (!slim) {
        return;
    }
    memcpy(slim, book->toc, bytes);
    free(book->toc);
    book->toc = slim;
}

static bool ensure_zip(epub_book_t* book) {
    if (book->zip_open) {
        return true;
    }
    if (!book->zip) {
        book->zip = (mz_zip_archive*)psram_alloc(sizeof(*book->zip));
        if (!book->zip) {
            return false;
        }
    }
    memset(book->zip, 0, sizeof(*book->zip));
    book->zip->m_pAlloc = zip_alloc;
    book->zip->m_pFree = zip_free;
    book->zip->m_pRealloc = zip_realloc;
    if (!open_zip(book->zip, &book->io, book->path)) {
        return false;
    }
    book->zip_open = true;
    return true;
}

static void close_zip(mz_zip_archive* zip, zip_io_t* io) {
    if (zip && zip->m_pState) {
        mz_zip_reader_end(zip);
    }
    if (io && io->fp) {
        fclose(io->fp);
        io->fp = NULL;
    }
    if (io && io->bounce) {
        free(io->bounce);
        io->bounce = NULL;
    }
}

epub_book_t* epub_open(const char* path) {
    s_err = "";
    if (!path) {
        s_err = "路径为空";
        return NULL;
    }
    struct stat st;
    if (stat(path, &st) != 0 || st.st_size <= 0) {
        s_err = "无法打开 EPUB";
        return NULL;
    }
    epub_book_t* book = (epub_book_t*)psram_alloc(sizeof(*book));
    if (!book) {
        s_err = "内存不足";
        return NULL;
    }
    memset(book, 0, sizeof(*book));
    if (!storage_cache_use_acquire()) {
        s_err = "缓存维护中";
        free(book);
        return NULL;
    }
    book->cache_use = true;
    cache_prepare(book, path, (uint32_t)st.st_size);
    if (load_idx(book)) {
        return book;
    }
    if (!ensure_zip(book)) {
        s_err = "无法打开 EPUB";
        ESP_LOGE(TAG, "open zip failed %s", path);
        epub_close(book);
        return NULL;
    }
    mz_zip_archive* zip = book->zip;

    size_t clen = 0;
    char* container = extract_file(zip, "META-INF/container.xml", &clen, 64 * 1024);
    char opf_path[192];
    bool got = container && parse_container(container, opf_path, sizeof(opf_path));
    free(container);
    if (!got) {
        s_err = container ? "没有 OPF" : "缺少 container.xml";
        epub_close(book);
        return NULL;
    }

    size_t olen = 0;
    char* opf = extract_file(zip, opf_path, &olen, 1024 * 1024);
    if (!opf) {
        s_err = "无法读取 OPF";
        epub_close(book);
        return NULL;
    }
    meta_t* meta = (meta_t*)psram_alloc(sizeof(*meta));
    if (!meta || !meta_init(meta, olen)) {
        s_err = "内存不足";
        free(opf);
        meta_free(meta);
        epub_close(book);
        return NULL;
    }
    dir_of(opf_path, meta->opf_dir, sizeof(meta->opf_dir));
    parse_opf(opf, meta);
    free(opf);
    if (meta->nspine <= 0) {
        s_err = "没有正文目录";
        meta_free(meta);
        epub_close(book);
        return NULL;
    }

    book->href = (char (*)[160])psram_alloc((size_t)meta->nspine * 160);
    if (!book->href) {
        s_err = "内存不足";
        meta_free(meta);
        epub_close(book);
        return NULL;
    }
    book->nspine = meta->nspine;
    for (int i = 0; i < meta->nspine; i++) {
        snprintf(book->href[i], 160, "%s", ITEM_HREF(meta, &meta->items[meta->spine[i]]));
    }

    toc_build_t tb;
    memset(&tb, 0, sizeof(tb));
    if (meta->nav_href[0]) {
        char dir[256];
        dir_of(meta->nav_href, dir, sizeof(dir));
        size_t nlen = 0;
        /* 双语圣经 nav 常超过 512KB；过小会整文件跳过，目录残缺 */
        char* nav = extract_file(zip, meta->nav_href, &nlen, 2 * 1024 * 1024);
        if (nav) {
            parse_nav_points(nav, nlen, meta, dir, &tb);
            free(nav);
            ESP_LOGI(TAG, "nav toc entries=%d", tb.n);
        } else {
            ESP_LOGW(TAG, "nav extract skipped/failed %s", meta->nav_href);
        }
    }
    if (tb.n == 0 && meta->ncx_href[0]) {
        char dir[256];
        dir_of(meta->ncx_href, dir, sizeof(dir));
        size_t nlen = 0;
        char* ncx = extract_file(zip, meta->ncx_href, &nlen, 2 * 1024 * 1024);
        if (ncx) {
            parse_nav_points(ncx, nlen, meta, dir, &tb);
            free(ncx);
            ESP_LOGI(TAG, "ncx toc entries=%d", tb.n);
        }
    }
    if (tb.n == 0) {
        for (int i = 0; i < meta->nspine && tb.n < EPUB_TOC_MAX; i++) {
            const item_t* it = &meta->items[meta->spine[i]];
            if (!html_media(meta, it)) {
                continue;
            }
            char title[EPUB_TOC_TITLE];
            basename_title(ITEM_HREF(meta, it), title);
            if (!toc_push(&tb, (uint32_t)i, title)) {
                break;
            }
        }
    }
    if (tb.n >= EPUB_TOC_MAX) {
        ESP_LOGW(TAG, "toc truncated at EPUB_TOC_MAX=%d", EPUB_TOC_MAX);
    }
    book->toc = tb.toc;
    book->ntoc = tb.n;
    /* meta 字符串池可先丢掉，再缩 toc / 写 idx */
    meta_free(meta);
    shrink_toc(book);
    ESP_LOGI(TAG, "epub parsed spine=%d toc=%d", book->nspine, book->ntoc);
    if (save_idx(book)) {
        free(book->href);
        book->href = NULL;
    }
    /* 中央目录对金庸这类大书可达数 MB：解析完立刻关掉，章文按需 reopen */
    release_zip(book);
    ESP_LOGI(
        TAG, "epub zip released free_psram=%u KB",
        (unsigned)(heap_caps_get_free_size(MALLOC_CAP_SPIRAM) / 1024)
    );
    return book;
}

void epub_close(epub_book_t* book) {
    if (!book) {
        return;
    }
    release_zip(book);
    free(book->zip);
    book->zip = NULL;
    free(book->href);
    book->href = NULL;
    free(book->toc);
    book->toc = NULL;
    if (book->cache_use) {
        storage_cache_use_release();
    }
    free(book);
}

int epub_spine_count(const epub_book_t* book) {
    return book ? book->nspine : 0;
}

int epub_toc_count(const epub_book_t* book) {
    return (book && book->toc) ? book->ntoc : 0;
}

bool epub_toc_get(const epub_book_t* book, int i, uint32_t* spine, char* title, size_t title_n) {
    if (!book || !book->toc || i < 0 || i >= book->ntoc) {
        return false;
    }
    if (spine) {
        *spine = book->toc[i].offset;
    }
    if (title && title_n) {
        snprintf(title, title_n, "%s", book->toc[i].title);
    }
    return true;
}

int epub_fill_toc(const epub_book_t* book, epub_chapter_t* chaps, int chap_max) {
    if (!book || !book->toc || !chaps || chap_max <= 0) {
        return 0;
    }
    int n = book->ntoc;
    if (n > chap_max) {
        n = chap_max;
    }
    for (int i = 0; i < n; i++) {
        chaps[i] = book->toc[i];
    }
    return n;
}

bool epub_spine_file_ex(
    epub_book_t* book, int index, char* path, size_t path_n, uint32_t* out_len,
    epub_extract_cancel_fn cancel, void* user
) {
    if (out_len) {
        *out_len = 0;
    }
    if (!book || !path || index < 0 || index >= book->nspine) {
        return false;
    }
    chapter_ctx_t ctx = {
        .cancel = cancel,
        .cancel_user = user,
        .cancel_generation = atomic_load_explicit(&s_extract_cancel_generation, memory_order_relaxed),
    };
    if (chapter_cancelled(&ctx)) {
        return false;
    }
    chapter_path(book, index, path, path_n);
    storage_txn_recover_path(path);
    struct stat st;
    if (stat(path, &st) == 0) {
        if (st.st_size > 0) {
            if (out_len) {
                *out_len = (uint32_t)st.st_size;
            }
            return true;
        }
        /* 0 字节可能是以前解压失败留下的占位；删掉后重试，否则永远「没有正文」 */
        remove(path);
    }
    if (!ensure_zip(book)) {
        ESP_LOGW(TAG, "chapter %d ensure_zip fail internal=%uKB", index + 1,
                 (unsigned)(heap_caps_get_free_size(MALLOC_CAP_INTERNAL) / 1024));
        return false;
    }
    bool ok_out = false;
    char href[256];
    if (!read_href(book, index, href, sizeof(href))) {
        goto done;
    }
    int zi = find_zip(book->zip, href);
    mz_zip_archive_file_stat zst;
    memset(&zst, 0, sizeof(zst));
    if (zi < 0 || !mz_zip_reader_file_stat(book->zip, (mz_uint)zi, &zst) ||
        zst.m_is_encrypted || zst.m_uncomp_size == 0) {
        ESP_LOGW(TAG, "chapter %d missing/empty/encrypted %s", index + 1, href);
        goto done;
    }
    storage_txn_t* txn = storage_txn_begin(path);
    if (!txn) {
        goto done;
    }
    uint8_t* iob = (uint8_t*)heap_caps_malloc(8192, MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA | MALLOC_CAP_8BIT);
    if (!iob) {
        iob = (uint8_t*)psram_alloc(8192);
    }
    if (!iob) {
        storage_txn_abort(txn);
        ESP_LOGW(TAG, "chapter %d no buffer", index + 1);
        goto done;
    }
    text_buf_t tb;
    memset(&tb, 0, sizeof(tb));
    tb.buf = (char*)iob;
    tb.cap = 8192;
    tb.fd = 0; /* Stream mode; txn owns the actual file descriptor. */
    tb.txn = txn;
    ctx.html.out = &tb;

    int64_t t0 = esp_timer_get_time();
    mz_bool ok = mz_zip_reader_extract_to_callback(book->zip, (mz_uint)zi, on_html_chunk, &ctx, 0);
    if (ok && !ctx.mem_fail && !tb.io_err && !chapter_cancelled(&ctx)) {
        html_feed(&ctx.html, NULL, 0, true);
    }
    if (!ctx.cancelled) {
        tb_flush(&tb);
    }
    html_st_free(&ctx.html);
    free(iob);
    if (!ok || ctx.mem_fail || tb.io_err || chapter_cancelled(&ctx) || tb.total == 0) {
        ESP_LOGW(TAG, "chapter %d extraction failed or has no text", index + 1);
        storage_txn_abort(txn);
        goto done;
    }
    if (!storage_txn_commit(txn)) {
        goto done;
    }
    if (out_len) {
        *out_len = (uint32_t)tb.total;
    }
    ESP_LOGI(
        TAG, "chapter %d/%d html=%u text=%u %d ms", index + 1, book->nspine, (unsigned)zst.m_uncomp_size,
        (unsigned)tb.total, (int)((esp_timer_get_time() - t0) / 1000)
    );
    ok_out = true;
done:
    release_zip(book);
    return ok_out;
}

bool epub_spine_file(epub_book_t* book, int index, char* path, size_t path_n, uint32_t* out_len) {
    return epub_spine_file_ex(book, index, path, path_n, out_len, NULL, NULL);
}

char* epub_load_spine(epub_book_t* book, int index, size_t* out_len) {
    if (out_len) {
        *out_len = 0;
    }
    char path[224];
    uint32_t len = 0;
    if (!epub_spine_file(book, index, path, sizeof(path), &len) || len == 0) {
        return NULL;
    }
    char* buf = (char*)psram_alloc((size_t)len + 1);
    if (!buf) {
        return NULL;
    }
    int fd = open(path, O_RDONLY);
    if (fd < 0) {
        free(buf);
        return NULL;
    }
    uint32_t got = 0;
    while (got < len) {
        ssize_t r = read(fd, buf + got, len - got);
        if (r <= 0) {
            break;
        }
        got += (uint32_t)r;
    }
    close(fd);
    if (got != len) {
        free(buf);
        return NULL;
    }
    buf[len] = 0;
    if (out_len) {
        *out_len = len;
    }
    return buf;
}

static bool page_file(epub_book_t* book, int index, uint32_t layout, char* out, size_t n, bool create) {
    char root[192];
    snprintf(root, sizeof(root), "%s", book->ch_dir);
    char* mark = strstr(root, "/ch/");
    if (!mark) {
        return false;
    }
    *mark = 0;
    char dir[220];
    snprintf(dir, sizeof(dir), "%s/pg", root);
    if (create) {
        mkdir(dir, 0777);
    }
    snprintf(dir, sizeof(dir), "%s/pg/%08x", root, (unsigned)layout);
    if (create) {
        mkdir(dir, 0777);
    }
    snprintf(out, n, "%s/%04d.pg", dir, index);
    return true;
}

bool epub_load_pages(
    epub_book_t* book, int index, uint32_t layout, uint32_t text_len, uint32_t* offs, int max_n, int* out_n
) {
    if (out_n) {
        *out_n = 0;
    }
    char path[240];
    if (!book || !offs || max_n <= 0 || !page_file(book, index, layout, path, sizeof(path), false)) {
        return false;
    }
    storage_txn_recover_path(path);
    FILE* f = fopen(path, "rb");
    if (!f) {
        return false;
    }
    uint32_t magic = 0, lay = 0, tlen = 0, n = 0;
    bool ok = fread(&magic, 4, 1, f) == 1 && fread(&lay, 4, 1, f) == 1 && fread(&tlen, 4, 1, f) == 1 &&
              fread(&n, 4, 1, f) == 1;
    if (!ok || magic != 0x50475045u || lay != layout || tlen != text_len || n == 0 || n > (uint32_t)max_n) {
        fclose(f);
        remove(path);
        return false;
    }
    if (fread(offs, 4, n, f) != n) {
        fclose(f);
        remove(path);
        return false;
    }
    fclose(f);
    for (uint32_t i = 0; i < n; i++) {
        if (offs[i] >= text_len || (i == 0 && offs[i] != 0) ||
            (i > 0 && offs[i] <= offs[i - 1])) {
            remove(path);
            return false;
        }
    }
    if (out_n) {
        *out_n = (int)n;
    }
    ESP_LOGI(TAG, "page cache hit spine=%d pages=%u", index + 1, (unsigned)n);
    return true;
}

static bool publish_cache(
    const char* path, const void* header, size_t header_size, const void* data, size_t data_size
) {
    storage_txn_t* txn = storage_txn_begin(path);
    if (!txn) {
        return false;
    }
    if (!storage_txn_write(txn, header, header_size) || !storage_txn_write(txn, data, data_size)) {
        storage_txn_abort(txn);
        return false;
    }
    return storage_txn_commit(txn);
}

bool epub_save_pages(
    epub_book_t* book, int index, uint32_t layout, uint32_t text_len, const uint32_t* offs, int n
) {
    char path[240];
    if (!book || !offs || n <= 0 || n > EPUB_PAGES_MAX ||
        !page_file(book, index, layout, path, sizeof(path), true)) {
        return false;
    }
    uint32_t header[] = {0x50475045u, layout, text_len, (uint32_t)n};
    return publish_cache(path, header, sizeof(header), offs, (size_t)n * sizeof(*offs));
}

bool epub_spine_page_count(epub_book_t* book, int index, uint32_t layout, int* out_n) {
    if (out_n) {
        *out_n = 0;
    }
    char path[240];
    if (!book || !page_file(book, index, layout, path, sizeof(path), false)) {
        return false;
    }
    storage_txn_recover_path(path);
    FILE* f = fopen(path, "rb");
    if (!f) {
        return false;
    }
    uint32_t magic = 0, lay = 0, tlen = 0, n = 0;
    bool ok = fread(&magic, 4, 1, f) == 1 && fread(&lay, 4, 1, f) == 1 && fread(&tlen, 4, 1, f) == 1 &&
              fread(&n, 4, 1, f) == 1;
    fclose(f);
    if (!ok || magic != 0x50475045u || lay != layout || n == 0 || n > EPUB_PAGES_MAX) {
        remove(path);
        return false;
    }
    if (out_n) {
        *out_n = (int)n;
    }
    return true;
}

static bool book_page_file(epub_book_t* book, uint32_t layout, char* out, size_t n, bool create) {
    char path[240];
    if (!page_file(book, 0, layout, path, sizeof(path), create)) {
        return false;
    }
    char* slash = strrchr(path, '/');
    if (!slash || slash + 8 >= path + sizeof(path)) {
        return false;
    }
    memcpy(slash + 1, "book.pg", 8);
    snprintf(out, n, "%s", path);
    return true;
}

bool epub_load_book_pages(epub_book_t* book, uint32_t layout, uint16_t* counts, int nspine) {
    char path[240];
    if (!book || !counts || nspine <= 0 || !book_page_file(book, layout, path, sizeof(path), false)) {
        return false;
    }
    storage_txn_recover_path(path);
    FILE* f = fopen(path, "rb");
    if (!f) {
        return false;
    }
    uint32_t magic = 0, lay = 0, ns = 0;
    bool ok = fread(&magic, 4, 1, f) == 1 && fread(&lay, 4, 1, f) == 1 && fread(&ns, 4, 1, f) == 1;
    if (!ok || magic != 0x424B5047u || lay != layout || ns != (uint32_t)nspine) {
        fclose(f);
        remove(path);
        return false;
    }
    if (fread(counts, 2, (size_t)nspine, f) != (size_t)nspine) {
        fclose(f);
        remove(path);
        return false;
    }
    fclose(f);
    return true;
}

bool epub_save_book_pages(epub_book_t* book, uint32_t layout, const uint16_t* counts, int nspine) {
    char path[240];
    if (!book || !counts || nspine <= 0 || nspine != book->nspine ||
        !book_page_file(book, layout, path, sizeof(path), true)) {
        return false;
    }
    uint32_t header[] = {0x424B5047u, layout, (uint32_t)nspine};
    return publish_cache(path, header, sizeof(header), counts, (size_t)nspine * sizeof(*counts));
}

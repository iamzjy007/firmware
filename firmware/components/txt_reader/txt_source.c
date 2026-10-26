/**
 * @file txt_source.c
 * @brief 大 TXT 按需分页：文件即后备存储，PSRAM 里只放解码窗口。见 txt_source.h。
 */
#include "txt_source.h"
#include "storage_txn.h"

#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include <esp_heap_caps.h>
#include <esp_log.h>
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
#include <freertos/task.h>

#include "gbk_utf8.h"
#include "txt_layout.h"

static const char* TAG = "txt_src";

#define IO_CHUNK 8192
#define ANCHOR_STEP 4096
#define SAMPLE_BYTES (64 * 1024)
#define LINE_BACK_MAX (256 * 1024)

extern const uint16_t gbk_to_unicode[];

/* ------------------------------------------------------------------ */
/* SD 读写：单个 8KB 内部 DMA 缓冲，互斥后所有任务共用                     */
/* ------------------------------------------------------------------ */

static uint8_t* s_io;
static SemaphoreHandle_t s_io_mux;

static bool io_init(void) {
    if (s_io && s_io_mux) {
        return true;
    }
    if (!s_io) {
        s_io = (uint8_t*)heap_caps_malloc(IO_CHUNK, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    }
    if (!s_io_mux) {
        s_io_mux = xSemaphoreCreateMutex();
    }
    if (!s_io || !s_io_mux) {
        ESP_LOGE(TAG, "io buffer alloc failed");
        return false;
    }
    return true;
}

static void io_lock(void) {
    xSemaphoreTake(s_io_mux, portMAX_DELAY);
}

static void io_unlock(void) {
    xSemaphoreGive(s_io_mux);
}

/** 持锁调用：读 [off, off+n) 到 s_io，n <= IO_CHUNK，返回读到的字节数。 */
static int io_read_at(int fd, uint32_t off, size_t n) {
    if (n > IO_CHUNK) {
        n = IO_CHUNK;
    }
    if (lseek(fd, (off_t)off, SEEK_SET) != (off_t)off) {
        return -1;
    }
    size_t got = 0;
    while (got < n) {
        ssize_t r = read(fd, s_io + got, n - got);
        if (r <= 0) {
            break;
        }
        got += (size_t)r;
    }
    return (int)got;
}

/** 经内部缓冲整块写出，避免 PSRAM 源退化为逐扇区写。 */
static bool io_write_all(int fd, const void* data, size_t n) {
    const uint8_t* p = (const uint8_t*)data;
    bool ok = true;
    while (n > 0 && ok) {
        size_t k = n > IO_CHUNK ? IO_CHUNK : n;
        io_lock();
        memcpy(s_io, p, k);
        size_t done = 0;
        while (done < k) {
            ssize_t w = write(fd, s_io + done, k - done);
            if (w <= 0) {
                ok = false;
                break;
            }
            done += (size_t)w;
        }
        io_unlock();
        p += k;
        n -= k;
        if (n > 0 && ok) {
            vTaskDelay(1);
        }
    }
    return ok;
}

/* ------------------------------------------------------------------ */
/* 编码工具                                                            */
/* ------------------------------------------------------------------ */

static int u8len(uint8_t c) {
    if (c < 0x80) {
        return 1;
    }
    if ((c & 0xE0) == 0xC0) {
        return 2;
    }
    if ((c & 0xF0) == 0xE0) {
        return 3;
    }
    if ((c & 0xF8) == 0xF0) {
        return 4;
    }
    return 1;
}

/** 由 UTF-8 首字节反推该字符在源文件里占的字节数（见头文件说明）。 */
static int src_len(txt_enc_t enc, uint8_t first, int ul) {
    switch (enc) {
    case TXT_ENC_GBK:
        return first < 0x80 ? 1 : 2;
    case TXT_ENC_UTF16LE:
    case TXT_ENC_UTF16BE:
        return ul == 4 ? 4 : 2;
    default:
        return ul;
    }
}

static int put_cp(char* out, uint32_t cp) {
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

static int gbk_index(uint8_t qh, uint8_t ql) {
    if (qh < 0x81 || qh > 0xFE || ql < 0x40 || ql == 0x7F || ql > 0xFE) {
        return -1;
    }
    int trail = (ql < 0x7F) ? (ql - 0x40) : (ql - 0x41);
    return (qh - 0x81) * 190 + trail;
}

const char* txt_source_enc_name(txt_enc_t enc) {
    switch (enc) {
    case TXT_ENC_GBK:
        return "GBK";
    case TXT_ENC_UTF16LE:
        return "UTF-16LE";
    case TXT_ENC_UTF16BE:
        return "UTF-16BE";
    default:
        return "UTF-8";
    }
}

static bool is_utf16(txt_enc_t enc) {
    return enc == TXT_ENC_UTF16LE || enc == TXT_ENC_UTF16BE;
}

/* ------------------------------------------------------------------ */
/* 源：打开与编码探测                                                   */
/* ------------------------------------------------------------------ */

static txt_enc_t sniff_utf16(const uint8_t* p, size_t n) {
    int le = 0, be = 0, lone = 0;
    for (size_t i = 0; i + 1 < n; i++) {
        if (p[i] == 0x0A) {
            if (p[i + 1] == 0x00 && ((i & 1) == 0)) {
                le++;
            } else if (i > 0 && p[i - 1] == 0x00 && ((i & 1) == 1)) {
                be++;
            } else {
                lone++;
            }
        }
    }
    if (le >= 3 && le > lone * 4 && le > be) {
        return TXT_ENC_UTF16LE;
    }
    if (be >= 3 && be > lone * 4 && be > le) {
        return TXT_ENC_UTF16BE;
    }
    return TXT_ENC_UTF8;
}

static bool source_stat(txt_source_t* src, const char* path, int* out_fd) {
    memset(src, 0, sizeof(*src));
    snprintf(src->path, sizeof(src->path), "%s", path);
    int fd = open(path, O_RDONLY);
    if (fd < 0) {
        ESP_LOGW(TAG, "open %s failed", path);
        return false;
    }
    struct stat st;
    if (fstat(fd, &st) != 0 || st.st_size <= 0) {
        close(fd);
        return false;
    }
    src->size = (uint32_t)st.st_size;
    src->mtime = (uint32_t)st.st_mtime;
    *out_fd = fd;
    return true;
}

bool txt_source_open_as(txt_source_t* src, const char* path, txt_enc_t enc) {
    if (!src || !path || !io_init()) {
        return false;
    }
    int fd = -1;
    if (!source_stat(src, path, &fd)) {
        return false;
    }
    close(fd);
    src->enc = enc;
    src->body = 0;
    return true;
}

bool txt_source_open(txt_source_t* src, const char* path) {
    if (!src || !path || !io_init()) {
        return false;
    }
    int fd = -1;
    if (!source_stat(src, path, &fd)) {
        return false;
    }

    size_t n = src->size < SAMPLE_BYTES ? src->size : SAMPLE_BYTES;
    uint8_t* sample = (uint8_t*)heap_caps_malloc(n + 4, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!sample) {
        close(fd);
        return false;
    }
    size_t got = 0;
    io_lock();
    while (got < n) {
        int r = io_read_at(fd, (uint32_t)got, n - got);
        if (r <= 0) {
            break;
        }
        memcpy(sample + got, s_io, (size_t)r);
        got += (size_t)r;
    }
    io_unlock();
    close(fd);

    src->enc = TXT_ENC_UTF8;
    src->body = 0;
    if (got >= 3 && sample[0] == 0xEF && sample[1] == 0xBB && sample[2] == 0xBF) {
        src->body = 3;
    } else if (got >= 2 && sample[0] == 0xFF && sample[1] == 0xFE) {
        src->enc = TXT_ENC_UTF16LE;
        src->body = 2;
    } else if (got >= 2 && sample[0] == 0xFE && sample[1] == 0xFF) {
        src->enc = TXT_ENC_UTF16BE;
        src->body = 2;
    } else {
        txt_enc_t u16 = sniff_utf16(sample, got);
        if (u16 != TXT_ENC_UTF8) {
            src->enc = u16;
        } else if (text_looks_like_gbk(sample, got)) {
            src->enc = TXT_ENC_GBK;
        }
    }
    free(sample);
    if (src->body > src->size) {
        src->body = src->size;
    }
    ESP_LOGI(
        TAG, "open %s size=%u enc=%s body=%u", path, (unsigned)src->size, txt_source_enc_name(src->enc),
        (unsigned)src->body
    );
    return true;
}

/* ------------------------------------------------------------------ */
/* 窗口                                                                */
/* ------------------------------------------------------------------ */

txt_window_t* txt_window_create(const txt_source_t* src, uint32_t span) {
    if (!src || span < 16 * 1024 || !io_init()) {
        return NULL;
    }
    txt_window_t* w = (txt_window_t*)heap_caps_calloc(1, sizeof(*w), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!w) {
        return NULL;
    }
    w->fd = -1;
    w->span = span;
    w->cap = span + span / 2 + 16;
    w->anc_cap = (int)(span / ANCHOR_STEP) + 2;
    w->utf8 = (char*)heap_caps_malloc(w->cap, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    w->anc_s = (uint32_t*)heap_caps_malloc(sizeof(uint32_t) * (size_t)w->anc_cap, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    w->anc_u = (uint32_t*)heap_caps_malloc(sizeof(uint32_t) * (size_t)w->anc_cap, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!w->utf8 || !w->anc_s || !w->anc_u) {
        txt_window_destroy(w);
        return NULL;
    }
    w->fd = open(src->path, O_RDONLY);
    if (w->fd < 0) {
        txt_window_destroy(w);
        return NULL;
    }
    w->utf8[0] = 0;
    return w;
}

void txt_window_destroy(txt_window_t* w) {
    if (!w) {
        return;
    }
    if (w->fd >= 0) {
        close(w->fd);
    }
    free(w->utf8);
    free(w->anc_s);
    free(w->anc_u);
    free(w);
}

bool txt_window_rebind(txt_window_t* w, const txt_source_t* src) {
    if (!w || !src) {
        return false;
    }
    if (w->fd >= 0) {
        close(w->fd);
    }
    w->fd = open(src->path, O_RDONLY);
    w->loaded = false;
    w->ulen = 0;
    w->lo = w->hi = 0;
    return w->fd >= 0;
}

static inline void emit_char(txt_window_t* w, uint32_t cp, int slen) {
    if (w->ulen + 4 >= w->cap) {
        w->overflow = true;
        return;
    }
    if (w->cur >= w->next_anchor && w->anc_n < w->anc_cap) {
        w->anc_s[w->anc_n] = w->cur;
        w->anc_u[w->anc_n] = w->ulen;
        w->anc_n++;
        w->next_anchor = w->cur + ANCHOR_STEP;
    }
    w->ulen += (uint32_t)put_cp(w->utf8 + w->ulen, cp);
    w->cur += (uint32_t)slen;
}

static void feed_gbk(txt_window_t* w, const uint8_t* in, size_t n) {
    size_t i = 0;
    while (i < n && !w->overflow) {
        uint8_t b = in[i];
        if (w->pend_n == 0) {
            if (b < 0x80) {
                emit_char(w, b, 1);
            } else {
                w->pend[0] = b;
                w->pend_n = 1;
            }
            i++;
            continue;
        }
        int idx = gbk_index(w->pend[0], b);
        uint32_t cp = (idx >= 0) ? gbk_to_unicode[idx] : 0;
        w->pend_n = 0;
        if (cp >= 0x80) {
            emit_char(w, cp, 2);
            i++;
        } else {
            /* 无效首字节：与 gbk_to_utf8 一致，只吞 1 字节，b 重新判定 */
            emit_char(w, '?', 1);
        }
    }
}

static inline uint32_t u16unit(bool le, uint8_t a, uint8_t b) {
    return le ? (uint32_t)(a | (b << 8)) : (uint32_t)((a << 8) | b);
}

static void feed_utf16(txt_window_t* w, const txt_source_t* src, const uint8_t* in, size_t n) {
    bool le = (src->enc == TXT_ENC_UTF16LE);
    size_t i = 0;
    while (i < n && !w->overflow) {
        w->pend[w->pend_n++] = in[i++];
        if (w->pend_n == 2) {
            uint32_t u0 = u16unit(le, w->pend[0], w->pend[1]);
            if (u0 >= 0xD800 && u0 <= 0xDBFF) {
                continue; /* 高代理，等低代理 */
            }
            if (u0 >= 0xDC00 && u0 <= 0xDFFF) {
                u0 = 0xFFFD;
            }
            emit_char(w, u0, 2);
            w->pend_n = 0;
        } else if (w->pend_n == 4) {
            uint32_t u0 = u16unit(le, w->pend[0], w->pend[1]);
            uint32_t u1 = u16unit(le, w->pend[2], w->pend[3]);
            if (u1 >= 0xDC00 && u1 <= 0xDFFF) {
                emit_char(w, 0x10000 + (((u0 - 0xD800) << 10) | (u1 - 0xDC00)), 4);
                w->pend_n = 0;
                continue;
            }
            /* 孤立高代理：输出替代符（2 源字节），后两个字节作为新单元重判 */
            emit_char(w, 0xFFFD, 2);
            w->pend[0] = w->pend[2];
            w->pend[1] = w->pend[3];
            w->pend_n = 2;
            if (u1 >= 0xD800 && u1 <= 0xDBFF) {
                continue;
            }
            emit_char(w, u1, 2);
            w->pend_n = 0;
        }
    }
}

static void feed_utf8(txt_window_t* w, const uint8_t* in, size_t n) {
    if (w->ulen + n + 1 > w->cap) {
        n = w->cap - w->ulen - 1;
        w->overflow = true;
    }
    memcpy(w->utf8 + w->ulen, in, n);
    w->ulen += (uint32_t)n;
    w->cur += (uint32_t)n;
}

static void feed(txt_window_t* w, const txt_source_t* src, const uint8_t* in, size_t n) {
    switch (src->enc) {
    case TXT_ENC_GBK:
        feed_gbk(w, in, n);
        break;
    case TXT_ENC_UTF16LE:
    case TXT_ENC_UTF16BE:
        feed_utf16(w, src, in, n);
        break;
    default:
        feed_utf8(w, in, n);
        break;
    }
}

/** UTF-8 源装载结束：窗口尾若切在多字节序列中间，回退到字符边界。 */
static void trim_utf8_tail(txt_window_t* w, const txt_source_t* src) {
    if (w->cur >= src->size || w->ulen == 0) {
        return;
    }
    uint32_t i = w->ulen;
    int back = 0;
    while (i > 0 && back < 4) {
        i--;
        back++;
        uint8_t c = (uint8_t)w->utf8[i];
        if ((c & 0xC0) != 0x80) {
            int need = u8len(c);
            if (i + (uint32_t)need > w->ulen) {
                w->cur -= (w->ulen - i);
                w->ulen = i;
            }
            return;
        }
    }
}

/**
 * 找 lo 附近的行首（\n 之后）作为同步点：先在 lo 之前 back_limit 字节内向前找
 * （只会让窗口多覆盖一点，不会吃掉 start 前的回看余量），找不到再向后找。
 * UTF-16 只做单元对齐并跳过低代理。
 */
static uint32_t find_sync(txt_window_t* w, const txt_source_t* src, uint32_t lo, uint32_t back_limit) {
    if (lo <= src->body) {
        return src->body;
    }
    if (is_utf16(src->enc)) {
        uint32_t rel = lo - src->body;
        lo = src->body + (rel & ~1u);
        io_lock();
        int n = io_read_at(w->fd, lo, 2);
        if (n == 2) {
            uint32_t u = (src->enc == TXT_ENC_UTF16LE) ? (uint32_t)(s_io[0] | (s_io[1] << 8))
                                                       : (uint32_t)((s_io[0] << 8) | s_io[1]);
            if (u >= 0xDC00 && u <= 0xDFFF) {
                lo += 2;
            }
        }
        io_unlock();
        return lo;
    }
    uint32_t pos = lo;
    uint32_t floor_ = (lo > src->body + back_limit) ? lo - back_limit : src->body;
    while (pos > floor_) {
        uint32_t clo = (pos > floor_ + IO_CHUNK) ? pos - IO_CHUNK : floor_;
        io_lock();
        int n = io_read_at(w->fd, clo, pos - clo);
        int hit = -1;
        for (int i = n - 1; i >= 0; i--) {
            if (s_io[i] == '\n') {
                hit = i;
                break;
            }
        }
        io_unlock();
        if (n <= 0) {
            break;
        }
        if (hit >= 0) {
            return clo + (uint32_t)hit + 1;
        }
        pos = clo;
    }
    pos = lo;
    uint32_t limit = lo + w->span / 2;
    while (pos < src->size && pos < limit) {
        size_t want = src->size - pos;
        if (want > IO_CHUNK) {
            want = IO_CHUNK;
        }
        io_lock();
        int n = io_read_at(w->fd, pos, want);
        int hit = -1;
        for (int i = 0; i < n; i++) {
            if (s_io[i] == '\n') {
                hit = i;
                break;
            }
        }
        io_unlock();
        if (n <= 0) {
            break;
        }
        if (hit >= 0) {
            return pos + (uint32_t)hit + 1;
        }
        pos += (uint32_t)n;
    }
    /* 超长行：UTF-8 可自同步到首字节；GBK 只能原地起步 */
    if (src->enc == TXT_ENC_UTF8) {
        io_lock();
        int n = io_read_at(w->fd, lo, 4);
        for (int i = 0; i < n; i++) {
            if ((s_io[i] & 0xC0) != 0x80) {
                lo += (uint32_t)i;
                break;
            }
        }
        io_unlock();
    }
    return lo;
}

bool txt_window_load(txt_window_t* w, const txt_source_t* src, uint32_t lo, bool synced) {
    if (!w || !src || w->fd < 0) {
        return false;
    }
    int64_t t0 = esp_timer_get_time();
    if (lo < src->body) {
        lo = src->body;
    }
    if (lo > src->size) {
        lo = src->size;
    }
    if (!synced) {
        lo = find_sync(w, src, lo, w->span / 4);
    }
    w->ulen = 0;
    w->anc_n = 0;
    w->pend_n = 0;
    w->overflow = false;
    w->loaded = false;
    w->lo = lo;
    w->cur = lo;
    w->anc_s[0] = lo;
    w->anc_u[0] = 0;
    w->anc_n = 1;
    w->next_anchor = lo + ANCHOR_STEP;

    uint32_t end = lo + w->span;
    if (end > src->size) {
        end = src->size;
    }
    uint32_t pos = lo;
    while (pos < end && !w->overflow) {
        size_t want = end - pos;
        if (want > IO_CHUNK) {
            want = IO_CHUNK;
        }
        io_lock();
        int n = io_read_at(w->fd, pos, want);
        if (n > 0) {
            feed(w, src, s_io, (size_t)n);
        }
        io_unlock();
        if (n <= 0) {
            break;
        }
        pos += (uint32_t)n;
    }
    if (src->enc == TXT_ENC_UTF8) {
        trim_utf8_tail(w, src);
    }
    /* 跨块残余：未到文件尾就丢弃（hi 停在字符边界）；到了文件尾也丢弃，按尾部 <4 字节视为末尾处理 */
    w->pend_n = 0;
    w->hi = w->cur;
    w->utf8[w->ulen] = 0;
    w->loaded = true;
    ESP_LOGI(
        TAG, "win load [%u,%u) utf8=%u %d ms", (unsigned)w->lo, (unsigned)w->hi, (unsigned)w->ulen,
        (int)((esp_timer_get_time() - t0) / 1000)
    );
    return true;
}

bool txt_window_covers(
    const txt_window_t* w, const txt_source_t* src, uint32_t start, uint32_t back, uint32_t fwd
) {
    if (!w || !w->loaded) {
        return false;
    }
    uint32_t need_lo = (start > src->body + back) ? start - back : src->body;
    uint32_t need_hi = start + fwd;
    if (need_hi > src->size) {
        need_hi = src->size;
    }
    if (w->lo > need_lo) {
        return false;
    }
    if (w->hi >= need_hi) {
        return true;
    }
    /* 文件尾残余 <4 字节（如 UTF-16 奇数尾）视同到达末尾 */
    return w->hi + 4 >= src->size;
}

bool txt_window_ensure(
    txt_window_t* w, const txt_source_t* src, uint32_t start, uint32_t back, uint32_t fwd
) {
    if (txt_window_covers(w, src, start, back, fwd)) {
        return true;
    }
    uint32_t lead = w->span / 8;
    if (lead < back) {
        lead = back;
    }
    uint32_t lo = (start > src->body + lead) ? start - lead : src->body;
    if (lo > src->body) {
        /* 向前找行首的上限：保证装载后 start+fwd 仍在窗口内 */
        uint32_t used = lead + fwd;
        uint32_t back_limit = (w->span > used) ? w->span - used : 0;
        lo = find_sync(w, src, lo, back_limit);
    }
    if (!txt_window_load(w, src, lo, true)) {
        return false;
    }
    if (w->lo > start) {
        /* 附近没有换行（超长行）：start 本身是可信的字符边界，直接从它起步 */
        return txt_window_load(w, src, start, true);
    }
    return true;
}

bool txt_window_ensure_seq(txt_window_t* w, const txt_source_t* src, uint32_t start, uint32_t fwd) {
    if (txt_window_covers(w, src, start, TXT_WIN_BACK, fwd)) {
        return true;
    }
    /* 顺序前进：只留最小回看，把整窗都用在前方，减少重载次数 */
    uint32_t lo = (start > src->body + TXT_WIN_BACK) ? start - TXT_WIN_BACK : src->body;
    if (lo > src->body) {
        uint32_t used = TXT_WIN_BACK + fwd;
        uint32_t back_limit = (w->span > used) ? w->span - used : 0;
        lo = find_sync(w, src, lo, back_limit);
    }
    if (!txt_window_load(w, src, lo, true)) {
        return false;
    }
    if (w->lo > start) {
        return txt_window_load(w, src, start, true);
    }
    return true;
}

uint32_t txt_window_s2u(
    const txt_window_t* w, const txt_source_t* src, uint32_t s, uint32_t* aligned
) {
    if (s < w->lo) {
        s = w->lo;
    }
    if (s > w->hi) {
        s = w->hi;
    }
    if (src->enc == TXT_ENC_UTF8) {
        if (aligned) {
            *aligned = s;
        }
        return s - w->lo;
    }
    int k = 0;
    for (int i = 1; i < w->anc_n; i++) {
        if (w->anc_s[i] <= s) {
            k = i;
        } else {
            break;
        }
    }
    uint32_t cs = w->anc_s[k];
    uint32_t cu = w->anc_u[k];
    while (cs < s && cu < w->ulen) {
        uint8_t c = (uint8_t)w->utf8[cu];
        int ul = u8len(c);
        int sl = src_len(src->enc, c, ul);
        if (cs + (uint32_t)sl > s) {
            break;
        }
        cs += (uint32_t)sl;
        cu += (uint32_t)ul;
    }
    if (aligned) {
        *aligned = cs;
    }
    return cu;
}

uint32_t txt_window_u2s(const txt_window_t* w, const txt_source_t* src, uint32_t u) {
    if (u >= w->ulen) {
        return w->hi;
    }
    if (src->enc == TXT_ENC_UTF8) {
        return w->lo + u;
    }
    int k = 0;
    for (int i = 1; i < w->anc_n; i++) {
        if (w->anc_u[i] <= u) {
            k = i;
        } else {
            break;
        }
    }
    uint32_t cs = w->anc_s[k];
    uint32_t cu = w->anc_u[k];
    while (cu < u) {
        uint8_t c = (uint8_t)w->utf8[cu];
        int ul = u8len(c);
        cu += (uint32_t)ul;
        cs += (uint32_t)src_len(src->enc, c, ul);
    }
    return cs;
}

static uint32_t tail_or_hi(const txt_window_t* w, const txt_source_t* src) {
    return (w->hi + 4 >= src->size) ? src->size : w->hi;
}

uint32_t txt_window_draw_page(
    txt_window_t* w,
    const txt_source_t* src,
    uint8_t* fb,
    uint32_t start,
    int view_w,
    int view_h,
    const reader_cfg_t* cfg
) {
    if (!w || !src || !cfg) {
        return src ? src->size : 0;
    }
    if (start >= src->size) {
        return src->size;
    }
    if (start < src->body) {
        start = src->body;
    }
    if (!txt_window_ensure(w, src, start, TXT_WIN_BACK, TXT_WIN_FWD)) {
        return src->size;
    }
    uint32_t al = start;
    uint32_t u = txt_window_s2u(w, src, start, &al);
    if (u >= w->ulen) {
        return tail_or_hi(w, src);
    }
    size_t un = txt_layout_draw_page(fb, w->utf8, w->ulen, u, view_w, view_h, cfg, src->join_wrapped);
    if (un >= w->ulen) {
        return tail_or_hi(w, src);
    }
    uint32_t ns = txt_window_u2s(w, src, (uint32_t)un);
    if (ns <= al) {
        ns = al + 1;
    }
    return ns;
}

uint32_t txt_window_page_before(
    txt_window_t* w,
    const txt_source_t* src,
    uint32_t start,
    int view_w,
    int view_h,
    const reader_cfg_t* cfg
) {
    if (!w || !src || !cfg || start <= src->body) {
        return src ? src->body : 0;
    }
    if (start > src->size) {
        start = src->size;
    }
    if (!txt_window_ensure(w, src, start, TXT_WIN_BACK, TXT_WIN_FWD)) {
        return src->body;
    }
    uint32_t al = start;
    uint32_t u = txt_window_s2u(w, src, start, &al);
    if (u == 0) {
        return w->lo;
    }
    size_t up = txt_layout_page_before(w->utf8, w->ulen, u, view_w, view_h, cfg, src->join_wrapped);
    if (up >= u) {
        return w->lo;
    }
    return txt_window_u2s(w, src, (uint32_t)up);
}

uint32_t txt_window_line_start(txt_window_t* w, const txt_source_t* src, uint32_t off) {
    if (!w || !src || off <= src->body) {
        return src ? src->body : 0;
    }
    if (off > src->size) {
        off = src->size;
    }
    bool u16 = is_utf16(src->enc);
    if (u16) {
        off = src->body + ((off - src->body) & ~1u);
    }
    uint32_t pos = off;
    while (pos > src->body && off - pos < LINE_BACK_MAX) {
        uint32_t lo = (pos > src->body + IO_CHUNK) ? pos - IO_CHUNK : src->body;
        if (u16) {
            lo = src->body + ((lo - src->body) & ~1u);
        }
        io_lock();
        int n = io_read_at(w->fd, lo, pos - lo);
        int hit = -1;
        if (n > 0) {
            if (u16) {
                bool le = (src->enc == TXT_ENC_UTF16LE);
                for (int i = n - 2; i >= 0; i -= 2) {
                    uint8_t a = s_io[i], b = s_io[i + 1];
                    bool nl = le ? (a == 0x0A && b == 0x00) : (a == 0x00 && b == 0x0A);
                    if (nl) {
                        hit = i + 2;
                        break;
                    }
                }
            } else {
                for (int i = n - 1; i >= 0; i--) {
                    if (s_io[i] == '\n') {
                        hit = i + 1;
                        break;
                    }
                }
            }
        }
        io_unlock();
        if (n <= 0) {
            break;
        }
        if (hit >= 0) {
            uint32_t r = lo + (uint32_t)hit;
            return r > off ? off : r;
        }
        pos = lo;
    }
    return pos <= src->body ? src->body : off;
}

/* ------------------------------------------------------------------ */
/* 前台文档：双窗口 LRU                                                 */
/* ------------------------------------------------------------------ */

static bool doc_alloc_windows(txt_doc_t* d) {
    if (!storage_cache_use_acquire()) {
        return false;
    }
    d->cache_use = true;
    for (int i = 0; i < 2; i++) {
        d->win[i] = txt_window_create(&d->src, TXT_WIN_SPAN);
        if (!d->win[i]) {
            txt_doc_close(d);
            ESP_LOGE(TAG, "window alloc failed");
            return false;
        }
    }
    d->tick = 1;
    d->open = true;
    return true;
}

bool txt_doc_open(txt_doc_t* d, const char* path) {
    if (!d) {
        return false;
    }
    memset(d, 0, sizeof(*d));
    if (!txt_source_open(&d->src, path)) {
        return false;
    }
    if (!doc_alloc_windows(d)) {
        return false;
    }
    /* 开头一窗顺带做西文硬换行采样 */
    if (txt_window_load(d->win[0], &d->src, d->src.body, true)) {
        d->src.join_wrapped = txt_doc_prefer_join(d->win[0]->utf8, d->win[0]->ulen);
    }
    d->win[0]->tick = 1;
    return true;
}

bool txt_doc_open_as(txt_doc_t* d, const char* path, txt_enc_t enc, bool join_wrapped) {
    if (!d) {
        return false;
    }
    memset(d, 0, sizeof(*d));
    if (!txt_source_open_as(&d->src, path, enc)) {
        return false;
    }
    d->src.join_wrapped = join_wrapped;
    return doc_alloc_windows(d);
}

void txt_doc_close(txt_doc_t* d) {
    if (!d) {
        return;
    }
    for (int i = 0; i < 2; i++) {
        txt_window_destroy(d->win[i]);
        d->win[i] = NULL;
    }
    d->open = false;
    if (d->cache_use) {
        storage_cache_use_release();
        d->cache_use = false;
    }
}

static txt_window_t* pick(txt_doc_t* d, uint32_t start, uint32_t back, uint32_t fwd) {
    d->tick++;
    for (int i = 0; i < 2; i++) {
        if (txt_window_covers(d->win[i], &d->src, start, back, fwd)) {
            d->win[i]->tick = d->tick;
            return d->win[i];
        }
    }
    txt_window_t* v = (d->win[0]->tick <= d->win[1]->tick) ? d->win[0] : d->win[1];
    v->tick = d->tick;
    return v;
}

uint32_t txt_doc_draw_page(
    txt_doc_t* d, uint8_t* fb, uint32_t start, int view_w, int view_h, const reader_cfg_t* cfg
) {
    if (!d || !d->open) {
        return 0;
    }
    txt_window_t* w = pick(d, start, TXT_WIN_BACK, TXT_WIN_FWD);
    return txt_window_draw_page(w, &d->src, fb, start, view_w, view_h, cfg);
}

uint32_t txt_doc_page_before(
    txt_doc_t* d, uint32_t start, int view_w, int view_h, const reader_cfg_t* cfg
) {
    if (!d || !d->open) {
        return 0;
    }
    txt_window_t* w = pick(d, start, TXT_WIN_BACK, TXT_WIN_FWD);
    return txt_window_page_before(w, &d->src, start, view_w, view_h, cfg);
}

uint32_t txt_doc_line_start(txt_doc_t* d, uint32_t off) {
    if (!d || !d->open) {
        return 0;
    }
    return txt_window_line_start(d->win[0], &d->src, off);
}

uint32_t txt_doc_align(txt_doc_t* d, uint32_t off) {
    if (!d || !d->open) {
        return 0;
    }
    if (off <= d->src.body) {
        return d->src.body;
    }
    if (off >= d->src.size) {
        return d->src.body;
    }
    txt_window_t* w = pick(d, off, TXT_WIN_BACK, TXT_WIN_FWD);
    if (!txt_window_ensure(w, &d->src, off, TXT_WIN_BACK, TXT_WIN_FWD)) {
        return off;
    }
    uint32_t al = off;
    txt_window_s2u(w, &d->src, off, &al);
    return al;
}

/* ------------------------------------------------------------------ */
/* 索引缓存                                                            */
/* ------------------------------------------------------------------ */

static uint32_t path_key(const char* s) {
    uint32_t h = 2166136261u;
    for (const unsigned char* p = (const unsigned char*)s; *p; p++) {
        h ^= *p;
        h *= 16777619u;
    }
    return h;
}

static bool cache_file(
    const txt_source_t* src, const char* kind, uint32_t layout, char* out, size_t n, bool create
) {
    const char* slash = strchr(src->path + 1, '/');
    char root[72];
    if (slash && (slash - src->path) < 48) {
        snprintf(root, sizeof(root), "%.*s/.epdiy", (int)(slash - src->path), src->path);
    } else {
        snprintf(root, sizeof(root), "/fs/.epdiy");
    }
    char dir[96];
    snprintf(dir, sizeof(dir), "%.72s/%.8s", root, kind);
    if (create) {
        mkdir(root, 0777);
        mkdir(dir, 0777);
    }
    if (layout) {
        snprintf(out, n, "%.96s/%08x_%08x.pg", dir, (unsigned)path_key(src->path), (unsigned)layout);
    } else {
        snprintf(out, n, "%.96s/%08x.toc", dir, (unsigned)path_key(src->path));
    }
    return true;
}

typedef struct {
    char magic[8];
    uint32_t size;
    uint32_t mtime;
    uint32_t enc;
    uint32_t count;
} toc_hdr_t;

typedef struct {
    char magic[8];
    uint32_t size;
    uint32_t mtime;
    uint32_t layout;
    uint32_t count;
} pg_hdr_t;

int txt_toc_cache_count(const txt_source_t* src) {
    if (!src) {
        return -1;
    }
    char path[160];
    cache_file(src, "ttoc", 0, path, sizeof(path), false);
    storage_txn_recover_path(path);
    FILE* f = fopen(path, "rb");
    if (!f) {
        return -1;
    }
    toc_hdr_t h;
    struct stat st;
    bool ok = fread(&h, sizeof(h), 1, f) == 1 && memcmp(h.magic, "TXTOC03", 8) == 0 &&
              h.size == src->size && h.mtime == src->mtime && h.enc == (uint32_t)src->enc &&
              h.count <= 4096u && fstat(fileno(f), &st) == 0 &&
              (uint64_t)st.st_size == sizeof(h) + (uint64_t)h.count * sizeof(txt_chapter_t);
    fclose(f);
    if (!ok) {
        remove(path);
        return -1;
    }
    return (int)h.count;
}

bool txt_toc_cache_load(const txt_source_t* src, txt_chapter_t* out, int max_out, int* out_n) {
    if (out_n) {
        *out_n = 0;
    }
    if (!src || !out || max_out <= 0) {
        return false;
    }
    char path[160];
    cache_file(src, "ttoc", 0, path, sizeof(path), false);
    FILE* f = fopen(path, "rb");
    if (!f) {
        return false;
    }
    toc_hdr_t h;
    if (fread(&h, sizeof(h), 1, f) != 1 || memcmp(h.magic, "TXTOC03", 8) != 0 || h.size != src->size ||
        h.mtime != src->mtime || h.enc != (uint32_t)src->enc || h.count > 4096u) {
        fclose(f);
        remove(path);
        return false;
    }
    if (h.count > (uint32_t)max_out) {
        fclose(f);
        return false; /* Caller capacity is not evidence of cache corruption. */
    }
    size_t got = fread(out, sizeof(txt_chapter_t), h.count, f);
    fclose(f);
    if (got != h.count) {
        remove(path);
        return false;
    }
    for (uint32_t i = 0; i < h.count; i++) {
        out[i].title[TXT_TOC_TITLE - 1] = 0;
        if (out[i].offset < src->body || out[i].offset >= src->size ||
            (i > 0 && out[i].offset <= out[i - 1].offset)) {
            remove(path);
            return false;
        }
    }
    if (out_n) {
        *out_n = (int)h.count;
    }
    ESP_LOGI(TAG, "toc cache hit %u", (unsigned)h.count);
    return true;
}

bool txt_toc_cache_save(const txt_source_t* src, const txt_chapter_t* chaps, int n) {
    if (!src || n < 0 || (n > 0 && !chaps) || !io_init()) {
        return false;
    }
    char path[160];
    cache_file(src, "ttoc", 0, path, sizeof(path), true);
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0666);
    if (fd < 0) {
        return false;
    }
    toc_hdr_t h;
    memset(&h, 0, sizeof(h));
    memcpy(h.magic, "TXTOC03", 8);
    h.size = src->size;
    h.mtime = src->mtime;
    h.enc = (uint32_t)src->enc;
    h.count = (uint32_t)n;
    bool ok = io_write_all(fd, &h, sizeof(h));
    if (ok && n > 0) {
        ok = io_write_all(fd, chaps, sizeof(txt_chapter_t) * (size_t)n);
    }
    close(fd);
    if (!ok) {
        remove(path);
        return false;
    }
    ESP_LOGI(TAG, "toc cache write %d", n);
    return true;
}

bool txt_pages_cache_load(
    const txt_source_t* src, uint32_t layout, uint32_t* offs, int max_n, int* out_n
) {
    if (out_n) {
        *out_n = 0;
    }
    if (!src || !offs || max_n <= 0 || !io_init()) {
        return false;
    }
    char path[160];
    cache_file(src, "tpg", layout ? layout : 1u, path, sizeof(path), false);
    int fd = open(path, O_RDONLY);
    if (fd < 0) {
        return false;
    }
    pg_hdr_t h;
    bool ok = read(fd, &h, sizeof(h)) == (ssize_t)sizeof(h) && memcmp(h.magic, "TXTPG01", 8) == 0 &&
              h.size == src->size && h.mtime == src->mtime && h.layout == layout && h.count > 0 &&
              h.count <= (uint32_t)max_n;
    if (ok) {
        uint32_t need = h.count * 4;
        uint32_t got = 0;
        while (got < need) {
            size_t want = need - got;
            if (want > IO_CHUNK) {
                want = IO_CHUNK;
            }
            io_lock();
            ssize_t r = read(fd, s_io, want);
            if (r <= 0) {
                io_unlock();
                ok = false;
                break;
            }
            memcpy((uint8_t*)offs + got, s_io, (size_t)r);
            io_unlock();
            got += (uint32_t)r;
            if (got < need) {
                vTaskDelay(1);
            }
        }
    }
    close(fd);
    if (ok) {
        for (uint32_t i = 0; i < h.count; i++) {
            if (offs[i] < src->body || offs[i] >= src->size ||
                (i == 0 && offs[i] != src->body) || (i > 0 && offs[i] <= offs[i - 1])) {
                ok = false;
                break;
            }
        }
    }
    if (!ok) {
        remove(path);
        return false;
    }
    if (out_n) {
        *out_n = (int)h.count;
    }
    ESP_LOGI(TAG, "pages cache hit %u", (unsigned)h.count);
    return true;
}

bool txt_pages_cache_save(const txt_source_t* src, uint32_t layout, const uint32_t* offs, int n) {
    if (!src || !offs || n <= 0 || !io_init()) {
        return false;
    }
    char path[160];
    cache_file(src, "tpg", layout ? layout : 1u, path, sizeof(path), true);
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0666);
    if (fd < 0) {
        return false;
    }
    pg_hdr_t h;
    memset(&h, 0, sizeof(h));
    memcpy(h.magic, "TXTPG01", 8);
    h.size = src->size;
    h.mtime = src->mtime;
    h.layout = layout;
    h.count = (uint32_t)n;
    bool ok = io_write_all(fd, &h, sizeof(h)) && io_write_all(fd, offs, 4u * (size_t)n);
    close(fd);
    if (!ok) {
        remove(path);
        return false;
    }
    ESP_LOGI(TAG, "pages cache write %d", n);
    return true;
}

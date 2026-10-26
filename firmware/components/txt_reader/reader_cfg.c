/**
 * @file reader_cfg.c
 * @brief 全局 defaults 与按书 sidecar，写在 SD 的 sdr/ 目录。
 *
 * KOReader 用 settings.reader.lua 存默认、用 书名.sdr 存单本。
 * 这里用同名的纯文本键值，避免在 ESP32 上引入 Lua。
 */
#include "reader_cfg.h"

#include <stdio.h>
#include <errno.h>
#include <dirent.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>

#include <esp_log.h>

#include "sdcard_fs.h"
#include "storage_txn.h"

static const char* TAG = "reader_cfg";

static const int k_line[] = { 80, 90, 100, 110, 120, 130, 150, 180 };
static const int k_margin[] = { 16, 24, 40, 48, 64, 96, 140 };
static const int k_word[] = { 75, 90, 100, 115, 140 };
static const int k_full[] = { 0, 3, 5, 10, 20, 50 };

static const char* k_names[READER_ITEM_COUNT] = {
    "章节目录", "字号",     "行距",     "页边距",   "对齐",     "段首缩进", "词间距",   "正文重排",
    "深色模式", "自动全刷", "清除残影", "页码跳转", "进度跳转", "设为默认", "恢复默认",
};

const char* reader_cfg_rotation_name(int rotation) {
    switch (rotation & 3) {
    case 1:
        return "竖向";
    case 2:
        return "横向(反)";
    case 3:
        return "竖向(反)";
    default:
        return "横向";
    }
}

static int nearest_idx(int cur, const int* a, int n) {
    int idx = 0;
    int best = cur - a[0];
    if (best < 0) {
        best = -best;
    }
    for (int i = 1; i < n; i++) {
        int d = cur - a[i];
        if (d < 0) {
            d = -d;
        }
        if (d < best) {
            best = d;
            idx = i;
        }
    }
    return idx;
}

static int step_cycle(int cur, const int* a, int n, int dir) {
    int idx = nearest_idx(cur, a, n) + dir;
    if (idx < 0) {
        idx = 0;
    }
    if (idx >= n) {
        idx = n - 1;
    }
    return a[idx];
}

void reader_cfg_set_defaults(reader_cfg_t* cfg) {
    if (!cfg) {
        return;
    }
    memset(cfg, 0, sizeof(*cfg));
    cfg->font_px = 50;
    cfg->line_pct = 110;
    cfg->margin_h = 40;
    cfg->margin_t = 36;
    cfg->margin_b = 28;
    cfg->align = READER_ALIGN_JUSTIFY;
    cfg->indent_em = 2;
    cfg->word_pct = 100;
    cfg->flow = READER_FLOW_AUTO;
    cfg->full_every = 10;
    cfg->rotation = 0;
    cfg->offset = 0;
    cfg->bookmark_schema = READER_BOOKMARK_SCHEMA;
}

void reader_cfg_set_text_position(reader_cfg_t* cfg, reader_bookmark_kind_t kind, uint32_t offset) {
    if (!cfg || (kind != READER_BOOKMARK_TXT && kind != READER_BOOKMARK_EPB)) {
        return;
    }
    cfg->offset = offset;
    cfg->bookmark_schema = READER_BOOKMARK_SCHEMA;
    cfg->bookmark_kind = kind;
    cfg->epub_spine = 0;
    cfg->epub_offset = 0;
    cfg->bookmark_legacy = false;
}

void reader_cfg_set_epub_position(reader_cfg_t* cfg, uint32_t spine, uint32_t offset) {
    if (!cfg) {
        return;
    }
    cfg->bookmark_schema = READER_BOOKMARK_SCHEMA;
    cfg->bookmark_kind = READER_BOOKMARK_EPUB;
    cfg->epub_spine = spine;
    cfg->epub_offset = offset;
    cfg->offset = 0; /* Do not emit another truncated packed bookmark. */
    cfg->bookmark_legacy = false;
}

bool reader_cfg_get_epub_position(const reader_cfg_t* cfg, uint32_t* spine, uint32_t* offset) {
    if (!cfg || !spine || !offset) {
        return false;
    }
    if (cfg->bookmark_legacy) {
        *spine = cfg->offset >> 20;
        *offset = cfg->offset & 0xFFFFFu;
        return true;
    }
    if (cfg->bookmark_schema != READER_BOOKMARK_SCHEMA || cfg->bookmark_kind != READER_BOOKMARK_EPUB) {
        return false;
    }
    *spine = cfg->epub_spine;
    *offset = cfg->epub_offset;
    return true;
}

void reader_cfg_sanitize(reader_cfg_t* cfg) {
    if (!cfg) {
        return;
    }
    if (cfg->font_px < 20) {
        cfg->font_px = 20;
    }
    if (cfg->font_px > 72) {
        cfg->font_px = 72;
    }
    cfg->line_pct = k_line[nearest_idx(cfg->line_pct, k_line, (int)(sizeof(k_line) / sizeof(k_line[0])))];
    cfg->margin_h = k_margin[nearest_idx(cfg->margin_h, k_margin, (int)(sizeof(k_margin) / sizeof(k_margin[0])))];
    if (cfg->margin_t < 0) {
        cfg->margin_t = 0;
    }
    if (cfg->margin_t > 200) {
        cfg->margin_t = 200;
    }
    if (cfg->margin_b < 0) {
        cfg->margin_b = 0;
    }
    if (cfg->margin_b > 200) {
        cfg->margin_b = 200;
    }
    if (cfg->align < READER_ALIGN_LEFT || cfg->align > READER_ALIGN_CENTER) {
        cfg->align = READER_ALIGN_JUSTIFY;
    }
    cfg->indent_em = (cfg->indent_em >= 2) ? 2 : 0;
    cfg->word_pct = k_word[nearest_idx(cfg->word_pct, k_word, (int)(sizeof(k_word) / sizeof(k_word[0])))];
    if (cfg->flow < READER_FLOW_AUTO || cfg->flow > READER_FLOW_BLANK) {
        cfg->flow = READER_FLOW_AUTO;
    }
    cfg->dark = cfg->dark ? 1 : 0;
    cfg->full_every = k_full[nearest_idx(cfg->full_every, k_full, (int)(sizeof(k_full) / sizeof(k_full[0])))];
    if (cfg->rotation < 0 || cfg->rotation > 3) {
        cfg->rotation = 0;
    }
}

static void ensure_sdr_dir(char* dir, size_t n) {
    snprintf(dir, n, "%s/sdr", sdcard_fs_mount_point());
    mkdir(dir, 0775);
}

static void cfg_path_global(char* out, size_t n) {
    char dir[96];
    ensure_sdr_dir(dir, sizeof(dir));
    snprintf(out, n, "%s/defaults.cfg", dir);
}

static void cfg_path_book_legacy(char* out, size_t n, const char* book) {
    char dir[96];
    ensure_sdr_dir(dir, sizeof(dir));
    char safe[80];
    size_t j = 0;
    if (!book) {
        book = "book";
    }
    for (size_t i = 0; book[i] && j + 1 < sizeof(safe); i++) {
        unsigned char c = (unsigned char)book[i];
        if (c < 0x20 || c == '/' || c == '\\' || c == ':' || c == '*' || c == '?' || c == '"' ||
            c == '<' || c == '>' || c == '|') {
            safe[j++] = '_';
        } else {
            safe[j++] = (char)c;
        }
    }
    safe[j] = 0;
    if (j == 0) {
        snprintf(safe, sizeof(safe), "book");
    }
    snprintf(out, n, "%s/%s.cfg", dir, safe);
}

static void cfg_path_book(char* out, size_t n, const char* book) {
    char dir[96];
    ensure_sdr_dir(dir, sizeof(dir));
    if (!book || !book[0]) {
        book = "book";
    }
    /* Hash every UTF-8 byte, including bytes beyond the display prefix. Fold
     * ASCII case because FAT filenames are case-insensitive. Keep punctuation
     * in the hash even when the readable prefix must replace it. */
    uint32_t hash_lo = 2166136261u;
    uint32_t hash_hi = 0x9e3779b9u;
    char prefix[33];
    size_t j = 0;
    for (size_t i = 0; book[i]; ++i) {
        unsigned char c = (unsigned char)book[i];
        if (c >= 'A' && c <= 'Z') {
            c = (unsigned char)(c + ('a' - 'A'));
        }
        hash_lo = (hash_lo ^ c) * 16777619u;
        hash_hi ^= c;
        hash_hi *= 0x85ebca6bu;
        hash_hi ^= hash_hi >> 13;
        /* ASCII-only readable prefix avoids splitting a UTF-8 character. */
        if (j + 1 < sizeof(prefix)) {
            prefix[j++] = (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '.' || c == '-'
                              ? (char)c : '_';
        }
    }
    prefix[j] = 0;
    snprintf(out, n, "%s/%s-%08lx%08lx.cfg", dir, prefix, (unsigned long)hash_hi, (unsigned long)hash_lo);
}

static bool legacy_bookmark_unambiguous(const char* book, const char* legacy_path) {
    if (!book) {
        return true;
    }
    bool lossy = strlen(book) >= 80;
    for (const unsigned char* p = (const unsigned char*)book; *p; ++p) {
        lossy = lossy || *p < 0x20 || strchr("/\\:*?\"<>|", *p) != NULL;
    }
    if (!lossy) {
        return true;
    }
    /* A legacy truncated/sanitized name does not identify a book uniquely.
     * Check the directory itself rather than the bounded UI book list. */
    char books_dir[384];
    if (!sdcard_fs_books_dir(books_dir, sizeof(books_dir))) {
        return false;
    }
    DIR* dir = opendir(books_dir);
    if (!dir) {
        return false;
    }
    bool unique = true;
    struct dirent* entry;
    for (;;) {
        errno = 0;
        entry = readdir(dir);
        if (!entry) {
            if (errno != 0) {
                unique = false;
            }
            break;
        }
        if (entry->d_name[0] == '.' || strcasecmp(entry->d_name, book) == 0) {
            continue;
        }
        char other[192];
        cfg_path_book_legacy(other, sizeof(other), entry->d_name);
        if (strcasecmp(other, legacy_path) == 0) {
            unique = false;
            break;
        }
    }
    closedir(dir);
    return unique;
}

static bool load_file(const char* path, reader_cfg_t* cfg) {
    storage_txn_recover_path(path);
    FILE* f = fopen(path, "r");
    if (!f) {
        return false;
    }
    reader_cfg_set_defaults(cfg);
    bool have_schema = false;
    char line[96];
    while (fgets(line, sizeof(line), f)) {
        int v = 0;
        unsigned u = 0;
        if (sscanf(line, "font_px=%d", &v) == 1) {
            cfg->font_px = v;
        } else if (sscanf(line, "line_pct=%d", &v) == 1) {
            cfg->line_pct = v;
        } else if (sscanf(line, "margin_h=%d", &v) == 1) {
            cfg->margin_h = v;
        } else if (sscanf(line, "margin_t=%d", &v) == 1) {
            cfg->margin_t = v;
        } else if (sscanf(line, "margin_b=%d", &v) == 1) {
            cfg->margin_b = v;
        } else if (sscanf(line, "align=%d", &v) == 1) {
            cfg->align = v;
        } else if (sscanf(line, "indent_em=%d", &v) == 1) {
            cfg->indent_em = v;
        } else if (sscanf(line, "word_pct=%d", &v) == 1) {
            cfg->word_pct = v;
        } else if (sscanf(line, "flow=%d", &v) == 1) {
            cfg->flow = v;
        } else if (sscanf(line, "dark=%d", &v) == 1) {
            cfg->dark = v;
        } else if (sscanf(line, "full_every=%d", &v) == 1) {
            cfg->full_every = v;
        } else if (sscanf(line, "rotation=%d", &v) == 1) {
            cfg->rotation = v;
        } else if (sscanf(line, "offset=%u", &u) == 1) {
            cfg->offset = (uint32_t)u;
        } else if (sscanf(line, "bookmark_schema=%u", &u) == 1) {
            cfg->bookmark_schema = (uint32_t)u;
            have_schema = true;
        } else if (sscanf(line, "bookmark_kind=%u", &u) == 1) {
            cfg->bookmark_kind = (reader_bookmark_kind_t)u;
        } else if (sscanf(line, "epub_spine=%u", &u) == 1) {
            cfg->epub_spine = (uint32_t)u;
        } else if (sscanf(line, "epub_offset=%u", &u) == 1) {
            cfg->epub_offset = (uint32_t)u;
        }
    }
    fclose(f);
    cfg->bookmark_legacy = !have_schema || cfg->bookmark_schema < READER_BOOKMARK_SCHEMA;
    if (!have_schema) {
        cfg->bookmark_schema = 1;
    }
    reader_cfg_sanitize(cfg);
    return true;
}

static bool save_file(const char* path, const reader_cfg_t* cfg, bool with_offset) {
    if (!sdcard_fs_is_mounted()) {
        return false;
    }
    storage_txn_t* txn = storage_txn_begin(path);
    if (!txn) {
        ESP_LOGW(TAG, "save failed %s", path);
        return false;
    }
    char data[512];
    int n = snprintf(
        data,
        sizeof(data),
        "font_px=%d\nline_pct=%d\nmargin_h=%d\nmargin_t=%d\nmargin_b=%d\n"
        "align=%d\nindent_em=%d\nword_pct=%d\nflow=%d\ndark=%d\nfull_every=%d\nrotation=%d\n",
        cfg->font_px, cfg->line_pct, cfg->margin_h, cfg->margin_t, cfg->margin_b, cfg->align,
        cfg->indent_em, cfg->word_pct, cfg->flow, cfg->dark, cfg->full_every, cfg->rotation
    );
    if (n <= 0 || (size_t)n >= sizeof(data)) {
        storage_txn_abort(txn);
        return false;
    }
    size_t used = (size_t)n;
    if (with_offset) {
        n = snprintf(data + used, sizeof(data) - used, "offset=%u\n", (unsigned)cfg->offset);
        if (n <= 0 || (size_t)n >= sizeof(data) - used) {
            storage_txn_abort(txn);
            return false;
        }
        used += (size_t)n;
        if (!cfg->bookmark_legacy) {
            n = snprintf(data + used, sizeof(data) - used,
                         "bookmark_schema=%u\nbookmark_kind=%u\nepub_spine=%u\nepub_offset=%u\n",
                         (unsigned)cfg->bookmark_schema, (unsigned)cfg->bookmark_kind,
                         (unsigned)cfg->epub_spine, (unsigned)cfg->epub_offset);
            if (n <= 0 || (size_t)n >= sizeof(data) - used) {
                storage_txn_abort(txn);
                return false;
            }
            used += (size_t)n;
        }
    }
    if (!storage_txn_write(txn, data, used) || !storage_txn_commit(txn)) {
        ESP_LOGW(TAG, "atomic save failed %s", path);
        return false;
    }
    ESP_LOGI(TAG, "saved %s", path);
    return true;
}

bool reader_cfg_load_global(reader_cfg_t* cfg) {
    char path[160];
    cfg_path_global(path, sizeof(path));
    return load_file(path, cfg);
}

bool reader_cfg_save_global(const reader_cfg_t* cfg) {
    char path[160];
    reader_cfg_t copy = *cfg;
    copy.offset = 0;
    reader_cfg_sanitize(&copy);
    cfg_path_global(path, sizeof(path));
    return save_file(path, &copy, false);
}

bool reader_cfg_load_book(const char* book_name, reader_cfg_t* cfg) {
    char path[192];
    cfg_path_book(path, sizeof(path), book_name);
    storage_txn_recover_path(path);
    struct stat st;
    if (stat(path, &st) == 0) {
        /* A present but unreadable new file must not silently revert to an
         * unrelated stale legacy bookmark. */
        return load_file(path, cfg);
    }
    if (errno != ENOENT) {
        return false;
    }
    cfg_path_book_legacy(path, sizeof(path), book_name);
    if (!legacy_bookmark_unambiguous(book_name, path)) {
        ESP_LOGW(TAG, "ambiguous legacy bookmark retained; not automatically imported");
        return false;
    }
    return load_file(path, cfg);
}

bool reader_cfg_save_book(const char* book_name, const reader_cfg_t* cfg) {
    char path[192];
    reader_cfg_t copy = *cfg;
    reader_cfg_sanitize(&copy);
    cfg_path_book(path, sizeof(path), book_name);
    return save_file(path, &copy, true);
}

const char* reader_cfg_item_name(int item) {
    if (item < 0 || item >= READER_ITEM_COUNT) {
        return "";
    }
    return k_names[item];
}

bool reader_cfg_is_action(int item) {
    return item == READER_ITEM_PAGE || item == READER_ITEM_PCT || item == READER_ITEM_TOC ||
           item == READER_ITEM_SAVE || item == READER_ITEM_RESET || item == READER_ITEM_REFRESH;
}

void reader_cfg_format_value(const reader_cfg_t* cfg, int item, char* buf, size_t buflen) {
    if (!buf || buflen == 0) {
        return;
    }
    buf[0] = 0;
    if (!cfg) {
        return;
    }
    switch (item) {
    case READER_ITEM_FONT:
        snprintf(buf, buflen, "%d px", cfg->font_px);
        break;
    case READER_ITEM_LINE:
        snprintf(buf, buflen, "%d%%", cfg->line_pct);
        break;
    case READER_ITEM_MARGIN:
        snprintf(buf, buflen, "%d", cfg->margin_h);
        break;
    case READER_ITEM_ALIGN:
        if (cfg->align == READER_ALIGN_LEFT) {
            snprintf(buf, buflen, "左对齐");
        } else if (cfg->align == READER_ALIGN_CENTER) {
            snprintf(buf, buflen, "居中");
        } else {
            snprintf(buf, buflen, "两端对齐");
        }
        break;
    case READER_ITEM_INDENT:
        snprintf(buf, buflen, "%s", cfg->indent_em >= 2 ? "两字" : "无");
        break;
    case READER_ITEM_WORD:
        snprintf(buf, buflen, "%d%%", cfg->word_pct);
        break;
    case READER_ITEM_DARK:
        snprintf(buf, buflen, "%s", cfg->dark ? "开" : "关");
        break;
    case READER_ITEM_FULLREF:
        if (cfg->full_every > 0) {
            snprintf(buf, buflen, "每%d页", cfg->full_every);
        } else {
            snprintf(buf, buflen, "关");
        }
        break;
    case READER_ITEM_REFRESH:
        snprintf(buf, buflen, "执行");
        break;
    case READER_ITEM_FLOW:
        if (cfg->flow == READER_FLOW_KEEP) {
            snprintf(buf, buflen, "保留换行");
        } else if (cfg->flow == READER_FLOW_BLANK) {
            snprintf(buf, buflen, "按空行分段");
        } else {
            snprintf(buf, buflen, "自动");
        }
        break;
    case READER_ITEM_PAGE:
    case READER_ITEM_PCT:
    case READER_ITEM_TOC:
        snprintf(buf, buflen, "进入");
        break;
    case READER_ITEM_SAVE:
        snprintf(buf, buflen, "保存");
        break;
    case READER_ITEM_RESET:
        snprintf(buf, buflen, "还原");
        break;
    default:
        break;
    }
}

bool reader_cfg_cycle(reader_cfg_t* cfg, int item, int dir) {
    if (!cfg || dir == 0 || reader_cfg_is_action(item)) {
        return false;
    }
    if (dir > 0) {
        dir = 1;
    } else {
        dir = -1;
    }
    switch (item) {
    case READER_ITEM_LINE:
        cfg->line_pct = step_cycle(cfg->line_pct, k_line, (int)(sizeof(k_line) / sizeof(k_line[0])), dir);
        break;
    case READER_ITEM_MARGIN: {
        int m = step_cycle(cfg->margin_h, k_margin, (int)(sizeof(k_margin) / sizeof(k_margin[0])), dir);
        cfg->margin_h = m;
        cfg->margin_t = m;
        cfg->margin_b = m;
        break;
    }
    case READER_ITEM_ALIGN:
        cfg->align += dir;
        if (cfg->align < READER_ALIGN_LEFT) {
            cfg->align = READER_ALIGN_LEFT;
        }
        if (cfg->align > READER_ALIGN_CENTER) {
            cfg->align = READER_ALIGN_CENTER;
        }
        break;
    case READER_ITEM_INDENT:
        cfg->indent_em = (cfg->indent_em >= 2) ? 0 : 2;
        break;
    case READER_ITEM_WORD:
        cfg->word_pct = step_cycle(cfg->word_pct, k_word, (int)(sizeof(k_word) / sizeof(k_word[0])), dir);
        break;
    case READER_ITEM_DARK:
        cfg->dark = cfg->dark ? 0 : 1;
        break;
    case READER_ITEM_FULLREF:
        cfg->full_every = step_cycle(cfg->full_every, k_full, (int)(sizeof(k_full) / sizeof(k_full[0])), dir);
        break;
    case READER_ITEM_FLOW:
        cfg->flow += dir;
        if (cfg->flow < READER_FLOW_AUTO) {
            cfg->flow = READER_FLOW_AUTO;
        }
        if (cfg->flow > READER_FLOW_BLANK) {
            cfg->flow = READER_FLOW_BLANK;
        }
        break;
    default:
        return false;
    }
    return true;
}

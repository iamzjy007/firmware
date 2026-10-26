#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "reader_cfg.h"
#include "storage_txn.h"

static const char* mount_path;
struct storage_txn { FILE* f; char final[512]; char temporary[520]; };

const char* sdcard_fs_mount_point(void) { return mount_path; }
bool sdcard_fs_is_mounted(void) { return true; }
bool sdcard_fs_books_dir(char* out, size_t n) {
    return snprintf(out, n, "%s/books", mount_path) < (int)n;
}
bool storage_txn_recover_path(const char* path) { (void)path; return true; }
storage_txn_t* storage_txn_begin(const char* path) {
    storage_txn_t* txn = calloc(1, sizeof(*txn));
    assert(txn);
    snprintf(txn->final, sizeof(txn->final), "%s", path);
    snprintf(txn->temporary, sizeof(txn->temporary), "%s.tmp", path);
    txn->f = fopen(txn->temporary, "wb");
    if (!txn->f) { free(txn); return NULL; }
    return txn;
}
bool storage_txn_write(storage_txn_t* txn, const void* data, size_t n) {
    return fwrite(data, 1, n, txn->f) == n;
}
bool storage_txn_commit(storage_txn_t* txn) {
    bool ok = fclose(txn->f) == 0;
    ok = ok && rename(txn->temporary, txn->final) == 0;
    free(txn);
    return ok;
}
void storage_txn_abort(storage_txn_t* txn) {
    fclose(txn->f); remove(txn->temporary); free(txn);
}

static void write_relative(const char* relative, const char* contents) {
    char path[600];
    snprintf(path, sizeof(path), "%s/%s", mount_path, relative);
    FILE* f = fopen(path, "wb");
    assert(f);
    assert(fwrite(contents, 1, strlen(contents), f) == strlen(contents));
    assert(fclose(f) == 0);
}

static void assert_epub(const char* name, uint32_t spine, uint32_t offset) {
    reader_cfg_t cfg;
    assert(reader_cfg_load_book(name, &cfg));
    assert(!cfg.bookmark_legacy);
    uint32_t actual_spine = 0, actual_offset = 0;
    assert(reader_cfg_get_epub_position(&cfg, &actual_spine, &actual_offset));
    assert(actual_spine == spine && actual_offset == offset);
}

int main(int argc, char** argv) {
    assert(argc == 2);
    mount_path = argv[1];
    char directory[512];
    snprintf(directory, sizeof(directory), "%s/books", mount_path);
    assert(mkdir(directory, 0700) == 0);
    snprintf(directory, sizeof(directory), "%s/sdr", mount_path);
    assert(mkdir(directory, 0700) == 0);
    reader_cfg_t cfg;
    reader_cfg_set_defaults(&cfg);
    reader_cfg_set_epub_position(&cfg, 2047, 0x120000u);
    assert(reader_cfg_save_book("large.epub", &cfg));
    assert_epub("large.epub", 2047, 0x120000u);
    reader_cfg_set_epub_position(&cfg, 2047, UINT32_MAX);
    assert(reader_cfg_save_book("max.epub", &cfg));
    assert_epub("max.epub", 2047, UINT32_MAX);
    puts("PASS: EPUB offsets above 1 MiB and full uint32 round-trip");

    const uint32_t old_offset = (7u << 20) | 0x3abcdu;
    char legacy_data[100];
    snprintf(legacy_data, sizeof(legacy_data), "font_px=48\noffset=%u\n", old_offset);
    write_relative("sdr/legacy.epub.cfg", legacy_data);
    assert(reader_cfg_load_book("legacy.epub", &cfg));
    assert(cfg.bookmark_legacy && cfg.font_px == 48);
    uint32_t spine, offset;
    assert(reader_cfg_get_epub_position(&cfg, &spine, &offset));
    assert(spine == 7 && offset == 0x3abcdu);
    /* Saving only changed layout before an explicit position setter must not
     * reinterpret the old packed offset as a new-format position. */
    cfg.font_px = 52;
    assert(reader_cfg_save_book("legacy.epub", &cfg));
    assert(reader_cfg_load_book("legacy.epub", &cfg) && cfg.bookmark_legacy);
    assert(reader_cfg_get_epub_position(&cfg, &spine, &offset));
    assert(spine == 7 && offset == 0x3abcdu && cfg.font_px == 52);
    reader_cfg_set_epub_position(&cfg, spine, 0x180000u);
    assert(reader_cfg_save_book("legacy.epub", &cfg));
    assert_epub("legacy.epub", 7, 0x180000u);
    snprintf(directory, sizeof(directory), "%s/sdr/legacy.epub.cfg", mount_path);
    FILE* old = fopen(directory, "rb");
    assert(old);
    char retained[100] = {0};
    assert(fread(retained, 1, sizeof(retained) - 1, old) == strlen(legacy_data));
    fclose(old);
    assert(strcmp(retained, legacy_data) == 0);
    puts("PASS: offset-only migration preserves the legacy file");

    char first[150], second[150];
    memset(first, 'a', 100); strcpy(first + 100, "-one.epub");
    memset(second, 'a', 100); strcpy(second + 100, "-two.epub");
    reader_cfg_set_epub_position(&cfg, 1, 0x110001u);
    assert(reader_cfg_save_book(first, &cfg));
    reader_cfg_set_epub_position(&cfg, 2, 0x120002u);
    assert(reader_cfg_save_book(second, &cfg));
    assert_epub(first, 1, 0x110001u);
    assert_epub(second, 2, 0x120002u);
    reader_cfg_set_epub_position(&cfg, 3, 0x130003u);
    assert(reader_cfg_save_book("甲书.epub", &cfg));
    reader_cfg_set_epub_position(&cfg, 4, 0x140004u);
    assert(reader_cfg_save_book("乙书.epub", &cfg));
    assert_epub("甲书.epub", 3, 0x130003u);
    assert_epub("乙书.epub", 4, 0x140004u);
    puts("PASS: complete long names and UTF-8 names have independent bookmarks");

    char ambiguous_one[150], ambiguous_two[150], relative[200];
    memset(ambiguous_one, 'b', 100); strcpy(ambiguous_one + 100, "-one.epub");
    memset(ambiguous_two, 'b', 100); strcpy(ambiguous_two + 100, "-two.epub");
    snprintf(relative, sizeof(relative), "books/%s", ambiguous_one);
    write_relative(relative, "");
    snprintf(relative, sizeof(relative), "books/%s", ambiguous_two);
    write_relative(relative, "");
    snprintf(relative, sizeof(relative), "sdr/%.*s.cfg", 79, ambiguous_one);
    write_relative(relative, legacy_data);
    assert(!reader_cfg_load_book(ambiguous_one, &cfg));
    assert(!reader_cfg_load_book(ambiguous_two, &cfg));
    puts("PASS: ambiguous legacy long-name bookmark is not silently imported");

    memset(first, 'c', 100); strcpy(first + 100, ".epub");
    snprintf(relative, sizeof(relative), "books/%s", first);
    write_relative(relative, "");
    snprintf(relative, sizeof(relative), "sdr/%.*s.cfg", 79, first);
    write_relative(relative, legacy_data);
    assert(reader_cfg_load_book(first, &cfg) && cfg.bookmark_legacy);
    assert(reader_cfg_get_epub_position(&cfg, &spine, &offset) && spine == 7);
    puts("PASS: unambiguous legacy long-name bookmark remains readable");

    reader_cfg_set_defaults(&cfg);
    assert(!reader_cfg_get_epub_position(&cfg, &spine, &offset));
    reader_cfg_set_text_position(&cfg, READER_BOOKMARK_TXT, 0xabcdef01u);
    assert(reader_cfg_save_book("plain.txt", &cfg));
    assert(reader_cfg_load_book("plain.txt", &cfg));
    assert(cfg.bookmark_kind == READER_BOOKMARK_TXT && cfg.offset == 0xabcdef01u);
    assert(!reader_cfg_get_epub_position(&cfg, &spine, &offset));
    reader_cfg_set_text_position(&cfg, READER_BOOKMARK_EPB, 0x12345678u);
    assert(reader_cfg_save_book("plain.epb", &cfg));
    assert(reader_cfg_load_book("plain.epb", &cfg));
    assert(cfg.bookmark_kind == READER_BOOKMARK_EPB && cfg.offset == 0x12345678u);
    puts("PASS: TXT and EPB retain their full-document offset semantics");
    return 0;
}

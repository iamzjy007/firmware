#include "epb_reader.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include <esp_heap_caps.h>
#include <esp_log.h>
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <mbedtls/sha256.h>

#include "storage_txn.h"

#define EPB_HEADER_SIZE 128u
#define EPB_DIRECTORY_ENTRY_SIZE 40u
#define EPB_MAX_SECTIONS 16u
#define EPB_MAX_CHAPTERS 4096u
#define EPB_BLOCK_SIZE 32768u
#define EPB_CACHE_PATH_MAX 192u
#define EPB_TITLE_SIZE 128u
#define EPB_VERIFY_BUFFER_SIZE 8192u
#define EPB_PARAGRAPH_BATCH_SIZE 4096u
#define EPB_CACHE_MARKER_SIZE 76u

typedef struct {
    char tag[5];
    uint32_t flags;
    uint64_t offset;
    uint64_t length;
    uint32_t count;
    uint32_t entry_size;
    uint32_t crc;
} epb_section_t;

typedef struct {
    uint32_t first_paragraph;
    uint32_t paragraph_count;
    uint32_t title_paragraph;
    uint64_t first_scalar;
    uint64_t scalar_count;
    uint32_t text_offset;
    char title[EPB_TITLE_SIZE];
} epb_chapter_t;

struct epb_book {
    FILE* file;
    uint64_t file_size;
    uint64_t text_bytes;
    uint64_t text_scalars;
    uint8_t package_sha[32];
    epb_section_t sections[EPB_MAX_SECTIONS];
    uint32_t section_count;
    epb_chapter_t* chapters;
    uint32_t chapter_count;
    char cache_path[EPB_CACHE_PATH_MAX];
    epb_progress_fn progress;
    void* progress_user;
    int64_t progress_at;
    bool cache_use;
    bool cancelled;
};

typedef struct {
    epb_book_t* book;
    const epb_section_t* blocks;
    const epb_section_t* data;
    uint8_t* raw;
    uint32_t block_index;
    uint32_t raw_pos;
    uint32_t raw_len;
    uint64_t byte_pos;
    uint64_t scalar_pos;
    uint64_t data_pos;
} epb_stream_t;

static const char* TAG = "epb_reader";
static char s_error[96];

static bool fail(const char* message) {
    snprintf(s_error, sizeof(s_error), "%s", message ? message : "EPB error");
    return false;
}

static bool open_progress(
    epb_book_t* book, epb_open_phase_t phase, uint64_t completed, uint64_t total, bool force
) {
    if (book->cancelled) {
        return false;
    }
    int64_t now = esp_timer_get_time();
    if (!force && now - book->progress_at < 20000) {
        return true;
    }
    book->progress_at = now;
    if (book->progress && !book->progress(book->progress_user, phase, completed, total)) {
        book->cancelled = true;
        return fail("EPB open cancelled");
    }
    /* Give idle, UI and radio work an opportunity even for CPU-heavy CRCs. */
    vTaskDelay(1);
    return true;
}

const char* epb_last_error(void) {
    return s_error;
}

static uint16_t u16(const uint8_t* p) {
    return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}

static uint32_t u32(const uint8_t* p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

static uint64_t u64(const uint8_t* p) {
    return (uint64_t)u32(p) | ((uint64_t)u32(p + 4) << 32);
}

static void put_u32(uint8_t* p, uint32_t value) {
    p[0] = (uint8_t)value;
    p[1] = (uint8_t)(value >> 8);
    p[2] = (uint8_t)(value >> 16);
    p[3] = (uint8_t)(value >> 24);
}

static void put_u64(uint8_t* p, uint64_t value) {
    put_u32(p, (uint32_t)value);
    put_u32(p + 4, (uint32_t)(value >> 32));
}

static bool all_zero(const uint8_t* p, size_t length) {
    for (size_t i = 0; i < length; i++) {
        if (p[i] != 0) {
            return false;
        }
    }
    return true;
}

static uint32_t crc_update(uint32_t state, const uint8_t* data, size_t length) {
    for (size_t i = 0; i < length; i++) {
        state ^= data[i];
        for (int bit = 0; bit < 8; bit++) {
            state = (state >> 1) ^ (0xEDB88320u & (uint32_t)-(int32_t)(state & 1u));
        }
    }
    return state;
}

static uint32_t crc32(const uint8_t* data, size_t length) {
    return crc_update(0xFFFFFFFFu, data, length) ^ 0xFFFFFFFFu;
}

static bool read_at(FILE* file, uint64_t offset, void* output, size_t length) {
    if (!file || offset > 0x7FFFFFFFu || fseek(file, (long)offset, SEEK_SET) != 0 ||
        fread(output, 1, length, file) != length) {
        return fail("SD read failed");
    }
    return true;
}

static const epb_section_t* section(const epb_book_t* book, const char* tag) {
    for (uint32_t i = 0; i < book->section_count; i++) {
        if (memcmp(book->sections[i].tag, tag, 4) == 0) {
            return &book->sections[i];
        }
    }
    return NULL;
}

static bool decode_utf8(const uint8_t* data, size_t length, size_t* used, uint32_t* codepoint) {
    if (!length) {
        return false;
    }
    uint8_t a = data[0];
    if (a < 0x80) {
        if (a == 0 || a == '\r') {
            return false;
        }
        *used = 1;
        *codepoint = a;
        return true;
    }
    int count = 0;
    uint32_t value = 0;
    if (a >= 0xC2 && a <= 0xDF) {
        count = 2;
        value = a & 0x1Fu;
    } else if (a >= 0xE0 && a <= 0xEF) {
        count = 3;
        value = a & 0x0Fu;
    } else if (a >= 0xF0 && a <= 0xF4) {
        count = 4;
        value = a & 0x07u;
    } else {
        return false;
    }
    if (length < (size_t)count) {
        return false;
    }
    for (int i = 1; i < count; i++) {
        uint8_t next = data[i];
        if ((next & 0xC0u) != 0x80u) {
            return false;
        }
        value = (value << 6) | (next & 0x3Fu);
    }
    if ((count == 3 && value < 0x800u) || (count == 4 && value < 0x10000u) ||
        (value >= 0xD800u && value <= 0xDFFFu) || value > 0x10FFFFu || value == 0xFEFFu) {
        return false;
    }
    *used = (size_t)count;
    *codepoint = value;
    return true;
}

static bool count_scalars(const uint8_t* data, size_t length, uint32_t* count) {
    size_t position = 0;
    uint32_t total = 0;
    while (position < length) {
        size_t used = 0;
        uint32_t codepoint = 0;
        if (!decode_utf8(data + position, length - position, &used, &codepoint)) {
            return fail("invalid UTF-8 text");
        }
        position += used;
        total++;
    }
    *count = total;
    return true;
}

static bool verify_package(epb_book_t* book) {
    if (!open_progress(book, EPB_OPEN_PHASE_VERIFY, 0, book->file_size, true)) {
        return false;
    }
    uint8_t* buffer = heap_caps_malloc(EPB_VERIFY_BUFFER_SIZE, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!buffer) {
        return fail("EPB verify buffer allocation failed");
    }
    uint8_t digest[32];
    uint32_t section_crc[EPB_MAX_SECTIONS];
    for (uint32_t i = 0; i < book->section_count; i++) {
        section_crc[i] = 0xFFFFFFFFu;
    }
    uint64_t position = EPB_HEADER_SIZE;
    mbedtls_sha256_context context;
    mbedtls_sha256_init(&context);
    if (mbedtls_sha256_starts(&context, 0) != 0) {
        mbedtls_sha256_free(&context);
        free(buffer);
        return fail("SHA-256 init failed");
    }
    if (fseek(book->file, EPB_HEADER_SIZE, SEEK_SET) != 0) {
        mbedtls_sha256_free(&context);
        free(buffer);
        return fail("EPB verify seek failed");
    }
    while (position < book->file_size) {
        size_t wanted = book->file_size - position > EPB_VERIFY_BUFFER_SIZE
                            ? EPB_VERIFY_BUFFER_SIZE
                            : (size_t)(book->file_size - position);
        if (fread(buffer, 1, wanted, book->file) != wanted ||
            mbedtls_sha256_update(&context, buffer, wanted) != 0) {
            mbedtls_sha256_free(&context);
            free(buffer);
            return fail("package SHA-256 read failed");
        }
        uint64_t chunk_end = position + wanted;
        for (uint32_t i = 0; i < book->section_count; i++) {
            const epb_section_t* entry = &book->sections[i];
            uint64_t section_end = entry->offset + entry->length;
            uint64_t start = position > entry->offset ? position : entry->offset;
            uint64_t end = chunk_end < section_end ? chunk_end : section_end;
            if (start < end) {
                section_crc[i] = crc_update(
                    section_crc[i], buffer + (size_t)(start - position), (size_t)(end - start)
                );
            }
        }
        position += wanted;
        if (!open_progress(book, EPB_OPEN_PHASE_VERIFY, position, book->file_size, false)) {
            mbedtls_sha256_free(&context);
            free(buffer);
            return false;
        }
    }
    int result = mbedtls_sha256_finish(&context, digest);
    mbedtls_sha256_free(&context);
    free(buffer);
    if (result != 0 || memcmp(digest, book->package_sha, sizeof(digest)) != 0) {
        return fail("package SHA-256 mismatch");
    }
    for (uint32_t i = 0; i < book->section_count; i++) {
        if ((section_crc[i] ^ 0xFFFFFFFFu) != book->sections[i].crc) {
            return fail("section CRC mismatch");
        }
    }
    return open_progress(book, EPB_OPEN_PHASE_VERIFY, book->file_size, book->file_size, true);
}

static bool parse_header(epb_book_t* book) {
    uint8_t header[EPB_HEADER_SIZE];
    if (!read_at(book->file, 0, header, sizeof(header))) {
        return false;
    }
    if (memcmp(header, "EPBTXT1\0", 8) != 0 || u16(header + 8) != 1 || u16(header + 10) != 0 ||
        u16(header + 12) != EPB_HEADER_SIZE || u16(header + 14) != EPB_DIRECTORY_ENTRY_SIZE ||
        u32(header + 100) != 1 || !all_zero(header + 120, 8)) {
        return fail("bad EPB magic/version/profile");
    }
    uint32_t expected_crc = u32(header + 96);
    memset(header + 96, 0, 4);
    if (crc32(header, sizeof(header)) != expected_crc) {
        return fail("header CRC mismatch");
    }
    uint32_t features = u32(header + 16);
    book->section_count = u32(header + 20);
    if (features != 0) {
        return fail("LZ4 EPB is not supported");
    }
    if (book->section_count < 5 || book->section_count > EPB_MAX_SECTIONS ||
        u64(header + 24) != book->file_size || u64(header + 32) != EPB_HEADER_SIZE ||
        u64(header + 40) != (uint64_t)book->section_count * EPB_DIRECTORY_ENTRY_SIZE) {
        return fail("invalid EPB header sizes");
    }
    memcpy(book->package_sha, header + 64, sizeof(book->package_sha));
    book->text_bytes = u64(header + 104);
    book->text_scalars = u64(header + 112);
    if (!book->text_scalars || book->text_bytes < book->text_scalars || book->text_bytes > 0x7FFFFFFFu) {
        return fail("invalid EPB text totals");
    }
    return true;
}

static bool parse_directory(epb_book_t* book) {
    uint8_t records[EPB_MAX_SECTIONS * EPB_DIRECTORY_ENTRY_SIZE];
    size_t records_size = (size_t)book->section_count * EPB_DIRECTORY_ENTRY_SIZE;
    if (!read_at(book->file, EPB_HEADER_SIZE, records, records_size)) {
        return false;
    }
    uint64_t previous_end = EPB_HEADER_SIZE + (uint64_t)book->section_count * EPB_DIRECTORY_ENTRY_SIZE;
    for (uint32_t i = 0; i < book->section_count; i++) {
        const uint8_t* record = records + (size_t)i * EPB_DIRECTORY_ENTRY_SIZE;
        epb_section_t* entry = &book->sections[i];
        memcpy(entry->tag, record, 4);
        entry->tag[4] = 0;
        entry->flags = u32(record + 4);
        entry->offset = u64(record + 8);
        entry->length = u64(record + 16);
        entry->count = u32(record + 24);
        entry->entry_size = u32(record + 28);
        entry->crc = u32(record + 32);
        if (u32(record + 36) != 0 || entry->flags > 1 || (entry->offset & 7u) != 0 ||
            entry->offset < previous_end || entry->offset > book->file_size ||
            entry->length > book->file_size - entry->offset ||
            (entry->entry_size && entry->length != (uint64_t)entry->count * entry->entry_size)) {
            return fail("invalid EPB section range");
        }
        for (uint32_t prior = 0; prior < i; prior++) {
            if (memcmp(book->sections[prior].tag, entry->tag, 4) == 0) {
                return fail("duplicate EPB section");
            }
        }
        bool known = memcmp(entry->tag, "META", 4) == 0 || memcmp(entry->tag, "CHAP", 4) == 0 ||
                     memcmp(entry->tag, "PARA", 4) == 0 || memcmp(entry->tag, "BTBL", 4) == 0 ||
                     memcmp(entry->tag, "TDAT", 4) == 0;
        if (!known && entry->flags) {
            return fail("unknown required EPB section");
        }
        previous_end = entry->offset + entry->length;
    }
    if (previous_end != book->file_size) {
        return fail("EPB has trailing bytes");
    }
    const char* tags[] = {"META", "CHAP", "PARA", "BTBL", "TDAT"};
    const uint32_t sizes[] = {0, 32, 32, 48, 0};
    for (size_t i = 0; i < 5; i++) {
        const epb_section_t* entry = section(book, tags[i]);
        if (!entry || entry->flags != 1 || entry->entry_size != sizes[i] || entry->count == 0) {
            return fail("missing or invalid EPB section");
        }
    }
    const epb_section_t* meta = section(book, "META");
    const epb_section_t* chapters = section(book, "CHAP");
    const epb_section_t* paragraphs = section(book, "PARA");
    const epb_section_t* blocks = section(book, "BTBL");
    const epb_section_t* data = section(book, "TDAT");
    if (meta->count != 1 || meta->length > 16384 || chapters->count > EPB_MAX_CHAPTERS ||
        chapters->count > paragraphs->count || paragraphs->count > 2000000 || data->count != blocks->count) {
        return fail("EPB resource limit exceeded");
    }
    return true;
}

static bool load_chapters(epb_book_t* book) {
    const epb_section_t* table = section(book, "CHAP");
    const epb_section_t* paragraphs = section(book, "PARA");
    book->chapter_count = table->count;
    book->chapters = heap_caps_calloc(
        book->chapter_count, sizeof(epb_chapter_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT
    );
    if (!book->chapters) {
        return fail("EPB chapter allocation failed");
    }
    uint8_t* records = heap_caps_malloc(table->length, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!records) {
        return fail("EPB chapter table allocation failed");
    }
    if (!read_at(book->file, table->offset, records, table->length)) {
        free(records);
        return false;
    }
    uint32_t next_paragraph = 0;
    uint64_t next_scalar = 0;
    for (uint32_t i = 0; i < book->chapter_count; i++) {
        if (!open_progress(book, EPB_OPEN_PHASE_VERIFY, 0, book->file_size, false)) {
            free(records);
            return false;
        }
        const uint8_t* record = records + (size_t)i * 32u;
        epb_chapter_t* chapter = &book->chapters[i];
        chapter->first_paragraph = u32(record);
        chapter->paragraph_count = u32(record + 4);
        chapter->title_paragraph = u32(record + 8);
        chapter->first_scalar = u64(record + 16);
        chapter->scalar_count = u64(record + 24);
        if (u32(record + 12) != 0 || !chapter->paragraph_count ||
            chapter->first_paragraph != next_paragraph || chapter->first_scalar != next_scalar ||
            chapter->first_paragraph >= paragraphs->count ||
            chapter->paragraph_count > paragraphs->count - chapter->first_paragraph ||
            (chapter->title_paragraph != UINT32_MAX &&
             (chapter->title_paragraph < chapter->first_paragraph ||
              chapter->title_paragraph - chapter->first_paragraph >= chapter->paragraph_count)) ||
            chapter->first_scalar > book->text_scalars ||
             chapter->scalar_count > book->text_scalars - chapter->first_scalar) {
            free(records);
            return fail("invalid EPB chapter table");
        }
        next_paragraph += chapter->paragraph_count;
        next_scalar += chapter->scalar_count;
        snprintf(chapter->title, sizeof(chapter->title), "第 %u 章", (unsigned)(i + 1));
    }
    free(records);
    return next_paragraph == paragraphs->count && next_scalar == book->text_scalars ? true
                                                                                    : fail("EPB chapter coverage mismatch");
}

static void title_finish(char* title, size_t* length);

static bool set_cache_path(epb_book_t* book) {
    const char* directory = "/fs/.epdiy/epb";
    mkdir("/fs/.epdiy", 0775);
    if (mkdir(directory, 0775) != 0 && errno != EEXIST) {
        return fail("cannot create EPB cache directory");
    }
    char hash[65];
    for (size_t i = 0; i < sizeof(book->package_sha); i++) {
        snprintf(hash + i * 2, 3, "%02x", book->package_sha[i]);
    }
    snprintf(book->cache_path, sizeof(book->cache_path), "%s/%s.txt", directory, hash);
    return true;
}

static bool cache_expected_size(const epb_book_t* book, uint64_t* output) {
    const epb_section_t* paragraphs = section(book, "PARA");
    uint64_t size = book->text_bytes + (uint64_t)paragraphs->count * 2u + book->chapter_count - 1u;
    if (size > 0x7FFFFFFFu) {
        return false;
    }
    *output = size;
    return true;
}

static void cache_marker_path(const epb_book_t* book, const char* source_path, char* output, size_t size) {
    uint32_t path_crc = crc32((const uint8_t*)source_path, strlen(source_path));
    snprintf(output, size, "%s.%08x.ok", book->cache_path, (unsigned)path_crc);
}

static bool restore_cached_chapters(epb_book_t* book) {
    const epb_section_t* paragraphs = section(book, "PARA");
    FILE* cache = fopen(book->cache_path, "rb");
    if (!cache) {
        return false;
    }
    bool ok = true;
    for (uint32_t i = 0; ok && i < book->chapter_count; i++) {
        if (!open_progress(book, EPB_OPEN_PHASE_VERIFY, 0, book->file_size, false)) {
            ok = false;
            break;
        }
        epb_chapter_t* chapter = &book->chapters[i];
        uint8_t record[32];
        if (!read_at(
                book->file, paragraphs->offset + (uint64_t)chapter->first_paragraph * sizeof(record),
                record, sizeof(record)
            )) {
            ok = false;
            break;
        }
        uint64_t offset = u64(record) + (uint64_t)chapter->first_paragraph * 2u + i;
        if (offset > 0xFFFFFFFFu) {
            ok = false;
            break;
        }
        chapter->text_offset = (uint32_t)offset;
        if (chapter->title_paragraph == UINT32_MAX) {
            continue;
        }
        if (!read_at(
                book->file, paragraphs->offset + (uint64_t)chapter->title_paragraph * sizeof(record),
                record, sizeof(record)
            )) {
            ok = false;
            break;
        }
        uint32_t title_bytes = u32(record + 16);
        uint64_t title_offset = u64(record) + (uint64_t)chapter->title_paragraph * 2u + i;
        size_t wanted = title_bytes < sizeof(chapter->title) - 1 ? title_bytes : sizeof(chapter->title) - 1;
        if (title_offset > 0x7FFFFFFFu || fseek(cache, (long)title_offset, SEEK_SET) != 0 ||
            fread(chapter->title, 1, wanted, cache) != wanted) {
            ok = false;
            break;
        }
        size_t title_length = wanted;
        title_finish(chapter->title, &title_length);
    }
    fclose(cache);
    return ok;
}

static bool validated_cache_available(epb_book_t* book, const char* source_path) {
    struct stat source_stat;
    struct stat cache_stat;
    uint64_t expected_cache = 0;
    if (!cache_expected_size(book, &expected_cache) || stat(source_path, &source_stat) != 0 ||
        stat(book->cache_path, &cache_stat) != 0 || (uint64_t)cache_stat.st_size != expected_cache) {
        return false;
    }
    char marker_path[EPB_CACHE_PATH_MAX + 24];
    cache_marker_path(book, source_path, marker_path, sizeof(marker_path));
    FILE* marker = fopen(marker_path, "rb");
    if (!marker) {
        return false;
    }
    uint8_t record[EPB_CACHE_MARKER_SIZE];
    bool read_ok = fread(record, 1, sizeof(record), marker) == sizeof(record) && fgetc(marker) == EOF;
    fclose(marker);
    uint32_t path_crc = crc32((const uint8_t*)source_path, strlen(source_path));
    bool valid = read_ok && memcmp(record, "EPBCOK1\0", 8) == 0 && u32(record + 8) == 1 &&
                 u32(record + 12) == path_crc && u64(record + 16) == book->file_size &&
                 u64(record + 24) == (uint64_t)(int64_t)source_stat.st_mtime &&
                 u64(record + 32) == expected_cache &&
                 memcmp(record + 40, book->package_sha, sizeof(book->package_sha)) == 0 &&
                 u32(record + 72) == crc32(record, 72);
    if (!valid || !restore_cached_chapters(book)) {
        return false;
    }
    ESP_LOGI(TAG, "validated cache hit text=%u", (unsigned)expected_cache);
    return true;
}

static void write_cache_marker(const epb_book_t* book, const char* source_path, uint32_t cache_size) {
    struct stat source_stat;
    if (stat(source_path, &source_stat) != 0) {
        return;
    }
    uint8_t record[EPB_CACHE_MARKER_SIZE] = {0};
    memcpy(record, "EPBCOK1\0", 8);
    put_u32(record + 8, 1);
    put_u32(record + 12, crc32((const uint8_t*)source_path, strlen(source_path)));
    put_u64(record + 16, book->file_size);
    put_u64(record + 24, (uint64_t)(int64_t)source_stat.st_mtime);
    put_u64(record + 32, cache_size);
    memcpy(record + 40, book->package_sha, sizeof(book->package_sha));
    put_u32(record + 72, crc32(record, 72));
    char marker_path[EPB_CACHE_PATH_MAX + 24];
    cache_marker_path(book, source_path, marker_path, sizeof(marker_path));
    storage_txn_t* transaction = storage_txn_begin(marker_path);
    if (!transaction) {
        ESP_LOGW(TAG, "cache marker create failed");
        return;
    }
    if (!storage_txn_write(transaction, record, sizeof(record))) {
        storage_txn_abort(transaction);
        ESP_LOGW(TAG, "cache marker write failed");
        return;
    }
    if (!storage_txn_commit(transaction)) {
        ESP_LOGW(TAG, "cache marker commit failed");
    }
}

static bool stream_load_block(epb_stream_t* stream) {
    if (stream->block_index >= stream->blocks->count) {
        return fail("EPB text block exhausted");
    }
    uint8_t record[48];
    if (!read_at(
            stream->book->file, stream->blocks->offset + (uint64_t)stream->block_index * sizeof(record),
            record, sizeof(record)
        )) {
        return false;
    }
    uint64_t byte_start = u64(record);
    uint64_t scalar_start = u64(record + 8);
    uint64_t data_offset = u64(record + 16);
    uint32_t packed = u32(record + 24);
    uint32_t raw = u32(record + 28);
    uint32_t scalars = u32(record + 32);
    uint32_t expected_crc = u32(record + 36);
    uint16_t codec = u16(record + 40);
    if (byte_start != stream->byte_pos || scalar_start != stream->scalar_pos ||
        data_offset != stream->data_pos || !raw || raw > EPB_BLOCK_SIZE || packed != raw || codec != 0 ||
        u16(record + 42) != 0 || u32(record + 44) != 0 ||
        data_offset > stream->data->length || packed > stream->data->length - data_offset) {
        return fail("invalid EPB RAW block");
    }
    if (!read_at(stream->book->file, stream->data->offset + data_offset, stream->raw, raw)) {
        return false;
    }
    uint32_t actual_scalars = 0;
    if (crc32(stream->raw, raw) != expected_crc || !count_scalars(stream->raw, raw, &actual_scalars) ||
        actual_scalars != scalars) {
        return fail("EPB RAW block checksum/text mismatch");
    }
    stream->raw_pos = 0;
    stream->raw_len = raw;
    stream->data_pos += packed;
    stream->scalar_pos += scalars;
    stream->block_index++;
    return true;
}

static bool write_bytes(storage_txn_t* transaction, const void* data, size_t length, uint32_t* output_size) {
    if (!storage_txn_write(transaction, data, length)) {
        return fail("EPB cache write failed");
    }
    *output_size += (uint32_t)length;
    return true;
}

static void title_finish(char* title, size_t* length) {
    /* Keep complete trailing codepoints; remove only a truncated sequence. */
    if (*length > 0) {
        size_t start = *length - 1;
        while (start > 0 && (((uint8_t)title[start] & 0xC0u) == 0x80u)) {
            start--;
        }
        uint8_t first = (uint8_t)title[start];
        size_t width = first < 0x80u ? 1u : (first < 0xE0u ? 2u : (first < 0xF0u ? 3u : 4u));
        if (*length - start < width) {
            *length = start;
        }
    }
    while (*length > 0 && (title[*length - 1] == '\n' || title[*length - 1] == '\t' || title[*length - 1] == ' ')) {
        (*length)--;
    }
    title[*length] = 0;
}

static bool materialize(epb_book_t* book, uint32_t* cache_size) {
    const epb_section_t* paragraphs = section(book, "PARA");
    const epb_section_t* blocks = section(book, "BTBL");
    const epb_section_t* data = section(book, "TDAT");
    if (!open_progress(book, EPB_OPEN_PHASE_MATERIALIZE, 0, paragraphs->count, true)) {
        return false;
    }
    storage_txn_t* transaction = storage_txn_begin(book->cache_path);
    if (!transaction) {
        return fail("cannot create EPB text cache");
    }
    epb_stream_t stream = {
        .book = book,
        .blocks = blocks,
        .data = data,
        .raw = heap_caps_malloc(EPB_BLOCK_SIZE, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT),
    };
    uint8_t* paragraph_records = heap_caps_malloc(
        EPB_PARAGRAPH_BATCH_SIZE, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT
    );
    if (!stream.raw || !paragraph_records) {
        free(stream.raw);
        free(paragraph_records);
        storage_txn_abort(transaction);
        return fail("EPB materialize allocation failed");
    }
    uint64_t expected_byte = 0;
    uint64_t expected_scalar = 0;
    uint32_t output_size = 0;
    uint32_t chapter_index = 0;
    uint32_t batch_first = 0;
    uint32_t batch_count = 0;
    bool ok = true;
    for (uint32_t paragraph_index = 0; ok && paragraph_index < paragraphs->count; paragraph_index++) {
        if (!open_progress(book, EPB_OPEN_PHASE_MATERIALIZE, paragraph_index, paragraphs->count, false)) {
            ok = false;
            break;
        }
        if (paragraph_index < batch_first || paragraph_index >= batch_first + batch_count) {
            batch_first = paragraph_index;
            uint32_t remaining_records = paragraphs->count - paragraph_index;
            uint32_t capacity = EPB_PARAGRAPH_BATCH_SIZE / 32u;
            batch_count = remaining_records < capacity ? remaining_records : capacity;
            if (!read_at(
                    book->file, paragraphs->offset + (uint64_t)batch_first * 32u, paragraph_records,
                    (size_t)batch_count * 32u
                )) {
                ok = false;
                break;
            }
        }
        const uint8_t* record = paragraph_records + (size_t)(paragraph_index - batch_first) * 32u;
        uint64_t byte_start = u64(record);
        uint64_t scalar_start = u64(record + 8);
        uint32_t byte_length = u32(record + 16);
        uint32_t scalar_length = u32(record + 20);
        uint32_t chapter = u32(record + 24);
        uint16_t kind = u16(record + 28);
        uint16_t flags = u16(record + 30);
        if (byte_start != expected_byte || scalar_start != expected_scalar || !byte_length ||
            byte_length > 1048576 || !scalar_length || scalar_length > byte_length ||
            chapter >= book->chapter_count || kind > 4 || (flags & ~7u) != 0) {
            ok = fail("invalid EPB paragraph table");
            break;
        }
        if (paragraph_index == book->chapters[chapter].first_paragraph) {
            chapter_index = chapter;
            if (chapter > 0 && !write_bytes(transaction, "\f", 1, &output_size)) {
                ok = false;
                break;
            }
            book->chapters[chapter].text_offset = output_size;
        } else if (chapter != chapter_index) {
            ok = fail("EPB paragraph/chapter mismatch");
            break;
        }
        uint32_t remaining = byte_length;
        uint32_t paragraph_scalars = 0;
        size_t title_length = 0;
        bool capture_title = paragraph_index == book->chapters[chapter].title_paragraph;
        while (ok && remaining > 0) {
            if (!open_progress(book, EPB_OPEN_PHASE_MATERIALIZE, paragraph_index, paragraphs->count, false)) {
                ok = false;
                break;
            }
            if (stream.raw_pos == stream.raw_len && !stream_load_block(&stream)) {
                ok = false;
                break;
            }
            uint32_t available = stream.raw_len - stream.raw_pos;
            uint32_t copied = remaining < available ? remaining : available;
            uint32_t chunk_scalars = 0;
            if (!count_scalars(stream.raw + stream.raw_pos, copied, &chunk_scalars) ||
                !write_bytes(transaction, stream.raw + stream.raw_pos, copied, &output_size)) {
                ok = false;
                break;
            }
            if (capture_title && title_length + 1 < sizeof(book->chapters[chapter].title)) {
                size_t room = sizeof(book->chapters[chapter].title) - 1 - title_length;
                size_t take = copied < room ? copied : room;
                memcpy(book->chapters[chapter].title + title_length, stream.raw + stream.raw_pos, take);
                title_length += take;
            }
            paragraph_scalars += chunk_scalars;
            stream.raw_pos += copied;
            stream.byte_pos += copied;
            remaining -= copied;
        }
        if (!ok) {
            break;
        }
        if (paragraph_scalars != scalar_length) {
            ok = false;
            fail("EPB paragraph scalar mismatch");
            break;
        }
        if (capture_title) {
            title_finish(book->chapters[chapter].title, &title_length);
        }
        if (!write_bytes(transaction, "\n\n", 2, &output_size)) {
            ok = false;
            break;
        }
        expected_byte += byte_length;
        expected_scalar += scalar_length;
    }
    if (ok && (expected_byte != book->text_bytes || expected_scalar != book->text_scalars ||
               stream.block_index != blocks->count || stream.raw_pos != stream.raw_len ||
               stream.data_pos != data->length)) {
        ok = fail("EPB text coverage mismatch");
    }
    free(paragraph_records);
    free(stream.raw);
    if (ok) {
        ok = open_progress(book, EPB_OPEN_PHASE_MATERIALIZE, paragraphs->count, paragraphs->count, true);
    }
    if (!ok) {
        storage_txn_abort(transaction);
        return false;
    }
    if (!storage_txn_commit(transaction)) {
        return fail("EPB cache commit failed");
    }
    ESP_LOGI(
        TAG, "validated RAW package chapters=%u paragraphs=%u text=%u cache=%u", (unsigned)book->chapter_count,
        (unsigned)paragraphs->count, (unsigned)book->text_bytes, (unsigned)output_size
    );
    *cache_size = output_size;
    return true;
}

epb_book_t* epb_open_ex(const char* path, epb_progress_fn progress, void* user) {
    snprintf(s_error, sizeof(s_error), "OK");
    epb_book_t* book = calloc(1, sizeof(*book));
    if (!book) {
        fail("EPB book allocation failed");
        return NULL;
    }
    book->progress = progress;
    book->progress_user = user;
    if (!storage_cache_use_acquire()) {
        fail("EPB cache maintenance busy");
        epb_close(book);
        return NULL;
    }
    book->cache_use = true;
    book->file = fopen(path, "rb");
    if (!book->file || fseek(book->file, 0, SEEK_END) != 0) {
        fail("cannot open EPB file");
        epb_close(book);
        return NULL;
    }
    long size = ftell(book->file);
    if (size < (long)EPB_HEADER_SIZE || (uint64_t)size > 0x7FFFFFFFu) {
        fail("unsupported EPB file size");
        epb_close(book);
        return NULL;
    }
    book->file_size = (uint64_t)size;
    if (!open_progress(book, EPB_OPEN_PHASE_VERIFY, 0, book->file_size, true)) {
        epb_close(book);
        return NULL;
    }
    uint32_t cache_size = 0;
    if (!parse_header(book) || !parse_directory(book) || !load_chapters(book) || !set_cache_path(book) ||
        (!validated_cache_available(book, path) &&
         (!verify_package(book) || !materialize(book, &cache_size)))) {
        ESP_LOGE(TAG, "open failed: %s", s_error);
        epb_close(book);
        return NULL;
    }
    if (cache_size > 0) {
        write_cache_marker(book, path, cache_size);
    }
    if (cache_size == 0 && !open_progress(book, EPB_OPEN_PHASE_VERIFY, book->file_size, book->file_size, true)) {
        epb_close(book);
        return NULL;
    }
    fclose(book->file);
    book->file = NULL;
    return book;
}

epb_book_t* epb_open(const char* path) {
    return epb_open_ex(path, NULL, NULL);
}

void epb_close(epb_book_t* book) {
    if (!book) {
        return;
    }
    if (book->file) {
        fclose(book->file);
    }
    free(book->chapters);
    if (book->cache_use) {
        storage_cache_use_release();
    }
    free(book);
}

const char* epb_text_path(const epb_book_t* book) {
    return book ? book->cache_path : NULL;
}

bool epb_package_key(const epb_book_t* book, char* output, size_t output_size) {
    if (!book || !output || output_size < 69) {
        return false;
    }
    memcpy(output, "EPB:", 4);
    for (size_t i = 0; i < sizeof(book->package_sha); i++) {
        snprintf(output + 4 + i * 2, 3, "%02x", book->package_sha[i]);
    }
    return true;
}

uint32_t epb_chapter_count(const epb_book_t* book) {
    return book ? book->chapter_count : 0;
}

bool epb_chapter_get(
    const epb_book_t* book, uint32_t index, uint32_t* text_offset, char* title, size_t title_size
) {
    if (!book || index >= book->chapter_count) {
        return false;
    }
    if (text_offset) {
        *text_offset = book->chapters[index].text_offset;
    }
    if (title && title_size > 0) {
        snprintf(title, title_size, "%s", book->chapters[index].title);
    }
    return true;
}

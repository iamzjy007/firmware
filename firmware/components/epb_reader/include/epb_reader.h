#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct epb_book epb_book_t;

typedef enum {
    EPB_OPEN_PHASE_VERIFY,
    EPB_OPEN_PHASE_MATERIALIZE,
} epb_open_phase_t;

/** Called on the opening task, at phase boundaries and periodically thereafter.
 * Return false to cancel. user belongs to the caller and may hold a generation
 * or cancellation token. The callback must not access the returned book.
 */
typedef bool (*epb_progress_fn)(
    void* user, epb_open_phase_t phase, uint64_t completed, uint64_t total
);

epb_book_t* epb_open_ex(const char* path, epb_progress_fn progress, void* user);
epb_book_t* epb_open(const char* path);
void epb_close(epb_book_t* book);
const char* epb_last_error(void);
const char* epb_text_path(const epb_book_t* book);
bool epb_package_key(const epb_book_t* book, char* output, size_t output_size);
uint32_t epb_chapter_count(const epb_book_t* book);
bool epb_chapter_get(
    const epb_book_t* book, uint32_t index, uint32_t* text_offset, char* title, size_t title_size
);

#ifdef __cplusplus
}
#endif

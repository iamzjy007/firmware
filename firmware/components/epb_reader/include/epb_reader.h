#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct epb_book epb_book_t;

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

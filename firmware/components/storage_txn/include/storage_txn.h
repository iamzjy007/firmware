/**
 * @file storage_txn.h
 * @brief Recoverable same-directory file publication.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct storage_txn storage_txn_t;

/**
 * Recover an interrupted publication for final_path and open a new temporary
 * file. The returned transaction is consumed by commit or abort.
 */
storage_txn_t* storage_txn_begin(const char* final_path);

bool storage_txn_write(storage_txn_t* txn, const void* data, size_t len);
uint32_t storage_txn_bytes_written(const storage_txn_t* txn);

/** Flush, sync, and replace final_path. Always consumes txn. */
bool storage_txn_commit(storage_txn_t* txn);

/** Close, remove the temporary file, and consume txn. */
void storage_txn_abort(storage_txn_t* txn);

/** Restore the last committed file after a reset during publication. */
bool storage_txn_recover_path(const char* final_path);

/** Pin cache use across opening/generating/reading and closing a book.
 * May be nested; false means maintenance currently owns the cache gate. */
bool storage_cache_use_acquire(void);
void storage_cache_use_release(void);

bool storage_txn_maintain(
    const char* mount_path, uint64_t cache_quota_bytes, uint32_t* recovered, uint32_t* evicted
);

#ifdef __cplusplus
}
#endif

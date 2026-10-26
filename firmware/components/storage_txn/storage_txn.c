#include "storage_txn.h"

#include <dirent.h>
#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include <esp_log.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

static const char* TAG = "storage_txn";
static portMUX_TYPE s_txn_lock = portMUX_INITIALIZER_UNLOCKED;
static uint32_t s_active_transactions;
static bool s_publication_maintenance;

static uint32_t s_cache_users;

bool storage_cache_use_acquire(void) {
    taskENTER_CRITICAL(&s_txn_lock);
    bool allowed = !s_publication_maintenance && s_cache_users < UINT32_MAX;
    if (allowed) s_cache_users++;
    taskEXIT_CRITICAL(&s_txn_lock);
    return allowed;
}

void storage_cache_use_release(void) {
    taskENTER_CRITICAL(&s_txn_lock);
    if (s_cache_users > 0) s_cache_users--;
    taskEXIT_CRITICAL(&s_txn_lock);
}

/* A transaction owns the fixed .tmp/.bak names until commit/abort. Reject
 * concurrent writers rather than removing another writer's live temp file. */
static bool transaction_acquire(void) {
    taskENTER_CRITICAL(&s_txn_lock);
    bool allowed = !s_publication_maintenance && s_active_transactions == 0;
    if (allowed) s_active_transactions++;
    taskEXIT_CRITICAL(&s_txn_lock);
    return allowed;
}

static bool recover_path_unlocked(const char* final_path);

static void transaction_release(void) {
    taskENTER_CRITICAL(&s_txn_lock);
    if (s_active_transactions > 0) {
        s_active_transactions--;
    }
    taskEXIT_CRITICAL(&s_txn_lock);
}

enum {
    STORAGE_TXN_PATH_MAX = 512,
};

struct storage_txn {
    FILE* file;
    char final_path[STORAGE_TXN_PATH_MAX];
    char temp_path[STORAGE_TXN_PATH_MAX];
    char backup_path[STORAGE_TXN_PATH_MAX];
    uint32_t written;
    bool failed;
};

static bool path_exists(const char* path) {
    struct stat st;
    return path && stat(path, &st) == 0;
}

static bool has_suffix(const char* path, const char* suffix) {
    size_t path_len = strlen(path);
    size_t suffix_len = strlen(suffix);
    return path_len >= suffix_len && strcmp(path + path_len - suffix_len, suffix) == 0;
}

static void recover_tree(const char* dir_path, int depth, uint32_t* recovered) {
    if (depth > 6) {
        return;
    }
    DIR* dir = opendir(dir_path);
    if (!dir) {
        return;
    }
    struct dirent* entry;
    while ((entry = readdir(dir)) != NULL) {
        if (strcmp(entry->d_name, ".") == 0 || strcmp(entry->d_name, "..") == 0) {
            continue;
        }
        char path[STORAGE_TXN_PATH_MAX];
        int written = snprintf(path, sizeof(path), "%s/%s", dir_path, entry->d_name);
        if (written <= 0 || (size_t)written >= sizeof(path)) {
            continue;
        }
        struct stat st;
        if (stat(path, &st) != 0) {
            continue;
        }
        if (S_ISDIR(st.st_mode)) {
            recover_tree(path, depth + 1, recovered);
            continue;
        }
        const char* suffix = has_suffix(path, ".tmp") ? ".tmp" : (has_suffix(path, ".bak") ? ".bak" : NULL);
        if (!suffix) {
            continue;
        }
        path[strlen(path) - strlen(suffix)] = 0;
        if (recover_path_unlocked(path) && recovered) {
            (*recovered)++;
        }
    }
    closedir(dir);
}

typedef struct {
    uint64_t total;
    uint64_t oldest_size;
    time_t oldest_mtime;
    char oldest_path[STORAGE_TXN_PATH_MAX];
} cache_scan_t;

static void scan_cache(const char* dir_path, int depth, cache_scan_t* scan) {
    if (depth > 6) {
        return;
    }
    DIR* dir = opendir(dir_path);
    if (!dir) {
        return;
    }
    struct dirent* entry;
    while ((entry = readdir(dir)) != NULL) {
        if (strcmp(entry->d_name, ".") == 0 || strcmp(entry->d_name, "..") == 0) {
            continue;
        }
        char path[STORAGE_TXN_PATH_MAX];
        int written = snprintf(path, sizeof(path), "%s/%s", dir_path, entry->d_name);
        if (written <= 0 || (size_t)written >= sizeof(path)) {
            continue;
        }
        struct stat st;
        if (stat(path, &st) != 0) {
            continue;
        }
        if (S_ISDIR(st.st_mode)) {
            scan_cache(path, depth + 1, scan);
        } else if (S_ISREG(st.st_mode) && !has_suffix(path, ".tmp") && !has_suffix(path, ".bak")) {
            scan->total += (uint64_t)st.st_size;
            if (!scan->oldest_path[0] || st.st_mtime < scan->oldest_mtime) {
                scan->oldest_mtime = st.st_mtime;
                scan->oldest_size = (uint64_t)st.st_size;
                snprintf(scan->oldest_path, sizeof(scan->oldest_path), "%s", path);
            }
        }
    }
    closedir(dir);
}

bool storage_txn_maintain(
    const char* mount_path, uint64_t cache_quota_bytes, uint32_t* recovered, uint32_t* evicted
) {
    if (!mount_path || !mount_path[0]) {
        return false;
    }
    uint32_t recovered_count = 0;
    uint32_t evicted_count = 0;
    bool recover_publications = false;
    taskENTER_CRITICAL(&s_txn_lock);
    if (s_active_transactions == 0 && s_cache_users == 0 && !s_publication_maintenance) {
        s_publication_maintenance = true;
        recover_publications = true;
    }
    taskEXIT_CRITICAL(&s_txn_lock);
    if (!recover_publications) {
        if (recovered) *recovered = 0;
        if (evicted) *evicted = 0;
        return true; /* Active users win; next maintenance can retry. */
    }
    if (recover_publications) {
        char publication_root[STORAGE_TXN_PATH_MAX];
        int publication_written = snprintf(publication_root, sizeof(publication_root), "%s/books", mount_path);
        if (publication_written > 0 && (size_t)publication_written < sizeof(publication_root)) {
            recover_tree(publication_root, 0, &recovered_count);
        }
        publication_written = snprintf(publication_root, sizeof(publication_root), "%s/sdr", mount_path);
        if (publication_written > 0 && (size_t)publication_written < sizeof(publication_root)) {
            recover_tree(publication_root, 0, &recovered_count);
        }
    }

    char cache_root[STORAGE_TXN_PATH_MAX];
    int written = snprintf(cache_root, sizeof(cache_root), "%s/.epdiy", mount_path);
    if (written > 0 && (size_t)written < sizeof(cache_root)) {
        /* No reader/transaction can enter while maintenance owns the gate.
         * Recover abandoned cache publications too, so crash leftovers cannot
         * accumulate forever merely because quota eviction excludes .tmp/.bak. */
        recover_tree(cache_root, 0, &recovered_count);
    }
    if (written > 0 && (size_t)written < sizeof(cache_root) && cache_quota_bytes > 0) {
        for (;;) {
            cache_scan_t scan = { .oldest_mtime = (time_t)LLONG_MAX };
            scan_cache(cache_root, 0, &scan);
            if (scan.total <= cache_quota_bytes || !scan.oldest_path[0]) {
                break;
            }
            if (remove(scan.oldest_path) != 0) {
                ESP_LOGW(TAG, "cache eviction failed %s errno=%d", scan.oldest_path, errno);
                break;
            }
            evicted_count++;
        }
    }
    taskENTER_CRITICAL(&s_txn_lock);
    s_publication_maintenance = false;
    taskEXIT_CRITICAL(&s_txn_lock);
    if (recovered) {
        *recovered = recovered_count;
    }
    if (evicted) {
        *evicted = evicted_count;
    }
    ESP_LOGI(
        TAG, "maintenance recovered=%u evicted=%u", (unsigned)recovered_count,
        (unsigned)evicted_count
    );
    return true;
}

static bool make_paths(
    const char* final_path,
    char* temp_path,
    size_t temp_size,
    char* backup_path,
    size_t backup_size
) {
    if (!final_path || !final_path[0]) {
        return false;
    }
    int tn = snprintf(temp_path, temp_size, "%s.tmp", final_path);
    int bn = snprintf(backup_path, backup_size, "%s.bak", final_path);
    return tn > 0 && (size_t)tn < temp_size && bn > 0 && (size_t)bn < backup_size;
}

static bool recover_path_unlocked(const char* final_path) {
    char temp_path[STORAGE_TXN_PATH_MAX];
    char backup_path[STORAGE_TXN_PATH_MAX];
    if (!make_paths(final_path, temp_path, sizeof(temp_path), backup_path, sizeof(backup_path))) {
        return false;
    }

    bool final_exists = path_exists(final_path);
    bool backup_exists = path_exists(backup_path);
    if (!final_exists && backup_exists) {
        if (rename(backup_path, final_path) != 0) {
            ESP_LOGE(TAG, "restore failed %s errno=%d", final_path, errno);
            return false;
        }
        final_exists = true;
        ESP_LOGW(TAG, "restored interrupted publication %s", final_path);
    }

    if (path_exists(temp_path) && remove(temp_path) != 0) {
        ESP_LOGW(TAG, "stale temp remove failed %s errno=%d", temp_path, errno);
    }
    if (final_exists && path_exists(backup_path) && remove(backup_path) != 0) {
        ESP_LOGW(TAG, "stale backup remove failed %s errno=%d", backup_path, errno);
    }
    return true;
}

bool storage_txn_recover_path(const char* final_path) {
    if (!transaction_acquire()) return false;
    bool ok = recover_path_unlocked(final_path);
    transaction_release();
    return ok;
}

storage_txn_t* storage_txn_begin(const char* final_path) {
    storage_txn_t* txn = calloc(1, sizeof(*txn));
    if (!txn) {
        return NULL;
    }
    int n = snprintf(txn->final_path, sizeof(txn->final_path), "%s", final_path ? final_path : "");
    if (!transaction_acquire()) { free(txn); return NULL; }
    if (n <= 0 || (size_t)n >= sizeof(txn->final_path) ||
        !make_paths(
            txn->final_path,
            txn->temp_path,
            sizeof(txn->temp_path),
            txn->backup_path,
            sizeof(txn->backup_path)
        ) ||
        !recover_path_unlocked(txn->final_path)) {
        transaction_release();
        free(txn);
        return NULL;
    }
    txn->file = fopen(txn->temp_path, "wb");
    if (!txn->file) {
        ESP_LOGE(TAG, "open temp failed %s errno=%d", txn->temp_path, errno);
        transaction_release();
        free(txn);
        return NULL;
    }
    return txn;
}

bool storage_txn_write(storage_txn_t* txn, const void* data, size_t len) {
    if (!txn || !txn->file || txn->failed || (!data && len > 0)) {
        return false;
    }
    if (len > UINT32_MAX - txn->written || fwrite(data, 1, len, txn->file) != len) {
        txn->failed = true;
        ESP_LOGE(TAG, "write failed %s errno=%d", txn->temp_path, errno);
        return false;
    }
    txn->written += (uint32_t)len;
    return true;
}

uint32_t storage_txn_bytes_written(const storage_txn_t* txn) {
    return txn ? txn->written : 0;
}

static bool close_synced(storage_txn_t* txn) {
    bool ok = !txn->failed;
    if (ok && fflush(txn->file) != 0) {
        ok = false;
    }
    if (ok && fsync(fileno(txn->file)) != 0) {
        ok = false;
    }
    if (fclose(txn->file) != 0) {
        ok = false;
    }
    txn->file = NULL;
    return ok;
}

bool storage_txn_commit(storage_txn_t* txn) {
    if (!txn) {
        return false;
    }
    bool ok = txn->file && close_synced(txn);
    bool moved_old = false;
    if (ok && path_exists(txn->final_path)) {
        remove(txn->backup_path);
        if (rename(txn->final_path, txn->backup_path) != 0) {
            ESP_LOGE(TAG, "backup failed %s errno=%d", txn->final_path, errno);
            ok = false;
        } else {
            moved_old = true;
        }
    }
    if (ok && rename(txn->temp_path, txn->final_path) != 0) {
        ESP_LOGE(TAG, "publish failed %s errno=%d", txn->final_path, errno);
        ok = false;
    }
    if (ok) {
        FILE* verify = fopen(txn->final_path, "rb");
        if (!verify) {
            ok = false;
        } else {
            fclose(verify);
        }
    }
    if (!ok) {
        remove(txn->temp_path);
        if (moved_old) {
            remove(txn->final_path);
            if (rename(txn->backup_path, txn->final_path) != 0) {
                ESP_LOGE(TAG, "rollback failed %s errno=%d", txn->final_path, errno);
            }
        }
    } else if (moved_old) {
        remove(txn->backup_path);
    }
    free(txn);
    transaction_release();
    return ok;
}

void storage_txn_abort(storage_txn_t* txn) {
    if (!txn) {
        return;
    }
    if (txn->file) {
        fclose(txn->file);
        txn->file = NULL;
    }
    remove(txn->temp_path);
    free(txn);
    transaction_release();
}

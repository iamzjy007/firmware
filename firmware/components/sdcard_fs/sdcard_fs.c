/**
 * @file sdcard_fs.c
 * @brief SDSPI 挂载实现。
 */
#include "sdcard_fs.h"

#include <dirent.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include <driver/gpio.h>
#include <driver/spi_common.h>
#include <esp_log.h>
#include <esp_vfs_fat.h>
#include <sdkconfig.h>
#include <sdmmc_cmd.h>

static const char* TAG = "sdcard_fs";

static sdmmc_card_t* s_card;
static bool s_mounted;
static sdmmc_host_t s_host;

bool sdcard_fs_is_mounted(void) {
    return s_mounted;
}

const char* sdcard_fs_mount_point(void) {
    return CONFIG_SDCARD_MOUNT_POINT;
}

bool sdcard_fs_mount(void) {
    if (s_mounted) {
        return true;
    }

    ESP_LOGI(
        TAG, "mount %s  MISO=%d MOSI=%d CLK=%d CS=%d  freq=%dkHz", CONFIG_SDCARD_MOUNT_POINT,
        CONFIG_SDCARD_PIN_MISO, CONFIG_SDCARD_PIN_MOSI, CONFIG_SDCARD_PIN_CLK, CONFIG_SDCARD_PIN_CS,
        CONFIG_SDCARD_MAX_FREQ_KHZ
    );

    // GPIO0 作 CS：显式上拉，降低启动进下载模式的概率
    if (CONFIG_SDCARD_PIN_CS == 0) {
        gpio_set_pull_mode(GPIO_NUM_0, GPIO_PULLUP_ONLY);
    }

    spi_bus_config_t bus_cfg = {
        .mosi_io_num = CONFIG_SDCARD_PIN_MOSI,
        .miso_io_num = CONFIG_SDCARD_PIN_MISO,
        .sclk_io_num = CONFIG_SDCARD_PIN_CLK,
        .quadwp_io_num = -1,
        .quadhd_io_num = -1,
        .max_transfer_sz = 4000,
    };

    sdspi_device_config_t slot_cfg = SDSPI_DEVICE_CONFIG_DEFAULT();
    slot_cfg.gpio_cs = CONFIG_SDCARD_PIN_CS;

    esp_vfs_fat_sdmmc_mount_config_t mount_cfg = {
#ifdef CONFIG_SDCARD_FORMAT_IF_MOUNT_FAILED
        .format_if_mount_failed = true,
#else
        .format_if_mount_failed = false,
#endif
        .max_files = 8,
        .allocation_unit_size = 16 * 1024,
    };

    /* 先按配置时钟挂载，失败逐级降速：线材/卡片不佳时仍能用 */
    const int freqs[] = { CONFIG_SDCARD_MAX_FREQ_KHZ, 10000, 4000 };
    esp_err_t ret = ESP_FAIL;
    for (size_t i = 0; i < sizeof(freqs) / sizeof(freqs[0]); i++) {
        if (i > 0 && freqs[i] >= freqs[i - 1]) {
            continue;
        }
        s_host = (sdmmc_host_t)SDSPI_HOST_DEFAULT();
        s_host.max_freq_khz = freqs[i];
        slot_cfg.host_id = s_host.slot;

        ret = spi_bus_initialize(s_host.slot, &bus_cfg, SPI_DMA_CH_AUTO);
        if (ret != ESP_OK) {
            ESP_LOGE(TAG, "spi_bus_initialize: %s", esp_err_to_name(ret));
            return false;
        }
        ret = esp_vfs_fat_sdspi_mount(CONFIG_SDCARD_MOUNT_POINT, &s_host, &slot_cfg, &mount_cfg, &s_card);
        if (ret == ESP_OK) {
            if (i > 0) {
                ESP_LOGW(TAG, "mounted at fallback %d kHz", freqs[i]);
            }
            break;
        }
        ESP_LOGW(TAG, "sdspi_mount @%dkHz failed: %s", freqs[i], esp_err_to_name(ret));
        spi_bus_free(s_host.slot);
    }
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "sdspi_mount failed: %s", esp_err_to_name(ret));
        return false;
    }

    s_mounted = true;
    sdmmc_card_print_info(stdout, s_card);
    ESP_LOGI(TAG, "mounted OK at %s", CONFIG_SDCARD_MOUNT_POINT);
    return true;
}

void sdcard_fs_unmount(void) {
    if (!s_mounted) {
        return;
    }
    esp_vfs_fat_sdcard_unmount(CONFIG_SDCARD_MOUNT_POINT, s_card);
    spi_bus_free(s_host.slot);
    s_card = NULL;
    s_mounted = false;
    ESP_LOGI(TAG, "unmounted");
}

int sdcard_fs_list_dir(const char* rel) {
    if (!s_mounted) {
        ESP_LOGE(TAG, "not mounted");
        return -1;
    }

    char path[192];
    if (rel == NULL || rel[0] == '\0') {
        snprintf(path, sizeof(path), "%s", CONFIG_SDCARD_MOUNT_POINT);
    } else if (rel[0] == '/') {
        snprintf(path, sizeof(path), "%s%s", CONFIG_SDCARD_MOUNT_POINT, rel);
    } else {
        snprintf(path, sizeof(path), "%s/%s", CONFIG_SDCARD_MOUNT_POINT, rel);
    }

    DIR* dir = opendir(path);
    if (!dir) {
        ESP_LOGW(TAG, "cannot open %s", path);
        return -1;
    }

    ESP_LOGI(TAG, "---- listing %s ----", path);
    int count = 0;
    struct dirent* ent;
    while ((ent = readdir(dir)) != NULL) {
        char full[512];
        int n = snprintf(full, sizeof(full), "%s/%s", path, ent->d_name);
        struct stat st;
        long size = -1;
        const char* kind = "?";
        if (n > 0 && (size_t)n < sizeof(full) && stat(full, &st) == 0) {
            if (S_ISDIR(st.st_mode)) {
                kind = "DIR ";
                size = 0;
            } else {
                kind = "FILE";
                size = (long)st.st_size;
            }
        }
        ESP_LOGI(TAG, "  %s  %8ld  %s", kind, size, ent->d_name);
        count++;
    }
    closedir(dir);
    ESP_LOGI(TAG, "---- %d entries ----", count);
    return count;
}

int sdcard_fs_scan_books(sdcard_book_t* out, int max_out) {
    if (!s_mounted || !out || max_out <= 0) {
        return -1;
    }

    const char* rels[] = { "books", "Books", NULL };
    char dirpath[192];
    DIR* dir = NULL;
    for (int i = 0; rels[i]; i++) {
        snprintf(dirpath, sizeof(dirpath), "%s/%s", CONFIG_SDCARD_MOUNT_POINT, rels[i]);
        dir = opendir(dirpath);
        if (dir) {
            break;
        }
    }
    if (!dir) {
        ESP_LOGW(TAG, "books/ not found");
        return -1;
    }

    int count = 0;
    struct dirent* ent;
    while ((ent = readdir(dir)) != NULL && count < max_out) {
        if (ent->d_name[0] == '.') {
            continue;
        }
        char full[512];
        snprintf(full, sizeof(full), "%s/%s", dirpath, ent->d_name);
        struct stat st;
        if (stat(full, &st) != 0 || S_ISDIR(st.st_mode)) {
            continue;
        }
        /* 用完整路径判断类型；name 过长时只截断中间展示名，后缀必须保留 */
        size_t namelen = strlen(ent->d_name);
        if (namelen >= sizeof(out[count].name)) {
            /* 保留扩展名：前缀 + "…" + 后缀 */
            const char* dot = strrchr(ent->d_name, '.');
            size_t extlen = (dot && dot != ent->d_name) ? strlen(dot) : 0;
            size_t keep_ext = extlen < 16 ? extlen : 16;
            size_t keep_head = sizeof(out[count].name) - 1 - keep_ext;
            if (keep_head > 3) {
                keep_head -= 3; /* room for "..." */
                memcpy(out[count].name, ent->d_name, keep_head);
                memcpy(out[count].name + keep_head, "...", 3);
                if (keep_ext) {
                    memcpy(out[count].name + keep_head + 3, ent->d_name + namelen - keep_ext, keep_ext);
                }
                out[count].name[keep_head + 3 + keep_ext] = '\0';
            } else {
                strncpy(out[count].name, ent->d_name, sizeof(out[count].name) - 1);
                out[count].name[sizeof(out[count].name) - 1] = '\0';
            }
        } else {
            memcpy(out[count].name, ent->d_name, namelen + 1);
        }
        if (strlen(full) >= sizeof(out[count].path)) {
            ESP_LOGW(TAG, "path too long, skip %s", ent->d_name);
            continue;
        }
        memcpy(out[count].path, full, strlen(full) + 1);
        out[count].size = (uint32_t)st.st_size;
        out[count].mtime = (uint32_t)st.st_mtime;
        ESP_LOGI(
            TAG, "book[%d] %s (%u) mtime=%u", count, out[count].name, (unsigned)out[count].size,
            (unsigned)out[count].mtime
        );
        count++;
    }
    closedir(dir);
    return count;
}

static bool ends_with_ci(const char* name, const char* ext) {
    size_t n = strlen(name), e = strlen(ext);
    if (n < e) {
        return false;
    }
    for (size_t i = 0; i < e; i++) {
        char a = name[n - e + i];
        char b = ext[i];
        if (a >= 'A' && a <= 'Z') {
            a = (char)(a - 'A' + 'a');
        }
        if (b >= 'A' && b <= 'Z') {
            b = (char)(b - 'A' + 'a');
        }
        if (a != b) {
            return false;
        }
    }
    return true;
}

bool sdcard_fs_book_name_ok(const char* name) {
    if (!name || !name[0] || strlen(name) >= SDCARD_NAME_MAX) {
        return false;
    }
    if (name[0] == '.' || strstr(name, "..") || strchr(name, '/') || strchr(name, '\\')) {
        return false;
    }
    return ends_with_ci(name, ".txt") || ends_with_ci(name, ".epub") || ends_with_ci(name, ".epb");
}

bool sdcard_fs_books_dir(char* out, size_t n) {
    if (!s_mounted || !out || n < 8) {
        return false;
    }
    const char* rels[] = {"books", "Books", NULL};
    char dirpath[192];
    for (int i = 0; rels[i]; i++) {
        snprintf(dirpath, sizeof(dirpath), "%s/%s", CONFIG_SDCARD_MOUNT_POINT, rels[i]);
        DIR* dir = opendir(dirpath);
        if (dir) {
            closedir(dir);
            snprintf(out, n, "%s", dirpath);
            return true;
        }
    }
    snprintf(dirpath, sizeof(dirpath), "%s/books", CONFIG_SDCARD_MOUNT_POINT);
    if (mkdir(dirpath, 0775) != 0) {
        struct stat st;
        if (stat(dirpath, &st) != 0 || !S_ISDIR(st.st_mode)) {
            ESP_LOGW(TAG, "mkdir books failed");
            return false;
        }
    }
    snprintf(out, n, "%s", dirpath);
    return true;
}

bool sdcard_fs_book_path(const char* name, char* out, size_t n) {
    if (!sdcard_fs_book_name_ok(name) || !out || n < 16) {
        return false;
    }
    char dir[192];
    if (!sdcard_fs_books_dir(dir, sizeof(dir))) {
        return false;
    }
    snprintf(out, n, "%s/%s", dir, name);
    return true;
}

bool sdcard_fs_delete_book(const char* name) {
    char path[320];
    if (!sdcard_fs_book_path(name, path, sizeof(path))) {
        return false;
    }
    if (unlink(path) != 0) {
        ESP_LOGW(TAG, "unlink fail %s", path);
        return false;
    }
    ESP_LOGI(TAG, "deleted %s", path);
    return true;
}

int sdcard_fs_scan_fonts(sdcard_font_t* out, int max_out) {
    if (!s_mounted || !out || max_out <= 0) {
        return -1;
    }

    const char* rels[] = { "fonts", "Fonts", NULL };
    char dirpath[192];
    DIR* dir = NULL;
    for (int i = 0; rels[i]; i++) {
        snprintf(dirpath, sizeof(dirpath), "%s/%s", CONFIG_SDCARD_MOUNT_POINT, rels[i]);
        dir = opendir(dirpath);
        if (dir) {
            break;
        }
    }
    if (!dir) {
        ESP_LOGW(TAG, "fonts/ not found");
        return -1;
    }

    int count = 0;
    struct dirent* ent;
    while ((ent = readdir(dir)) != NULL && count < max_out) {
        if (ent->d_name[0] == '.') {
            continue;
        }
        if (!ends_with_ci(ent->d_name, ".ttf") && !ends_with_ci(ent->d_name, ".otf") &&
            !ends_with_ci(ent->d_name, ".ttc")) {
            continue;
        }
        char full[512];
        snprintf(full, sizeof(full), "%s/%s", dirpath, ent->d_name);
        struct stat st;
        if (stat(full, &st) != 0 || S_ISDIR(st.st_mode)) {
            continue;
        }
        strncpy(out[count].name, ent->d_name, sizeof(out[count].name) - 1);
        out[count].name[sizeof(out[count].name) - 1] = '\0';
        strncpy(out[count].path, full, sizeof(out[count].path) - 1);
        out[count].path[sizeof(out[count].path) - 1] = '\0';
        out[count].size = (uint32_t)st.st_size;
        ESP_LOGI(TAG, "font[%d] %s (%u)", count, out[count].name, (unsigned)out[count].size);
        count++;
    }
    closedir(dir);
    return count;
}

/**
 * @file saver_jpg.c
 * @brief 屏保图片：ROM 里的 tjpgd 解 JPEG，自带 24/32 位 BMP。按屏幕缩小后居中画成 4 位灰度。
 */
#include "saver_jpg.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>

#include <esp_heap_caps.h>
#include <esp_log.h>
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <rom/tjpgd.h>

#include "epdiy.h"

#define JPG_WORK_SIZE 8192

static const char* TAG = "saver_jpg";

typedef struct {
    FILE* f;
    uint8_t* fb;
    int ox;
    int oy;
    int vw;
    int vh;
} jpg_dev_t;

static void fb_pix(uint8_t* fb, int x, int y, uint8_t color) {
    int w = epd_width();
    int h = epd_height();
    if ((unsigned)x >= (unsigned)w || (unsigned)y >= (unsigned)h) {
        return;
    }
    uint8_t* p = &fb[(size_t)y * (size_t)(w / 2) + (size_t)(x >> 1)];
    if (x & 1) {
        *p = (uint8_t)((*p & 0x0F) | (color & 0xF0));
    } else {
        *p = (uint8_t)((*p & 0xF0) | (color >> 4));
    }
}

static void put_gray(uint8_t* fb, int x, int y, uint8_t r, uint8_t g, uint8_t b) {
    uint8_t y8 = (uint8_t)((r * 38 + g * 75 + b * 15) >> 7);
    if (epd_get_rotation() == EPD_ROT_LANDSCAPE) {
        fb_pix(fb, x, y, y8);
    } else {
        epd_draw_pixel(x, y, y8, fb);
    }
}

static unsigned int jpg_in(JDEC* jd, BYTE* buff, UINT nd) {
    jpg_dev_t* dev = (jpg_dev_t*)jd->device;
    if (buff) {
        return (unsigned int)fread(buff, 1, nd, dev->f);
    }
    return fseek(dev->f, (long)nd, SEEK_CUR) == 0 ? nd : 0;
}

static unsigned int jpg_out(JDEC* jd, void* bitmap, JRECT* rect) {
    jpg_dev_t* dev = (jpg_dev_t*)jd->device;
    uint8_t* p = (uint8_t*)bitmap;
    int rw = (int)rect->right - (int)rect->left + 1;
    int rh = (int)rect->bottom - (int)rect->top + 1;
    for (int row = 0; row < rh; row++) {
        int y = dev->oy + (int)rect->top + row;
        for (int col = 0; col < rw; col++) {
            uint8_t r = *p++;
            uint8_t g = *p++;
            uint8_t b = *p++;
            int x = dev->ox + (int)rect->left + col;
            if ((unsigned)x >= (unsigned)dev->vw || (unsigned)y >= (unsigned)dev->vh) {
                continue;
            }
            put_gray(dev->fb, x, y, r, g, b);
        }
    }
    vTaskDelay(0);
    return 1;
}

static bool show_jpeg(FILE* f, uint8_t* fb, int vw, int vh) {
    static uint8_t* pool;
    if (!pool) {
        pool = (uint8_t*)heap_caps_malloc(JPG_WORK_SIZE, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    }
    if (!pool) {
        return false;
    }
    jpg_dev_t dev = {.f = f, .fb = fb, .vw = vw, .vh = vh};
    JDEC jd;
    JRESULT result = jd_prepare(&jd, jpg_in, pool, JPG_WORK_SIZE, &dev);
    if (result != JDR_OK) {
        ESP_LOGW(TAG, "JPEG prepare failed result=%d", (int)result);
        return false;
    }
    int scale = 0;
    while (scale < 3 && (((int)jd.width >> scale) > vw || ((int)jd.height >> scale) > vh)) {
        scale++;
    }
    int ow = (int)jd.width >> scale;
    int oh = (int)jd.height >> scale;
    dev.ox = (vw - ow) / 2;
    dev.oy = (vh - oh) / 2;
    if (dev.ox < 0) {
        dev.ox = 0;
    }
    if (dev.oy < 0) {
        dev.oy = 0;
    }
    ESP_LOGI(TAG, "JPEG %ux%u scale=1/%d output=%dx%d", jd.width, jd.height, 1 << scale, ow, oh);
    result = jd_decomp(&jd, jpg_out, (BYTE)scale);
    if (result != JDR_OK) {
        ESP_LOGW(TAG, "JPEG decode failed result=%d", (int)result);
        return false;
    }
    return true;
}

static bool show_bmp(FILE* f, uint8_t* fb, int vw, int vh) {
    uint8_t hdr[54];
    if (fread(hdr, 1, 54, f) != 54 || hdr[0] != 'B' || hdr[1] != 'M') {
        return false;
    }
    uint32_t off = (uint32_t)hdr[10] | ((uint32_t)hdr[11] << 8) | ((uint32_t)hdr[12] << 16) |
                   ((uint32_t)hdr[13] << 24);
    int32_t w = (int32_t)((uint32_t)hdr[18] | ((uint32_t)hdr[19] << 8) | ((uint32_t)hdr[20] << 16) |
                          ((uint32_t)hdr[21] << 24));
    int32_t h = (int32_t)((uint32_t)hdr[22] | ((uint32_t)hdr[23] << 8) | ((uint32_t)hdr[24] << 16) |
                          ((uint32_t)hdr[25] << 24));
    uint16_t bits = (uint16_t)(hdr[28] | (hdr[29] << 8));
    uint32_t comp = (uint32_t)hdr[30] | ((uint32_t)hdr[31] << 8) | ((uint32_t)hdr[32] << 16) |
                    ((uint32_t)hdr[33] << 24);
    if (comp != 0 || (bits != 24 && bits != 32) || w <= 0 || w > 16000 || h == 0 || h > 16000 ||
        h < -16000) {
        ESP_LOGW(TAG, "BMP unsupported width=%ld height=%ld bits=%u compression=%lu", (long)w, (long)h,
                 (unsigned)bits, (unsigned long)comp);
        return false;
    }
    int ih = h < 0 ? -h : h;
    int bpp = bits / 8;
    int stride = (w * bpp + 3) & ~3;
    int step_x = (w + vw - 1) / vw;
    int step_y = (ih + vh - 1) / vh;
    if (step_x < 1) {
        step_x = 1;
    }
    if (step_y < 1) {
        step_y = 1;
    }
    int ow = w / step_x;
    int oh = ih / step_y;
    int ox = (vw - ow) / 2;
    int oy = (vh - oh) / 2;
    uint8_t* row = (uint8_t*)heap_caps_malloc((size_t)stride, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!row) {
        return false;
    }
    bool ok = true;
    for (int y = 0; y < oh; y++) {
        int sy = y * step_y;
        int file_row = h > 0 ? (ih - 1 - sy) : sy;
        if (fseek(f, (long)off + (long)file_row * stride, SEEK_SET) != 0 ||
            fread(row, 1, (size_t)stride, f) != (size_t)stride) {
            ok = false;
            break;
        }
        for (int x = 0; x < ow; x++) {
            int sx = x * step_x * bpp;
            put_gray(fb, ox + x, oy + y, row[sx + 2], row[sx + 1], row[sx]);
        }
        if ((y & 15) == 0) {
            vTaskDelay(0);
        }
    }
    free(row);
    return ok;
}

bool saver_show_file(const char* path, uint8_t* fb) {
    if (!path || !fb) {
        return false;
    }
    FILE* f = fopen(path, "rb");
    if (!f) {
        ESP_LOGW(TAG, "open failed path=%s errno=%d", path, errno);
        return false;
    }
    int64_t started = esp_timer_get_time();
    int vw = epd_rotated_display_width();
    int vh = epd_rotated_display_height();
    unsigned char mag[2];
    bool ok = false;
    if (fread(mag, 1, 2, f) == 2) {
        fseek(f, 0, SEEK_SET);
        if (mag[0] == 0xFF && mag[1] == 0xD8) {
            ok = show_jpeg(f, fb, vw, vh);
        } else if (mag[0] == 'B' && mag[1] == 'M') {
            ok = show_bmp(f, fb, vw, vh);
        }
    }
    fclose(f);
    ESP_LOGI(TAG, "load %s %s in %d ms", path, ok ? "ok" : "failed",
             (int)((esp_timer_get_time() - started) / 1000));
    return ok;
}

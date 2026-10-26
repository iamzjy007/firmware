/**
 * @file main.c
 * @brief 卖家 epdiy V7 板 + ED103TC2 点亮 / 波形验证固件。
 *
 * 分阶段跑一遍，每个阶段串口都有 "[STAGE n] ..." 提示，方便对照屏幕现象定位问题：
 *   1. CLEAR      —— 整屏闪白：验证电源、时序、数据线接线
 *   2. GRAYSCALE  —— 16 级灰阶条：验证波形是否匹配（灰阶单调、无跳级）
 *   3. GEOMETRY   —— 边框 / 对角线 / 四角标记 / 文字：验证分辩率、镜像、方向
 *   4. TEXT       —— 大段文字：观察清晰度、残影
 *   5. PARTIAL    —— MODE_DU 局刷进度条：验证局刷（可在 menuconfig 关闭）
 *   6. CHECKER    —— 大棋盘格：观察均匀性、边缘拖影
 *
 * 板级：components/board_seller_v7   屏：components/display_ed103tc2
 */
#include <inttypes.h>
#include <stdio.h>
#include <string.h>

#include <esp_heap_caps.h>
#include <esp_log.h>
#include <esp_sleep.h>
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <sdkconfig.h>

#include "epdiy.h"
#include "epd_highlevel.h"

#include "board_seller_v7.h"
#include "display_ed103tc2.h"

#include "firasans_12.h"
#include "firasans_20.h"

static const char* TAG = "bringup";

static EpdiyHighlevelState hl;
static int g_temperature = 22;

/* ------------------------------------------------------------------ */
/* 工具                                                                 */
/* ------------------------------------------------------------------ */

static void stage_banner(int n, const char* name, const char* expect) {
    ESP_LOGI(TAG, "==================================================");
    ESP_LOGI(TAG, "[STAGE %d] %s", n, name);
    ESP_LOGI(TAG, "  expect: %s", expect);
    ESP_LOGI(TAG, "==================================================");
}

static void check(enum EpdDrawError err, const char* what) {
    if (err != EPD_DRAW_SUCCESS) {
        ESP_LOGE(TAG, "%s failed: 0x%X", what, err);
        if (err & EPD_DRAW_EMPTY_LINE_QUEUE) {
            ESP_LOGE(TAG, "  -> EPD_DRAW_EMPTY_LINE_QUEUE: lower ED103TC2_BUS_SPEED_MHZ in menuconfig");
        }
        if (err & EPD_DRAW_MODE_NOT_FOUND) {
            ESP_LOGE(TAG, "  -> EPD_DRAW_MODE_NOT_FOUND: waveform lacks this mode, try another waveform");
        }
        if (err & EPD_DRAW_NO_PHASES_AVAILABLE) {
            ESP_LOGE(TAG, "  -> EPD_DRAW_NO_PHASES_AVAILABLE: temperature %d C not covered by waveform", g_temperature);
        }
    }
}

static void pause_ms(int ms) {
    if (ms > 0) {
        vTaskDelay(pdMS_TO_TICKS(ms));
    }
}

static void update_full(enum EpdDrawMode mode, const char* what) {
    int64_t t0 = esp_timer_get_time();
    epd_poweron();
    enum EpdDrawError err = epd_hl_update_screen(&hl, mode, g_temperature);
    epd_poweroff();
    int64_t dt = (esp_timer_get_time() - t0) / 1000;
    check(err, what);
    ESP_LOGI(TAG, "%s: mode=0x%X took %" PRId64 " ms", what, mode, dt);
}

static void print_mem(void) {
    ESP_LOGI(
        TAG, "heap: internal free %u KB, PSRAM free %u KB",
        (unsigned)(heap_caps_get_free_size(MALLOC_CAP_INTERNAL) / 1024),
        (unsigned)(heap_caps_get_free_size(MALLOC_CAP_SPIRAM) / 1024)
    );
}

/* ------------------------------------------------------------------ */
/* 各阶段                                                               */
/* ------------------------------------------------------------------ */

static void stage_clear(void) {
    stage_banner(1, "CLEAR", "whole panel flashes black/white a few times, ends fully white");
    epd_poweron();
    epd_clear();
    epd_poweroff();
    epd_hl_set_all_white(&hl);
}

static void stage_grayscale(void) {
    stage_banner(2, "GRAYSCALE", "16 vertical bars, black on the left -> white on the right, evenly stepped");
    uint8_t* fb = epd_hl_get_framebuffer(&hl);
    int w = epd_rotated_display_width();
    int h = epd_rotated_display_height();

    for (int i = 0; i < 16; i++) {
        EpdRect bar = {
            .x = w * i / 16,
            .y = 0,
            .width = w * (i + 1) / 16 - w * i / 16,
            .height = h,
        };
        uint8_t gray = (uint8_t)((i << 4) | i);  // 0x00 .. 0xFF
        epd_fill_rect(bar, gray, fb);
    }

    // 每根条底部写编号，便于比对灰阶是否跳级
    EpdFontProperties props = epd_font_properties_default();
    props.flags = EPD_DRAW_ALIGN_CENTER | EPD_DRAW_BACKGROUND;
    props.fg_color = 0x0;
    props.bg_color = 0xF;
    for (int i = 0; i < 16; i++) {
        char label[4];
        snprintf(label, sizeof(label), "%X", i);
        int cx = w * i / 16 + w / 32;
        int cy = h - 40;
        epd_write_string(&FiraSans_20, label, &cx, &cy, fb, &props);
    }

    update_full(MODE_GC16, "grayscale GC16");
}

static void stage_geometry(void) {
    stage_banner(
        3, "GEOMETRY",
        "1px border touching all edges, two diagonals, 'TL/TR/BL/BR' labels in the correct corners"
    );
    epd_hl_set_all_white(&hl);
    uint8_t* fb = epd_hl_get_framebuffer(&hl);
    int w = epd_rotated_display_width();
    int h = epd_rotated_display_height();

    EpdRect border = { .x = 0, .y = 0, .width = w, .height = h };
    epd_draw_rect(border, 0x0, fb);
    EpdRect border2 = { .x = 10, .y = 10, .width = w - 20, .height = h - 20 };
    epd_draw_rect(border2, 0x0, fb);

    epd_draw_line(0, 0, w - 1, h - 1, 0x0, fb);
    epd_draw_line(w - 1, 0, 0, h - 1, 0x0, fb);

    epd_draw_circle(w / 2, h / 2, 200, 0x0, fb);
    epd_fill_circle(w / 2, h / 2, 20, 0x0, fb);

    EpdFontProperties props = epd_font_properties_default();
    int x;
    int y;

    x = 30;
    y = 60;
    epd_write_string(&FiraSans_20, "TL", &x, &y, fb, &props);
    x = w - 90;
    y = 60;
    epd_write_string(&FiraSans_20, "TR", &x, &y, fb, &props);
    x = 30;
    y = h - 30;
    epd_write_string(&FiraSans_20, "BL", &x, &y, fb, &props);
    x = w - 90;
    y = h - 30;
    epd_write_string(&FiraSans_20, "BR", &x, &y, fb, &props);

    char info[160];
    snprintf(
        info, sizeof(info), "ED103TC2 %dx%d  bus %d-bit @ %d MHz\nrotation=%d  mirrored=%s",
        epd_width(), epd_height(), epd_get_display()->bus_width, epd_get_display()->bus_speed,
        epd_get_rotation(),
        (epd_get_display()->display_type & DISPLAY_TYPE_HORIZONTAL_MIRRORED) ? "yes" : "no"
    );
    props.flags = EPD_DRAW_ALIGN_CENTER;
    x = w / 2;
    y = h / 2 + 260;
    epd_write_string(&FiraSans_20, info, &x, &y, fb, &props);

    update_full(MODE_GC16, "geometry GC16");
    ESP_LOGI(TAG, "  if 'TL' shows at top-right  -> enable ED103TC2_MIRRORED in menuconfig");
    ESP_LOGI(TAG, "  if the image is upside down  -> use epd_set_rotation(EPD_ROT_INVERTED_LANDSCAPE)");
}

static void stage_text(void) {
    stage_banner(4, "TEXT", "paragraph of crisp text, no ghost of the previous stage");
    epd_hl_set_all_white(&hl);
    uint8_t* fb = epd_hl_get_framebuffer(&hl);

    EpdFontProperties props = epd_font_properties_default();
    int x = 60;
    int y = 100;

    char header[128];
    snprintf(
        header, sizeof(header), "epdiy 2.1.3 bring-up  |  waveform: %s  |  VCOM -%d.%02d V  |  T=%d C",
        ed103tc2_waveform_name(), CONFIG_APP_VCOM_MV / 1000, (CONFIG_APP_VCOM_MV % 1000) / 10,
        g_temperature
    );
    epd_write_string(&FiraSans_12, header, &x, &y, fb, &props);

    x = 60;
    y += 60;
    epd_write_string(
        &FiraSans_20,
        "In the beginning God created the heaven and the earth.\n"
        "And the earth was without form, and void; and darkness was upon the face of the deep.\n"
        "And the Spirit of God moved upon the face of the waters.\n"
        "And God said, Let there be light: and there was light.\n\n"
        "ABCDEFGHIJKLMNOPQRSTUVWXYZ abcdefghijklmnopqrstuvwxyz 0123456789\n"
        "The quick brown fox jumps over the lazy dog. 1234567890 !@#$%^&*()",
        &x, &y, fb, &props
    );

    // 灰色小字，观察中间灰阶的文字表现
    props.fg_color = 0x8;
    x = 60;
    y += 80;
    epd_write_string(&FiraSans_12, "gray text (fg=0x8): lorem ipsum dolor sit amet, consectetur adipiscing elit", &x, &y, fb, &props);

    update_full(MODE_GL16, "text GL16");
}

static void draw_progress_bar(int x, int y, int width, int percent, uint8_t* fb) {
    EpdRect border = { .x = x, .y = y, .width = width, .height = 40 };
    epd_fill_rect(border, 0xFF, fb);
    epd_draw_rect(border, 0x0, fb);
    EpdRect bar = { .x = x + 6, .y = y + 6, .width = (width - 12) * percent / 100, .height = 28 };
    epd_fill_rect(bar, 0x0, fb);

    epd_poweron();
    check(epd_hl_update_area(&hl, MODE_DU, g_temperature, border), "partial DU");
    epd_poweroff();
}

static void stage_partial(void) {
#ifdef CONFIG_APP_SKIP_PARTIAL_TEST
    ESP_LOGW(TAG, "[STAGE 5] PARTIAL skipped by config");
#else
    stage_banner(5, "PARTIAL", "a progress bar fills 0 -> 100 percent without flashing the whole screen");
    uint8_t* fb = epd_hl_get_framebuffer(&hl);
    int w = epd_rotated_display_width();
    int h = epd_rotated_display_height();

    int bar_x = w / 2 - 400;
    int bar_y = h - 200;
    for (int p = 0; p <= 100; p += 10) {
        draw_progress_bar(bar_x, bar_y, 800, p, fb);
        vTaskDelay(pdMS_TO_TICKS(150));
    }
#endif
}

static void stage_checker(void) {
    stage_banner(6, "CHECKER", "large black/white checkerboard, uniform, sharp edges");
    epd_hl_set_all_white(&hl);
    uint8_t* fb = epd_hl_get_framebuffer(&hl);
    int w = epd_rotated_display_width();
    int h = epd_rotated_display_height();
    const int cell = 156;  // 1872/12

    for (int cy = 0; cy * cell < h; cy++) {
        for (int cx = 0; cx * cell < w; cx++) {
            if ((cx + cy) & 1) {
                EpdRect r = { .x = cx * cell, .y = cy * cell, .width = cell, .height = cell };
                epd_fill_rect(r, 0x0, fb);
            }
        }
    }
    update_full(MODE_GC16, "checker GC16");
}

/* ------------------------------------------------------------------ */
/* 入口                                                                 */
/* ------------------------------------------------------------------ */

static void bringup_setup(void) {
    ESP_LOGI(TAG, "epdiy bring-up: seller V7 board + ED103TC2");
    print_mem();

    epd_init(&epd_board_seller_v7, &ED103TC2, EPD_LUT_64K);

    // 无软件 VCOM 时只会打印提示，不影响运行
    epd_set_vcom(CONFIG_APP_VCOM_MV);

    hl = epd_hl_init(EPD_BUILTIN_WAVEFORM);
    epd_set_rotation(EPD_ROT_LANDSCAPE);

    g_temperature = (int)epd_ambient_temperature();

    ESP_LOGI(TAG, "display %dx%d, rotated %dx%d", epd_width(), epd_height(),
             epd_rotated_display_width(), epd_rotated_display_height());
    ESP_LOGI(TAG, "waveform: %s", ed103tc2_waveform_name());
    ESP_LOGI(TAG, "VCOM target: -%d.%02d V (%s)", CONFIG_APP_VCOM_MV / 1000,
             (CONFIG_APP_VCOM_MV % 1000) / 10,
             board_seller_v7_tps_present() ? "software via TPS65185" : "hardware potentiometer");
    ESP_LOGI(TAG, "temperature used for waveform lookup: %d C", g_temperature);
    print_mem();
}

static void bringup_run_once(void) {
    stage_clear();
    pause_ms(CONFIG_APP_STAGE_DELAY_MS);

    stage_grayscale();
    pause_ms(CONFIG_APP_STAGE_DELAY_MS);

    stage_geometry();
    pause_ms(CONFIG_APP_STAGE_DELAY_MS);

    stage_text();
    pause_ms(CONFIG_APP_STAGE_DELAY_MS);

    stage_partial();
    pause_ms(CONFIG_APP_STAGE_DELAY_MS);

    stage_checker();
    pause_ms(CONFIG_APP_STAGE_DELAY_MS);

    // 收尾：彻底清白，观察是否残影
    stage_banner(7, "FULLCLEAR", "back to clean white, no ghosting");
    epd_poweron();
    epd_fullclear(&hl, g_temperature);
    epd_poweroff();
}

void app_main(void) {
    bringup_setup();

    while (1) {
        bringup_run_once();

#ifdef CONFIG_APP_LOOP_FOREVER
        ESP_LOGI(TAG, "sequence done, restarting in 10 s ...");
        vTaskDelay(pdMS_TO_TICKS(10000));
#else
        ESP_LOGI(TAG, "sequence done, entering deep sleep");
        epd_deinit();
        esp_deep_sleep_start();
#endif
    }
}

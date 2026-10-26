/**
 * @file book_ui.c
 * @brief 书单 / 字体列表 / TXT 阅读 / 排版设置 / 章节目录。
 *
 * 书单：短按选书打开；长按 SELECT → 系统设置；长按 UP 进入屏保；长按 DOWN 快移（前几秒慢，越按越快）。
 *       底栏右侧为时间与电量（不再显示字体名）。
 * 系统设置：自定义字体、阅读方向、深色模式、Wi-Fi、蓝牙、屏保。长按 SELECT 回书单。
 * 字体：短按选择并加载 TTF；长按 SELECT 返回系统设置。
 * 阅读：短按翻页，SELECT 进入设置；长按 UP/DOWN 调字号；长按 SELECT 回书单。
 * 设置：短按 SELECT 减小当前项；长按 UP 增大当前项；长按 DOWN 快速移动箭头；
 *       短按 UP/DOWN 移动箭头；长按 SELECT 返回正文。
 *
 * TXT 不限大小：文件按需分页装载（txt_source），坐标全部用源文件字节偏移；
 * 目录扫描与全书页表在最低优先级后台任务里完成并缓存到 SD（.epdiy/ttoc、.epdiy/tpg）。
 * EPUB 每章先流式解压成纯文本缓存（.epdiy/ch），再当作 TXT 用同一套窗口机制阅读，
 * 整章从不驻留内存；章内页表由 pg_count_task 优先算当前章。
 * 后台统计不得长时间占用绘制锁：解压/排版在锁外做，按键响应优先。
 */
#include "book_ui.h"

#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>

#include <esp_heap_caps.h>
#include <esp_attr.h>
#include <esp_log.h>
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/idf_additions.h>
#include <freertos/semphr.h>
#include <freertos/task.h>

#include "board_seller_v7.h"
#include "buttons_adc.h"
#include "display_ed103tc2.h"
#include "epb_reader.h"
#include "epub_load.h"
#include "epdiy.h"
#include "epd_highlevel.h"
#include "font_render.h"
#include "job_control.h"
#include "reader_cfg.h"
#include "saver_jpg.h"
#include "sdcard_fs.h"
#include "sdkconfig.h"
#include "sys_radio.h"
#include "sys_status.h"
#include "net_http.h"
#include "txt_layout.h"
#include "txt_source.h"
#include "txt_toc.h"

static const char* TAG = "book_ui";

#define MARGIN_X 40
#define MAX_PAGES 512
/* TXT 全书页表上限：32768 页 × 4B = 128KB PSRAM，约 80MB 小说 */
#define TXT_PAGES_MAX 32768

typedef enum {
    UI_LIST = 0,
    UI_FONTS,
    UI_READ,
    UI_SETUP,
    UI_TOC,
    UI_SYS,
    UI_PROV,
    UI_JUMP,
    UI_SAVER,
    UI_SAVER_SET,
    UI_OPEN,
    UI_PREPARE,
} ui_mode_t;

typedef enum {
    SYS_FONT = 0,
    SYS_ROTATE,
    SYS_DARK,
    SYS_WIFI,
    SYS_BT,
    SYS_PROV,
    SYS_SAVER,
    SYS_ABOUT,
    SYS_COUNT
} sys_item_t;

#define SAVER_DIR_MAX 32
#define SAVER_IMG_MAX 96
#define SAVER_NAME 64

typedef enum {
    JUMP_PAGE = 0,
    JUMP_PCT,
} jump_kind_t;

static EpdiyHighlevelState* s_hl;
static int s_temp;
static ui_mode_t s_mode = UI_LIST;

EXT_RAM_BSS_ATTR static sdcard_book_t s_books[SDCARD_MAX_BOOKS];
static int s_book_count;
static int s_book_sel;

EXT_RAM_BSS_ATTR static sdcard_font_t s_fonts[SDCARD_MAX_FONTS];
static int s_font_count;
static int s_font_sel;

static size_t s_page_stack[MAX_PAGES];
static int s_page_idx;
static size_t s_next_offset;
static char s_status[128];
static bool s_show_font_tip;

static reader_cfg_t s_cfg;
static reader_cfg_t s_global;
static char s_book_name[SDCARD_NAME_MAX];
static bool s_bookmark_dirty;
static int64_t s_bookmark_retry_us;
static bool s_join_wrapped;
static int s_setup_sel;
static int s_sys_sel;
static uint32_t s_prov_seen;
static uint32_t s_radio_request;
static sys_radio_request_t s_radio_request_kind;
static uint32_t s_prov_start_request;
static uint32_t s_prov_stop_request;
static bool s_prov_leaving;
static int64_t s_prov_success_ms;
static uint32_t s_radio_seen;
static TaskHandle_t s_open_task;
EXT_RAM_BSS_ATTR static sdcard_book_t s_open_book;
static epb_book_t* s_open_result;
static bool s_open_done;
static bool s_open_cancel;
static uint32_t s_open_progress;
static uint32_t s_open_phase;
static int s_open_shown_pct = -1;
static int64_t s_open_last_draw;
static char s_open_error[96];
static uint32_t s_prepare_request;
static jump_kind_t s_jump_kind;
static int s_jump_val;
static int s_jump_max;
static txt_chapter_t* s_chaps;
static int s_chaps_cap;                 /* s_chaps 已分配条数容量 */
static int s_chap_count;
static int s_toc_sel;
static epub_book_t* s_epub;
static epb_book_t* s_epb;
static int s_spine_i;
static int s_spine_n;
static uint32_t* s_poff;                /* 当前章页起点，EPUB_PAGES_MAX 项，PSRAM */
static int s_npages;
static int s_pi;
static uint16_t* s_pgcount;
static txt_window_t* s_pg_win;          /* pg_count_task 的排版窗口 */
static uint32_t* s_pg_offs;             /* pg_count_task 记录单章页起点用 */
static volatile bool s_bind_pending;    /* 后台算好了当前章页表，前台下次翻页时绑定 */
static int s_pg_cur_done = -1;          /* 后台已优先处理过的当前章，避免空章反复重试 */

/* TXT：按需分页文档 + 后台索引（目录扫描、全书页表） */
static txt_doc_t s_doc;
static uint32_t* s_tpg;                 /* 全书页起点（源偏移），PSRAM */
static int s_txt_npages;                /* >0 表示页表可用 */
static uint32_t s_tpg_key;              /* 页表对应的排版指纹 */
static TaskHandle_t s_idx_task;
static job_control_t* s_idx_job;        /* id + generation 管理取消和迟到完成 */
static volatile bool s_toc_scanning;
static volatile int s_toc_pct;
static volatile int s_pg_pct;           /* 页表统计进度 0..100，-1 未开始 */
static volatile bool s_fg_pending;      /* 前台按键正在等绘制锁，后台批次应尽快让出 */
static volatile TickType_t s_last_input_tick; /* 最近一次按键，后台用来判断空闲 */
static volatile bool s_pg_busy;         /* pg_count 正在跑，关书时等待 */
static volatile int s_prefetch_spine = -1; /* >=0：请后台优先解压该 spine（换章预取） */
static int s_pg_total;
static int s_pg_next;
static uint32_t s_pg_key;
static volatile uint32_t s_pg_job;
static volatile uint32_t s_pg_request_key;
static job_control_t* s_pg_job_ctrl;
static TaskHandle_t s_pg_task;

static SemaphoreHandle_t s_draw_lock;
static TaskHandle_t s_owner_task;
static TaskHandle_t s_warm_task;
static volatile size_t s_warm_at;
static volatile bool s_warm_on;
static bool s_rail_on;
/** 配网时卸掉 epdiy 渲染器（~100KB INTERNAL LUT），墨水屏保持最后一帧。 */
static bool s_epd_parked;
static char (*s_saver_dirs)[SAVER_NAME];
static char (*s_saver_imgs)[SAVER_NAME];
static int s_saver_dir_n;
static int s_saver_img_n;
static int s_saver_img_i;
static int s_saver_sel;
static int s_saver_min = 60;
static char s_saver_pick[SAVER_NAME];
static esp_timer_handle_t s_saver_timer;
static TaskHandle_t s_saver_task;
static bool s_clean_list_once;

static void draw_list(void);
static void draw_fonts(void);
static void draw_read(void);
static void draw_footer(uint8_t* fb, const char* left, const char* right);
static int setup_line(int index, char* buf, size_t n);
static reader_cfg_t view_cfg(void);
static void draw_setup(void);
static bool in_book(void);
static void draw_toc(void);
static void draw_sys(void);
static void draw_jump(void);
static void enter_sys(void);
static void ensure_reading_font(void);
static void enter_saver(void);
static void leave_saver(void);
static void draw_saver_set(void);
static void saver_idle_timer_start(void);
static void saver_timer_stop(void);
static void schedule_book_pages(void);
static void pg_count_task(void* arg);
static bool finish_open(const char* name, size_t ulen, bool scan_txt_toc);
static void bind_epub_pages(void);
static void bind_epub_pages_lazy(void);
static void txt_idx_task(void* arg);
static void schedule_txt_index(void);
static uint32_t layout_key(void);
static bool pg_job_cancelled(job_handle_t handle, uint32_t key);

typedef struct { job_handle_t handle; uint32_t key; } background_extract_t;
static bool background_extract_cancel(void* user) {
    background_extract_t* job = user;
    return s_fg_pending || (job && pg_job_cancelled(job->handle, job->key));
}

static bool owner_task_ok(const char* api) {
    if (s_owner_task && xTaskGetCurrentTaskHandle() == s_owner_task) {
        return true;
    }
    ESP_LOGE(TAG, "%s rejected from non-owner task", api);
    return false;
}

/* ---- 文档访问统一入口：TXT 与 EPUB 章节缓存都是 txt_doc 按需窗口 ---- */

static bool doc_ready(void) {
    return s_doc.open;
}

static size_t doc_len(void) {
    return (size_t)s_doc.src.size;
}

static size_t doc_begin(void) {
    return (size_t)s_doc.src.body;
}

static size_t doc_draw_page(uint8_t* fb, size_t start) {
    int w = epd_rotated_display_width();
    int h = epd_rotated_display_height();
    reader_cfg_t view = view_cfg();
    return (size_t)txt_doc_draw_page(&s_doc, fb, (uint32_t)start, w, h, &view);
}

static size_t doc_page_before(size_t start) {
    int w = epd_rotated_display_width();
    int h = epd_rotated_display_height();
    reader_cfg_t view = view_cfg();
    return (size_t)txt_doc_page_before(&s_doc, (uint32_t)start, w, h, &view);
}

/** 阅读进度百分比（TXT 扣掉 BOM）。 */
static int doc_pct(size_t pos) {
    size_t b = doc_begin();
    size_t n = doc_len();
    if (n <= b) {
        return 0;
    }
    if (pos <= b) {
        return 0;
    }
    if (pos >= n) {
        return 100;
    }
    return (int)(((uint64_t)(pos - b) * 100u) / (uint64_t)(n - b));
}

/** 页表二分：返回 <= pos 的最大页下标。 */
static int tpg_index(size_t pos) {
    if (!s_tpg || s_txt_npages <= 0) {
        return 0;
    }
    int lo = 0, hi = s_txt_npages - 1;
    while (lo < hi) {
        int mid = (lo + hi + 1) / 2;
        if ((size_t)s_tpg[mid] <= pos) {
            lo = mid;
        } else {
            hi = mid - 1;
        }
    }
    return lo;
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

static bool is_txt(const char* name) {
    return ends_with_ci(name, ".txt");
}

static bool is_epub(const char* name) {
    return ends_with_ci(name, ".epub");
}

static bool is_epb(const char* name) {
    return ends_with_ci(name, ".epb");
}

/** 以完整 path 为准，避免长文件名截断后丢后缀误判类型 */
static bool book_is_txt(const sdcard_book_t* b) {
    return b && (is_txt(b->path) || is_txt(b->name));
}

static bool book_is_epub(const sdcard_book_t* b) {
    return b && (is_epub(b->path) || is_epub(b->name));
}

static bool book_is_epb(const sdcard_book_t* b) {
    return b && (is_epb(b->path) || is_epb(b->name));
}

/** 有效深色：系统全局开则强制深色；全局关时用本书阅读设置。 */
static bool dark_effective(void) {
    return s_global.dark || s_cfg.dark;
}

static void invert_fb(uint8_t* fb) {
    size_t n = (size_t)(epd_width() / 2) * (size_t)epd_height();
    for (size_t i = 0; i < n; i++) {
        fb[i] ^= 0xFF;
    }
}

static void log_internal_heap(const char* tag) {
    ESP_LOGI(
        TAG, "%s internal=%uKB largest=%uKB", tag,
        (unsigned)(heap_caps_get_free_size(MALLOC_CAP_INTERNAL) / 1024),
        (unsigned)(heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL) / 1024)
    );
}

/** 卸 epdiy 渲染器腾出 LUT/队列的连续 INTERNAL，供 BluFi/NimBLE。 */
static void epd_park_for_blufi(void) {
    if (s_epd_parked) {
        return;
    }
    /* MODE_DU 常故意不关高压；配网前必须关掉，否则 PWR_EN 被 hold 住会导致白灯常亮 */
    epd_poweroff();
    s_rail_on = false;
    epd_deinit();
    s_epd_parked = true;
    log_internal_heap("epd parked");
}

/** 配网结束：重新挂上板级驱动与 LUT；hl 帧缓冲在 PSRAM，保持不动。 */
static void epd_unpark_after_blufi(void) {
    if (!s_epd_parked) {
        return;
    }
    epd_init(&epd_board_seller_v7, &ED103TC2, EPD_LUT_1K);
#ifdef CONFIG_APP_VCOM_MV
    epd_set_vcom(CONFIG_APP_VCOM_MV);
#else
    epd_set_vcom(1230);
#endif
    epd_set_rotation((enum EpdRotation)(s_global.rotation & 3));
    s_temp = (int)epd_ambient_temperature();
    s_epd_parked = false;
    s_rail_on = false;
    log_internal_heap("epd unparked");
}

static void epd_full(enum EpdDrawMode mode) {
    if (s_epd_parked) {
        ESP_LOGW(TAG, "skip refresh: epd parked");
        return;
    }
    if (dark_effective()) {
        invert_fb(epd_hl_get_framebuffer(s_hl));
    }
    if (!s_rail_on) {
        epd_poweron();
        s_rail_on = true;
    }
    epd_hl_update_screen(s_hl, mode, s_temp);
    /*
     * 全屏菜单刷完立刻关高压。原先 MODE_DU 故意留电会让 PWR_EN 白灯常亮
     *（退出配网/系统设置后尤其明显）。局刷阅读走 epd_area，不受影响。
     */
    epd_poweroff();
    s_rail_on = false;
    board_seller_v7_force_poweroff();
}

/** 清残影：只做一轮黑白清屏，再用指定波形恢复当前帧，避免 GC16 条纹波形留下残影。 */
static void epd_full_clean(enum EpdDrawMode redraw_mode) {
    if (s_epd_parked) {
        ESP_LOGW(TAG, "skip clean: epd parked");
        return;
    }
    if (dark_effective()) {
        invert_fb(epd_hl_get_framebuffer(s_hl));
    }
    if (!s_rail_on) {
        epd_poweron();
        s_rail_on = true;
    }
    /* 一轮黑白闪就够清 DU 残影；默认 epd_clear 是三轮，整次要 5 秒多 */
    epd_clear_area_cycles(epd_full_screen(), 1, 12);
    /* 屏幕已全白，让 highlevel 的“上一帧”与之一致，否则差分会漏掉本来就是白的区域 */
    size_t fb_len = (size_t)(epd_width() / 2) * (size_t)epd_height();
    memset(s_hl->back_fb, 0xFF, fb_len);
    ESP_LOGI(
        TAG, "clean: one black-white cycle, %s redraw",
        redraw_mode == MODE_GL16 ? "GL16" : "DU"
    );
    epd_hl_update_screen(s_hl, redraw_mode, s_temp);
    epd_poweroff();
    s_rail_on = false;
}

static int s_pages_since_full;
static bool s_force_full;

static void warm_task(void* arg) {
    (void)arg;
    for (;;) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        if (!s_warm_on || !s_draw_lock) {
            continue;
        }
        if (xSemaphoreTake(s_draw_lock, pdMS_TO_TICKS(30)) != pdTRUE) {
            xTaskNotifyGive(s_warm_task);
            vTaskDelay(pdMS_TO_TICKS(20));
            continue;
        }
        size_t off = s_warm_at;
        if (s_warm_on && s_mode == UI_READ && s_epub && off == (size_t)-1) {
            /* 预解压下一章正文缓存，用户翻到章末时可瞬间换章 */
            int want = s_prefetch_spine;
            if (want < 0) {
                want = s_spine_i + 1;
            }
            if (want >= 0 && want < s_spine_n && !s_fg_pending) {
                char path[224];
                uint32_t n = 0;
                int64_t t0 = esp_timer_get_time();
                bool ok = epub_spine_file_ex(s_epub, want, path, sizeof(path), &n,
                                            background_extract_cancel, NULL);
                ESP_LOGI(
                    TAG, "prefetch spine %d %s %u bytes %d ms", want + 1, ok ? "ok" : "skip",
                    (unsigned)n, (int)((esp_timer_get_time() - t0) / 1000)
                );
            }
            if (s_prefetch_spine == want) {
                s_prefetch_spine = -1;
            }
        } else if (s_warm_on && !s_fg_pending && s_mode == UI_READ && doc_ready() && off < doc_len()) {
            int64_t t0 = esp_timer_get_time();
            /* 预排下一页：热字宽缓存；TXT 还顺带把下一窗口预取进来（readahead） */
            doc_draw_page(NULL, off);
            ESP_LOGI(TAG, "warm next %d ms", (int)((esp_timer_get_time() - t0) / 1000));
        }
        s_warm_on = false;
        xSemaphoreGive(s_draw_lock);
    }
}

static void request_warm(size_t off) {
    if (!s_warm_task) {
        s_warm_on = false;
        return;
    }
    if (s_epub && doc_ready() && off >= doc_len()) {
        /* 已到章末：预取下一章，而不是预排不存在的页 */
        if (s_spine_i + 1 < s_spine_n) {
            s_prefetch_spine = s_spine_i + 1;
            s_warm_at = (size_t)-1;
            s_warm_on = true;
            xTaskNotifyGive(s_warm_task);
        } else {
            s_warm_on = false;
        }
        return;
    }
    if (!doc_ready() || off >= doc_len()) {
        s_warm_on = false;
        return;
    }
    s_warm_at = off;
    s_warm_on = true;
    xTaskNotifyGive(s_warm_task);
}

/** 阅读中靠近章末时，提前解压邻章，换章按键不再干等 ZIP。 */
static void maybe_prefetch_next_chapter(void) {
    if (!s_epub || s_spine_i + 1 >= s_spine_n || !s_warm_task) {
        return;
    }
    bool near_end = false;
    if (s_npages > 0) {
        near_end = (s_pi + 2 >= s_npages);
    } else if (doc_ready() && doc_len() > 0) {
        size_t remain = doc_len() - s_page_stack[s_page_idx];
        near_end = (remain < 8 * 1024) || (s_next_offset >= doc_len());
    }
    if (!near_end) {
        return;
    }
    s_prefetch_spine = s_spine_i + 1;
    s_warm_at = (size_t)-1;
    s_warm_on = true;
    xTaskNotifyGive(s_warm_task);
}

static void clear_fb(void) {
    epd_hl_set_all_white(s_hl);
}

static bool in_book(void) {
    return s_mode == UI_READ || s_mode == UI_SETUP || s_mode == UI_TOC || s_mode == UI_JUMP;
}

static reader_cfg_t view_cfg(void) {
    reader_cfg_t view = s_cfg;
    int natural = font_render_line_height();
    int footer_need = natural + 20;
    if (view.margin_b < footer_need) {
        view.margin_b = footer_need;
    }
    return view;
}

static void persist_book(void) {
    if (!doc_ready() || !s_book_name[0]) {
        return;
    }
    s_cfg.font_px = font_render_get_px();
    if (s_epub) {
        reader_cfg_set_epub_position(&s_cfg, (uint32_t)s_spine_i, (uint32_t)s_page_stack[s_page_idx]);
    } else {
        reader_cfg_set_text_position(&s_cfg, s_epb ? READER_BOOKMARK_EPB : READER_BOOKMARK_TXT,
                                     (uint32_t)s_page_stack[s_page_idx]);
    }
    s_bookmark_dirty = !reader_cfg_save_book(s_book_name, &s_cfg);
    s_bookmark_retry_us = esp_timer_get_time() + 1000000;
}

/** 让后台索引任务退出当前书。调用方持有 s_draw_lock，任务取锁用超时轮询，不会死锁。 */
static void stop_txt_index(void) {
    job_handle_t handle;
    if (!s_idx_job || !job_control_current(s_idx_job, &handle)) {
        return;
    }
    job_control_cancel(s_idx_job, handle);
    if (!job_control_wait_terminal(s_idx_job, handle, 3000)) {
        ESP_LOGW(TAG, "index cancellation slow; waiting before releasing document");
        /* Memory safety wins over UI latency: never free a live document view. */
        job_control_wait_terminal(s_idx_job, handle, UINT32_MAX);
    }
}

/** 取消 EPUB 页表后台任务并等待其离开临界区（解压/排版在锁外，不能只清 job）。 */
static void stop_pg_count(void) {
    job_handle_t handle;
    bool active = s_pg_job_ctrl && job_control_current(s_pg_job_ctrl, &handle);
    s_pg_request_key = 0;
    s_pg_job = 0;
    if (active) {
        job_control_cancel(s_pg_job_ctrl, handle);
    }
    epub_cancel_extract(); /* 打断可能长达数秒的 ZIP 解压，避免关书超时后 UAF */
    /* 关书时调用方往往已持有绘制锁；必须先放开，否则后台无法退出 → 死锁 */
    bool held =
        (s_draw_lock != NULL && xSemaphoreGetMutexHolder(s_draw_lock) == xTaskGetCurrentTaskHandle());
    if (held) {
        xSemaphoreGive(s_draw_lock);
    }
    if (active && !job_control_wait_terminal(s_pg_job_ctrl, handle, 20000)) {
        ESP_LOGW(TAG, "EPUB page job cancellation slow; waiting before releasing book");
        job_control_wait_terminal(s_pg_job_ctrl, handle, UINT32_MAX);
    }
    if (held) {
        xSemaphoreTake(s_draw_lock, portMAX_DELAY);
    }
}

static void log_mem(const char* where) {
    ESP_LOGI(
        TAG, "mem %s internal=%uKB psram=%uKB largest_psram=%uKB", where,
        (unsigned)(heap_caps_get_free_size(MALLOC_CAP_INTERNAL) / 1024),
        (unsigned)(heap_caps_get_free_size(MALLOC_CAP_SPIRAM) / 1024),
        (unsigned)(heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM) / 1024)
    );
}

/**
 * 开新书前尽量回到「刚进书单」水位：丢掉可再生缓冲，保留字体文件与帧缓冲。
 * 约可收回字形缓存 1MB+、目录表 ~270KB、页表等，减轻大 EPUB 叠峰导致的内存不足。
 */
static void prepare_memory_for_open(void) {
    font_render_purge_cache();
    free(s_chaps);
    s_chaps = NULL;
    s_chaps_cap = 0;
    s_chap_count = 0;
    free(s_poff);
    s_poff = NULL;
    free(s_tpg);
    s_tpg = NULL;
    s_txt_npages = 0;
    free(s_pg_offs);
    s_pg_offs = NULL;
    free(s_pgcount);
    s_pgcount = NULL;
    s_saver_img_n = 0;
    log_mem("prepared for open");
}

static bool ensure_chaps_cap(int need) {
    if (need < 1) {
        need = 1;
    }
    if (need > EPUB_TOC_MAX) {
        need = EPUB_TOC_MAX;
    }
    if (s_chaps && s_chaps_cap >= need) {
        return true;
    }
    txt_chapter_t* p = (txt_chapter_t*)heap_caps_calloc(
        (size_t)need, sizeof(txt_chapter_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT
    );
    if (!p) {
        return false;
    }
    if (s_chaps) {
        int copy = s_chap_count < need ? s_chap_count : need;
        if (copy > 0) {
            memcpy(p, s_chaps, (size_t)copy * sizeof(txt_chapter_t));
        }
        free(s_chaps);
    }
    s_chaps = p;
    s_chaps_cap = need;
    return true;
}

static bool ensure_poff(void) {
    if (s_poff) {
        return true;
    }
    s_poff = (uint32_t*)heap_caps_calloc(
        EPUB_PAGES_MAX, sizeof(uint32_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT
    );
    return s_poff != NULL;
}

static void close_book(void) {
    stop_txt_index();
    stop_pg_count();
    /* Cache writers may reject another transaction. Stop them before the
     * final bookmark save, rather than silently losing the last page. */
    persist_book();
    if (s_bookmark_dirty) ESP_LOGW(TAG, "final bookmark save failed");
    txt_doc_close(&s_doc);
    s_page_idx = 0;
    s_next_offset = 0;
    s_chap_count = 0;
    s_toc_sel = 0;
    s_spine_i = 0;
    s_spine_n = 0;
    s_npages = 0;
    s_txt_npages = 0;
    s_tpg_key = 0;
    s_toc_scanning = false;
    s_toc_pct = 0;
    s_pg_pct = -1;
    s_pg_job = 0;
    s_pg_request_key = 0;
    s_pg_total = 0;
    s_pg_next = 0;
    s_pg_key = 0;
    s_prefetch_spine = -1;
    free(s_pgcount);
    s_pgcount = NULL;
    s_bind_pending = false;
    s_pg_cur_done = -1;
    /* pg_count_task 只在持锁时碰这两个缓冲，这里持锁，可安全回收 */
    txt_window_destroy(s_pg_win);
    s_pg_win = NULL;
    free(s_pg_offs);
    s_pg_offs = NULL;
    free(s_tpg);
    s_tpg = NULL;
    s_txt_npages = 0;
    if (s_epub) {
        epub_release_zip(s_epub); /* 先丢中央目录，再整本释放 */
        epub_close(s_epub);
        s_epub = NULL;
    }
    if (s_epb) {
        epb_close(s_epb);
        s_epb = NULL;
    }
    if (s_book_name[0]) {
        s_book_name[0] = 0;
        font_render_set_px(s_global.font_px);
        s_cfg = s_global;
        s_cfg.offset = 0;
    }
    /* 关书即回收可再生内存，书单态逼近开机水位（字体/帧缓冲保留） */
    prepare_memory_for_open();
}

/**
 * TXT：不再整文件读进内存。打开只探测编码 + 装载一个窗口，
 * 目录与页表交给后台任务（有 SD 缓存则秒开）。
 */
static bool open_txt(const sdcard_book_t* book) {
    if (!sys_radio_suspend()) {
        snprintf(s_status, sizeof(s_status), "网络任务正在结束，请稍后重试");
        return false;
    }
    close_book(); /* 内含 prepare_memory_for_open */
    /* 开书前归还 BluFi 场景预留，保证大书解压水位 */
    sys_radio_blufi_hold_release();
    ensure_reading_font();
    if (!ensure_chaps_cap(64)) {
        snprintf(s_status, sizeof(s_status), "内存不足");
        return false;
    }
    int64_t t0 = esp_timer_get_time();
    if (!txt_doc_open(&s_doc, book->path)) {
        snprintf(s_status, sizeof(s_status), "无法打开文件或内存不足");
        return false;
    }
    if (s_doc.src.size <= s_doc.src.body) {
        txt_doc_close(&s_doc);
        snprintf(s_status, sizeof(s_status), "文件为空");
        return false;
    }
    if (!finish_open(book->name, s_doc.src.size, false)) {
        txt_doc_close(&s_doc);
        return false;
    }
    s_join_wrapped = s_doc.src.join_wrapped;

    /* 书签是源偏移；旧版本存的是转换后偏移，可能落在字符中间，对齐一下 */
    uint32_t pos = (uint32_t)s_page_stack[0];
    if (pos < s_doc.src.body || pos >= s_doc.src.size) {
        pos = s_doc.src.body;
    } else {
        pos = txt_doc_align(&s_doc, pos);
    }
    s_page_stack[0] = pos;
    s_page_idx = 0;

    /* 目录：有缓存直接用，否则后台扫描 */
    int n = 0;
    int cached_count = txt_toc_cache_count(&s_doc.src);
    bool cache_room = cached_count >= 0 && ensure_chaps_cap(cached_count);
    if (cache_room && txt_toc_cache_load(&s_doc.src, s_chaps, s_chaps_cap, &n)) {
        s_chap_count = n;
        s_toc_scanning = false;
    } else {
        s_chap_count = 0;
        s_toc_scanning = true;
        s_toc_pct = 0;
    }
    s_txt_npages = 0;
    s_pg_pct = -1;
    schedule_txt_index();
    ESP_LOGI(
        TAG, "txt open %d ms enc=%s join=%d", (int)((esp_timer_get_time() - t0) / 1000),
        txt_source_enc_name(s_doc.src.enc), (int)s_join_wrapped
    );
    return true;
}

static bool finish_open(const char* name, size_t ulen, bool scan_txt_toc) {
    (void)scan_txt_toc;
    snprintf(s_book_name, sizeof(s_book_name), "%s", name);
    if (!reader_cfg_load_book(s_book_name, &s_cfg)) {
        s_cfg = s_global;
        s_cfg.offset = 0;
    }
    font_render_set_px(s_cfg.font_px);
    s_cfg.font_px = font_render_get_px();
    s_join_wrapped = s_doc.open ? s_doc.src.join_wrapped : false;
    s_toc_sel = 0;
    if ((size_t)s_cfg.offset >= ulen) {
        s_cfg.offset = 0;
    }
    s_page_stack[0] = s_cfg.offset;
    s_page_idx = 0;
    snprintf(s_status, sizeof(s_status), "%s", name);
    ESP_LOGI(
        TAG, "opened %s bytes=%u join=%d chaps=%d off=%u", name, (unsigned)ulen,
        (int)s_join_wrapped, s_chap_count, (unsigned)s_cfg.offset
    );
    return true;
}

/**
 * EPUB 换章：章节纯文本缓存文件直接作为 txt_doc 打开，
 * 不再把整章读进 PSRAM；页表有缓存就用，没有交给后台算。
 * dir>0 且 index 已越界时返回 false（书末），不会错误夹回当前章。
 */
static bool load_epub_at(int index, int dir) {
    if (!s_epub || s_spine_n <= 0) {
        return false;
    }
    int step = dir < 0 ? -1 : 1;
    if (dir >= 0 && index >= s_spine_n) {
        return false;
    }
    if (dir < 0 && index < 0) {
        return false;
    }
    if (index < 0) {
        index = 0;
    }
    if (index >= s_spine_n) {
        index = s_spine_n - 1;
    }
    for (int i = index; i >= 0 && i < s_spine_n; i += step) {
        char path[224];
        uint32_t n = 0;
        if (!epub_spine_file(s_epub, i, path, sizeof(path), &n) || n == 0) {
            continue;
        }
        txt_doc_close(&s_doc);
        if (!txt_doc_open_as(&s_doc, path, TXT_ENC_UTF8, false)) {
            ESP_LOGE(TAG, "chapter %d doc open failed", i + 1);
            return false;
        }
        s_spine_i = i;
        s_join_wrapped = false;
        s_page_idx = 0;
        s_page_stack[0] = 0;
        s_npages = 0;
        s_pi = 0;
        s_pg_cur_done = -1;
        s_bind_pending = false;
        bind_epub_pages_lazy();
        return true;
    }
    return false;
}

/**
 * 用户翻页换章：立刻取消后台扫章，优先解压目标方向正文。
 */
static bool advance_epub_chapter(int dir) {
    if (!s_epub || s_spine_n <= 0) {
        return false;
    }
    int start = s_spine_i + (dir < 0 ? -1 : 1);
    stop_pg_count();
    s_pg_cur_done = -1;
    if (dir > 0) {
        s_prefetch_spine = start;
    }
    int64_t t0 = esp_timer_get_time();
    bool ok = load_epub_at(start, dir);
    ESP_LOGI(
        TAG, "advance chapter dir=%d -> %d %s %d ms", dir, s_spine_i + 1, ok ? "ok" : "fail",
        (int)((esp_timer_get_time() - t0) / 1000)
    );
    if (ok) {
        schedule_book_pages();
    }
    return ok;
}

static bool open_epub(const sdcard_book_t* book) {
    if (!sys_radio_suspend()) {
        snprintf(s_status, sizeof(s_status), "网络任务正在结束，请稍后重试");
        return false;
    }
    close_book(); /* 内含 prepare_memory_for_open */
    /* 开书前归还 BluFi 场景预留，保证大书解压水位 */
    sys_radio_blufi_hold_release();
    ensure_reading_font();
    log_mem("before epub_open");
    snprintf(s_status, sizeof(s_status), "正在解析 EPUB…");
    draw_list();
    ESP_LOGI(TAG, "epub open path=%s size=%u", book->path, (unsigned)book->size);
    s_epub = epub_open(book->path);
    if (!s_epub) {
        const char* err = epub_last_error();
        ESP_LOGE(TAG, "epub open failed: %s", err && err[0] ? err : "(empty)");
        log_mem("epub_open failed");
        snprintf(s_status, sizeof(s_status), "EPUB失败:%s", err && err[0] ? err : "未知");
        return false;
    }
    s_spine_n = epub_spine_count(s_epub);
    int total = epub_toc_count(s_epub);
    int ntoc = 0;
    if (total > 0) {
        if (!ensure_chaps_cap(total)) {
            snprintf(s_status, sizeof(s_status), "内存不足");
            epub_close(s_epub);
            s_epub = NULL;
            return false;
        }
        for (int i = 0; i < total && ntoc < s_chaps_cap; i++) {
            if (epub_toc_get(s_epub, i, &s_chaps[ntoc].offset, s_chaps[ntoc].title, sizeof(s_chaps[ntoc].title))) {
                ntoc++;
            }
        }
    }
    s_chap_count = ntoc;
    /* 目录已拷到 s_chaps，释放 epub 内重复 toc，换书时少占一块大 PSRAM */
    epub_release_toc(s_epub);
    if (!ensure_poff()) {
        snprintf(s_status, sizeof(s_status), "内存不足");
        epub_close(s_epub);
        s_epub = NULL;
        return false;
    }
    reader_cfg_t saved = s_global;
    reader_cfg_load_book(book->name, &saved);
    uint32_t saved_spine = 0, pos = 0;
    reader_cfg_get_epub_position(&saved, &saved_spine, &pos);
    int spine = (int)saved_spine;
    if (spine < 0 || spine >= s_spine_n) {
        spine = 0;
        pos = 0;
    }
    if (!load_epub_at(spine, +1) && !load_epub_at(spine, -1)) {
        unsigned kb = (unsigned)(heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL) / 1024);
        if (kb < 40) {
            snprintf(s_status, sizeof(s_status), "EPUB失败:内存不足%uK", kb);
        } else {
            snprintf(s_status, sizeof(s_status), "EPUB失败:没有正文");
        }
        epub_close(s_epub);
        s_epub = NULL;
        return false;
    }
    /* 首章解压后关掉 ZIP，阅读间隙不长期占着中央目录；翻章再 ensure_zip */
    epub_release_zip(s_epub);
    log_mem("after first chapter");
    if (pos >= doc_len()) {
        pos = 0;
    }
    bool ok = finish_open(book->name, doc_len(), false);
    if (!ok) {
        return false;
    }
    s_page_stack[0] = pos;
    s_cfg.offset = pos;
    bind_epub_pages_lazy();
    schedule_book_pages();
    return true;
}

/* Only the worker touches the unfinished package; only the owner attaches it. */
static bool open_progress(void* user, epb_open_phase_t phase, uint64_t done, uint64_t total) {
    (void)user;
    __atomic_store_n(&s_open_phase, (uint32_t)phase, __ATOMIC_RELAXED);
    __atomic_store_n(&s_open_progress, total ? (uint32_t)(done * 100u / total) : 0,
                     __ATOMIC_RELAXED);
    return !__atomic_load_n(&s_open_cancel, __ATOMIC_ACQUIRE);
}

static void package_open_task(void* unused) {
    (void)unused;
    for (;;) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        epb_book_t* result = epb_open_ex(s_open_book.path, open_progress, NULL);
        snprintf(s_open_error, sizeof(s_open_error), "%s", result ? "" : epb_last_error());
        s_open_result = result;
        __atomic_store_n(&s_open_done, true, __ATOMIC_RELEASE);
    }
}

static bool start_epb_open(const sdcard_book_t* book) {
    if (!sys_radio_suspend()) {
        snprintf(s_status, sizeof(s_status), "网络任务正在结束，请稍后重试");
        return false;
    }
    close_book();
    sys_radio_blufi_hold_release();
    ensure_reading_font();
    if (!s_open_task && xTaskCreateWithCaps(package_open_task, "epb_open", 24 * 1024,
            NULL, 2, &s_open_task, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS) {
        snprintf(s_status, sizeof(s_status), "EPB失败:任务内存不足");
        return false;
    }
    s_open_book = *book;
    s_open_result = NULL;
    __atomic_store_n(&s_open_done, false, __ATOMIC_RELAXED);
    __atomic_store_n(&s_open_cancel, false, __ATOMIC_RELEASE);
    __atomic_store_n(&s_open_progress, 0, __ATOMIC_RELAXED);
    __atomic_store_n(&s_open_phase, EPB_OPEN_PHASE_VERIFY, __ATOMIC_RELAXED);
    s_open_shown_pct = -1;
    s_open_last_draw = esp_timer_get_time();
    snprintf(s_status, sizeof(s_status), "正在校验 EPB，长按SELECT取消");
    s_mode = UI_OPEN;
    saver_timer_stop();
    draw_list();
    xTaskNotifyGive(s_open_task);
    return true;
}

static bool attach_epb(const sdcard_book_t* book) {
    uint32_t chapters = epb_chapter_count(s_epb);
    if (!ensure_chaps_cap((int)chapters)) {
        snprintf(s_status, sizeof(s_status), "EPB失败:目录内存不足");
        epb_close(s_epb);
        s_epb = NULL;
        return false;
    }
    s_chap_count = 0;
    for (uint32_t i = 0; i < chapters && i < (uint32_t)s_chaps_cap; i++) {
        if (epb_chapter_get(
                s_epb, i, &s_chaps[s_chap_count].offset, s_chaps[s_chap_count].title,
                sizeof(s_chaps[s_chap_count].title)
            )) {
            s_chap_count++;
        }
    }
    if (!txt_doc_open_as(&s_doc, epb_text_path(s_epb), TXT_ENC_UTF8, false) ||
        s_doc.src.size <= s_doc.src.body) {
        snprintf(s_status, sizeof(s_status), "EPB失败:正文缓存不可用");
        txt_doc_close(&s_doc);
        epb_close(s_epb);
        s_epb = NULL;
        return false;
    }
    if (!finish_open(book->name, s_doc.src.size, false)) {
        txt_doc_close(&s_doc);
        epb_close(s_epb);
        s_epb = NULL;
        return false;
    }
    char package_key[72];
    if (!epb_package_key(s_epb, package_key, sizeof(package_key))) {
        snprintf(s_status, sizeof(s_status), "EPB失败:包身份不可用");
        txt_doc_close(&s_doc);
        epb_close(s_epb);
        s_epb = NULL;
        return false;
    }
    s_cfg = s_global;
    s_cfg.offset = 0;
    reader_cfg_load_book(package_key, &s_cfg);
    reader_cfg_sanitize(&s_cfg);
    font_render_set_px(s_cfg.font_px);
    s_cfg.font_px = font_render_get_px();
    snprintf(s_book_name, sizeof(s_book_name), "%s", package_key);
    snprintf(s_status, sizeof(s_status), "%.*s", (int)sizeof(s_status) - 1, book->name);
    uint32_t position = s_cfg.offset;
    if (position < s_doc.src.body || position >= s_doc.src.size) {
        position = s_doc.src.body;
    } else {
        position = txt_doc_align(&s_doc, position);
    }
    s_page_stack[0] = position;
    s_page_idx = 0;
    s_join_wrapped = false;
    s_toc_scanning = false;
    s_pg_pct = -1;
    schedule_txt_index();
    ESP_LOGI(TAG, "epb opened chapters=%u cache=%s", (unsigned)chapters, epb_text_path(s_epb));
    return true;
}

static int menu_lh(void) {
    return font_render_line_height() + 6;
}

static int menu_header_y(void) {
    return 12;
}

/* 标题占一整行字高，下面再空一截，避免和第一行叠在一起。 */
static int menu_content_y(void) {
    return menu_header_y() + font_render_line_height() + 16;
}

static int menu_footer_y(void) {
    int y = epd_rotated_display_height() - font_render_line_height() - 12;
    int content = menu_content_y();
    if (y < content) {
        y = content;
    }
    return y;
}

/* 标题与底栏之间能放下的行数（不再人为封顶，书单/字体列表可滚到底栏上方）。 */
static int row_cap(void) {
    int lh = menu_lh();
    if (lh < 1) {
        lh = 1;
    }
    int vis = (menu_footer_y() - menu_content_y()) / lh;
    if (vis < 1) {
        vis = 1;
    }
    return vis;
}

static void list_top(int count, int sel, int vis, int* top_out) {
    if (vis > count) {
        vis = count;
    }
    int top = sel - vis / 2;
    if (top < 0) {
        top = 0;
    }
    if (count > vis && top > count - vis) {
        top = count - vis;
    }
    if (top < 0) {
        top = 0;
    }
    *top_out = top;
}

/* 左边距里画实心箭头。 */
static void clear_mark(uint8_t* fb, int y) {
    EpdRect r = { .x = 0, .y = y, .width = MARGIN_X, .height = menu_lh() };
    epd_fill_rect(r, 0xFF, fb);
}

static void draw_mark(uint8_t* fb, int y) {
    int h = menu_lh();
    int ch = (h * 2) / 3;
    if (ch < 22) {
        ch = 22;
    }
    if (ch > h - 4) {
        ch = h - 4;
    }
    int top = y + (h - ch) / 2;
    epd_fill_triangle(8, top, 8, top + ch - 1, 30, top + ch / 2, 0x00, fb);
}

static void epd_area(EpdRect area) {
    if (s_epd_parked || area.width < 1 || area.height < 1) {
        return;
    }
    if (!s_rail_on) {
        epd_poweron();
        s_rail_on = true;
    }
    epd_hl_update_area(s_hl, MODE_DU, s_temp, area);
    /* 菜单局刷后也关高压；阅读页保留供电以利翻页（翻页结束路径另关） */
    if (s_mode != UI_READ) {
        epd_poweroff();
        s_rail_on = false;
        board_seller_v7_force_poweroff();
    }
}

/* 只改左边箭头。窗口滚动时返回 false，调用方再整页重画。 */
static bool move_arrow(int old_i, int new_i, int count, bool windowed) {
    if (old_i == new_i || count <= 0) {
        return true;
    }
    /* 深色页已经反色，局部重画会和周围对不上，改整页刷新。 */
    if (dark_effective()) {
        return false;
    }
    int old_top = 0;
    int new_top = 0;
    if (windowed) {
        int vis = row_cap();
        list_top(count, old_i, vis, &old_top);
        list_top(count, new_i, vis, &new_top);
        if (old_top != new_top) {
            return false;
        }
    }
    int lh = menu_lh();
    int origin = menu_content_y();
    int y0 = origin + (old_i - new_top) * lh;
    int y1 = origin + (new_i - new_top) * lh;
    int limit = menu_footer_y() - font_render_line_height();
    if (y0 < origin || y1 < origin || y0 > limit || y1 > limit) {
        return false;
    }
    uint8_t* fb = epd_hl_get_framebuffer(s_hl);
    clear_mark(fb, y0);
    clear_mark(fb, y1);
    draw_mark(fb, y1);
    int top = y0 < y1 ? y0 : y1;
    int bot = (y0 > y1 ? y0 : y1) + lh;
    /* 刷新前帧缓冲会水平镜像，窄裁剪框对不上箭头像素，必须按整行宽度送。 */
    EpdRect area = {
        .x = 0, .y = top, .width = epd_rotated_display_width(), .height = bot - top
    };
    epd_area(area);
    return true;
}

static void refresh_setup_row(void) {
    if (dark_effective() || s_setup_sel == READER_ITEM_DARK) {
        draw_setup();
        return;
    }
    uint8_t* fb = epd_hl_get_framebuffer(s_hl);
    int top = 0;
    list_top(READER_ITEM_COUNT, s_setup_sel, row_cap(), &top);
    int y = menu_content_y() + (s_setup_sel - top) * menu_lh();
    int w = epd_rotated_display_width();
    int gh = font_render_line_height();
    EpdRect row = { .x = MARGIN_X, .y = y, .width = w - 2 * MARGIN_X, .height = menu_lh() };
    epd_fill_rect(row, 0xFF, fb);
    char line[160];
    setup_line(s_setup_sel, line, sizeof(line));
    font_render_draw_line(fb, MARGIN_X, y, w - MARGIN_X, line, 0x00);

    int fy = menu_footer_y();
    EpdRect foot = { .x = 0, .y = fy, .width = w, .height = gh + 8 };
    epd_fill_rect(foot, 0xFF, fb);
    draw_footer(fb, "短按SELECT减小 长按UP增大 长按DOWN快移 长按SELECT返回", s_status);

    int y0 = y < fy ? y : fy;
    int y1 = y + menu_lh();
    int f1 = fy + foot.height;
    if (f1 > y1) {
        y1 = f1;
    }
    EpdRect area = { .x = 0, .y = y0, .width = w, .height = y1 - y0 };
    epd_area(area);
}

static void draw_footer(uint8_t* fb, const char* left, const char* right) {
    int w = epd_rotated_display_width();
    int y = menu_footer_y();
    font_render_draw_line(fb, MARGIN_X, y, w / 2, left, 0x00);
    if (right) {
        int rw = (int)strlen(right) * (font_render_get_px() / 2);
        font_render_draw_line(fb, w - MARGIN_X - rw, y, w - MARGIN_X, right, 0x00);
    }
}

static void draw_font_banner(uint8_t* fb) {
    int w = epd_rotated_display_width();
    char tip[96];
    snprintf(
        tip, sizeof(tip), "字号 %d px | %s", font_render_get_px(), font_render_name()
    );
    int lh = font_render_line_height();
    EpdRect r = { .x = 40, .y = 16, .width = w - 80, .height = lh + 20 };
    epd_fill_rect(r, 0xFF, fb);
    epd_draw_rect(r, 0x00, fb);
    font_render_draw_line(fb, r.x + 16, r.y + 10, r.x + r.width - 8, tip, 0x00);
}

static uint32_t layout_key(void) {
    reader_cfg_t v = view_cfg();
    uint32_t h = 2166136261u;
    /* 末项为断行算法版本：改换行规则时递增，使页表缓存失效 */
    uint32_t vals[12] = {
        (uint32_t)v.font_px, (uint32_t)v.line_pct, (uint32_t)v.margin_h, (uint32_t)v.margin_t,
        (uint32_t)v.margin_b, (uint32_t)v.align,   (uint32_t)v.indent_em, (uint32_t)v.word_pct,
        (uint32_t)v.flow,    (uint32_t)epd_rotated_display_width(), (uint32_t)epd_rotated_display_height(),
        2u,
    };
    for (int i = 0; i < 12; i++) {
        h ^= vals[i];
        h *= 16777619u;
    }
    return h;
}

static void apply_epub_pages(int n) {
    size_t cur = s_page_stack[s_page_idx];
    int pick = 0;
    for (int i = 0; i < n; i++) {
        if (s_poff[i] <= cur) {
            pick = i;
        }
    }
    s_npages = n;
    s_pi = pick;
    s_page_stack[0] = s_poff[pick];
    s_page_idx = 0;
}

/** 缓存优先；没有就现算本章页表（大章要几秒，只在用户明确要求页码时用）。 */
static void bind_epub_pages(void) {
    s_npages = 0;
    s_pi = 0;
    if (!s_epub || !s_doc.open || !s_poff) {
        return;
    }
    uint32_t key = layout_key();
    uint32_t tlen = (uint32_t)doc_len();
    int n = 0;
    if (!epub_load_pages(s_epub, s_spine_i, key, tlen, s_poff, EPUB_PAGES_MAX, &n)) {
        size_t off = 0;
        s_poff[0] = 0;
        n = 1;
        while (n < EPUB_PAGES_MAX && off < tlen) {
            size_t next = doc_draw_page(NULL, off);
            if (next <= off || next >= tlen) {
                break;
            }
            s_poff[n++] = (uint32_t)next;
            off = next;
        }
        epub_save_pages(s_epub, s_spine_i, key, tlen, s_poff, n);
    }
    apply_epub_pages(n);
}

/** 只用缓存；没有就先按顺序翻页，让 pg_count_task 优先把本章算出来再绑定。 */
static void bind_epub_pages_lazy(void) {
    s_npages = 0;
    s_pi = 0;
    s_bind_pending = false;
    if (!s_epub || !s_doc.open || !s_poff) {
        return;
    }
    int n = 0;
    if (epub_load_pages(s_epub, s_spine_i, layout_key(), (uint32_t)doc_len(), s_poff, EPUB_PAGES_MAX, &n)) {
        apply_epub_pages(n);
        return;
    }
    schedule_book_pages();
}

/** 后台把本章页表算好后，前台在下一次翻页前绑定。 */
static void bind_epub_pages_if_ready(void) {
    if (!s_epub || !s_bind_pending) {
        return;
    }
    s_bind_pending = false;
    if (s_npages > 0) {
        return;
    }
    int n = 0;
    if (epub_load_pages(s_epub, s_spine_i, layout_key(), (uint32_t)doc_len(), s_poff, EPUB_PAGES_MAX, &n)) {
        apply_epub_pages(n);
    }
}

/** 排版参数变化后：TXT 页表按指纹失效并重新后台统计。 */
static void invalidate_txt_pages(void) {
    if (s_epub || !s_doc.open) {
        return;
    }
    if (s_txt_npages > 0 && s_tpg_key == layout_key()) {
        return;
    }
    s_txt_npages = 0;
    s_pg_pct = -1;
    schedule_txt_index();
}

static void reflow_keep_offset(void) {
    if (!doc_ready()) {
        return;
    }
    size_t cur = s_page_stack[s_page_idx];
    s_page_stack[0] = cur;
    s_page_idx = 0;
    if (s_epub) {
        bind_epub_pages();
    } else {
        invalidate_txt_pages();
    }
}

static void apply_font_change(int delta_steps) {
    int px = font_render_bump_px(delta_steps);
    s_cfg.font_px = px;
    snprintf(s_status, sizeof(s_status), "字号 %d", px);
    s_show_font_tip = true;
    if (in_book()) {
        reflow_keep_offset();
        persist_book();
        schedule_book_pages();
        if (s_mode == UI_SETUP) {
            draw_setup();
        } else if (s_mode == UI_TOC) {
            draw_toc();
        } else {
            draw_read();
        }
    } else {
        s_global.font_px = px;
        s_cfg = s_global;
        reader_cfg_save_global(&s_global);
        if (s_mode == UI_FONTS) {
            draw_fonts();
        } else {
            draw_list();
        }
    }
    s_show_font_tip = false;
}

/** 文件大小 → 可读单位（K/M/G，保留一位小数；不足 1K 显示 B）。 */
static void format_book_size(uint32_t bytes, char* buf, size_t n) {
    if (bytes < 1024u) {
        snprintf(buf, n, "%uB", (unsigned)bytes);
    } else if (bytes < 1024u * 1024u) {
        unsigned tenths = (unsigned)((bytes * 10ull + 512u) / 1024u);
        snprintf(buf, n, "%u.%uK", tenths / 10u, tenths % 10u);
    } else if (bytes < 1024u * 1024u * 1024u) {
        unsigned tenths = (unsigned)((bytes * 10ull + 512u * 1024u) / (1024u * 1024u));
        snprintf(buf, n, "%u.%uM", tenths / 10u, tenths % 10u);
    } else {
        unsigned tenths =
            (unsigned)((bytes * 10ull + 512ull * 1024u * 1024u) / (1024ull * 1024u * 1024u));
        snprintf(buf, n, "%u.%uG", tenths / 10u, tenths % 10u);
    }
}

/** 修改时间 → MM-DD；无效则 "--"。 */
static void format_book_date(uint32_t mtime, char* buf, size_t n) {
    if (mtime == 0 || n < 6) {
        if (n > 0) {
            snprintf(buf, n, "--");
        }
        return;
    }
    time_t t = (time_t)mtime;
    struct tm tm;
    if (localtime_r(&t, &tm) == NULL) {
        snprintf(buf, n, "--");
        return;
    }
    int mon = tm.tm_mon + 1;
    int day = tm.tm_mday;
    if (mon < 1 || mon > 12 || day < 1 || day > 31) {
        snprintf(buf, n, "--");
        return;
    }
    snprintf(buf, n, "%02d-%02d", mon, day);
}

static void draw_list(void) {
    if (net_http_books_dirty()) {
        net_http_clear_books_dirty();
        s_book_count = sdcard_fs_scan_books(s_books, SDCARD_MAX_BOOKS);
        if (s_book_count < 0) {
            s_book_count = 0;
        }
        if (s_book_sel >= s_book_count) {
            s_book_sel = 0;
        }
    }
    clear_fb();
    uint8_t* fb = epd_hl_get_framebuffer(s_hl);
    int w = epd_rotated_display_width();

    char title[96];
    if (s_book_count > 0) {
        snprintf(title, sizeof(title), "书籍列表 /books  (共%d本)", s_book_count);
    } else {
        snprintf(title, sizeof(title), "书籍列表 /books");
    }
    font_render_draw_line(fb, MARGIN_X, menu_header_y(), w - MARGIN_X, title, 0x00);

    /* 窗口滚动：选中项超出可见区时整体上移，避免被底栏挡住 */
    int vis = row_cap();
    int top = 0;
    list_top(s_book_count, s_book_sel, vis, &top);
    int y = menu_content_y();
    int lh = menu_lh();
    int last = top + vis;
    if (last > s_book_count) {
        last = s_book_count;
    }
    for (int i = top; i < last; i++) {
        char sz[16];
        char dt[16];
        format_book_size(s_books[i].size, sz, sizeof(sz));
        format_book_date(s_books[i].mtime, dt, sizeof(dt));
        /* 右侧固定「大小 + 日期」，书名截断，避免顶到页脚 */
        char line[160];
        snprintf(line, sizeof(line), "%d. %.80s  %s  %s", i + 1, s_books[i].name, sz, dt);
        font_render_draw_line(fb, MARGIN_X, y, w - MARGIN_X, line, 0x00);
        if (i == s_book_sel) {
            draw_mark(fb, y);
        }
        y += lh;
    }

    char clock_bat[32];
    sys_status_format(clock_bat, sizeof(clock_bat));
    char left_buf[96];
    const char* left;
    if (s_status[0] != 0) {
        left = s_status;
    } else if (net_http_running()) {
        snprintf(left_buf, sizeof(left_buf), "传书 http://%s/  长按SELECT设置", sys_radio_wifi_text());
        left = left_buf;
    } else {
        left = "短按打开 长按UP屏保 长按SELECT设置";
    }
    draw_footer(fb, left, clock_bat);
    if (s_show_font_tip) {
        draw_font_banner(fb);
    }
    if (s_clean_list_once) {
        s_clean_list_once = false;
        epd_full_clean(MODE_DU);
    } else {
        epd_full(MODE_DU);
    }
    saver_idle_timer_start();
}

static void draw_fonts(void) {
    clear_fb();
    uint8_t* fb = epd_hl_get_framebuffer(s_hl);
    int w = epd_rotated_display_width();

    font_render_draw_line(fb, MARGIN_X, menu_header_y(), w - MARGIN_X, "字体列表 /fonts", 0x00);

    int y = menu_content_y();
    int lh = menu_lh();
    if (s_font_count <= 0) {
        font_render_draw_line(
            fb, MARGIN_X, y, w - MARGIN_X, "未找到 fonts/ 下的 ttf/otf，请拷贝到 SD", 0x00
        );
    } else {
        int vis = row_cap();
        int top = 0;
        list_top(s_font_count, s_font_sel, vis, &top);
        int last = top + vis;
        if (last > s_font_count) {
            last = s_font_count;
        }
        for (int i = top; i < last; i++) {
            char line[160];
            snprintf(line, sizeof(line), "%d. %.120s", i + 1, s_fonts[i].name);
            font_render_draw_line(fb, MARGIN_X, y, w - MARGIN_X, line, 0x00);
            if (i == s_font_sel) {
                draw_mark(fb, y);
            }
            y += lh;
        }
    }

    draw_footer(fb, "短按选用 长按SELECT返回系统设置", s_status);
    if (s_show_font_tip) {
        draw_font_banner(fb);
    }
    epd_full(MODE_DU);
}

static void draw_option_rows(
    uint8_t* fb, int count, int sel, int (*line_of)(int index, char* buf, size_t n)
) {
    int w = epd_rotated_display_width();
    int vis = row_cap();
    int top = 0;
    list_top(count, sel, vis, &top);
    int y = menu_content_y();
    int lh = menu_lh();
    int last = top + vis;
    if (last > count) {
        last = count;
    }
    for (int i = top; i < last; i++) {
        char line[200];
        line_of(i, line, sizeof(line));
        font_render_draw_line(fb, MARGIN_X, y, w - MARGIN_X, line, 0x00);
        if (i == sel) {
            draw_mark(fb, y);
        }
        y += lh;
    }
}

static void reading_pos(int* page, int* pages, int* pct) {
    *page = 1;
    *pages = (s_epub && s_pg_total > 0) ? s_pg_total : ((s_epub && s_npages > 0) ? s_npages : 0);
    *pct = 0;
    if (s_epub && s_pgcount && s_pg_total > 0) {
        int cur = 1;
        for (int i = 0; i < s_spine_i && i < s_spine_n; i++) {
            cur += s_pgcount[i];
        }
        cur += s_pi;
        if (cur < 1) {
            cur = 1;
        }
        if (cur > s_pg_total) {
            cur = s_pg_total;
        }
        *page = cur;
    } else if (s_epub && s_npages > 0) {
        *page = s_pi + 1;
    }
    if (s_epub && s_spine_n > 0 && doc_len() > 0) {
        double frac = (double)s_page_stack[s_page_idx] / (double)doc_len();
        if (frac > 1.0) {
            frac = 1.0;
        }
        *pct = (int)((s_spine_i + frac) * 100.0 / (double)s_spine_n + 0.5);
    } else if (!s_epub && s_doc.open) {
        *pct = doc_pct(s_page_stack[s_page_idx]);
        if (s_txt_npages > 0) {
            *pages = s_txt_npages;
            *page = tpg_index(s_page_stack[s_page_idx]) + 1;
        }
    }
    if (*pct < 0) {
        *pct = 0;
    }
    if (*pct > 100) {
        *pct = 100;
    }
}

static int setup_line(int index, char* buf, size_t n) {
    if (index == READER_ITEM_PAGE || index == READER_ITEM_PCT) {
        int page = 1, pages = 0, pct = 0;
        reading_pos(&page, &pages, &pct);
        if (index == READER_ITEM_PAGE && pages > 0) {
            snprintf(buf, n, "页码跳转  %d/%d", page, pages);
        } else if (index == READER_ITEM_PAGE && !s_epub && s_doc.open && s_pg_pct >= 0) {
            snprintf(buf, n, "页码跳转  统计中 %d%%", s_pg_pct);
        } else if (index == READER_ITEM_PAGE) {
            snprintf(buf, n, "页码跳转  进入");
        } else {
            snprintf(buf, n, "进度跳转  %d%%", pct);
        }
        return 0;
    }
    char value[40];
    reader_cfg_format_value(&s_cfg, index, value, sizeof(value));
    if (index == READER_ITEM_DARK && s_global.dark) {
        snprintf(buf, n, "%s  %s（全局开）", reader_cfg_item_name(index), value);
    } else {
        snprintf(buf, n, "%s  %s", reader_cfg_item_name(index), value);
    }
    return 0;
}

static int toc_line(int index, char* buf, size_t n) {
    snprintf(
        buf, n, "%d. %s", index + 1, s_chaps[index].title
    );
    return 0;
}

static void draw_read(void) {
    clear_fb();
    uint8_t* fb = epd_hl_get_framebuffer(s_hl);
    size_t start = s_page_stack[s_page_idx];
    int64_t t0 = esp_timer_get_time();
    s_next_offset = doc_draw_page(fb, start);
    int64_t t1 = esp_timer_get_time();

    int pct = doc_pct(start);
    char right[64];
    if (s_next_offset >= doc_len()) {
        pct = 100;
    }
    if (s_epub && s_npages > 0) {
        snprintf(right, sizeof(right), "%d/%d章 %d/%d页", s_spine_i + 1, s_spine_n, s_pi + 1, s_npages);
    } else if (s_epub && s_spine_n > 0) {
        snprintf(right, sizeof(right), "%d/%d %d%%", s_spine_i + 1, s_spine_n, pct);
    } else if (s_txt_npages > 0) {
        snprintf(right, sizeof(right), "%d/%d页 %d%%", tpg_index(start) + 1, s_txt_npages, pct);
    } else {
        snprintf(right, sizeof(right), "%d%%", pct);
    }
    draw_footer(fb, "翻页 SELECT设置 长按SELECT返回", right);
    if (s_show_font_tip) {
        draw_font_banner(fb);
    }
    bool clean = s_force_full;
    s_force_full = false;
    if (s_cfg.full_every > 0 && ++s_pages_since_full >= s_cfg.full_every) {
        clean = true;
    }
    if (clean) {
        s_pages_since_full = 0;
        epd_full_clean(MODE_DU);
    } else {
        epd_full(MODE_DU);
    }
    int64_t t2 = esp_timer_get_time();
    ESP_LOGI(
        TAG, "page start=%u next=%u layout=%08x font=%d layout_ms=%d refresh_ms=%d",
        (unsigned)start, (unsigned)s_next_offset, (unsigned)layout_key(), font_render_get_px(),
        (int)((t1 - t0) / 1000), (int)((t2 - t1) / 1000)
    );
    request_warm(s_next_offset);
    maybe_prefetch_next_chapter();
}

static void draw_setup(void) {
    clear_fb();
    uint8_t* fb = epd_hl_get_framebuffer(s_hl);
    int w = epd_rotated_display_width();
    font_render_draw_line(fb, MARGIN_X, menu_header_y(), w - MARGIN_X, "阅读设置", 0x00);
    draw_option_rows(fb, READER_ITEM_COUNT, s_setup_sel, setup_line);
    draw_footer(fb, "短按SELECT减小 长按UP增大 长按DOWN快移 长按SELECT返回", s_status);
    if (s_show_font_tip) {
        draw_font_banner(fb);
    }
    epd_full(MODE_DU);
}

static void draw_toc(void) {
    clear_fb();
    uint8_t* fb = epd_hl_get_framebuffer(s_hl);
    int w = epd_rotated_display_width();
    char title[48];
    if (s_toc_scanning) {
        snprintf(title, sizeof(title), "章节目录（扫描中 %d%%）", s_toc_pct);
    } else {
        snprintf(title, sizeof(title), "章节目录");
    }
    font_render_draw_line(fb, MARGIN_X, menu_header_y(), w - MARGIN_X, title, 0x00);
    if (s_chap_count <= 0) {
        font_render_draw_line(
            fb, MARGIN_X, menu_content_y(), w - MARGIN_X,
            s_toc_scanning ? "正在后台扫描章节，稍后再进来看" : "未识别到「第…章/集」或 Chapter", 0x00
        );
    } else {
        draw_option_rows(fb, s_chap_count, s_toc_sel, toc_line);
    }
    char right[32];
    snprintf(right, sizeof(right), "%d", s_chap_count);
    draw_footer(fb, "上下选择 短按跳转 长按返回", right);
    epd_full(MODE_DU);
}

static int sys_line(int index, char* buf, size_t n) {
    if (index == SYS_FONT) {
        snprintf(buf, n, "自定义字体  %s", font_render_name());
    } else if (index == SYS_ROTATE) {
        snprintf(buf, n, "阅读方向  %s", reader_cfg_rotation_name(s_global.rotation));
    } else if (index == SYS_DARK) {
        snprintf(buf, n, "深色模式  %s（全局）", s_global.dark ? "开" : "关");
    } else if (index == SYS_WIFI) {
        snprintf(buf, n, "Wi-Fi  %s", sys_radio_wifi_text());
    } else if (index == SYS_BT) {
        snprintf(buf, n, "蓝牙  %s", sys_radio_bt_text());
    } else if (index == SYS_PROV) {
        snprintf(buf, n, "蓝牙配网  %s", sys_radio_prov_active() ? "进行中" : "开始");
    } else if (index == SYS_SAVER) {
        char dir[SAVER_NAME];
        char iv[16];
        int minutes = 60;
        sys_radio_saver_get(dir, sizeof(dir), &minutes);
        if (minutes >= 60 && minutes % 60 == 0) {
            snprintf(iv, sizeof(iv), "%d小时", minutes / 60);
        } else {
            snprintf(iv, sizeof(iv), "%d分钟", minutes);
        }
        if (dir[0]) {
            snprintf(buf, n, "屏保  %s  %s", dir, iv);
        } else {
            snprintf(buf, n, "屏保  未选  %s", iv);
        }
    } else {
        char st[32];
        sys_status_format(st, sizeof(st));
        snprintf(buf, n, "关于  %s", st);
    }
    return 0;
}

static void draw_sys(void) {
    clear_fb();
    uint8_t* fb = epd_hl_get_framebuffer(s_hl);
    int w = epd_rotated_display_width();
    font_render_draw_line(fb, MARGIN_X, menu_header_y(), w - MARGIN_X, "系统设置", 0x00);
    draw_option_rows(fb, SYS_COUNT, s_sys_sel, sys_line);
    draw_footer(fb, "上下选择 短按确认 长按SELECT返回", s_status);
    epd_full(MODE_DU);
}

static void draw_prov(void) {
    clear_fb();
    uint8_t* fb = epd_hl_get_framebuffer(s_hl);
    int w = epd_rotated_display_width();
    int y = menu_header_y();
    int step = font_render_line_height() + 8;
    const char* prov_st = sys_radio_prov_status();
    const bool ok = (strcmp(prov_st, "配网成功") == 0);

    font_render_draw_line(fb, MARGIN_X, y, w - MARGIN_X, ok ? "配网成功" : "蓝牙配网", 0x00);
    y += step * 2;
    char line[96];
    snprintf(line, sizeof(line), "设备名  %s", sys_radio_prov_name());
    font_render_draw_line(fb, MARGIN_X, y, w - MARGIN_X, line, 0x00);
    y += step;
    if (ok) {
        snprintf(line, sizeof(line), "状态   已连接路由器");
        font_render_draw_line(fb, MARGIN_X, y, w - MARGIN_X, line, 0x00);
        y += step;
        snprintf(line, sizeof(line), "IP地址  %s", sys_radio_wifi_text());
        font_render_draw_line(fb, MARGIN_X, y, w - MARGIN_X, line, 0x00);
        y += step * 2;
        font_render_draw_line(fb, MARGIN_X, y, w - MARGIN_X, "可用浏览器打开 http://IP/ 传书", 0x00);
        y += step;
        font_render_draw_line(fb, MARGIN_X, y, w - MARGIN_X, "长按 SELECT 返回系统设置", 0x00);
        draw_footer(fb, "配网完成 长按SELECT返回", s_status);
    } else {
        snprintf(line, sizeof(line), "协议   BluFi（微信小程序）");
        font_render_draw_line(fb, MARGIN_X, y, w - MARGIN_X, line, 0x00);
        y += step;
        snprintf(line, sizeof(line), "状态   %s", prov_st);
        font_render_draw_line(fb, MARGIN_X, y, w - MARGIN_X, line, 0x00);
        y += step * 2;
        font_render_draw_line(fb, MARGIN_X, y, w - MARGIN_X, "手机打开 EPDIY BluFi 小程序", 0x00);
        y += step;
        font_render_draw_line(fb, MARGIN_X, y, w - MARGIN_X, "将按设备名（含MAC）自动连接", 0x00);
        draw_footer(fb, "配网中显示已冻结 长按SELECT返回", s_status);
    }
    epd_full(MODE_DU);
    s_prov_seen = sys_radio_prov_seq();
}

static void draw_jump(void) {
    clear_fb();
    uint8_t* fb = epd_hl_get_framebuffer(s_hl);
    int w = epd_rotated_display_width();
    const char* title = (s_jump_kind == JUMP_PAGE) ? "页码跳转" : "进度跳转";
    font_render_draw_line(fb, MARGIN_X, menu_header_y(), w - MARGIN_X, title, 0x00);
    char line[64];
    if (s_jump_kind == JUMP_PAGE) {
        snprintf(line, sizeof(line), "第 %d / %d 页", s_jump_val, s_jump_max);
    } else {
        snprintf(line, sizeof(line), "%d%%", s_jump_val);
    }
    font_render_draw_line(fb, MARGIN_X, menu_content_y(), w - MARGIN_X, line, 0x00);
    draw_footer(fb, "上下调整 短按跳转 长按返回", s_status);
    epd_full(MODE_DU);
}

void book_ui_draw(void) {
    if (!owner_task_ok("book_ui_draw")) {
        return;
    }
    if (s_mode == UI_FONTS) {
        draw_fonts();
    } else if (s_mode == UI_READ) {
        draw_read();
    } else if (s_mode == UI_SETUP) {
        draw_setup();
    } else if (s_mode == UI_TOC) {
        draw_toc();
    } else if (s_mode == UI_SYS) {
        draw_sys();
    } else if (s_mode == UI_PROV) {
        draw_prov();
    } else if (s_mode == UI_JUMP) {
        draw_jump();
    } else if (s_mode == UI_SAVER_SET) {
        draw_saver_set();
    } else if (s_mode == UI_SAVER) {
        /* 屏保由 enter_saver / 定时器绘制，避免空刷盖掉图片 */
    } else {
        draw_list();
    }
}

static const int k_saver_steps[] = {1, 5, 15, 30, 60, 120, 360};

static void format_saver_min(int minutes, char* buf, size_t n) {
    if (minutes >= 60 && minutes % 60 == 0) {
        snprintf(buf, n, "%d小时", minutes / 60);
    } else {
        snprintf(buf, n, "%d分钟", minutes);
    }
}

static int saver_step_index(int minutes) {
    int best = 0;
    int diff = 100000;
    for (int i = 0; i < (int)(sizeof(k_saver_steps) / sizeof(k_saver_steps[0])); i++) {
        int d = minutes - k_saver_steps[i];
        if (d < 0) {
            d = -d;
        }
        if (d < diff) {
            diff = d;
            best = i;
        }
    }
    return best;
}

static void bump_saver_minutes(int dir) {
    int n = (int)(sizeof(k_saver_steps) / sizeof(k_saver_steps[0]));
    int i = saver_step_index(s_saver_min) + dir;
    if (i < 0) {
        i = 0;
    }
    if (i >= n) {
        i = n - 1;
    }
    s_saver_min = k_saver_steps[i];
    sys_radio_saver_set(NULL, s_saver_min);
}

static bool saver_name_ok(const char* name) {
    return name && name[0] && name[0] != '.' && !strchr(name, '/') && !strchr(name, '\\') &&
           strcmp(name, ".") != 0 && strcmp(name, "..") != 0 && strlen(name) < SAVER_NAME;
}

static void saver_insert(char (*arr)[SAVER_NAME], int* count, int cap, const char* name) {
    if (!arr || !saver_name_ok(name)) {
        return;
    }
    int n = *count;
    int i = 0;
    while (i < n && strcmp(arr[i], name) < 0) {
        i++;
    }
    if (n == cap && i == n) {
        return;
    }
    if (n < cap) {
        n++;
    }
    for (int j = n - 1; j > i; j--) {
        memcpy(arr[j], arr[j - 1], SAVER_NAME);
    }
    snprintf(arr[i], SAVER_NAME, "%s", name);
    *count = n;
}

static bool saver_is_image(const char* name) {
    return ends_with_ci(name, ".jpg") || ends_with_ci(name, ".jpeg") || ends_with_ci(name, ".bmp");
}

static void scan_saver_dirs(void) {
    s_saver_dir_n = 0;
    if (!s_saver_dirs || !sdcard_fs_is_mounted()) {
        return;
    }
    DIR* d = opendir(sdcard_fs_mount_point());
    if (!d) {
        return;
    }
    struct dirent* ent;
    while ((ent = readdir(d)) != NULL) {
        if (!saver_name_ok(ent->d_name)) {
            continue;
        }
        char name[SAVER_NAME];
        strlcpy(name, ent->d_name, sizeof(name));
        char full[160];
        snprintf(full, sizeof(full), "%s/%s", sdcard_fs_mount_point(), name);
        struct stat st;
        if (stat(full, &st) == 0 && S_ISDIR(st.st_mode)) {
            saver_insert(s_saver_dirs, &s_saver_dir_n, SAVER_DIR_MAX, name);
        }
    }
    closedir(d);
    ESP_LOGI(TAG, "screensaver directories=%d", s_saver_dir_n);
    for (int i = 0; i < s_saver_dir_n; i++) {
        ESP_LOGI(TAG, "screensaver dir[%d]=%s", i, s_saver_dirs[i]);
    }
}

static int scan_saver_images(const char* dir) {
    s_saver_img_n = 0;
    s_saver_img_i = 0;
    if (!s_saver_imgs) {
        s_saver_imgs = heap_caps_calloc(SAVER_IMG_MAX, SAVER_NAME, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    }
    if (!s_saver_imgs) {
        ESP_LOGE(TAG, "screensaver image index unavailable");
        return -1;
    }
    if (!dir || !dir[0] || !sdcard_fs_is_mounted()) {
        ESP_LOGW(TAG, "screensaver directory unavailable dir=%s mounted=%d", dir ? dir : "", sdcard_fs_is_mounted());
        return -2;
    }
    char full[160];
    snprintf(full, sizeof(full), "%s/%s", sdcard_fs_mount_point(), dir);
    for (int attempt = 0; attempt < 2; attempt++) {
        s_saver_img_n = 0;
        DIR* d = opendir(full);
        if (d) {
            struct dirent* ent;
            while ((ent = readdir(d)) != NULL) {
                if (!saver_name_ok(ent->d_name) || !saver_is_image(ent->d_name)) {
                    continue;
                }
                char name[SAVER_NAME];
                strlcpy(name, ent->d_name, sizeof(name));
                char path[240];
                snprintf(path, sizeof(path), "%s/%s", full, name);
                struct stat st;
                if (stat(path, &st) == 0 && S_ISREG(st.st_mode)) {
                    saver_insert(s_saver_imgs, &s_saver_img_n, SAVER_IMG_MAX, name);
                }
            }
            closedir(d);
            if (s_saver_img_n > 0) {
                ESP_LOGI(TAG, "screensaver scan dir=%s images=%d", dir, s_saver_img_n);
                return s_saver_img_n;
            }
        } else if (attempt > 0) {
            ESP_LOGW(TAG, "screensaver directory open failed path=%s errno=%d", full, errno);
            return -2;
        }
        if (attempt == 0) {
            ESP_LOGW(TAG, "screensaver scan empty, retrying dir=%s", dir);
            vTaskDelay(pdMS_TO_TICKS(80));
        }
    }
    ESP_LOGW(TAG, "screensaver scan found no compatible images dir=%s", dir);
    return 0;
}

static void draw_saver_frame(void) {
    uint8_t* fb = epd_hl_get_framebuffer(s_hl);
    if (s_saver_img_n <= 0 || !s_saver_pick[0]) {
        clear_fb();
        font_render_draw_line(fb, MARGIN_X, menu_content_y(), epd_rotated_display_width() - MARGIN_X, "没有可显示的图片", 0x00);
        epd_full(MODE_DU);
        return;
    }
    char failed_name[SAVER_NAME] = {0};
    for (int attempted = 0; attempted < s_saver_img_n; attempted++) {
        clear_fb();
        char path[240];
        snprintf(
            path, sizeof(path), "%s/%s/%s", sdcard_fs_mount_point(), s_saver_pick,
            s_saver_imgs[s_saver_img_i]
        );
        ESP_LOGI(
            TAG, "screensaver loading %d/%d %s", s_saver_img_i + 1, s_saver_img_n,
            s_saver_imgs[s_saver_img_i]
        );
        int64_t started = esp_timer_get_time();
        bool shown = saver_show_file(path, fb);
        int elapsed_ms = (int)((esp_timer_get_time() - started) / 1000);
        if (!shown && elapsed_ms < 1000) {
            ESP_LOGW(TAG, "screensaver quick failure, retrying %s", s_saver_imgs[s_saver_img_i]);
            vTaskDelay(pdMS_TO_TICKS(100));
            clear_fb();
            shown = saver_show_file(path, fb);
        }
        if (shown) {
            epd_full_clean(MODE_GL16);
            return;
        }
        strlcpy(failed_name, s_saver_imgs[s_saver_img_i], sizeof(failed_name));
        ESP_LOGW(TAG, "screensaver skipping unreadable image %s", failed_name);
        s_saver_img_i = (s_saver_img_i + 1) % s_saver_img_n;
    }
    clear_fb();
    char msg[96];
    snprintf(msg, sizeof(msg), "所有图片均无法显示: %s", failed_name);
    font_render_draw_line(fb, MARGIN_X, menu_content_y(), epd_rotated_display_width() - MARGIN_X, msg, 0x00);
    epd_full(MODE_DU);
}

static void saver_timer_cb(void* arg) {
    (void)arg;
    if (s_saver_task) {
        xTaskNotifyGive(s_saver_task);
    }
}

static void saver_task(void* arg) {
    (void)arg;
    for (;;) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        if ((s_mode != UI_SAVER && s_mode != UI_LIST) || !s_draw_lock) {
            continue;
        }
        if (xSemaphoreTake(s_draw_lock, pdMS_TO_TICKS(3000)) != pdTRUE) {
            continue;
        }
        if (s_mode == UI_LIST) {
            int minutes = 60;
            sys_radio_saver_get(NULL, 0, &minutes);
            TickType_t idle_ticks = xTaskGetTickCount() - s_last_input_tick;
            if (idle_ticks < pdMS_TO_TICKS((uint64_t)minutes * 60ULL * 1000ULL)) {
                saver_idle_timer_start();
                xSemaphoreGive(s_draw_lock);
                continue;
            }
            ESP_LOGI(TAG, "book list idle timeout, entering screensaver");
            enter_saver();
        } else if (s_mode == UI_SAVER && s_saver_img_n > 1) {
            s_saver_img_i = (s_saver_img_i + 1) % s_saver_img_n;
            draw_saver_frame();
        }
        xSemaphoreGive(s_draw_lock);
    }
}

static void saver_timer_start(int minutes, bool periodic) {
    if (!s_saver_timer || minutes <= 0) {
        return;
    }
    esp_timer_stop(s_saver_timer);
    uint64_t us = (uint64_t)minutes * 60ULL * 1000000ULL;
    if (periodic) {
        esp_timer_start_periodic(s_saver_timer, us);
    } else {
        esp_timer_start_once(s_saver_timer, us);
    }
}

static void saver_idle_timer_start(void) {
    if (s_mode != UI_LIST) {
        return;
    }
    sys_radio_saver_get(s_saver_pick, sizeof(s_saver_pick), &s_saver_min);
    if (s_saver_pick[0]) {
        saver_timer_start(s_saver_min, false);
    } else {
        saver_timer_stop();
    }
}

static void saver_timer_stop(void) {
    if (s_saver_timer) {
        esp_timer_stop(s_saver_timer);
    }
}

static int saver_set_line(int index, char* buf, size_t n) {
    if (index == 0) {
        char iv[16];
        format_saver_min(s_saver_min, iv, sizeof(iv));
        snprintf(buf, n, "屏保时间  %s", iv);
        return 0;
    }
    const char* name = s_saver_dirs[index - 1];
    if (strcmp(name, s_saver_pick) == 0) {
        snprintf(buf, n, "%s  已选", name);
    } else {
        snprintf(buf, n, "%s", name);
    }
    return 0;
}

static void draw_saver_set(void) {
    clear_fb();
    uint8_t* fb = epd_hl_get_framebuffer(s_hl);
    int w = epd_rotated_display_width();
    font_render_draw_line(fb, MARGIN_X, menu_header_y(), w - MARGIN_X, "屏保", 0x00);
    int rows = 1 + s_saver_dir_n;
    draw_option_rows(fb, rows, s_saver_sel, saver_set_line);
    const char* hint = s_saver_dir_n > 0 ? "短按选择 长按UP加长间隔 长按SELECT返回" : "SD 根目录下没有文件夹";
    draw_footer(fb, hint, s_status);
    epd_full(MODE_DU);
}

static void enter_saver_set(void) {
    if (!s_saver_dirs) {
        snprintf(s_status, sizeof(s_status), "内存不足");
        draw_sys();
        return;
    }
    scan_saver_dirs();
    sys_radio_saver_get(s_saver_pick, sizeof(s_saver_pick), &s_saver_min);
    s_saver_sel = 0;
    s_mode = UI_SAVER_SET;
    snprintf(s_status, sizeof(s_status), "%d 个目录", s_saver_dir_n);
    draw_saver_set();
}

static void enter_saver(void) {
    sys_radio_saver_get(s_saver_pick, sizeof(s_saver_pick), &s_saver_min);
    if (!s_saver_pick[0]) {
        ESP_LOGW(TAG, "screensaver directory is not configured");
        snprintf(s_status, sizeof(s_status), "请先在系统设置选择屏保目录");
        draw_list();
        return;
    }
    int image_count = scan_saver_images(s_saver_pick);
    if (image_count < 0) {
        snprintf(s_status, sizeof(s_status), image_count == -1 ? "屏保图片索引内存不足" : "屏保目录无法打开");
        draw_list();
        return;
    }
    if (image_count == 0) {
        snprintf(s_status, sizeof(s_status), "目录里没有 jpg/jpeg/bmp");
        draw_list();
        return;
    }
    s_mode = UI_SAVER;
    s_status[0] = 0;
    draw_saver_frame();
    sys_radio_suspend();
    saver_timer_start(s_saver_min, true);
}

static void leave_saver(void) {
    saver_timer_stop();
    sys_radio_resume();
    s_mode = UI_LIST;
    s_status[0] = 0;
    s_clean_list_once = true;
    draw_list();
}

static void switch_saver_image(int direction) {
    if (s_saver_img_n <= 0) {
        return;
    }
    s_saver_img_i = (s_saver_img_i + direction + s_saver_img_n) % s_saver_img_n;
    ESP_LOGI(
        TAG, "screensaver image %d/%d %s", s_saver_img_i + 1, s_saver_img_n,
        s_saver_imgs[s_saver_img_i]
    );
    draw_saver_frame();
    saver_timer_start(s_saver_min, true);
}

bool book_ui_init(EpdiyHighlevelState* hl, int temperature) {
    TaskHandle_t caller = xTaskGetCurrentTaskHandle();
    if (s_owner_task && s_owner_task != caller) {
        ESP_LOGE(TAG, "book_ui_init rejected from non-owner task");
        return false;
    }
    s_owner_task = caller;
    s_hl = hl;
    s_temp = temperature;
    s_mode = UI_LIST;
    s_book_sel = 0;
    s_font_sel = 0;
    s_setup_sel = 0;
    reader_cfg_set_defaults(&s_global);
    if (!reader_cfg_load_global(&s_global)) {
        reader_cfg_set_defaults(&s_global);
    }
    s_cfg = s_global;
    epd_set_rotation((enum EpdRotation)(s_global.rotation & 3));
    /* 目录/页表延后到开书时分配，换书前可整块释放逼近重启水位 */

    if (!font_render_init()) {
        ESP_LOGE(TAG, "font_render_init failed");
        return false;
    }
    font_render_set_px(s_cfg.font_px);
    s_cfg.font_px = font_render_get_px();
    s_global.font_px = s_cfg.font_px;
    close_book();
    log_mem("ui init");

    s_book_count = sdcard_fs_scan_books(s_books, SDCARD_MAX_BOOKS);
    if (s_book_count < 0) {
        s_book_count = 0;
        snprintf(s_status, sizeof(s_status), "未找到 books/");
    } else {
        s_status[0] = 0;
    }

    sys_status_init();
    sys_radio_init();

    epd_poweron();
    epd_clear_area_cycles(epd_full_screen(), 1, 12);
    epd_poweroff();
    s_rail_on = false;
    board_seller_v7_force_poweroff();

    if (!s_draw_lock) {
        s_draw_lock = xSemaphoreCreateMutex();
    }
    s_last_input_tick = xTaskGetTickCount();
    if (s_draw_lock && !s_warm_task) {
        BaseType_t ok = xTaskCreateWithCaps(
            warm_task, "page_warm", 48 * 1024, NULL, 3, &s_warm_task, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT
        );
        if (ok != pdPASS) {
            ESP_LOGW(TAG, "page warm task not started");
            s_warm_task = NULL;
        }
    }
    if (!s_saver_dirs) {
        s_saver_dirs = heap_caps_calloc(SAVER_DIR_MAX, SAVER_NAME, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    }
    if (!s_saver_imgs) {
        s_saver_imgs = heap_caps_calloc(SAVER_IMG_MAX, SAVER_NAME, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    }
    if (!s_saver_timer) {
        const esp_timer_create_args_t args = {
            .callback = saver_timer_cb,
            .name = "saver",
        };
        esp_timer_create(&args, &s_saver_timer);
    }
    if (s_draw_lock && !s_saver_task) {
        BaseType_t ok = xTaskCreateWithCaps(
            saver_task, "saver", 48 * 1024, NULL, 4, &s_saver_task, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT
        );
        if (ok != pdPASS) {
            ESP_LOGW(TAG, "screensaver task not started");
            s_saver_task = NULL;
        }
    }
    saver_idle_timer_start();
    if (!s_pg_job_ctrl) {
        s_pg_job_ctrl = job_control_create();
        if (!s_pg_job_ctrl) {
            ESP_LOGW(TAG, "EPUB page job control not created");
        }
    }
    if (s_draw_lock && s_pg_job_ctrl && !s_pg_task) {
        BaseType_t ok = xTaskCreateWithCaps(
            pg_count_task, "pg_count", 48 * 1024, NULL, 1, &s_pg_task, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT
        );
        if (ok != pdPASS) {
            ESP_LOGW(TAG, "page count task not started");
            s_pg_task = NULL;
        }
    }
    s_pg_pct = -1;
    if (!s_idx_job) {
        s_idx_job = job_control_create();
        if (!s_idx_job) {
            ESP_LOGW(TAG, "TXT index job control not created");
        }
    }
    if (s_draw_lock && s_idx_job && !s_idx_task) {
        BaseType_t ok = xTaskCreateWithCaps(
            txt_idx_task, "txt_idx", 48 * 1024, NULL, 1, &s_idx_task, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT
        );
        if (ok != pdPASS) {
            ESP_LOGW(TAG, "txt index task not started");
            s_idx_task = NULL;
        }
    }

    draw_list();
    /* 首屏刷完再强制关高压，避免开机白灯常亮 */
    board_seller_v7_force_poweroff();
    s_rail_on = false;
    /* 不在此按偏好自动拉起 Wi-Fi/BT：片内堆一旦被射频 init 碎片化，冷启动配网易失败。 */
    return true;
}

/**
 * 切换屏幕方向。epdiy 的绘制、局部刷新、字体点阵都走旋转坐标系，
 * 这里只需改旋转并让依赖尺寸的页表失效。全局保存，开机恢复。
 */
static void apply_rotation(int rotation) {
    rotation &= 3;
    epd_set_rotation((enum EpdRotation)rotation);
    s_global.rotation = rotation;
    s_cfg.rotation = rotation;
    reader_cfg_save_global(&s_global);
    if (s_epub) {
        s_npages = 0;
        s_pi = 0;
        s_bind_pending = false;
        s_pg_cur_done = -1;
        schedule_book_pages();
    } else if (s_doc.open) {
        invalidate_txt_pages();
    }
    ESP_LOGI(TAG, "rotation=%d view=%dx%d", rotation, epd_rotated_display_width(), epd_rotated_display_height());
}

static void enter_sys(void) {
    if (s_sys_sel < 0 || s_sys_sel >= SYS_COUNT) {
        s_sys_sel = 0;
    }
    /* 不在此 resume：Wi-Fi/BT init 会碎片化片内堆，进「蓝牙配网」易失败。偏好为「待启」时点按再拉起。 */
    s_mode = UI_SYS;
    draw_sys();
}

static void ensure_reading_font(void) {
    /* 开机 defer 了 FreeType；开书时再加载内置雅黑（或保留已选 TTF）。 */
    if (!font_render_is_ttf()) {
        font_render_use_builtin();
    }
    int px = s_cfg.font_px > 0 ? s_cfg.font_px : s_global.font_px;
    if (px > 0) {
        font_render_set_px(px);
        s_cfg.font_px = font_render_get_px();
    }
}

static void enter_prov(void) {
    close_book();
    prepare_memory_for_open();
    font_render_park_for_radio();
    sys_radio_refresh_prov_name();
    s_prov_start_request = 0;
    s_prov_stop_request = 0;
    s_prov_success_ms = 0;
    s_prov_leaving = false;
    snprintf(s_status, sizeof(s_status), "正在启动配网，长按SELECT退出");
    s_mode = UI_PROV;
    draw_prov();
    epd_park_for_blufi();
    if (!sys_radio_request(SYS_RADIO_PROV_START, &s_prov_start_request)) {
        snprintf(s_status, sizeof(s_status), "配网任务繁忙，请稍后重试");
        epd_unpark_after_blufi();
        draw_prov();
    }
}

/* Defer restoration until STOP has actually completed, including a queued START. */
static void leave_prov(void) {
    s_prov_leaving = true;
    s_prov_success_ms = 0;
    if (!s_prov_stop_request &&
        !sys_radio_request(SYS_RADIO_PROV_STOP, &s_prov_stop_request)) {
        snprintf(s_status, sizeof(s_status), "正在等待配网退出");
    }
}

static void finish_prov_leave(void) {
    if (!s_epd_parked) epd_park_for_blufi();
    /* Do not reserve a large dummy block while Wi-Fi/HTTP are live. */
    font_render_unpark_after_radio();
    if (s_global.font_px > 0) font_render_set_px(s_global.font_px);
    s_cfg.font_px = font_render_get_px();
    epd_unpark_after_blufi();
    s_mode = UI_SYS;
    s_prov_leaving = false;
    snprintf(s_status, sizeof(s_status), "%s", sys_radio_wifi_text());
    draw_sys();
    board_seller_v7_force_poweroff();
    s_rail_on = false;
}

static void maybe_refresh_prov(void) {
    if (s_mode != UI_PROV) return;
    sys_radio_snapshot_t radio;
    sys_radio_snapshot(&radio);
    bool completed = false, ok = false;
    if (s_prov_start_request &&
        sys_radio_request_result(s_prov_start_request, &completed, &ok) && completed) {
        sys_radio_snapshot(&radio);
        s_prov_start_request = 0;
        if (!ok && !s_prov_leaving && radio.resources_released && !net_http_stopping()) {
            snprintf(s_status, sizeof(s_status), "%s", radio.prov_status);
            epd_unpark_after_blufi();
            draw_prov();
        }
    }
    bool success = strcmp(radio.prov_status, "配网成功") == 0;
    if (s_epd_parked && success && !s_prov_leaving && !s_prov_stop_request) {
        int64_t now = esp_timer_get_time() / 1000;
        if (!s_prov_success_ms) s_prov_success_ms = now;
        if (now - s_prov_success_ms >= 2500) {
            sys_radio_request(SYS_RADIO_PROV_STOP, &s_prov_stop_request);
        }
    } else if (!success) {
        s_prov_success_ms = 0;
    }
    if (s_prov_leaving && !s_prov_stop_request) {
        sys_radio_request(SYS_RADIO_PROV_STOP, &s_prov_stop_request);
    }
    if (s_prov_stop_request &&
        sys_radio_request_result(s_prov_stop_request, &completed, &ok) && completed) {
        sys_radio_snapshot(&radio);
        s_prov_stop_request = 0;
        if (ok && !radio.prov_active && radio.resources_released && !net_http_stopping()) {
            s_prov_start_request = 0;
            if (s_prov_leaving) {
                finish_prov_leave();
            } else {
                epd_unpark_after_blufi();
                snprintf(s_status, sizeof(s_status), "%s", radio.prov_status);
                draw_prov();
            }
        } else {
            /* Retry on a later owner tick, never tear down a live protocol. */
            s_prov_success_ms = 0;
        }
    }
    if (s_epd_parked && !s_prov_start_request && !s_prov_stop_request &&
        !s_prov_leaving && !radio.prov_active && !radio.busy && radio.resources_released &&
        !net_http_stopping()) {
        /* A timeout/error can stop provisioning without another button event. */
        epd_unpark_after_blufi();
        snprintf(s_status, sizeof(s_status), "%s", radio.prov_status);
        draw_prov();
    }
    s_prov_seen = radio.prov_seq;
}

static void enter_fonts(void) {
    s_font_count = sdcard_fs_scan_fonts(s_fonts, SDCARD_MAX_FONTS);
    if (s_font_count < 0) {
        s_font_count = 0;
    }
    if (s_font_sel >= s_font_count) {
        s_font_sel = 0;
    }
    snprintf(s_status, sizeof(s_status), "字体 %d 个", s_font_count);
    s_mode = UI_FONTS;
    draw_fonts();
}

static void back_to_books(void) {
    s_mode = UI_LIST;
    s_book_count = sdcard_fs_scan_books(s_books, SDCARD_MAX_BOOKS);
    if (s_book_count < 0) {
        s_book_count = 0;
    }
    if (s_book_sel >= s_book_count) {
        s_book_sel = 0;
    }
    s_status[0] = 0;
    draw_list();
}

static void cycle_setup(int dir) {
    if (s_setup_sel == READER_ITEM_FONT) {
        s_cfg.font_px = font_render_bump_px(dir);
        if (s_epub) {
            schedule_book_pages();
        } else {
            invalidate_txt_pages();
        }
        return;
    }
    reader_cfg_cycle(&s_cfg, s_setup_sel, dir);
    if (s_setup_sel == READER_ITEM_DARK) {
        /* 本书深色独立保存；全局开时显示仍强制深色 */
        return;
    }
    if (s_epub) {
        schedule_book_pages();
    } else {
        invalidate_txt_pages();
    }
}

static void leave_setup_to_read(void) {
    s_cfg.font_px = font_render_get_px();
    reflow_keep_offset();
    persist_book();
    s_mode = UI_READ;
    draw_read();
}

static void jump_chapter(void) {
    if (s_chap_count <= 0 || s_toc_sel < 0 || s_toc_sel >= s_chap_count) {
        return;
    }
    if (s_epub) {
        int spine = (int)s_chaps[s_toc_sel].offset;
        /* 取消后台扫章/解压，立刻优先解压用户选中的 spine */
        stop_pg_count();
        s_pg_cur_done = -1;
        snprintf(s_status, sizeof(s_status), "打开第%d章…", spine + 1);
        draw_toc();
        /* 末章附近常有空章/图页：先向后找正文，再向前找 */
        if (!load_epub_at(spine, +1) && !load_epub_at(spine, -1)) {
            snprintf(s_status, sizeof(s_status), "该章无正文");
            draw_toc();
            return;
        }
        s_page_stack[0] = 0;
        schedule_book_pages(); /* 后台优先排当前章页表 */
    } else {
        /* 章节行首就是同步点，直接作为页起点，标题落在页首 */
        s_page_stack[0] = s_chaps[s_toc_sel].offset;
        if (s_page_stack[0] >= doc_len() || s_page_stack[0] < doc_begin()) {
            s_page_stack[0] = doc_begin();
        }
    }
    s_page_idx = 0;
    persist_book();
    s_mode = UI_READ;
    s_status[0] = 0;
    draw_read();
}

/**
 * 后台为单章建页表。调用期间须持有绘制锁（FreeType/字模非线程安全，不能与前台并行描字）。
 * 若按键在等锁，每排出一页就放锁让出，再重新拿锁继续，避免长时间卡住翻页。
 */
static bool pg_job_cancelled(job_handle_t handle, uint32_t key) {
    return !s_pg_job_ctrl || job_control_should_cancel(s_pg_job_ctrl, handle) ||
           s_pg_job != key || !s_epub;
}

static int count_one_spine(int index, uint32_t key, job_handle_t handle) {
    int n = 0;
    if (index < 0 || index >= s_spine_n || pg_job_cancelled(handle, key)) {
        return 0;
    }
    if (epub_spine_page_count(s_epub, index, key, &n)) {
        return n;
    }

    char path[224];
    uint32_t len = 0;
    background_extract_t extract = {.handle = handle, .key = key};
    if (!epub_spine_file_ex(s_epub, index, path, sizeof(path), &len,
                            background_extract_cancel, &extract) || len == 0) {
        return 0;
    }
    if (pg_job_cancelled(handle, key)) {
        return 0;
    }
    /* 解压刚结束若按键在等，先让出再继续排版 */
    if (s_fg_pending && s_draw_lock) {
        xSemaphoreGive(s_draw_lock);
        vTaskDelay(pdMS_TO_TICKS(30));
        while (xSemaphoreTake(s_draw_lock, pdMS_TO_TICKS(50)) != pdTRUE) {
            if (pg_job_cancelled(handle, key)) {
                /* 必须拿回锁再返回，调用方约定退出时持锁 */
                xSemaphoreTake(s_draw_lock, portMAX_DELAY);
                return 0;
            }
        }
        if (pg_job_cancelled(handle, key)) {
            return 0;
        }
    }

    txt_source_t src;
    if (!txt_source_open_as(&src, path, TXT_ENC_UTF8)) {
        return 0;
    }
    if (!s_pg_win) {
        s_pg_win = txt_window_create(&src, TXT_WIN_SPAN);
    } else if (!txt_window_rebind(s_pg_win, &src)) {
        return 0;
    }
    if (!s_pg_offs) {
        s_pg_offs = (uint32_t*)heap_caps_malloc(
            sizeof(uint32_t) * (size_t)EPUB_PAGES_MAX, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT
        );
    }
    if (!s_pg_win || !s_pg_offs) {
        return 0;
    }

    int w = epd_rotated_display_width();
    int h = epd_rotated_display_height();
    reader_cfg_t view = view_cfg();
    n = 1;
    s_pg_offs[0] = 0;
    uint32_t off = 0;
    while (n < EPUB_PAGES_MAX && off < src.size) {
        if (pg_job_cancelled(handle, key)) {
            return 0;
        }
        if (s_fg_pending && s_draw_lock) {
            xSemaphoreGive(s_draw_lock);
            vTaskDelay(pdMS_TO_TICKS(20));
            while (xSemaphoreTake(s_draw_lock, pdMS_TO_TICKS(50)) != pdTRUE) {
                if (pg_job_cancelled(handle, key)) {
                    xSemaphoreTake(s_draw_lock, portMAX_DELAY);
                    return 0;
                }
            }
            if (pg_job_cancelled(handle, key)) {
                return 0;
            }
            /* 字号/边距可能已变，放弃半成品 */
            if (layout_key() != key) {
                return 0;
            }
            view = view_cfg();
            w = epd_rotated_display_width();
            h = epd_rotated_display_height();
        }
        uint32_t next = txt_window_draw_page(s_pg_win, &src, NULL, off, w, h, &view);
        if (next <= off || next >= src.size) {
            break;
        }
        off = next;
        s_pg_offs[n++] = off;
    }
    if (n <= 0 || pg_job_cancelled(handle, key)) {
        return 0;
    }
    epub_save_pages(s_epub, index, key, src.size, s_pg_offs, n);
    if (index == s_spine_i && s_npages <= 0) {
        s_bind_pending = true;
    }
    return n;
}

static int sum_page_counts(void) {
    int total = 0;
    if (!s_pgcount) {
        return 0;
    }
    for (int i = 0; i < s_spine_n; i++) {
        total += s_pgcount[i];
    }
    return total;
}

static bool pg_idle_enough(void) {
    TickType_t now = xTaskGetTickCount();
    TickType_t last = s_last_input_tick;
    return (now - last) >= pdMS_TO_TICKS(2500);
}

static void schedule_book_pages(void) {
    if (!s_epub || s_spine_n <= 0 || !s_pg_task || !s_pg_job_ctrl) {
        return;
    }
    uint32_t key = layout_key();
    if (s_pgcount && s_pg_key == key && s_pg_next >= s_spine_n && s_pg_total > 0) {
        return;
    }
    if (s_pg_key != key) {
        s_pg_next = 0;
        s_pg_total = 0;
    }
    s_pg_request_key = key;
    job_snapshot_t snapshot;
    bool active = job_control_snapshot(s_pg_job_ctrl, &snapshot) &&
                  (snapshot.state == JOB_STATE_QUEUED || snapshot.state == JOB_STATE_RUNNING ||
                   snapshot.state == JOB_STATE_CANCELLING);
    if (active) {
        if (s_pg_job != key) {
            job_control_cancel(s_pg_job_ctrl, snapshot.handle);
            epub_cancel_extract();
        }
        xTaskNotifyGive(s_pg_task);
        return;
    }
    job_handle_t handle;
    if (!job_control_start(s_pg_job_ctrl, 0, &handle)) {
        ESP_LOGW(TAG, "EPUB page job not started");
        return;
    }
    s_pg_job = key;
    xTaskNotifyGive(s_pg_task);
}

/**
 * EPUB 全书页数后台任务：
 * 1) 优先当前章（打开时已解压，通常只需排版）；
 * 2) 其它章只读已有页表缓存，不主动解压整本 ZIP；
 * 3) 仅当用户停手约 2.5s 后，才每次解压+统计一章，避免红灯狂闪、按键被堵。
 */
static void pg_count_task(void* arg) {
    (void)arg;
    for (;;) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        job_handle_t handle;
        if (!job_control_current(s_pg_job_ctrl, &handle) ||
            !job_control_begin(s_pg_job_ctrl, handle)) {
            continue;
        }
        uint32_t job_key = s_pg_job;
        s_pg_busy = true;
        for (;;) {
            if (s_fg_pending) {
                vTaskDelay(pdMS_TO_TICKS(40));
            }
            if (!s_draw_lock || xSemaphoreTake(s_draw_lock, pdMS_TO_TICKS(200)) != pdTRUE) {
                if (pg_job_cancelled(handle, job_key)) {
                    break;
                }
                vTaskDelay(pdMS_TO_TICKS(30));
                continue;
            }
            uint32_t key = s_pg_job;
            if (key == 0 || !s_epub || s_spine_n <= 0) {
                xSemaphoreGive(s_draw_lock);
                break;
            }
            if (!s_pgcount || s_pg_key != key) {
                free(s_pgcount);
                s_pgcount = (uint16_t*)heap_caps_calloc(
                    (size_t)s_spine_n, sizeof(uint16_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT
                );
                s_pg_key = key;
                s_pg_next = 0;
                s_pg_total = 0;
                if (s_pgcount && epub_load_book_pages(s_epub, key, s_pgcount, s_spine_n)) {
                    s_pg_total = sum_page_counts();
                    s_pg_next = s_spine_n;
                    s_pg_job = 0;
                    xSemaphoreGive(s_draw_lock);
                    ESP_LOGI(TAG, "book pages ready %d", s_pg_total);
                    break;
                }
            }
            if (!s_pgcount) {
                s_pg_job = 0;
                xSemaphoreGive(s_draw_lock);
                break;
            }

            int cur = s_spine_i;
            int tmp = 0;

            /* —— 用户即将翻到的邻章：只解压正文，优先级高于全书扫页 —— */
            int pref = s_prefetch_spine;
            if (pref >= 0 && pref < s_spine_n && !s_fg_pending) {
                s_prefetch_spine = -1;
                char path[224];
                uint32_t len = 0;
                background_extract_t extract = {.handle = handle, .key = key};
                epub_spine_file_ex(s_epub, pref, path, sizeof(path), &len,
                                   background_extract_cancel, &extract);
                xSemaphoreGive(s_draw_lock);
                vTaskDelay(pdMS_TO_TICKS(s_fg_pending ? 80 : 10));
                continue;
            }

            /* —— 当前章优先 —— */
            if (cur >= 0 && cur < s_spine_n && s_npages <= 0 && !s_bind_pending && cur != s_pg_cur_done &&
                !epub_spine_page_count(s_epub, cur, key, &tmp)) {
                s_pg_cur_done = cur;
                int cn = count_one_spine(cur, key, handle); /* 内部会临时放锁做排版 */
                if (pg_job_cancelled(handle, key) || !s_pgcount) {
                    xSemaphoreGive(s_draw_lock);
                    break;
                }
                if (cn > 0) {
                    s_pgcount[cur] = (uint16_t)(cn > 65535 ? 65535 : cn);
                } else {
                    s_pg_cur_done = -1; /* 被按键打断，下次再试 */
                }
                xSemaphoreGive(s_draw_lock);
                vTaskDelay(pdMS_TO_TICKS(s_fg_pending ? 80 : 20));
                continue;
            }

            /* —— 下一章页表次优先（用户翻章末最可能要） —— */
            int next = cur + 1;
            if (next < s_spine_n && s_pgcount[next] == 0 && !s_fg_pending &&
                !epub_spine_page_count(s_epub, next, key, &tmp)) {
                if (s_mode == UI_READ && pg_idle_enough()) {
                    int cn = count_one_spine(next, key, handle);
                    if (pg_job_cancelled(handle, key) || !s_pgcount) {
                        xSemaphoreGive(s_draw_lock);
                        break;
                    }
                    if (cn > 0) {
                        s_pgcount[next] = (uint16_t)(cn > 65535 ? 65535 : cn);
                    }
                    xSemaphoreGive(s_draw_lock);
                    vTaskDelay(pdMS_TO_TICKS(20));
                    continue;
                }
            }

            /* —— 推进其它章：有缓存就读，无缓存则等空闲再解压一章 —— */
            if (s_pg_next >= s_spine_n) {
                s_pg_total = sum_page_counts();
                epub_save_book_pages(s_epub, key, s_pgcount, s_spine_n);
                s_pg_job = 0;
                xSemaphoreGive(s_draw_lock);
                ESP_LOGI(TAG, "book pages counted %d", s_pg_total);
                break;
            }

            int i = s_pg_next;
            if (i == cur && s_pgcount[i] > 0) {
                s_pg_next = i + 1;
                xSemaphoreGive(s_draw_lock);
                continue;
            }
            if (epub_spine_page_count(s_epub, i, key, &tmp) && tmp > 0) {
                s_pgcount[i] = (uint16_t)(tmp > 65535 ? 65535 : tmp);
                s_pg_next = i + 1;
                xSemaphoreGive(s_draw_lock);
                vTaskDelay(1);
                continue;
            }

            /* 无页表缓存：仅在阅读态且空闲时解压，目录/跳转时把 ZIP 留给用户选章 */
            if (s_mode != UI_READ || !pg_idle_enough() || s_fg_pending) {
                xSemaphoreGive(s_draw_lock);
                vTaskDelay(pdMS_TO_TICKS(120));
                continue;
            }
            int n = count_one_spine(i, key, handle);
            if (pg_job_cancelled(handle, key) || !s_pgcount) {
                xSemaphoreGive(s_draw_lock);
                break;
            }
            if (n > 0) {
                if (n > 65535) {
                    n = 65535;
                }
                s_pgcount[i] = (uint16_t)n;
                s_pg_next = i + 1;
            } else if (s_fg_pending) {
                /* 被打断：不推进 next，空闲后再试同一章 */
                xSemaphoreGive(s_draw_lock);
                vTaskDelay(pdMS_TO_TICKS(100));
                continue;
            } else {
                /* 空章或失败，跳过以免卡死 */
                s_pg_next = i + 1;
            }
            xSemaphoreGive(s_draw_lock);
            vTaskDelay(pdMS_TO_TICKS(80));
        }
        bool cancelled = job_control_should_cancel(s_pg_job_ctrl, handle);
        if (!cancelled && s_pg_request_key == job_key) {
            s_pg_request_key = 0;
        }
        job_control_finish(s_pg_job_ctrl, handle, !cancelled, cancelled ? -1 : 0);
        s_pg_job = 0;
        s_pg_busy = false;
        uint32_t pending = s_pg_request_key;
        if (pending != 0 && s_epub) {
            job_handle_t next_handle;
            if (job_control_start(s_pg_job_ctrl, 0, &next_handle)) {
                s_pg_job = pending;
                xTaskNotifyGive(s_pg_task);
            }
        }
    }
}

/* ------------------------------------------------------------------ */
/* TXT 后台索引：目录扫描 + 全书页表                                      */
/*  - 最低优先级，读卡在锁外、排版在锁内、每批 8 页让出 CPU              */
/*  - 自带独立窗口与文件句柄，不和前台抢页缓存                            */
/*  - 结果写 SD 缓存，下次打开秒开                                        */
/* ------------------------------------------------------------------ */

static void schedule_txt_index(void) {
    if (!s_idx_task || !s_idx_job || s_epub || !s_doc.open) {
        return;
    }
    job_snapshot_t snapshot;
    if (!job_control_snapshot(s_idx_job, &snapshot)) {
        return;
    }
    if (snapshot.state == JOB_STATE_IDLE || snapshot.state == JOB_STATE_CANCELLED ||
        snapshot.state == JOB_STATE_SUCCEEDED || snapshot.state == JOB_STATE_FAILED) {
        job_handle_t handle;
        if (!job_control_start(s_idx_job, 0, &handle)) {
            ESP_LOGW(TAG, "TXT index job not started");
            return;
        }
    }
    xTaskNotifyGive(s_idx_task);
}

/** 后台取绘制锁：超时轮询，书已切换就放弃。close_book 持锁等我们退出，不会互等。 */
static bool idx_lock(job_handle_t handle) {
    for (;;) {
        if (job_control_should_cancel(s_idx_job, handle) || !s_doc.open) {
            return false;
        }
        if (xSemaphoreTake(s_draw_lock, pdMS_TO_TICKS(50)) == pdTRUE) {
            if (job_control_should_cancel(s_idx_job, handle) || !s_doc.open) {
                xSemaphoreGive(s_draw_lock);
                return false;
            }
            return true;
        }
    }
}

typedef struct {
    txt_window_t* win;
    const txt_source_t* src;
    int count;
    bool truncated;
} toc_ctx_t;

static bool toc_emit(void* user, size_t line_off, const char* title, size_t title_len) {
    toc_ctx_t* c = (toc_ctx_t*)user;
    if (c->count >= s_chaps_cap) {
        int grow = s_chaps_cap < 64 ? 64 : s_chaps_cap * 2;
        if (grow > EPUB_TOC_MAX) grow = EPUB_TOC_MAX;
        if (c->count >= EPUB_TOC_MAX || !ensure_chaps_cap(grow)) {
            c->truncated = true;
            return false;
        }
    }
    txt_chapter_t* ch = &s_chaps[c->count];
    ch->offset = txt_window_u2s(c->win, c->src, (uint32_t)line_off);
    txt_toc_copy_title(ch->title, sizeof(ch->title), title, title_len);
    c->count++;
    s_chap_count = c->count; /* 单写者：先写内容再发布计数 */
    return true;
}

static void idx_scan_toc(txt_window_t* win, const txt_source_t* src, job_handle_t handle) {
    int64_t t0 = esp_timer_get_time();
    toc_ctx_t ctx = { .win = win, .src = src, .count = 0 };
    uint32_t lo = src->body;
    uint32_t span = src->size - src->body;
    while (lo < src->size) {
        if (job_control_should_cancel(s_idx_job, handle)) {
            return;
        }
        if (!txt_window_load(win, src, lo, true)) {
            return;
        }
        bool final = (win->hi + 4 >= src->size);
        if (!idx_lock(handle)) {
            return;
        }
        size_t done = txt_toc_scan(win->utf8, win->ulen, final, toc_emit, &ctx);
        xSemaphoreGive(s_draw_lock);
        if (ctx.truncated || final) {
            break;
        }
        uint32_t next = (done > 0) ? txt_window_u2s(win, src, (uint32_t)done) : win->hi;
        if (next <= lo) {
            next = win->hi; /* 整窗没有换行的超长行：整窗跳过 */
        }
        lo = next;
        s_toc_pct = span ? (int)(((uint64_t)(lo - src->body) * 100u) / span) : 100;
        job_control_set_progress(s_idx_job, handle, s_toc_pct);
        vTaskDelay(1);
    }
    if (job_control_should_cancel(s_idx_job, handle)) {
        return;
    }
    s_toc_pct = ctx.truncated ? -1 : 100;
    s_toc_scanning = false;
    if (!ctx.truncated) txt_toc_cache_save(src, s_chaps, ctx.count);
    else ESP_LOGW(TAG, "toc incomplete: capacity/memory limit after %d chapters", ctx.count);
    ESP_LOGI(TAG, "toc scan %d chapters %d ms", ctx.count, (int)((esp_timer_get_time() - t0) / 1000));
}

static void idx_count_pages(txt_window_t* win, const txt_source_t* src, job_handle_t handle) {
    if (!s_tpg) {
        s_tpg = (uint32_t*)heap_caps_malloc(
            sizeof(uint32_t) * (size_t)TXT_PAGES_MAX, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT
        );
        if (!s_tpg) {
            ESP_LOGW(TAG, "page table alloc failed");
            return;
        }
    }
    uint32_t span = src->size - src->body;
    for (int round = 0; round < 8; round++) {
        if (!idx_lock(handle)) {
            return;
        }
        uint32_t key = layout_key();
        bool ready = (s_txt_npages > 0 && s_tpg_key == key);
        xSemaphoreGive(s_draw_lock);
        if (ready) {
            return;
        }

        int n = 0;
        if (txt_pages_cache_load(src, key, s_tpg, TXT_PAGES_MAX, &n) && n > 0) {
            if (!idx_lock(handle)) {
                return;
            }
            if (layout_key() == key) {
                s_tpg_key = key;
                s_txt_npages = n;
                s_pg_pct = 100;
            }
            xSemaphoreGive(s_draw_lock);
            if (s_txt_npages > 0) {
                return;
            }
            continue; /* 期间字号变了，换指纹再来 */
        }

        int64_t t0 = esp_timer_get_time();
        s_pg_pct = 0;
        uint32_t off = src->body;
        n = 0;
        bool full = false;
        bool stale = false;
        if (!idx_lock(handle)) {
            return;
        }
        s_txt_npages = 0;
        s_tpg[n++] = off;
        xSemaphoreGive(s_draw_lock);
        while (off < src->size) {
            if (job_control_should_cancel(s_idx_job, handle)) {
                return;
            }
            /* 读卡在锁外；批内每页先看是否仍驻留，缺页就结束本批，锁内不读卡 */
            txt_window_ensure_seq(win, src, off, TXT_WIN_FWD_BG);
            if (!idx_lock(handle)) {
                return;
            }
            if (layout_key() != key) {
                xSemaphoreGive(s_draw_lock);
                stale = true;
                break;
            }
            reader_cfg_t view = view_cfg();
            int w = epd_rotated_display_width();
            int h = epd_rotated_display_height();
            for (int i = 0; i < 8 && off < src->size; i++) {
                if (i > 0 && (s_fg_pending || !txt_window_covers(win, src, off, TXT_WIN_BACK, TXT_WIN_FWD))) {
                    break; /* 前台在等锁，或下一页会缺页：让出 */
                }
                uint32_t next = txt_window_draw_page(win, src, NULL, off, w, h, &view);
                if (next <= off) {
                    next = src->size;
                }
                off = next;
                if (off >= src->size) {
                    break;
                }
                if (n >= TXT_PAGES_MAX) {
                    full = true;
                    break;
                }
                s_tpg[n++] = off;
            }
            xSemaphoreGive(s_draw_lock);
            if (full) {
                break;
            }
            s_pg_pct = span ? (int)(((uint64_t)(off - src->body) * 100u) / span) : 100;
            job_control_set_progress(s_idx_job, handle, s_pg_pct);
            vTaskDelay(1);
        }
        if (stale) {
            s_pg_pct = -1;
            continue;
        }
        if (full) {
            ESP_LOGW(TAG, "txt pages exceed %d, page jump disabled", TXT_PAGES_MAX);
            s_pg_pct = -1;
            return;
        }
        if (!idx_lock(handle)) {
            return;
        }
        bool same = (layout_key() == key);
        if (same) {
            s_tpg_key = key;
            s_txt_npages = n;
            s_pg_pct = 100;
        }
        xSemaphoreGive(s_draw_lock);
        txt_pages_cache_save(src, key, s_tpg, n);
        ESP_LOGI(TAG, "txt pages=%d %d ms", n, (int)((esp_timer_get_time() - t0) / 1000));
        if (same) {
            return;
        }
    }
}

static void txt_idx_task(void* arg) {
    (void)arg;
    for (;;) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        job_handle_t handle;
        if (!job_control_current(s_idx_job, &handle) || !job_control_begin(s_idx_job, handle)) {
            continue;
        }
        if (s_epub || !s_doc.open) {
            job_control_finish(s_idx_job, handle, false, -1);
            continue;
        }
        txt_source_t src = s_doc.src; /* 快照，不含指针 */
        txt_window_t* win = txt_window_create(&src, TXT_WIN_SPAN);
        if (win) {
            if (s_toc_scanning) {
                idx_scan_toc(win, &src, handle);
            }
            if (!job_control_should_cancel(s_idx_job, handle)) {
                idx_count_pages(win, &src, handle);
            }
            txt_window_destroy(win);
        } else {
            ESP_LOGW(TAG, "index window alloc failed");
        }
        bool cancelled = job_control_should_cancel(s_idx_job, handle);
        job_control_finish(s_idx_job, handle, win != NULL && !cancelled, win ? 0 : -2);
    }
}

static int ensure_epub_book_pages(void) {
    if (!s_epub || s_spine_n <= 0) {
        return 0;
    }
    uint32_t key = layout_key();
    if (s_pgcount && s_pg_key == key && s_pg_next >= s_spine_n && s_pg_total > 0) {
        return s_pg_total;
    }
    stop_pg_count();
    if (!s_pgcount || s_pg_key != key) {
        free(s_pgcount);
        s_pgcount = (uint16_t*)heap_caps_calloc(
            (size_t)s_spine_n, sizeof(uint16_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT
        );
        s_pg_key = key;
        s_pg_next = 0;
        s_pg_total = 0;
        if (s_pgcount && epub_load_book_pages(s_epub, key, s_pgcount, s_spine_n)) {
            s_pg_total = sum_page_counts();
            s_pg_next = s_spine_n;
            return s_pg_total;
        }
    }
    if (!s_pgcount) {
        return 0;
    }
    job_handle_t handle;
    if (!s_pg_job_ctrl || !job_control_start(s_pg_job_ctrl, 0, &handle) ||
        !job_control_begin(s_pg_job_ctrl, handle)) {
        return 0;
    }
    s_pg_job = key;
    while (s_pg_next < s_spine_n) {
        int n = count_one_spine(s_pg_next, key, handle);
        if (pg_job_cancelled(handle, key)) {
            job_control_finish(s_pg_job_ctrl, handle, false, -1);
            s_pg_job = 0;
            return 0;
        }
        if (n > 65535) {
            n = 65535;
        }
        s_pgcount[s_pg_next] = (uint16_t)n;
        s_pg_next++;
        if ((s_pg_next & 15) == 0) {
            vTaskDelay(1);
        }
    }
    s_pg_total = sum_page_counts();
    epub_save_book_pages(s_epub, key, s_pgcount, s_spine_n);
    job_control_finish(s_pg_job_ctrl, handle, true, 0);
    s_pg_job = 0;
    ESP_LOGI(TAG, "book pages=%d spines=%d", s_pg_total, s_spine_n);
    return s_pg_total;
}

static void enter_jump(jump_kind_t kind) {
    int page = 1, pages = 0, pct = 0;
    reading_pos(&page, &pages, &pct);
    s_jump_kind = kind;
    if (kind == JUMP_PCT) {
        s_jump_val = pct;
        s_jump_max = 100;
    } else {
        if (s_epub) {
            snprintf(s_status, sizeof(s_status), "正在统计全书页码");
            refresh_setup_row();
            pages = ensure_epub_book_pages();
            page = 1;
            if (s_pgcount && pages > 0) {
                page = 1 + s_pi;
                for (int i = 0; i < s_spine_i && i < s_spine_n; i++) {
                    page += s_pgcount[i];
                }
                if (page > pages) {
                    page = pages;
                }
            }
        } else if (!s_epub) {
            /* 大文件全书页表由后台统计，未就绪时不阻塞 UI，提示用进度跳转 */
            if (s_txt_npages <= 0) {
                if (s_pg_pct >= 0) {
                    snprintf(s_status, sizeof(s_status), "页码统计中 %d%%，可先用进度跳转", s_pg_pct);
                } else {
                    snprintf(s_status, sizeof(s_status), "页码尚未统计，可先用进度跳转");
                }
                refresh_setup_row();
                return;
            }
            pages = s_txt_npages;
            page = tpg_index(s_page_stack[s_page_idx]) + 1;
        }
        if (pages <= 0) {
            snprintf(s_status, sizeof(s_status), "无法分页");
            refresh_setup_row();
            return;
        }
        s_jump_val = page;
        s_jump_max = pages;
    }
    s_status[0] = 0;
    s_mode = UI_JUMP;
    draw_jump();
}

static void nudge_jump(int delta) {
    int lo = (s_jump_kind == JUMP_PAGE) ? 1 : 0;
    s_jump_val += delta;
    if (s_jump_val < lo) {
        s_jump_val = lo;
    }
    if (s_jump_val > s_jump_max) {
        s_jump_val = s_jump_max;
    }
    draw_jump();
}

static void apply_jump(void) {
    if (s_jump_kind == JUMP_PAGE) {
        int i = s_jump_val - 1;
        if (i < 0) {
            i = 0;
        }
        if (s_epub && s_pgcount && s_pg_total > 0) {
            int want = s_jump_val;
            if (want < 1) {
                want = 1;
            }
            if (want > s_pg_total) {
                want = s_pg_total;
            }
            int acc = 0;
            int spine = 0;
            int local = 0;
            for (int k = 0; k < s_spine_n; k++) {
                int n = s_pgcount[k];
                if (n <= 0) {
                    continue;
                }
                if (want <= acc + n) {
                    spine = k;
                    local = want - acc - 1;
                    break;
                }
                acc += n;
                spine = k;
            }
            snprintf(s_status, sizeof(s_status), "跳转中");
            draw_jump();
            if (spine != s_spine_i || !doc_ready()) {
                if (!load_epub_at(spine, +1) && !load_epub_at(spine, -1)) {
                    snprintf(s_status, sizeof(s_status), "跳转失败");
                    draw_jump();
                    return;
                }
            }
            if (s_npages <= 0) {
                bind_epub_pages(); /* 用户明确要页码，本章页表现算 */
            }
            if (s_npages <= 0) {
                snprintf(s_status, sizeof(s_status), "跳转失败");
                draw_jump();
                return;
            }
            if (local < 0) {
                local = 0;
            }
            if (local >= s_npages) {
                local = s_npages - 1;
            }
            s_pi = local;
            s_page_stack[0] = s_poff[local];
        } else if (!s_epub && s_tpg && s_txt_npages > 0) {
            if (i >= s_txt_npages) {
                i = s_txt_npages - 1;
            }
            s_page_stack[0] = s_tpg[i];
        }
        s_page_idx = 0;
    } else if (s_epub && s_spine_n > 0) {
        int pct = s_jump_val;
        double t = (pct / 100.0) * (double)s_spine_n;
        int spine = (int)t;
        if (spine >= s_spine_n) {
            spine = s_spine_n - 1;
        }
        double frac = t - (double)spine;
        if (pct >= 100) {
            spine = s_spine_n - 1;
            frac = 0.999;
        }
        snprintf(s_status, sizeof(s_status), "跳转中");
        draw_jump();
        if (!load_epub_at(spine, +1) && !load_epub_at(spine, -1)) {
            snprintf(s_status, sizeof(s_status), "跳转失败");
            draw_jump();
            return;
        }
        size_t off = (size_t)(frac * (double)doc_len());
        if (s_npages > 0) {
            int pick = 0;
            for (int k = 0; k < s_npages; k++) {
                if (s_poff[k] <= off) {
                    pick = k;
                }
            }
            s_pi = pick;
            s_page_stack[0] = s_poff[pick];
        } else {
            /* 页表未就绪：落到最近行首，O(1) */
            s_page_stack[0] = txt_doc_line_start(&s_doc, (uint32_t)off);
        }
        s_page_idx = 0;
    } else if (!s_epub && s_doc.open) {
        /* O(1)：目标字节 -> 最近行首（同步点）；页表就绪时用页表更准 */
        size_t b = doc_begin();
        size_t n = doc_len();
        size_t page;
        if (s_jump_val >= 100) {
            page = (s_tpg && s_txt_npages > 0) ? (size_t)s_tpg[s_txt_npages - 1]
                                               : (size_t)txt_doc_line_start(&s_doc, (uint32_t)n);
        } else {
            size_t target = b + (size_t)(((uint64_t)(n - b) * (uint64_t)s_jump_val) / 100u);
            if (s_tpg && s_txt_npages > 0) {
                page = (size_t)s_tpg[tpg_index(target)];
            } else {
                page = (size_t)txt_doc_line_start(&s_doc, (uint32_t)target);
            }
        }
        if (page < b || page >= n) {
            page = b;
        }
        s_page_stack[0] = page;
        s_page_idx = 0;
    }
    persist_book();
    s_mode = UI_READ;
    s_status[0] = 0;
    draw_read();
}

static bool menu_nudge(int dir) {
    if (dir == 0) {
        return false;
    }
    if (s_mode == UI_LIST) {
        if (s_book_count <= 0) {
            return false;
        }
        int prev = s_book_sel;
        s_book_sel = (s_book_sel + dir + s_book_count) % s_book_count;
        if (!move_arrow(prev, s_book_sel, s_book_count, true)) {
            draw_list();
        }
        return true;
    }
    if (s_mode == UI_FONTS) {
        if (s_font_count <= 0) {
            return false;
        }
        int prev = s_font_sel;
        s_font_sel = (s_font_sel + dir + s_font_count) % s_font_count;
        if (!move_arrow(prev, s_font_sel, s_font_count, true)) {
            draw_fonts();
        }
        return true;
    }
    if (s_mode == UI_SETUP) {
        int prev = s_setup_sel;
        s_setup_sel = (s_setup_sel + dir + READER_ITEM_COUNT) % READER_ITEM_COUNT;
        if (!move_arrow(prev, s_setup_sel, READER_ITEM_COUNT, true)) {
            draw_setup();
        }
        return true;
    }
    if (s_mode == UI_TOC) {
        if (s_chap_count <= 0) {
            return false;
        }
        int prev = s_toc_sel;
        s_toc_sel = (s_toc_sel + dir + s_chap_count) % s_chap_count;
        if (!move_arrow(prev, s_toc_sel, s_chap_count, true)) {
            draw_toc();
        }
        return true;
    }
    if (s_mode == UI_SYS) {
        int prev = s_sys_sel;
        s_sys_sel = (s_sys_sel + dir + SYS_COUNT) % SYS_COUNT;
        if (!move_arrow(prev, s_sys_sel, SYS_COUNT, true)) {
            draw_sys();
        }
        return true;
    }
    if (s_mode == UI_SAVER_SET) {
        int rows = 1 + s_saver_dir_n;
        if (rows < 1) {
            return false;
        }
        int prev = s_saver_sel;
        s_saver_sel = (s_saver_sel + dir + rows) % rows;
        if (!move_arrow(prev, s_saver_sel, rows, true)) {
            draw_saver_set();
        }
        return true;
    }
    return false;
}

/**
 * 长按连发加速：前约 2.5 秒故意慢（约 260ms/步），之后阶梯加快，
 * 按住更久时一步可跳多项，方便书多时快速定位。
 */
static int64_t s_hold_t0_us;
static int64_t s_hold_last_us;
static int s_hold_key = -1;

static void hold_accel_begin(int key) {
    s_hold_t0_us = esp_timer_get_time();
    s_hold_last_us = s_hold_t0_us;
    s_hold_key = key;
}

static bool hold_accel_ready(int key) {
    if (key != s_hold_key) {
        hold_accel_begin(key);
        return true;
    }
    int64_t now = esp_timer_get_time();
    int64_t held_ms = (now - s_hold_t0_us) / 1000;
    int gap_ms;
    if (held_ms < 2500) {
        gap_ms = 260;
    } else if (held_ms < 5000) {
        gap_ms = 130;
    } else if (held_ms < 8000) {
        gap_ms = 70;
    } else {
        gap_ms = 40;
    }
    if ((now - s_hold_last_us) / 1000 < gap_ms) {
        return false;
    }
    s_hold_last_us = now;
    return true;
}

static int hold_accel_steps(void) {
    int64_t held_ms = (esp_timer_get_time() - s_hold_t0_us) / 1000;
    if (held_ms >= 11000) {
        return 4;
    }
    if (held_ms >= 8500) {
        return 3;
    }
    if (held_ms >= 6500) {
        return 2;
    }
    return 1;
}

static bool menu_nudge_accel(int dir, int key, bool first) {
    if (first) {
        hold_accel_begin(key);
        return menu_nudge(dir);
    }
    if (!hold_accel_ready(key)) {
        return false;
    }
    int steps = hold_accel_steps();
    bool ok = false;
    for (int i = 0; i < steps; i++) {
        if (menu_nudge(dir)) {
            ok = true;
        }
    }
    return ok;
}

static bool on_key_locked(int key) {
    if (s_mode == UI_OPEN || s_mode == UI_PREPARE) return true;
    if (s_mode == UI_LIST) {
        if (key == BTN_UP || key == BTN_DOWN) {
            if (net_http_books_dirty()) {
                draw_list();
            }
            return menu_nudge(key == BTN_UP ? -1 : 1);
        }
        if (key == BTN_SELECT && s_book_count > 0) {
            const sdcard_book_t* b = &s_books[s_book_sel];
            if (!book_is_txt(b) && !book_is_epub(b) && !book_is_epb(b)) {
                snprintf(s_status, sizeof(s_status), "仅支持 TXT、EPUB 和 EPB");
                draw_list();
                return true;
            }
            s_open_book = *b;
            if (sys_radio_request(SYS_RADIO_SUSPEND, &s_prepare_request)) {
                s_mode = UI_PREPARE;
                snprintf(s_status, sizeof(s_status), "正在结束网络任务，长按SELECT取消");
            } else {
                snprintf(s_status, sizeof(s_status), "网络任务繁忙，请稍后重试");
            }
            draw_list();
            return true;
        }
    } else if (s_mode == UI_FONTS) {
        if (key == BTN_UP || key == BTN_DOWN) {
            return menu_nudge(key == BTN_UP ? -1 : 1);
        }
        if (key == BTN_SELECT && s_font_count > 0) {
            const sdcard_font_t* f = &s_fonts[s_font_sel];
            ESP_LOGI(TAG, "select font path=%s", f->path);
            snprintf(s_status, sizeof(s_status), "加载中 %s ...", f->name);
            draw_fonts();
            bool ok = font_render_load_file(f->path);
            ESP_LOGI(TAG, "font_render_load_file -> %s", ok ? "OK" : "FAIL");
            if (ok) {
                font_render_set_px(s_global.font_px);
                s_global.font_px = font_render_get_px();
                s_cfg.font_px = s_global.font_px;
                reader_cfg_save_global(&s_global);
                snprintf(
                    s_status, sizeof(s_status), "已选 %s @%dpx", font_render_name(),
                    font_render_get_px()
                );
            } else {
                snprintf(
                    s_status, sizeof(s_status), "加载失败(解析/栈/内存) 见串口 font_ft"
                );
            }
            s_show_font_tip = true;
            enter_sys();
            s_show_font_tip = false;
            return true;
        }
    } else if (s_mode == UI_SETUP) {
        if (key == BTN_UP || key == BTN_DOWN) {
            return menu_nudge(key == BTN_UP ? -1 : 1);
        }
        if (key == BTN_SELECT) {
            if (s_setup_sel == READER_ITEM_PAGE) {
                enter_jump(JUMP_PAGE);
                return true;
            }
            if (s_setup_sel == READER_ITEM_PCT) {
                enter_jump(JUMP_PCT);
                return true;
            }
            if (s_setup_sel == READER_ITEM_TOC) {
                s_mode = UI_TOC;
                draw_toc();
                return true;
            }
            if (s_setup_sel == READER_ITEM_SAVE) {
                s_global = s_cfg;
                s_global.offset = 0;
                s_global.font_px = font_render_get_px();
                reader_cfg_save_global(&s_global);
                snprintf(s_status, sizeof(s_status), "已写成默认");
                refresh_setup_row();
                return true;
            }
            if (s_setup_sel == READER_ITEM_REFRESH) {
                s_force_full = true;
                s_status[0] = 0;
                s_mode = UI_READ;
                draw_read();
                return true;
            }
            if (s_setup_sel == READER_ITEM_RESET) {
                uint32_t off = s_cfg.offset;
                s_cfg = s_global;
                s_cfg.offset = off;
                font_render_set_px(s_cfg.font_px);
                s_cfg.font_px = font_render_get_px();
                persist_book();
                snprintf(s_status, sizeof(s_status), "已恢复默认");
                draw_setup();
                return true;
            }
            /* 短按 SELECT：减小当前配置项 */
            cycle_setup(-1);
            snprintf(s_status, sizeof(s_status), "已改");
            refresh_setup_row();
            return true;
        }
    } else if (s_mode == UI_TOC) {
        if (key == BTN_UP || key == BTN_DOWN) {
            return menu_nudge(key == BTN_UP ? -1 : 1);
        }
        if (key == BTN_SELECT) {
            jump_chapter();
            return true;
        }
    } else if (s_mode == UI_SYS) {
        if (key == BTN_UP || key == BTN_DOWN) {
            return menu_nudge(key == BTN_UP ? -1 : 1);
        }
        if (key == BTN_SELECT) {
            if (s_sys_sel == SYS_FONT) {
                enter_fonts();
                return true;
            }
            if (s_sys_sel == SYS_ROTATE) {
                apply_rotation((s_global.rotation + 1) & 3);
                snprintf(s_status, sizeof(s_status), "已切换为%s", reader_cfg_rotation_name(s_global.rotation));
                draw_sys();
                return true;
            }
            if (s_sys_sel == SYS_DARK) {
                s_global.dark = s_global.dark ? 0 : 1;
                reader_cfg_save_global(&s_global);
                snprintf(
                    s_status, sizeof(s_status),
                    s_global.dark ? "全局深色已开" : "全局深色已关，跟随本书设置"
                );
                draw_sys();
                return true;
            }
            if (s_sys_sel == SYS_WIFI) {
                /* 按实际是否已 start 切换，避免「待启」时点按变成关偏好 */
                bool on = s_radio_request &&
                    (s_radio_request_kind == SYS_RADIO_WIFI_ON || s_radio_request_kind == SYS_RADIO_WIFI_OFF)
                    ? s_radio_request_kind != SYS_RADIO_WIFI_ON : !sys_radio_wifi_started();
                snprintf(s_status, sizeof(s_status), on ? "正在打开 Wi-Fi" : "正在关闭 Wi-Fi");
                draw_sys();
                if (s_rail_on) {
                    epd_poweroff();
                    s_rail_on = false;
                }
                s_radio_request_kind = on ? SYS_RADIO_WIFI_ON : SYS_RADIO_WIFI_OFF;
                bool ok = sys_radio_request(s_radio_request_kind, &s_radio_request);
                if (!ok) snprintf(s_status, sizeof(s_status), "无线任务繁忙，请稍后重试");
                draw_sys();
                return true;
            }
            if (s_sys_sel == SYS_SAVER) {
                enter_saver_set();
                return true;
            }
            if (s_sys_sel == SYS_BT) {
                bool on = s_radio_request &&
                    (s_radio_request_kind == SYS_RADIO_BT_ON || s_radio_request_kind == SYS_RADIO_BT_OFF)
                    ? s_radio_request_kind != SYS_RADIO_BT_ON : !sys_radio_bt_started();
                snprintf(s_status, sizeof(s_status), on ? "正在打开蓝牙" : "正在关闭蓝牙");
                draw_sys();
                if (s_rail_on) {
                    epd_poweroff();
                    s_rail_on = false;
                }
                s_radio_request_kind = on ? SYS_RADIO_BT_ON : SYS_RADIO_BT_OFF;
                bool ok = sys_radio_request(s_radio_request_kind, &s_radio_request);
                if (!ok) snprintf(s_status, sizeof(s_status), "无线任务繁忙，请稍后重试");
                draw_sys();
                return true;
            }
            if (s_sys_sel == SYS_PROV) {
                enter_prov();
                return true;
            }
            draw_sys();
            return true;
        }
    } else if (s_mode == UI_PROV) {
        maybe_refresh_prov();
        if (key == BTN_UP || key == BTN_DOWN || key == BTN_SELECT) {
            if (!s_epd_parked) {
                draw_prov();
            }
            return true;
        }
    } else if (s_mode == UI_SAVER) {
        if (key == BTN_SELECT) {
            leave_saver();
        } else if (key == BTN_UP) {
            switch_saver_image(-1);
        } else if (key == BTN_DOWN) {
            switch_saver_image(+1);
        }
        return true;
    } else if (s_mode == UI_SAVER_SET) {
        if (key == BTN_UP || key == BTN_DOWN) {
            return menu_nudge(key == BTN_UP ? -1 : 1);
        }
        if (key == BTN_SELECT) {
            if (s_saver_sel == 0) {
                bump_saver_minutes(-1);
                snprintf(s_status, sizeof(s_status), "已改");
                draw_saver_set();
                return true;
            }
            if (s_saver_sel > 0 && s_saver_sel <= s_saver_dir_n) {
                snprintf(s_saver_pick, sizeof(s_saver_pick), "%s", s_saver_dirs[s_saver_sel - 1]);
                sys_radio_saver_set(s_saver_pick, s_saver_min);
                snprintf(s_status, sizeof(s_status), "已选 %s", s_saver_pick);
                draw_saver_set();
            }
            return true;
        }
    } else if (s_mode == UI_JUMP) {
        if (key == BTN_UP) {
            nudge_jump(1);
            return true;
        }
        if (key == BTN_DOWN) {
            nudge_jump(-1);
            return true;
        }
        if (key == BTN_SELECT) {
            apply_jump();
            return true;
        }
    } else {
        if (key == BTN_SELECT) {
            /* 短按 SELECT：进入排版设置 */
            s_setup_sel = 0;
            s_status[0] = 0;
            s_mode = UI_SETUP;
            draw_setup();
            return true;
        }
        if (key == BTN_DOWN) {
            bind_epub_pages_if_ready();
            if (s_epub && s_npages > 0 && s_pi + 1 < s_npages) {
                s_pi++;
                s_page_idx = 0;
                s_page_stack[0] = s_poff[s_pi];
                draw_read();
                persist_book();
                return true;
            }
            /* 页表已到本章末页，或正文已画完：用户要的是下一章，优先解压 */
            if (s_epub && doc_ready() &&
                ((s_npages > 0 && s_pi + 1 >= s_npages) || s_next_offset >= doc_len() ||
                 s_next_offset <= s_page_stack[s_page_idx])) {
                if (!advance_epub_chapter(+1)) {
                    return false;
                }
                draw_read();
                persist_book();
                return true;
            }
            if (!doc_ready() || s_next_offset <= s_page_stack[s_page_idx] || s_next_offset >= doc_len()) {
                return false;
            }
            if (s_page_idx + 1 < MAX_PAGES) {
                s_page_idx++;
                s_page_stack[s_page_idx] = s_next_offset;
                draw_read();
                persist_book();
                return true;
            }
        }
        if (key == BTN_UP) {
            if (!doc_ready()) {
                return false;
            }
            bind_epub_pages_if_ready();
            if (s_epub && s_npages > 0 && s_pi > 0) {
                s_pi--;
                s_page_idx = 0;
                s_page_stack[0] = s_poff[s_pi];
                draw_read();
                persist_book();
                return true;
            }
            if (s_page_idx > 0) {
                s_page_idx--;
                draw_read();
                persist_book();
                return true;
            }
            size_t cur = s_page_stack[0];
            size_t prev = doc_page_before(cur);
            if (prev >= cur) {
                if (s_epub && s_spine_i > 0 && advance_epub_chapter(-1)) {
                    /* 上一章的最后一页：有页表直接取；没有就从章尾往前推一页 */
                    if (s_npages > 0) {
                        s_pi = s_npages - 1;
                        s_page_stack[0] = s_poff[s_pi];
                    } else {
                        size_t last = doc_page_before(doc_len());
                        s_page_stack[0] = last;
                    }
                    s_page_idx = 0;
                    draw_read();
                    persist_book();
                    return true;
                }
                return false;
            }
            s_page_stack[0] = prev;
            draw_read();
            persist_book();
            return true;
        }
    }
    return false;
}

static bool on_long_locked(int key) {
    if (s_mode == UI_PREPARE) {
        if (key == BTN_SELECT) {
            s_prepare_request = 0;
            sys_radio_resume(); /* Cancels both queued and pending SUSPEND requests. */
            s_mode = UI_LIST;
            snprintf(s_status, sizeof(s_status), "已取消打开");
            draw_list();
        }
        return true;
    }
    if (s_mode == UI_OPEN) {
        if (key == BTN_SELECT) {
            __atomic_store_n(&s_open_cancel, true, __ATOMIC_RELEASE);
            snprintf(s_status, sizeof(s_status), "正在取消，请稍候");
            draw_list();
        }
        return true;
    }
    if (s_mode == UI_PROV) {
        maybe_refresh_prov();
        if (key == BTN_SELECT) {
            leave_prov();
            return true;
        }
        return true;
    }
    if (s_mode == UI_JUMP) {
        if (key == BTN_SELECT) {
            s_mode = UI_SETUP;
            draw_setup();
            return true;
        }
        if (key == BTN_UP) {
            nudge_jump(1);
            return true;
        }
        if (key == BTN_DOWN) {
            nudge_jump(-1);
            return true;
        }
    }
    if (s_mode == UI_SYS && key == BTN_SELECT) {
        back_to_books();
        return true;
    }
    /* 设置菜单：长按 UP 调大当前项，长按 DOWN 才快速移动选项 */
    if (s_mode == UI_SETUP) {
        if (key == BTN_UP) {
            if (reader_cfg_is_action(s_setup_sel)) {
                return false;
            }
            cycle_setup(+1);
            snprintf(s_status, sizeof(s_status), "已改");
            refresh_setup_row();
            return true;
        }
        if (key == BTN_DOWN) {
            menu_nudge_accel(+1, key, true);
            return true;
        }
        if (key == BTN_SELECT) {
            leave_setup_to_read();
            return true;
        }
    }
    if (s_mode == UI_SAVER) {
        if (key == BTN_SELECT) {
            leave_saver();
        }
        return true;
    }
    if (s_mode == UI_SAVER_SET) {
        if (key == BTN_SELECT) {
            s_mode = UI_SYS;
            draw_sys();
            return true;
        }
        if (key == BTN_UP && s_saver_sel == 0) {
            bump_saver_minutes(+1);
            snprintf(s_status, sizeof(s_status), "已改");
            draw_saver_set();
            return true;
        }
        if (key == BTN_DOWN) {
            menu_nudge_accel(+1, key, true);
            return true;
        }
    }
    if (s_mode == UI_LIST && key == BTN_UP) {
        enter_saver();
        return true;
    }
    if ((key == BTN_UP || key == BTN_DOWN) && s_mode != UI_READ) {
        menu_nudge_accel(key == BTN_UP ? -1 : 1, key, true);
        return true;
    }
    if (s_mode == UI_TOC) {
        if (key == BTN_SELECT) {
            s_mode = UI_SETUP;
            draw_setup();
            return true;
        }
        return true;
    }
    if (key == BTN_SELECT) {
        if (s_mode == UI_LIST) {
            enter_sys();
            return true;
        }
        if (s_mode == UI_FONTS) {
            enter_sys();
            return true;
        }
        if (s_mode == UI_READ) {
            /* 长按 SELECT：退出阅读回书单 */
            close_book();
            back_to_books();
            return true;
        }
        return false;
    }
    if (key == BTN_UP) {
        apply_font_change(+1);
        return true;
    }
    if (key == BTN_DOWN) {
        apply_font_change(-1);
        return true;
    }
    return false;
}

void book_ui_poll(void) {
    if (!owner_task_ok("book_ui_poll")) return;
    if (s_draw_lock && xSemaphoreTake(s_draw_lock, 0) != pdTRUE) return;
    if (s_bookmark_dirty && doc_ready() && esp_timer_get_time() >= s_bookmark_retry_us) {
        persist_book();
    }
    if (s_mode == UI_PREPARE && s_prepare_request) {
        bool completed = false, ok = false;
        bool known = sys_radio_request_result(s_prepare_request, &completed, &ok);
        if (!known || completed) {
            s_prepare_request = 0;
            if (!known || !ok) {
                s_mode = UI_LIST;
                snprintf(s_status, sizeof(s_status), "网络任务未结束，请稍后重试");
                sys_radio_resume();
                draw_list();
            } else if (book_is_epb(&s_open_book)) {
                if (!start_epb_open(&s_open_book)) {
                    s_mode = UI_LIST;
                    sys_radio_resume();
                    draw_list();
                }
            } else {
                bool opened = book_is_epub(&s_open_book) ? open_epub(&s_open_book) : open_txt(&s_open_book);
                s_mode = opened ? UI_READ : UI_LIST;
                if (opened) draw_read();
                else { sys_radio_resume(); draw_list(); }
            }
        }
    }
    if (s_mode == UI_OPEN) {
        if (__atomic_load_n(&s_open_done, __ATOMIC_ACQUIRE)) {
            bool cancelled = __atomic_load_n(&s_open_cancel, __ATOMIC_ACQUIRE);
            epb_book_t* result = s_open_result;
            s_open_result = NULL;
            __atomic_store_n(&s_open_done, false, __ATOMIC_RELAXED);
            if (cancelled || !result) {
                if (result) epb_close(result);
                s_mode = UI_LIST;
                snprintf(s_status, sizeof(s_status), cancelled ? "已取消打开" : "EPB失败:%.96s", s_open_error);
                sys_radio_resume();
                draw_list();
            } else {
                s_epb = result;
                if (attach_epb(&s_open_book)) {
                    s_mode = UI_READ;
                    draw_read();
                } else {
                    s_mode = UI_LIST;
                    sys_radio_resume();
                    draw_list();
                }
            }
        } else {
            uint32_t pct = __atomic_load_n(&s_open_progress, __ATOMIC_RELAXED);
            int64_t now = esp_timer_get_time();
            if ((int)pct != s_open_shown_pct && now - s_open_last_draw >= 1500000 &&
                !__atomic_load_n(&s_open_cancel, __ATOMIC_ACQUIRE)) {
                s_open_shown_pct = (int)pct;
                s_open_last_draw = now;
                snprintf(s_status, sizeof(s_status), "%s %u%%，长按SELECT取消",
                    __atomic_load_n(&s_open_phase, __ATOMIC_RELAXED) == EPB_OPEN_PHASE_VERIFY
                    ? "校验中" : "准备正文", (unsigned)pct);
                draw_list();
            }
        }
    }
    maybe_refresh_prov();
    sys_radio_snapshot_t radio;
    sys_radio_snapshot(&radio);
    if (s_radio_request) {
        bool completed = false, ok = false;
        if (!sys_radio_request_result(s_radio_request, &completed, &ok) || completed) {
            s_radio_request = 0;
            if (s_mode == UI_SYS) {
                snprintf(s_status, sizeof(s_status), "%s", ok ? radio.wifi_text : "操作未完成，请重试");
                draw_sys();
            }
        }
    }
    if (s_radio_seen != radio.state_seq) {
        s_radio_seen = radio.state_seq;
        if (s_mode == UI_SYS && !s_radio_request) {
            snprintf(s_status, sizeof(s_status), "%s", radio.wifi_text);
            draw_sys();
        }
    }
    if (s_draw_lock) xSemaphoreGive(s_draw_lock);
}

static void fg_lock(void) {
    if (s_draw_lock) {
        s_last_input_tick = xTaskGetTickCount();
        if (s_mode == UI_LIST) {
            saver_idle_timer_start();
        }
        s_fg_pending = true;
        xSemaphoreTake(s_draw_lock, portMAX_DELAY);
        s_fg_pending = false;
    }
}

bool book_ui_on_key(int key) {
    if (!owner_task_ok("book_ui_on_key")) {
        return false;
    }
    fg_lock();
    maybe_refresh_prov();
    if (s_mode == UI_LIST && net_http_books_dirty()) {
        draw_list();
    }
    bool ok = on_key_locked(key);
    if (s_draw_lock) {
        xSemaphoreGive(s_draw_lock);
    }
    return ok;
}

bool book_ui_on_repeat(int key) {
    if (!owner_task_ok("book_ui_on_repeat")) {
        return false;
    }
    if (key != BTN_UP && key != BTN_DOWN) {
        return false;
    }
    if (s_mode == UI_READ || s_mode == UI_SAVER || (s_mode == UI_LIST && key == BTN_UP)) {
        return false;
    }
    fg_lock();
    bool ok = false;
    if (s_mode == UI_JUMP) {
        nudge_jump((key == BTN_UP ? 1 : -1) * (s_jump_kind == JUMP_PCT ? 5 : 10));
        ok = true;
    } else if (s_mode == UI_SETUP) {
        if (key == BTN_UP) {
            if (!reader_cfg_is_action(s_setup_sel)) {
                cycle_setup(+1);
                snprintf(s_status, sizeof(s_status), "已改");
                refresh_setup_row();
                ok = true;
            }
        } else {
            ok = menu_nudge_accel(+1, key, false);
        }
    } else if (s_mode == UI_SAVER_SET && s_saver_sel == 0 && key == BTN_UP) {
        bump_saver_minutes(+1);
        snprintf(s_status, sizeof(s_status), "已改");
        draw_saver_set();
        ok = true;
    } else {
        ok = menu_nudge_accel(key == BTN_UP ? -1 : 1, key, false);
    }
    if (s_draw_lock) {
        xSemaphoreGive(s_draw_lock);
    }
    return ok;
}

bool book_ui_on_long_key(int key) {
    if (!owner_task_ok("book_ui_on_long_key")) {
        return false;
    }
    fg_lock();
    bool ok = on_long_locked(key);
    if (s_draw_lock) {
        xSemaphoreGive(s_draw_lock);
    }
    return ok;
}

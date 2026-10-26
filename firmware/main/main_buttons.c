/**
 * @file main_buttons.c
 * @brief 三键书单 + TXT 阅读器入口。
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <driver/uart.h>
#include <driver/uart_vfs.h>
#include <esp_heap_caps.h>
#include <esp_log.h>
#include <esp_pm.h>
#include <freertos/FreeRTOS.h>
#include <freertos/idf_additions.h>
#include <freertos/task.h>
#include <sdkconfig.h>

#include "epdiy.h"
#include "epd_highlevel.h"

#include "board_seller_v7.h"
#include "book_ui.h"
#include "buttons_adc.h"
#include "display_ed103tc2.h"
#include "reader_runtime.h"
#include "storage_txn.h"
#include "net_http.h"
#include "sdcard_fs.h"
#include "sys_radio.h"

#if CONFIG_BT_NIMBLE_ENABLED
#include "esp_bt.h"
#endif

static const char* TAG = "reader";

static EpdiyHighlevelState hl;
static int g_temperature = 22;

static void log_stack_watermark(const char* task) {
    ESP_LOGI(TAG, "%s stack minimum free=%u bytes", task, (unsigned)uxTaskGetStackHighWaterMark(NULL));
}

static void storage_maintenance_task(void* arg) {
    (void)arg;
    vTaskDelay(pdMS_TO_TICKS(30000));
    for (;;) {
        /* An active book/transfer pins caches. Retry later instead of losing
         * the only maintenance opportunity 30 seconds after boot. */
        if (sdcard_fs_is_mounted()) {
            storage_txn_maintain(sdcard_fs_mount_point(), 32ULL * 1024ULL * 1024ULL, NULL, NULL);
        }
        log_stack_watermark("storage_maint");
        vTaskDelay(pdMS_TO_TICKS(5 * 60 * 1000));
    }
}

static void ota_confirm_task(void* arg) {
    (void)arg;
    net_http_confirm_ota();
    vTaskDelete(NULL);
}

static void on_press(buttons_id_t id, void* user) {
    (void)user;
    ESP_LOGI(TAG, "short %s", buttons_id_name(id));
    if (!reader_runtime_post_button((int)id, READER_GESTURE_PRESS)) {
        ESP_LOGW(TAG, "input queue full: short %s", buttons_id_name(id));
    }
}

static void on_long_press(buttons_id_t id, void* user) {
    (void)user;
    ESP_LOGI(TAG, "long %s", buttons_id_name(id));
    if (!reader_runtime_post_button((int)id, READER_GESTURE_LONG_PRESS)) {
        ESP_LOGW(TAG, "input queue full: long %s", buttons_id_name(id));
    }
}

static void on_repeat(buttons_id_t id, void* user) {
    (void)user;
    reader_runtime_post_button((int)id, READER_GESTURE_REPEAT);
}

/*
 * 串口按键注入（调试用）：UART0 收到 u/d/s 视为短按 UP/DOWN/SELECT，U/D/S 视为长按。
 * 方便在电脑上脚本化复现问题，不影响物理按键。
 */
static void serial_keys_task(void* arg) {
    (void)arg;
    if (uart_driver_install(UART_NUM_0, 512, 0, 0, NULL, 0) != ESP_OK) {
        ESP_LOGW(TAG, "serial keys: uart driver not installed");
        vTaskDeleteWithCaps(NULL);
        return;
    }
    uart_vfs_dev_use_driver(UART_NUM_0);
    TickType_t last_stack_log = xTaskGetTickCount();
    for (;;) {
        uint8_t c = 0;
        int n = uart_read_bytes(UART_NUM_0, &c, 1, portMAX_DELAY);
        if (n != 1) {
            continue;
        }
        buttons_id_t id = BTN_NONE;
        bool long_press = false;
        switch (c) {
        case 'u': id = BTN_UP; break;
        case 'd': id = BTN_DOWN; break;
        case 's': id = BTN_SELECT; break;
        case 'U': id = BTN_UP; long_press = true; break;
        case 'D': id = BTN_DOWN; long_press = true; break;
        case 'S': id = BTN_SELECT; long_press = true; break;
        default: break;
        }
        if (id == BTN_NONE) {
            continue;
        }
        ESP_LOGI(TAG, "serial %s %s", long_press ? "long" : "short", buttons_id_name(id));
        reader_gesture_t gesture = long_press ? READER_GESTURE_LONG_PRESS : READER_GESTURE_PRESS;
        if (!reader_runtime_post_button((int)id, gesture)) {
            ESP_LOGW(TAG, "input queue full: serial %s", buttons_id_name(id));
        }
        if (xTaskGetTickCount() - last_stack_log >= pdMS_TO_TICKS(60000)) {
            log_stack_watermark("serial_keys");
            last_stack_log = xTaskGetTickCount();
        }
    }
}

/*
 * 初始化放在 PSRAM 栈的任务里跑：FreeType 加载字体需要 ~20KB 栈，
 * 若留在 main 任务就得把 main 栈开到 48KB，而 main 栈只能在内部 RAM，
 * 会挤掉 BLE/Wi-Fi 所需的内部内存。app_main 返回后 IDF 会回收 main 任务栈。
 */
static void reader_task(void* arg) {
    (void)arg;
    ESP_LOGI(TAG, "book reader start");

    /* No input producers exist yet, so an allocation failure can leave the
     * system safely idle without starting display/font background work. */
    if (!reader_runtime_init()) {
        ESP_LOGE(TAG, "reader_runtime_init failed");
        vTaskDeleteWithCaps(NULL);
        return;
    }

#if CONFIG_PM_ENABLE
    esp_pm_config_t pm = {
        .max_freq_mhz = 240,
        .min_freq_mhz = 240,
        .light_sleep_enable = false,
    };
    ESP_ERROR_CHECK(esp_pm_configure(&pm));
#endif

#if CONFIG_BT_NIMBLE_ENABLED
    /* S3 无经典蓝牙；尽早归还控制器里经典模式预留，增大片内连续块（不占用阅读水位）。 */
    {
        esp_err_t rel = esp_bt_controller_mem_release(ESP_BT_MODE_CLASSIC_BT);
        ESP_LOGI(TAG, "classic BT mem_release: %s", esp_err_to_name(rel));
    }
#endif
    /*
     * 在 epd_init 之前握住 120KB 连续 INTERNAL，专供冷启动 BluFi。
     * 开大书前会 release，不压阅读水位；读后再配网仍可能失败（重启即可）。
     */
    sys_radio_blufi_hold_acquire();

    /* 复位后尽早拉低 PWR_EN，避免未进 epd_init 前白灯已亮 */
    board_seller_v7_force_poweroff();

    /* S3 LCD 路径实际只用 1K LUT；64K 白占 ~63KB 连续 INTERNAL，挤掉 BluFi。
     * 勿用 EPD_FEED_QUEUE_8：本屏 LCD bounce 路径会卡死在 epd_prep（task WDT）。 */
    epd_init(&epd_board_seller_v7, &ED103TC2, EPD_LUT_1K);
#ifdef CONFIG_APP_VCOM_MV
    epd_set_vcom(CONFIG_APP_VCOM_MV);
#else
    epd_set_vcom(1230);
#endif
    hl = epd_hl_init(EPD_BUILTIN_WAVEFORM);
    epd_set_rotation(EPD_ROT_LANDSCAPE);
    g_temperature = (int)epd_ambient_temperature();

    if (!sdcard_fs_mount()) {
        ESP_LOGE(TAG, "SD mount failed");
    } else {
        storage_txn_maintain(sdcard_fs_mount_point(), 0, NULL, NULL);
    }

    if (!book_ui_init(&hl, g_temperature)) {
        ESP_LOGE(TAG, "book_ui_init failed");
        epd_poweroff();
        epd_deinit();
        free(hl.front_fb);
        free(hl.back_fb);
        free(hl.difference_fb);
        free(hl.dirty_lines);
        free(hl.dirty_columns);
        memset(&hl, 0, sizeof(hl));
        sdcard_fs_unmount();
        sys_radio_blufi_hold_release();
        reader_runtime_deinit();
        board_seller_v7_force_poweroff();
        vTaskDeleteWithCaps(NULL);
        return;
    }
    if (xTaskCreate(ota_confirm_task, "ota_confirm", 3072, NULL, 6, NULL) != pdPASS) {
        ESP_LOGW(TAG, "OTA health confirmation task not started");
    }
    if (xTaskCreateWithCaps(
        storage_maintenance_task, "storage_maint", 16 * 1024, NULL, 1, NULL,
        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT
    ) != pdPASS) {
        ESP_LOGW(TAG, "storage maintenance task not started");
    }

    buttons_adc_config_t cfg = {
        .on_press = on_press,
        .on_long_press = on_long_press,
        .on_repeat = on_repeat,
        .on_release = NULL,
        .user = NULL,
    };
    if (!buttons_adc_start(&cfg)) {
        ESP_LOGE(TAG, "buttons_adc_start failed");
    }
    if (xTaskCreateWithCaps(
        serial_keys_task, "serial_keys", 128 * 1024, NULL, 5, NULL, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT
    ) != pdPASS) {
        ESP_LOGW(TAG, "serial keys task not started");
    }
    ESP_LOGI(
        TAG, "ready: heap int=%uKB psram=%uKB",
        (unsigned)(heap_caps_get_free_size(MALLOC_CAP_INTERNAL) / 1024),
        (unsigned)(heap_caps_get_free_size(MALLOC_CAP_SPIRAM) / 1024)
    );
    log_stack_watermark("reader after init");
    reader_runtime_run();
}

void app_main(void) {
    /* 比 reader 任务更早拉低高压使能，缩短复位后白灯窗口 */
    board_seller_v7_force_poweroff();

    BaseType_t ok = xTaskCreateWithCaps(
        reader_task, "reader", 64 * 1024, NULL, 5, NULL, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT
    );
    if (ok != pdPASS) {
        ESP_LOGE(TAG, "reader task not started; leaving high voltage off");
        board_seller_v7_force_poweroff();
    }
}

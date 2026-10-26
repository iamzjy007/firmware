/**
 * @file buttons_adc.c
 * @brief 卖家板 IO19 电阻分压三键扫描（ESP-IDF oneshot ADC）。
 *
 * 首次按下会按 raw 聚类自动标定三档（低=UP，中=DOWN，高=SELECT）；
 * 标定前落在空档的按压也会上报，避免“没反应”。
 */
#include "buttons_adc.h"

#include <stdlib.h>
#include <sdkconfig.h>
#include <esp_adc/adc_oneshot.h>
#include <esp_heap_caps.h>
#include <esp_log.h>
#include <freertos/FreeRTOS.h>
#include <freertos/idf_additions.h>
#include <freertos/task.h>

static const char* TAG = "buttons_adc";

#define CLUSTER_TOL 220
#define MAX_CLUSTERS 3

static adc_oneshot_unit_handle_t s_adc;
static adc_channel_t s_channel;
static adc_unit_t s_unit;
static bool s_started;
static int s_last_raw = -1;
static buttons_id_t s_current = BTN_NONE;
static buttons_adc_config_t s_cfg;

/* 已学到的按键中心值（升序），对应 UP / DOWN / SELECT */
static int s_centroid[MAX_CLUSTERS] = {
    917,  /* 按键3 → UP */
    1883, /* 按键2 → DOWN */
    2629, /* 按键1 → SELECT */
};
static int s_n_centroids = MAX_CLUSTERS;

const char* buttons_id_name(buttons_id_t id) {
    switch (id) {
        case BTN_UP:
            return "UP";
        case BTN_DOWN:
            return "DOWN";
        case BTN_SELECT:
            return "SELECT";
        default:
            return "NONE";
    }
}

int buttons_adc_last_raw(void) {
    return s_last_raw;
}

buttons_id_t buttons_adc_current(void) {
    return s_current;
}

static int cmp_int(const void* a, const void* b) {
    return (*(const int*)a) - (*(const int*)b);
}

static void resort_centroids(void) {
    if (s_n_centroids > 1) {
        qsort(s_centroid, (size_t)s_n_centroids, sizeof(int), cmp_int);
    }
}

static buttons_id_t id_for_centroid_index(int idx) {
    /* 按电压从低到高：UP / DOWN / SELECT；不足三档时仍按序映射 */
    static const buttons_id_t map3[3] = { BTN_UP, BTN_DOWN, BTN_SELECT };
    if (idx < 0 || idx >= s_n_centroids) {
        return BTN_NONE;
    }
    if (s_n_centroids == 1) {
        return BTN_SELECT;
    }
    if (s_n_centroids == 2) {
        return idx == 0 ? BTN_UP : BTN_SELECT;
    }
    return map3[idx];
}

static buttons_id_t classify_learned(int raw) {
    if (s_n_centroids == 0) {
        return BTN_NONE;
    }
    int best = 0;
    int best_d = abs(raw - s_centroid[0]);
    for (int i = 1; i < s_n_centroids; i++) {
        int d = abs(raw - s_centroid[i]);
        if (d < best_d) {
            best_d = d;
            best = i;
        }
    }
    if (best_d > CLUSTER_TOL * 2) {
        return BTN_NONE;
    }
    return id_for_centroid_index(best);
}

static buttons_id_t classify_fixed(int raw) {
    /* 连续三段，无空隙；idle 以下一律算按下 */
    if (raw >= CONFIG_BUTTONS_ADC_IDLE_MIN) {
        return BTN_NONE;
    }
    if (raw <= CONFIG_BUTTONS_ADC_BTN1_MAX) {
        return BTN_UP;
    }
    if (raw <= CONFIG_BUTTONS_ADC_BTN2_MAX) {
        return BTN_DOWN;
    }
    return BTN_SELECT;
}

static buttons_id_t classify(int raw) {
    if (raw >= CONFIG_BUTTONS_ADC_IDLE_MIN) {
        return BTN_NONE;
    }
    buttons_id_t learned = classify_learned(raw);
    if (learned != BTN_NONE) {
        return learned;
    }
    return classify_fixed(raw);
}

static void learn_centroid(int raw) {
    for (int i = 0; i < s_n_centroids; i++) {
        if (abs(raw - s_centroid[i]) <= CLUSTER_TOL) {
            /* 滑动平均，贴近实测 */
            s_centroid[i] = (s_centroid[i] * 3 + raw) / 4;
            resort_centroids();
            return;
        }
    }
    if (s_n_centroids < MAX_CLUSTERS) {
        s_centroid[s_n_centroids++] = raw;
        resort_centroids();
        ESP_LOGI(TAG, "learned centroid[%d]=%d  (n=%d)", s_n_centroids - 1, raw, s_n_centroids);
        for (int i = 0; i < s_n_centroids; i++) {
            ESP_LOGI(
                TAG, "  -> %s @ raw~%d", buttons_id_name(id_for_centroid_index(i)), s_centroid[i]
            );
        }
    }
}

static bool gpio_to_adc(int gpio, adc_unit_t* unit, adc_channel_t* channel) {
    return adc_oneshot_io_to_channel(gpio, unit, channel) == ESP_OK;
}

static void buttons_task(void* arg) {
    (void)arg;
    buttons_id_t stable = BTN_NONE;
    buttons_id_t pending = BTN_NONE;
    TickType_t pending_since = 0;
    const TickType_t debounce_ticks = pdMS_TO_TICKS(CONFIG_BUTTONS_ADC_DEBOUNCE_MS);
    const TickType_t long_ticks = pdMS_TO_TICKS(CONFIG_BUTTONS_ADC_LONG_PRESS_MS);
    int last_logged_raw = -10000;

    bool waiting_short = false;
    bool long_fired = false;
    TickType_t hold_since = 0;
    TickType_t last_repeat = 0;
    buttons_id_t hold_id = BTN_NONE;
    const TickType_t repeat_ticks = pdMS_TO_TICKS(40);
    TickType_t last_stack_log = xTaskGetTickCount();

    ESP_LOGI(
        TAG,
        "scan GPIO%d every %dms; idle>=%d; UP<=%d(~key3) DOWN<=%d(~key2) else SELECT(~key1); long=%dms",
        CONFIG_BUTTONS_ADC_GPIO, CONFIG_BUTTONS_ADC_SAMPLE_MS, CONFIG_BUTTONS_ADC_IDLE_MIN,
        CONFIG_BUTTONS_ADC_BTN1_MAX, CONFIG_BUTTONS_ADC_BTN2_MAX, CONFIG_BUTTONS_ADC_LONG_PRESS_MS
    );
    ESP_LOGI(TAG, "seeded centroids: UP~%d DOWN~%d SELECT~%d", s_centroid[0], s_centroid[1], s_centroid[2]);

    while (1) {
        int raw = 0;
        esp_err_t err = adc_oneshot_read(s_adc, s_channel, &raw);
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "adc read failed: %s", esp_err_to_name(err));
            vTaskDelay(pdMS_TO_TICKS(100));
            continue;
        }

        s_last_raw = raw;

#ifdef CONFIG_BUTTONS_ADC_LOG_RAW
        if (raw - last_logged_raw > CONFIG_BUTTONS_ADC_RAW_LOG_DELTA ||
            last_logged_raw - raw > CONFIG_BUTTONS_ADC_RAW_LOG_DELTA) {
            ESP_LOGI(TAG, "raw=%d  class=%s", raw, buttons_id_name(classify(raw)));
            last_logged_raw = raw;
        }
#endif

        buttons_id_t now = classify(raw);
        TickType_t t = xTaskGetTickCount();

        if (now != pending) {
            pending = now;
            pending_since = t;
        } else if ((t - pending_since) >= debounce_ticks && now != stable) {
            buttons_id_t prev = stable;
            stable = now;
            s_current = stable;

            if (prev != BTN_NONE && stable == BTN_NONE) {
                /* 松开 */
                if (waiting_short && !long_fired) {
                    ESP_LOGI(TAG, "SHORT %s  (raw=%d)", buttons_id_name(prev), raw);
                    if (s_cfg.on_press) {
                        s_cfg.on_press(prev, s_cfg.user);
                    }
                }
                waiting_short = false;
                long_fired = false;
                hold_id = BTN_NONE;
                if (s_cfg.on_release) {
                    s_cfg.on_release(prev, s_cfg.user);
                }
                ESP_LOGI(TAG, "RELEASE %s  (raw=%d)", buttons_id_name(prev), raw);
            } else if (stable != BTN_NONE) {
                learn_centroid(raw);
                stable = classify(raw);
                s_current = stable;
                waiting_short = true;
                long_fired = false;
                hold_since = t;
                hold_id = stable;
                ESP_LOGI(TAG, "HOLD %s  (raw=%d)", buttons_id_name(stable), raw);
            }
        }

        /* 长按检测（按住中） */
        if (stable != BTN_NONE && waiting_short && !long_fired && hold_id == stable) {
            if ((t - hold_since) >= long_ticks) {
                long_fired = true;
                waiting_short = false;
                last_repeat = t;
                ESP_LOGI(TAG, "LONG %s  (raw=%d)", buttons_id_name(stable), raw);
                if (s_cfg.on_long_press) {
                    s_cfg.on_long_press(stable, s_cfg.user);
                } else if (s_cfg.on_press) {
                    /* 未注册长按回调时，长按也当短按，避免无响应 */
                    s_cfg.on_press(stable, s_cfg.user);
                }
            }
        }

        if (long_fired && hold_id == stable && (stable == BTN_UP || stable == BTN_DOWN)
            && (t - last_repeat) >= repeat_ticks) {
            last_repeat = t;
            if (s_cfg.on_repeat) {
                s_cfg.on_repeat(stable, s_cfg.user);
            }
        }

        vTaskDelay(pdMS_TO_TICKS(CONFIG_BUTTONS_ADC_SAMPLE_MS));
        if (xTaskGetTickCount() - last_stack_log >= pdMS_TO_TICKS(60000)) {
            ESP_LOGI(TAG, "stack minimum free=%u bytes", (unsigned)uxTaskGetStackHighWaterMark(NULL));
            last_stack_log = xTaskGetTickCount();
        }
    }
}

bool buttons_adc_start(const buttons_adc_config_t* cfg) {
    if (s_started) {
        return true;
    }
    if (cfg) {
        s_cfg = *cfg;
    } else {
        s_cfg = (buttons_adc_config_t){ 0 };
    }

    if (!gpio_to_adc(CONFIG_BUTTONS_ADC_GPIO, &s_unit, &s_channel)) {
        ESP_LOGE(TAG, "GPIO%d is not an ADC pin", CONFIG_BUTTONS_ADC_GPIO);
        return false;
    }

    adc_oneshot_unit_init_cfg_t unit_cfg = {
        .unit_id = s_unit,
        .ulp_mode = ADC_ULP_MODE_DISABLE,
    };
    esp_err_t err = adc_oneshot_new_unit(&unit_cfg, &s_adc);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "ADC unit creation failed: %s", esp_err_to_name(err));
        return false;
    }

    adc_oneshot_chan_cfg_t chan_cfg = {
        .bitwidth = ADC_BITWIDTH_12,
        .atten = ADC_ATTEN_DB_12,
    };
    err = adc_oneshot_config_channel(s_adc, s_channel, &chan_cfg);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "ADC channel configuration failed: %s", esp_err_to_name(err));
        adc_oneshot_del_unit(s_adc);
        s_adc = NULL;
        return false;
    }

    /* Callbacks now enqueue commands rather than decompress/layout books.
     * Keep the existing PSRAM budget until real stack-watermark measurements
     * cover ADC/logging error paths; do not guess a smaller safe size. */
    BaseType_t ok = xTaskCreateWithCaps(
        buttons_task, "buttons_adc", 160 * 1024, NULL, 5, NULL, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT
    );
    if (ok != pdPASS) {
        ESP_LOGE(TAG, "failed to create task");
        adc_oneshot_del_unit(s_adc);
        s_adc = NULL;
        return false;
    }
    s_started = true;
    ESP_LOGI(TAG, "started on GPIO%d (ADC unit %d ch %d)", CONFIG_BUTTONS_ADC_GPIO, (int)s_unit, (int)s_channel);
    return true;
}

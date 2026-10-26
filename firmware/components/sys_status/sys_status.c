/**
 * @file sys_status.c
 * @brief 状态栏时间与电池（ADC1，默认可配置 GPIO）。
 *
 * 卖家 V7：按键在 GPIO19=ADC2，电池分压可用 ADC1（默认 GPIO3），互不抢 unit。
 * 分压按常见 1:1（读数×2）估算；无硬件时显示 --%。
 */
#include "sys_status.h"

#include <math.h>
#include <stdio.h>
#include <string.h>
#include <sys/time.h>
#include <time.h>

#include <esp_adc/adc_cali.h>
#include <esp_adc/adc_cali_scheme.h>
#include <esp_adc/adc_oneshot.h>
#include <esp_log.h>
#include <esp_timer.h>
#include <sdkconfig.h>

static const char* TAG = "sys_status";

#ifndef CONFIG_SYS_STATUS_BATTERY_GPIO
#define CONFIG_SYS_STATUS_BATTERY_GPIO 3
#endif

#ifndef CONFIG_SYS_STATUS_BATTERY_ENABLE
#define CONFIG_SYS_STATUS_BATTERY_ENABLE 1
#endif

static adc_oneshot_unit_handle_t s_adc;
static adc_cali_handle_t s_cali;
static adc_channel_t s_chan;
static bool s_batt_ok;

static int voltage_to_percent(float volts) {
    if (volts >= 4.20f) {
        return 100;
    }
    if (volts <= 3.50f) {
        return 0;
    }
    /* 与常见墨水屏工程同一四次多项式 */
    float p = 2836.9625f * powf(volts, 4) - 43987.4889f * powf(volts, 3) + 255233.8134f * powf(volts, 2) -
              656689.7123f * volts + 632041.7303f;
    if (p < 0) {
        p = 0;
    }
    if (p > 100) {
        p = 100;
    }
    return (int)(p + 0.5f);
}

void sys_status_init(void) {
#ifndef CONFIG_SYS_STATUS_BATTERY_ENABLE
    s_batt_ok = false;
    return;
#else
    if (s_adc) {
        return;
    }
    adc_unit_t unit = ADC_UNIT_1;
    adc_channel_t chan = 0;
    if (adc_oneshot_io_to_channel(CONFIG_SYS_STATUS_BATTERY_GPIO, &unit, &chan) != ESP_OK) {
        ESP_LOGW(TAG, "GPIO%d not ADC, battery disabled", CONFIG_SYS_STATUS_BATTERY_GPIO);
        return;
    }
    adc_oneshot_unit_init_cfg_t ucfg = {
        .unit_id = unit,
        .ulp_mode = ADC_ULP_MODE_DISABLE,
    };
    if (adc_oneshot_new_unit(&ucfg, &s_adc) != ESP_OK) {
        ESP_LOGW(TAG, "adc unit init failed");
        s_adc = NULL;
        return;
    }
    adc_oneshot_chan_cfg_t ccfg = {
        .bitwidth = ADC_BITWIDTH_12,
        .atten = ADC_ATTEN_DB_12,
    };
    if (adc_oneshot_config_channel(s_adc, chan, &ccfg) != ESP_OK) {
        ESP_LOGW(TAG, "adc channel config failed");
        adc_oneshot_del_unit(s_adc);
        s_adc = NULL;
        return;
    }
    s_chan = chan;

#if ADC_CALI_SCHEME_CURVE_FITTING_SUPPORTED
    adc_cali_curve_fitting_config_t cali_cfg = {
        .unit_id = unit,
        .chan = chan,
        .atten = ADC_ATTEN_DB_12,
        .bitwidth = ADC_BITWIDTH_12,
    };
    if (adc_cali_create_scheme_curve_fitting(&cali_cfg, &s_cali) != ESP_OK) {
        s_cali = NULL;
    }
#elif ADC_CALI_SCHEME_LINE_FITTING_SUPPORTED
    adc_cali_line_fitting_config_t cali_cfg = {
        .unit_id = unit,
        .atten = ADC_ATTEN_DB_12,
        .bitwidth = ADC_BITWIDTH_12,
    };
    if (adc_cali_create_scheme_line_fitting(&cali_cfg, &s_cali) != ESP_OK) {
        s_cali = NULL;
    }
#endif
    s_batt_ok = true;
    ESP_LOGI(TAG, "battery ADC GPIO%d ready", CONFIG_SYS_STATUS_BATTERY_GPIO);
#endif
}

static void format_clock(char* buf, size_t n) {
    time_t now = 0;
    time(&now);
    struct tm tm;
    localtime_r(&now, &tm);
    /* 未对时：显示上电 HH:MM */
    if (tm.tm_year + 1900 < 2020) {
        int64_t us = esp_timer_get_time();
        int total_min = (int)(us / 60000000LL);
        int hh = (total_min / 60) % 100;
        int mm = total_min % 60;
        snprintf(buf, n, "%02d:%02d", hh, mm);
        return;
    }
    snprintf(buf, n, "%02d:%02d", tm.tm_hour, tm.tm_min);
}

static bool read_battery_percent(int* out_pct) {
    if (!s_batt_ok || !s_adc || !out_pct) {
        return false;
    }
    int sum = 0;
    int ok_n = 0;
    for (int i = 0; i < 8; i++) {
        int raw = 0;
        if (adc_oneshot_read(s_adc, s_chan, &raw) == ESP_OK) {
            sum += raw;
            ok_n++;
        }
    }
    if (ok_n == 0) {
        return false;
    }
    int raw = sum / ok_n;
    int mv = 0;
    if (s_cali) {
        if (adc_cali_raw_to_voltage(s_cali, raw, &mv) != ESP_OK) {
            return false;
        }
    } else {
        /* 粗略：12dB 满量程约 3100mV */
        mv = (raw * 3100) / 4095;
    }
    /* 1:1 分压 → 电池电压约 2× 采样 */
    float volts = (mv * 2) / 1000.0f;
    if (volts < 2.5f || volts > 5.0f) {
        /* 读数不像接了电池分压 */
        return false;
    }
    *out_pct = voltage_to_percent(volts);
    return true;
}

void sys_status_format(char* buf, size_t buflen) {
    if (!buf || buflen == 0) {
        return;
    }
    char clock[8];
    format_clock(clock, sizeof(clock));
    int pct = 0;
    if (read_battery_percent(&pct)) {
        snprintf(buf, buflen, "%s  %d%%", clock, pct);
    } else {
        snprintf(buf, buflen, "%s  --%%", clock);
    }
}

/**
 * @file epd_board_seller_v7.c
 * @brief 卖家版 epdiy V7 开发板（ESP32-S3 R8N16）板级定义。
 *
 * 以官方 epdiy 2.1.3 的 epd_board_v7_raw.c 为模板，按卖家示例库
 * （epdiy2/src/board/epd_board_v7.c，v2.0.0 改版）的实际硬件行为改写：
 *
 *   1. 数据线 D0..D15 与控制线 CKV/STH/LEH/STV/CKH 与官方 V7 完全一致；
 *   2. 板上没有 PCA9555 IO 扩展，OE/MODE/PWRUP/VCOM_CTRL/WAKEUP 无法单独控制，
 *      set_ctrl() 只做状态记录；
 *   3. 高压电源由单个 GPIO（默认 IO46）使能，对应卖家 digitalWrite(46, 1)；
 *   4. TPS65185 的 I2C 默认不启用（卖家示例注释掉了），VCOM 由板上电位器调节。
 *      打开 CONFIG_BOARD_SELLER_V7_USE_TPS_I2C 后会先探测 0x68，成功才走软件 VCOM。
 */
#include <stdint.h>
#include <stdbool.h>

#include <driver/gpio.h>
#include <driver/i2c_master.h>
#include <esp_log.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <sdkconfig.h>

#include "epdiy.h"
#include "epd_board.h"
#include "output_lcd/lcd_driver.h"
#include "board/epd_board_i2c.h"
#include "board/tps65185.h"

#include "board_seller_v7.h"

static const char* TAG = "board_seller_v7";

#ifndef CONFIG_IDF_TARGET_ESP32S3
#error "board_seller_v7 only supports ESP32-S3"
#endif

/* ---------------- 引脚定义（与官方 epd_board_v7 / 卖家 epdiy2 完全一致） ---------------- */
#define D15 GPIO_NUM_47
#define D14 GPIO_NUM_21
#define D13 GPIO_NUM_14
#define D12 GPIO_NUM_13
#define D11 GPIO_NUM_12
#define D10 GPIO_NUM_11
#define D9 GPIO_NUM_10
#define D8 GPIO_NUM_9

#define D7 GPIO_NUM_8
#define D6 GPIO_NUM_18
#define D5 GPIO_NUM_17
#define D4 GPIO_NUM_16
#define D3 GPIO_NUM_15
#define D2 GPIO_NUM_7
#define D1 GPIO_NUM_6
#define D0 GPIO_NUM_5

/* 控制线 */
#define CKV GPIO_NUM_48
#define STH GPIO_NUM_41
#define LEH GPIO_NUM_42
#define STV GPIO_NUM_45

/* 像素时钟 */
#define CKH GPIO_NUM_4

/* 高压电源使能（卖家：digitalWrite(46,1)） */
#define EPD_PWR_EN ((gpio_num_t)CONFIG_BOARD_SELLER_V7_PWR_EN_GPIO)

/* TPS65185 I2C 7 位地址 */
#define TPS65185_ADDR 0x68

/* ---------------- 板级状态 ---------------- */
typedef struct {
    epd_board_i2c_context_t i2c;
    bool i2c_ready;    // I2C 总线已创建
    bool tps_present;  // 上电探测到 TPS65185
    bool powered;      // 当前高压已打开
    int vcom_mv;       // 期望 VCOM（mV，正值）
} board_state_t;

static board_state_t st = {
    .vcom_mv = 1230,  // ED103TC2 排线标签 -1.23V；应用层可用 epd_set_vcom() 覆盖
};

#if CONFIG_BOARD_SELLER_V7_USE_TPS_I2C
static const epd_board_i2c_bus_config_t board_i2c_config = {
    .port = I2C_NUM_0,
    .sda_io_num = (gpio_num_t)CONFIG_BOARD_SELLER_V7_I2C_SDA,
    .scl_io_num = (gpio_num_t)CONFIG_BOARD_SELLER_V7_I2C_SCL,
    .bus_speed_hz = 100000,
};
#endif

static lcd_bus_config_t lcd_config = {
    .clock = CKH,
    .ckv = CKV,
    .leh = LEH,
    .start_pulse = STH,
    .stv = STV,
    .data[0] = D0,
    .data[1] = D1,
    .data[2] = D2,
    .data[3] = D3,
    .data[4] = D4,
    .data[5] = D5,
    .data[6] = D6,
    .data[7] = D7,
    .data[8] = D8,
    .data[9] = D9,
    .data[10] = D10,
    .data[11] = D11,
    .data[12] = D12,
    .data[13] = D13,
    .data[14] = D14,
    .data[15] = D15,
};

/* ---------------- 内部工具 ---------------- */

static void pwr_en_write(bool on) {
    /* 运行期禁止 hold：hold 松脚后若被板上拉高，会表现为「重启后白灯常亮」 */
    gpio_hold_dis(EPD_PWR_EN);
    gpio_set_level(EPD_PWR_EN, on ? 1 : 0);
}

/** 配置为推挽输出并带下拉，主动驱动低电平关高压。 */
static void pwr_en_config_idle_low(void) {
    gpio_hold_dis(EPD_PWR_EN);
    gpio_config_t pwr_cfg = {
        .pin_bit_mask = 1ULL << EPD_PWR_EN,
        .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_ENABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    ESP_ERROR_CHECK(gpio_config(&pwr_cfg));
    gpio_set_level(EPD_PWR_EN, 0);
    st.powered = false;
}

#if CONFIG_BOARD_SELLER_V7_USE_TPS_I2C
/**
 * 上电后探测 TPS65185。只有探测成功才允许调用 tps_* 系列函数，
 * 因为 epdiy 的 tps_read_register() 内部是 ESP_ERROR_CHECK，设备不在会直接 abort。
 */
static void tps_probe_once(void) {
    if (!st.i2c_ready || st.tps_present) {
        return;
    }
    esp_err_t err = i2c_master_probe(st.i2c.bus, TPS65185_ADDR, 50);
    if (err == ESP_OK) {
        st.tps_present = true;
        uint8_t rev = tps_read_register(st.i2c.tps, TPS_REG_REVID);
        ESP_LOGI(TAG, "TPS65185 found at 0x%02X, REVID=0x%02X", TPS65185_ADDR, rev);
    } else {
        ESP_LOGW(
            TAG,
            "TPS65185 not responding on I2C (SDA=%d SCL=%d): %s. "
            "Falling back to GPIO-only power control; VCOM must be set by the on-board potentiometer.",
            CONFIG_BOARD_SELLER_V7_I2C_SDA, CONFIG_BOARD_SELLER_V7_I2C_SCL, esp_err_to_name(err)
        );
    }
}

static void tps_apply_vcom_and_wait_pg(void) {
    if (!st.tps_present) {
        return;
    }
    tps_set_vcom(st.i2c.tps, (unsigned)st.vcom_mv);
    ESP_LOGI(TAG, "VCOM set to -%d.%02dV via I2C", st.vcom_mv / 1000, (st.vcom_mv % 1000) / 10);

    // 等待电源就绪：PG 寄存器 0xFA 位全部置 1（与 epd_board_v7_raw 相同），最多约 500ms
    int tries = 0;
    while (!((tps_read_register(st.i2c.tps, TPS_REG_PG) & 0xFA) == 0xFA)) {
        if (++tries >= 50) {
            ESP_LOGE(
                TAG, "TPS65185 power-good timeout, PG=0x%02X",
                tps_read_register(st.i2c.tps, TPS_REG_PG)
            );
            return;
        }
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    ESP_LOGI(TAG, "TPS65185 power good");
}
#endif  // CONFIG_BOARD_SELLER_V7_USE_TPS_I2C

/* ---------------- EpdBoardDefinition 实现 ---------------- */

static void board_init(uint32_t epd_row_width, const EpdInitConfig* init_config) {
    (void)epd_row_width;

    gpio_hold_dis(CKH);         // 深睡唤醒后释放 CKH
    /* 复位后立刻推挽拉低；不用 hold，避免运行期松脚被板上拉高导致白灯常亮 */
    pwr_en_config_idle_low();
    ESP_LOGI(
        TAG, "PWR_EN idle-low driven (gpio=%d level=%d)", (int)EPD_PWR_EN,
        gpio_get_level(EPD_PWR_EN)
    );

#if CONFIG_BOARD_SELLER_V7_USE_TPS_I2C
    esp_err_t err = epd_board_i2c_init(&st.i2c, &board_i2c_config, init_config, true, false);
    if (err == ESP_OK) {
        st.i2c_ready = true;
        ESP_LOGI(
            TAG, "I2C bus ready (SDA=%d SCL=%d), TPS65185 will be probed on power-on",
            CONFIG_BOARD_SELLER_V7_I2C_SDA, CONFIG_BOARD_SELLER_V7_I2C_SCL
        );
    } else {
        ESP_LOGW(TAG, "I2C init failed (%s), continuing without TPS65185", esp_err_to_name(err));
    }
#else
    (void)init_config;
    ESP_LOGI(TAG, "TPS65185 I2C disabled by config; VCOM is set by the on-board potentiometer");
#endif

    const EpdDisplay_t* display = epd_get_display();
    if (display->bus_width != 8 && display->bus_width != 16) {
        ESP_LOGE(TAG, "unsupported bus width %d", display->bus_width);
    }

    LcdEpdConfig_t config = {
        .pixel_clock = display->bus_speed * 1000 * 1000,
        .ckv_high_time = CONFIG_BOARD_SELLER_V7_CKV_HIGH_TIME,
        .line_front_porch = 4,
        .le_high_time = 4,
        .bus_width = display->bus_width,
        .bus = lcd_config,
    };
    epd_lcd_init(&config, display->width, display->height);

    ESP_LOGI(
        TAG, "init done: %dx%d, %d-bit bus @ %d MHz, PWR_EN=GPIO%d", display->width,
        display->height, display->bus_width, display->bus_speed, CONFIG_BOARD_SELLER_V7_PWR_EN_GPIO
    );
}

static void board_deinit(void) {
    epd_lcd_deinit();
    pwr_en_config_idle_low();
#if CONFIG_BOARD_SELLER_V7_USE_TPS_I2C
    if (st.i2c_ready) {
        vTaskDelay(pdMS_TO_TICKS(50));
        epd_board_i2c_deinit(&st.i2c);
        st.i2c_ready = false;
        st.tps_present = false;
    }
#endif
    /* 仅深睡前 hold，防止休眠期间脚浮空；运行期保持推挽驱动 */
    gpio_hold_en(EPD_PWR_EN);
}

/**
 * 卖家板没有 PCA9555，OE/MODE 无法由 MCU 控制（硬件已固定），
 * 这里只保留状态，不做任何 IO 操作。
 */
static void board_set_ctrl(epd_ctrl_state_t* state, const epd_ctrl_state_t* const mask) {
    (void)state;
    (void)mask;
}

static void board_poweron(epd_ctrl_state_t* state) {
    // 与官方 V7 保持一致的状态标记
    state->ep_stv = true;
    state->ep_mode = false;
    state->ep_output_enable = true;
    state->ep_sth = true;

    gpio_hold_dis(EPD_PWR_EN);
    pwr_en_write(true);
    vTaskDelay(pdMS_TO_TICKS(CONFIG_BOARD_SELLER_V7_POWER_SETTLE_MS));

#if CONFIG_BOARD_SELLER_V7_USE_TPS_I2C
    tps_probe_once();
    tps_apply_vcom_and_wait_pg();
#endif
    st.powered = true;
}

static void board_poweroff(epd_ctrl_state_t* state) {
    state->ep_stv = false;
    state->ep_output_enable = false;
    state->ep_mode = false;

    /* 刷屏结束主动拉低并保持输出，不 hold（hold 易在复位后表现为白灯常亮） */
    pwr_en_config_idle_low();
}

static float board_ambient_temperature(void) {
#if CONFIG_BOARD_SELLER_V7_USE_TPS_I2C
    if (st.tps_present && st.powered) {
        return (float)tps_read_thermistor(st.i2c.tps);
    }
#endif
    return (float)CONFIG_BOARD_SELLER_V7_FIXED_TEMPERATURE;
}

static void board_set_vcom(int value_mv) {
    st.vcom_mv = value_mv;
#if CONFIG_BOARD_SELLER_V7_USE_TPS_I2C
    if (st.tps_present && st.powered) {
        tps_set_vcom(st.i2c.tps, (unsigned)value_mv);
    }
#else
    ESP_LOGW(
        TAG, "epd_set_vcom(%d) recorded only: this board has no software VCOM control, "
        "adjust the on-board potentiometer to -%d.%02dV",
        value_mv, value_mv / 1000, (value_mv % 1000) / 10
    );
#endif
}

/* ---------------- 对外辅助接口 ---------------- */

bool board_seller_v7_tps_present(void) {
    return st.tps_present;
}

int board_seller_v7_get_vcom_mv(void) {
    return st.vcom_mv;
}

void board_seller_v7_force_poweroff(void) {
    pwr_en_config_idle_low();
    ESP_LOGI(
        TAG, "force PWR_EN=0 (gpio=%d level=%d)", (int)EPD_PWR_EN, gpio_get_level(EPD_PWR_EN)
    );
}

const EpdBoardDefinition epd_board_seller_v7 = {
    .init = board_init,
    .deinit = board_deinit,
    .set_ctrl = board_set_ctrl,
    .poweron = board_poweron,
    .measure_vcom = NULL,  // 需要 PCA9555 才能做 kick-back 测量，此板不支持
    .poweroff = board_poweroff,
    .set_vcom = board_set_vcom,
    .get_temperature = board_ambient_temperature,
    .gpio_set_direction = NULL,
    .gpio_read = NULL,
    .gpio_write = NULL,
};

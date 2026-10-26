#include "reader_runtime.h"

#include <limits.h>
#include <string.h>

#include <esp_log.h>
#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>
#include <freertos/task.h>
#include <freertos/idf_additions.h>

#include "book_ui.h"
#include "buttons_adc.h"

static const char* TAG = "reader_runtime";

enum {
    READER_COMMAND_QUEUE_LENGTH = 16,
};

static QueueHandle_t s_queue;
/* Repeats are replaceable motion, never allowed to crowd out SELECT/BACK. */
static QueueHandle_t s_repeat_queue;
static reader_runtime_stats_t s_stats;

static void counter_inc(uint32_t* value) {
    __atomic_fetch_add(value, 1u, __ATOMIC_RELAXED);
}

bool reader_runtime_init(void) {
    if (s_queue) {
        return true;
    }
    s_queue = xQueueCreate(READER_COMMAND_QUEUE_LENGTH, sizeof(reader_command_t));
    if (!s_queue) {
        ESP_LOGE(TAG, "command queue allocation failed");
        return false;
    }
    s_repeat_queue = xQueueCreate(1, sizeof(reader_command_t));
    if (!s_repeat_queue) {
        reader_runtime_deinit();
        return false;
    }
    memset(&s_stats, 0, sizeof(s_stats));
    return true;
}

void reader_runtime_deinit(void) {
    if (s_queue) vQueueDelete(s_queue);
    if (s_repeat_queue) vQueueDelete(s_repeat_queue);
    s_queue = NULL;
    s_repeat_queue = NULL;
}

bool reader_runtime_post(const reader_command_t* command, uint32_t timeout_ms) {
    if (!command || !s_queue) {
        return false;
    }
    TickType_t wait = timeout_ms == UINT32_MAX ? portMAX_DELAY : pdMS_TO_TICKS(timeout_ms);
    if (command->gesture == READER_GESTURE_REPEAT) {
        if (!s_repeat_queue || xQueueOverwrite(s_repeat_queue, command) != pdTRUE) {
            counter_inc(&s_stats.dropped);
            return false;
        }
        counter_inc(&s_stats.accepted);
        return true;
    }
    if (xQueueSend(s_queue, command, wait) != pdTRUE) {
        counter_inc(&s_stats.dropped);
        return false;
    }
    counter_inc(&s_stats.accepted);
    uint32_t depth = (uint32_t)uxQueueMessagesWaiting(s_queue);
    uint32_t peak = __atomic_load_n(&s_stats.queue_peak, __ATOMIC_RELAXED);
    while (depth > peak && !__atomic_compare_exchange_n(
               &s_stats.queue_peak, &peak, depth, false, __ATOMIC_RELAXED, __ATOMIC_RELAXED
           )) {
    }
    return true;
}

bool reader_runtime_post_button(int button_id, reader_gesture_t gesture) {
    reader_command_type_t type;
    switch ((buttons_id_t)button_id) {
    case BTN_UP:
        type = READER_CMD_PREV;
        break;
    case BTN_DOWN:
        type = READER_CMD_NEXT;
        break;
    case BTN_SELECT:
        type = READER_CMD_SELECT;
        break;
    default:
        return false;
    }
    const reader_command_t command = {
        .type = type,
        .gesture = gesture,
        .request_id = 0,
        .session_generation = 0,
    };
    return reader_runtime_post(&command, 0);
}

static int command_to_button(reader_command_type_t type) {
    switch (type) {
    case READER_CMD_PREV:
        return BTN_UP;
    case READER_CMD_NEXT:
        return BTN_DOWN;
    case READER_CMD_SELECT:
        return BTN_SELECT;
    case READER_CMD_BACK:
    case READER_CMD_MENU:
        /* The three-button compatibility UI maps both actions to SELECT-long. */
        return BTN_SELECT;
    default:
        return BTN_NONE;
    }
}

static bool dispatch(const reader_command_t* command) {
    int button = command_to_button(command->type);
    if (button == BTN_NONE) {
        return false;
    }
    reader_gesture_t gesture = command->gesture;
    if (command->type == READER_CMD_BACK || command->type == READER_CMD_MENU) {
        gesture = READER_GESTURE_LONG_PRESS;
    }
    switch (gesture) {
    case READER_GESTURE_PRESS:
        return book_ui_on_key(button);
    case READER_GESTURE_LONG_PRESS:
        return book_ui_on_long_key(button);
    case READER_GESTURE_REPEAT:
        return book_ui_on_repeat(button);
    default:
        return false;
    }
}

void reader_runtime_run(void) {
    if (!s_queue && !reader_runtime_init()) {
        ESP_LOGE(TAG, "owner loop cannot start");
        vTaskDeleteWithCaps(NULL);
        return;
    }
    ESP_LOGI(TAG, "UI owner loop started queue=%d", READER_COMMAND_QUEUE_LENGTH);
    for (;;) {
        reader_command_t command;
        bool received = xQueueReceive(s_queue, &command, pdMS_TO_TICKS(40)) == pdTRUE;
        if (received) {
            /* Do not replay held-key motion after a menu/page transition. */
            xQueueReset(s_repeat_queue);
        } else {
            received = xQueueReceive(s_repeat_queue, &command, 0) == pdTRUE;
        }
        if (received) {
            dispatch(&command);
            counter_inc(&s_stats.dispatched);
        }
        /* Network completion and cancellation must progress without a key. */
        book_ui_poll();
    }
}

void reader_runtime_get_stats(reader_runtime_stats_t* out) {
    if (!out) {
        return;
    }
    out->accepted = __atomic_load_n(&s_stats.accepted, __ATOMIC_RELAXED);
    out->dropped = __atomic_load_n(&s_stats.dropped, __ATOMIC_RELAXED);
    out->dispatched = __atomic_load_n(&s_stats.dispatched, __ATOMIC_RELAXED);
    out->queue_peak = __atomic_load_n(&s_stats.queue_peak, __ATOMIC_RELAXED);
}

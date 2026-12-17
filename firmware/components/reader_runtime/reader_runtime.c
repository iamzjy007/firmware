#include "reader_runtime.h"

#include <limits.h>
#include <string.h>

#include <esp_log.h>
#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>
#include <freertos/task.h>

#include "book_ui.h"
#include "buttons_adc.h"

static const char* TAG = "reader_runtime";

enum {
    READER_COMMAND_QUEUE_LENGTH = 16,
};

static QueueHandle_t s_queue;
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
    memset(&s_stats, 0, sizeof(s_stats));
    return true;
}

bool reader_runtime_post(const reader_command_t* command, uint32_t timeout_ms) {
    if (!command || !s_queue) {
        return false;
    }
    TickType_t wait = timeout_ms == UINT32_MAX ? portMAX_DELAY : pdMS_TO_TICKS(timeout_ms);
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

static bool plain_navigation(const reader_command_t *cmd) {
    return (cmd->type == READER_CMD_NEXT || cmd->type == READER_CMD_PREV) &&
           cmd->gesture == READER_GESTURE_PRESS && cmd->request_id == 0 &&
           cmd->session_generation == 0;
}

// Only the UI owner consumes the queue. Take a bounded snapshot and never
// cross a reversal, SELECT/BACK, a long press, or a command with an identity.
static unsigned drain_adjacent(void *arg) {
    const reader_command_t *head = arg;
    unsigned count = 0;
    unsigned available = uxQueueMessagesWaiting(s_queue);
    reader_command_t next;
    while (count < available && xQueuePeek(s_queue, &next, 0) == pdTRUE &&
           plain_navigation(&next) && next.type == head->type) {
        if (xQueueReceive(s_queue, &next, 0) != pdTRUE) break;
        ++count;
    }
    return count;
}

static unsigned dispatch_run(reader_command_t *command) {
    if (plain_navigation(command) && uxQueueMessagesWaiting(s_queue)) {
        unsigned n = book_ui_try_toc_run(command_to_button(command->type),drain_adjacent,command);
        if (n) return n;
    }
    dispatch(command);
    return 1;
}

void reader_runtime_run(void) {
    if (!s_queue && !reader_runtime_init()) {
        ESP_LOGE(TAG, "owner loop cannot start");
        vTaskDelete(NULL);
        return;
    }
    ESP_LOGI(TAG, "UI owner loop started queue=%d", READER_COMMAND_QUEUE_LENGTH);
    for (;;) {
        reader_command_t command;
        if (xQueueReceive(s_queue, &command, portMAX_DELAY) != pdTRUE) {
            continue;
        }
        unsigned n = dispatch_run(&command);
        __atomic_fetch_add(&s_stats.dispatched, n, __ATOMIC_RELAXED);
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

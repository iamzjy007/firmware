/* Execute the production UI owner with deterministic queue/time SDK shims. */
#include <assert.h>
#include <limits.h>
#include <setjmp.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "reader_runtime.h"
#include "buttons_adc.h"
#include "freertos/queue.h"

struct RuntimeQueue {
    unsigned capacity, item_size, count, head;
    unsigned char* bytes;
};
static unsigned creates, deletes, live_queues, fail_create_at, repeats_overwritten, resets;
static unsigned polls, stop_after_polls, caps_deletes, page_generation;
static TickType_t ticks, last_send_wait;
static jmp_buf owner_exit;
struct UiEvent { int button, gesture; unsigned page; };
static struct UiEvent events[32];
static unsigned event_count;

QueueHandle_t xQueueCreate(unsigned capacity, unsigned item_size) {
    ++creates;
    if (creates == fail_create_at) return NULL;
    QueueHandle_t queue = calloc(1, sizeof(*queue));
    assert(queue);
    queue->capacity = capacity;
    queue->item_size = item_size;
    queue->bytes = calloc(capacity, item_size);
    assert(queue->bytes);
    live_queues++;
    return queue;
}

void vQueueDelete(QueueHandle_t queue) {
    assert(queue && live_queues > 0);
    free(queue->bytes);
    free(queue);
    live_queues--;
    deletes++;
}

BaseType_t xQueueSend(QueueHandle_t queue, const void* item, TickType_t wait) {
    assert(queue && item);
    last_send_wait = wait;
    if (queue->count == queue->capacity) return pdFALSE;
    unsigned index = (queue->head + queue->count) % queue->capacity;
    memcpy(queue->bytes + index * queue->item_size, item, queue->item_size);
    queue->count++;
    return pdTRUE;
}

BaseType_t xQueueOverwrite(QueueHandle_t queue, const void* item) {
    assert(queue && item && queue->capacity == 1);
    if (queue->count) repeats_overwritten++;
    memcpy(queue->bytes, item, queue->item_size);
    queue->head = 0;
    queue->count = 1;
    return pdTRUE;
}

BaseType_t xQueueReceive(QueueHandle_t queue, void* item, TickType_t wait) {
    assert(queue && item);
    if (!queue->count) {
        ticks += wait;
        return pdFALSE;
    }
    memcpy(item, queue->bytes + queue->head * queue->item_size, queue->item_size);
    queue->head = (queue->head + 1) % queue->capacity;
    queue->count--;
    return pdTRUE;
}

unsigned uxQueueMessagesWaiting(QueueHandle_t queue) { assert(queue); return queue->count; }
BaseType_t xQueueReset(QueueHandle_t queue) {
    assert(queue);
    queue->head = queue->count = 0;
    resets++;
    return pdTRUE;
}
void vTaskDeleteWithCaps(void* handle) { assert(handle == NULL); caps_deletes++; }

static bool record_event(int button, int gesture) {
    assert(event_count < sizeof(events) / sizeof(events[0]));
    events[event_count++] = (struct UiEvent){ button, gesture, page_generation };
    if (button == BTN_SELECT) page_generation++;
    return true;
}
bool book_ui_on_key(int button) { return record_event(button, READER_GESTURE_PRESS); }
bool book_ui_on_long_key(int button) { return record_event(button, READER_GESTURE_LONG_PRESS); }
bool book_ui_on_repeat(int button) { return record_event(button, READER_GESTURE_REPEAT); }
void book_ui_poll(void) {
    assert(++polls <= stop_after_polls);
    if (polls == stop_after_polls) longjmp(owner_exit, 1);
}

static void run_owner(unsigned iterations) {
    stop_after_polls = polls + iterations;
    if (setjmp(owner_exit) == 0) {
        reader_runtime_run();
        assert(!"owner unexpectedly returned");
    }
}

static bool post(reader_command_type_t type, reader_gesture_t gesture, uint32_t timeout) {
    const reader_command_t command = { .type = type, .gesture = gesture };
    return reader_runtime_post(&command, timeout);
}

static void test_idle_poll(void) {
    assert(reader_runtime_init());
    run_owner(5);
    assert(polls == 5 && ticks == 200 && event_count == 0);
    reader_runtime_stats_t stats;
    reader_runtime_get_stats(&stats);
    assert(stats.accepted == 0 && stats.dispatched == 0 && stats.dropped == 0);
    puts("PASS: idle owner polls without any key every 40 ms");
}

static void test_repeat_flood(void) {
    assert(reader_runtime_init());
    for (int i = 0; i < 1000; ++i) {
        assert(post(i % 2 ? READER_CMD_PREV : READER_CMD_NEXT, READER_GESTURE_REPEAT, 0));
    }
    assert(post(READER_CMD_SELECT, READER_GESTURE_PRESS, 0));
    assert(post(READER_CMD_BACK, READER_GESTURE_PRESS, 0));
    run_owner(3);
    assert(event_count == 2);
    assert(events[0].button == BTN_SELECT && events[0].gesture == READER_GESTURE_PRESS);
    assert(events[1].button == BTN_SELECT && events[1].gesture == READER_GESTURE_LONG_PRESS);
    assert(repeats_overwritten == 999 && resets == 2);
    reader_runtime_stats_t stats;
    reader_runtime_get_stats(&stats);
    assert(stats.accepted == 1002 && stats.dropped == 0 && stats.dispatched == 2 && stats.queue_peak == 2);
    puts("PASS: repeat flood cannot crowd out SELECT or BACK");
}

static void test_repeat_coalescing(void) {
    assert(reader_runtime_init());
    assert(reader_runtime_post_button(BTN_UP, READER_GESTURE_REPEAT));
    assert(reader_runtime_post_button(BTN_DOWN, READER_GESTURE_REPEAT));
    run_owner(1);
    assert(event_count == 1 && events[0].button == BTN_DOWN && events[0].gesture == READER_GESTURE_REPEAT);
    assert(repeats_overwritten == 1 && ticks == 40);
    puts("PASS: replaceable repeats retain only the latest movement");
}

static void test_transition_priority(void) {
    assert(reader_runtime_init());
    assert(post(READER_CMD_NEXT, READER_GESTURE_REPEAT, 0));
    assert(post(READER_CMD_SELECT, READER_GESTURE_PRESS, 0));
    run_owner(2);
    assert(event_count == 1 && events[0].button == BTN_SELECT);
    assert(events[0].page == 0 && page_generation == 1);
    assert(resets == 1);
    puts("PASS: normal command is first and clears the old page repeat");
}

static void test_bounded_drop(void) {
    assert(reader_runtime_init());
    for (int i = 0; i < 16; ++i) assert(post(READER_CMD_NEXT, READER_GESTURE_PRESS, 0));
    assert(!post(READER_CMD_SELECT, READER_GESTURE_PRESS, 7));
    assert(last_send_wait == 7);
    for (int i = 0; i < 100; ++i) assert(post(READER_CMD_PREV, READER_GESTURE_REPEAT, 0));
    reader_runtime_stats_t stats;
    reader_runtime_get_stats(&stats);
    assert(stats.accepted == 116 && stats.dropped == 1 && stats.queue_peak == 16);
    run_owner(17);
    assert(event_count == 16);
    for (unsigned i = 0; i < event_count; ++i) {
        assert(events[i].button == BTN_DOWN && events[i].gesture == READER_GESTURE_PRESS);
    }
    reader_runtime_get_stats(&stats);
    assert(stats.dispatched == 16 && stats.dropped == 1);
    assert(post(READER_CMD_MENU, READER_GESTURE_PRESS, UINT32_MAX));
    assert(last_send_wait == portMAX_DELAY);
    puts("PASS: full normal queue explicitly counts drops and preserves its capacity");
}

static void test_second_queue_failure(void) {
    fail_create_at = 2;
    assert(!reader_runtime_init());
    assert(creates == 2 && deletes == 1 && live_queues == 0);
    assert(!post(READER_CMD_SELECT, READER_GESTURE_PRESS, 0));
    fail_create_at = 0;
    assert(reader_runtime_init());
    assert(creates == 4 && live_queues == 2);
    assert(reader_runtime_init());
    assert(creates == 4);
    reader_runtime_deinit();
    assert(deletes == 3 && live_queues == 0);
    reader_runtime_deinit();
    assert(deletes == 3);
    puts("PASS: second queue OOM rolls back the first queue and permits retry");
}

static void test_owner_init_failure(void) {
    fail_create_at = 1;
    reader_runtime_run();
    assert(creates == 1 && live_queues == 0 && caps_deletes == 1 && polls == 0);
    puts("PASS: owner init OOM uses WithCaps deletion without polling");
}

int main(int argc, char** argv) {
    assert(argc == 2);
    if (strcmp(argv[1], "idle") == 0) test_idle_poll();
    else if (strcmp(argv[1], "flood") == 0) test_repeat_flood();
    else if (strcmp(argv[1], "coalesce") == 0) test_repeat_coalescing();
    else if (strcmp(argv[1], "transition") == 0) test_transition_priority();
    else if (strcmp(argv[1], "full") == 0) test_bounded_drop();
    else if (strcmp(argv[1], "second-oom") == 0) test_second_queue_failure();
    else if (strcmp(argv[1], "owner-oom") == 0) test_owner_init_failure();
    else assert(!"unknown scenario");
    reader_runtime_deinit();
    assert(live_queues == 0);
    return 0;
}

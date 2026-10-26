/**
 * @file reader_runtime.h
 * @brief Reader semantic command queue and single UI-owner event loop.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    READER_CMD_PREV = 0,
    READER_CMD_NEXT,
    READER_CMD_SELECT,
    READER_CMD_BACK,
    READER_CMD_MENU,
} reader_command_type_t;

typedef enum {
    READER_GESTURE_PRESS = 0,
    READER_GESTURE_LONG_PRESS,
    READER_GESTURE_REPEAT,
} reader_gesture_t;

typedef struct {
    reader_command_type_t type;
    reader_gesture_t gesture;
    uint32_t request_id;
    uint32_t session_generation;
} reader_command_t;

typedef struct {
    uint32_t accepted;
    uint32_t dropped;
    uint32_t dispatched;
    uint32_t queue_peak;
} reader_runtime_stats_t;

/** Create the bounded command queue. Safe to call more than once. */
bool reader_runtime_init(void);
/** Only before producers/owner start, for initialization rollback. */
void reader_runtime_deinit(void);

/**
 * Submit a command without exposing FreeRTOS types in the public API.
 * timeout_ms == UINT32_MAX waits indefinitely; callbacks should normally use 0.
 */
bool reader_runtime_post(const reader_command_t* command, uint32_t timeout_ms);

/** Convenience adapter for the current three ADC buttons. */
bool reader_runtime_post_button(int button_id, reader_gesture_t gesture);

/**
 * Run the UI owner loop. The calling task becomes the only task allowed to
 * dispatch mutable book_ui operations. This function does not return.
 */
void reader_runtime_run(void);

void reader_runtime_get_stats(reader_runtime_stats_t* out);

#ifdef __cplusplus
}
#endif


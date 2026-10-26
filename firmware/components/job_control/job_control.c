#include "job_control.h"

#include <limits.h>
#include <stdlib.h>

#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
#include <freertos/task.h>

struct job_control {
    SemaphoreHandle_t lock;
    job_snapshot_t snapshot;
    int64_t deadline_us;
    uint32_t next_id;
    uint32_t next_generation;
};

static bool handle_equal(job_handle_t a, job_handle_t b) {
    return a.id == b.id && a.generation == b.generation;
}

static bool terminal(job_state_t state) {
    return state == JOB_STATE_IDLE || state == JOB_STATE_CANCELLED || state == JOB_STATE_SUCCEEDED ||
           state == JOB_STATE_FAILED;
}

static bool take(job_control_t* control) {
    return control && control->lock && xSemaphoreTake(control->lock, portMAX_DELAY) == pdTRUE;
}

static void give(job_control_t* control) {
    xSemaphoreGive(control->lock);
}

job_control_t* job_control_create(void) {
    job_control_t* control = calloc(1, sizeof(*control));
    if (!control) {
        return NULL;
    }
    control->lock = xSemaphoreCreateMutex();
    if (!control->lock) {
        free(control);
        return NULL;
    }
    control->snapshot.state = JOB_STATE_IDLE;
    return control;
}

void job_control_destroy(job_control_t* control) {
    if (!control) {
        return;
    }
    if (control->lock) {
        vSemaphoreDelete(control->lock);
    }
    free(control);
}

bool job_control_start(job_control_t* control, uint32_t deadline_ms, job_handle_t* out) {
    if (!out || !take(control)) {
        return false;
    }
    if (!terminal(control->snapshot.state)) {
        give(control);
        return false;
    }
    control->next_id++;
    if (control->next_id == 0) {
        control->next_id++;
    }
    control->next_generation++;
    if (control->next_generation == 0) {
        control->next_generation++;
    }
    control->snapshot.handle.id = control->next_id;
    control->snapshot.handle.generation = control->next_generation;
    control->snapshot.state = JOB_STATE_QUEUED;
    control->snapshot.progress = 0;
    control->snapshot.error_code = 0;
    control->snapshot.cancel_requested = false;
    control->deadline_us = deadline_ms == 0 || deadline_ms == UINT32_MAX
                               ? 0
                               : esp_timer_get_time() + (int64_t)deadline_ms * 1000;
    *out = control->snapshot.handle;
    give(control);
    return true;
}

bool job_control_begin(job_control_t* control, job_handle_t handle) {
    if (!take(control)) {
        return false;
    }
    bool ok = handle_equal(handle, control->snapshot.handle) && control->snapshot.state == JOB_STATE_QUEUED;
    if (ok) {
        control->snapshot.state = JOB_STATE_RUNNING;
    } else if (handle_equal(handle, control->snapshot.handle) &&
               control->snapshot.state == JOB_STATE_CANCELLING) {
        control->snapshot.state = JOB_STATE_CANCELLED;
    }
    give(control);
    return ok;
}

bool job_control_cancel(job_control_t* control, job_handle_t handle) {
    if (!take(control)) {
        return false;
    }
    bool ok = handle_equal(handle, control->snapshot.handle);
    if (ok && !terminal(control->snapshot.state)) {
        control->snapshot.cancel_requested = true;
        if (control->snapshot.state == JOB_STATE_QUEUED || control->snapshot.state == JOB_STATE_RUNNING) {
            control->snapshot.state = JOB_STATE_CANCELLING;
        }
    }
    give(control);
    return ok;
}

bool job_control_should_cancel(job_control_t* control, job_handle_t handle) {
    if (!take(control)) {
        return true;
    }
    bool stale = !handle_equal(handle, control->snapshot.handle);
    bool expired = control->deadline_us > 0 && esp_timer_get_time() >= control->deadline_us;
    if (!stale && expired && !terminal(control->snapshot.state)) {
        control->snapshot.cancel_requested = true;
        control->snapshot.state = JOB_STATE_CANCELLING;
    }
    bool cancel = stale || control->snapshot.cancel_requested || control->snapshot.state == JOB_STATE_CANCELLING ||
                  control->snapshot.state == JOB_STATE_CANCELLED;
    give(control);
    return cancel;
}

bool job_control_set_progress(job_control_t* control, job_handle_t handle, int progress) {
    if (!take(control)) {
        return false;
    }
    bool ok = handle_equal(handle, control->snapshot.handle) && !terminal(control->snapshot.state);
    if (ok) {
        if (progress < 0) {
            progress = 0;
        } else if (progress > 100) {
            progress = 100;
        }
        control->snapshot.progress = progress;
    }
    give(control);
    return ok;
}

bool job_control_finish(job_control_t* control, job_handle_t handle, bool success, int error_code) {
    if (!take(control)) {
        return false;
    }
    bool ok = handle_equal(handle, control->snapshot.handle);
    if (ok) {
        if (control->snapshot.cancel_requested || control->snapshot.state == JOB_STATE_CANCELLING) {
            control->snapshot.state = JOB_STATE_CANCELLED;
        } else {
            control->snapshot.state = success ? JOB_STATE_SUCCEEDED : JOB_STATE_FAILED;
            if (success) {
                control->snapshot.progress = 100;
            }
        }
        control->snapshot.error_code = error_code;
        control->deadline_us = 0;
    }
    give(control);
    return ok;
}

bool job_control_snapshot(job_control_t* control, job_snapshot_t* out) {
    if (!out || !take(control)) {
        return false;
    }
    *out = control->snapshot;
    give(control);
    return true;
}

bool job_control_current(job_control_t* control, job_handle_t* out) {
    job_snapshot_t snapshot;
    if (!out || !job_control_snapshot(control, &snapshot) || snapshot.state == JOB_STATE_IDLE) {
        return false;
    }
    *out = snapshot.handle;
    return true;
}

bool job_control_wait_terminal(job_control_t* control, job_handle_t handle, uint32_t timeout_ms) {
    TickType_t start = xTaskGetTickCount();
    TickType_t timeout = timeout_ms == UINT32_MAX ? portMAX_DELAY : pdMS_TO_TICKS(timeout_ms);
    for (;;) {
        job_snapshot_t snapshot;
        if (!job_control_snapshot(control, &snapshot)) {
            return false;
        }
        if (!handle_equal(handle, snapshot.handle) || terminal(snapshot.state)) {
            return true;
        }
        if (timeout != portMAX_DELAY && xTaskGetTickCount() - start >= timeout) {
            return false;
        }
        vTaskDelay(pdMS_TO_TICKS(10));
    }
}

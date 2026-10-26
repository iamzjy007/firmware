/**
 * @file job_control.h
 * @brief Bounded single-slot background job lifecycle with generation checks.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct job_control job_control_t;

typedef struct {
    uint32_t id;
    uint32_t generation;
} job_handle_t;

typedef enum {
    JOB_STATE_IDLE = 0,
    JOB_STATE_QUEUED,
    JOB_STATE_RUNNING,
    JOB_STATE_CANCELLING,
    JOB_STATE_CANCELLED,
    JOB_STATE_SUCCEEDED,
    JOB_STATE_FAILED,
} job_state_t;

typedef struct {
    job_handle_t handle;
    job_state_t state;
    int progress;
    int error_code;
    bool cancel_requested;
} job_snapshot_t;

job_control_t* job_control_create(void);
void job_control_destroy(job_control_t* control);

/** Start a new job only when the current slot is idle or terminal. */
bool job_control_start(job_control_t* control, uint32_t deadline_ms, job_handle_t* out);

/** Transition the matching queued job to running. */
bool job_control_begin(job_control_t* control, job_handle_t handle);

/** Request cancellation. Safe to call repeatedly. */
bool job_control_cancel(job_control_t* control, job_handle_t handle);

/** True for cancellation, deadline expiry, or a stale handle. */
bool job_control_should_cancel(job_control_t* control, job_handle_t handle);

bool job_control_set_progress(job_control_t* control, job_handle_t handle, int progress);
bool job_control_finish(job_control_t* control, job_handle_t handle, bool success, int error_code);

bool job_control_snapshot(job_control_t* control, job_snapshot_t* out);
bool job_control_current(job_control_t* control, job_handle_t* out);
bool job_control_wait_terminal(job_control_t* control, job_handle_t handle, uint32_t timeout_ms);

#ifdef __cplusplus
}
#endif


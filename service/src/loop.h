/* Home+ native service: single-threaded poll() event loop with monotonic timers
 * and a thread-safe wakeup queue (loop_post) for worker threads and LS2 callbacks. */
#ifndef HOMEPLUS_SVC_LOOP_H
#define HOMEPLUS_SVC_LOOP_H

#include <stdint.h>

typedef struct Loop Loop;
typedef uint64_t LoopTimerId; /* 0 = invalid / none */

enum {
    LOOP_READ  = 1 << 0,
    LOOP_WRITE = 1 << 1,
    LOOP_ERR   = 1 << 2
};

typedef void (*LoopFdCb)(Loop *loop, int fd, int events, void *ctx);
typedef void (*LoopTimerCb)(Loop *loop, void *ctx);
typedef void (*LoopAsyncCb)(Loop *loop, void *ctx);

Loop *loop_new(void);
void loop_free(Loop *loop);

/* Register/modify/remove a watched fd. Safe to call from inside callbacks. */
int loop_add_fd(Loop *loop, int fd, int events, LoopFdCb cb, void *ctx);
int loop_mod_fd(Loop *loop, int fd, int events);
int loop_del_fd(Loop *loop, int fd);

/* Monotonic timers. repeat_ms == 0 means one-shot. Returns ID (>0) or 0 on OOM.
 * Safe to cancel or reset an ID from any callback (expired IDs are safe no-ops). */
LoopTimerId loop_timer_add(Loop *loop, int64_t delay_ms, int64_t repeat_ms,
                           LoopTimerCb cb, void *ctx);
void loop_timer_cancel(Loop *loop, LoopTimerId id);
int loop_timer_reset(Loop *loop, LoopTimerId id, int64_t delay_ms);

/* Thread-safe: schedules cb(loop, ctx) to run on the event-loop thread and wakes poll(). */
int loop_post(Loop *loop, LoopAsyncCb cb, void *ctx);
/* Drains any currently queued loop_post() callbacks on the loop thread. */
void loop_drain_async(Loop *loop);

/* Runs until loop_stop() is called. Returns 0 on clean exit, -1 on fatal poll error. */
int loop_run(Loop *loop);
/* Runs a single poll iteration (up to timeout_ms, or -1 to block until next timer/event).
 * Returns >=0 events processed, or -1 on error. Useful for unit tests. */
int loop_step(Loop *loop, int timeout_ms);
/* Thread-safe: signals loop_run() to exit cleanly after the current iteration. */
void loop_stop(Loop *loop);
int loop_is_stopped(const Loop *loop);

#endif /* HOMEPLUS_SVC_LOOP_H */

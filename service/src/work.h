/* Home+ native service: bounded worker thread pool for blocking I/O (HTTP/HTTPS,
 * DNS, UDP discovery, subprocesses) with cooperative cancellation and fd shutdown. */
#ifndef HOMEPLUS_SVC_WORK_H
#define HOMEPLUS_SVC_WORK_H

#include <stdint.h>

#include "loop.h"

typedef struct WorkPool WorkPool;
typedef struct WorkTask WorkTask;
typedef uint64_t WorkId; /* 0 = invalid */

/* Runs on a worker thread. Must NOT touch event-loop-owned state directly. */
typedef void (*WorkFn)(WorkTask *task, void *ctx);
/* Runs on the event-loop thread once fn finishes (or on cancellation/shutdown).
 * Guaranteed to be called exactly once for every work_submit() that returns >0. */
typedef void (*WorkDoneCb)(Loop *loop, void *ctx, int cancelled);

WorkPool *work_pool_new(Loop *loop, int num_threads);
/* Cancels pending/running tasks, joins all workers, and invokes remaining done()
 * callbacks with cancelled=1 before freeing the pool so ctx never leaks. */
void work_pool_free(WorkPool *pool);

/* Submits a job. Returns WorkId (>0) on success, 0 on OOM or pool stopping. */
WorkId work_submit(WorkPool *pool, WorkFn fn, WorkDoneCb done, void *ctx);
/* Marks task cancelled and calls shutdown(fd, SHUT_RDWR) if an active fd is registered.
 * Safe no-op if id already finished or is 0. */
void work_cancel(WorkPool *pool, WorkId id);

/* Called inside WorkFn on the worker thread. */
int work_is_cancelled(const WorkTask *task);
/* Registers/clears (-1) the active socket fd so work_cancel() can interrupt blocking I/O. */
void work_set_fd(WorkTask *task, int fd);

#endif /* HOMEPLUS_SVC_WORK_H */

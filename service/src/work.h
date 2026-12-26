/* Home+'s service: threads for what blocks (a request, DNS, a tree of files, a command). A thread starts when a job
 * comes and none is free, up to the pool's most, and ends once it's had nothing to do for ten seconds. A job can be
 * cancelled, which also cuts the connection it says it's waiting on. */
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

WorkPool *work_pool_new(Loop *loop, int max_threads);
/* Cancels pending/running tasks, waits for the threads, and invokes remaining done()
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

/* What the last thread does before it ends, on that thread: there's been no job for a while */
void work_pool_on_quiet(WorkPool *pool, void (*fn)(void));

/* For the tests: how long a thread stays with nothing to do, and how many there are */
void work_pool_set_idle_ms(WorkPool *pool, int ms);
int work_pool_threads(WorkPool *pool);
/* And as when the TV has neither the memory nor a thread for another job: no more are taken while it's on */
void work_pool_refuse(WorkPool *pool, int on);

#endif /* HOMEPLUS_SVC_WORK_H */

/* Threads for what blocks (a request, a tree of files, a command). See work.h. */
#include "work.h"
#include "crash.h"
#include "util.h"

#include <pthread.h>
#include <stdlib.h>
#include <sys/socket.h>

#define STACK_BYTES (1024 * 1024) /* (the TV's own default is 8 MB a thread, out of a 32-bit program's room) */
#define IDLE_MS     10000

struct WorkTask {
    WorkId id;
    WorkFn fn;
    WorkDoneCb done;
    void *ctx;
    int cancelled;
    int fd;
    WorkPool *pool;
    struct WorkTask *next;
};

struct WorkPool {
    Loop *loop;
    int max_threads;
    int idle_ms;

    pthread_mutex_t mu;
    pthread_cond_t wake; /* there's a job, or the pool is going */
    pthread_cond_t gone; /* a thread has ended */
    int nthreads, nidle;
    int stopping, refusing;
    void (*quiet)(void);
    WorkId next_id;

    WorkTask *q_head, *q_tail;
    int nqueued;
    WorkTask *active; /* what the threads are doing */
};

static void run_done(Loop *loop, void *arg)
{
    WorkTask *t = arg;
    WorkDoneCb done = t->done;
    void *ctx = t->ctx;
    int cancelled = t->cancelled;
    free(t);
    if (done) done(loop, ctx, cancelled);
}

static void active_remove(WorkPool *pool, WorkTask *t)
{
    WorkTask **pp = &pool->active;
    while (*pp && *pp != t) pp = &(*pp)->next;
    if (*pp) *pp = t->next;
    t->next = NULL;
}

/* 0: nothing came in all that while, and the thread can go */
static int wait_for_job(WorkPool *pool)
{
    pool->nidle++;
    int woken = cond_wait_ms(&pool->wake, &pool->mu, pool->idle_ms);
    pool->nidle--;
    return woken || pool->q_head || pool->stopping;
}

static void *worker_main(void *arg)
{
    WorkPool *pool = arg;
    crash_thread();
    pthread_mutex_lock(&pool->mu);
    for (;;) {
        WorkTask *t = pool->q_head;
        if (!t) {
            if (pool->stopping) break;
            if (wait_for_job(pool)) continue;
            if (pool->nthreads > 1 || !pool->quiet) break;
            pthread_mutex_unlock(&pool->mu);
            pool->quiet();
            pthread_mutex_lock(&pool->mu);
            if (!pool->q_head) break; /* (else one came meanwhile, for this thread if there can be no other) */
            continue;
        }
        pool->q_head = t->next;
        if (!pool->q_head) pool->q_tail = NULL;
        pool->nqueued--;
        if (!t->cancelled) {
            t->next = pool->active;
            pool->active = t;
            pthread_mutex_unlock(&pool->mu);
            t->fn(t, t->ctx);
            pthread_mutex_lock(&pool->mu);
            active_remove(pool, t);
        }
        if (loop_post(pool->loop, run_done, t) < 0) free(t); /* (out of memory) */
    }
    pool->nthreads--;
    pthread_cond_signal(&pool->gone);
    pthread_mutex_unlock(&pool->mu);
    return NULL;
}

static int start_thread(WorkPool *pool)
{
    pthread_t th;
    pthread_attr_t attr;
    if (pthread_attr_init(&attr) != 0) return 0;
    pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
    pthread_attr_setstacksize(&attr, STACK_BYTES);
    int ok = pthread_create(&th, &attr, worker_main, pool) == 0;
    pthread_attr_destroy(&attr);
    if (ok) pool->nthreads++;
    return ok;
}

WorkPool *work_pool_new(Loop *loop, int max_threads)
{
    if (!loop) return NULL;
    WorkPool *pool = calloc(1, sizeof *pool);
    if (!pool) return NULL;
    pool->loop = loop;
    pool->max_threads = max_threads > 0 ? max_threads : 8;
    pool->idle_ms = IDLE_MS;
    pool->next_id = 1;
    pthread_mutex_init(&pool->mu, NULL);
    cond_init(&pool->wake);
    pthread_cond_init(&pool->gone, NULL);
    return pool;
}

void work_pool_free(WorkPool *pool)
{
    if (!pool) return;
    pthread_mutex_lock(&pool->mu);
    pool->stopping = 1;
    for (WorkTask *t = pool->q_head; t; t = t->next) t->cancelled = 1;
    for (WorkTask *t = pool->active; t; t = t->next) {
        t->cancelled = 1;
        if (t->fd >= 0) shutdown(t->fd, SHUT_RDWR);
    }
    pthread_cond_broadcast(&pool->wake);
    while (pool->nthreads > 0) pthread_cond_wait(&pool->gone, &pool->mu);
    pthread_mutex_unlock(&pool->mu);

    loop_drain_async(pool->loop); /* every done() before the pool is gone */

    pthread_cond_destroy(&pool->wake);
    pthread_cond_destroy(&pool->gone);
    pthread_mutex_destroy(&pool->mu);
    free(pool);
}

WorkId work_submit(WorkPool *pool, WorkFn fn, WorkDoneCb done, void *ctx)
{
    if (!pool || !fn) return 0;
    WorkTask *t = calloc(1, sizeof *t);
    if (!t) return 0;
    t->fn = fn;
    t->done = done;
    t->ctx = ctx;
    t->fd = -1;
    t->pool = pool;

    pthread_mutex_lock(&pool->mu);
    /* A thread for it, unless one is free. (Without any, nothing would ever run it.) */
    int free_one = pool->nqueued < pool->nidle, open = !pool->stopping && !pool->refusing;
    int started = open && !free_one && pool->nthreads < pool->max_threads && start_thread(pool);
    if (!open || (!started && pool->nthreads == 0)) {
        pthread_mutex_unlock(&pool->mu);
        free(t);
        return 0;
    }
    WorkId id = t->id = pool->next_id++;
    if (pool->q_tail) pool->q_tail->next = t;
    else pool->q_head = t;
    pool->q_tail = t;
    pool->nqueued++;
    pthread_cond_signal(&pool->wake);
    pthread_mutex_unlock(&pool->mu);
    return id;
}

void work_cancel(WorkPool *pool, WorkId id)
{
    if (!pool || id == 0) return;
    pthread_mutex_lock(&pool->mu);
    for (WorkTask *t = pool->q_head; t; t = t->next) {
        if (t->id == id) { t->cancelled = 1; break; }
    }
    for (WorkTask *t = pool->active; t; t = t->next) {
        if (t->id == id) {
            t->cancelled = 1;
            if (t->fd >= 0) shutdown(t->fd, SHUT_RDWR);
            break;
        }
    }
    pthread_mutex_unlock(&pool->mu);
}

int work_is_cancelled(const WorkTask *task)
{
    if (!task) return 0;
    pthread_mutex_lock(&task->pool->mu);
    int c = task->cancelled;
    pthread_mutex_unlock(&task->pool->mu);
    return c;
}

void work_set_fd(WorkTask *task, int fd)
{
    if (!task) return;
    pthread_mutex_lock(&task->pool->mu);
    task->fd = fd;
    int c = task->cancelled;
    pthread_mutex_unlock(&task->pool->mu);
    if (c && fd >= 0) shutdown(fd, SHUT_RDWR);
}

void work_pool_on_quiet(WorkPool *pool, void (*fn)(void))
{
    pthread_mutex_lock(&pool->mu);
    pool->quiet = fn;
    pthread_mutex_unlock(&pool->mu);
}

void work_pool_set_idle_ms(WorkPool *pool, int ms)
{
    pthread_mutex_lock(&pool->mu);
    pool->idle_ms = ms;
    pthread_mutex_unlock(&pool->mu);
}

int work_pool_threads(WorkPool *pool)
{
    pthread_mutex_lock(&pool->mu);
    int n = pool->nthreads;
    pthread_mutex_unlock(&pool->mu);
    return n;
}

void work_pool_refuse(WorkPool *pool, int on)
{
    pthread_mutex_lock(&pool->mu);
    pool->refusing = on;
    pthread_mutex_unlock(&pool->mu);
}

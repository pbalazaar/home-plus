/* Home+ native service: bounded worker thread pool. See work.h. */
#include "work.h"

#include <pthread.h>
#include <stdlib.h>
#include <sys/socket.h>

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

typedef struct {
    WorkDoneCb done;
    void *ctx;
    int cancelled;
} WorkComp;

struct WorkPool {
    Loop *loop;
    int nthreads;
    pthread_t *threads;

    pthread_mutex_t mu;
    pthread_cond_t cv;
    int stopping;
    WorkId next_id;

    WorkTask *q_head, *q_tail;
    WorkTask *active; /* linked list of currently running tasks */
};

static void run_comp(Loop *loop, void *arg)
{
    WorkComp *c = arg;
    WorkDoneCb done = c->done;
    void *ctx = c->ctx;
    int cancelled = c->cancelled;
    free(c);
    if (done) done(loop, ctx, cancelled);
}

static void post_completion(WorkPool *pool, WorkDoneCb done, void *ctx, int cancelled)
{
    if (!done) return;
    WorkComp *c = malloc(sizeof *c);
    if (!c) {
        /* Last resort if OOM; shouldn't happen on normal systems */
        return;
    }
    c->done = done;
    c->ctx = ctx;
    c->cancelled = cancelled;
    if (loop_post(pool->loop, run_comp, c) < 0) {
        free(c);
    }
}

static void active_remove(WorkPool *pool, WorkTask *t)
{
    WorkTask **pp = &pool->active;
    while (*pp) {
        if (*pp == t) {
            *pp = t->next;
            t->next = NULL;
            return;
        }
        pp = &(*pp)->next;
    }
}

static void *worker_main(void *arg)
{
    WorkPool *pool = arg;
    for (;;) {
        pthread_mutex_lock(&pool->mu);
        while (!pool->stopping && !pool->q_head) {
            pthread_cond_wait(&pool->cv, &pool->mu);
        }
        if (pool->stopping && !pool->q_head) {
            pthread_mutex_unlock(&pool->mu);
            return NULL;
        }
        WorkTask *t = pool->q_head;
        pool->q_head = t->next;
        if (!pool->q_head) pool->q_tail = NULL;

        if (t->cancelled || pool->stopping) {
            WorkDoneCb done = t->done;
            void *ctx = t->ctx;
            pthread_mutex_unlock(&pool->mu);
            free(t);
            post_completion(pool, done, ctx, 1);
            continue;
        }

        t->next = pool->active;
        pool->active = t;
        pthread_mutex_unlock(&pool->mu);

        t->fn(t, t->ctx);

        pthread_mutex_lock(&pool->mu);
        active_remove(pool, t);
        t->fd = -1;
        int cancelled = t->cancelled;
        WorkDoneCb done = t->done;
        void *ctx = t->ctx;
        pthread_mutex_unlock(&pool->mu);

        free(t);
        post_completion(pool, done, ctx, cancelled);
    }
}

WorkPool *work_pool_new(Loop *loop, int num_threads)
{
    if (!loop) return NULL;
    if (num_threads <= 0) num_threads = 8;
    WorkPool *pool = calloc(1, sizeof *pool);
    if (!pool) return NULL;
    pool->loop = loop;
    pool->nthreads = num_threads;
    pool->next_id = 1;
    pthread_mutex_init(&pool->mu, NULL);
    pthread_cond_init(&pool->cv, NULL);
    pool->threads = calloc((size_t)num_threads, sizeof *pool->threads);
    if (!pool->threads) {
        pthread_cond_destroy(&pool->cv);
        pthread_mutex_destroy(&pool->mu);
        free(pool);
        return NULL;
    }
    for (int i = 0; i < num_threads; i++) {
        if (pthread_create(&pool->threads[i], NULL, worker_main, pool) != 0) {
            pool->nthreads = i;
            work_pool_free(pool);
            return NULL;
        }
    }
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
    pthread_cond_broadcast(&pool->cv);
    pthread_mutex_unlock(&pool->mu);

    for (int i = 0; i < pool->nthreads; i++) {
        pthread_join(pool->threads[i], NULL);
    }
    /* Ensure every completion posted by workers runs and frees its ctx before pool vanishes. */
    loop_drain_async(pool->loop);

    pthread_cond_destroy(&pool->cv);
    pthread_mutex_destroy(&pool->mu);
    free(pool->threads);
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
    if (pool->stopping) {
        pthread_mutex_unlock(&pool->mu);
        free(t);
        return 0;
    }
    WorkId id = pool->next_id++;
    if (id == 0) id = pool->next_id++;
    t->id = id;
    if (pool->q_tail) pool->q_tail->next = t;
    else pool->q_head = t;
    pool->q_tail = t;
    pthread_cond_signal(&pool->cv);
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

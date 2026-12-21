/* Home+ native service: single-threaded poll() event loop. See loop.h. */
#include "loop.h"
#include "util.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

typedef struct {
    int fd;
    int events;
    int deleted;
    LoopFdCb cb;
    void *ctx;
} FdWatch;

typedef struct {
    LoopTimerId id;
    int64_t due_ms;
    int64_t repeat_ms;
    int active;
    LoopTimerCb cb;
    void *ctx;
} TimerEntry;

typedef struct AsyncItem {
    LoopAsyncCb cb;
    void *ctx;
    struct AsyncItem *next;
} AsyncItem;

struct Loop {
    FdWatch *fds;
    size_t nfds, fds_cap;
    int fds_dirty;

    TimerEntry *timers;
    size_t ntimers, timers_cap;
    LoopTimerId next_timer_id;

    int wake_pipe[2];
    pthread_mutex_t mu;
    AsyncItem *async_head, *async_tail;
    int stopped;
};

static void wake_loop(Loop *loop)
{
    char b = 1;
    ssize_t r;
    do {
        r = write(loop->wake_pipe[1], &b, 1);
    } while (r < 0 && errno == EINTR);
}

static void drain_pipe(int fd)
{
    char buf[128];
    while (read(fd, buf, sizeof buf) > 0) {
    }
}

Loop *loop_new(void)
{
    Loop *loop = calloc(1, sizeof *loop);
    if (!loop) return NULL;
    if (pipe(loop->wake_pipe) < 0) {
        free(loop);
        return NULL;
    }
    for (int i = 0; i < 2; i++) {
        (void)fcntl(loop->wake_pipe[i], F_SETFD, FD_CLOEXEC);
        (void)fcntl(loop->wake_pipe[i], F_SETFL, O_NONBLOCK);
    }
    pthread_mutex_init(&loop->mu, NULL);
    loop->next_timer_id = 1;
    return loop;
}

void loop_free(Loop *loop)
{
    if (!loop) return;
    pthread_mutex_lock(&loop->mu);
    AsyncItem *it = loop->async_head;
    loop->async_head = loop->async_tail = NULL;
    pthread_mutex_unlock(&loop->mu);
    while (it) {
        AsyncItem *next = it->next;
        free(it);
        it = next;
    }
    pthread_mutex_destroy(&loop->mu);
    close(loop->wake_pipe[0]);
    close(loop->wake_pipe[1]);
    free(loop->fds);
    free(loop->timers);
    free(loop);
}

int loop_add_fd(Loop *loop, int fd, int events, LoopFdCb cb, void *ctx)
{
    if (!loop || fd < 0 || !cb) return -1;
    /* Replace if already watched */
    for (size_t i = 0; i < loop->nfds; i++) {
        if (!loop->fds[i].deleted && loop->fds[i].fd == fd) {
            loop->fds[i].events = events;
            loop->fds[i].cb = cb;
            loop->fds[i].ctx = ctx;
            return 0;
        }
    }
    if (loop->nfds == loop->fds_cap) {
        size_t cap = loop->fds_cap ? loop->fds_cap * 2 : 16;
        FdWatch *p = realloc(loop->fds, cap * sizeof *p);
        if (!p) return -1;
        loop->fds = p;
        loop->fds_cap = cap;
    }
    loop->fds[loop->nfds++] = (FdWatch){
        .fd = fd, .events = events, .deleted = 0, .cb = cb, .ctx = ctx
    };
    return 0;
}

int loop_mod_fd(Loop *loop, int fd, int events)
{
    if (!loop || fd < 0) return -1;
    for (size_t i = 0; i < loop->nfds; i++) {
        if (!loop->fds[i].deleted && loop->fds[i].fd == fd) {
            loop->fds[i].events = events;
            return 0;
        }
    }
    return -1;
}

int loop_del_fd(Loop *loop, int fd)
{
    if (!loop || fd < 0) return -1;
    for (size_t i = 0; i < loop->nfds; i++) {
        if (!loop->fds[i].deleted && loop->fds[i].fd == fd) {
            loop->fds[i].deleted = 1;
            loop->fds[i].fd = -1;
            loop->fds_dirty = 1;
            return 0;
        }
    }
    return -1;
}

static void compact_fds(Loop *loop)
{
    if (!loop->fds_dirty) return;
    size_t out = 0;
    for (size_t i = 0; i < loop->nfds; i++) {
        if (!loop->fds[i].deleted) {
            if (out != i) loop->fds[out] = loop->fds[i];
            out++;
        }
    }
    loop->nfds = out;
    loop->fds_dirty = 0;
}

LoopTimerId loop_timer_add(Loop *loop, int64_t delay_ms, int64_t repeat_ms,
                           LoopTimerCb cb, void *ctx)
{
    if (!loop || !cb) return 0;
    if (delay_ms < 0) delay_ms = 0;
    if (repeat_ms < 0) repeat_ms = 0;

    /* Reuse an inactive slot if available */
    size_t slot = loop->ntimers;
    for (size_t i = 0; i < loop->ntimers; i++) {
        if (!loop->timers[i].active) { slot = i; break; }
    }
    if (slot == loop->ntimers) {
        if (loop->ntimers == loop->timers_cap) {
            size_t cap = loop->timers_cap ? loop->timers_cap * 2 : 16;
            TimerEntry *p = realloc(loop->timers, cap * sizeof *p);
            if (!p) return 0;
            loop->timers = p;
            loop->timers_cap = cap;
        }
        loop->ntimers++;
    }
    LoopTimerId id = loop->next_timer_id++;
    if (id == 0) id = loop->next_timer_id++;
    loop->timers[slot] = (TimerEntry){
        .id = id,
        .due_ms = monotonic_ms() + delay_ms,
        .repeat_ms = repeat_ms,
        .active = 1,
        .cb = cb,
        .ctx = ctx
    };
    return id;
}

void loop_timer_cancel(Loop *loop, LoopTimerId id)
{
    if (!loop || id == 0) return;
    for (size_t i = 0; i < loop->ntimers; i++) {
        if (loop->timers[i].active && loop->timers[i].id == id) {
            loop->timers[i].active = 0;
            return;
        }
    }
}

int loop_timer_reset(Loop *loop, LoopTimerId id, int64_t delay_ms)
{
    if (!loop || id == 0) return -1;
    if (delay_ms < 0) delay_ms = 0;
    for (size_t i = 0; i < loop->ntimers; i++) {
        if (loop->timers[i].active && loop->timers[i].id == id) {
            loop->timers[i].due_ms = monotonic_ms() + delay_ms;
            return 0;
        }
    }
    return -1;
}

int loop_post(Loop *loop, LoopAsyncCb cb, void *ctx)
{
    if (!loop || !cb) return -1;
    AsyncItem *it = malloc(sizeof *it);
    if (!it) return -1;
    it->cb = cb;
    it->ctx = ctx;
    it->next = NULL;

    pthread_mutex_lock(&loop->mu);
    if (loop->async_tail) loop->async_tail->next = it;
    else loop->async_head = it;
    loop->async_tail = it;
    pthread_mutex_unlock(&loop->mu);

    wake_loop(loop);
    return 0;
}

void loop_drain_async(Loop *loop)
{
    if (!loop) return;
    for (;;) {
        pthread_mutex_lock(&loop->mu);
        AsyncItem *list = loop->async_head;
        loop->async_head = loop->async_tail = NULL;
        pthread_mutex_unlock(&loop->mu);
        if (!list) break;
        while (list) {
            AsyncItem *next = list->next;
            LoopAsyncCb cb = list->cb;
            void *ctx = list->ctx;
            free(list);
            cb(loop, ctx);
            list = next;
        }
    }
}

void loop_stop(Loop *loop)
{
    if (!loop) return;
    pthread_mutex_lock(&loop->mu);
    loop->stopped = 1;
    pthread_mutex_unlock(&loop->mu);
    wake_loop(loop);
}

int loop_is_stopped(const Loop *loop)
{
    if (!loop) return 1;
    pthread_mutex_lock((pthread_mutex_t *)&loop->mu);
    int s = loop->stopped;
    pthread_mutex_unlock((pthread_mutex_t *)&loop->mu);
    return s;
}

static int compute_timeout(Loop *loop, int cap_ms)
{
    /* If async items are already queued, don't block. */
    pthread_mutex_lock(&loop->mu);
    int has_async = loop->async_head != NULL || loop->stopped;
    pthread_mutex_unlock(&loop->mu);
    if (has_async) return 0;

    int64_t now = monotonic_ms();
    int64_t best = cap_ms >= 0 ? (int64_t)cap_ms : -1;
    for (size_t i = 0; i < loop->ntimers; i++) {
        if (!loop->timers[i].active) continue;
        int64_t diff = loop->timers[i].due_ms - now;
        if (diff <= 0) return 0;
        if (best < 0 || diff < best) best = diff;
    }
    if (best > 60000) best = 60000;
    return (int)best;
}

static int fire_due_timers(Loop *loop)
{
    int fired = 0;
    int64_t now = monotonic_ms();
    LoopTimerId limit_id = loop->next_timer_id;
    for (;;) {
        size_t best = (size_t)-1;
        for (size_t i = 0; i < loop->ntimers; i++) {
            TimerEntry *t = &loop->timers[i];
            if (!t->active || t->id >= limit_id || t->due_ms > now) continue;
            /* (due at the same time: in the order they were added, whichever slots they have) */
            if (best == (size_t)-1 || t->due_ms < loop->timers[best].due_ms ||
                (t->due_ms == loop->timers[best].due_ms && t->id < loop->timers[best].id)) best = i;
        }
        if (best == (size_t)-1) break;
        TimerEntry *t = &loop->timers[best];
        LoopTimerCb cb = t->cb;
        void *ctx = t->ctx;
        if (t->repeat_ms > 0) {
            t->due_ms = now + t->repeat_ms;
            /* Ensure a repeating timer fires at most once per step */
            if (t->due_ms <= now) t->due_ms = now + 1;
        } else {
            t->active = 0;
        }
        fired++;
        cb(loop, ctx);
    }
    return fired;
}

int loop_step(Loop *loop, int timeout_ms)
{
    if (!loop) return -1;
    compact_fds(loop);

    size_t n = loop->nfds;
    struct pollfd stack_pfds[64];
    struct pollfd *pfds = (n + 1 <= 64) ? stack_pfds : malloc((n + 1) * sizeof *pfds);
    if (!pfds) return -1;

    pfds[0].fd = loop->wake_pipe[0];
    pfds[0].events = POLLIN;
    pfds[0].revents = 0;
    for (size_t i = 0; i < n; i++) {
        pfds[i + 1].fd = loop->fds[i].fd;
        short ev = 0;
        if (loop->fds[i].events & LOOP_READ) ev |= POLLIN;
        if (loop->fds[i].events & LOOP_WRITE) ev |= POLLOUT;
        pfds[i + 1].events = ev;
        pfds[i + 1].revents = 0;
    }

    int wait_ms = compute_timeout(loop, timeout_ms);
    int pr;
    do {
        pr = poll(pfds, (nfds_t)(n + 1), wait_ms);
    } while (pr < 0 && errno == EINTR);

    if (pr < 0) {
        if (pfds != stack_pfds) free(pfds);
        return -1;
    }

    int processed = 0;
    if (pfds[0].revents & POLLIN) {
        drain_pipe(loop->wake_pipe[0]);
        processed++;
    }
    loop_drain_async(loop);

    /* Snapshot ready fds (cb may mutate loop->fds!) */
    for (size_t i = 0; i < n; i++) {
        short rev = pfds[i + 1].revents;
        if (!rev) continue;
        int fd = pfds[i + 1].fd;
        LoopFdCb cb = NULL;
        void *ctx = NULL;
        for (size_t j = 0; j < loop->nfds; j++) {
            if (!loop->fds[j].deleted && loop->fds[j].fd == fd) {
                cb = loop->fds[j].cb;
                ctx = loop->fds[j].ctx;
                break;
            }
        }
        if (!cb) continue;
        int ev = 0;
        if (rev & (POLLIN | POLLHUP)) ev |= LOOP_READ;
        if (rev & POLLOUT) ev |= LOOP_WRITE;
        if (rev & (POLLERR | POLLNVAL)) ev |= LOOP_ERR;
        processed++;
        cb(loop, fd, ev, ctx);
    }

    if (pfds != stack_pfds) free(pfds);

    processed += fire_due_timers(loop);
    loop_drain_async(loop);
    compact_fds(loop);
    return processed;
}

int loop_run(Loop *loop)
{
    if (!loop) return -1;
    while (!loop_is_stopped(loop)) {
        if (loop_step(loop, -1) < 0) return -1;
    }
    return 0;
}

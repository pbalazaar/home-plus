/* Unit tests for service/src/loop.c and service/src/work.c */
#include "loop.h"
#include "util.h"
#include "work.h"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

static int failures;

#define CHECK(cond, ...)                                    \
    do {                                                    \
        if (!(cond)) {                                      \
            failures++;                                     \
            printf("  FAIL (line %d): ", __LINE__);         \
            printf(__VA_ARGS__);                            \
            printf("\n");                                   \
        }                                                   \
    } while (0)

typedef struct {
    int count;
    LoopTimerId other;
    int self_cancel;
} TimerState;

static void on_once(Loop *loop, void *ctx)
{
    TimerState *st = ctx;
    st->count++;
    if (st->other) loop_timer_cancel(loop, st->other);
}

static void on_repeat(Loop *loop, void *ctx)
{
    TimerState *st = ctx;
    st->count++;
    if (st->count >= 3 && st->self_cancel) {
        loop_timer_cancel(loop, st->other);
        loop_stop(loop);
    }
}

static void test_timers(void)
{
    Loop *loop = loop_new();
    CHECK(loop != NULL, "loop_new");

    TimerState a = { 0 }, b = { 0 }, rep = { .self_cancel = 1 };
    LoopTimerId tb = loop_timer_add(loop, 80, 0, on_once, &b);
    a.other = tb;
    LoopTimerId ta = loop_timer_add(loop, 20, 0, on_once, &a);
    LoopTimerId tr = loop_timer_add(loop, 15, 15, on_repeat, &rep);
    rep.other = tr;

    CHECK(ta > 0 && tb > 0 && tr > 0, "timer ids valid");
    CHECK(loop_run(loop) == 0, "loop_run");
    CHECK(a.count == 1, "one-shot a fired once (%d)", a.count);
    CHECK(b.count == 0, "cancelled timer b never fired (%d)", b.count);
    CHECK(rep.count == 3, "repeating timer fired 3 times (%d)", rep.count);
    /* Canceling already-expired ID is a safe no-op */
    loop_timer_cancel(loop, ta);
    loop_timer_cancel(loop, 0);
    loop_free(loop);
}

typedef struct {
    int got;
    char buf[16];
} PipeCtx;

static void on_pipe_read(Loop *loop, int fd, int events, void *ctx)
{
    PipeCtx *pc = ctx;
    if (events & LOOP_READ) {
        ssize_t n = read(fd, pc->buf, sizeof pc->buf - 1);
        if (n > 0) {
            pc->buf[n] = '\0';
            pc->got = 1;
        }
        loop_del_fd(loop, fd);
        loop_stop(loop);
    }
}

static void on_async(Loop *loop, void *ctx)
{
    int *flag = ctx;
    *flag = 77;
    loop_stop(loop);
}

typedef struct {
    Loop *loop;
    int *flag;
} PosterArgs;

static void *poster_thread(void *arg)
{
    PosterArgs *pa = arg;
    usleep(20000);
    loop_post(pa->loop, on_async, pa->flag);
    return NULL;
}

static void test_fd_and_async(void)
{
    Loop *loop = loop_new();
    int pfd[2];
    CHECK(pipe(pfd) == 0, "pipe");
    PipeCtx pc = { 0 };
    CHECK(loop_add_fd(loop, pfd[0], LOOP_READ, on_pipe_read, &pc) == 0, "add_fd");
    CHECK(write(pfd[1], "ping", 4) == 4, "write pipe");
    CHECK(loop_run(loop) == 0, "loop_run fd");
    CHECK(pc.got == 1 && !strcmp(pc.buf, "ping"), "pipe data '%s'", pc.buf);
    close(pfd[0]);
    close(pfd[1]);
    loop_free(loop);

    /* Cross-thread loop_post wakeup */
    loop = loop_new();
    int flag = 0;
    PosterArgs pa = { loop, &flag };
    pthread_t th;
    CHECK(pthread_create(&th, NULL, poster_thread, &pa) == 0, "pthread_create");
    CHECK(loop_run(loop) == 0, "loop_run async");
    pthread_join(th, NULL);
    CHECK(flag == 77, "async cb ran (%d)", flag);
    loop_free(loop);
}

typedef struct {
    int val;
    int done_called;
    int cancelled;
    int sock_fd;
    int *remaining;
} JobCtx;

static void job_compute(WorkTask *task, void *arg)
{
    (void)task;
    JobCtx *j = arg;
    usleep(10000);
    j->val *= 2;
}

static void job_done(Loop *loop, void *arg, int cancelled)
{
    JobCtx *j = arg;
    j->done_called = 1;
    j->cancelled = cancelled;
    if (j->remaining && --(*j->remaining) == 0) loop_stop(loop);
}

static void job_blocking_recv(WorkTask *task, void *arg)
{
    JobCtx *j = arg;
    work_set_fd(task, j->sock_fd);
    char c;
    (void)recv(j->sock_fd, &c, 1, 0);
    work_set_fd(task, -1);
}

static void on_cancel_timer(Loop *loop, void *ctx)
{
    (void)loop;
    struct { WorkPool *pool; WorkId id; } *p = ctx;
    work_cancel(p->pool, p->id);
}

static void test_work_pool(void)
{
    Loop *loop = loop_new();
    WorkPool *pool = work_pool_new(loop, 4);
    CHECK(pool != NULL, "work_pool_new");

    int rem = 6;
    JobCtx jobs[6];
    for (int i = 0; i < 6; i++) {
        memset(&jobs[i], 0, sizeof jobs[i]);
        jobs[i].val = i + 1;
        jobs[i].remaining = &rem;
        CHECK(work_submit(pool, job_compute, job_done, &jobs[i]) > 0, "submit %d", i);
    }
    CHECK(loop_run(loop) == 0, "loop_run work");
    for (int i = 0; i < 6; i++) {
        CHECK(jobs[i].done_called && !jobs[i].cancelled && jobs[i].val == (i + 1) * 2,
              "job %d result=%d", i, jobs[i].val);
    }

    /* Cancellation interrupting a blocking socket recv */
    work_pool_free(pool);
    loop_free(loop);
    loop = loop_new();
    pool = work_pool_new(loop, 2);

    int sv[2];
    CHECK(socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0, "socketpair");
    int rem2 = 1;
    JobCtx cj = { .sock_fd = sv[0], .remaining = &rem2 };
    int64_t t0 = monotonic_ms();
    WorkId wid = work_submit(pool, job_blocking_recv, job_done, &cj);
    CHECK(wid > 0, "submit blocking job");
    struct { WorkPool *pool; WorkId id; } cinfo = { pool, wid };
    loop_timer_add(loop, 40, 0, on_cancel_timer, &cinfo);
    CHECK(loop_run(loop) == 0, "loop_run cancel");
    int64_t took = monotonic_ms() - t0;
    CHECK(cj.done_called == 1 && cj.cancelled == 1, "cancel delivered");
    CHECK(took < 1000, "cancel interrupted promptly (%lld ms)", (long long)took);
    close(sv[0]);
    close(sv[1]);

    work_pool_free(pool);
    loop_free(loop);
}

int main(void)
{
    test_timers();
    test_fd_and_async();
    test_work_pool();
    if (failures) {
        printf("loop_test: %d failure(s)\n", failures);
        return 1;
    }
    printf("loop_test: ok\n");
    return 0;
}

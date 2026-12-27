/* Unit tests for service/src/loop.c and service/src/work.c */
#include "loop.h"
#include "util.h"
#include "work.h"

#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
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

static void on_letter(Loop *loop, void *ctx)
{
    (void)loop;
    static char *const word[] = { "a", "b", "c" };
    char **out = ctx;
    /* (each timer has its own letter: which one is in its ctx's second place) */
    strcat(out[0], word[(size_t)(uintptr_t)out[1]]);
}

/* Two timers due at the same time run in the order they were added, as JavaScript's do, though the second has taken
 * the place of an older one */
static void test_same_time(void)
{
    Loop *loop = loop_new();
    char said[8] = "";
    char *a[] = { said, (char *)(uintptr_t)0 }, *b[] = { said, (char *)(uintptr_t)1 }, *c[] = { said, (char *)(uintptr_t)2 };
    LoopTimerId old = loop_timer_add(loop, 5, 0, on_letter, a);
    loop_timer_add(loop, 5, 0, on_letter, b);
    loop_timer_cancel(loop, old);
    loop_timer_add(loop, 5, 0, on_letter, c);
    int64_t until = monotonic_ms() + 1000;
    while (strlen(said) < 2 && monotonic_ms() < until) loop_step(loop, 50);
    CHECK(!strcmp(said, "bc"), "in the order they were added: '%s'", said);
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
    int at[2]; /* both ready at once */
    int pipe[2]; /* what takes the number of the one that's closed */
    int first, fresh;
} Reused;

static void on_fresh(Loop *loop, int fd, int events, void *ctx)
{
    ((Reused *)ctx)->fresh++;
}

static void on_first(Loop *loop, int fd, int events, void *ctx)
{
    Reused *r = ctx;
    int other = fd == r->at[0] ? r->at[1] : r->at[0];
    r->first++;
    loop_del_fd(loop, fd);
    loop_del_fd(loop, other);
    CHECK(dup2(r->pipe[0], other) == other, "dup2 (it closes the old one)");
    loop_add_fd(loop, other, LOOP_READ, on_fresh, r);
}

/* What one callback closes isn't called any more, and neither is what gets its number, until it's ready itself */
static void test_reused_fd(void)
{
    Loop *loop = loop_new();
    Reused r = { 0 };
    int a[2], b[2];
    CHECK(pipe(a) == 0 && pipe(b) == 0 && pipe(r.pipe) == 0, "pipes");
    CHECK(write(a[1], "a", 1) == 1 && write(b[1], "b", 1) == 1, "both ready");
    r.at[0] = a[0];
    r.at[1] = b[0];
    for (int i = 0; i < 2; i++) loop_add_fd(loop, r.at[i], LOOP_READ, on_first, &r);
    loop_step(loop, 100);
    CHECK(r.first == 1, "called %d times", r.first);
    CHECK(r.fresh == 0, "the new one, with nothing to read, was given the old one's events");
    CHECK(write(r.pipe[1], "c", 1) == 1, "write");
    loop_step(loop, 100);
    CHECK(r.fresh == 1, "the new one is watched (%d)", r.fresh);
    loop_free(loop);
    for (int i = 0; i < 2; i++) {
        close(a[i]);
        close(b[i]);
        close(r.pipe[i]);
    }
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

/* What the last thread does before it goes */
static int quiets; /* (read once that thread has gone) */
static void on_quiet(void) { quiets++; }

static WorkPool *quiet_pool;
static JobCtx quiet_job;
static int quiet_left;
static void on_quiet_with_a_job(void)
{
    if (quiet_job.remaining) return;
    quiet_job = (JobCtx){ .val = 5, .remaining = &quiet_left };
    work_submit(quiet_pool, job_compute, job_done, &quiet_job);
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

static pthread_mutex_t busy_mu = PTHREAD_MUTEX_INITIALIZER;
static int busy, busiest;

static void job_counted(WorkTask *task, void *arg)
{
    (void)task;
    JobCtx *j = arg;
    pthread_mutex_lock(&busy_mu);
    if (++busy > busiest) busiest = busy;
    pthread_mutex_unlock(&busy_mu);
    usleep(5000);
    j->val = 1;
    pthread_mutex_lock(&busy_mu);
    busy--;
    pthread_mutex_unlock(&busy_mu);
}

static void job_own_stack(WorkTask *task, void *arg)
{
    (void)task;
    stack_t has;
    ((JobCtx *)arg)->val = sigaltstack(NULL, &has) == 0 && !(has.ss_flags & SS_DISABLE);
}

/* Threads come as they're needed: a job doesn't wait behind ones that block, there are never more than the pool's
 * most, and they go when there's nothing to do */
static void test_work_threads(void)
{
    Loop *loop = loop_new();
    WorkPool *pool = work_pool_new(loop, 3);
    CHECK(work_pool_threads(pool) == 0, "none before there's a job");

    /* (a socket each: one's end would let the other go before it's cancelled) */
    int sv[2][2];
    CHECK(socketpair(AF_UNIX, SOCK_STREAM, 0, sv[0]) == 0 && socketpair(AF_UNIX, SOCK_STREAM, 0, sv[1]) == 0, "socketpair");
    int blocked = 2, quick = 1;
    JobCtx slow[2] = { { .sock_fd = sv[0][0], .remaining = &blocked }, { .sock_fd = sv[1][0], .remaining = &blocked } };
    JobCtx fast = { .val = 21, .remaining = &quick };
    WorkId ids[2];
    for (int i = 0; i < 2; i++) ids[i] = work_submit(pool, job_blocking_recv, job_done, &slow[i]);
    CHECK(work_submit(pool, job_compute, job_done, &fast) > 0, "a third job");
    int64_t until = monotonic_ms() + 2000;
    while (!fast.done_called && monotonic_ms() < until) loop_step(loop, 50);
    CHECK(fast.done_called && fast.val == 42, "done while two others wait");
    CHECK(!slow[0].done_called && !slow[1].done_called, "(they still wait)");
    CHECK(work_pool_threads(pool) == 3, "%d threads", work_pool_threads(pool));
    for (int i = 0; i < 2; i++) work_cancel(pool, ids[i]);
    while (blocked && monotonic_ms() < until) loop_step(loop, 50);
    CHECK(slow[0].cancelled && slow[1].cancelled, "both cancelled");

    int rem = 20;
    JobCtx many[20];
    memset(many, 0, sizeof many);
    for (int i = 0; i < 20; i++) {
        many[i].remaining = &rem;
        CHECK(work_submit(pool, job_counted, job_done, &many[i]) > 0, "job %d", i);
    }
    until = monotonic_ms() + 5000;
    while (rem && monotonic_ms() < until) loop_step(loop, 50);
    CHECK(rem == 0, "%d left undone", rem);
    CHECK(busiest <= 3, "%d at once", busiest);

    work_pool_set_idle_ms(pool, 20);
    JobCtx crash = { .remaining = &quick };
    quick = 1;
    work_submit(pool, job_own_stack, job_done, &crash);
    while (!crash.done_called && monotonic_ms() < until) loop_step(loop, 50);
    CHECK(crash.val, "a job whose stack runs out has another for the crash handler");
    JobCtx last = { .val = 1, .remaining = &quick };
    quick = 1;
    work_submit(pool, job_compute, job_done, &last); /* (those waiting now do so for ten seconds) */
    work_pool_free(pool);
    CHECK(last.done_called, "one under way as the pool goes still says so");

    pool = work_pool_new(loop, 3);
    work_pool_set_idle_ms(pool, 20);
    for (int round = 0; round < 2; round++) {
        JobCtx j = { .val = 4, .remaining = &quick };
        quick = 1;
        CHECK(work_submit(pool, job_compute, job_done, &j) > 0, "round %d", round);
        until = monotonic_ms() + 2000;
        while ((!j.done_called || work_pool_threads(pool)) && monotonic_ms() < until) loop_step(loop, 10);
        CHECK(j.done_called && j.val == 8, "round %d done", round);
        CHECK(work_pool_threads(pool) == 0, "its thread has gone");
        CHECK(quiets == round, "with nothing more to do before that than it was told: %d", quiets);
        work_pool_on_quiet(pool, on_quiet);
    }
    work_pool_free(pool);

    /* with room for one thread only, a job that comes while it does its last thing is still done */
    quiet_pool = pool = work_pool_new(loop, 1);
    work_pool_set_idle_ms(pool, 20);
    work_pool_on_quiet(pool, on_quiet_with_a_job);
    JobCtx first = { .val = 1, .remaining = &quiet_left };
    quiet_left = 2;
    work_submit(pool, job_compute, job_done, &first);
    until = monotonic_ms() + 2000;
    while ((quiet_left || work_pool_threads(pool)) && monotonic_ms() < until) loop_step(loop, 10);
    CHECK(quiet_job.done_called && quiet_job.val == 10 && !work_pool_threads(pool), "it's done, and the thread goes after it");
    work_pool_free(pool);
    for (int i = 0; i < 4; i++) close(sv[i / 2][i % 2]);
    loop_free(loop);
}

#ifdef __linux__
/* poll() itself fails (no memory for it, on a TV): the loop ends, and errno says why. Here it's asked to watch more than
 * the process may have open, which Linux turns down. */
static void on_never(Loop *loop, int fd, int events, void *ctx)
{
    CHECK(0, "called for fd %d", fd);
}

static void test_cannot_wait(void)
{
    Loop *loop = loop_new();
    int p[2];
    CHECK(pipe(p) == 0, "a pipe");
    loop_add_fd(loop, p[0], LOOP_READ, on_never, NULL);
    struct rlimit most, one;
    getrlimit(RLIMIT_NOFILE, &most);
    one = (struct rlimit){ 1, most.rlim_max };
    setrlimit(RLIMIT_NOFILE, &one);
    errno = 0;
    int rc = loop_run(loop), why = errno;
    setrlimit(RLIMIT_NOFILE, &most);
    CHECK(rc == -1 && why == EINVAL, "%d, errno %d", rc, why);
    loop_free(loop);
    close(p[0]);
    close(p[1]);
}
#endif

int main(void)
{
    test_timers();
    test_same_time();
    test_fd_and_async();
    test_reused_fd();
    test_work_pool();
    test_work_threads();
#ifdef __linux__
    test_cannot_wait();
#endif
    if (failures) {
        printf("loop_test: %d failure(s)\n", failures);
        return 1;
    }
    printf("loop_test: ok\n");
    return 0;
}

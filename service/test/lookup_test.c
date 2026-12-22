/* Unit tests for service/src/lookup.c, and what the HTTP client makes of a slow name server */
#include "http_client.h"
#include "lookup.h"
#include "util.h"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <pthread.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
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

#define LONG_MS 20000

/* A name server: "none.test" isn't there, any other host is 10.0.0.<which question it was>. A question that's held waits
 * for its answer (LONG_MS at most), and one that's lost is told the host isn't there. */
#define QUESTIONS 32
static atomic_int asked, held[QUESTIONS], lost[QUESTIONS];
static atomic_int no_crash_stack; /* asked on a thread without one for the crash handler */

static int name_server(const char *host, const char *port, const struct addrinfo *hints, struct addrinfo **found)
{
    char ip[32];
    int n = atomic_fetch_add(&asked, 1) + 1;
    stack_t has;
    if (sigaltstack(NULL, &has) != 0 || (has.ss_flags & SS_DISABLE)) no_crash_stack = 1;
    snprintf(ip, sizeof ip, "10.0.0.%d", n);
    for (int ms = 0; held[n % QUESTIONS] && ms < LONG_MS; ms += 5) usleep(5000);
    return lost[n % QUESTIONS] || !strcmp(host, "none.test") ? EAI_NONAME : getaddrinfo(ip, port, hints, found);
}

static void hold(int from, int to, int yes)
{
    for (int n = from; n <= to; n++) held[n] = yes;
}

static void until_asked(int n)
{
    for (int ms = 0; asked < n && ms < LONG_MS; ms++) usleep(1000);
    CHECK(asked == n, "question %d is the last: %d", n, asked);
}

typedef struct {
    const char *host;
    int64_t until, took;
    atomic_int waits, over; /* for an answer that's on its way */
    char ip[INET6_ADDRSTRLEN];
} Ask;

static int ask_left(void *ctx)
{
    Ask *a = ctx;
    a->waits = 1;
    int64_t left = a->until - monotonic_ms();
    return left > 0 ? (int)left : 0;
}

static void *ask_main(void *arg)
{
    Ask *a = arg;
    int64_t t0 = monotonic_ms();
    Lookup *l = lookup_host(a->host, ask_left, a);
    a->took = monotonic_ms() - t0;
    a->over = 1;
    if (!l) return NULL;
    const struct sockaddr *sa = lookup_addresses(l)->ai_addr;
    const void *raw = sa->sa_family == AF_INET6 ? (const void *)&((const struct sockaddr_in6 *)sa)->sin6_addr
                                                : (const void *)&((const struct sockaddr_in *)sa)->sin_addr;
    inet_ntop(sa->sa_family, raw, a->ip, sizeof a->ip);
    lookup_free(l);
    return NULL;
}

static Ask ask(const char *host, int within_ms)
{
    Ask a = { .host = host, .until = monotonic_ms() + within_ms };
    ask_main(&a);
    return a;
}

/* On a thread of its own, which waits for its answer by the time this returns */
static void ask_on(pthread_t *th, Ask *a)
{
    a->until = monotonic_ms() + LONG_MS;
    CHECK(pthread_create(th, NULL, ask_main, a) == 0, "pthread_create");
    for (int ms = 0; !a->waits && ms < LONG_MS; ms++) usleep(1000);
}

static void test_lookups(void)
{
    lookup_set_fn(name_server);
    CHECK(!strcmp(ask("192.168.1.20", 0).ip, "192.168.1.20") && !strcmp(ask("fd00::7", 0).ip, "fd00::7"), "in numbers");
    CHECK(asked == 0, "without a question");
    CHECK(!strcmp(ask("a.test", 3000).ip, "10.0.0.1"), "a host's address");
    CHECK(!ask("none.test", 3000).ip[0], "a host that isn't there");
    CHECK(asked == 2, "%d questions", asked);

    /* Those who ask while it's under way share it; one that asks for another host has its own */
    hold(3, 4, 1);
    pthread_t th[6];
    Ask both[4] = { { "b.test" }, { "b.test" }, { "b.test" }, { "c.test" } };
    for (int i = 0; i < 4; i++) {
        ask_on(&th[i], &both[i]);
        until_asked(i < 3 ? 3 : 4);
    }
    hold(3, 4, 0);
    for (int i = 0; i < 4; i++) pthread_join(th[i], NULL);
    CHECK(!strcmp(both[0].ip, "10.0.0.3") && !strcmp(both[1].ip, "10.0.0.3") && !strcmp(both[2].ip, "10.0.0.3") &&
          !strcmp(both[3].ip, "10.0.0.4"), "%s %s %s %s", both[0].ip, both[1].ip, both[2].ip, both[3].ip);

    /* Whoever has waited enough goes; what's found after that is for those who still wait, or for no one */
    hold(5, 5, 1);
    Ask gone = ask("d.test", 50), next = { "d.test" };
    CHECK(!gone.ip[0] && gone.took < 4000, "gave up after %d ms", (int)gone.took);
    ask_on(&th[0], &next);
    hold(5, 5, 0);
    pthread_join(th[0], NULL);
    CHECK(!strcmp(next.ip, "10.0.0.5") && asked == 5, "the same question's answer, for the next to ask: %s", next.ip);

    /* A question that old may be from before the network was there: whoever asks now asks again. The first answer is
     * everyone's, and "it isn't there" isn't one while another question is under way. */
    hold(6, 11, 1);
    Ask then[3] = { { "e.test" }, { "f.test" }, { "g.test" } }, now[3] = { { "e.test" }, { "f.test" }, { "g.test" } };
    for (int i = 0; i < 3; i++) {
        ask_on(&th[i], &then[i]);
        until_asked(6 + i);
    }
    usleep(2100000);
    for (int i = 0; i < 3; i++) {
        ask_on(&th[3 + i], &now[i]);
        until_asked(9 + i);
    }
    hold(9, 9, 0); /* e.test: the new question's */
    hold(7, 7, 0); /* f.test: the old one's */
    lost[8] = 1;   /* g.test: the new one's, as the old one has none */
    hold(8, 8, 0);
    for (int i = 0; i < 2; i++) {
        pthread_join(th[i], NULL);
        pthread_join(th[3 + i], NULL);
    }
    usleep(100000);
    CHECK(!then[2].over && !now[2].over, "still waiting");
    hold(11, 11, 0);
    pthread_join(th[2], NULL);
    pthread_join(th[5], NULL);
    const char *whose[3] = { "10.0.0.9", "10.0.0.7", "10.0.0.11" };
    for (int i = 0; i < 3; i++)
        CHECK(!strcmp(then[i].ip, whose[i]) && !strcmp(now[i].ip, whose[i]), "%s: %s, %s", now[i].host, then[i].ip, now[i].ip);

    hold(12, 12, 1);
    CHECK(!ask("h.test", 10).ip[0], "gave up");
    hold(6, 12, 0);
    usleep(200000); /* (their threads end, and free what no one took) */
    lookup_set_fn(NULL);
}

typedef struct {
    int done;
    HttpClientErr err;
    char error[256];
    int64_t at;
} Fetched;

static void on_fetched(Loop *loop, HttpClientResp *resp, void *ctx)
{
    Fetched *f = ctx;
    f->done = 1;
    f->err = resp->err;
    f->at = monotonic_ms();
    snprintf(f->error, sizeof f->error, "%s", resp->error);
}

/* A request's own limits, and its being cancelled, count while its host is looked up */
static void test_requests(void)
{
    Loop *loop = loop_new();
    WorkPool *pool = work_pool_new(loop, 4);
    lookup_set_fn(name_server);
    hold(0, QUESTIONS - 1, 1);
    int64_t t0 = monotonic_ms();
    Fetched idle = { 0 }, total = { 0 }, dropped = { 0 };
    http_fetch_async(pool, loop, &(HttpClientReq){ .url = "http://slow.test/", .timeout_ms = 200 }, on_fetched, &idle);
    http_fetch_async(pool, loop, &(HttpClientReq){ .url = "http://slow.test/", .timeout_ms = 5000, .deadline_ms = 300 },
                     on_fetched, &total);
    WorkId id = http_fetch_async(pool, loop, &(HttpClientReq){ .url = "http://slow.test/" }, on_fetched, &dropped);
    while (monotonic_ms() < t0 + 100) loop_step(loop, 10);
    work_cancel(pool, id);
    while ((!idle.done || !total.done || !dropped.done) && monotonic_ms() < t0 + 5000) loop_step(loop, 50);
    CHECK(idle.err == HTTP_ERR_TIMEOUT && !strcmp(idle.error, "timed out: slow.test") && idle.at - t0 < 4000,
          "%s after %d ms", idle.error, (int)(idle.at - t0));
    CHECK(total.err == HTTP_ERR_TIMEOUT && total.at - t0 < 4000, "%s after %d ms", total.error, (int)(total.at - t0));
    CHECK(dropped.err == HTTP_ERR_CANCELLED && dropped.at - t0 < 4000, "%s after %d ms", dropped.error,
          (int)(dropped.at - t0));
    work_pool_free(pool);
    loop_free(loop);
    hold(0, QUESTIONS - 1, 0);
    usleep(200000); /* (as above) */
    lookup_set_fn(NULL);
}

int main(void)
{
    test_lookups();
    test_requests();
    CHECK(!no_crash_stack, "a look-up whose stack runs out has another for the crash handler");
    printf(failures ? "lookup_test: %d failed\n" : "lookup_test: all passed\n", failures);
    return failures ? 1 : 0;
}

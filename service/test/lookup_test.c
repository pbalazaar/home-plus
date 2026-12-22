/* Unit tests for service/src/lookup.c, and what the HTTP client makes of a slow name server */
#include "http_client.h"
#include "lookup.h"
#include "util.h"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <pthread.h>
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

/* A name server: "none.test" isn't there, any other host is 10.0.0.<which question it was>. The questions up to held
 * wait for their answer (5 s at most). */
static atomic_int asked, held;

static int name_server(const char *host, const char *port, const struct addrinfo *hints, struct addrinfo **found)
{
    char ip[32];
    int n = atomic_fetch_add(&asked, 1) + 1;
    snprintf(ip, sizeof ip, "10.0.0.%d", n);
    for (int ms = 0; n <= held && ms < 5000; ms += 5) usleep(5000);
    return strcmp(host, "none.test") ? getaddrinfo(ip, port, hints, found) : EAI_NONAME;
}

typedef struct {
    const char *host;
    int64_t until, took;
    atomic_int waits; /* for an answer that's on its way */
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
    a->until = monotonic_ms() + 5000;
    CHECK(pthread_create(th, NULL, ask_main, a) == 0, "pthread_create");
    for (int ms = 0; !a->waits && ms < 5000; ms++) usleep(1000);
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
    held = 4;
    pthread_t th[4];
    Ask both[4] = { { "b.test" }, { "b.test" }, { "b.test" }, { "c.test" } };
    for (int i = 0; i < 4; i++) ask_on(&th[i], &both[i]);
    held = 0;
    for (int i = 0; i < 4; i++) pthread_join(th[i], NULL);
    CHECK(asked == 4, "%d questions", asked);
    CHECK(!strcmp(both[0].ip, "10.0.0.3") && !strcmp(both[1].ip, "10.0.0.3") && !strcmp(both[2].ip, "10.0.0.3") &&
          !strcmp(both[3].ip, "10.0.0.4"), "%s %s %s %s", both[0].ip, both[1].ip, both[2].ip, both[3].ip);

    /* Whoever has waited enough goes; what's found after that is for those who still wait, or for no one */
    held = 5;
    Ask gone = ask("d.test", 50), next = { "d.test" }, old = { "e.test" };
    CHECK(!gone.ip[0] && gone.took < 4000, "gave up after %d ms", (int)gone.took);
    ask_on(&th[0], &next);
    held = 0;
    pthread_join(th[0], NULL);
    CHECK(!strcmp(next.ip, "10.0.0.5") && asked == 5, "the same question's answer, for the next to ask: %s", next.ip);

    /* A question that old may be from before the network was there: whoever asks now asks it anew */
    held = 6;
    ask_on(&th[0], &old);
    usleep(2100000);
    Ask now = ask("e.test", 2000);
    held = 0;
    pthread_join(th[0], NULL);
    CHECK(!strcmp(now.ip, "10.0.0.7") && !strcmp(old.ip, "10.0.0.6"), "now %s, and then %s", now.ip, old.ip);

    held = 8;
    CHECK(!ask("f.test", 10).ip[0], "gave up");
    held = 0;
    usleep(200000); /* (its thread ends, and frees what no one took) */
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
    held = 1000;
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
    held = 0;
    usleep(200000); /* (as above) */
    lookup_set_fn(NULL);
}

int main(void)
{
    test_lookups();
    test_requests();
    printf(failures ? "lookup_test: %d failed\n" : "lookup_test: all passed\n", failures);
    return failures ? 1 : 0;
}

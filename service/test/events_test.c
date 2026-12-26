/* Home+ native service: unit tests for events.{c,h}. */
#include "events.h"
#include "http_client.h"
#include "http_server.h"
#include "loop.h"
#include "util.h"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <pthread.h>
#include <signal.h>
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
    Events *ev;
    int port;
} EvCtx;

static void ev_http_handler(HttpReq *req, void *ctx)
{
    EvCtx *c = ctx;
    if (strcmp(http_req_path(req), "/api/events") == 0) {
        events_handle_poll(c->ev, req);
        return;
    }
    if (strcmp(http_req_path(req), "/emit") == 0) {
        char *name = http_req_query_param(req, "name");
        if (name) events_emit(c->ev, name);
        free(name);
        http_reply_json_str(req, 200, "{\"ok\":true}");
        return;
    }
    http_reply_empty(req, 404);
}

static void *loop_thread_fn(void *arg)
{
    loop_run((Loop *)arg);
    return NULL;
}

typedef struct {
    char url[128];
    HttpJsonResp resp;
    int rc;
} PollThreadArg;

static void *poll_client_fn(void *arg)
{
    PollThreadArg *a = arg;
    a->rc = http_request_json("GET", a->url, NULL, 0, NULL, 0, 5000, NULL, &a->resp);
    return NULL;
}

static void test_events_unheard_and_cap(void)
{
    puts("events: unheard queue, 64-entry cap, and TTL expiry");
    Loop *loop = loop_new();
    Events *ev = events_new(loop);
    events_set_timeouts(ev, 250, 200);

    EvCtx ctx = { .ev = ev };
    HttpServer *srv = http_server_start(loop, "127.0.0.1", 0, ev_http_handler, &ctx);
    int port = http_server_port(srv);
    pthread_t tid;
    pthread_create(&tid, NULL, loop_thread_fn, loop);

    /* Emit 70 events while no one polls -> capped at 64, oldest 6 dropped */
    char url[128];
    for (int i = 0; i < 70; i++) {
        snprintf(url, sizeof url, "http://127.0.0.1:%d/emit?name=ev%d", port, i);
        HttpJsonResp jr;
        CHECK(http_request_json("GET", url, NULL, 0, NULL, 0, 2000, NULL, &jr) == 0, "emit %d", i);
        http_json_resp_free(&jr);
    }

    snprintf(url, sizeof url, "http://127.0.0.1:%d/api/events", port);
    HttpJsonResp jr;
    CHECK(http_request_json("GET", url, NULL, 0, NULL, 0, 2000, NULL, &jr) == 0 && jr.status == 200 && jr.json,
          "poll unheard status=%d", jr.status);
    if (jr.json) {
        cJSON *arr = cJSON_GetObjectItem(jr.json, "events");
        CHECK(cJSON_IsArray(arr) && cJSON_GetArraySize(arr) == 64, "64 events kept (got %d)",
              arr ? cJSON_GetArraySize(arr) : -1);
        CHECK(strcmp(cJSON_GetStringValue(cJSON_GetArrayItem(arr, 0)), "ev6") == 0, "oldest kept is ev6");
        CHECK(strcmp(cJSON_GetStringValue(cJSON_GetArrayItem(arr, 63)), "ev69") == 0, "newest kept is ev69");
    }
    http_json_resp_free(&jr);

    /* Expired unheard event (>200ms TTL) should NOT be delivered; poll times out with [] */
    snprintf(url, sizeof url, "http://127.0.0.1:%d/emit?name=stale", port);
    CHECK(http_request_json("GET", url, NULL, 0, NULL, 0, 2000, NULL, &jr) == 0, "emit stale");
    http_json_resp_free(&jr);
    usleep(260000);

    snprintf(url, sizeof url, "http://127.0.0.1:%d/api/events", port);
    int64_t t0 = monotonic_ms();
    CHECK(http_request_json("GET", url, NULL, 0, NULL, 0, 2000, NULL, &jr) == 0 && jr.status == 200 && jr.json,
          "timeout poll status=%d", jr.status);
    int64_t dt = monotonic_ms() - t0;
    if (jr.json) {
        cJSON *arr = cJSON_GetObjectItem(jr.json, "events");
        CHECK(cJSON_IsArray(arr) && cJSON_GetArraySize(arr) == 0, "stale event expired -> empty []");
    }
    CHECK(dt >= 200 && dt < 1500, "poll timeout took %lld ms", (long long)dt);
    http_json_resp_free(&jr);

    /* one that says how long it waits; what's no number of seconds leaves it as it was */
    const struct { const char *wait; int least, most; } waits[] = { { "1", 950, 2500 }, { "0", 200, 900 }, { "-5", 200, 900 }, { "x", 200, 900 } };
    for (size_t i = 0; i < sizeof waits / sizeof *waits; i++) {
        snprintf(url, sizeof url, "http://127.0.0.1:%d/api/events?wait=%s", port, waits[i].wait);
        t0 = monotonic_ms();
        CHECK(http_request_json("GET", url, NULL, 0, NULL, 0, 4000, NULL, &jr) == 0 && jr.status == 200, "wait=%s", waits[i].wait);
        dt = monotonic_ms() - t0;
        CHECK(dt >= waits[i].least && dt < waits[i].most, "wait=%s took %lld ms", waits[i].wait, (long long)dt);
        http_json_resp_free(&jr);
    }

    loop_stop(loop);
    pthread_join(tid, NULL);
    http_server_stop(srv);
    events_free(ev);
    loop_free(loop);
}

static void test_events_live_waiters_and_disconnect(void)
{
    puts("events: multiple live waiters woken together, disconnect cleanup, shutdown cleanup");
    Loop *loop = loop_new();
    Events *ev = events_new(loop);
    events_set_timeouts(ev, 5000, 3000);

    EvCtx ctx = { .ev = ev };
    HttpServer *srv = http_server_start(loop, "127.0.0.1", 0, ev_http_handler, &ctx);
    int port = http_server_port(srv);
    pthread_t tid;
    pthread_create(&tid, NULL, loop_thread_fn, loop);

    /* Two concurrent long-poll waiters woken by one emit("controlCenter") */
    PollThreadArg a1 = { 0 }, a2 = { 0 };
    snprintf(a1.url, sizeof a1.url, "http://127.0.0.1:%d/api/events", port);
    snprintf(a2.url, sizeof a2.url, "http://127.0.0.1:%d/api/events", port);
    pthread_t t1, t2;
    pthread_create(&t1, NULL, poll_client_fn, &a1);
    pthread_create(&t2, NULL, poll_client_fn, &a2);
    usleep(80000);

    char emit_url[128];
    snprintf(emit_url, sizeof emit_url, "http://127.0.0.1:%d/emit?name=controlCenter", port);
    HttpJsonResp ejr;
    CHECK(http_request_json("GET", emit_url, NULL, 0, NULL, 0, 2000, NULL, &ejr) == 0, "emit controlCenter");
    http_json_resp_free(&ejr);

    pthread_join(t1, NULL);
    pthread_join(t2, NULL);
    CHECK(a1.rc == 0 && a1.resp.status == 200 && a1.resp.json &&
          strcmp(cJSON_GetStringValue(cJSON_GetArrayItem(cJSON_GetObjectItem(a1.resp.json, "events"), 0)),
                 "controlCenter") == 0, "waiter 1 got controlCenter");
    CHECK(a2.rc == 0 && a2.resp.status == 200 && a2.resp.json &&
          strcmp(cJSON_GetStringValue(cJSON_GetArrayItem(cJSON_GetObjectItem(a2.resp.json, "events"), 0)),
                 "controlCenter") == 0, "waiter 2 got controlCenter");
    http_json_resp_free(&a1.resp);
    http_json_resp_free(&a2.resp);

    /* Client connects, holds, then disconnects prematurely -> waiter cleaned up cleanly */
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in sa = { 0 };
    sa.sin_family = AF_INET;
    sa.sin_port = htons((uint16_t)port);
    sa.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    CHECK(connect(fd, (struct sockaddr *)&sa, sizeof sa) == 0, "raw connect");
    const char *req = "GET /api/events HTTP/1.1\r\nHost: 127.0.0.1\r\n\r\n";
    send(fd, req, strlen(req), 0);
    usleep(60000);
    close(fd);
    usleep(80000);

    /* Another client stays open during shutdown -> events_free/http_server_stop cleanly tears down */
    int fd2 = socket(AF_INET, SOCK_STREAM, 0);
    CHECK(connect(fd2, (struct sockaddr *)&sa, sizeof sa) == 0, "raw connect 2");
    send(fd2, req, strlen(req), 0);
    usleep(60000);

    loop_stop(loop);
    pthread_join(tid, NULL);
    CHECK(events_waiter_count(ev) == 1, "1 active waiter left before shutdown (got %zu)", events_waiter_count(ev));
    http_server_stop(srv);
    CHECK(events_waiter_count(ev) == 0, "http_server_stop cleaned waiter via on_close (got %zu)", events_waiter_count(ev));
    close(fd2);
    events_free(ev);
    loop_free(loop);
}

int main(void)
{
    signal(SIGPIPE, SIG_IGN);
    test_events_unheard_and_cap();
    test_events_live_waiters_and_disconnect();
    printf(failures ? "events_test: %d failed\n" : "events_test: all passed\n", failures);
    return failures ? 1 : 0;
}

/* Unit tests for service/src/luna_mock.c against an in-process NDJSON mock-Luna server */
#include "luna_bus.h"
#include "util.h"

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
    int listen_fd;
    int port;
    int saw_register;
    int saw_ready;
    int saw_cancel;
    int ping_ok;
    int refused_untrusted;
    int allowed_trusted;
    int unknown_err;
} MockHarness;

static void send_line(int fd, const char *line)
{
    size_t n = strlen(line);
    (void)send(fd, line, n, MSG_NOSIGNAL);
    (void)send(fd, "\n", 1, MSG_NOSIGNAL);
}

static void *harness_thread(void *arg)
{
    MockHarness *h = arg;
    int cfd = accept(h->listen_fd, NULL, NULL);
    if (cfd < 0) return NULL;

    StrBuf buf;
    sb_init(&buf);
    char chunk[2048];
    for (;;) {
        ssize_t r = recv(cfd, chunk, sizeof chunk, 0);
        if (r <= 0) break;
        sb_append(&buf, chunk, (size_t)r);
        for (;;) {
            char *nl = buf.data ? memchr(buf.data, '\n', buf.len) : NULL;
            if (!nl) break;
            size_t llen = (size_t)(nl - buf.data);
            char *line = malloc(llen + 1);
            memcpy(line, buf.data, llen);
            line[llen] = '\0';
            size_t rem = buf.len - (llen + 1);
            if (rem) memmove(buf.data, nl + 1, rem);
            buf.len = rem;
            buf.data[rem] = '\0';

            cJSON *m = cJSON_Parse(line);
            free(line);
            if (!m) continue;
            const char *op = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(m, "op"));
            if (op && !strcmp(op, "register")) {
                h->saw_register = 1;
            } else if (op && !strcmp(op, "ready")) {
                h->saw_ready = 1;
                /* Drive inbound invoke tests: public ping, untrusted startup, trusted startup, unknown */
                send_line(cfd, "{\"op\":\"invoke\",\"reqId\":101,\"method\":\"ping\",\"sender\":\"any.app\",\"payload\":{}}");
                send_line(cfd, "{\"op\":\"invoke\",\"reqId\":102,\"method\":\"startup\",\"sender\":\"youtube.leanback.v4\",\"payload\":{}}");
                send_line(cfd, "{\"op\":\"invoke\",\"reqId\":103,\"method\":\"startup\",\"sender\":\"com.webos.lunasend-42\",\"payload\":{\"k\":1}}");
                send_line(cfd, "{\"op\":\"invoke\",\"reqId\":104,\"method\":\"nope\",\"sender\":\"com.webos.lunasend-42\",\"payload\":{}}");
            } else if (op && !strcmp(op, "call")) {
                int id = (int)cJSON_GetNumberValue(cJSON_GetObjectItemCaseSensitive(m, "id"));
                const char *uri = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(m, "uri"));
                if (uri && strstr(uri, "listApps")) {
                    char resp[256];
                    snprintf(resp, sizeof resp, "{\"op\":\"response\",\"id\":%d,\"payload\":{\"returnValue\":true,\"apps\":[]}}", id);
                    send_line(cfd, resp);
                }
                /* URI containing "silent" intentionally gets no reply -> tests timeout! */
            } else if (op && !strcmp(op, "subscribe")) {
                int id = (int)cJSON_GetNumberValue(cJSON_GetObjectItemCaseSensitive(m, "id"));
                char resp[256];
                snprintf(resp, sizeof resp, "{\"op\":\"response\",\"id\":%d,\"payload\":{\"appId\":\"app.one\"}}", id);
                send_line(cfd, resp);
                snprintf(resp, sizeof resp, "{\"op\":\"response\",\"id\":%d,\"payload\":{\"appId\":\"app.two\"}}", id);
                send_line(cfd, resp);
                snprintf(resp, sizeof resp, "{\"op\":\"cancel\",\"id\":%d}", id);
                send_line(cfd, resp);
            } else if (op && !strcmp(op, "cancel")) {
                h->saw_cancel = 1;
            } else if (op && !strcmp(op, "reply")) {
                int rid = (int)cJSON_GetNumberValue(cJSON_GetObjectItemCaseSensitive(m, "reqId"));
                cJSON *p = cJSON_GetObjectItemCaseSensitive(m, "payload");
                cJSON *rv = cJSON_GetObjectItemCaseSensitive(p, "returnValue");
                const char *et = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(p, "errorText"));
                if (rid == 101 && cJSON_IsTrue(rv)) h->ping_ok = 1;
                if (rid == 102 && cJSON_IsFalse(rv) && et && strstr(et, "not permitted")) h->refused_untrusted = 1;
                if (rid == 103 && cJSON_IsTrue(rv)) h->allowed_trusted = 1;
                if (rid == 104 && cJSON_IsFalse(rv) && et && strstr(et, "Unknown")) h->unknown_err = 1;
            }
            cJSON_Delete(m);
        }
    }
    sb_free(&buf);
    close(cfd);
    return NULL;
}

typedef struct {
    int list_ok;
    int timeout_ok;
    int sub_msgs;
    int sub_cancelled;
    int startup_calls;
} ClientState;

static void maybe_stop(Loop *loop, ClientState *st)
{
    if (st->list_ok && st->timeout_ok && st->sub_msgs == 2 && st->sub_cancelled && st->startup_calls == 1) {
        loop_stop(loop);
    }
}

static void on_ping(LunaReq *req, const cJSON *payload, void *ctx)
{
    (void)payload;
    (void)ctx;
    luna_reply(req, "{\"returnValue\":true,\"pong\":1}");
}

static void on_startup(LunaReq *req, const cJSON *payload, void *ctx)
{
    (void)payload;
    ClientState *st = ctx;
    st->startup_calls++;
    luna_reply(req, "{\"returnValue\":true,\"launched\":true}");
}

static void on_list_apps(const cJSON *payload, void *ctx)
{
    struct { Loop *loop; ClientState *st; } *p = ctx;
    if (cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(payload, "returnValue"))) p->st->list_ok = 1;
    maybe_stop(p->loop, p->st);
}

static void on_silent_reply(const cJSON *payload, void *ctx)
{
    struct { Loop *loop; ClientState *st; } *p = ctx;
    const char *et = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(payload, "errorText"));
    if (cJSON_IsFalse(cJSON_GetObjectItemCaseSensitive(payload, "returnValue")) && et && strstr(et, "no answer from")) {
        p->st->timeout_ok = 1;
    }
    maybe_stop(p->loop, p->st);
}

static void on_sub_msg(const cJSON *payload, void *ctx)
{
    struct { Loop *loop; ClientState *st; } *p = ctx;
    if (cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(payload, "appId"))) p->st->sub_msgs++;
    maybe_stop(p->loop, p->st);
}

static void on_sub_cancel(void *ctx)
{
    struct { Loop *loop; ClientState *st; } *p = ctx;
    p->st->sub_cancelled = 1;
    maybe_stop(p->loop, p->st);
}

static void on_failsafe(Loop *loop, void *ctx)
{
    (void)ctx;
    loop_stop(loop);
}

static int hook_called;
static LunaCallId fake_call(const char *uri, const char *params, int timeout_ms,
                            LunaCallCb cb, void *ctx, void *hctx)
{
    (void)uri; (void)params; (void)timeout_ms; (void)hctx;
    hook_called++;
    cJSON *r = cJSON_CreateObject();
    cJSON_AddTrueToObject(r, "returnValue");
    if (cb) cb(r, ctx);
    cJSON_Delete(r);
    return 99;
}

static void dummy_cb(const cJSON *payload, void *ctx)
{
    int *ok = ctx;
    *ok = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(payload, "returnValue"));
}

int main(void)
{
    char logdir[] = "/tmp/homeplus-luna-test-XXXXXX";
    CHECK(mkdtemp(logdir) != NULL, "mkdtemp");
    char logp[256];
    snprintf(logp, sizeof logp, "%s/test.log", logdir);
    log_init(logp);

    MockHarness h = { 0 };
    h.listen_fd = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in sa = { 0 };
    sa.sin_family = AF_INET;
    sa.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    sa.sin_port = 0;
    CHECK(bind(h.listen_fd, (struct sockaddr *)&sa, sizeof sa) == 0, "bind");
    socklen_t slen = sizeof sa;
    CHECK(getsockname(h.listen_fd, (struct sockaddr *)&sa, &slen) == 0, "getsockname");
    h.port = ntohs(sa.sin_port);
    CHECK(listen(h.listen_fd, 4) == 0, "listen");

    pthread_t th;
    CHECK(pthread_create(&th, NULL, harness_thread, &h) == 0, "start harness");

    char addr[64];
    snprintf(addr, sizeof addr, "127.0.0.1:%d", h.port);
    setenv("HOMEPLUS_LUNA_MOCK", addr, 1);

    Loop *loop = loop_new();
    ClientState st = { 0 };
    struct { Loop *loop; ClientState *st; } env = { loop, &st };

    CHECK(luna_init(loop, NULL) == 0, "luna_init");
    CHECK(luna_register("ping", 0, on_ping, &st) == 0, "register ping");
    CHECK(luna_register("startup", 1, on_startup, &st) == 0, "register startup");
    CHECK(luna_start() == 0, "luna_start");

    CHECK(luna_call("luna://com.webos.applicationManager/listApps", "{}", 2000, on_list_apps, &env) > 0, "call listApps");
    CHECK(luna_call("luna://com.webos.silent/hang", "{}", 120, on_silent_reply, &env) > 0, "call silent");
    CHECK(luna_subscribe("luna://com.webos.applicationManager/getForegroundAppInfo", "{\"subscribe\":true}",
                         on_sub_msg, on_sub_cancel, &env) > 0, "subscribe fg");
    luna_ready();

    loop_timer_add(loop, 3000, 0, on_failsafe, NULL);
    CHECK(loop_run(loop) == 0, "loop_run");

    luna_shutdown();
    close(h.listen_fd);
    pthread_join(th, NULL);

    CHECK(h.saw_register == 1, "harness saw register");
    CHECK(h.saw_ready == 1, "harness saw ready");
    CHECK(h.saw_cancel == 1, "harness saw timeout cancel");
    CHECK(h.ping_ok == 1, "public ping succeeded");
    CHECK(h.refused_untrusted == 1, "untrusted startup refused");
    CHECK(h.allowed_trusted == 1, "trusted startup allowed");
    CHECK(h.unknown_err == 1, "unknown method error");
    CHECK(st.list_ok == 1, "listApps reply received");
    CHECK(st.timeout_ok == 1, "silent call timed out cleanly");
    CHECK(st.sub_msgs == 2 && st.sub_cancelled == 1, "sub msgs=%d cancel=%d", st.sub_msgs, st.sub_cancelled);

    /* Test hooks seam */
    unsetenv("HOMEPLUS_LUNA_MOCK");
    CHECK(luna_init(loop, NULL) == 0, "luna_init hooks");
    LunaTestHooks hooks = { .call = fake_call };
    luna_set_test_hooks(&hooks);
    int hok = 0;
    CHECK(luna_call("luna://test/x", "{}", 1000, dummy_cb, &hok) == 99, "hook call id");
    CHECK(hook_called == 1 && hok == 1, "hook invoked");
    luna_shutdown();
    loop_free(loop);
    rm_rf(logdir);

    if (failures) {
        printf("luna_mock_test: %d failure(s)\n", failures);
        return 1;
    }
    printf("luna_mock_test: ok\n");
    return 0;
}

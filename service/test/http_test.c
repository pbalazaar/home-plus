/* Home+ native service: unit tests for http_server.{c,h} and http_client.{c,h}. */
#include "http_client.h"
#include "http_server.h"
#include "loop.h"
#include "util.h"
#include "work.h"

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <pthread.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#include <openssl/bn.h>
#include <openssl/ec.h>
#include <openssl/evp.h>
#include <openssl/pem.h>
#include <openssl/ssl.h>
#include <openssl/x509.h>
#include <openssl/x509v3.h>

#ifndef MSG_NOSIGNAL
#define MSG_NOSIGNAL 0
#endif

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

/* ------------------------------------------------------------------ raw loopback helpers */

static int tcp_connect_local(int port)
{
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return -1;
    struct sockaddr_in a;
    memset(&a, 0, sizeof a);
    a.sin_family = AF_INET;
    a.sin_port = htons((uint16_t)port);
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (connect(fd, (struct sockaddr *)&a, sizeof a) != 0) {
        close(fd);
        return -1;
    }
    return fd;
}

static int send_all_raw(int fd, const void *buf, size_t len)
{
    const char *p = buf;
    while (len > 0) {
        ssize_t k = send(fd, p, len, MSG_NOSIGNAL);
        if (k < 0 && errno == EINTR) continue;
        if (k <= 0) return -1;
        p += k;
        len -= (size_t)k;
    }
    return 0;
}

static char *recv_all_raw(int fd, size_t *out_len)
{
    StrBuf sb;
    sb_init(&sb);
    char buf[4096];
    for (;;) {
        ssize_t k = recv(fd, buf, sizeof buf, 0);
        if (k < 0 && errno == EINTR) continue;
        if (k <= 0) break;
        sb_append(&sb, buf, (size_t)k);
    }
    if (out_len) *out_len = sb.len;
    return sb_take(&sb);
}

typedef struct {
    Loop *loop;
    pthread_t tid;
    int started;
} LoopThread;

static void *loop_thread_fn(void *arg)
{
    LoopThread *lt = arg;
    loop_run(lt->loop);
    return NULL;
}

static void loop_thread_start(LoopThread *lt, Loop *loop)
{
    lt->loop = loop;
    lt->started = (pthread_create(&lt->tid, NULL, loop_thread_fn, lt) == 0);
}

static void loop_thread_stop(LoopThread *lt)
{
    if (!lt->started) return;
    loop_stop(lt->loop);
    pthread_join(lt->tid, NULL);
    lt->started = 0;
}

/* ------------------------------------------------------------------ Test 1: HTTP server */

typedef struct {
    HttpReq *held_req;
    LoopTimerId held_timer;
    atomic_int held_closed;
    atomic_int stream_closed;
    atomic_int stop_closed;
    atomic_int secret_hits;
} SrvTestState;

static void on_held_disconnect(HttpReq *req, void *ctx)
{
    (void)req;
    SrvTestState *st = ctx;
    if (st->held_timer) {
        loop_timer_cancel(http_req_loop(req), st->held_timer);
        st->held_timer = 0;
    }
    if (st->held_req == req) st->held_req = NULL;
    atomic_fetch_add(&st->held_closed, 1);
}

static void on_held_timer(Loop *loop, void *ctx)
{
    (void)loop;
    SrvTestState *st = ctx;
    st->held_timer = 0;
    if (st->held_req) {
        HttpReq *r = st->held_req;
        st->held_req = NULL;
        http_reply_json_str(r, 200, "{\"events\":[\"settings\"]}");
    }
}

static void on_stop_disconnect(HttpReq *req, void *ctx)
{
    (void)req;
    SrvTestState *st = ctx;
    atomic_fetch_add(&st->stop_closed, 1);
}

static void on_stream_disconnect(HttpReq *req, void *ctx)
{
    (void)req;
    SrvTestState *st = ctx;
    atomic_fetch_add(&st->stream_closed, 1);
}

static void srv_handler(HttpReq *req, void *ctx)
{
    SrvTestState *st = ctx;
    const char *path = http_req_path(req);
    const char *method = http_req_method(req);

    if (strcmp(path, "/echo") == 0) {
        cJSON *o = cJSON_CreateObject();
        cJSON_AddStringToObject(o, "method", method);
        cJSON_AddStringToObject(o, "raw_path", http_req_raw_path(req));
        cJSON_AddStringToObject(o, "path", path);
        cJSON_AddStringToObject(o, "query", http_req_query(req));
        char *q_a = http_req_query_param(req, "a");
        char *q_msg = http_req_query_param(req, "msg");
        if (q_a) cJSON_AddStringToObject(o, "a", q_a);
        if (q_msg) cJSON_AddStringToObject(o, "msg", q_msg);
        free(q_a);
        free(q_msg);
        const char *hdr = http_req_header(req, "x-custom-test");
        if (hdr) cJSON_AddStringToObject(o, "custom", hdr);
        const char *host_hdr = http_req_header(req, "host");
        if (host_hdr) cJSON_AddStringToObject(o, "host", host_hdr);
        size_t blen = 0;
        const char *body = http_req_body(req, &blen);
        cJSON_AddStringToObject(o, "body", body);
        cJSON_AddNumberToObject(o, "body_len", (double)blen);
        cJSON_AddBoolToObject(o, "large", http_req_body_large(req));
        http_reply_json(req, 200, o);
        cJSON_Delete(o);
        return;
    }

    if (strcmp(path, "/json-body") == 0) {
        cJSON *j = http_req_json(req);
        http_reply_json(req, 200, j);
        cJSON_Delete(j);
        return;
    }

    if (strcmp(path, "/utf8") == 0) {
        cJSON *j = http_req_json(req);
        const cJSON *m = cJSON_GetObjectItemCaseSensitive(j, "message");
        cJSON *out = cJSON_CreateObject();
        cJSON_AddStringToObject(out, "got", cJSON_IsString(m) ? m->valuestring : "");
        http_reply_json(req, 200, out);
        cJSON_Delete(out);
        cJSON_Delete(j);
        return;
    }

    if (strcmp(path, "/decoded/hello world") == 0) {
        http_reply_text(req, 200, "text/plain", "decoded-ok");
        return;
    }

    if (strncmp(http_req_raw_pathname(req), "/badpct/", 8) == 0) {
        cJSON *o = cJSON_CreateObject();
        cJSON_AddBoolToObject(o, "valid", http_req_path_valid(req));
        http_reply_json(req, 200, o);
        cJSON_Delete(o);
        return;
    }

    if (strcmp(path, "/head-test") == 0) {
        http_reply(req, 200, "text/plain", "X-Extra: yes", "1234567890", 10);
        return;
    }

    if (strcmp(path, "/no-content") == 0) {
        http_reply_empty(req, 204);
        return;
    }

    if (strcmp(path, "/stream") == 0) {
        http_reply_begin(req, 200, "text/plain", "Cache-Control: no-store\r\n", -1);
        http_reply_write(req, "hello ", 6);
        http_reply_write(req, "streamed ", 9);
        http_reply_write(req, "world", 5);
        http_reply_end(req);
        return;
    }

    if (strcmp(path, "/stream-abort") == 0) {
        http_reply_begin(req, 200, "text/plain", NULL, -1);
        http_reply_write(req, "partial-", 8);
        http_reply_abort(req);
        return;
    }

    if (strcmp(path, "/hold-reply") == 0) {
        http_req_hold(req, on_held_disconnect, st);
        st->held_req = req;
        st->held_timer = loop_timer_add(http_req_loop(req), 80, 0, on_held_timer, st);
        return;
    }

    if (strcmp(path, "/hold-drop") == 0) {
        http_req_hold(req, on_held_disconnect, st);
        return;
    }

    if (strcmp(path, "/hold-stream-drop") == 0) {
        http_req_hold(req, on_stream_disconnect, st);
        http_reply_begin(req, 200, "text/plain", NULL, -1);
        http_reply_write(req, "chunk1", 6);
        return;
    }

    if (strcmp(path, "/hold-stop") == 0) {
        http_req_hold(req, on_stop_disconnect, st);
        return;
    }

    if (strcmp(path, "/auth-check") == 0) {
        cJSON *o = cJSON_CreateObject();
        cJSON_AddBoolToObject(o, "local", http_req_is_local(req));
        cJSON_AddBoolToObject(o, "origin", http_has_origin(req));
        cJSON_AddBoolToObject(o, "tok", http_req_token_eq(req, "secret-token-123"));
        http_reply_json(req, 200, o);
        cJSON_Delete(o);
        return;
    }

    http_reply_empty(req, 404);
}

static void test_http_server(void)
{
    puts("http_server: GET/POST/query/headers/UTF-8/chunked/HEAD/body-cap/timeouts/hold/stop/auth");

    /* Pure helper checks */
    CHECK(http_is_local_host("127.0.0.1") == 1, "127.0.0.1");
    CHECK(http_is_local_host("localhost") == 1, "localhost");
    CHECK(http_is_local_host("127.0.0.1:47823") == 1, "127.0.0.1:47823");
    CHECK(http_is_local_host("localhost:80") == 1, "localhost:80");
    CHECK(http_is_local_host(NULL) == 0, "NULL host");
    CHECK(http_is_local_host("") == 0, "empty host");
    CHECK(http_is_local_host("evil.example.com") == 0, "evil host");
    CHECK(http_is_local_host("localhost.evil.com") == 0, "localhost.evil.com");
    CHECK(http_is_local_host("127.0.0.1.evil.com") == 0, "127.0.0.1.evil.com");
    CHECK(http_is_local_host("127.0.0.1:") == 0, "empty port");
    CHECK(http_is_local_host("127.0.0.1:abc") == 0, "non-digit port");
    CHECK(http_is_local_host("LOCALHOST") == 0, "uppercase LOCALHOST refused, as it always was");
    CHECK(http_is_local_host("192.168.1.5:8080") == 0, "LAN host");

    CHECK(http_token_eq("abc123", "abc123") == 1, "token eq match");
    CHECK(http_token_eq("abc124", "abc123") == 0, "token eq mismatch");
    CHECK(http_token_eq("abc12", "abc123") == 0, "token eq shorter");
    CHECK(http_token_eq("", "") == 0, "empty want rejected");
    CHECK(http_token_eq(NULL, "abc") == 0, "NULL got rejected");
    CHECK(http_token_eq("abc", NULL) == 0, "NULL want rejected");

    /* Start server with tight limits for body-cap & timeout testing */
    Loop *loop = loop_new();
    CHECK(loop != NULL, "loop_new");
    SrvTestState st;
    memset(&st, 0, sizeof st);
    HttpServerOpts opts = {
        .max_body_bytes = 8192,
        .max_header_bytes = 4096,
        .headers_timeout_ms = 200,
        .request_timeout_ms = 400
    };
    HttpServer *srv = http_server_start_opts(loop, "127.0.0.1", 0, &opts, srv_handler, &st);
    CHECK(srv != NULL, "http_server_start_opts");
    int port = http_server_port(srv);
    CHECK(port > 0, "ephemeral port > 0 (%d)", port);

    HttpServer *lan = http_server_start(loop, "0.0.0.0", 0, srv_handler, &st);
    CHECK(lan != NULL && http_server_port(lan) > 0, "0.0.0.0 ephemeral start");

    LoopThread lt = { 0 };
    loop_thread_start(&lt, loop);

    /* Basic GET with query params & case-insensitive custom header */
    {
        char url[256];
        snprintf(url, sizeof url, "http://127.0.0.1:%d/echo?a=42&msg=hello+world%%21", port);
        HttpClientHeader hdrs[] = { { "X-Custom-Test", "value-1" } };
        HttpJsonResp jr;
        int rc = http_request_json("GET", url, hdrs, 1, NULL, 0, 2000, NULL, &jr);
        CHECK(rc == 0 && jr.status == 200 && jr.json != NULL, "GET /echo status=%d err=%s", jr.status, jr.error);
        if (jr.json) {
            char expected_host[64];
            snprintf(expected_host, sizeof expected_host, "127.0.0.1:%d", port);
            CHECK(strcmp(cJSON_GetStringValue(cJSON_GetObjectItem(jr.json, "method")), "GET") == 0, "method");
            CHECK(strcmp(cJSON_GetStringValue(cJSON_GetObjectItem(jr.json, "a")), "42") == 0, "param a");
            CHECK(strcmp(cJSON_GetStringValue(cJSON_GetObjectItem(jr.json, "msg")), "hello world!") == 0, "param msg");
            CHECK(strcmp(cJSON_GetStringValue(cJSON_GetObjectItem(jr.json, "custom")), "value-1") == 0, "custom hdr");
            CHECK(strcmp(cJSON_GetStringValue(cJSON_GetObjectItem(jr.json, "host")), expected_host) == 0,
                  "Host header includes non-default port (got %s, want %s)",
                  cJSON_GetStringValue(cJSON_GetObjectItem(jr.json, "host")), expected_host);
        }
        http_json_resp_free(&jr);
    }

    /* Percent-decoded path + invalid %XX path flag */
    {
        char url[256];
        snprintf(url, sizeof url, "http://127.0.0.1:%d/decoded/hello%%20world", port);
        HttpClientReq req = { .url = url, .timeout_ms = 2000 };
        HttpClientResp resp;
        CHECK(http_fetch(&req, NULL, &resp) == 0 && resp.status == 200 && strcmp(resp.body, "decoded-ok") == 0,
              "decoded path status=%d body=%s", resp.status, resp.body ? resp.body : "");
        http_client_resp_free(&resp);

        snprintf(url, sizeof url, "http://127.0.0.1:%d/badpct/%%ZZ", port);
        HttpJsonResp jr;
        CHECK(http_request_json("GET", url, NULL, 0, NULL, 0, 2000, NULL, &jr) == 0 && jr.status == 200 &&
              jr.json && cJSON_IsFalse(cJSON_GetObjectItem(jr.json, "valid")),
              "invalid percent encoding flagged");
        http_json_resp_free(&jr);
    }

    /* POST with split multi-byte UTF-8 ("café" = 0xc3 0xa9 split across TCP writes) */
    {
        int fd = tcp_connect_local(port);
        CHECK(fd >= 0, "tcp_connect split utf8");
        const char *payload = "{\"message\":\"caf\xc3\xa9\"}";
        size_t plen = strlen(payload);
        char head[256];
        snprintf(head, sizeof head,
                 "POST /utf8 HTTP/1.1\r\nHost: 127.0.0.1:%d\r\nContent-Type: application/json\r\nContent-Length: %zu\r\n\r\n",
                 port, plen);
        size_t split = (size_t)(strchr(payload, '\xc3') - payload) + 1;
        send_all_raw(fd, head, strlen(head));
        send_all_raw(fd, payload, split);
        usleep(25000);
        send_all_raw(fd, payload + split, plen - split);
        char *raw = recv_all_raw(fd, NULL);
        close(fd);
        CHECK(raw && strstr(raw, "200 OK") && strstr(raw, "caf\xc3\xa9"), "split UTF-8 reply: %s", raw ? raw : "");
        free(raw);
    }

    /* Incoming chunked POST body */
    {
        int fd = tcp_connect_local(port);
        CHECK(fd >= 0, "tcp_connect chunked POST");
        const char *req_s =
            "POST /echo HTTP/1.1\r\nHost: 127.0.0.1\r\nTransfer-Encoding: chunked\r\n\r\n"
            "5\r\nhello\r\n6\r\n world\r\n0\r\n\r\n";
        send_all_raw(fd, req_s, strlen(req_s));
        char *raw = recv_all_raw(fd, NULL);
        close(fd);
        CHECK(raw && strstr(raw, "200 OK") && strstr(raw, "\"body\":\"hello world\""),
              "chunked POST body: %s", raw ? raw : "");
        free(raw);
    }

    /* HEAD request & 204 No Content */
    {
        char url[256];
        snprintf(url, sizeof url, "http://127.0.0.1:%d/head-test", port);
        HttpClientReq req = { .method = "HEAD", .url = url, .timeout_ms = 2000 };
        HttpClientResp resp;
        CHECK(http_fetch(&req, NULL, &resp) == 0 && resp.status == 200 && resp.body_len == 0 &&
              resp.content_length == 10 && http_resp_header(&resp, "X-Extra") &&
              strcmp(http_resp_header(&resp, "X-Extra"), "yes") == 0,
              "HEAD reply status=%d len=%zu cl=%lld", resp.status, resp.body_len, (long long)resp.content_length);
        http_client_resp_free(&resp);

        snprintf(url, sizeof url, "http://127.0.0.1:%d/no-content", port);
        HttpClientReq req2 = { .method = "GET", .url = url, .timeout_ms = 2000 };
        CHECK(http_fetch(&req2, NULL, &resp) == 0 && resp.status == 204 && resp.body_len == 0,
              "204 reply status=%d len=%zu", resp.status, resp.body_len);
        http_client_resp_free(&resp);
    }

    /* A body of 8192 bytes at most here: a larger one is read to its end, and the handler told so */
    {
        char url[256];
        snprintf(url, sizeof url, "http://127.0.0.1:%d/echo", port);
        char *ok_buf = malloc(8192);
        memset(ok_buf, 'A', 8192);
        HttpJsonResp jr;
        int rc = http_request_json("POST", url, NULL, 0, ok_buf, 8192, 2000, NULL, &jr);
        CHECK(rc == 0 && jr.status == 200 && jr.json &&
              cJSON_GetObjectItem(jr.json, "body_len")->valueint == 8192,
              "8192 byte body allowed: rc=%d status=%d", rc, jr.status);
        http_json_resp_free(&jr);
        free(ok_buf);

        char *big_buf = malloc(8193);
        memset(big_buf, 'B', 8193);
        rc = http_request_json("POST", url, NULL, 0, big_buf, 8193, 2000, NULL, &jr);
        CHECK(rc == 0 && jr.status == 200 && jr.json &&
              cJSON_GetObjectItem(jr.json, "body_len")->valueint == 0 &&
              cJSON_IsTrue(cJSON_GetObjectItem(jr.json, "large")),
              "8193 byte body not kept: rc=%d status=%d", rc, jr.status);
        http_json_resp_free(&jr);
        free(big_buf);

        int fd = tcp_connect_local(port);
        CHECK(fd >= 0, "tcp_connect large chunked POST");
        const char *head = "POST /echo HTTP/1.1\r\nHost: 127.0.0.1\r\nTransfer-Encoding: chunked\r\n\r\n";
        send_all_raw(fd, head, strlen(head));
        char chunk[5000];
        memset(chunk, 'C', sizeof chunk);
        for (int i = 0; i < 2; i++) {
            send_all_raw(fd, "1388\r\n", 6);
            send_all_raw(fd, chunk, sizeof chunk);
            send_all_raw(fd, "\r\n", 2);
        }
        send_all_raw(fd, "0\r\n\r\n", 5);
        char *raw = recv_all_raw(fd, NULL);
        close(fd);
        CHECK(raw && strstr(raw, "200 OK") && strstr(raw, "\"body_len\":0") && strstr(raw, "\"large\":true"),
              "two chunks over the limit not kept: %s", raw ? raw : "");
        free(raw);
    }

    /* Streaming response: HTTP/1.1 chunked AND HTTP/1.0 raw identity (for native/src/net.c) */
    {
        char url[256];
        snprintf(url, sizeof url, "http://127.0.0.1:%d/stream", port);
        HttpClientReq req = { .url = url, .timeout_ms = 2000 };
        HttpClientResp resp;
        CHECK(http_fetch(&req, NULL, &resp) == 0 && resp.status == 200 &&
              strcmp(resp.body, "hello streamed world") == 0,
              "HTTP/1.1 streaming: status=%d body=%s", resp.status, resp.body ? resp.body : "");
        http_client_resp_free(&resp);

        int fd = tcp_connect_local(port);
        const char *r10 = "GET /stream HTTP/1.0\r\nHost: 127.0.0.1\r\n\r\n";
        send_all_raw(fd, r10, strlen(r10));
        char *raw = recv_all_raw(fd, NULL);
        close(fd);
        CHECK(raw && strstr(raw, "HTTP/1.0 200 OK") && !strstr(raw, "Transfer-Encoding") &&
              strstr(raw, "\r\n\r\nhello streamed world"),
              "HTTP/1.0 streaming uses raw identity (no chunked): %s", raw ? raw : "");
        free(raw);

        snprintf(url, sizeof url, "http://127.0.0.1:%d/stream-abort", port);
        HttpClientReq req_ab = { .url = url, .timeout_ms = 2000 };
        CHECK(http_fetch(&req_ab, NULL, &resp) < 0 && (resp.err == HTTP_ERR_TRUNCATED || resp.err == HTTP_ERR_IO),
              "aborted stream detected as truncated: err=%d (%s)", resp.err, resp.error);
        http_client_resp_free(&resp);

        /* to an HTTP/1.0 client, which isn't told how much is coming: a reset, not an end */
        fd = tcp_connect_local(port);
        const char *a10 = "GET /stream-abort HTTP/1.0\r\nHost: 127.0.0.1\r\n\r\n";
        send_all_raw(fd, a10, strlen(a10));
        char part[512];
        ssize_t k;
        while ((k = recv(fd, part, sizeof part, 0)) > 0) {
        }
        CHECK(k < 0 && errno == ECONNRESET, "an HTTP/1.0 stream cut short ends in a reset: %zd %s", k, strerror(errno));
        close(fd);
    }

    /* headersTimeout (200ms) and requestTimeout (400ms) */
    {
        int fd = tcp_connect_local(port);
        int64_t t0 = monotonic_ms();
        const char *partial_hdr = "GET /echo HTTP/1.1\r\nHost: 127.0.0.1\r\n";
        send_all_raw(fd, partial_hdr, strlen(partial_hdr));
        char *raw = recv_all_raw(fd, NULL);
        int64_t dt = monotonic_ms() - t0;
        close(fd);
        CHECK(raw && strstr(raw, "408 Request Timeout") && dt >= 150 && dt < 1500,
              "headersTimeout fired in %lld ms: %s", (long long)dt, raw ? raw : "");
        free(raw);

        fd = tcp_connect_local(port);
        t0 = monotonic_ms();
        const char *partial_body = "POST /echo HTTP/1.1\r\nHost: 127.0.0.1\r\nContent-Length: 100\r\n\r\nhello";
        send_all_raw(fd, partial_body, strlen(partial_body));
        raw = recv_all_raw(fd, NULL);
        dt = monotonic_ms() - t0;
        close(fd);
        CHECK(raw && strstr(raw, "408 Request Timeout") && dt >= 300 && dt < 2000,
              "requestTimeout fired in %lld ms: %s", (long long)dt, raw ? raw : "");
        free(raw);
    }

    /* Auth middleware check via real HTTP headers */
    {
        char url[256];
        snprintf(url, sizeof url, "http://127.0.0.1:%d/auth-check", port);
        HttpClientHeader ok_h[] = { { "X-Homeplus-Token", "secret-token-123" } };
        HttpJsonResp jr;
        CHECK(http_request_json("GET", url, ok_h, 1, NULL, 0, 2000, NULL, &jr) == 0 && jr.json &&
              cJSON_IsTrue(cJSON_GetObjectItem(jr.json, "local")) &&
              cJSON_IsFalse(cJSON_GetObjectItem(jr.json, "origin")) &&
              cJSON_IsTrue(cJSON_GetObjectItem(jr.json, "tok")),
              "valid local + token");
        http_json_resp_free(&jr);

        HttpClientHeader bad_h[] = {
            { "Host", "evil.example.com" },
            { "Origin", "http://evil.example.com" },
            { "X-Homeplus-Token", "wrong" }
        };
        CHECK(http_request_json("GET", url, bad_h, 3, NULL, 0, 2000, NULL, &jr) == 0 && jr.json &&
              cJSON_IsFalse(cJSON_GetObjectItem(jr.json, "local")) &&
              cJSON_IsTrue(cJSON_GetObjectItem(jr.json, "origin")) &&
              cJSON_IsFalse(cJSON_GetObjectItem(jr.json, "tok")),
              "evil Host/Origin/token rejected");
        http_json_resp_free(&jr);
    }

    /* Long-poll hold: normal delayed reply (on_close must NOT fire) */
    {
        char url[256];
        snprintf(url, sizeof url, "http://127.0.0.1:%d/hold-reply", port);
        HttpJsonResp jr;
        int before = atomic_load(&st.held_closed);
        CHECK(http_request_json("GET", url, NULL, 0, NULL, 0, 2000, NULL, &jr) == 0 &&
              jr.status == 200 && jr.json != NULL,
              "held request replied: status=%d err=%s", jr.status, jr.error);
        http_json_resp_free(&jr);
        usleep(40000);
        CHECK(atomic_load(&st.held_closed) == before, "on_close did not fire on clean reply");
    }

    /* Long-poll hold: client disconnect fires on_close promptly */
    {
        int before = atomic_load(&st.held_closed);
        int fd = tcp_connect_local(port);
        const char *r = "GET /hold-drop HTTP/1.1\r\nHost: 127.0.0.1\r\n\r\n";
        send_all_raw(fd, r, strlen(r));
        usleep(50000);
        close(fd);
        for (int i = 0; i < 40 && atomic_load(&st.held_closed) == before; i++) usleep(20000);
        CHECK(atomic_load(&st.held_closed) == before + 1, "on_close fired on held client disconnect");

        int sbefore = atomic_load(&st.stream_closed);
        fd = tcp_connect_local(port);
        const char *rs = "GET /hold-stream-drop HTTP/1.1\r\nHost: 127.0.0.1\r\n\r\n";
        send_all_raw(fd, rs, strlen(rs));
        char tmp[128];
        (void)recv(fd, tmp, sizeof tmp, 0);
        close(fd);
        for (int i = 0; i < 40 && atomic_load(&st.stream_closed) == sbefore; i++) usleep(20000);
        CHECK(atomic_load(&st.stream_closed) == sbefore + 1, "on_close fired on mid-stream client disconnect");
    }

    /* 0.0.0.0 LAN bind + PUT / DELETE + empty POST Content-Length: 0 */
    if (lan) {
        char url[128];
        snprintf(url, sizeof url, "http://127.0.0.1:%d/echo", http_server_port(lan));
        HttpJsonResp jr;
        CHECK(http_request_json("PUT", url, NULL, 0, "abc", 3, 2000, NULL, &jr) == 0 && jr.status == 200 &&
              jr.json && strcmp(cJSON_GetStringValue(cJSON_GetObjectItem(jr.json, "method")), "PUT") == 0 &&
              strcmp(cJSON_GetStringValue(cJSON_GetObjectItem(jr.json, "body")), "abc") == 0,
              "PUT over 0.0.0.0 bind");
        http_json_resp_free(&jr);

        CHECK(http_request_json("DELETE", url, NULL, 0, NULL, 0, 2000, NULL, &jr) == 0 && jr.status == 200 &&
              jr.json && strcmp(cJSON_GetStringValue(cJSON_GetObjectItem(jr.json, "method")), "DELETE") == 0,
              "DELETE over 0.0.0.0 bind");
        http_json_resp_free(&jr);

        CHECK(http_request_json("POST", url, NULL, 0, NULL, 0, 2000, NULL, &jr) == 0 && jr.status == 200 &&
              jr.json && cJSON_GetObjectItem(jr.json, "body_len")->valueint == 0,
              "empty POST over 0.0.0.0 bind");
        http_json_resp_free(&jr);
    }

    /* http_server_stop destroys held sockets immediately and invokes on_close */
    {
        int fd = tcp_connect_local(port);
        const char *r = "GET /hold-stop HTTP/1.1\r\nHost: 127.0.0.1\r\n\r\n";
        send_all_raw(fd, r, strlen(r));
        usleep(50000);

        loop_thread_stop(&lt);
        http_server_stop(lan);
        http_server_stop(srv);
        CHECK(atomic_load(&st.stop_closed) == 1, "http_server_stop called on_close on held socket (%d)",
              atomic_load(&st.stop_closed));
        char tmp[16];
        ssize_t k = recv(fd, tmp, sizeof tmp, 0);
        CHECK(k <= 0, "held client socket immediately closed on http_server_stop (k=%zd)", k);
        close(fd);
    }

    loop_free(loop);
}

/* ------------------------------------------------------------------ what's looked at before a body is read */

typedef struct {
    int handled, mark, large;
    size_t body_len;
} Seen;

static void look_first(HttpReq *req, void *ctx)
{
    (void)ctx;
    if (!strcmp(http_req_path(req), "/no")) http_reply_text(req, 403, "text/plain", "not you");
    else http_req_set_mark(req, 7);
}

static void then_handle(HttpReq *req, void *ctx)
{
    Seen *seen = ctx;
    seen->handled++;
    seen->mark = http_req_mark(req);
    seen->large = http_req_body_large(req);
    http_req_body(req, &seen->body_len);
    http_reply_text(req, 200, "text/plain", "yes");
}

/* What the server says to these bytes, sent step at a time (0: all at once); the test's thread runs its loop */
static char *say(Loop *loop, int port, const char *bytes, size_t step)
{
    size_t len = strlen(bytes), at = 0;
    int fd = tcp_connect_local(port);
    StrBuf got;
    sb_init(&got);
    if (fd < 0) return sb_take(&got);
    fcntl(fd, F_SETFL, O_NONBLOCK);
    int64_t until = monotonic_ms() + 3000;
    while (monotonic_ms() < until) {
        if (at < len) {
            size_t n = step && step < len - at ? step : len - at;
            if (send(fd, bytes + at, n, MSG_NOSIGNAL) == (ssize_t)n) at += n;
        }
        loop_step(loop, 1);
        char buf[512];
        ssize_t k = recv(fd, buf, sizeof buf, 0);
        if (k > 0) sb_append(&got, buf, (size_t)k);
        else if (k == 0 || (errno != EAGAIN && errno != EWOULDBLOCK)) break;
    }
    if (monotonic_ms() >= until) sb_puts(&got, " (and nothing more in three seconds)");
    close(fd);
    return sb_take(&got);
}

typedef struct {
    int port;
    size_t len;
    char *answer;
} Flood;

static void *flood_main(void *arg)
{
    Flood *f = arg;
    int fd = tcp_connect_local(f->port);
    char head[128];
    snprintf(head, sizeof head, "POST /yes HTTP/1.1\r\nHost: 127.0.0.1\r\nContent-Length: %zu\r\n\r\n", f->len);
    send_all_raw(fd, head, strlen(head));
    static const char some[65536];
    for (size_t left = f->len; left;) {
        size_t n = left < sizeof some ? left : sizeof some;
        if (send_all_raw(fd, some, n) != 0) break;
        left -= n;
    }
    f->answer = recv_all_raw(fd, NULL);
    close(fd);
    return NULL;
}

static void test_before_the_body(void)
{
    puts("http_server: a look at the headers, one connection among others, no descriptors left");
    Loop *loop = loop_new();
    Seen seen = { 0 };
    HttpServerOpts opts = { .max_body_bytes = 1000, .on_headers = look_first };
    HttpServer *srv = http_server_start_opts(loop, "127.0.0.1", 0, &opts, then_handle, &seen);
    int port = http_server_port(srv);

    char *got = say(loop, port, "POST /no HTTP/1.1\r\nHost: a\r\nExpect: 100-continue\r\nContent-Length: 900\r\n\r\n", 0);
    CHECK(strstr(got, "HTTP/1.1 403 ") == got && strstr(got, "\r\n\r\nnot you") && !strstr(got, "nothing more"),
          "turned away before a body: %s", got);
    CHECK(seen.handled == 0, "and not handed on");
    free(got);

    got = say(loop, port, "POST /yes HTTP/1.1\r\nHost: a\r\nExpect: 100-continue\r\nContent-Length: 5\r\n\r\nhello", 1);
    CHECK(strstr(got, "HTTP/1.1 100 Continue\r\n\r\nHTTP/1.1 200 ") == got, "a byte at a time: %s", got);
    CHECK(seen.handled == 1 && seen.mark == 7 && seen.body_len == 5, "handled %d, mark %d, %zu bytes", seen.handled,
          seen.mark, seen.body_len);
    free(got);

    /* However fast one sends, the others and the timers have their turn */
    Flood f = { .port = port, .len = 64u << 20 };
    pthread_t th;
    CHECK(pthread_create(&th, NULL, flood_main, &f) == 0, "pthread_create");
    size_t turns = 0;
    int64_t until = monotonic_ms() + 20000;
    while (seen.handled < 2 && monotonic_ms() < until) {
        loop_step(loop, 50);
        turns++;
    }
    for (int i = 0; i < 10; i++) loop_step(loop, 5);
    pthread_join(th, NULL);
    CHECK(seen.handled == 2 && seen.large && f.answer && strstr(f.answer, " 200 "), "64 MB read, and none kept");
    CHECK(turns >= 256, "a turn read %zu KB", (f.len >> 10) / (turns ? turns : 1));
    free(f.answer);

    /* No descriptor to take a connection with: the loop waits, and takes the next once there are some again (Linux keeps
     * the first one too, a Mac drops it) */
    int fd = tcp_connect_local(port), next = dup(fd);
    close(next);
    struct rlimit was, none;
    CHECK(getrlimit(RLIMIT_NOFILE, &was) == 0, "getrlimit");
    none = was;
    none.rlim_cur = (rlim_t)next;
    CHECK(setrlimit(RLIMIT_NOFILE, &none) == 0, "setrlimit");
    turns = 0;
    for (until = monotonic_ms() + 150; monotonic_ms() < until; turns++) loop_step(loop, 25);
    CHECK(turns < 20, "%zu turns in 150 ms", turns);
    CHECK(setrlimit(RLIMIT_NOFILE, &was) == 0, "setrlimit back");
    got = say(loop, port, "GET /yes HTTP/1.1\r\nHost: a\r\n\r\n", 0);
    CHECK(strstr(got, "HTTP/1.1 200 ") == got, "taken again: %s", got);
    free(got);
    close(fd);

    http_server_stop(srv);
    loop_free(loop);
}

/* ------------------------------------------------------------------ Test 2: Mock raw HTTP server for client tests */

typedef struct {
    int listen_fd;
    int port;
    pthread_t tid;
    atomic_int running;
    atomic_int clients; /* threads that answer one */
    atomic_int secret_hits;
    atomic_int preview_hits;
} RawMock;

static const char *find_ci(const char *haystack, const char *needle)
{
    size_t nlen = strlen(needle);
    if (nlen == 0) return haystack;
    for (const char *p = haystack; *p; p++) {
        if (strncasecmp(p, needle, nlen) == 0) return p;
    }
    return NULL;
}

/* A library of 2,000 titles, as Stremio gives it: some 2 MB */
static char *library_json(void)
{
    StrBuf sb;
    sb_init(&sb);
    sb_puts(&sb, "{\"result\":[");
    for (int i = 0; i < 2000; i++) {
        sb_printf(&sb, "%s{\"_id\":\"tt%07d\",\"name\":\"Title %d\",\"state\":{\"timeOffset\":%d,\"duration\":7200000", i ? "," : "", i, i, i * 1000);
        for (int k = 0; k < 24; k++) sb_printf(&sb, ",\"field%d\":\"value %d of %d\"", k, k, i);
        sb_puts(&sb, "}}");
    }
    sb_puts(&sb, "]}");
    return sb_take(&sb);
}

static void *raw_mock_client(void *arg)
{
    /* arg packs RawMock* and fd via heap struct */
    struct { RawMock *m; int fd; } *p = arg;
    RawMock *m = p->m;
    int fd = p->fd;
    free(p);

    char req[8192] = "";
    size_t n = 0;
    while (n < sizeof req - 1 && !strstr(req, "\r\n\r\n")) {
        ssize_t k = recv(fd, req + n, sizeof req - 1 - n, 0);
        if (k <= 0) break;
        n += (size_t)k;
        req[n] = '\0';
    }
    char method[16] = "", path[1024] = "";
    sscanf(req, "%15s %1023s", method, path);

    /* Also read body if Content-Length present */
    size_t cl = 0;
    const char *clh = find_ci(req, "Content-Length:");
    if (clh) cl = (size_t)strtoull(clh + 15, NULL, 10);
    const char *sep = strstr(req, "\r\n\r\n");
    const char *body = sep ? sep + 4 : "";
    size_t have = sep ? n - (size_t)(body - req) : 0;
    while (have < cl && n < sizeof req - 1) {
        ssize_t k = recv(fd, req + n, sizeof req - 1 - n, 0);
        if (k <= 0) break;
        n += (size_t)k;
        have += (size_t)k;
        req[n] = '\0';
    }

    if (strcmp(path, "/created") == 0) {
        const char *r = "HTTP/1.1 201 Created\r\nContent-Type: application/json\r\nContent-Length: 7\r\n\r\n{\"a\":1}";
        send_all_raw(fd, r, strlen(r));
    } else if (strcmp(path, "/post-echo") == 0) {
        const char *ct = find_ci(req, "Content-Type:");
        char ctval[128] = "";
        if (ct) {
            ct += 13;
            while (*ct == ' ') ct++;
            size_t i = 0;
            while (ct[i] && ct[i] != '\r' && ct[i] != '\n' && i < sizeof ctval - 1) ctval[i] = ct[i], i++;
            ctval[i] = '\0';
        }
        cJSON *o = cJSON_CreateObject();
        cJSON_AddStringToObject(o, "method", method);
        cJSON_AddStringToObject(o, "type", ctval);
        cJSON_AddNumberToObject(o, "length", (double)cl);
        cJSON_AddStringToObject(o, "body", body);
        char *js = cJSON_PrintUnformatted(o);
        cJSON_Delete(o);
        char hdr[256];
        snprintf(hdr, sizeof hdr, "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nContent-Length: %zu\r\n\r\n", strlen(js));
        send_all_raw(fd, hdr, strlen(hdr));
        send_all_raw(fd, js, strlen(js));
        free(js);
    } else if (strcmp(path, "/html") == 0) {
        const char *r = "HTTP/1.1 200 OK\r\nContent-Type: text/html\r\nContent-Length: 6\r\n\r\n<html>";
        send_all_raw(fd, r, strlen(r));
    } else if (strcmp(path, "/err500") == 0) {
        const char *r = "HTTP/1.1 500 Internal Server Error\r\nContent-Type: application/json\r\nContent-Length: 2\r\n\r\n{}";
        send_all_raw(fd, r, strlen(r));
    } else if (strcmp(path, "/auth") == 0) {
        const char *ah = find_ci(req, "Authorization:");
        char aval[128] = "";
        if (ah) {
            ah += 14;
            while (*ah == ' ') ah++;
            size_t i = 0;
            while (ah[i] && ah[i] != '\r' && ah[i] != '\n' && i < sizeof aval - 1) aval[i] = ah[i], i++;
            aval[i] = '\0';
        }
        char resp_b[256];
        snprintf(resp_b, sizeof resp_b, "{\"auth\":\"%s\"}", aval);
        char hdr[256];
        snprintf(hdr, sizeof hdr, "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nContent-Length: %zu\r\n\r\n", strlen(resp_b));
        send_all_raw(fd, hdr, strlen(hdr));
        send_all_raw(fd, resp_b, strlen(resp_b));
    } else if (strcmp(path, "/chunked") == 0) {
        const char *h = "HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n";
        send_all_raw(fd, h, strlen(h));
        send_all_raw(fd, "5;ext=1\r\nhello\r\n", 16);
        usleep(15000);
        send_all_raw(fd, "7\r\n chunk!\r\n", 12);
        send_all_raw(fd, "0\r\nX-Trailer: ok\r\n\r\n", 20);
    } else if (strcmp(path, "/chunked-cut") == 0) {
        const char *r = "HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n5\r\nhello\r\n";
        send_all_raw(fd, r, strlen(r));
    } else if (strcmp(path, "/cut") == 0) {
        const char *partial = "{\"items\": [1, 2,";
        char hdr[256];
        snprintf(hdr, sizeof hdr, "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nContent-Length: %zu\r\n\r\n",
                 strlen(partial) + 100);
        send_all_raw(fd, hdr, strlen(hdr));
        send_all_raw(fd, partial, strlen(partial));
    } else if (strcmp(path, "/huge-cl") == 0) {
        const char *r = "HTTP/1.1 200 OK\r\nContent-Length: 99999999\r\n\r\n";
        send_all_raw(fd, r, strlen(r));
    } else if (strncmp(path, "/what-came/", 11) == 0) { /* the request as it arrived, as text */
        char hdr[128];
        snprintf(hdr, sizeof hdr, "HTTP/1.1 200 OK\r\nContent-Length: %zu\r\n\r\n", n);
        send_all_raw(fd, hdr, strlen(hdr));
        send_all_raw(fd, req, n);
    } else if (strcmp(path, "/library") == 0) {
        char *js = library_json();
        char hdr[128];
        snprintf(hdr, sizeof hdr, "HTTP/1.1 200 OK\r\nContent-Length: %zu\r\n\r\n", strlen(js));
        send_all_raw(fd, hdr, strlen(hdr));
        send_all_raw(fd, js, strlen(js));
        free(js);
    } else if (strcmp(path, "/junk-after") == 0) {
        const char *r = "HTTP/1.1 200 OK\r\nContent-Length: 11\r\n\r\n{\"a\":1} x\r\n";
        send_all_raw(fd, r, strlen(r));
    } else if (strcmp(path, "/space-after") == 0) {
        const char *r = "HTTP/1.1 200 OK\r\nContent-Length: 11\r\n\r\n{\"a\":1}  \r\n";
        send_all_raw(fd, r, strlen(r));
    } else if (strcmp(path, "/hang") == 0) {
        char c;
        while (atomic_load(&m->running) && recv(fd, &c, 1, 0) > 0) {}
    } else if (strcmp(path, "/trickle") == 0) {
        const char *h = "HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n";
        send_all_raw(fd, h, strlen(h));
        for (int i = 0; i < 40 && atomic_load(&m->running); i++) {
            if (send_all_raw(fd, "1\r\nx\r\n", 6) != 0) break;
            usleep(40000);
        }
    } else if (strcmp(path, "/redir1") == 0) {
        const char *r = "HTTP/1.1 303 See Other\r\nLocation: /redir2\r\nContent-Length: 0\r\n\r\n";
        send_all_raw(fd, r, strlen(r));
    } else if (strcmp(path, "/secret") == 0) {
        atomic_fetch_add(&m->secret_hits, 1);
        const char *r = "HTTP/1.1 200 OK\r\nContent-Length: 6\r\n\r\nsecret";
        send_all_raw(fd, r, strlen(r));
    } else if (strcmp(path, "/api/datastoreGet?x=1") == 0 || strcmp(path, "/images/poster.jpg") == 0) {
        atomic_fetch_add(&m->preview_hits, 1);
        const char *r = "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nContent-Length: 16\r\n\r\n{\"preview\":true}";
        send_all_raw(fd, r, strlen(r));
    } else {
        const char *r = "HTTP/1.1 404 Not Found\r\nContent-Length: 0\r\n\r\n";
        send_all_raw(fd, r, strlen(r));
    }

    close(fd);
    atomic_fetch_sub(&m->clients, 1);
    return NULL;
}

static void *raw_mock_accept(void *arg)
{
    RawMock *m = arg;
    while (atomic_load(&m->running)) {
        int fd = accept(m->listen_fd, NULL, NULL);
        if (fd < 0) break;
        struct { RawMock *m; int fd; } *p = malloc(sizeof *p);
        p->m = m;
        p->fd = fd;
        pthread_t t;
        atomic_fetch_add(&m->clients, 1);
        if (pthread_create(&t, NULL, raw_mock_client, p) == 0) pthread_detach(t);
        else { close(fd); free(p); atomic_fetch_sub(&m->clients, 1); }
    }
    return NULL;
}

static int raw_mock_start(RawMock *m)
{
    memset(m, 0, sizeof *m);
    m->listen_fd = socket(AF_INET, SOCK_STREAM, 0);
    if (m->listen_fd < 0) return -1;
    int on = 1;
    setsockopt(m->listen_fd, SOL_SOCKET, SO_REUSEADDR, &on, sizeof on);
    struct sockaddr_in a;
    memset(&a, 0, sizeof a);
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    socklen_t al = sizeof a;
    if (bind(m->listen_fd, (struct sockaddr *)&a, sizeof a) != 0 ||
        listen(m->listen_fd, 64) != 0 ||
        getsockname(m->listen_fd, (struct sockaddr *)&a, &al) != 0) {
        close(m->listen_fd);
        return -1;
    }
    m->port = ntohs(a.sin_port);
    atomic_store(&m->running, 1);
    pthread_create(&m->tid, NULL, raw_mock_accept, m);
    return 0;
}

static void raw_mock_stop(RawMock *m)
{
    atomic_store(&m->running, 0);
    shutdown(m->listen_fd, SHUT_RDWR);
    close(m->listen_fd);
    pthread_join(m->tid, NULL);
    while (atomic_load(&m->clients)) usleep(1000); /* (m is on a test's stack) */
}

typedef struct {
    int status;
    int64_t cl;
    StrBuf data;
    int abort_after;
} StreamCapture;

static int cap_on_headers(int status, const HttpRespHeader *headers, size_t nheaders,
                          int64_t content_length, void *ctx)
{
    (void)headers;
    (void)nheaders;
    StreamCapture *sc = ctx;
    sc->status = status;
    sc->cl = content_length;
    return 0;
}

static int cap_on_chunk(const void *data, size_t len, void *ctx)
{
    StreamCapture *sc = ctx;
    sb_append(&sc->data, data, len);
    if (sc->abort_after > 0 && (int)sc->data.len >= sc->abort_after) return 1;
    return 0;
}

typedef struct {
    int done;
    HttpClientErr err;
    int status;
    int has_json;
    int *total_done;
} AsyncTestRes;

static void async_json_done_cb(Loop *l, HttpJsonResp *jr, void *ctx)
{
    AsyncTestRes *ar = ctx;
    ar->done = 1;
    ar->err = jr->err;
    ar->status = jr->status;
    ar->has_json = (jr->json != NULL);
    if (++(*ar->total_done) >= 2) loop_stop(l);
}

/* ms of CPU this thread has used */
static double thread_cpu_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_THREAD_CPUTIME_ID, &ts);
    return ts.tv_sec * 1000.0 + ts.tv_nsec / 1e6;
}

static void async_cancel_done_cb(Loop *l, HttpClientResp *resp, void *ctx)
{
    AsyncTestRes *ar = ctx;
    ar->done = 1;
    ar->err = resp->err;
    ar->status = resp->status;
    if (++(*ar->total_done) >= 2) loop_stop(l);
}

typedef struct {
    WorkPool *pool;
    WorkId id;
} AsyncCancelCtx;

static void async_cancel_timer_cb(Loop *l, void *ctx)
{
    (void)l;
    AsyncCancelCtx *cc = ctx;
    work_cancel(cc->pool, cc->id);
}

static void test_http_client(void)
{
    puts("http_client: GET/POST/JSON/chunked/addresses/truncation/timeout/SSRF/streaming/PREVIEW_HTTPS");

    RawMock m;
    CHECK(raw_mock_start(&m) == 0, "raw_mock_start");
    char base[64];
    snprintf(base, sizeof base, "http://127.0.0.1:%d", m.port);

    /* 201 JSON reply */
    {
        char url[128];
        snprintf(url, sizeof url, "%s/created", base);
        HttpJsonResp jr;
        CHECK(http_request_json("GET", url, NULL, 0, NULL, 0, 2000, NULL, &jr) == 0 &&
              jr.status == 201 && jr.json && cJSON_GetObjectItem(jr.json, "a")->valueint == 1,
              "201 JSON status=%d err=%s", jr.status, jr.error);
        http_json_resp_free(&jr);
    }

    /* POST JSON object with Content-Type and Content-Length */
    {
        char url[128];
        snprintf(url, sizeof url, "%s/post-echo", base);
        HttpJsonResp jr;
        CHECK(http_request_json("POST", url, NULL, 0, "{\"hi\":\"there\"}", 14, 2000, NULL, &jr) == 0 &&
              jr.status == 200 && jr.json != NULL,
              "POST JSON status=%d err=%s", jr.status, jr.error);
        if (jr.json) {
            CHECK(strcmp(cJSON_GetStringValue(cJSON_GetObjectItem(jr.json, "type")), "application/json") == 0, "content-type");
            CHECK(cJSON_GetObjectItem(jr.json, "length")->valueint == 14, "content-length");
            CHECK(strcmp(cJSON_GetStringValue(cJSON_GetObjectItem(jr.json, "body")), "{\"hi\":\"there\"}") == 0, "body");
        }
        http_json_resp_free(&jr);
    }

    /* Non-JSON reply -> json == NULL, rc == 0 */
    {
        char url[128];
        snprintf(url, sizeof url, "%s/html", base);
        HttpJsonResp jr;
        CHECK(http_request_json("GET", url, NULL, 0, NULL, 0, 2000, NULL, &jr) == 0 &&
              jr.status == 200 && jr.json == NULL,
              "non-JSON gives json NULL");
        http_json_resp_free(&jr);
    }

    /* HTTP 500 succeeds; what's no http or https address fails */
    {
        char url[128];
        snprintf(url, sizeof url, "%s/err500", base);
        HttpJsonResp jr;
        CHECK(http_request_json("GET", url, NULL, 0, NULL, 0, 2000, NULL, &jr) == 0 && jr.status == 500,
              "HTTP 500 resolves with status 500");
        http_json_resp_free(&jr);

        CHECK(http_request_json("GET", "ftp://example.com/x", NULL, 0, NULL, 0, 2000, NULL, &jr) < 0 &&
              jr.err == HTTP_ERR_BAD_URL && strstr(jr.error, "bad URL: ftp://example.com/x") != NULL,
              "ftp: %s", jr.error);
        http_json_resp_free(&jr);

        CHECK(http_request_json("GET", "not a url", NULL, 0, NULL, 0, 2000, NULL, &jr) < 0 &&
              jr.err == HTTP_ERR_BAD_URL && strstr(jr.error, "bad URL") != NULL,
              "bad URL: %s", jr.error);
        http_json_resp_free(&jr);
    }

    /* Basic auth from URL userinfo */
    {
        char url[128];
        snprintf(url, sizeof url, "http://u%%40s:p%%3Aw@127.0.0.1:%d/auth", m.port);
        HttpJsonResp jr;
        CHECK(http_request_json("GET", url, NULL, 0, NULL, 0, 2000, NULL, &jr) == 0 && jr.json != NULL,
              "URL basic auth status=%d", jr.status);
        if (jr.json) {
            /* "u@s:p:w" in base64 is "dUBzOnA6dw==" */
            CHECK(strcmp(cJSON_GetStringValue(cJSON_GetObjectItem(jr.json, "auth")), "Basic dUBzOnA6dw==") == 0,
                  "Basic auth header: %s", cJSON_GetStringValue(cJSON_GetObjectItem(jr.json, "auth")));
        }
        http_json_resp_free(&jr);
    }

    /* Chunked decoding & chunked truncation */
    {
        char url[128];
        snprintf(url, sizeof url, "%s/chunked", base);
        HttpClientReq req = { .url = url, .timeout_ms = 2000 };
        HttpClientResp resp;
        CHECK(http_fetch(&req, NULL, &resp) == 0 && resp.status == 200 &&
              strcmp(resp.body, "hello chunk!") == 0,
              "chunked decode: status=%d body=[%s]", resp.status, resp.body ? resp.body : "");
        http_client_resp_free(&resp);

        snprintf(url, sizeof url, "%s/chunked-cut", base);
        HttpClientReq req2 = { .url = url, .timeout_ms = 2000 };
        CHECK(http_fetch(&req2, NULL, &resp) < 0 && resp.err == HTTP_ERR_TRUNCATED &&
              strstr(resp.error, "connection closed before the reply was complete") != NULL,
              "chunked truncation rejected: err=%d (%s)", resp.err, resp.error);
        http_client_resp_free(&resp);
    }

    /* Strict Content-Length truncation & up-front Content-Length cap */
    {
        char url[128];
        snprintf(url, sizeof url, "%s/cut", base);
        HttpJsonResp jr;
        CHECK(http_request_json("GET", url, NULL, 0, NULL, 0, 2000, NULL, &jr) < 0 &&
              jr.err == HTTP_ERR_TRUNCATED &&
              strstr(jr.error, "connection closed before the reply was complete") != NULL,
              "Content-Length truncation rejected: err=%d (%s)", jr.err, jr.error);
        http_json_resp_free(&jr);

        snprintf(url, sizeof url, "%s/huge-cl", base);
        HttpClientReq req = { .url = url, .timeout_ms = 2000, .max_body_bytes = 4096 };
        HttpClientResp resp;
        CHECK(http_fetch(&req, NULL, &resp) < 0 && resp.err == HTTP_ERR_TOO_LARGE,
              "up-front Content-Length > max rejected: err=%d", resp.err);
        http_client_resp_free(&resp);
    }

    /* What's sent of an address: as a browser writes it, on one line whatever is in it */
    {
        char url[256];
        snprintf(url, sizeof url, "%s/what-came/My Films\\\xC3\xA9 {x}%%20\r\nX-Slipped: in?q=a b\"{c}\xC3\xA9#gone", base);
        HttpClientReq req = { .url = url, .timeout_ms = 2000 };
        HttpClientResp resp;
        CHECK(http_fetch(&req, NULL, &resp) == 0 && resp.body &&
              strncmp(resp.body, "GET /what-came/My%20Films/%C3%A9%20%7Bx%7D%20X-Slipped:%20in?q=a%20b%22{c}%C3%A9 HTTP/1.1\r\n", 88) == 0,
              "the address as sent: %.120s", resp.body ? resp.body : resp.error);
        CHECK(resp.body && !find_ci(resp.body, "\nX-Slipped") && !find_ci(resp.body, "Accept-Encoding"), "no header but ours");
        http_client_resp_free(&resp);
    }

    /* A header's value with a line break in it isn't sent at all */
    {
        char url[128];
        snprintf(url, sizeof url, "%s/what-came/x", base);
        const HttpClientHeader bad[] = { { "Authorization", "Bearer abc\r\nX-Slipped: in" } };
        HttpClientReq req = { .url = url, .timeout_ms = 2000, .headers = bad, .nheaders = 1 };
        HttpClientResp resp;
        CHECK(http_fetch(&req, NULL, &resp) < 0 && strstr(resp.error, "Invalid character in header content"), "header refused: %s", resp.error);
        http_client_resp_free(&resp);
    }

    /* JSON with something behind it is no JSON; white space is fine */
    {
        char url[128];
        HttpJsonResp jr;
        snprintf(url, sizeof url, "%s/junk-after", base);
        CHECK(http_request_json("GET", url, NULL, 0, NULL, 0, 2000, NULL, &jr) == 0 && jr.status == 200 && !jr.json, "junk after JSON");
        http_json_resp_free(&jr);
        snprintf(url, sizeof url, "%s/space-after", base);
        CHECK(http_request_json("GET", url, NULL, 0, NULL, 0, 2000, NULL, &jr) == 0 && jr.status == 200 && jr.json, "space after JSON");
        http_json_resp_free(&jr);
    }

    /* Idle timeout & total deadline */
    {
        char url[128];
        snprintf(url, sizeof url, "%s/hang", base);
        HttpJsonResp jr;
        int64_t t0 = monotonic_ms();
        CHECK(http_request_json("GET", url, NULL, 0, NULL, 0, 200, NULL, &jr) < 0 &&
              jr.err == HTTP_ERR_TIMEOUT && strstr(jr.error, "timed out") != NULL,
              "idle timeout: err=%d (%s)", jr.err, jr.error);
        int64_t dt = monotonic_ms() - t0;
        CHECK(dt >= 150 && dt < 1500, "idle timeout took %lld ms", (long long)dt);
        http_json_resp_free(&jr);

        snprintf(url, sizeof url, "%s/trickle", base);
        HttpClientReq req = { .url = url, .timeout_ms = 1000, .deadline_ms = 250 };
        HttpClientResp resp;
        t0 = monotonic_ms();
        CHECK(http_fetch(&req, NULL, &resp) < 0 && resp.err == HTTP_ERR_TIMEOUT,
              "total deadline cut off trickle: err=%d (%s)", resp.err, resp.error);
        dt = monotonic_ms() - t0;
        CHECK(dt >= 200 && dt < 1500, "total deadline took %lld ms", (long long)dt);
        http_client_resp_free(&resp);

        /* One for JSON has a limit in all without saying so: four times the other */
        t0 = monotonic_ms();
        CHECK(http_request_json("GET", url, NULL, 0, NULL, 0, 100, NULL, &jr) < 0 && jr.err == HTTP_ERR_TIMEOUT,
              "JSON a byte at a time: %d", jr.err);
        dt = monotonic_ms() - t0;
        CHECK(dt >= 350 && dt < 1500, "it took %lld ms", (long long)dt);
        http_json_resp_free(&jr);
    }

    /* A redirect is a reply like any other: nobody is asked on */
    {
        char url[128];
        snprintf(url, sizeof url, "%s/redir1", base);
        HttpClientReq req = { .method = "POST", .url = url, .body = "x", .body_len = 1, .timeout_ms = 2000 };
        HttpClientResp resp;
        CHECK(http_fetch(&req, NULL, &resp) == 0 && resp.status == 303 &&
              http_resp_header(&resp, "Location") && strcmp(http_resp_header(&resp, "Location"), "/redir2") == 0,
              "a 303 is given as it is");
        http_client_resp_free(&resp);
    }

    /* SSRF block_local: this TV, by each of its names */
    {
        const char *locals[4];
        char u1[128], u2[128], u3[128], u4[128];
        snprintf(u1, sizeof u1, "http://127.0.0.1:%d/secret", m.port);
        snprintf(u2, sizeof u2, "http://localhost:%d/secret", m.port);
        snprintf(u3, sizeof u3, "http://[::ffff:0.0.0.0]:%d/secret", m.port);
        snprintf(u4, sizeof u4, "http://0.0.0.0:%d/secret", m.port);
        locals[0] = u1; locals[1] = u2; locals[2] = u3; locals[3] = u4;
        for (int i = 0; i < 4; i++) {
            HttpClientReq req = { .url = locals[i], .timeout_ms = 2000, .block_local = 1 };
            HttpClientResp resp;
            CHECK(http_fetch(&req, NULL, &resp) < 0 && resp.err == HTTP_ERR_BLOCKED_LOCAL,
                  "block_local refused %s (err=%d)", locals[i], resp.err);
            http_client_resp_free(&resp);
        }

        CHECK(atomic_load(&m.secret_hits) == 0, "/secret was never hit (%d)", atomic_load(&m.secret_hits));
    }

    /* Streaming mode + caller abort */
    {
        char url[128];
        snprintf(url, sizeof url, "%s/chunked", base);
        StreamCapture sc;
        memset(&sc, 0, sizeof sc);
        sb_init(&sc.data);
        HttpClientReq req = {
            .url = url, .timeout_ms = 2000,
            .on_headers = cap_on_headers, .on_chunk = cap_on_chunk, .stream_ctx = &sc
        };
        HttpClientResp resp;
        CHECK(http_fetch(&req, NULL, &resp) == 0 && resp.status == 200 && resp.body == NULL &&
              sc.status == 200 && sc.cl == -1 && strcmp(sc.data.data, "hello chunk!") == 0,
              "streaming mode delivered chunks cleanly: status=%d data=[%s]", sc.status, sc.data.data ? sc.data.data : "");
        http_client_resp_free(&resp);
        sb_free(&sc.data);

        /* Abort on first chunk */
        memset(&sc, 0, sizeof sc);
        sb_init(&sc.data);
        sc.abort_after = 3;
        req.stream_ctx = &sc;
        CHECK(http_fetch(&req, NULL, &resp) < 0 && resp.err == HTTP_ERR_ABORTED,
              "streaming callback abort -> HTTP_ERR_ABORTED (err=%d)", resp.err);
        http_client_resp_free(&resp);
        sb_free(&sc.data);
    }

    /* HOMEPLUS_PREVIEW_HTTPS rewrite seam */
    {
        char preview_env[128];
        snprintf(preview_env, sizeof preview_env, "%s/", base); /* (its path doesn't count) */
        setenv("HOMEPLUS_PREVIEW_HTTPS", preview_env, 1);

        HttpJsonResp jr;
        CHECK(http_request_json("POST", "https://api.strem.io/api/datastoreGet?x=1", NULL, 0,
                                "{}", 2, 2000, NULL, &jr) == 0 &&
              jr.status == 200 && jr.json && cJSON_IsTrue(cJSON_GetObjectItem(jr.json, "preview")),
              "HOMEPLUS_PREVIEW_HTTPS rewrote https://api.strem.io (err=%s)", jr.error);
        http_json_resp_free(&jr);

        /* block_local=1 still allows rewritten remote https:// host (e.g. recommendation artwork) */
        HttpClientReq req_art = { .url = "https://m.media-amazon.com/images/poster.jpg", .timeout_ms = 2000, .block_local = 1 };
        HttpClientResp resp;
        CHECK(http_fetch(&req_art, NULL, &resp) == 0 && resp.status == 200,
              "HOMEPLUS_PREVIEW_HTTPS + block_local allows non-local original https host (err=%s)", resp.error);
        http_client_resp_free(&resp);

        /* block_local=1 STILL refuses https://127.0.0.1 BEFORE rewrite */
        HttpClientReq req_loc = { .url = "https://127.0.0.1:8443/secret", .timeout_ms = 2000, .block_local = 1 };
        CHECK(http_fetch(&req_loc, NULL, &resp) < 0 && resp.err == HTTP_ERR_BLOCKED_LOCAL,
              "HOMEPLUS_PREVIEW_HTTPS still blocks https://127.0.0.1 before rewrite (err=%d)", resp.err);
        http_client_resp_free(&resp);

        CHECK(atomic_load(&m.secret_hits) == 0, "/secret still never hit (%d)", atomic_load(&m.secret_hits));

        unsetenv("HOMEPLUS_PREVIEW_HTTPS");
    }

    /* Async wrappers + cooperative cancellation via WorkPool */
    {
        Loop *loop = loop_new();
        WorkPool *pool = work_pool_new(loop, 4);

        int total_done = 0;
        AsyncTestRes r1 = { .total_done = &total_done };
        AsyncTestRes r2 = { .total_done = &total_done };

        char u_ok[128], u_hang[128];
        snprintf(u_ok, sizeof u_ok, "%s/created", base);
        snprintf(u_hang, sizeof u_hang, "%s/hang", base);

        WorkId id1 = http_request_json_async(pool, loop, "GET", u_ok, NULL, 0, NULL, 0, 2000, async_json_done_cb, &r1);
        HttpClientReq hang_req = { .url = u_hang, .timeout_ms = 10000 };
        WorkId id2 = http_fetch_async(pool, loop, &hang_req, async_cancel_done_cb, &r2);
        CHECK(id1 > 0 && id2 > 0, "async work ids > 0");

        AsyncCancelCtx cctx = { .pool = pool, .id = id2 };
        loop_timer_add(loop, 80, 0, async_cancel_timer_cb, &cctx);

        int64_t t0 = monotonic_ms();
        while (!loop_is_stopped(loop) && monotonic_ms() - t0 < 3000) {
            loop_step(loop, 100);
        }
        int64_t dt = monotonic_ms() - t0;
        CHECK(r1.done && r1.err == HTTP_OK && r1.status == 201 && r1.has_json,
              "http_request_json_async succeeded (done=%d status=%d)", r1.done, r1.status);
        CHECK(r2.done && r2.err == HTTP_ERR_CANCELLED && dt < 1500,
              "http_fetch_async cancelled promptly in %lld ms (done=%d err=%d)", (long long)dt, r2.done, r2.err);

        work_pool_free(pool);
        loop_free(loop);
    }

    /* A big answer: read on the worker, so that the loop has next to nothing to do for it */
    {
        char *js = library_json();
        double t0 = thread_cpu_ms();
        cJSON_Delete(cJSON_Parse(js));
        double whole = thread_cpu_ms() - t0;
        free(js);

        Loop *loop = loop_new();
        WorkPool *pool = work_pool_new(loop, 4);
        int total_done = 1;
        AsyncTestRes r = { .total_done = &total_done };
        char url[128];
        snprintf(url, sizeof url, "%s/library", base);
        t0 = thread_cpu_ms();
        CHECK(http_request_json_async(pool, loop, "GET", url, NULL, 0, NULL, 0, 5000, async_json_done_cb, &r) > 0, "asked for a library");
        int64_t from = monotonic_ms();
        while (!loop_is_stopped(loop) && monotonic_ms() - from < 10000) loop_step(loop, 100);
        double took = thread_cpu_ms() - t0;
        CHECK(r.done && r.status == 200 && r.has_json, "and it came (done=%d status=%d)", r.done, r.status);
        CHECK(took < whole / 3, "the loop was busy with it for %.1f ms, where reading it takes %.1f", took, whole);
        work_pool_free(pool);
        loop_free(loop);
    }

    raw_mock_stop(&m);

    /* Connection refused after mock stops */
    {
        char url[128];
        snprintf(url, sizeof url, "%s/created", base);
        HttpJsonResp jr;
        CHECK(http_request_json("GET", url, NULL, 0, NULL, 0, 2000, NULL, &jr) < 0 &&
              jr.err == HTTP_ERR_CONNECT && strstr(jr.error, "Connection refused: 127.0.0.1:"),
              "connection refused -> HTTP_ERR_CONNECT, and it says so (err=%d, %s)", jr.err, jr.error);
        http_json_resp_free(&jr);
        CHECK(http_request_json("GET", "http://home-plus.invalid/", NULL, 0, NULL, 0, 20000, NULL, &jr) < 0 &&
              jr.err == HTTP_ERR_CONNECT && !strcmp(jr.error, "unknown host: home-plus.invalid"), "a host with no address: %s", jr.error);
        http_json_resp_free(&jr);
    }
}

/* ------------------------------------------------------------------ Test 3: Real OpenSSL 3 TLS test */

typedef struct {
    int listen_fd;
    int port;
    SSL_CTX *ctx;
    pthread_t tid;
    atomic_int running;
    char sni_seen[128];
    pthread_mutex_t mu;
} TlsMock;

static int sni_cb(SSL *ssl, int *al, void *arg)
{
    (void)al;
    TlsMock *tm = arg;
    const char *name = SSL_get_servername(ssl, TLSEXT_NAMETYPE_host_name);
    if (name) {
        pthread_mutex_lock(&tm->mu);
        snprintf(tm->sni_seen, sizeof tm->sni_seen, "%s", name);
        pthread_mutex_unlock(&tm->mu);
    }
    return SSL_TLSEXT_ERR_OK;
}

static void *tls_mock_thread(void *arg)
{
    TlsMock *tm = arg;
    while (atomic_load(&tm->running)) {
        int fd = accept(tm->listen_fd, NULL, NULL);
        if (fd < 0) break;
        SSL *ssl = SSL_new(tm->ctx);
        SSL_set_fd(ssl, fd);
        if (SSL_accept(ssl) == 1) {
            char buf[2048];
            int k = SSL_read(ssl, buf, sizeof buf - 1);
            if (k > 0) {
                const char *r = "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nContent-Length: 12\r\n\r\n{\"tls\":true}";
                SSL_write(ssl, r, (int)strlen(r));
            }
            SSL_shutdown(ssl);
        }
        SSL_free(ssl);
        close(fd);
    }
    return NULL;
}

static int make_self_signed_cert(const char *ca_path, const char *san, EVP_PKEY **out_key, X509 **out_cert)
{
    EVP_PKEY *pkey = EVP_EC_gen("P-256");
    if (!pkey) return -1;
    X509 *x = X509_new();
    if (!x) { EVP_PKEY_free(pkey); return -1; }

    X509_set_version(x, 2);
    ASN1_INTEGER_set(X509_get_serialNumber(x), 1);
    X509_gmtime_adj(X509_getm_notBefore(x), -3600);
    X509_gmtime_adj(X509_getm_notAfter(x), 86400);
    X509_set_pubkey(x, pkey);

    X509_NAME *name = X509_get_subject_name(x);
    X509_NAME_add_entry_by_txt(name, "CN", MBSTRING_ASC, (const unsigned char *)"localhost", -1, -1, 0);
    X509_set_issuer_name(x, name);

    X509V3_CTX vctx;
    X509V3_set_ctx_nodb(&vctx);
    X509V3_set_ctx(&vctx, x, x, NULL, NULL, 0);
    X509_EXTENSION *ext_bc = X509V3_EXT_conf_nid(NULL, &vctx, NID_basic_constraints, "critical,CA:TRUE");
    X509_EXTENSION *ext_san = X509V3_EXT_conf_nid(NULL, &vctx, NID_subject_alt_name, san);
    if (ext_bc) { X509_add_ext(x, ext_bc, -1); X509_EXTENSION_free(ext_bc); }
    if (ext_san) { X509_add_ext(x, ext_san, -1); X509_EXTENSION_free(ext_san); }

    if (!X509_sign(x, pkey, EVP_sha256())) {
        X509_free(x);
        EVP_PKEY_free(pkey);
        return -1;
    }

    FILE *f = fopen(ca_path, "wb");
    if (!f) {
        X509_free(x);
        EVP_PKEY_free(pkey);
        return -1;
    }
    PEM_write_X509(f, x);
    fclose(f);

    *out_key = pkey;
    *out_cert = x;
    return 0;
}

/* A listener on one address that says which family it is to whoever connects */
typedef struct {
    int fd;
    const char *reply;
    pthread_t th;
} Says;

static void *says_main(void *arg)
{
    Says *sy = arg;
    for (;;) {
        int c = accept(sy->fd, NULL, NULL);
        if (c < 0) return NULL;
        char buf[1024];
        (void)recv(c, buf, sizeof buf, 0);
        (void)send(c, sy->reply, strlen(sy->reply), MSG_NOSIGNAL);
        close(c);
    }
}

static int says_start(Says *sy, int family, int port, const char *reply)
{
    sy->reply = reply;
    sy->fd = socket(family, SOCK_STREAM, 0);
    if (sy->fd < 0) return -1;
    int one = 1;
    setsockopt(sy->fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    struct sockaddr_in a4 = { .sin_family = AF_INET, .sin_port = htons((uint16_t)port) };
    struct sockaddr_in6 a6 = { .sin6_family = AF_INET6, .sin6_port = htons((uint16_t)port), .sin6_addr = IN6ADDR_LOOPBACK_INIT };
    a4.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (family == AF_INET6) setsockopt(sy->fd, IPPROTO_IPV6, IPV6_V6ONLY, &one, sizeof one);
    int r = family == AF_INET ? bind(sy->fd, (struct sockaddr *)&a4, sizeof a4) : bind(sy->fd, (struct sockaddr *)&a6, sizeof a6);
    if (r != 0 || listen(sy->fd, 4) != 0 || pthread_create(&sy->th, NULL, says_main, sy) != 0) {
        close(sy->fd);
        return -1;
    }
    struct sockaddr_storage got;
    socklen_t len = sizeof got;
    getsockname(sy->fd, (struct sockaddr *)&got, &len);
    return ntohs(family == AF_INET ? ((struct sockaddr_in *)&got)->sin_port : ((struct sockaddr_in6 *)&got)->sin6_port);
}

static void says_stop(Says *sy)
{
    shutdown(sy->fd, SHUT_RDWR);
    close(sy->fd);
    pthread_join(sy->th, NULL);
}

static void test_addresses(void)
{
    puts("http_client: IPv4 before IPv6, an address too long refused whole");

    char *url = malloc(URL_MAX + 64);
    memset(url, 'a', URL_MAX + 63);
    memcpy(url, "http://127.0.0.1/", 17);
    url[URL_MAX + 63] = '\0';
    HttpJsonResp jr;
    CHECK(http_request_json("GET", url, NULL, 0, NULL, 0, 2000, NULL, &jr) < 0 && jr.err == HTTP_ERR_BAD_URL,
          "too long: %s", jr.error);
    http_json_resp_free(&jr);
    free(url);

    Says four, six;
    int port = says_start(&four, AF_INET, 0, "HTTP/1.1 200 OK\r\nContent-Length: 1\r\n\r\n4");
    CHECK(port > 0, "an IPv4 listener");
    int both = says_start(&six, AF_INET6, port, "HTTP/1.1 200 OK\r\nContent-Length: 1\r\n\r\n6") == port;
    char name[64];
    snprintf(name, sizeof name, "http://localhost:%d/", port);
    CHECK(http_request_json("GET", name, NULL, 0, NULL, 0, 2000, NULL, &jr) == 0 && jr.json && jr.json->valueint == 4,
          "localhost is asked at 127.0.0.1 first: %s", jr.error);
    http_json_resp_free(&jr);
    says_stop(&four);
    if (both) { /* (where there's IPv6) */
        CHECK(http_request_json("GET", name, NULL, 0, NULL, 0, 2000, NULL, &jr) == 0 && jr.json && jr.json->valueint == 6,
              "and at ::1 when that doesn't answer: %s", jr.error);
        http_json_resp_free(&jr);
        says_stop(&six);
    } else {
        puts("  (no IPv6 here)");
    }
}

static void test_https_tls(void)
{
    puts("http_client: OpenSSL 3 TLS 1.2+, HOMEPLUS_CA_FILE, SNI, hostname & IP verification");

    char dir_tmpl[] = "/tmp/homeplus-http-tls-XXXXXX";
    char *dir = mkdtemp(dir_tmpl);
    CHECK(dir != NULL, "mkdtemp");
    if (!dir) return;

    char ca_path[256];
    snprintf(ca_path, sizeof ca_path, "%s/ca.pem", dir);

    EVP_PKEY *pkey = NULL;
    X509 *cert = NULL;
    CHECK(make_self_signed_cert(ca_path, "DNS:localhost,IP:127.0.0.1", &pkey, &cert) == 0, "make_self_signed_cert");
    if (!pkey || !cert) { rm_rf(dir); return; }

    TlsMock tm;
    memset(&tm, 0, sizeof tm);
    pthread_mutex_init(&tm.mu, NULL);
    tm.ctx = SSL_CTX_new(TLS_server_method());
    SSL_CTX_set_min_proto_version(tm.ctx, TLS1_2_VERSION);
    SSL_CTX_use_certificate(tm.ctx, cert);
    SSL_CTX_use_PrivateKey(tm.ctx, pkey);
    SSL_CTX_set_tlsext_servername_callback(tm.ctx, sni_cb);
    SSL_CTX_set_tlsext_servername_arg(tm.ctx, &tm);

    tm.listen_fd = socket(AF_INET, SOCK_STREAM, 0);
    int on = 1;
    setsockopt(tm.listen_fd, SOL_SOCKET, SO_REUSEADDR, &on, sizeof on);
    struct sockaddr_in a;
    memset(&a, 0, sizeof a);
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    socklen_t al = sizeof a;
    CHECK(bind(tm.listen_fd, (struct sockaddr *)&a, sizeof a) == 0 &&
          listen(tm.listen_fd, 16) == 0 &&
          getsockname(tm.listen_fd, (struct sockaddr *)&a, &al) == 0, "bind TLS mock");
    tm.port = ntohs(a.sin_port);
    atomic_store(&tm.running, 1);
    pthread_create(&tm.tid, NULL, tls_mock_thread, &tm);

    char url_ip[128], url_host[128];
    snprintf(url_ip, sizeof url_ip, "https://127.0.0.1:%d/tls-ok", tm.port);
    snprintf(url_host, sizeof url_host, "https://localhost:%d/tls-ok", tm.port);

    /* 1. Untrusted self-signed cert fails without HOMEPLUS_CA_FILE */
    /* 4. Hostname mismatch: trusted CA but cert only has DNS:wrong.example.com */
    {
        char bad_ca[256];
        snprintf(bad_ca, sizeof bad_ca, "%s/bad-ca.pem", dir);
        EVP_PKEY *bkey = NULL;
        X509 *bcert = NULL;
        CHECK(make_self_signed_cert(bad_ca, "DNS:wrong.example.com", &bkey, &bcert) == 0, "make mismatch cert");
        if (bkey && bcert) {
            TlsMock btm;
            memset(&btm, 0, sizeof btm);
            pthread_mutex_init(&btm.mu, NULL);
            btm.ctx = SSL_CTX_new(TLS_server_method());
            SSL_CTX_set_min_proto_version(btm.ctx, TLS1_2_VERSION);
            SSL_CTX_use_certificate(btm.ctx, bcert);
            SSL_CTX_use_PrivateKey(btm.ctx, bkey);
            btm.listen_fd = socket(AF_INET, SOCK_STREAM, 0);
            int bon = 1;
            setsockopt(btm.listen_fd, SOL_SOCKET, SO_REUSEADDR, &bon, sizeof bon);
            struct sockaddr_in ba;
            memset(&ba, 0, sizeof ba);
            ba.sin_family = AF_INET;
            ba.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
            socklen_t bal = sizeof ba;
            CHECK(bind(btm.listen_fd, (struct sockaddr *)&ba, sizeof ba) == 0 &&
                  listen(btm.listen_fd, 8) == 0 &&
                  getsockname(btm.listen_fd, (struct sockaddr *)&ba, &bal) == 0, "bind mismatch TLS");
            btm.port = ntohs(ba.sin_port);
            atomic_store(&btm.running, 1);
            pthread_create(&btm.tid, NULL, tls_mock_thread, &btm);

            setenv("HOMEPLUS_CA_FILE", bad_ca, 1);
            char bad_url[128];
            snprintf(bad_url, sizeof bad_url, "https://localhost:%d/tls-ok", btm.port);
            HttpJsonResp bjr;
            CHECK(http_request_json("GET", bad_url, NULL, 0, NULL, 0, 2000, NULL, &bjr) < 0 &&
                  bjr.err == HTTP_ERR_TLS,
                  "TLS hostname mismatch rejected (err=%d: %s)", bjr.err, bjr.error);
            http_json_resp_free(&bjr);

            atomic_store(&btm.running, 0);
            shutdown(btm.listen_fd, SHUT_RDWR);
            close(btm.listen_fd);
            pthread_join(btm.tid, NULL);
            SSL_CTX_free(btm.ctx);
            pthread_mutex_destroy(&btm.mu);
            X509_free(bcert);
            EVP_PKEY_free(bkey);
        }
    }

    unsetenv("HOMEPLUS_CA_FILE");
    HttpJsonResp jr;
    CHECK(http_request_json("GET", url_ip, NULL, 0, NULL, 0, 2000, NULL, &jr) < 0 &&
          jr.err == HTTP_ERR_TLS,
          "untrusted self-signed cert rejected (err=%d: %s)", jr.err, jr.error);
    http_json_resp_free(&jr);

    /* 2. With HOMEPLUS_CA_FILE, IP SAN verifies */
    setenv("HOMEPLUS_CA_FILE", ca_path, 1);
    CHECK(http_request_json("GET", url_ip, NULL, 0, NULL, 0, 2000, NULL, &jr) == 0 &&
          jr.status == 200 && jr.json && cJSON_IsTrue(cJSON_GetObjectItem(jr.json, "tls")),
          "HTTPS with HOMEPLUS_CA_FILE (IP SAN) succeeded (err=%s)", jr.error);
    http_json_resp_free(&jr);

    /* 3. With HOMEPLUS_CA_FILE and localhost, DNS SAN + SNI verify */
    CHECK(http_request_json("GET", url_host, NULL, 0, NULL, 0, 2000, NULL, &jr) == 0 &&
          jr.status == 200 && jr.json && cJSON_IsTrue(cJSON_GetObjectItem(jr.json, "tls")),
          "HTTPS with HOMEPLUS_CA_FILE (localhost + SNI) succeeded (err=%s)", jr.error);
    http_json_resp_free(&jr);
    pthread_mutex_lock(&tm.mu);
    CHECK(strcmp(tm.sni_seen, "localhost") == 0, "SNI sent 'localhost' (got '%s')", tm.sni_seen);
    pthread_mutex_unlock(&tm.mu);

    /* 4. Hostname mismatch: trusted CA but cert only has DNS:wrong.example.com */
    {
        char bad_ca[256];
        snprintf(bad_ca, sizeof bad_ca, "%s/bad-ca.pem", dir);
        EVP_PKEY *bkey = NULL;
        X509 *bcert = NULL;
        CHECK(make_self_signed_cert(bad_ca, "DNS:wrong.example.com", &bkey, &bcert) == 0, "make mismatch cert");
        if (bkey && bcert) {
            TlsMock btm;
            memset(&btm, 0, sizeof btm);
            pthread_mutex_init(&btm.mu, NULL);
            btm.ctx = SSL_CTX_new(TLS_server_method());
            SSL_CTX_set_min_proto_version(btm.ctx, TLS1_2_VERSION);
            SSL_CTX_use_certificate(btm.ctx, bcert);
            SSL_CTX_use_PrivateKey(btm.ctx, bkey);
            btm.listen_fd = socket(AF_INET, SOCK_STREAM, 0);
            int bon = 1;
            setsockopt(btm.listen_fd, SOL_SOCKET, SO_REUSEADDR, &bon, sizeof bon);
            struct sockaddr_in ba;
            memset(&ba, 0, sizeof ba);
            ba.sin_family = AF_INET;
            ba.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
            socklen_t bal = sizeof ba;
            CHECK(bind(btm.listen_fd, (struct sockaddr *)&ba, sizeof ba) == 0 &&
                  listen(btm.listen_fd, 8) == 0 &&
                  getsockname(btm.listen_fd, (struct sockaddr *)&ba, &bal) == 0, "bind mismatch TLS");
            btm.port = ntohs(ba.sin_port);
            atomic_store(&btm.running, 1);
            pthread_create(&btm.tid, NULL, tls_mock_thread, &btm);

            setenv("HOMEPLUS_CA_FILE", bad_ca, 1);
            char bad_url[128];
            snprintf(bad_url, sizeof bad_url, "https://localhost:%d/tls-ok", btm.port);
            HttpJsonResp bjr;
            CHECK(http_request_json("GET", bad_url, NULL, 0, NULL, 0, 2000, NULL, &bjr) < 0 &&
                  bjr.err == HTTP_ERR_TLS,
                  "TLS hostname mismatch rejected (err=%d: %s)", bjr.err, bjr.error);
            http_json_resp_free(&bjr);

            atomic_store(&btm.running, 0);
            shutdown(btm.listen_fd, SHUT_RDWR);
            close(btm.listen_fd);
            pthread_join(btm.tid, NULL);
            SSL_CTX_free(btm.ctx);
            pthread_mutex_destroy(&btm.mu);
            X509_free(bcert);
            EVP_PKEY_free(bkey);
        }
    }

    unsetenv("HOMEPLUS_CA_FILE");

    atomic_store(&tm.running, 0);
    shutdown(tm.listen_fd, SHUT_RDWR);
    close(tm.listen_fd);
    pthread_join(tm.tid, NULL);
    SSL_CTX_free(tm.ctx);
    pthread_mutex_destroy(&tm.mu);
    X509_free(cert);
    EVP_PKEY_free(pkey);
    rm_rf(dir);
}

/* A server that answers several requests over a connection, each with the connection's number and the request's on it;
 * what it does otherwise is the path's. */
typedef struct {
    int listen_fd, port;
    SSL_CTX *ctx;
    pthread_t tid;
    atomic_int running, conns, open, hangs, cuts;
} KeepMock;

typedef struct {
    KeepMock *m;
    int fd, conn;
} KeepClient;

static void tls_say(SSL *ssl, const char *s) { SSL_write(ssl, s, (int)strlen(s)); }

static void *keep_client(void *arg)
{
    KeepClient c = *(KeepClient *)arg;
    free(arg);
    SSL *ssl = SSL_new(c.m->ctx);
    SSL_set_fd(ssl, c.fd);
    int drop = 0;
    for (int n = 1, up = SSL_accept(ssl) == 1; up; n++) {
        char req[4096] = "", path[64] = "", json[64], reply[512];
        int len = 0;
        while (!strstr(req, "\r\n\r\n")) {
            int k = SSL_read(ssl, req + len, (int)sizeof req - 1 - len);
            if (k <= 0) break;
            len += k;
            req[len] = '\0';
        }
        if (!strstr(req, "\r\n\r\n") || drop) break;
        sscanf(req, "%*s %63s", path);
        snprintf(json, sizeof json, "{\"conn\":%d,\"n\":%d,\"stay\":%s}", c.conn, n, find_ci(req, "Connection: keep-alive") ? "true" : "false");
        const char *extra = "", *version = "1.1";
        if (!strcmp(path, "/empty")) {
            tls_say(ssl, "HTTP/1.1 204 No Content\r\n\r\n");
            continue;
        }
        if (!strcmp(path, "/chunked")) {
            snprintf(reply, sizeof reply, "HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n%zx\r\n%s\r\n0\r\n\r\n", strlen(json), json);
            tls_say(ssl, reply);
            continue;
        }
        if (!strcmp(path, "/full")) { /* as long as what's read at once, and more behind it in the same record */
            char full[4096 + 5];
            int head = snprintf(NULL, 0, "HTTP/1.1 200 OK\r\nContent-Length: 4000\r\n\r\n");
            snprintf(full, sizeof full, "HTTP/1.1 200 OK\r\nContent-Length: %d\r\n\r\n%*smore", 4096 - head, 4096 - head, json);
            tls_say(ssl, full);
            continue;
        }
        if (!strcmp(path, "/hang")) {
            atomic_fetch_add(&c.m->hangs, 1);
            continue;
        }
        if (!strcmp(path, "/cut")) {
            atomic_fetch_add(&c.m->cuts, 1);
            tls_say(ssl, "HTTP/1.1 200 OK\r\nContent-Length: 100\r\n\r\n{");
            break;
        }
        if (!strcmp(path, "/bye")) extra = "Connection: Close\r\n";
        if (!strcmp(path, "/old")) version = "1.0";
        snprintf(reply, sizeof reply, "HTTP/%s 200 OK\r\n%sContent-Length: %zu\r\n\r\n%s%s", version, extra, strlen(json), json,
                 strcmp(path, "/more") ? "" : "more");
        tls_say(ssl, reply);
        if (!strcmp(path, "/quiet-bye")) break;
        drop = !strcmp(path, "/drop-next");
    }
    SSL_free(ssl);
    close(c.fd);
    atomic_fetch_sub(&c.m->open, 1);
    return NULL;
}

static void *keep_accept(void *arg)
{
    KeepMock *m = arg;
    while (atomic_load(&m->running)) {
        int fd = accept(m->listen_fd, NULL, NULL);
        if (fd < 0) break;
        KeepClient *c = malloc(sizeof *c);
        *c = (KeepClient){ m, fd, atomic_fetch_add(&m->conns, 1) + 1 };
        atomic_fetch_add(&m->open, 1);
        pthread_t t;
        if (pthread_create(&t, NULL, keep_client, c) == 0) pthread_detach(t);
    }
    return NULL;
}

/* conn * 100 + n of the reply, 0 if it failed */
static int asked_over(KeepMock *m, const char *method, const char *path)
{
    char url[128];
    snprintf(url, sizeof url, "https://127.0.0.1:%d%s", m->port, path);
    HttpJsonResp jr;
    int got = http_request_json(method, url, NULL, 0, NULL, 0, 2000, NULL, &jr) == 0
        ? cJSON_GetObjectItem(jr.json, "conn") ? cJSON_GetObjectItem(jr.json, "conn")->valueint * 100 + cJSON_GetObjectItem(jr.json, "n")->valueint : 1 : 0;
    if (!got) printf("  %s %s: %s\n", method, path, jr.error);
    http_json_resp_free(&jr);
    return got;
}

static void test_kept_connections(void)
{
    puts("http_client: a connection is there for the next request");
    char dir[] = "/tmp/homeplus-http-keep-XXXXXX", ca[128], other[128];
    CHECK(mkdtemp(dir) != NULL, "mkdtemp");
    snprintf(ca, sizeof ca, "%s/ca.pem", dir);
    snprintf(other, sizeof other, "%s/other.pem", dir);
    EVP_PKEY *key = NULL, *okey = NULL;
    X509 *cert = NULL, *ocert = NULL;
    CHECK(make_self_signed_cert(ca, "IP:127.0.0.1", &key, &cert) == 0 && make_self_signed_cert(other, "IP:127.0.0.1", &okey, &ocert) == 0, "certificates");
    KeepMock m;
    memset(&m, 0, sizeof m);
    m.ctx = SSL_CTX_new(TLS_server_method());
    SSL_CTX_use_certificate(m.ctx, cert);
    SSL_CTX_use_PrivateKey(m.ctx, key);
    m.listen_fd = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in a = { .sin_family = AF_INET };
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    socklen_t al = sizeof a;
    CHECK(bind(m.listen_fd, (struct sockaddr *)&a, sizeof a) == 0 && listen(m.listen_fd, 16) == 0 &&
          getsockname(m.listen_fd, (struct sockaddr *)&a, &al) == 0, "a server");
    m.port = ntohs(a.sin_port);
    atomic_store(&m.running, 1);
    pthread_create(&m.tid, NULL, keep_accept, &m);
    setenv("HOMEPLUS_CA_FILE", ca, 1);
#define OVER(method, path, want, ...) do { int got = asked_over(&m, method, path); \
        CHECK(got == (want), "%s %s: over %d, not %d: " __VA_ARGS__, method, path, got, want); } while (0)

    OVER("GET", "/n", 101, "the first");
    OVER("GET", "/n", 102, "the same again");
    OVER("GET", "/chunked", 103, "a reply in chunks");
    OVER("GET", "/empty", 1, "one with nothing in it");
    OVER("GET", "/n", 105, "still the same");
    OVER("GET", "/bye", 106, "the server says it closes");
    OVER("GET", "/n", 201, "so another");
    OVER("GET", "/quiet-bye", 202, "the server closes without saying so");
    usleep(50000);
    OVER("GET", "/n", 301, "another, as it's seen");
    OVER("GET", "/drop-next", 302, "it closes as it's asked again");
    OVER("GET", "/n", 401, "asked anew");
    OVER("GET", "/drop-next", 402, "again");
    OVER("POST", "/n", 501, "a POST is never asked twice, so it has a connection of its own");
    OVER("GET", "/n", 502, "which stays as well");
    OVER("GET", "/more", 503, "a reply longer than it says");
    OVER("GET", "/n", 601, "is the last on its connection (the one that drops the next is tried, and gone)");
    OVER("GET", "/old", 602, "HTTP/1.0");
    OVER("GET", "/n", 701, "closes too");
    http_client_keep_ms(20);
    usleep(60000);
    OVER("GET", "/n", 801, "not after a while");
    http_client_keep_ms(-1);

    /* one that's cut short has been heard: it isn't asked again */
    CHECK(asked_over(&m, "GET", "/cut") == 0 && atomic_load(&m.cuts) == 1, "a reply cut short is that (%d)", atomic_load(&m.cuts));
    OVER("GET", "/n", 901, "and its connection gone");

    /* called off while it waits on a kept one */
    {
        Loop *loop = loop_new();
        WorkPool *pool = work_pool_new(loop, 2);
        int total_done = 1;
        AsyncTestRes r = { .total_done = &total_done };
        char url[128];
        snprintf(url, sizeof url, "https://127.0.0.1:%d/hang", m.port);
        HttpClientReq req = { .url = url, .timeout_ms = 10000 };
        AsyncCancelCtx cc = { pool, http_fetch_async(pool, loop, &req, async_cancel_done_cb, &r) };
        loop_timer_add(loop, 60, 0, async_cancel_timer_cb, &cc);
        int64_t t0 = monotonic_ms();
        while (!loop_is_stopped(loop) && monotonic_ms() - t0 < 3000) loop_step(loop, 100);
        CHECK(r.done && r.err == HTTP_ERR_CANCELLED && monotonic_ms() - t0 < 1500, "called off (err=%d)", r.err);
        CHECK(atomic_load(&m.hangs) == 1 && atomic_load(&m.conns) == 9, "asked once, over the one there was (%d, %d)", atomic_load(&m.hangs), atomic_load(&m.conns));
        work_pool_free(pool);
        loop_free(loop);
    }

    OVER("GET", "/n", 1001, "another");
    http_client_quiet();
    for (int i = 0; i < 200 && atomic_load(&m.open); i++) usleep(5000);
    CHECK(!atomic_load(&m.open), "with nothing to ask, none stays open: %d", atomic_load(&m.open));
    OVER("GET", "/n", 1101, "and there's a new one when there is");
    OVER("GET", "/full", 1102, "a reply that ends where a read does, with more behind it");
    OVER("GET", "/n", 1201, "is the last on its connection too: that isn't the next one's");

    /* one made when other certificates were trusted isn't used */
    setenv("HOMEPLUS_CA_FILE", other, 1);
    puts("  (refused, as it should be:)");
    CHECK(asked_over(&m, "GET", "/n") == 0, "the certificates are looked at");
    unsetenv("HOMEPLUS_CA_FILE");
#undef OVER

    http_client_quiet();
    atomic_store(&m.running, 0);
    shutdown(m.listen_fd, SHUT_RDWR);
    close(m.listen_fd);
    pthread_join(m.tid, NULL);
    for (int i = 0; i < 200 && atomic_load(&m.open); i++) usleep(5000);
    SSL_CTX_free(m.ctx);
    X509_free(cert);
    X509_free(ocert);
    EVP_PKEY_free(key);
    EVP_PKEY_free(okey);
    rm_rf(dir);
}

/* A firmware's /etc/ssl/openssl.cnf that asks for FIPS's algorithms, which aren't linked in: read, it would leave no TLS
 * at all (test_https_tls()). OPENSSL_CONF stands in for its place. */
static void firmware_wants_fips(char *file, size_t size)
{
    snprintf(file, size, "/tmp/homeplus-openssl-%ld.cnf", (long)getpid());
    FILE *f = fopen(file, "w");
    if (!f) return;
    fputs("openssl_conf = init\n[init]\nalg_section = evp\n[evp]\ndefault_properties = fips=yes\n", f);
    fclose(f);
    setenv("OPENSSL_CONF", file, 1);
}

int main(void)
{
    char cnf[64];
    firmware_wants_fips(cnf, sizeof cnf);
    openssl_start(); /* (as the service does) */
    signal(SIGPIPE, SIG_IGN);
    test_http_server();
    test_before_the_body();
    test_http_client();
    test_addresses();
    test_https_tls();
    test_kept_connections();
    http_client_global_cleanup();
    remove(cnf);
    printf(failures ? "http_test: %d failed\n" : "http_test: all passed\n", failures);
    return failures ? 1 : 0;
}

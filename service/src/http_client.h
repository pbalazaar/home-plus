/* Home+ native service: blocking HTTP/HTTPS client (for worker threads) + async wrapper.
 * Supports OpenSSL 3 TLS 1.2+ (SNI, hostname verify, cacert.pem), chunked transfer,
 * strict Content-Length truncation checks, idle + total deadlines, SSRF block_local guard,
 * streaming callbacks, and HOMEPLUS_PREVIEW_HTTPS (a stand-in for every https server, for tests).
 * Compression isn't asked for, so a reply's body is as it came. A redirect is a reply like
 * any other: only the image proxy follows them, and checks where each leads first. */
#ifndef HOMEPLUS_SVC_HTTP_CLIENT_H
#define HOMEPLUS_SVC_HTTP_CLIENT_H

#include <stddef.h>
#include <stdint.h>

#include "cJSON.h"
#include "loop.h"
#include "work.h"

typedef struct {
    const char *name;
    const char *value;
} HttpClientHeader;

typedef struct {
    char *name;
    char *value;
} HttpRespHeader;

typedef enum {
    HTTP_OK = 0,
    HTTP_ERR_BAD_URL,
    HTTP_ERR_BLOCKED_LOCAL,
    HTTP_ERR_CONNECT,
    HTTP_ERR_TLS,
    HTTP_ERR_TIMEOUT,
    HTTP_ERR_TRUNCATED,
    HTTP_ERR_TOO_LARGE,
    HTTP_ERR_BAD_RESPONSE,
    HTTP_ERR_CANCELLED,
    HTTP_ERR_ABORTED,
    HTTP_ERR_IO
} HttpClientErr;

/* Streaming callbacks (invoked on the calling/worker thread). Return 0 to continue,
 * non-zero to abort the request (sets resp.err = HTTP_ERR_ABORTED). */
typedef int (*HttpOnHeadersCb)(int status, const HttpRespHeader *headers, size_t nheaders,
                               int64_t content_length, void *ctx);
typedef int (*HttpOnChunkCb)(const void *data, size_t len, void *ctx);

typedef struct {
    const char *method;            /* NULL -> "GET" */
    const char *url;               /* required http:// or https:// URL */
    const HttpClientHeader *headers;
    size_t nheaders;
    const void *body;
    size_t body_len;
    const char *content_type;      /* optional shorthand if Content-Type not in headers */
    int timeout_ms;                /* idle socket timeout; <=0 -> default 10000 ms */
    int deadline_ms;               /* total deadline; <=0 -> no separate total cap */
    size_t max_body_bytes;         /* 0 -> default 4 MiB (4 * 1024 * 1024) */
    int block_local;               /* 1 -> refuse this TV itself (on_this_tv()), by name and by each address it resolves to */
    /* Optional streaming mode: when on_chunk != NULL, body bytes are passed to on_chunk
     * and HttpClientResp.body stays NULL. */
    HttpOnHeadersCb on_headers;
    HttpOnChunkCb on_chunk;
    void *stream_ctx;
} HttpClientReq;

typedef struct {
    HttpClientErr err;
    int status;                    /* HTTP status code, or 0 on transport error */
    char error[256];               /* human/problem-friendly error description */
    HttpRespHeader *headers;
    size_t nheaders;
    char *body;                    /* NUL-terminated response body (NULL in streaming mode or on error) */
    size_t body_len;
    int64_t content_length;        /* declared Content-Length, or -1 if absent/chunked */
} HttpClientResp;

typedef struct {
    HttpClientErr err;
    int status;
    cJSON *json;                   /* parsed JSON, or NULL if non-JSON/empty/error */
    char error[256];
} HttpJsonResp;

typedef void (*HttpClientCb)(Loop *loop, HttpClientResp *resp, void *ctx);
typedef void (*HttpJsonCb)(Loop *loop, HttpJsonResp *resp, void *ctx);

/* Blocking HTTP/HTTPS fetch. Intended for worker threads (pass task for cooperative cancel,
 * or NULL when calling synchronously in tests).
 * Returns 0 if a complete HTTP response was received (any status code, including 4xx/5xx),
 * or -1 on network/timeout/truncation/SSRF/size/TLS error (out->err != HTTP_OK). */
int http_fetch(const HttpClientReq *req, WorkTask *task, HttpClientResp *out);
void http_client_resp_free(HttpClientResp *resp);

/* Case-insensitive response header lookup. */
const char *http_resp_header(const HttpClientResp *resp, const char *name);
const char *http_headers_get(const HttpRespHeader *headers, size_t nheaders, const char *name);

/* Convenience JSON request (4 MiB cap, 10s default timeout and four times it in all, strict Content-Length
 * truncation rejection, non-JSON reply -> json=NULL). At most HTTP_JSON_HEADERS headers. */
#define HTTP_JSON_HEADERS 15
int http_request_json(const char *method, const char *url,
                      const HttpClientHeader *headers, size_t nheaders,
                      const void *body, size_t body_len,
                      int timeout_ms, WorkTask *task, HttpJsonResp *out);
void http_json_resp_free(HttpJsonResp *resp);

/* Async wrappers running on WorkPool and invoking cb on the event-loop thread.
 * All input strings/headers/body are deep-copied before returning. A reply's JSON is read on the worker.
 * Returns WorkId (>0) cancellable via work_cancel(pool, id), or 0 on OOM/stopping. */
WorkId http_fetch_async(WorkPool *pool, Loop *loop, const HttpClientReq *req,
                        HttpClientCb cb, void *ctx);
WorkId http_request_json_async(WorkPool *pool, Loop *loop,
                               const char *method, const char *url,
                               const HttpClientHeader *headers, size_t nheaders,
                               const void *body, size_t body_len,
                               int timeout_ms, HttpJsonCb cb, void *ctx);

/* An https connection stays open for some seconds after a reply, for the next GET to that server. This closes them:
 * for when there's been nothing to ask for a while (work_pool_on_quiet()). From any thread. */
void http_client_quiet(void);
/* For the tests: how long one is kept (-1: as ever) */
void http_client_keep_ms(int ms);

/* Releases cached global OpenSSL SSL_CTX (optional, for clean test/shutdown teardown). */
void http_client_global_cleanup(void);

#endif /* HOMEPLUS_SVC_HTTP_CLIENT_H */

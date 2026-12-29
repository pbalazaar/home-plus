/* Home+ native service: reusable non-blocking HTTP/1.0 & HTTP/1.1 server built on loop.h.
 * Serves both the main local API (127.0.0.1:<port>) and the ephemeral LAN keys page (0.0.0.0:0). */
#ifndef HOMEPLUS_SVC_HTTP_SERVER_H
#define HOMEPLUS_SVC_HTTP_SERVER_H

#include <stddef.h>
#include <stdint.h>

#include "cJSON.h"
#include "loop.h"

typedef struct HttpServer HttpServer;
typedef struct HttpReq HttpReq;

typedef void (*HttpHandler)(HttpReq *req, void *ctx);
typedef void (*HttpCloseCb)(HttpReq *req, void *ctx);

typedef struct {
    size_t max_body_bytes;   /* 0 -> default 65536 (64 KB) */
    size_t max_header_bytes; /* 0 -> default 16384 (16 KB) */
    int headers_timeout_ms;  /* 0 -> default 10000 ms (10 s) */
    int request_timeout_ms;  /* 0 -> default 30000 ms (30 s) */
    /* May be NULL. Called once a request's headers are in, before any of its body is read: one it answers there ends
     * with that answer, and the handler never hears of it. */
    HttpHandler on_headers;
} HttpServerOpts;

/* Starts listening on bind_ip:port (port 0 chooses an ephemeral port).
 * bind_ip NULL or "" binds to "127.0.0.1". Returns NULL on socket/bind/listen error. */
HttpServer *http_server_start(Loop *loop, const char *bind_ip, int port,
                              HttpHandler handler, void *ctx);
HttpServer *http_server_start_opts(Loop *loop, const char *bind_ip, int port,
                                   const HttpServerOpts *opts,
                                   HttpHandler handler, void *ctx);

/* Updates request limits on a running server (0 leaves a field unchanged). */
void http_server_set_limits(HttpServer *srv, size_t max_body_bytes,
                            int headers_timeout_ms, int request_timeout_ms);

/* Bound port (>0), useful when started with port 0. */
int http_server_port(const HttpServer *srv);

/* Stops accepting new connections and immediately destroys ALL open/idle/long-poll
 * sockets (invoking any active http_req_hold close callbacks) before freeing srv. */
void http_server_stop(HttpServer *srv);

/* ------------------------------------------------------------------ request getters */

const char *http_req_method(const HttpReq *req);
/* Full request-target from request line, e.g. "/api/featured?app=netflix". */
const char *http_req_raw_path(const HttpReq *req);
/* Raw undecoded pathname before '?', e.g. "/icon/my%20app". */
const char *http_req_raw_pathname(const HttpReq *req);
/* Percent-decoded pathname (never NULL; check http_req_path_valid for malformed %XX). */
const char *http_req_path(const HttpReq *req);
int http_req_path_valid(const HttpReq *req);
/* Raw query string after '?' (without '?'), or "". */
const char *http_req_query(const HttpReq *req);
/* Returns malloc'd decoded query parameter value (plus decoded as space), or NULL if absent. */
char *http_req_query_param(const HttpReq *req, const char *name);
/* Case-insensitive header lookup. Returns NULL if absent. */
const char *http_req_header(const HttpReq *req, const char *name);
/* NUL-terminated request body ("" when empty, or too large). out_len may be NULL. */
const char *http_req_body(const HttpReq *req, size_t *out_len);
/* 1 if the body was over max_body_bytes: it was read to its end, and none of it kept. */
int http_req_body_large(const HttpReq *req);
/* Parses request body as JSON; returns an empty object {} if empty, invalid or too large. */
cJSON *http_req_json(const HttpReq *req);
/* 1 if the client connection is still open, 0 if disconnected/aborted. */
int http_req_is_open(const HttpReq *req);
/* From on_headers: this request's body may be larger than the server's max_body_bytes */
void http_req_set_max_body(HttpReq *req, size_t max_body_bytes);
Loop *http_req_loop(const HttpReq *req);
/* A number on_headers leaves with a request for its handler (0 until then) */
void http_req_set_mark(HttpReq *req, int mark);
int http_req_mark(const HttpReq *req);

/* ------------------------------------------------------------------ responses & hold */

/* Holds a request open after HttpHandler returns (for long-poll /api/events, /api/overlay,
 * or async worker / Luna calls). on_close fires at most once if the client disconnects
 * or http_server_stop() destroys the socket before the response finishes. */
void http_req_hold(HttpReq *req, HttpCloseCb on_close, void *ctx);
void http_req_set_on_close(HttpReq *req, HttpCloseCb on_close, void *ctx);

/* Sends a complete response with Content-Length and Connection: close.
 * extra_headers may be NULL or "Header: Value\r\n..." lines. Returns 0 on ok, -1 on error. */
int http_reply(HttpReq *req, int status, const char *content_type,
               const char *extra_headers, const void *data, size_t len);
int http_reply_json(HttpReq *req, int status, const cJSON *json);
int http_reply_json_str(HttpReq *req, int status, const char *json_str);
int http_reply_text(HttpReq *req, int status, const char *content_type, const char *text);
int http_reply_empty(HttpReq *req, int status);

/* Streaming response (e.g. /img/ proxy and file streaming).
 * content_length >= 0 sends Content-Length; < 0 uses Transfer-Encoding: chunked for HTTP/1.1
 * clients and close-delimited raw bytes for HTTP/1.0 clients (like native/src/net.c). */
int http_reply_begin(HttpReq *req, int status, const char *content_type,
                     const char *extra_headers, int64_t content_length);
int http_reply_write(HttpReq *req, const void *data, size_t len);
int http_reply_end(HttpReq *req);
/* Immediately aborts an in-progress or held response by closing the socket without finishing. */
void http_reply_abort(HttpReq *req);

/* ------------------------------------------------------------------ auth / origin helpers */

/* Matches /^(127\.0\.0\.1|localhost)(:\d+)?$/ exactly (DNS rebinding guard). */
int http_is_local_host(const char *host);
/* 1 if request carries a non-empty Origin header (browser cross-origin guard). */
int http_has_origin(const HttpReq *req);
/* Constant-time token comparison (returns 0 if want is NULL/empty or lengths differ). */
int http_token_eq(const char *got, const char *want);
/* Convenience: http_is_local_host(Host) && !http_has_origin(req). */
int http_req_is_local(const HttpReq *req);
/* Convenience: http_token_eq(X-Homeplus-Token, want). */
int http_req_token_eq(const HttpReq *req, const char *want);

#endif /* HOMEPLUS_SVC_HTTP_SERVER_H */

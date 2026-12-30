/* Home+ native service: reusable non-blocking HTTP/1.0 & HTTP/1.1 server built on loop.h. */
#include "http_server.h"
#include "js.h"
#include "util.h"

#include <arpa/inet.h>
#include <ctype.h>
#include <errno.h>
#include <limits.h>
#include <netinet/in.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <unistd.h>

#ifndef MSG_NOSIGNAL
#define MSG_NOSIGNAL 0
#endif

#define DEFAULT_MAX_BODY      65536
#define DEFAULT_MAX_HEADERS   16384
#define DEFAULT_HEADERS_TO_MS 10000
#define DEFAULT_REQUEST_TO_MS 30000
#define WRITE_IDLE_TO_MS      30000
#define MAX_HEADER_COUNT      64
#define MAX_CONNS             128
#define MAX_WRITE_BUF         (16 * 1024 * 1024)
#define READS_AT_ONCE         32  /* from one connection, before the others and the timers have their turn */
#define ACCEPT_AGAIN_MS       250

typedef enum {
    CONN_READ_HEADERS = 0,
    CONN_READ_BODY,
    CONN_DISPATCHED,
    CONN_HELD,
    CONN_FINISHING
} ConnState;

typedef enum {
    CH_SIZE = 0,
    CH_DATA,
    CH_DATA_CR,
    CH_DATA_LF,
    CH_TRAILER,
    CH_DONE
} ChunkInState;

typedef struct {
    char *name;
    char *value;
} ReqHeader;

struct HttpReq {
    HttpServer *srv;
    int fd;
    ConnState state;
    int closed;
    int in_cb;

    LoopTimerId headers_timer;
    LoopTimerId request_timer;
    LoopTimerId write_timer;

    StrBuf read_buf;
    size_t read_off; /* done with; while the headers come, looked through for their end */

    /* parsed request */
    char method[16];
    int http_major;
    int http_minor;
    int is_head;
    char *raw_path;
    char *raw_pathname;
    char *path;
    int path_valid;
    char *query;
    ReqHeader headers[MAX_HEADER_COUNT];
    size_t nheaders;

    int has_content_length;
    size_t content_length;
    int chunked_in;
    ChunkInState ch_state;
    size_t ch_rem;
    StrBuf body;
    size_t body_read; /* its bytes so far, kept or not */
    size_t max_body;  /* the server's max_body_bytes, or this request's own */
    int body_large;   /* over max_body: read to its end, and none of it kept */
    int mark;

    /* response & hold */
    int headers_sent;
    int chunked_out;
    StrBuf write_buf;
    size_t write_off;

    HttpCloseCb on_close;
    void *on_close_ctx;

    HttpReq *prev;
    HttpReq *next;
};

struct HttpServer {
    Loop *loop;
    int listen_fd;
    int port;
    HttpServerOpts opts;
    HttpHandler handler;
    void *handler_ctx;
    HttpReq *conns;
    int nconns;
    LoopTimerId accept_timer; /* no connection is taken until it's over */
    int in_cb;
    int stopping;
};

/* ------------------------------------------------------------------ helpers */

static const char *reason_phrase(int status)
{
    switch (status) {
    case 200: return "OK";
    case 201: return "Created";
    case 204: return "No Content";
    case 301: return "Moved Permanently";
    case 302: return "Found";
    case 303: return "See Other";
    case 304: return "Not Modified";
    case 400: return "Bad Request";
    case 401: return "Unauthorized";
    case 403: return "Forbidden";
    case 404: return "Not Found";
    case 405: return "Method Not Allowed";
    case 408: return "Request Timeout";
    case 413: return "Payload Too Large";
    case 415: return "Unsupported Media Type";
    case 431: return "Request Header Fields Too Large";
    case 500: return "Internal Server Error";
    case 502: return "Bad Gateway";
    case 503: return "Service Unavailable";
    default:  return status >= 400 ? "Error" : "OK";
    }
}

static int parse_size_strict(const char *s, size_t *out)
{
    if (!s || !*s) return -1;
    size_t v = 0;
    for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
        if (*p < '0' || *p > '9') return -1;
        size_t d = (size_t)(*p - '0');
        if (v > (SIZE_MAX - d) / 10) return -1;
        v = v * 10 + d;
    }
    *out = v;
    return 0;
}

/* ------------------------------------------------------------------ connection lifecycle */

static void conn_free(HttpReq *req)
{
    if (!req) return;
    sb_free(&req->read_buf);
    sb_free(&req->body);
    sb_free(&req->write_buf);
    free(req->raw_path);
    free(req->raw_pathname);
    free(req->path);
    free(req->query);
    for (size_t i = 0; i < req->nheaders; i++) {
        free(req->headers[i].name);
        free(req->headers[i].value);
    }
    free(req);
}

static void conn_unlink(HttpReq *req)
{
    HttpServer *srv = req->srv;
    if (!srv) return;
    if (req->prev) req->prev->next = req->next;
    else if (srv->conns == req) srv->conns = req->next;
    if (req->next) req->next->prev = req->prev;
    req->prev = req->next = NULL;
    if (srv->nconns > 0) srv->nconns--;
}

static void conn_cancel_timers(HttpReq *req)
{
    Loop *loop = req->srv->loop;
    if (req->headers_timer) {
        loop_timer_cancel(loop, req->headers_timer);
        req->headers_timer = 0;
    }
    if (req->request_timer) {
        loop_timer_cancel(loop, req->request_timer);
        req->request_timer = 0;
    }
    if (req->write_timer) {
        loop_timer_cancel(loop, req->write_timer);
        req->write_timer = 0;
    }
}

static void conn_close(HttpReq *req, int fire_on_close)
{
    if (!req || req->closed) return;
    req->closed = 1;
    conn_cancel_timers(req);
    if (req->fd >= 0) {
        loop_del_fd(req->srv->loop, req->fd);
        /* An answer cut short ends in a reset: to an HTTP/1.0 client that wasn't told its length (the launcher), a plain
         * close would say that it's whole */
        if (req->headers_sent && (req->state != CONN_FINISHING || req->write_off < req->write_buf.len)) {
            struct linger now = { .l_onoff = 1, .l_linger = 0 };
            (void)setsockopt(req->fd, SOL_SOCKET, SO_LINGER, &now, sizeof now);
        }
        if (req->state == CONN_FINISHING && !fire_on_close) {
            /* Drain already-buffered unread client bytes (e.g. rejected 413 body) so close()
             * sends FIN instead of RST and the client reliably reads the response. */
            shutdown(req->fd, SHUT_WR);
            char drain[4096];
            for (int n = 0; n < 32; n++) {
                ssize_t k = recv(req->fd, drain, sizeof drain, 0);
                if (k <= 0) break;
            }
        }
        close(req->fd);
        req->fd = -1;
    }
    conn_unlink(req);

    if (fire_on_close && req->on_close) {
        HttpCloseCb cb = req->on_close;
        void *ctx = req->on_close_ctx;
        req->on_close = NULL;
        req->on_close_ctx = NULL;
        req->in_cb++;
        cb(req, ctx);
        req->in_cb--;
    } else {
        req->on_close = NULL;
        req->on_close_ctx = NULL;
    }

    if (req->in_cb == 0) conn_free(req);
}

static void conn_update_events(HttpReq *req)
{
    if (!req || req->closed || req->fd < 0) return;
    int ev = LOOP_ERR;
    if (req->state == CONN_READ_HEADERS || req->state == CONN_READ_BODY || req->state == CONN_HELD) {
        ev |= LOOP_READ;
    }
    if (req->write_off < req->write_buf.len) {
        ev |= LOOP_WRITE;
    }
    loop_mod_fd(req->srv->loop, req->fd, ev);
}

static void on_write_timeout(Loop *loop, void *ctx)
{
    (void)loop;
    HttpReq *req = ctx;
    req->write_timer = 0;
    conn_close(req, 1);
}

/* Flushes as much of write_buf as possible non-blockingly. Returns 0 on ok, -1 on write error. */
static int conn_flush(HttpReq *req)
{
    if (!req || req->closed || req->fd < 0) return -1;
    while (req->write_off < req->write_buf.len) {
        size_t rem = req->write_buf.len - req->write_off;
        ssize_t k = send(req->fd, req->write_buf.data + req->write_off, rem, MSG_NOSIGNAL);
        if (k > 0) {
            req->write_off += (size_t)k;
            if (req->write_timer) {
                loop_timer_reset(req->srv->loop, req->write_timer, WRITE_IDLE_TO_MS);
            }
            continue;
        }
        if (k < 0 && errno == EINTR) continue;
        if (k < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) break;
        return -1;
    }
    if (req->write_off == req->write_buf.len) {
        sb_clear(&req->write_buf);
        req->write_off = 0;
        if (req->state == CONN_FINISHING) {
            conn_close(req, 0);
            return 0;
        }
    } else if (req->write_off > 65536) {
        size_t rem = req->write_buf.len - req->write_off;
        memmove(req->write_buf.data, req->write_buf.data + req->write_off, rem);
        req->write_buf.len = rem;
        req->write_buf.data[rem] = '\0';
        req->write_off = 0;
    }
    conn_update_events(req);
    return 0;
}

static void send_error_and_close(HttpReq *req, int status, const char *msg)
{
    if (!req || req->closed) return;
    if (req->headers_sent) {
        conn_close(req, 1);
        return;
    }
    size_t mlen = msg ? strlen(msg) : 0;
    http_reply(req, status, "text/plain; charset=utf-8", NULL, msg ? msg : "", mlen);
}

/* ------------------------------------------------------------------ request parsing */

static int parse_request_headers(HttpReq *req, size_t hdr_end)
{
    const char *buf = req->read_buf.data;
    const char *end = buf + hdr_end; /* points to the "\r\n\r\n" */
    const char *line_end = memchr(buf, '\n', (size_t)(end - buf));
    const char *req_line_end = line_end ? line_end : end;
    if (req_line_end > buf && req_line_end[-1] == '\r') req_line_end--;

    /* METHOD SP TARGET SP HTTP/M.m */
    const char *sp1 = memchr(buf, ' ', (size_t)(req_line_end - buf));
    if (!sp1 || sp1 == buf) return 400;
    size_t mlen = (size_t)(sp1 - buf);
    if (mlen >= sizeof req->method) return 400;
    for (size_t i = 0; i < mlen; i++) {
        unsigned char c = (unsigned char)buf[i];
        if (c <= 0x20 || c >= 0x7f) return 400;
    }
    memcpy(req->method, buf, mlen);
    req->method[mlen] = '\0';
    req->is_head = (strcasecmp(req->method, "HEAD") == 0);

    const char *t_start = sp1 + 1;
    const char *sp2 = memchr(t_start, ' ', (size_t)(req_line_end - t_start));
    if (!sp2 || sp2 == t_start) return 400;
    size_t tlen = (size_t)(sp2 - t_start);
    if (t_start[0] != '/' && !(tlen == 1 && t_start[0] == '*')) return 400;
    for (size_t i = 0; i < tlen; i++) {
        unsigned char c = (unsigned char)t_start[i];
        if (c <= 0x20 || c >= 0x7f) return 400;
    }

    const char *ver = sp2 + 1;
    size_t vlen = (size_t)(req_line_end - ver);
    if (vlen != 8 || memcmp(ver, "HTTP/", 5) != 0 ||
        !isdigit((unsigned char)ver[5]) || ver[6] != '.' || !isdigit((unsigned char)ver[7])) {
        return 400;
    }
    req->http_major = ver[5] - '0';
    req->http_minor = ver[7] - '0';
    if (req->http_major != 1) return 400;

    req->raw_path = strndup(t_start, tlen);
    if (!req->raw_path) return 500;

    const char *q = memchr(t_start, '?', tlen);
    size_t plen = q ? (size_t)(q - t_start) : tlen;
    req->raw_pathname = strndup(t_start, plen);
    req->query = q ? strndup(q + 1, tlen - plen - 1) : strndup("", 0);
    if (!req->raw_pathname || !req->query) return 500;

    StrBuf dec;
    sb_init(&dec);
    if (url_decode_buf(t_start, plen, 0, &dec) == 0) {
        req->path = sb_take(&dec);
        req->path_valid = 1;
    } else {
        sb_free(&dec);
        req->path = strndup(t_start, plen);
        req->path_valid = 0;
    }
    if (!req->path) return 500;

    /* Parse header lines */
    const char *p = line_end ? line_end + 1 : end;
    while (p < end) {
        const char *nl = memchr(p, '\n', (size_t)(end - p));
        const char *le = nl ? nl : end;
        const char *ce = le;
        if (ce > p && ce[-1] == '\r') ce--;
        if (ce == p) break;

        if (req->nheaders >= MAX_HEADER_COUNT) return 431;
        const char *colon = memchr(p, ':', (size_t)(ce - p));
        if (!colon || colon == p) return 400;
        for (const char *c = p; c < colon; c++) {
            unsigned char uc = (unsigned char)*c;
            if (uc <= 0x20 || uc >= 0x7f) return 400;
        }
        const char *vs = colon + 1;
        while (vs < ce && (*vs == ' ' || *vs == '\t')) vs++;
        const char *ve = ce;
        while (ve > vs && (ve[-1] == ' ' || ve[-1] == '\t')) ve--;

        char *hname = strndup(p, (size_t)(colon - p));
        char *hval = strndup(vs, (size_t)(ve - vs));
        if (!hname || !hval) {
            free(hname);
            free(hval);
            return 500;
        }
        req->headers[req->nheaders].name = hname;
        req->headers[req->nheaders].value = hval;
        req->nheaders++;

        if (strcasecmp(hname, "Content-Length") == 0) {
            size_t cl = 0;
            if (parse_size_strict(hval, &cl) != 0) return 400;
            if (req->has_content_length && req->content_length != cl) return 400;
            req->has_content_length = 1;
            req->content_length = cl;
        } else if (strcasecmp(hname, "Transfer-Encoding") == 0) {
            if (has_token_ci(hval, "chunked")) req->chunked_in = 1;
        }

        p = nl ? nl + 1 : end;
    }

    if (req->chunked_in && req->has_content_length) return 400;
    http_req_set_max_body(req, req->srv->opts.max_body_bytes);
    return 0;
}

void http_req_set_max_body(HttpReq *req, size_t max_body_bytes)
{
    req->max_body = max_body_bytes;
    req->body_large = !req->chunked_in && req->content_length > max_body_bytes;
}

/* Some clients (curl) ask before they send a body */
static void say_continue(HttpReq *req)
{
    const char *expect = http_req_header(req, "Expect");
    if (!expect || strcasecmp(expect, "100-continue") != 0 || req->http_minor < 1) return;
    if (!req->chunked_in && req->content_length == 0) return;
    sb_puts(&req->write_buf, "HTTP/1.1 100 Continue\r\n\r\n");
    conn_flush(req);
}

/* Consumes chunked body bytes from read_buf[read_off..len].
 * Returns: 1 = body complete, 0 = need more bytes, >1 = HTTP error status (400/500). */
static int feed_chunked_body(HttpReq *req)
{
    size_t max_body = req->max_body;
    while (req->read_off < req->read_buf.len) {
        const char *buf = req->read_buf.data;
        size_t len = req->read_buf.len;

        if (req->ch_state == CH_SIZE) {
            const char *p = buf + req->read_off;
            size_t avail = len - req->read_off;
            const char *nl = memchr(p, '\n', avail);
            if (!nl) {
                if (avail > 1024) return 400;
                return 0;
            }
            const char *le = nl;
            if (le == p || le[-1] != '\r') return 400;
            le--;
            size_t sz = 0;
            int digits = 0;
            const char *c = p;
            while (c < le && *c != ';' && *c != ' ' && *c != '\t') {
                unsigned char uc = (unsigned char)*c;
                size_t d;
                if (uc >= '0' && uc <= '9') d = (size_t)(uc - '0');
                else if (uc >= 'a' && uc <= 'f') d = (size_t)(uc - 'a' + 10);
                else if (uc >= 'A' && uc <= 'F') d = (size_t)(uc - 'A' + 10);
                else return 400;
                if (sz > (SIZE_MAX - d) / 16) return 400;
                sz = sz * 16 + d;
                digits++;
                c++;
            }
            if (digits == 0) return 400;
            req->read_off = (size_t)(nl + 1 - buf);
            if (sz == 0) {
                req->ch_state = CH_TRAILER;
            } else {
                if (sz > max_body || req->body.len > max_body - sz) {
                    req->body_large = 1;
                    sb_free(&req->body);
                }
                req->ch_rem = sz;
                req->ch_state = CH_DATA;
            }
        } else if (req->ch_state == CH_DATA) {
            size_t avail = len - req->read_off;
            size_t take = avail < req->ch_rem ? avail : req->ch_rem;
            if (!req->body_large && sb_append(&req->body, buf + req->read_off, take) != 0) return 500;
            req->read_off += take;
            req->ch_rem -= take;
            if (req->ch_rem == 0) req->ch_state = CH_DATA_CR;
        } else if (req->ch_state == CH_DATA_CR) {
            if (buf[req->read_off] != '\r') return 400;
            req->read_off++;
            req->ch_state = CH_DATA_LF;
        } else if (req->ch_state == CH_DATA_LF) {
            if (buf[req->read_off] != '\n') return 400;
            req->read_off++;
            req->ch_state = CH_SIZE;
        } else if (req->ch_state == CH_TRAILER) {
            const char *p = buf + req->read_off;
            size_t avail = len - req->read_off;
            const char *nl = memchr(p, '\n', avail);
            if (!nl) {
                if (avail > 4096) return 400;
                return 0;
            }
            const char *le = nl;
            if (le == p || le[-1] != '\r') return 400;
            le--;
            req->read_off = (size_t)(nl + 1 - buf);
            if (le == p) {
                req->ch_state = CH_DONE;
                return 1;
            }
        } else {
            return 1;
        }
    }
    return req->ch_state == CH_DONE ? 1 : 0;
}

static void conn_dispatch(HttpReq *req)
{
    HttpServer *srv = req->srv;
    if (req->headers_timer) {
        loop_timer_cancel(srv->loop, req->headers_timer);
        req->headers_timer = 0;
    }
    if (req->request_timer) {
        loop_timer_cancel(srv->loop, req->request_timer);
        req->request_timer = 0;
    }
    /* Free raw read scratch once body is ready */
    sb_free(&req->read_buf);
    req->read_off = 0;

    req->state = CONN_DISPATCHED;
    req->in_cb++;
    srv->in_cb++;
    srv->handler(req, srv->handler_ctx);
    srv->in_cb--;
    req->in_cb--;

    if (req->closed) {
        if (req->in_cb == 0) conn_free(req);
    } else if (req->state == CONN_DISPATCHED) {
        /* Handler neither replied nor held the request: fail safe with 500 */
        send_error_and_close(req, 500, "internal error");
    } else {
        conn_update_events(req);
    }

    if (srv->stopping && srv->in_cb == 0) {
        free(srv);
    }
}

static void conn_process_read(HttpReq *req)
{
    if (req->state == CONN_READ_HEADERS) {
        size_t hdr_end = req->read_off;
        while (hdr_end + 3 < req->read_buf.len && memcmp(req->read_buf.data + hdr_end, "\r\n\r\n", 4) != 0) hdr_end++;
        if (hdr_end + 3 >= req->read_buf.len) {
            req->read_off = hdr_end;
            if (req->read_buf.len > req->srv->opts.max_header_bytes) {
                send_error_and_close(req, 431, "Request Header Fields Too Large");
            }
            return;
        }
        if (hdr_end > req->srv->opts.max_header_bytes) {
            send_error_and_close(req, 431, "Request Header Fields Too Large");
            return;
        }
        if (req->headers_timer) {
            loop_timer_cancel(req->srv->loop, req->headers_timer);
            req->headers_timer = 0;
        }
        int err = parse_request_headers(req, hdr_end);
        if (err != 0) {
            send_error_and_close(req, err, reason_phrase(err));
            return;
        }
        req->read_off = hdr_end + 4;
        req->state = CONN_READ_BODY;
        if (req->srv->opts.on_headers) req->srv->opts.on_headers(req, req->srv->handler_ctx);
        if (!req->closed && req->state == CONN_READ_BODY) say_continue(req);
    }

    if (!req->closed && req->state == CONN_READ_BODY) {
        if (req->chunked_in) {
            int r = feed_chunked_body(req);
            if (r == 1) {
                conn_dispatch(req);
            } else if (r > 1) {
                send_error_and_close(req, r, reason_phrase(r));
            } else if (req->read_off > 4096) {
                size_t rem = req->read_buf.len - req->read_off;
                memmove(req->read_buf.data, req->read_buf.data + req->read_off, rem);
                req->read_buf.len = rem;
                req->read_buf.data[rem] = '\0';
                req->read_off = 0;
            }
        } else {
            size_t avail = req->read_buf.len - req->read_off;
            size_t need = req->content_length - req->body_read;
            size_t take = avail < need ? avail : need;
            if (take > 0) {
                if (!req->body_large && sb_append(&req->body, req->read_buf.data + req->read_off, take) != 0) {
                    send_error_and_close(req, 500, "Out of memory");
                    return;
                }
                req->read_off += take;
                req->body_read += take;
            }
            if (req->body_read >= req->content_length) {
                conn_dispatch(req);
            } else if (req->read_off == req->read_buf.len) {
                sb_clear(&req->read_buf);
                req->read_off = 0;
            }
        }
    }
}

/* ------------------------------------------------------------------ fd & timer callbacks */

static void on_headers_timeout(Loop *loop, void *ctx)
{
    (void)loop;
    HttpReq *req = ctx;
    req->headers_timer = 0;
    if (req->state == CONN_READ_HEADERS) {
        send_error_and_close(req, 408, "Request Timeout");
    }
}

static void on_request_timeout(Loop *loop, void *ctx)
{
    (void)loop;
    HttpReq *req = ctx;
    req->request_timer = 0;
    if (req->state == CONN_READ_HEADERS || req->state == CONN_READ_BODY) {
        send_error_and_close(req, 408, "Request Timeout");
    }
}

static void on_conn_fd(Loop *loop, int fd, int events, void *ctx)
{
    (void)loop;
    (void)fd;
    HttpReq *req = ctx;
    HttpServer *srv = req->srv;
    req->in_cb++;
    srv->in_cb++;

    if ((events & LOOP_WRITE) && !req->closed && req->write_off < req->write_buf.len) {
        if (conn_flush(req) != 0) {
            conn_close(req, 1);
            goto out;
        }
        if (req->closed) goto out;
    }

    if ((events & LOOP_READ) && !req->closed) {
        char buf[8192];
        if (req->state == CONN_READ_HEADERS || req->state == CONN_READ_BODY) {
            for (int n = 0; n < READS_AT_ONCE; n++) {
                ssize_t k = recv(req->fd, buf, sizeof buf, 0);
                if (k > 0) {
                    if (sb_append(&req->read_buf, buf, (size_t)k) != 0) {
                        send_error_and_close(req, 500, "Out of memory");
                        goto out;
                    }
                    conn_process_read(req);
                    if (req->closed || (req->state != CONN_READ_HEADERS && req->state != CONN_READ_BODY)) break;
                    continue;
                }
                if (k == 0) {
                    /* Peer closed before sending a full request */
                    conn_close(req, 0);
                    goto out;
                }
                if (errno == EINTR) continue;
                if (errno == EAGAIN || errno == EWOULDBLOCK) break;
                conn_close(req, 0);
                goto out;
            }
        } else if (req->state == CONN_HELD) {
            /* Held / streaming request: detect client disconnect immediately */
            for (int n = 0; n < READS_AT_ONCE; n++) {
                ssize_t k = recv(req->fd, buf, sizeof buf, 0);
                if (k == 0) {
                    conn_close(req, 1);
                    goto out;
                }
                if (k < 0) {
                    if (errno == EINTR) continue;
                    if (errno == EAGAIN || errno == EWOULDBLOCK) break;
                    conn_close(req, 1);
                    goto out;
                }
                /* Unexpected trailing client bytes ignored on Connection: close */
            }
        }
    }

    if ((events & LOOP_ERR) && !req->closed) {
        conn_close(req, 1);
    }

out:
    srv->in_cb--;
    req->in_cb--;
    if (req->closed && req->in_cb == 0) conn_free(req);
    if (srv->stopping && srv->in_cb == 0) free(srv);
}

static void on_accept_again(Loop *loop, void *ctx)
{
    HttpServer *srv = ctx;
    srv->accept_timer = 0;
    loop_mod_fd(loop, srv->listen_fd, LOOP_READ);
}

static void on_accept(Loop *loop, int listen_fd, int events, void *ctx)
{
    (void)events;
    HttpServer *srv = ctx;
    for (;;) {
        int fd = sock_accept(listen_fd);
        if (fd < 0) {
            if (errno == EINTR || errno == ECONNABORTED) continue;
            if (errno != EAGAIN && errno != EWOULDBLOCK) { /* none left to give it: it waits, and would be ready all the while */
                srv->accept_timer = loop_timer_add(loop, ACCEPT_AGAIN_MS, 0, on_accept_again, srv);
                if (srv->accept_timer) loop_mod_fd(loop, listen_fd, 0);
            }
            break;
        }
        if (srv->stopping || srv->nconns >= MAX_CONNS || sock_setup(fd) != 0) {
            close(fd);
            continue;
        }
        HttpReq *req = calloc(1, sizeof *req);
        if (!req) {
            close(fd);
            continue;
        }
        req->srv = srv;
        req->fd = fd;
        req->state = CONN_READ_HEADERS;
        sb_init(&req->read_buf);
        sb_init(&req->body);
        sb_init(&req->write_buf);

        if (loop_add_fd(loop, fd, LOOP_READ | LOOP_ERR, on_conn_fd, req) != 0) {
            close(fd);
            conn_free(req);
            continue;
        }
        req->next = srv->conns;
        if (srv->conns) srv->conns->prev = req;
        srv->conns = req;
        srv->nconns++;

        if (srv->opts.headers_timeout_ms > 0) {
            req->headers_timer = loop_timer_add(loop, srv->opts.headers_timeout_ms, 0,
                                                on_headers_timeout, req);
        }
        if (srv->opts.request_timeout_ms > 0) {
            req->request_timer = loop_timer_add(loop, srv->opts.request_timeout_ms, 0,
                                                on_request_timeout, req);
        }
    }
}

/* ------------------------------------------------------------------ public server API */

HttpServer *http_server_start_opts(Loop *loop, const char *bind_ip, int port,
                                   const HttpServerOpts *opts,
                                   HttpHandler handler, void *ctx)
{
    if (!loop || !handler || port < 0 || port > 65535) return NULL;
    const char *ip = (bind_ip && bind_ip[0]) ? bind_ip : "127.0.0.1";

    int is_v6 = (strchr(ip, ':') != NULL);
    int fd = sock_new(is_v6 ? AF_INET6 : AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return NULL;

    int on = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &on, sizeof on);
    if (sock_setup(fd) != 0) {
        close(fd);
        return NULL;
    }

    int bound_port = 0;
    if (is_v6) {
        struct sockaddr_in6 a6;
        memset(&a6, 0, sizeof a6);
        a6.sin6_family = AF_INET6;
        a6.sin6_port = htons((uint16_t)port);
        if (inet_pton(AF_INET6, ip, &a6.sin6_addr) != 1 ||
            bind(fd, (struct sockaddr *)&a6, sizeof a6) != 0 ||
            listen(fd, 64) != 0) {
            close(fd);
            return NULL;
        }
        socklen_t al = sizeof a6;
        if (getsockname(fd, (struct sockaddr *)&a6, &al) == 0) bound_port = ntohs(a6.sin6_port);
    } else {
        struct sockaddr_in a4;
        memset(&a4, 0, sizeof a4);
        a4.sin_family = AF_INET;
        a4.sin_port = htons((uint16_t)port);
        if (inet_pton(AF_INET, ip, &a4.sin_addr) != 1 ||
            bind(fd, (struct sockaddr *)&a4, sizeof a4) != 0 ||
            listen(fd, 64) != 0) {
            close(fd);
            return NULL;
        }
        socklen_t al = sizeof a4;
        if (getsockname(fd, (struct sockaddr *)&a4, &al) == 0) bound_port = ntohs(a4.sin_port);
    }

    HttpServer *srv = calloc(1, sizeof *srv);
    if (!srv) {
        close(fd);
        return NULL;
    }
    srv->loop = loop;
    srv->listen_fd = fd;
    srv->port = bound_port;
    srv->handler = handler;
    srv->handler_ctx = ctx;
    srv->opts.max_body_bytes = (opts && opts->max_body_bytes) ? opts->max_body_bytes : DEFAULT_MAX_BODY;
    srv->opts.max_header_bytes = (opts && opts->max_header_bytes) ? opts->max_header_bytes : DEFAULT_MAX_HEADERS;
    srv->opts.headers_timeout_ms = (opts && opts->headers_timeout_ms) ? opts->headers_timeout_ms : DEFAULT_HEADERS_TO_MS;
    srv->opts.request_timeout_ms = (opts && opts->request_timeout_ms) ? opts->request_timeout_ms : DEFAULT_REQUEST_TO_MS;
    srv->opts.on_headers = opts ? opts->on_headers : NULL;

    if (loop_add_fd(loop, fd, LOOP_READ, on_accept, srv) != 0) {
        close(fd);
        free(srv);
        return NULL;
    }
    return srv;
}

HttpServer *http_server_start(Loop *loop, const char *bind_ip, int port,
                              HttpHandler handler, void *ctx)
{
    return http_server_start_opts(loop, bind_ip, port, NULL, handler, ctx);
}

void http_server_set_limits(HttpServer *srv, size_t max_body_bytes,
                            int headers_timeout_ms, int request_timeout_ms)
{
    if (!srv) return;
    if (max_body_bytes > 0) srv->opts.max_body_bytes = max_body_bytes;
    if (headers_timeout_ms > 0) srv->opts.headers_timeout_ms = headers_timeout_ms;
    if (request_timeout_ms > 0) srv->opts.request_timeout_ms = request_timeout_ms;
}

int http_server_port(const HttpServer *srv)
{
    return srv ? srv->port : 0;
}

void http_server_stop(HttpServer *srv)
{
    if (!srv) return;
    srv->stopping = 1;
    if (srv->accept_timer) loop_timer_cancel(srv->loop, srv->accept_timer);
    if (srv->listen_fd >= 0) {
        loop_del_fd(srv->loop, srv->listen_fd);
        close(srv->listen_fd);
        srv->listen_fd = -1;
    }
    while (srv->conns) {
        HttpReq *c = srv->conns;
        conn_close(c, 1);
    }
    if (srv->in_cb == 0) free(srv);
}

/* ------------------------------------------------------------------ request getters */

const char *http_req_method(const HttpReq *req)
{
    return req ? req->method : "";
}

const char *http_req_raw_path(const HttpReq *req)
{
    return (req && req->raw_path) ? req->raw_path : "";
}

const char *http_req_raw_pathname(const HttpReq *req)
{
    return (req && req->raw_pathname) ? req->raw_pathname : "";
}

const char *http_req_path(const HttpReq *req)
{
    return (req && req->path) ? req->path : "";
}

int http_req_path_valid(const HttpReq *req)
{
    return req ? req->path_valid : 0;
}

const char *http_req_query(const HttpReq *req)
{
    return (req && req->query) ? req->query : "";
}

char *http_req_query_param(const HttpReq *req, const char *name)
{
    if (!req || !req->query || !name) return NULL;
    const char *p = req->query;
    while (*p) {
        const char *amp = strchr(p, '&');
        size_t pair_len = amp ? (size_t)(amp - p) : strlen(p);
        const char *eq = memchr(p, '=', pair_len);
        size_t klen = eq ? (size_t)(eq - p) : pair_len;

        StrBuf kb;
        sb_init(&kb);
        int ok = (url_decode_buf(p, klen, 1, &kb) == 0);
        int match = ok && strcmp(kb.data ? kb.data : "", name) == 0;
        sb_free(&kb);

        if (match) {
            StrBuf vb;
            sb_init(&vb);
            if (eq) {
                size_t vlen = pair_len - klen - 1;
                if (url_decode_buf(eq + 1, vlen, 1, &vb) != 0) {
                    sb_free(&vb);
                    /* fallback to raw slice if malformed %XX */
                    return strndup(eq + 1, vlen);
                }
            }
            return sb_take(&vb);
        }
        if (!amp) break;
        p = amp + 1;
    }
    return NULL;
}

const char *http_req_header(const HttpReq *req, const char *name)
{
    if (!req || !name) return NULL;
    for (size_t i = 0; i < req->nheaders; i++) {
        if (strcasecmp(req->headers[i].name, name) == 0) return req->headers[i].value;
    }
    return NULL;
}

const char *http_req_body(const HttpReq *req, size_t *out_len)
{
    if (!req) {
        if (out_len) *out_len = 0;
        return "";
    }
    if (out_len) *out_len = req->body.len;
    return req->body.data ? req->body.data : "";
}

int http_req_body_large(const HttpReq *req)
{
    return req && req->body_large;
}

cJSON *http_req_json(const HttpReq *req)
{
    cJSON *v = req ? js_parse(req->body.data, req->body.len) : NULL;
    return v ? v : cJSON_CreateObject();
}

int http_req_is_open(const HttpReq *req)
{
    return req && !req->closed && req->fd >= 0;
}

Loop *http_req_loop(const HttpReq *req)
{
    return (req && req->srv) ? req->srv->loop : NULL;
}

void http_req_set_mark(HttpReq *req, int mark)
{
    req->mark = mark;
}

int http_req_mark(const HttpReq *req)
{
    return req->mark;
}

/* ------------------------------------------------------------------ responses & hold */

void http_req_hold(HttpReq *req, HttpCloseCb on_close, void *ctx)
{
    if (!req || req->closed) return;
    req->on_close = on_close;
    req->on_close_ctx = ctx;
    if (req->state == CONN_DISPATCHED) req->state = CONN_HELD;
    conn_update_events(req);
}

void http_req_set_on_close(HttpReq *req, HttpCloseCb on_close, void *ctx)
{
    if (!req || req->closed) return;
    req->on_close = on_close;
    req->on_close_ctx = ctx;
}

int http_reply_begin(HttpReq *req, int status, const char *content_type,
                     const char *extra_headers, int64_t content_length)
{
    if (!req || req->closed || req->headers_sent) return -1;
    req->headers_sent = 1;
    if (req->state == CONN_DISPATCHED) req->state = CONN_HELD;

    int no_body = (status >= 100 && status < 200) || status == 204 || status == 304;
    const char *proto = req->http_minor >= 1 ? "HTTP/1.1" : "HTTP/1.0";

    if (sb_printf(&req->write_buf, "%s %d %s\r\n", proto, status, reason_phrase(status)) != 0) {
        conn_close(req, 1);
        return -1;
    }
    if (content_type && content_type[0]) {
        if (sb_printf(&req->write_buf, "Content-Type: %s\r\n", content_type) != 0) {
            conn_close(req, 1);
            return -1;
        }
    }
    if (!no_body) {
        if (content_length >= 0) {
            if (sb_printf(&req->write_buf, "Content-Length: %lld\r\n", (long long)content_length) != 0) {
                conn_close(req, 1);
                return -1;
            }
        } else if (!req->is_head && req->http_minor >= 1) {
            req->chunked_out = 1;
            if (sb_puts(&req->write_buf, "Transfer-Encoding: chunked\r\n") != 0) {
                conn_close(req, 1);
                return -1;
            }
        }
    }
    if (extra_headers && extra_headers[0]) {
        size_t elen = strlen(extra_headers);
        if (sb_append(&req->write_buf, extra_headers, elen) != 0) {
            conn_close(req, 1);
            return -1;
        }
        if (elen < 2 || extra_headers[elen - 2] != '\r' || extra_headers[elen - 1] != '\n') {
            if (sb_puts(&req->write_buf, "\r\n") != 0) {
                conn_close(req, 1);
                return -1;
            }
        }
    }
    if (sb_puts(&req->write_buf, "Connection: close\r\n\r\n") != 0) {
        conn_close(req, 1);
        return -1;
    }

    if (conn_flush(req) != 0) {
        conn_close(req, 1);
        return -1;
    }
    return 0;
}

int http_reply_write(HttpReq *req, const void *data, size_t len)
{
    if (!req || req->closed || !req->headers_sent || req->state == CONN_FINISHING) return -1;
    if (len == 0 || req->is_head) return 0;
    if (!data) return -1;

    size_t pending = req->write_buf.len - req->write_off;
    if (pending + len > MAX_WRITE_BUF) {
        conn_close(req, 1);
        return -1;
    }

    if (req->chunked_out) {
        if (sb_printf(&req->write_buf, "%zx\r\n", len) != 0 ||
            sb_append(&req->write_buf, data, len) != 0 ||
            sb_puts(&req->write_buf, "\r\n") != 0) {
            conn_close(req, 1);
            return -1;
        }
    } else {
        if (sb_append(&req->write_buf, data, len) != 0) {
            conn_close(req, 1);
            return -1;
        }
    }

    if (conn_flush(req) != 0) {
        conn_close(req, 1);
        return -1;
    }
    return 0;
}

int http_reply_end(HttpReq *req)
{
    if (!req || req->closed || !req->headers_sent || req->state == CONN_FINISHING) return -1;
    /* Caller finished replying cleanly; do not invoke disconnect callback after this */
    req->on_close = NULL;
    req->on_close_ctx = NULL;

    req->in_cb++;
    int rc = 0;
    if (req->chunked_out && !req->is_head) {
        if (sb_puts(&req->write_buf, "0\r\n\r\n") != 0) {
            conn_close(req, 0);
            rc = -1;
            goto out;
        }
    }
    req->state = CONN_FINISHING;
    if (conn_flush(req) != 0) {
        conn_close(req, 0);
        rc = -1;
        goto out;
    }
    if (!req->closed && req->write_off < req->write_buf.len && !req->write_timer) {
        req->write_timer = loop_timer_add(req->srv->loop, WRITE_IDLE_TO_MS, 0,
                                          on_write_timeout, req);
    }

out:
    req->in_cb--;
    if (req->closed && req->in_cb == 0) conn_free(req);
    return rc;
}

void http_reply_abort(HttpReq *req)
{
    if (!req || req->closed) return;
    req->on_close = NULL;
    req->on_close_ctx = NULL;
    conn_close(req, 0);
}

int http_reply(HttpReq *req, int status, const char *content_type,
               const char *extra_headers, const void *data, size_t len)
{
    if (!req || req->closed || req->headers_sent) return -1;
    /* Caller is delivering a complete reply: clear hold callback up front */
    req->on_close = NULL;
    req->on_close_ctx = NULL;

    int no_body = (status >= 100 && status < 200) || status == 204 || status == 304;
    if (http_reply_begin(req, status, content_type, extra_headers,
                         no_body ? 0 : (int64_t)len) != 0) {
        return -1;
    }
    if (!no_body && len > 0 && data && !req->is_head) {
        if (http_reply_write(req, data, len) != 0) return -1;
    }
    return http_reply_end(req);
}

int http_reply_json(HttpReq *req, int status, const cJSON *json)
{
    char *s = json ? cJSON_PrintUnformatted(json) : strdup("null");
    if (!s) return http_reply(req, 500, "application/json", NULL, "{\"returnValue\":false}", 21);
    int rc = http_reply(req, status, "application/json", NULL, s, strlen(s));
    free(s);
    return rc;
}

int http_reply_json_str(HttpReq *req, int status, const char *json_str)
{
    const char *s = json_str ? json_str : "null";
    return http_reply(req, status, "application/json", NULL, s, strlen(s));
}

int http_reply_text(HttpReq *req, int status, const char *content_type, const char *text)
{
    const char *s = text ? text : "";
    return http_reply(req, status, content_type ? content_type : "text/plain; charset=utf-8",
                      NULL, s, strlen(s));
}

int http_reply_empty(HttpReq *req, int status)
{
    return http_reply(req, status, NULL, NULL, "", 0);
}

/* ------------------------------------------------------------------ auth / origin helpers */

/* Matches /^(127\.0\.0\.1|localhost)(:\d+)?$/ exactly. */
int http_is_local_host(const char *host)
{
    if (!host) return 0;
    const char *rest = NULL;
    if (strncmp(host, "127.0.0.1", 9) == 0) rest = host + 9;
    else if (strncmp(host, "localhost", 9) == 0) rest = host + 9;
    else return 0;

    if (*rest == '\0') return 1;
    if (*rest != ':') return 0;
    rest++;
    if (!isdigit((unsigned char)*rest)) return 0;
    while (*rest) {
        if (!isdigit((unsigned char)*rest)) return 0;
        rest++;
    }
    return 1;
}

int http_has_origin(const HttpReq *req)
{
    const char *origin = http_req_header(req, "Origin");
    return origin != NULL && origin[0] != '\0';
}

int http_token_eq(const char *got, const char *want)
{
    if (!got || !want || !want[0]) return 0;
    return const_time_eq(got, strlen(got), want, strlen(want));
}

int http_req_is_local(const HttpReq *req)
{
    return http_is_local_host(http_req_header(req, "Host")) && !http_has_origin(req);
}

int http_req_token_eq(const HttpReq *req, const char *want)
{
    return http_token_eq(http_req_header(req, "X-Homeplus-Token"), want);
}

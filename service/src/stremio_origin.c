/* Home+ native service: Stremio Origin (tv.stremioorigin.app) launch links and
 * non-blocking RFC 6455 WebSocket receiver client on loop.h. */
#include "stremio_origin.h"

#include <arpa/inet.h>
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#include "js.h"
#include "lang.h"
#include "luna_bus.h"
#include "util.h"

#ifndef MSG_NOSIGNAL
#define MSG_NOSIGNAL 0
#endif

#define APPMGR              "luna://com.webos.applicationManager"
#define WS_GUID             "258EAFA5-E914-47DA-95CA-C5AB0DC85B11"
#define DEFAULT_HOST        "127.0.0.1"
#define DEFAULT_PORT        8765
#define DEFAULT_REACH_MS    20000
#define DEFAULT_CLOSE_MS    8000
#define CODE_TTL_MS         120000
#define UPGRADE_TIMEOUT_MS  3000
#define HEADER_MAX_BYTES    65536
#define LINK_MAX_LEN        400
#define MAX_FRAME_PAYLOAD   65535

enum {
    WS_CONNECTING = 0,
    WS_UPGRADING  = 1,
    WS_OPEN       = 2,
    WS_CLOSED     = 3
};

enum {
    HELLO_FAILED = 0,
    HELLO_OK     = 1,
    HELLO_DENIED = -1
};

typedef struct WsConn WsConn;
typedef struct WsWaiter WsWaiter;
typedef struct ReachOp ReachOp;
typedef struct HelloOp HelloOp;
typedef struct PairOp PairOp;
typedef struct CodeOp CodeOp;
typedef struct PlayOp PlayOp;
typedef struct TakesLinksOp TakesLinksOp;
typedef struct ClosedOp ClosedOp;

typedef int (*WsMatchFn)(const cJSON *msg, void *ctx);
typedef void (*WsWaitCb)(const cJSON *msg, void *ctx);
typedef void (*WsOpenCb)(WsConn *c, int ok, void *ctx);

struct WsWaiter {
    uint64_t id;
    WsConn *conn;
    WsMatchFn match;
    WsWaitCb cb;
    void *ctx;
    LoopTimerId timer;
    uint64_t born; /* the read being handled when it began to wait */
    struct WsWaiter *next;
};

struct WsConn {
    StremioOrigin *so;
    Loop *loop;
    int fd;
    int state;
    int authed;
    int close_after_write;
    int refcount;
    char expected_accept[64];
    StrBuf inbuf;
    StrBuf outbuf;
    LoopTimerId upgrade_timer;
    WsOpenCb on_open;
    void *open_ctx;
    WsWaiter *waits;
    uint64_t next_waiter_id;
    uint64_t reads; /* how many times the socket has been read */
};

struct StremioOrigin {
    Loop *loop;
    int destroying;

    WsConn *link;          /* persistent connection while app runs (owns 1 ref) */
    WsConn *pairing_conn;  /* borrowed pointer (must be link or open conn; cleared on ws_close) */
    int64_t pairing_at;
    uint64_t pairing_gen;

    int asking;
    uint64_t asked;

    /* Active async operations tracked for clean teardown in stremio_origin_free() */
    ReachOp *reach_ops;
    HelloOp *hello_ops;
    PairOp *pair_ops;
    CodeOp *code_ops;
    PlayOp *play_ops;
    TakesLinksOp *takes_ops;
    ClosedOp *closed_ops;
};

/* ------------------------------------------------------------------ config & env helpers */

static int64_t reach_timeout_ms(void)
{
    int64_t v = env_i64("HOMEPLUS_STREMIO_ORIGIN_REACH_MS", DEFAULT_REACH_MS);
    return v > 0 ? v : DEFAULT_REACH_MS;
}

static int64_t close_timeout_ms(void)
{
    int64_t v = env_i64("HOMEPLUS_STREMIO_ORIGIN_CLOSE_MS", DEFAULT_CLOSE_MS);
    return v > 0 ? v : DEFAULT_CLOSE_MS;
}

static void receiver_endpoint(char *host_out, size_t hcap, int *port_out)
{
    const char *spec = env_str("HOMEPLUS_STREMIO_ORIGIN", "127.0.0.1:8765");
    const char *colon = strchr(spec, ':');
    if (!colon) {
        snprintf(host_out, hcap, "%s", spec[0] ? spec : DEFAULT_HOST);
        *port_out = DEFAULT_PORT;
        return;
    }
    size_t hlen = (size_t)(colon - spec);
    if (hlen == 0 || hlen >= hcap) {
        snprintf(host_out, hcap, "%s", DEFAULT_HOST);
    } else {
        memcpy(host_out, spec, hlen);
        host_out[hlen] = '\0';
    }
    int p = atoi(colon + 1);
    *port_out = (p > 0 && p <= 65535) ? p : DEFAULT_PORT;
}

static int read_saved_token(char *out, size_t cap)
{
    if (out && cap) out[0] = '\0';
    cJSON *cfg = config_read();
    if (!cfg) return 0;
    const char *tok = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(cfg, "stremioOriginToken"));
    int has = (tok && tok[0] != '\0');
    if (has && out && cap) snprintf(out, cap, "%s", tok);
    cJSON_Delete(cfg);
    return has;
}

static int is_valid_token_hex32(const char *s)
{
    if (!s || strlen(s) != 32) return 0;
    for (int i = 0; i < 32; i++) {
        char c = s[i];
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) return 0;
    }
    return 1;
}

/* ------------------------------------------------------------------ RFC 6455 WebSocket */

static void ws_ref(WsConn *c)
{
    if (c) c->refcount++;
}

static void ws_unref(WsConn *c)
{
    if (!c) return;
    c->refcount--;
    if (c->refcount > 0) return;
    sb_free(&c->inbuf);
    sb_free(&c->outbuf);
    free(c);
}

static void ws_update_events(WsConn *c)
{
    if (!c || c->fd < 0 || c->state == WS_CLOSED) return;
    int ev = LOOP_READ;
    if (c->state == WS_CONNECTING || c->outbuf.len > 0) ev |= LOOP_WRITE;
    loop_mod_fd(c->loop, c->fd, ev);
}

static void ws_close(WsConn *c)
{
    if (!c || c->state == WS_CLOSED) return;
    ws_ref(c);
    c->state = WS_CLOSED;

    if (c->upgrade_timer) {
        loop_timer_cancel(c->loop, c->upgrade_timer);
        c->upgrade_timer = 0;
    }
    if (c->fd >= 0) {
        loop_del_fd(c->loop, c->fd);
        close(c->fd);
        c->fd = -1;
    }

    int drop_link_ref = 0;
    if (c->so) {
        if (c->so->link == c) {
            c->so->link = NULL;
            drop_link_ref = 1;
        }
        if (c->so->pairing_conn == c) {
            c->so->pairing_conn = NULL;
            c->so->pairing_gen++;
        }
    }

    WsOpenCb open_cb = c->on_open;
    void *open_ctx = c->open_ctx;
    c->on_open = NULL;
    c->open_ctx = NULL;
    if (open_cb) open_cb(c, 0, open_ctx);

    /* One at a time off the list, so a callback can still call off another's wait; none can be added now. */
    while (c->waits) {
        WsWaiter *w = c->waits;
        c->waits = w->next;
        if (w->timer) loop_timer_cancel(c->loop, w->timer);
        WsWaitCb cb = w->cb;
        void *wctx = w->ctx;
        free(w);
        if (cb) cb(NULL, wctx);
    }

    if (drop_link_ref) c->refcount--; /* (this function's own still holds it) */
    ws_unref(c);
}

static int ws_flush_out(WsConn *c)
{
    if (!c || c->fd < 0 || c->state == WS_CLOSED) return -1;
    while (c->outbuf.len > 0) {
        ssize_t n = send(c->fd, c->outbuf.data, c->outbuf.len, MSG_NOSIGNAL);
        if (n < 0 && errno == EINTR) continue;
        if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) break;
        if (n <= 0) {
            ws_close(c);
            return -1;
        }
        size_t sent = (size_t)n;
        if (sent < c->outbuf.len) {
            memmove(c->outbuf.data, c->outbuf.data + sent, c->outbuf.len - sent);
        }
        c->outbuf.len -= sent;
        c->outbuf.data[c->outbuf.len] = '\0';
    }
    if (c->outbuf.len == 0 && c->close_after_write) {
        ws_close(c);
        return -1; /* (gone: the caller mustn't look at it again) */
    }
    ws_update_events(c);
    return 0;
}

/* Masked RFC 6455 client frame (<= 65535 bytes). */
static int ws_send_frame(WsConn *c, uint8_t opcode, const void *payload, size_t len)
{
    if (!c || c->state != WS_OPEN || len > MAX_FRAME_PAYLOAD) return -1;

    uint8_t head[4];
    size_t hlen = 0;
    head[0] = (uint8_t)(0x80 | (opcode & 0x0f));
    if (len < 126) {
        head[1] = (uint8_t)(0x80 | len);
        hlen = 2;
    } else {
        head[1] = 0x80 | 126;
        head[2] = (uint8_t)((len >> 8) & 0xff);
        head[3] = (uint8_t)(len & 0xff);
        hlen = 4;
    }

    unsigned char mask[4];
    if (random_bytes(mask, sizeof mask) != 0) return -1;

    if (sb_reserve(&c->outbuf, hlen + 4 + len) != 0) return -1;
    if (sb_append(&c->outbuf, head, hlen) != 0) return -1;
    if (sb_append(&c->outbuf, mask, 4) != 0) return -1;

    const uint8_t *src = payload;
    for (size_t i = 0; i < len; i++) {
        uint8_t masked = src[i] ^ mask[i & 3];
        if (sb_putc(&c->outbuf, (char)masked) != 0) return -1;
    }
    return ws_flush_out(c);
}

static int ws_send_json(WsConn *c, const cJSON *obj)
{
    if (!c || c->state != WS_OPEN || !obj) return -1;
    char *s = cJSON_PrintUnformatted(obj);
    if (!s) return -1;
    int rc = ws_send_frame(c, 1, s, strlen(s));
    free(s);
    return rc;
}

static void ws_waiter_unlink(WsConn *c, WsWaiter *target)
{
    WsWaiter **pp = &c->waits;
    while (*pp) {
        if (*pp == target) {
            *pp = target->next;
            return;
        }
        pp = &(*pp)->next;
    }
}

/* (at the tail: they're answered in the order they began to wait) */
static void ws_waiter_append(WsConn *c, WsWaiter *w)
{
    WsWaiter **pp = &c->waits;
    while (*pp) pp = &(*pp)->next;
    *pp = w;
}

static void ws_waiter_timeout(Loop *loop, void *ctx)
{
    (void)loop;
    WsWaiter *w = ctx;
    WsConn *c = w->conn;
    w->timer = 0;
    ws_waiter_unlink(c, w);
    WsWaitCb cb = w->cb;
    void *wctx = w->ctx;
    free(w);
    ws_ref(c);
    if (cb) cb(NULL, wctx);
    ws_unref(c);
}

static WsWaiter *ws_wait_add(WsConn *c, WsMatchFn match, int64_t timeout_ms, WsWaitCb cb, void *ctx)
{
    if (!c || c->state != WS_OPEN) return NULL;
    WsWaiter *w = calloc(1, sizeof *w);
    if (!w) return NULL;
    w->id = ++c->next_waiter_id;
    w->born = c->reads;
    w->conn = c;
    w->match = match;
    w->cb = cb;
    w->ctx = ctx;
    w->timer = loop_timer_add(c->loop, timeout_ms, 0, ws_waiter_timeout, w);
    if (!w->timer) {
        free(w);
        return NULL;
    }
    ws_waiter_append(c, w);
    return w;
}

static void ws_wait_cancel(WsConn *c, WsWaiter *w)
{
    if (!c || !w) return;
    WsWaiter **pp = &c->waits;
    while (*pp) {
        if (*pp == w) {
            *pp = w->next;
            if (w->timer) loop_timer_cancel(c->loop, w->timer);
            free(w);
            return;
        }
        pp = &(*pp)->next;
    }
}

static WsWaiter *ws_find_waiter(WsConn *c, uint64_t id)
{
    for (WsWaiter *w = c->waits; w; w = w->next) {
        if (w->id == id) return w;
    }
    return NULL;
}

static void ws_dispatch_json(WsConn *c, const cJSON *msg)
{
    /* Snapshot active waiter IDs so additions/removals during callbacks stay safe. */
    size_t count = 0;
    for (WsWaiter *w = c->waits; w; w = w->next) count++;
    if (count == 0) return;

    uint64_t stack_ids[16];
    uint64_t *ids = stack_ids;
    if (count > 16) {
        ids = malloc(count * sizeof *ids);
        if (!ids) return;
    }
    size_t idx = 0;
    for (WsWaiter *w = c->waits; w; w = w->next) ids[idx++] = w->id;

    for (size_t i = 0; i < idx; i++) {
        if (c->state != WS_OPEN) break;
        WsWaiter *w = ws_find_waiter(c, ids[i]);
        /* one that began to wait while this read's frames were being handled gets the next read's */
        if (!w || w->born == c->reads) continue;
        if (w->match && !w->match(msg, w->ctx)) continue;
        ws_waiter_unlink(c, w);
        if (w->timer) loop_timer_cancel(c->loop, w->timer);
        WsWaitCb cb = w->cb;
        void *wctx = w->ctx;
        free(w);
        if (cb) cb(msg, wctx);
    }

    if (ids != stack_ids) free(ids);
}

static void ws_process_frames(WsConn *c)
{
    while (c->state == WS_OPEN && c->inbuf.len >= 2) {
        const uint8_t *b = (const uint8_t *)c->inbuf.data;
        uint8_t b0 = b[0];
        size_t n = b[1] & 0x7f;
        size_t at = 2;
        if (n == 126) {
            if (c->inbuf.len < 4) break;
            n = ((size_t)b[2] << 8) | (size_t)b[3];
            at = 4;
        } else if (n == 127) {
            /* Reject 64-bit length frames (>64 KB). */
            ws_close(c);
            return;
        }
        if (c->inbuf.len < at + n) break;

        uint8_t op = b0 & 0x0f;
        char *payload = NULL;
        if (n > 0) {
            payload = malloc(n + 1);
            if (!payload) {
                ws_close(c);
                return;
            }
            memcpy(payload, c->inbuf.data + at, n);
            payload[n] = '\0';
        }

        size_t rem = c->inbuf.len - (at + n);
        if (rem > 0) memmove(c->inbuf.data, c->inbuf.data + at + n, rem);
        c->inbuf.len = rem;
        c->inbuf.data[rem] = '\0';

        if (op == 9) {
            /* Ping -> auto-reply Pong with identical payload */
            ws_send_frame(c, 10, payload ? payload : "", n);
        } else if (op == 8) {
            /* Close -> echo close (first <= 2 status bytes) and disconnect */
            size_t clen = n > 2 ? 2 : n;
            c->close_after_write = 1;
            ws_send_frame(c, 8, payload ? payload : "", clen);
            if (c->state == WS_OPEN && c->outbuf.len == 0) {
                ws_close(c);
            }
        } else if (op == 1 && c->waits && payload) {
            /* as JSON.parse: nothing after the value */
            cJSON *m = js_parse(payload, n);
            if (m && cJSON_IsObject(m)) {
                ws_dispatch_json(c, m);
            }
            cJSON_Delete(m);
        }
        free(payload);
    }
}

static void ws_on_upgrade_timeout(Loop *loop, void *ctx)
{
    (void)loop;
    WsConn *c = ctx;
    c->upgrade_timer = 0;
    ws_close(c);
}

static const char *find_crlfcrlf(const char *buf, size_t len)
{
    if (!buf || len < 4) return NULL;
    for (size_t i = 0; i + 3 < len; i++) {
        if (buf[i] == '\r' && buf[i + 1] == '\n' &&
            buf[i + 2] == '\r' && buf[i + 3] == '\n') {
            return buf + i;
        }
    }
    return NULL;
}

static void ws_on_fd_event(Loop *loop, int fd, int events, void *ctx)
{
    (void)loop;
    (void)fd;
    WsConn *c = ctx;
    ws_ref(c);

    if (c->state == WS_CONNECTING) {
        int err = 0;
        socklen_t elen = sizeof err;
        if (getsockopt(c->fd, SOL_SOCKET, SO_ERROR, &err, &elen) < 0 || err != 0 || (events & LOOP_ERR)) {
            ws_close(c);
            ws_unref(c);
            return;
        }
        struct sockaddr_storage peer;
        socklen_t plen = sizeof peer;
        if (!(events & LOOP_WRITE) && getpeername(c->fd, (struct sockaddr *)&peer, &plen) < 0) {
            ws_close(c);
            ws_unref(c);
            return;
        }
        c->state = WS_UPGRADING;
        if (ws_flush_out(c) < 0) {
            ws_unref(c);
            return;
        }
        ws_unref(c);
        return;
    }

    if (events & LOOP_WRITE) {
        if (ws_flush_out(c) < 0 || c->state == WS_CLOSED) {
            ws_unref(c);
            return;
        }
    }

    if (events & (LOOP_READ | LOOP_ERR)) {
        char chunk[4096];
        for (;;) {
            ssize_t r = recv(c->fd, chunk, sizeof chunk, 0);
            if (r < 0 && errno == EINTR) continue;
            if (r < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) break;
            if (r <= 0) {
                ws_close(c);
                ws_unref(c);
                return;
            }
            c->reads++; /* (each: the app may have answered what the one before made us say) */
            if (sb_append(&c->inbuf, chunk, (size_t)r) != 0) {
                ws_close(c);
                ws_unref(c);
                return;
            }
            if (c->state == WS_UPGRADING) {
                /* the upgrade's limit is on quiet, as a socket's timeout is */
                loop_timer_cancel(c->loop, c->upgrade_timer);
                c->upgrade_timer = loop_timer_add(c->loop, UPGRADE_TIMEOUT_MS, 0, ws_on_upgrade_timeout, c);
                const char *sep = find_crlfcrlf(c->inbuf.data, c->inbuf.len);
                if (!sep) {
                    if (c->inbuf.len > HEADER_MAX_BYTES) {
                        ws_close(c);
                        ws_unref(c);
                        return;
                    }
                    continue;
                }
                size_t hlen = (size_t)(sep - c->inbuf.data);
                char *head = malloc(hlen + 1);
                if (!head) {
                    ws_close(c);
                    ws_unref(c);
                    return;
                }
                memcpy(head, c->inbuf.data, hlen);
                head[hlen] = '\0';

                int ok = (strncmp(head, "HTTP/1.1 101 ", 13) == 0 &&
                          strstr(head, c->expected_accept) != NULL);
                free(head);
                if (!ok) {
                    ws_close(c);
                    ws_unref(c);
                    return;
                }

                size_t rem = c->inbuf.len - (hlen + 4);
                if (rem > 0) memmove(c->inbuf.data, sep + 4, rem);
                c->inbuf.len = rem;
                c->inbuf.data[rem] = '\0';

                if (c->upgrade_timer) {
                    loop_timer_cancel(c->loop, c->upgrade_timer);
                    c->upgrade_timer = 0;
                }
                c->state = WS_OPEN;

                WsOpenCb open_cb = c->on_open;
                void *open_ctx = c->open_ctx;
                c->on_open = NULL;
                c->open_ctx = NULL;
                if (open_cb) open_cb(c, 1, open_ctx);
                if (c->state != WS_OPEN) {
                    ws_unref(c);
                    return;
                }
            }
            if (c->state == WS_OPEN) {
                ws_process_frames(c);
                if (c->state != WS_OPEN) {
                    ws_unref(c);
                    return;
                }
            }
        }
    }

    ws_unref(c);
}

static WsConn *ws_open(StremioOrigin *so, WsOpenCb on_open, void *open_ctx)
{
    char host[128];
    int port = DEFAULT_PORT;
    receiver_endpoint(host, sizeof host, &port);

    struct sockaddr_storage ss;
    socklen_t sslen = 0;
    int family = AF_INET;
    memset(&ss, 0, sizeof ss);

    struct sockaddr_in *sin4 = (struct sockaddr_in *)&ss;
    if (inet_pton(AF_INET, host, &sin4->sin_addr) == 1) {
        sin4->sin_family = AF_INET;
        sin4->sin_port = htons((uint16_t)port);
        sslen = sizeof *sin4;
        family = AF_INET;
    } else {
        struct sockaddr_in6 *sin6 = (struct sockaddr_in6 *)&ss;
        if (inet_pton(AF_INET6, host, &sin6->sin6_addr) == 1) {
            sin6->sin6_family = AF_INET6;
            sin6->sin6_port = htons((uint16_t)port);
            sslen = sizeof *sin6;
            family = AF_INET6;
        } else {
            struct addrinfo hints, *res = NULL;
            memset(&hints, 0, sizeof hints);
            hints.ai_socktype = SOCK_STREAM;
            char pstr[16];
            snprintf(pstr, sizeof pstr, "%d", port);
            if (getaddrinfo(host, pstr, &hints, &res) != 0 || !res) return NULL;
            if (res->ai_addrlen > sizeof ss) {
                freeaddrinfo(res);
                return NULL;
            }
            memcpy(&ss, res->ai_addr, res->ai_addrlen);
            sslen = (socklen_t)res->ai_addrlen;
            family = res->ai_family;
            freeaddrinfo(res);
        }
    }

    int fd = socket(family, SOCK_STREAM, 0);
    if (fd < 0) return NULL;
    (void)fcntl(fd, F_SETFD, FD_CLOEXEC);
    int fl = fcntl(fd, F_GETFL, 0);
    if (fl < 0 || fcntl(fd, F_SETFL, fl | O_NONBLOCK) < 0) {
        close(fd);
        return NULL;
    }
    int one = 1;
    (void)setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
#ifdef SO_NOSIGPIPE
    (void)setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof one);
#endif

    int rc = connect(fd, (struct sockaddr *)&ss, sslen);
    if (rc < 0 && errno != EINPROGRESS) {
        close(fd);
        return NULL;
    }

    unsigned char key_raw[16];
    if (random_bytes(key_raw, sizeof key_raw) != 0) {
        close(fd);
        return NULL;
    }
    char *key_b64 = base64_encode(key_raw, sizeof key_raw);
    if (!key_b64) {
        close(fd);
        return NULL;
    }

    char concat[128];
    snprintf(concat, sizeof concat, "%s%s", key_b64, WS_GUID);
    unsigned char digest[20];
    sha1_bytes(concat, strlen(concat), digest);
    char *accept_b64 = base64_encode(digest, sizeof digest);
    if (!accept_b64) {
        free(key_b64);
        close(fd);
        return NULL;
    }

    WsConn *c = calloc(1, sizeof *c);
    if (!c) {
        free(key_b64);
        free(accept_b64);
        close(fd);
        return NULL;
    }
    c->so = so;
    c->loop = so->loop;
    c->fd = fd;
    c->state = (rc == 0) ? WS_UPGRADING : WS_CONNECTING;
    c->refcount = 1; /* caller's reference */
    sb_init(&c->inbuf);
    sb_init(&c->outbuf);
    snprintf(c->expected_accept, sizeof c->expected_accept, "%s", accept_b64);
    c->on_open = on_open;
    c->open_ctx = open_ctx;

    int fmt_ok = (sb_printf(&c->outbuf,
                            "GET / HTTP/1.1\r\n"
                            "Host: %s:%d\r\n"
                            "Upgrade: websocket\r\n"
                            "Connection: Upgrade\r\n"
                            "Sec-WebSocket-Key: %s\r\n"
                            "Sec-WebSocket-Version: 13\r\n\r\n",
                            host, port, key_b64) == 0);
    free(key_b64);
    free(accept_b64);

    if (!fmt_ok) {
        close(fd);
        c->fd = -1;
        ws_unref(c);
        return NULL;
    }

    c->upgrade_timer = loop_timer_add(c->loop, UPGRADE_TIMEOUT_MS, 0, ws_on_upgrade_timeout, c);
    if (!c->upgrade_timer ||
        loop_add_fd(c->loop, c->fd, LOOP_READ | LOOP_WRITE, ws_on_fd_event, c) < 0) {
        if (c->upgrade_timer) loop_timer_cancel(c->loop, c->upgrade_timer);
        close(fd);
        c->fd = -1;
        ws_unref(c);
        return NULL;
    }

    return c;
}

/* ------------------------------------------------------------------ reach() helper */

typedef void (*ReachCb)(WsConn *c, void *ctx);

struct ReachOp {
    StremioOrigin *so;
    StremioOriginWantedFn wanted;
    void *wanted_ctx;
    ReachCb cb;
    void *ctx;
    int64_t until_ms;
    WsConn *connecting;
    LoopTimerId retry_timer;
    struct ReachOp **handle; /* the caller's, cleared before its callback */
    struct ReachOp *next;
};

static void reach_unlink(ReachOp *op)
{
    ReachOp **pp = &op->so->reach_ops;
    while (*pp) {
        if (*pp == op) {
            *pp = op->next;
            return;
        }
        pp = &(*pp)->next;
    }
}

static void reach_cleanup(ReachOp *op)
{
    reach_unlink(op);
    if (op->retry_timer) {
        loop_timer_cancel(op->so->loop, op->retry_timer);
        op->retry_timer = 0;
    }
    if (op->connecting) {
        WsConn *c = op->connecting;
        op->connecting = NULL;
        c->on_open = NULL;
        c->open_ctx = NULL;
        ws_close(c);
        ws_unref(c);
    }
}

static void reach_finish(ReachOp *op, WsConn *c)
{
    ReachCb cb = op->cb;
    void *ctx = op->ctx;
    if (op->handle) *op->handle = NULL;
    reach_cleanup(op);
    free(op);
    if (cb) cb(c, ctx);
}

static int reach_wanted(const ReachOp *op)
{
    return !op->wanted || op->wanted(op->wanted_ctx);
}

static void reach_attempt(ReachOp *op);

static void reach_on_retry_timer(Loop *loop, void *ctx)
{
    (void)loop;
    ReachOp *op = ctx;
    op->retry_timer = 0;
    if (op->so->link && op->so->link->state == WS_OPEN) {
        reach_finish(op, op->so->link);
        return;
    }
    reach_attempt(op);
}

static void reach_on_open(WsConn *c, int ok, void *ctx)
{
    ReachOp *op = ctx;
    StremioOrigin *so = op->so;
    /* Detach connecting ref from op (we hold local ref until end of function). */
    WsConn *owned = op->connecting;
    op->connecting = NULL;

    if (ok && c->state == WS_OPEN) {
        if (so->link && so->link->state == WS_OPEN && so->link != c) {
            /* Another caller already opened the persistent link; keep that single connection. */
            ws_close(c);
            if (owned) ws_unref(owned);
            reach_finish(op, so->link);
            return;
        }
        /* Transfer ownership of this ref to so->link (if owned is NULL because ws_open didn't
         * return yet, ref it so so->link owns 1 ref). */
        if (owned) {
            so->link = owned;
        } else {
            ws_ref(c);
            so->link = c;
        }
        reach_finish(op, so->link);
        return;
    }

    if (owned) ws_unref(owned);

    if (clock_now_ms() > op->until_ms || !reach_wanted(op)) {
        reach_finish(op, NULL);
        return;
    }
    op->retry_timer = loop_timer_add(so->loop, 500, 0, reach_on_retry_timer, op);
    if (!op->retry_timer) reach_finish(op, NULL);
}

static void reach_attempt(ReachOp *op)
{
    StremioOrigin *so = op->so;
    if (so->link && so->link->state == WS_OPEN) {
        reach_finish(op, so->link);
        return;
    }
    WsConn *c = ws_open(so, reach_on_open, op);
    if (!c) {
        /* Immediate connect error (or sync failure during ws_open). If op is still in list, retry. */
        int still_alive = 0;
        for (ReachOp *p = so->reach_ops; p; p = p->next) {
            if (p == op) { still_alive = 1; break; }
        }
        if (!still_alive) return;
        if (clock_now_ms() > op->until_ms || !reach_wanted(op)) {
            reach_finish(op, NULL);
            return;
        }
        op->retry_timer = loop_timer_add(so->loop, 500, 0, reach_on_retry_timer, op);
        if (!op->retry_timer) reach_finish(op, NULL);
        return;
    }
    /* ws_open returns caller's 1 ref; store it on op->connecting. */
    op->connecting = c;
}

/* The connection, opened if it isn't. cb may run before this returns, and may free its caller: *handle is
 * written first, never after. */
static void reach_start(StremioOrigin *so, StremioOriginWantedFn wanted, void *wanted_ctx,
                        ReachCb cb, void *ctx, ReachOp **handle)
{
    if (so->link && so->link->state == WS_OPEN) {
        if (cb) cb(so->link, ctx);
        return;
    }
    ReachOp *op = calloc(1, sizeof *op);
    if (!op) {
        if (cb) cb(NULL, ctx);
        return;
    }
    op->so = so;
    op->wanted = wanted;
    op->wanted_ctx = wanted_ctx;
    op->cb = cb;
    op->ctx = ctx;
    op->until_ms = clock_now_ms() + reach_timeout_ms();
    op->handle = handle;
    if (handle) *handle = op;
    op->next = so->reach_ops;
    so->reach_ops = op;
    reach_attempt(op);
}

/* ------------------------------------------------------------------ hello() helper */

typedef void (*HelloCb)(int result, void *ctx);

struct HelloOp {
    StremioOrigin *so;
    WsConn *conn;
    WsWaiter *waiter;
    /* (nobody else keeps a HelloOp: its answer may come before hello_start returns) */
    HelloCb cb;
    void *ctx;
    struct HelloOp *next;
};

static void hello_unlink(HelloOp *op)
{
    HelloOp **pp = &op->so->hello_ops;
    while (*pp) {
        if (*pp == op) {
            *pp = op->next;
            return;
        }
        pp = &(*pp)->next;
    }
}

static int match_hello_reply(const cJSON *msg, void *ctx)
{
    (void)ctx;
    const char *t = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(msg, "t"));
    return t && (strcmp(t, "ready") == 0 || strcmp(t, "denied") == 0);
}

static void hello_on_msg(const cJSON *msg, void *ctx)
{
    HelloOp *op = ctx;
    StremioOrigin *so = op->so;
    WsConn *c = op->conn;
    HelloCb cb = op->cb;
    void *uctx = op->ctx;
    op->waiter = NULL;
    hello_unlink(op);
    free(op);

    int res = HELLO_FAILED;
    if (msg) {
        const char *t = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(msg, "t"));
        if (t && strcmp(t, "ready") == 0) {
            c->authed = 1;
            res = HELLO_OK;
        } else if (t && strcmp(t, "denied") == 0) {
            stremio_origin_forget(so, "(Stremio Origin no longer knew it)");
            res = HELLO_DENIED;
        }
    }
    ws_unref(c);
    if (cb) cb(res, uctx);
}

static void hello_start(StremioOrigin *so, WsConn *c, HelloCb cb, void *ctx)
{
    if (!c || c->state != WS_OPEN) {
        if (cb) cb(HELLO_FAILED, ctx);
        return;
    }
    if (c->authed) {
        if (cb) cb(HELLO_OK, ctx);
        return;
    }
    char token[128];
    if (!read_saved_token(token, sizeof token)) {
        if (cb) cb(HELLO_DENIED, ctx);
        return;
    }

    cJSON *msg = cJSON_CreateObject();
    cJSON_AddStringToObject(msg, "t", "hello");
    cJSON_AddStringToObject(msg, "token", token);
    int rc = ws_send_json(c, msg);
    cJSON_Delete(msg);
    if (rc < 0 || c->state != WS_OPEN) {
        if (cb) cb(HELLO_FAILED, ctx);
        return;
    }

    HelloOp *op = calloc(1, sizeof *op);
    if (!op) {
        if (cb) cb(HELLO_FAILED, ctx);
        return;
    }
    op->so = so;
    op->conn = c;
    ws_ref(c);
    op->cb = cb;
    op->ctx = ctx;
    op->waiter = ws_wait_add(c, match_hello_reply, 5000, hello_on_msg, op);
    if (!op->waiter) {
        ws_unref(c);
        free(op);
        if (cb) cb(HELLO_FAILED, ctx);
        return;
    }
    op->next = so->hello_ops;
    so->hello_ops = op;
}

/* ------------------------------------------------------------------ pair() */

struct PairOp {
    StremioOrigin *so;
    uint64_t run;
    uint64_t pairing_gen;
    WsConn *conn;
    ReachOp *reach;
    WsWaiter *waiter;
    StremioOriginPairCb cb;
    void *ctx;
    struct PairOp *next;
};

static void pair_unlink(PairOp *op)
{
    PairOp **pp = &op->so->pair_ops;
    while (*pp) {
        if (*pp == op) {
            *pp = op->next;
            return;
        }
        pp = &(*pp)->next;
    }
}

static void pair_finish(PairOp *op, const char *error)
{
    StremioOriginPairCb cb = op->cb;
    void *ctx = op->ctx;
    pair_unlink(op);
    if (op->waiter && op->conn) ws_wait_cancel(op->conn, op->waiter);
    if (op->conn) ws_unref(op->conn);
    free(op);
    if (cb) cb(error, ctx);
}

static int pair_wanted(void *ctx)
{
    PairOp *op = ctx;
    return op->run == op->so->asked;
}

static int match_error_msg(const cJSON *msg, void *ctx)
{
    (void)ctx;
    const char *t = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(msg, "t"));
    return t && strcmp(t, "error") == 0;
}

static void pair_on_err_wait(const cJSON *msg, void *ctx)
{
    PairOp *op = ctx;
    StremioOrigin *so = op->so;
    op->waiter = NULL;

    if (so->pairing_conn != op->conn || so->pairing_gen != op->pairing_gen) {
        pair_finish(op, "cancelled");
        return;
    }
    if (msg) {
        const char *m = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(msg, "msg"));
        so->pairing_conn = NULL;
        so->pairing_gen++;
        pair_finish(op, (m && strcmp(m, "locked") == 0) ? "locked" : "unreachable");
        return;
    }
    log_msg("stremio origin: its code is on its screen");
    pair_finish(op, NULL);
}

static void pair_on_reach(WsConn *c, void *ctx)
{
    PairOp *op = ctx;
    StremioOrigin *so = op->so;
    op->reach = NULL;

    if (op->run == so->asked) so->asking = 0;
    if (op->run != so->asked) {
        pair_finish(op, "cancelled");
        return;
    }
    if (!c || c->state != WS_OPEN) {
        pair_finish(op, "unreachable");
        return;
    }

    cJSON *req = cJSON_CreateObject();
    cJSON_AddStringToObject(req, "t", "pair");
    int rc = ws_send_json(c, req);
    cJSON_Delete(req);
    if (rc < 0 || c->state != WS_OPEN) {
        pair_finish(op, "unreachable");
        return;
    }

    so->pairing_conn = c;
    so->pairing_at = clock_now_ms();
    so->pairing_gen++;
    op->pairing_gen = so->pairing_gen;
    op->conn = c;
    ws_ref(c);

    op->waiter = ws_wait_add(c, match_error_msg, 800, pair_on_err_wait, op);
    if (!op->waiter) {
        so->pairing_conn = NULL;
        so->pairing_gen++;
        pair_finish(op, "unreachable");
    }
}

void stremio_origin_pair(StremioOrigin *so, StremioOriginPairCb cb, void *ctx)
{
    if (!so) {
        if (cb) cb("unreachable", ctx);
        return;
    }
    PairOp *op = calloc(1, sizeof *op);
    if (!op) {
        if (cb) cb("unreachable", ctx);
        return;
    }
    op->so = so;
    op->run = ++so->asked;
    op->cb = cb;
    op->ctx = ctx;
    so->asking = 1;
    op->next = so->pair_ops;
    so->pair_ops = op;

    reach_start(so, pair_wanted, op, pair_on_reach, op, &op->reach);
}

/* ------------------------------------------------------------------ code() */

struct CodeOp {
    StremioOrigin *so;
    WsConn *conn;
    WsWaiter *waiter;
    StremioOriginCodeCb cb;
    void *ctx;
    struct CodeOp *next;
};

static void code_unlink(CodeOp *op)
{
    CodeOp **pp = &op->so->code_ops;
    while (*pp) {
        if (*pp == op) {
            *pp = op->next;
            return;
        }
        pp = &(*pp)->next;
    }
}

static void code_finish(CodeOp *op, int paired, const char *error)
{
    StremioOriginCodeCb cb = op->cb;
    void *ctx = op->ctx;
    code_unlink(op);
    if (op->waiter && op->conn) ws_wait_cancel(op->conn, op->waiter);
    if (op->conn) ws_unref(op->conn);
    free(op);
    if (cb) cb(paired, error, ctx);
}

static void code_on_hello(int result, void *ctx)
{
    (void)result;
    CodeOp *op = ctx;
    code_finish(op, 1, NULL);
}

static int match_pair_reply(const cJSON *msg, void *ctx)
{
    (void)ctx;
    const char *t = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(msg, "t"));
    return t && (strcmp(t, "paired") == 0 || strcmp(t, "error") == 0);
}

static void code_on_msg(const cJSON *msg, void *ctx)
{
    CodeOp *op = ctx;
    StremioOrigin *so = op->so;
    op->waiter = NULL;

    if (msg) {
        const char *t = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(msg, "t"));
        const char *tok = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(msg, "token"));
        if (t && strcmp(t, "paired") == 0 && is_valid_token_hex32(tok)) {
            so->pairing_conn = NULL;
            so->pairing_gen++;
            cJSON *cfg = config_read();
            if (cfg) {
                cJSON *value = cJSON_CreateString(tok);
                if (cJSON_GetObjectItemCaseSensitive(cfg, "stremioOriginToken"))
                    cJSON_ReplaceItemInObjectCaseSensitive(cfg, "stremioOriginToken", value);
                else
                    cJSON_AddItemToObject(cfg, "stremioOriginToken", value);
                config_write(cfg);
                cJSON_Delete(cfg);
            }
            log_msg("stremio origin: paired");
            hello_start(so, op->conn, code_on_hello, op);
            return;
        }
        const char *emsg = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(msg, "msg"));
        if (emsg && strcmp(emsg, "wrong code") == 0) {
            code_finish(op, 0, "wrong");
            return;
        }
        so->pairing_conn = NULL;
        so->pairing_gen++;
        code_finish(op, 0, (emsg && strcmp(emsg, "locked") == 0) ? "locked" : "expired");
        return;
    }

    so->pairing_conn = NULL;
    so->pairing_gen++;
    code_finish(op, 0, "expired");
}

void stremio_origin_code(StremioOrigin *so, const char *digits,
                         StremioOriginCodeCb cb, void *ctx)
{
    if (!so || !so->pairing_conn || so->pairing_conn->state != WS_OPEN ||
        (clock_now_ms() - so->pairing_at) > CODE_TTL_MS) {
        if (so) {
            so->pairing_conn = NULL;
            so->pairing_gen++;
        }
        if (cb) cb(0, "expired", ctx);
        return;
    }

    WsConn *c = so->pairing_conn;
    cJSON *req = cJSON_CreateObject();
    cJSON_AddStringToObject(req, "t", "pair");
    cJSON_AddStringToObject(req, "code", digits ? digits : "");
    int rc = ws_send_json(c, req);
    cJSON_Delete(req);
    if (rc < 0 || c->state != WS_OPEN) {
        so->pairing_conn = NULL;
        so->pairing_gen++;
        if (cb) cb(0, "expired", ctx);
        return;
    }

    CodeOp *op = calloc(1, sizeof *op);
    if (!op) {
        if (cb) cb(0, "expired", ctx);
        return;
    }
    op->so = so;
    op->conn = c;
    ws_ref(c);
    op->cb = cb;
    op->ctx = ctx;
    op->waiter = ws_wait_add(c, match_pair_reply, 5000, code_on_msg, op);
    if (!op->waiter) {
        ws_unref(c);
        free(op);
        if (cb) cb(0, "expired", ctx);
        return;
    }
    op->next = so->code_ops;
    so->code_ops = op;
}

/* ------------------------------------------------------------------ cancel() & forget() */

/* A pair() still reaching the app goes on, and says "cancelled" once it has it (or gives up): it asks for no
 * code. */
void stremio_origin_cancel(StremioOrigin *so)
{
    if (!so) return;
    WsConn *p = so->pairing_conn;
    so->asked++;
    so->asking = 0;
    so->pairing_conn = NULL;
    so->pairing_gen++;
    if (p && !p->authed) ws_close(p);
}

void stremio_origin_forget(StremioOrigin *so, const char *why)
{
    if (!so) return;
    cJSON *cfg = config_read();
    if (cfg) {
        const char *tok = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(cfg, "stremioOriginToken"));
        if (tok && tok[0]) {
            cJSON_DeleteItemFromObjectCaseSensitive(cfg, "stremioOriginToken");
            config_write(cfg);
            log_msg("stremio origin: unpaired %s", why ? why : "");
        }
        cJSON_Delete(cfg);
    }
    so->pairing_conn = NULL;
    so->pairing_gen++;
    if (so->link) ws_close(so->link);
}

/* ------------------------------------------------------------------ play() */

struct PlayOp {
    StremioOrigin *so;
    char *id;
    char *type;
    char *name;
    char *video_id;
    char *poster;
    char *background;
    char *logo;
    int season;
    int episode;
    double position;
    int from_start;

    StremioOriginWantedFn wanted;
    void *wanted_ctx;
    StremioOriginPlayCb cb;
    void *ctx;

    ReachOp *reach;
    WsConn *conn;
    WsWaiter *waiter;
    struct PlayOp *next;
};

static void play_unlink(PlayOp *op)
{
    PlayOp **pp = &op->so->play_ops;
    while (*pp) {
        if (*pp == op) {
            *pp = op->next;
            return;
        }
        pp = &(*pp)->next;
    }
}

static void play_free_fields(PlayOp *op)
{
    free(op->id);
    free(op->type);
    free(op->name);
    free(op->video_id);
    free(op->poster);
    free(op->background);
    free(op->logo);
}

static void play_finish(PlayOp *op, int played, int unpaired)
{
    StremioOriginPlayCb cb = op->cb;
    void *ctx = op->ctx;
    play_unlink(op);
    if (op->waiter && op->conn) ws_wait_cancel(op->conn, op->waiter);
    if (op->conn) ws_unref(op->conn);
    play_free_fields(op);
    free(op);
    if (cb) cb(played, unpaired, ctx);
}

static int play_is_wanted(const PlayOp *op)
{
    return !op->wanted || op->wanted(op->wanted_ctx);
}

static int match_play_reply(const cJSON *msg, void *ctx)
{
    PlayOp *op = ctx;
    const char *t = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(msg, "t"));
    if (!t) return 0;
    if (strcmp(t, "error") == 0) return 1;
    if (strcmp(t, "state") == 0) {
        const char *s = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(msg, "s"));
        const char *id = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(msg, "id"));
        if ((!s || strcmp(s, "idle") != 0) && id && op->id && strcmp(id, op->id) == 0) {
            return 1;
        }
    }
    return 0;
}

static void play_on_state_reply(const cJSON *msg, void *ctx)
{
    PlayOp *op = ctx;
    op->waiter = NULL;
    const char *vid = (op->video_id && op->video_id[0]) ? op->video_id : (op->id ? op->id : "");
    int played = 0;
    if (msg) {
        const char *t = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(msg, "t"));
        if (t && strcmp(t, "state") == 0) {
            const char *s = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(msg, "s"));
            log_msg("stremio origin: play %s %s", vid, s ? s : "undefined");
            played = 1;
        } else {
            const char *em = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(msg, "msg"));
            log_msg("stremio origin: play %s refused (%s)", vid, em ? em : "undefined");
        }
    } else {
        log_msg("stremio origin: play %s no answer", vid);
    }
    play_finish(op, played, 0);
}

static void play_on_hello(int result, void *ctx)
{
    PlayOp *op = ctx;

    if (result == HELLO_DENIED) {
        play_finish(op, 0, 1);
        return;
    }
    if (result != HELLO_OK || !play_is_wanted(op) || !op->conn || op->conn->state != WS_OPEN) {
        play_finish(op, 0, 0);
        return;
    }

    int pos = 0;
    if (!op->from_start && op->position > 0.0) {
        pos = (int)floor(op->position);
        if (pos < 0) pos = 0;
    }

    cJSON *req = cJSON_CreateObject();
    cJSON_AddStringToObject(req, "t", "playbest");
    cJSON_AddStringToObject(req, "title", op->name ? op->name : "");
    cJSON_AddNumberToObject(req, "pos", pos);
    cJSON *meta = cJSON_AddObjectToObject(req, "meta");
    cJSON_AddStringToObject(meta, "type", (op->type && op->type[0]) ? op->type : "movie");
    cJSON_AddStringToObject(meta, "id", op->id ? op->id : "");
    cJSON_AddStringToObject(meta, "vid", (op->video_id && op->video_id[0]) ? op->video_id : (op->id ? op->id : ""));
    cJSON_AddStringToObject(meta, "poster", op->poster ? op->poster : "");
    cJSON_AddStringToObject(meta, "background", op->background ? op->background : "");
    cJSON_AddStringToObject(meta, "logo", op->logo ? op->logo : "");
    cJSON_AddNumberToObject(meta, "season", op->season);
    cJSON_AddNumberToObject(meta, "episode", op->episode);

    int rc = ws_send_json(op->conn, req);
    cJSON_Delete(req);
    if (rc < 0 || op->conn->state != WS_OPEN) {
        play_finish(op, 0, 0);
        return;
    }

    op->waiter = ws_wait_add(op->conn, match_play_reply, 10000, play_on_state_reply, op);
    if (!op->waiter) play_finish(op, 0, 0);
}

static void play_on_reach(WsConn *c, void *ctx)
{
    PlayOp *op = ctx;
    op->reach = NULL;
    if (!c || c->state != WS_OPEN || !play_is_wanted(op)) {
        play_finish(op, 0, 0);
        return;
    }
    op->conn = c;
    ws_ref(c);
    hello_start(op->so, c, play_on_hello, op);
}

static char *dup_or_empty(const char *s)
{
    return strdup(s ? s : "");
}

void stremio_origin_play(StremioOrigin *so, const StremioOriginItem *item, int from_start,
                         StremioOriginWantedFn wanted, void *wanted_ctx,
                         StremioOriginPlayCb cb, void *ctx)
{
    if (!so || !item) {
        if (cb) cb(0, 0, ctx);
        return;
    }
    if (!read_saved_token(NULL, 0)) {
        if (cb) cb(0, 1, ctx);
        return;
    }

    PlayOp *op = calloc(1, sizeof *op);
    if (!op) {
        if (cb) cb(0, 0, ctx);
        return;
    }
    op->so = so;
    op->id = dup_or_empty(item->id);
    op->type = dup_or_empty((item->type && item->type[0]) ? item->type : "movie");
    op->name = dup_or_empty(item->name);
    op->video_id = dup_or_empty((item->video_id && item->video_id[0]) ? item->video_id : item->id);
    op->poster = dup_or_empty(item->poster);
    op->background = dup_or_empty(item->background);
    op->logo = dup_or_empty(item->logo);
    if (!op->id || !op->type || !op->name || !op->video_id ||
        !op->poster || !op->background || !op->logo) {
        play_free_fields(op);
        free(op);
        if (cb) cb(0, 0, ctx);
        return;
    }
    op->season = item->season;
    op->episode = item->episode;
    op->position = item->position;
    op->from_start = from_start ? 1 : 0;
    op->wanted = wanted;
    op->wanted_ctx = wanted_ctx;
    op->cb = cb;
    op->ctx = ctx;

    op->next = so->play_ops;
    so->play_ops = op;

    reach_start(so, wanted, wanted_ctx, play_on_reach, op, &op->reach);
}

/* ------------------------------------------------------------------ link() & takesLinks() */

int stremio_origin_link(const char *type, const char *id, const char *video_id,
                        char *out, size_t cap)
{
    if (!out || cap == 0) return -1;
    out[0] = '\0';

    const char *t = (type && type[0]) ? type : "movie";
    if (!id || !id[0]) return -1;

    const char *vid = (video_id && video_id[0] && strcmp(video_id, id) != 0) ? video_id : NULL;

    if (strchr(t, '/') || strchr(id, '/') || (vid && strchr(vid, '/'))) return -1;

    int n = vid ? snprintf(out, cap, "stremio:///detail/%s/%s/%s", t, id, vid)
                : snprintf(out, cap, "stremio:///detail/%s/%s", t, id);
    /* shorter than 400 as JavaScript counts a length: in UTF-16 units */
    size_t units = 0;
    for (const unsigned char *p = (const unsigned char *)out; *p; p++) {
        if ((*p & 0xC0) != 0x80) units += *p >= 0xF0 ? 2 : 1;
    }
    if (n < 0 || (size_t)n >= cap || units >= LINK_MAX_LEN) {
        out[0] = '\0';
        return -1;
    }
    return 0;
}

void stremio_origin_item_from_json(const cJSON *obj, StremioOriginItem *out)
{
    if (!out) return;
    memset(out, 0, sizeof *out);
    if (!obj || !cJSON_IsObject(obj)) return;
    out->id = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(obj, "id"));
    out->type = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(obj, "type"));
    out->name = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(obj, "name"));
    out->video_id = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(obj, "videoId"));
    out->poster = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(obj, "poster"));
    out->background = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(obj, "background"));
    out->logo = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(obj, "logo"));
    const cJSON *sn = cJSON_GetObjectItemCaseSensitive(obj, "season");
    const cJSON *ep = cJSON_GetObjectItemCaseSensitive(obj, "episode");
    const cJSON *pos = cJSON_GetObjectItemCaseSensitive(obj, "position");
    if (cJSON_IsNumber(sn)) out->season = (int)sn->valuedouble;
    if (cJSON_IsNumber(ep)) out->episode = (int)ep->valuedouble;
    if (cJSON_IsNumber(pos)) out->position = pos->valuedouble;
}

static int version_on_disk(const char *folder, char *out, size_t cap)
{
    out[0] = '\0';
    if (!folder || !folder[0]) return 0;
    char path[1024];
    int n = snprintf(path, sizeof path, "%s/appinfo.json", folder);
    if (n < 0 || (size_t)n >= sizeof path) return 0;

    char *raw = read_file_all(path, 65536, NULL);
    if (!raw) return 0;
    cJSON *j = cJSON_ParseWithOpts(raw, NULL, 1); /* as JSON.parse: nothing after it */
    free(raw);
    if (!j || !cJSON_IsObject(j)) {
        cJSON_Delete(j);
        return 0;
    }
    const char *v = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(j, "version"));
    int ok = (v && v[0]);
    if (ok) snprintf(out, cap, "%s", v);
    cJSON_Delete(j);
    return ok;
}

static int version_takes_links(const char *ver)
{
    if (!ver || !isdigit((unsigned char)ver[0])) return 1;
    const char *p = ver;
    long major = 0;
    while (isdigit((unsigned char)*p)) {
        if (major < 1000000) major = major * 10 + (*p - '0');
        p++;
    }
    if (*p != '.') return 1;
    p++;
    if (!isdigit((unsigned char)*p)) return 1;
    long minor = 0;
    while (isdigit((unsigned char)*p)) {
        if (minor < 1000000) minor = minor * 10 + (*p - '0');
        p++;
    }
    return (major > 1 || (major == 1 && minor >= 2)) ? 1 : 0;
}

/* A Luna reply can come before luna_call returns, and end the op: it's held till the call is back. */
struct TakesLinksOp {
    StremioOrigin *so;
    LunaCallId luna_id;
    int hold;
    int done;
    StremioOriginBoolCb cb;
    void *ctx;
    struct TakesLinksOp *next;
};

static void takes_unlink(TakesLinksOp *op)
{
    TakesLinksOp **pp = &op->so->takes_ops;
    while (*pp) {
        if (*pp == op) {
            *pp = op->next;
            return;
        }
        pp = &(*pp)->next;
    }
}

static void takes_on_app_info(const cJSON *payload, void *ctx)
{
    TakesLinksOp *op = ctx;
    op->luna_id = 0;
    takes_unlink(op);

    int ok = 1;
    if (payload && cJSON_IsObject(payload)) {
        const cJSON *info = cJSON_GetObjectItemCaseSensitive(payload, "appInfo");
        if (cJSON_IsObject(info)) {
            const char *folder = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(info, "folderPath"));
            const char *app_ver = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(info, "version"));
            char disk_ver[64];
            if (version_on_disk(folder, disk_ver, sizeof disk_ver)) {
                ok = version_takes_links(disk_ver);
            } else {
                ok = version_takes_links(app_ver ? app_ver : "");
            }
        }
    }

    StremioOriginBoolCb cb = op->cb;
    void *uctx = op->ctx;
    op->done = 1;
    if (!op->hold) free(op);
    if (cb) cb(ok, uctx);
}

void stremio_origin_takes_links(StremioOrigin *so, StremioOriginBoolCb cb, void *ctx)
{
    if (!so) {
        if (cb) cb(1, ctx);
        return;
    }
    TakesLinksOp *op = calloc(1, sizeof *op);
    if (!op) {
        if (cb) cb(1, ctx);
        return;
    }
    op->so = so;
    op->cb = cb;
    op->ctx = ctx;
    op->next = so->takes_ops;
    so->takes_ops = op;

    op->hold = 1;
    LunaCallId id = luna_call(APPMGR "/getAppInfo",
                              "{\"id\":\"" STREMIO_ORIGIN_APP "\"}", 0,
                              takes_on_app_info, op);
    op->hold = 0;
    if (op->done) free(op);
    else if (!id) takes_on_app_info(NULL, op); /* (it couldn't be asked) */
    else op->luna_id = id;
}

/* ------------------------------------------------------------------ closed() */

struct ClosedOp {
    StremioOrigin *so;
    StremioOriginWantedFn wanted;
    void *wanted_ctx;
    StremioOriginBoolCb cb;
    void *ctx;
    int64_t until_ms;
    int64_t close_limit_ms;
    LunaCallId luna_id;
    LoopTimerId timer;
    unsigned calls;  /* which Luna call is the latest */
    int waiting;     /* for its reply */
    int hold;        /* calls not back yet: the op stays till they are */
    int done;
    struct ClosedOp *next;
};

static void closed_unlink(ClosedOp *op)
{
    ClosedOp **pp = &op->so->closed_ops;
    while (*pp) {
        if (*pp == op) {
            *pp = op->next;
            return;
        }
        pp = &(*pp)->next;
    }
}

static int closed_is_wanted(const ClosedOp *op)
{
    return !op->wanted || op->wanted(op->wanted_ctx);
}

static void closed_finish(ClosedOp *op, int ok)
{
    closed_unlink(op);
    if (op->timer) {
        loop_timer_cancel(op->so->loop, op->timer);
        op->timer = 0;
    }
    if (op->luna_id) {
        luna_cancel(op->luna_id);
        op->luna_id = 0;
    }
    StremioOriginBoolCb cb = op->cb;
    void *uctx = op->ctx;
    op->done = 1;
    if (!op->hold) free(op);
    if (cb) cb(ok, uctx);
}

static int payload_has_origin_running(const cJSON *payload)
{
    if (!payload || !cJSON_IsObject(payload)) return 0;
    const cJSON *rv = cJSON_GetObjectItemCaseSensitive(payload, "returnValue");
    if (cJSON_IsFalse(rv)) return 0;
    const cJSON *arr = cJSON_GetObjectItemCaseSensitive(payload, "running");
    if (!cJSON_IsArray(arr)) return 0;
    const cJSON *item = NULL;
    cJSON_ArrayForEach(item, arr) {
        const char *id = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(item, "id"));
        if (id && strcmp(id, STREMIO_ORIGIN_APP) == 0) return 1;
    }
    return 0;
}

static void closed_do_call(ClosedOp *op, const char *uri, const char *params, LunaCallCb cb)
{
    op->hold++;
    unsigned call = ++op->calls;
    op->waiting = 1;
    LunaCallId id = luna_call(uri, params, 0, cb, op);
    if (!op->done && op->calls == call && op->waiting) {
        if (id) op->luna_id = id;
        else cb(NULL, op); /* (it couldn't be made: as a failed answer) */
    }
    if (--op->hold == 0 && op->done) free(op);
}

static void closed_on_poll_running(const cJSON *payload, void *ctx);

static void closed_on_poll_timer(Loop *loop, void *ctx)
{
    (void)loop;
    ClosedOp *op = ctx;
    op->timer = 0;
    if (!closed_is_wanted(op)) {
        closed_finish(op, 0);
        return;
    }
    closed_do_call(op, APPMGR "/running", "{}", closed_on_poll_running);
}

static void closed_on_poll_running(const cJSON *payload, void *ctx)
{
    ClosedOp *op = ctx;
    op->waiting = 0;
    op->luna_id = 0;

    if (!payload_has_origin_running(payload)) {
        closed_finish(op, closed_is_wanted(op));
        return;
    }
    if (!closed_is_wanted(op)) {
        closed_finish(op, 0);
        return;
    }
    if (clock_now_ms() > op->until_ms) {
        log_msg("stremio origin: still running %lld ms after it was closed",
                (long long)op->close_limit_ms);
        closed_finish(op, closed_is_wanted(op));
        return;
    }
    op->timer = loop_timer_add(op->so->loop, 150, 0, closed_on_poll_timer, op);
    if (!op->timer) closed_finish(op, closed_is_wanted(op));
}

static void closed_on_close_reply(const cJSON *payload, void *ctx)
{
    (void)payload;
    ClosedOp *op = ctx;
    op->waiting = 0;
    op->luna_id = 0;

    op->close_limit_ms = close_timeout_ms();
    op->until_ms = clock_now_ms() + op->close_limit_ms;

    if (!closed_is_wanted(op)) {
        closed_finish(op, 0);
        return;
    }
    closed_do_call(op, APPMGR "/running", "{}", closed_on_poll_running);
}

static void closed_on_initial_running(const cJSON *payload, void *ctx)
{
    ClosedOp *op = ctx;
    op->waiting = 0;
    op->luna_id = 0;

    if (!payload_has_origin_running(payload)) {
        closed_finish(op, closed_is_wanted(op));
        return;
    }
    log_msg("stremio origin: closing it, to open it with the title (it reads one only as it starts)");
    closed_do_call(op, APPMGR "/closeByAppId",
                   "{\"id\":\"" STREMIO_ORIGIN_APP "\"}",
                   closed_on_close_reply);
}

void stremio_origin_closed(StremioOrigin *so, StremioOriginWantedFn wanted, void *wanted_ctx,
                           StremioOriginBoolCb cb, void *ctx)
{
    if (!so) {
        if (cb) cb(wanted ? wanted(wanted_ctx) : 1, ctx);
        return;
    }
    ClosedOp *op = calloc(1, sizeof *op);
    if (!op) {
        if (cb) cb(0, ctx);
        return;
    }
    op->so = so;
    op->wanted = wanted;
    op->wanted_ctx = wanted_ctx;
    op->cb = cb;
    op->ctx = ctx;
    op->next = so->closed_ops;
    so->closed_ops = op;

    closed_do_call(op, APPMGR "/running", "{}", closed_on_initial_running);
}

/* ------------------------------------------------------------------ lifecycle & status */

StremioOrigin *stremio_origin_new(Loop *loop)
{
    if (!loop) return NULL;
    StremioOrigin *so = calloc(1, sizeof *so);
    if (!so) return NULL;
    so->loop = loop;
    return so;
}

void stremio_origin_free(StremioOrigin *so)
{
    if (!so) return;
    so->destroying = 1;

    while (so->reach_ops) {
        ReachOp *op = so->reach_ops;
        reach_cleanup(op);
        free(op);
    }
    while (so->hello_ops) {
        HelloOp *op = so->hello_ops;
        hello_unlink(op);
        if (op->waiter && op->conn) ws_wait_cancel(op->conn, op->waiter);
        if (op->conn) ws_unref(op->conn);
        free(op);
    }
    while (so->pair_ops) {
        PairOp *op = so->pair_ops;
        pair_unlink(op);
        if (op->waiter && op->conn) ws_wait_cancel(op->conn, op->waiter);
        if (op->conn) ws_unref(op->conn);
        free(op);
    }
    while (so->code_ops) {
        CodeOp *op = so->code_ops;
        code_unlink(op);
        if (op->waiter && op->conn) ws_wait_cancel(op->conn, op->waiter);
        if (op->conn) ws_unref(op->conn);
        free(op);
    }
    while (so->play_ops) {
        PlayOp *op = so->play_ops;
        play_unlink(op);
        if (op->waiter && op->conn) ws_wait_cancel(op->conn, op->waiter);
        if (op->conn) ws_unref(op->conn);
        play_free_fields(op);
        free(op);
    }
    while (so->takes_ops) {
        TakesLinksOp *op = so->takes_ops;
        takes_unlink(op);
        if (op->luna_id) luna_cancel(op->luna_id);
        free(op);
    }
    while (so->closed_ops) {
        ClosedOp *op = so->closed_ops;
        closed_unlink(op);
        if (op->timer) loop_timer_cancel(so->loop, op->timer);
        if (op->luna_id) luna_cancel(op->luna_id);
        free(op);
    }
    if (so->link) {
        so->link->so = NULL;
        WsConn *l = so->link;
        so->link = NULL;
        ws_close(l);
        ws_unref(l);
    }
    free(so);
}

void stremio_origin_status(StremioOrigin *so, StremioOriginStatus *out)
{
    if (!out) return;
    memset(out, 0, sizeof *out);
    out->paired = read_saved_token(NULL, 0);
    if (!so) return;
    WsConn *p = so->pairing_conn;
    out->pairing = (p && p->state == WS_OPEN && (clock_now_ms() - so->pairing_at) < CODE_TTL_MS) ? 1 : 0;
    out->asking = so->asking ? 1 : 0;
}

cJSON *stremio_origin_status_json(StremioOrigin *so)
{
    StremioOriginStatus st;
    stremio_origin_status(so, &st);
    cJSON *o = cJSON_CreateObject();
    if (!o) return NULL;
    cJSON_AddBoolToObject(o, "paired", st.paired);
    cJSON_AddBoolToObject(o, "pairing", st.pairing);
    cJSON_AddBoolToObject(o, "asking", st.asking);
    return o;
}

/* ------------------------------------------------------------------ localized strings */

const char *stremio_origin_unpaired_toast(void)
{
    return tr("Stremio Origin no longer knows Home+. Pair them again in Home+\xE2\x80\x99s Settings \xE2\x86\x92 Accounts.");
}

const char *stremio_origin_pair_hint(void)
{
    return tr("Note the code at the top of the screen, then press Home and type it in Home+");
}

const char *stremio_origin_pair_failed_toast(const char *error)
{
    static const char *const UNREACHABLE =
        tn("Stremio Origin didn\xE2\x80\x99t answer Home+. Open it once, then try again.");
    static const char *const LOCKED =
        tn("Stremio Origin takes no codes for a minute after three wrong ones. Try again then.");
    if (!error) return NULL;
    if (strcmp(error, "unreachable") == 0) return tr(UNREACHABLE);
    if (strcmp(error, "locked") == 0) return tr(LOCKED);
    return NULL;
}

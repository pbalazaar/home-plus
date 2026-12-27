/* Home+ native service: blocking HTTP/HTTPS client + WorkPool async wrapper. */
#include "http_client.h"
#include "js.h"
#include "lookup.h"
#include "util.h"

#include <arpa/inet.h>
#include <ctype.h>
#include <errno.h>
#include <limits.h>
#include <netinet/in.h>
#include <poll.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#include <openssl/err.h>
#include <openssl/ssl.h>
#include <openssl/x509v3.h>

#ifndef MSG_NOSIGNAL
#define MSG_NOSIGNAL 0
#endif

#define DEFAULT_TIMEOUT_MS    10000
#define JSON_IN_ALL           4 /* times its idle timeout: a server that sends a byte now and then would never be done */
#define DEFAULT_MAX_BODY      (4 * 1024 * 1024)
#define MAX_RESP_HEADER_BYTES 65536
#define MAX_RESP_HEADERS      128

/* ------------------------------------------------------------------ global TLS context */

static pthread_mutex_t g_ssl_mu = PTHREAD_MUTEX_INITIALIZER;
static SSL_CTX *g_ssl_ctx = NULL;
static char g_ssl_ca_path[1024] = "";

static int resolve_ca_file(char *out, size_t cap, int *explicit_env)
{
    *explicit_env = 0;
    const char *env_ca = env_str("HOMEPLUS_CA_FILE", NULL);
    if (env_ca) {
        *explicit_env = 1;
        snprintf(out, cap, "%s", env_ca);
        return 1;
    }
    const char *dir = exe_dir();
    if (dir && dir[0]) {
        char cand[1024];
        int n = snprintf(cand, sizeof cand, "%s/cacert.pem", dir);
        if (n > 0 && (size_t)n < sizeof cand && access(cand, R_OK) == 0) {
            snprintf(out, cap, "%s", cand);
            return 1;
        }
    }
    out[0] = '\0';
    return 0;
}

static SSL_CTX *acquire_ssl_ctx(char *err_buf, size_t err_cap)
{
    pthread_mutex_lock(&g_ssl_mu);

    char ca_file[1024];
    int explicit_env = 0;
    resolve_ca_file(ca_file, sizeof ca_file, &explicit_env);

    if (g_ssl_ctx && strcmp(g_ssl_ca_path, ca_file) != 0) {
        SSL_CTX_free(g_ssl_ctx);
        g_ssl_ctx = NULL;
        g_ssl_ca_path[0] = '\0';
    }

    if (!g_ssl_ctx) {
        SSL_CTX *ctx = SSL_CTX_new(TLS_client_method());
        if (!ctx) {
            pthread_mutex_unlock(&g_ssl_mu);
            snprintf(err_buf, err_cap, "SSL_CTX_new failed");
            return NULL;
        }
        SSL_CTX_set_min_proto_version(ctx, TLS1_2_VERSION);
        SSL_CTX_set_verify(ctx, SSL_VERIFY_PEER, NULL);
        SSL_CTX_set_mode(ctx, SSL_MODE_RELEASE_BUFFERS); /* (a kept connection holds 34 KB less) */
        /* The certificates shipped beside the program, and no others: as Node's own were, they're the same on every
         * TV. (The system's are for a build that has none beside it.) */
        int loaded = ca_file[0] && SSL_CTX_load_verify_locations(ctx, ca_file, NULL) == 1;
        if (!loaded && explicit_env) {
            unsigned long e = ERR_get_error();
            char eb[128] = "";
            ERR_error_string_n(e, eb, sizeof eb);
            SSL_CTX_free(ctx);
            pthread_mutex_unlock(&g_ssl_mu);
            snprintf(err_buf, err_cap, "failed to load the CA file: %s", eb);
            return NULL;
        }
        if (!loaded) SSL_CTX_set_default_verify_paths(ctx);
        ERR_clear_error();
        g_ssl_ctx = ctx;
        snprintf(g_ssl_ca_path, sizeof g_ssl_ca_path, "%s", ca_file);
    }

    SSL_CTX *ret = g_ssl_ctx;
    SSL_CTX_up_ref(ret);
    pthread_mutex_unlock(&g_ssl_mu);
    return ret;
}

void http_client_global_cleanup(void)
{
    http_client_quiet();
    pthread_mutex_lock(&g_ssl_mu);
    if (g_ssl_ctx) {
        SSL_CTX_free(g_ssl_ctx);
        g_ssl_ctx = NULL;
    }
    g_ssl_ca_path[0] = '\0';
    pthread_mutex_unlock(&g_ssl_mu);
}

/* ------------------------------------------------------------------ small helpers */

static int is_ip_literal(const char *host)
{
    struct in_addr a4;
    struct in6_addr a6;
    if (!host || !host[0]) return 0;
    return inet_pton(AF_INET, host, &a4) == 1 || inet_pton(AF_INET6, host, &a6) == 1;
}

static int parse_i64_strict(const char *s, int64_t *out)
{
    if (!s || !*s) return -1;
    int64_t v = 0;
    for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
        if (*p < '0' || *p > '9') return -1;
        int d = *p - '0';
        if (v > (INT64_MAX - d) / 10) return -1;
        v = v * 10 + d;
    }
    *out = v;
    return 0;
}

static int header_list_has(const HttpClientHeader *headers, size_t n, const char *name)
{
    for (size_t i = 0; i < n; i++) {
        if (headers[i].name && strcasecmp(headers[i].name, name) == 0) return 1;
    }
    return 0;
}

const char *http_headers_get(const HttpRespHeader *headers, size_t nheaders, const char *name)
{
    if (!headers || !name) return NULL;
    for (size_t i = 0; i < nheaders; i++) {
        if (headers[i].name && strcasecmp(headers[i].name, name) == 0) return headers[i].value;
    }
    return NULL;
}

const char *http_resp_header(const HttpClientResp *resp, const char *name)
{
    if (!resp) return NULL;
    return http_headers_get(resp->headers, resp->nheaders, name);
}

static void free_resp_headers(HttpRespHeader *headers, size_t nheaders)
{
    if (!headers) return;
    for (size_t i = 0; i < nheaders; i++) {
        free(headers[i].name);
        free(headers[i].value);
    }
    free(headers);
}

void http_client_resp_free(HttpClientResp *resp)
{
    if (!resp) return;
    free_resp_headers(resp->headers, resp->nheaders);
    free(resp->body);
    memset(resp, 0, sizeof *resp);
    resp->content_length = -1;
}

/* ------------------------------------------------------------------ transport (TCP + TLS) */

typedef struct {
    int fd;
    SSL_CTX *ssl_ctx;
    SSL *ssl;
    WorkTask *task;
    int idle_timeout_ms;
    int64_t deadline_at;
    int timed_out;
    int cancelled;
    char tls_err[256];
    char why[64]; /* why there's no connection: the last address's reason */
} ClientConn;

static void client_conn_close(ClientConn *c)
{
    if (c->ssl) {
        SSL_free(c->ssl);
        c->ssl = NULL;
    }
    if (c->ssl_ctx) {
        SSL_CTX_free(c->ssl_ctx);
        c->ssl_ctx = NULL;
    }
    if (c->task) work_set_fd(c->task, -1);
    if (c->fd >= 0) {
        close(c->fd);
        c->fd = -1;
    }
}

/* ------------------------------------------------------------------ connections kept for the next request */

/* A server asked again within seconds (a page's pictures, one channel after another) is asked over the connection
 * there is: a new one takes two trips to it and back, and most of the CPU a small request costs. https only: what's
 * asked without it is in this home, and near. */
#define KEPT_MOST 6
#define KEPT_MS   8000

typedef struct {
    SSL *ssl; /* NULL: a free place */
    SSL_CTX *ssl_ctx;
    int fd;
    int checked; /* its address was looked at: it isn't this TV's (block_local) */
    int64_t since;
    char at[URL_HOST_MAX];
} KeptConn;

static pthread_mutex_t g_kept_mu = PTHREAD_MUTEX_INITIALIZER;
static KeptConn g_kept[KEPT_MOST];
static int g_kept_ms = KEPT_MS;

/* ms, those the TV slept through too: no connection outlives that */
static int64_t kept_clock(void)
{
#ifdef CLOCK_BOOTTIME
    struct timespec ts;
    if (clock_gettime(CLOCK_BOOTTIME, &ts) == 0) return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
#endif
    return monotonic_ms();
}

static void kept_close(KeptConn *k)
{
    SSL_free(k->ssl);
    SSL_CTX_free(k->ssl_ctx);
    close(k->fd);
    memset(k, 0, sizeof *k);
}

/* Nothing has come on it: had the server closed it, that would be there to read. (A session's ticket may be.) */
static int kept_is_open(const KeptConn *k)
{
    struct pollfd p = { k->fd, POLLIN, 0 };
    if (poll(&p, 1, 0) == 0) return 1;
    char c;
    ERR_clear_error();
    int n = SSL_peek(k->ssl, &c, 1);
    return n <= 0 && SSL_get_error(k->ssl, n) == SSL_ERROR_WANT_READ;
}

/* The connection left last to that server, for c. 0: there's none (any more). */
static int kept_take(ClientConn *c, const char *at, int checked)
{
    char err[256];
    SSL_CTX *now = acquire_ssl_ctx(err, sizeof err); /* (one made with other certificates won't do) */
    pthread_mutex_lock(&g_kept_mu);
    int64_t t = kept_clock();
    KeptConn *k;
    do {
        k = NULL;
        for (int i = 0; i < KEPT_MOST; i++) {
            KeptConn *o = &g_kept[i];
            if (o->ssl && (t - o->since > g_kept_ms || o->ssl_ctx != now)) kept_close(o);
            if (o->ssl && o->checked >= checked && strcmp(o->at, at) == 0 && (!k || o->since > k->since)) k = o;
        }
        if (k && !kept_is_open(k)) kept_close(k);
        else if (k) {
            c->fd = k->fd;
            c->ssl = k->ssl;
            c->ssl_ctx = k->ssl_ctx;
            memset(k, 0, sizeof *k);
        }
    } while (k && !c->ssl);
    pthread_mutex_unlock(&g_kept_mu);
    SSL_CTX_free(now);
    if (c->ssl && c->task) work_set_fd(c->task, c->fd);
    return c->ssl != NULL;
}

/* c's request is done, and its connection is there for the next: in a free place, or the oldest's */
static void kept_put(ClientConn *c, const char *at, int checked)
{
    if (c->task) work_set_fd(c->task, -1);
    pthread_mutex_lock(&g_kept_mu);
    KeptConn *k = &g_kept[0];
    for (int i = 1; i < KEPT_MOST && k->ssl; i++) {
        if (!g_kept[i].ssl || g_kept[i].since < k->since) k = &g_kept[i];
    }
    if (k->ssl) kept_close(k);
    *k = (KeptConn){ .ssl = c->ssl, .ssl_ctx = c->ssl_ctx, .fd = c->fd, .checked = checked, .since = kept_clock() };
    snprintf(k->at, sizeof k->at, "%s", at);
    pthread_mutex_unlock(&g_kept_mu);
    c->ssl = NULL;
    c->ssl_ctx = NULL;
    c->fd = -1;
}

void http_client_quiet(void)
{
    pthread_mutex_lock(&g_kept_mu);
    for (int i = 0; i < KEPT_MOST; i++) if (g_kept[i].ssl) kept_close(&g_kept[i]);
    pthread_mutex_unlock(&g_kept_mu);
}

void http_client_keep_ms(int ms)
{
    pthread_mutex_lock(&g_kept_mu);
    g_kept_ms = ms >= 0 ? ms : KEPT_MS;
    pthread_mutex_unlock(&g_kept_mu);
}

static int client_remaining_ms(ClientConn *c, int64_t last_io)
{
    int64_t now = monotonic_ms();
    int64_t left = (last_io + c->idle_timeout_ms) - now;
    if (c->deadline_at > 0) {
        int64_t dl = c->deadline_at - now;
        if (dl < left) left = dl;
    }
    if (left <= 0) {
        c->timed_out = 1;
        return 0;
    }
    return left > INT_MAX ? INT_MAX : (int)left;
}

static int client_wait_io(ClientConn *c, int want_write, int64_t last_io)
{
    for (;;) {
        if (c->task && work_is_cancelled(c->task)) {
            c->cancelled = 1;
            return -1;
        }
        int ms = client_remaining_ms(c, last_io);
        if (ms <= 0) return -1;
        struct pollfd p = { c->fd, (short)(want_write ? POLLOUT : POLLIN), 0 };
        int r = poll(&p, 1, ms);
        if (r < 0 && errno == EINTR) continue;
        if (c->task && work_is_cancelled(c->task)) {
            c->cancelled = 1;
            return -1;
        }
        if (r == 0) continue; /* re-check timeout */
        if (r < 0) return -1;
        return 0;
    }
}

typedef struct {
    ClientConn *conn;
    int64_t since;
} LookupWait;

static int lookup_left_ms(void *ctx)
{
    LookupWait *w = ctx;
    if (w->conn->task && work_is_cancelled(w->conn->task)) {
        w->conn->cancelled = 1;
        return 0;
    }
    return client_remaining_ms(w->conn, w->since);
}

static int client_connect_host(ClientConn *c, const ParsedUrl *u, int check_resolved_local,
                               int *blocked_local)
{
    *blocked_local = 0;
    if (c->task && work_is_cancelled(c->task)) {
        c->cancelled = 1;
        return -1;
    }

    Lookup *found = lookup_host(u->host, lookup_left_ms, &(LookupWait){ c, monotonic_ms() });
    if (!found) {
        snprintf(c->why, sizeof c->why, "unknown host");
        return -1;
    }
    const struct addrinfo *res = lookup_addresses(found);

    if (check_resolved_local) {
        for (const struct addrinfo *ai = res; ai; ai = ai->ai_next) {
            if (on_this_tv_sockaddr(ai->ai_addr)) {
                lookup_free(found);
                *blocked_local = 1;
                return -1;
            }
        }
    }

    /* IPv4 addresses first, as Node 16 and older had them: many a home's IPv6 leads nowhere, and is given first */
    const struct addrinfo *order[32];
    int naddr = 0;
    for (int v6 = 0; v6 < 2; v6++) {
        for (const struct addrinfo *ai = res; ai && naddr < 32; ai = ai->ai_next) {
            if ((ai->ai_family == AF_INET6) == v6) order[naddr++] = ai;
        }
    }

    int connected = 0;
    for (int i = 0; i < naddr && !connected; i++) {
        const struct addrinfo *ai = order[i];
        struct sockaddr_storage to;
        if (ai->ai_addrlen > sizeof to) continue;
        memcpy(&to, ai->ai_addr, ai->ai_addrlen);
        if (to.ss_family == AF_INET6) ((struct sockaddr_in6 *)&to)->sin6_port = htons((uint16_t)url_effective_port(u));
        else ((struct sockaddr_in *)&to)->sin_port = htons((uint16_t)url_effective_port(u));
        if (c->task && work_is_cancelled(c->task)) {
            c->cancelled = 1;
            break;
        }
        int64_t t0 = monotonic_ms();
        if (client_remaining_ms(c, t0) <= 0) break;

        int fd = sock_new(ai->ai_family, ai->ai_socktype, ai->ai_protocol);
        if (fd < 0) continue;
        if (sock_setup(fd) != 0) {
            close(fd);
            continue;
        }
        c->fd = fd;
        if (c->task) work_set_fd(c->task, fd);
        if (c->task && work_is_cancelled(c->task)) {
            c->cancelled = 1;
            client_conn_close(c);
            break;
        }

        int rc = connect(fd, (struct sockaddr *)&to, ai->ai_addrlen);
        if (rc == 0) {
            connected = 1;
            break;
        }
        int so_err = errno;
        if (so_err == EINPROGRESS && client_wait_io(c, 1, t0) == 0) {
            socklen_t sl = sizeof so_err;
            if (getsockopt(fd, SOL_SOCKET, SO_ERROR, &so_err, &sl) != 0) so_err = errno;
            if (so_err == 0) {
                connected = 1;
                break;
            }
        }
        snprintf(c->why, sizeof c->why, "%s", strerror(so_err));
        client_conn_close(c);
        if (c->cancelled || c->timed_out) break;
    }

    lookup_free(found);
    return connected ? 0 : -1;
}

static int client_tls_handshake(ClientConn *c, const char *host)
{
    c->ssl_ctx = acquire_ssl_ctx(c->tls_err, sizeof c->tls_err);
    if (!c->ssl_ctx) return -1;

    c->ssl = SSL_new(c->ssl_ctx);
    if (!c->ssl) {
        snprintf(c->tls_err, sizeof c->tls_err, "SSL_new failed");
        return -1;
    }
    SSL_set_fd(c->ssl, c->fd);

    int ip = is_ip_literal(host);
    if (!ip && host && host[0]) {
        SSL_set_tlsext_host_name(c->ssl, host);
    }
    if (host && host[0]) {
        if (ip) {
            if (X509_VERIFY_PARAM_set1_ip_asc(SSL_get0_param(c->ssl), host) != 1) {
                snprintf(c->tls_err, sizeof c->tls_err, "invalid IP for TLS verify: %.160s", host);
                return -1;
            }
        } else {
            if (SSL_set1_host(c->ssl, host) != 1) {
                snprintf(c->tls_err, sizeof c->tls_err, "SSL_set1_host failed: %.160s", host);
                return -1;
            }
        }
    }

    int64_t last_io = monotonic_ms();
    for (;;) {
        if (c->task && work_is_cancelled(c->task)) {
            c->cancelled = 1;
            return -1;
        }
        ERR_clear_error();
        int ret = SSL_connect(c->ssl);
        if (ret == 1) return 0;
        int se = SSL_get_error(c->ssl, ret);
        if (se == SSL_ERROR_WANT_READ) {
            if (client_wait_io(c, 0, last_io) != 0) return -1;
            continue;
        }
        if (se == SSL_ERROR_WANT_WRITE) {
            if (client_wait_io(c, 1, last_io) != 0) return -1;
            continue;
        }
        long vr = SSL_get_verify_result(c->ssl);
        if (vr != X509_V_OK) {
            snprintf(c->tls_err, sizeof c->tls_err, "TLS certificate error: %s",
                     X509_verify_cert_error_string(vr));
        } else {
            unsigned long e = ERR_get_error();
            if (e) {
                char eb[128] = "";
                ERR_error_string_n(e, eb, sizeof eb);
                snprintf(c->tls_err, sizeof c->tls_err, "TLS handshake failed: %s", eb);
            } else {
                snprintf(c->tls_err, sizeof c->tls_err, "TLS handshake failed");
            }
        }
        return -1;
    }
}

static int client_write_all(ClientConn *c, const void *buf, size_t len)
{
    const unsigned char *p = buf;
    int64_t last_io = monotonic_ms();
    while (len > 0) {
        if (c->task && work_is_cancelled(c->task)) {
            c->cancelled = 1;
            return -1;
        }
        if (c->ssl) {
            int chunk = len > 16384 ? 16384 : (int)len;
            ERR_clear_error();
            int k = SSL_write(c->ssl, p, chunk);
            if (k > 0) {
                p += (size_t)k;
                len -= (size_t)k;
                last_io = monotonic_ms();
                continue;
            }
            int se = SSL_get_error(c->ssl, k);
            if (se == SSL_ERROR_WANT_READ) {
                if (client_wait_io(c, 0, last_io) != 0) return -1;
                continue;
            }
            if (se == SSL_ERROR_WANT_WRITE) {
                if (client_wait_io(c, 1, last_io) != 0) return -1;
                continue;
            }
            return -1;
        } else {
            ssize_t k = send(c->fd, p, len, MSG_NOSIGNAL);
            if (k > 0) {
                p += (size_t)k;
                len -= (size_t)k;
                last_io = monotonic_ms();
                continue;
            }
            if (k < 0 && errno == EINTR) continue;
            if (k < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
                if (client_wait_io(c, 1, last_io) != 0) return -1;
                continue;
            }
            return -1;
        }
    }
    return 0;
}

static ssize_t client_read_some(ClientConn *c, void *buf, size_t cap)
{
    int64_t last_io = monotonic_ms();
    for (;;) {
        if (c->task && work_is_cancelled(c->task)) {
            c->cancelled = 1;
            return -1;
        }
        if (c->ssl) {
            int n = cap > 16384 ? 16384 : (int)cap;
            ERR_clear_error();
            int k = SSL_read(c->ssl, buf, n);
            if (k > 0) return (ssize_t)k;
            int se = SSL_get_error(c->ssl, k);
            if (se == SSL_ERROR_WANT_READ) {
                if (client_wait_io(c, 0, last_io) != 0) return -1;
                continue;
            }
            if (se == SSL_ERROR_WANT_WRITE) {
                if (client_wait_io(c, 1, last_io) != 0) return -1;
                continue;
            }
            if (se == SSL_ERROR_ZERO_RETURN || (se == SSL_ERROR_SYSCALL && k == 0)) return 0;
#ifdef SSL_R_UNEXPECTED_EOF_WHILE_READING
            /* (closed without saying so, as many a server does) */
            if (se == SSL_ERROR_SSL &&
                ERR_GET_REASON(ERR_peek_last_error()) == SSL_R_UNEXPECTED_EOF_WHILE_READING) return 0;
#endif
            return -1;
        } else {
            ssize_t k = recv(c->fd, buf, cap, 0);
            if (k > 0) return k;
            if (k == 0) return 0;
            if (errno == EINTR) continue;
            if (errno == EAGAIN || errno == EWOULDBLOCK) {
                if (client_wait_io(c, 0, last_io) != 0) return -1;
                continue;
            }
            return -1;
        }
    }
}

/* ------------------------------------------------------------------ body sink */

typedef struct {
    size_t max_bytes;
    size_t out_bytes;
    HttpOnChunkCb on_chunk;
    void *stream_ctx;
    StrBuf *buf;
    HttpClientErr err;
} BodySink;

static int sink_feed(BodySink *s, const unsigned char *data, size_t len)
{
    if (len == 0) return 0;
    if (s->max_bytes > 0 && (len > s->max_bytes || s->out_bytes > s->max_bytes - len)) {
        s->err = HTTP_ERR_TOO_LARGE;
        return -1;
    }
    s->out_bytes += len;
    if (s->on_chunk) {
        if (s->on_chunk(data, len, s->stream_ctx) != 0) {
            s->err = HTTP_ERR_ABORTED;
            return -1;
        }
        return 0;
    }
    if (sb_append(s->buf, data, len) != 0) {
        s->err = HTTP_ERR_IO;
        return -1;
    }
    return 0;
}

/* ------------------------------------------------------------------ chunked decoder */

typedef enum {
    RCH_SIZE = 0,
    RCH_DATA,
    RCH_CR,
    RCH_LF,
    RCH_TRAILER,
    RCH_DONE
} RespChunkState;

typedef struct {
    RespChunkState state;
    size_t rem;
    size_t over; /* once it's complete: bytes there were after it */
    StrBuf line;
} RespChunkDec;

/* Returns: 1 = complete, 0 = need more, -1 = error (sets *err). */
static int chunk_dec_feed(RespChunkDec *cd, const unsigned char *data, size_t len,
                          BodySink *sink, HttpClientErr *err)
{
    size_t off = 0;
    while (off < len) {
        if (cd->state == RCH_SIZE) {
            unsigned char c = data[off++];
            if (sb_putc(&cd->line, (char)c) != 0) {
                *err = HTTP_ERR_IO;
                return -1;
            }
            if (cd->line.len > 1024) {
                *err = HTTP_ERR_BAD_RESPONSE;
                return -1;
            }
            if (c == '\n') {
                if (cd->line.len < 2 || cd->line.data[cd->line.len - 2] != '\r') {
                    *err = HTTP_ERR_BAD_RESPONSE;
                    return -1;
                }
                size_t sz = 0;
                int digits = 0;
                const char *p = cd->line.data;
                const char *end = p + cd->line.len - 2;
                while (p < end && *p != ';' && *p != ' ' && *p != '\t') {
                    unsigned char uc = (unsigned char)*p++;
                    size_t d;
                    if (uc >= '0' && uc <= '9') d = (size_t)(uc - '0');
                    else if (uc >= 'a' && uc <= 'f') d = (size_t)(uc - 'a' + 10);
                    else if (uc >= 'A' && uc <= 'F') d = (size_t)(uc - 'A' + 10);
                    else {
                        *err = HTTP_ERR_BAD_RESPONSE;
                        return -1;
                    }
                    if (sz > (SIZE_MAX - d) / 16) {
                        *err = HTTP_ERR_TOO_LARGE;
                        return -1;
                    }
                    sz = sz * 16 + d;
                    digits++;
                }
                if (digits == 0) {
                    *err = HTTP_ERR_BAD_RESPONSE;
                    return -1;
                }
                sb_clear(&cd->line);
                if (sz == 0) {
                    cd->state = RCH_TRAILER;
                } else {
                    cd->rem = sz;
                    cd->state = RCH_DATA;
                }
            }
        } else if (cd->state == RCH_DATA) {
            size_t avail = len - off;
            size_t take = avail < cd->rem ? avail : cd->rem;
            if (sink_feed(sink, data + off, take) != 0) {
                *err = sink->err;
                return -1;
            }
            off += take;
            cd->rem -= take;
            if (cd->rem == 0) cd->state = RCH_CR;
        } else if (cd->state == RCH_CR) {
            if (data[off++] != '\r') {
                *err = HTTP_ERR_BAD_RESPONSE;
                return -1;
            }
            cd->state = RCH_LF;
        } else if (cd->state == RCH_LF) {
            if (data[off++] != '\n') {
                *err = HTTP_ERR_BAD_RESPONSE;
                return -1;
            }
            cd->state = RCH_SIZE;
        } else if (cd->state == RCH_TRAILER) {
            unsigned char c = data[off++];
            if (sb_putc(&cd->line, (char)c) != 0) {
                *err = HTTP_ERR_IO;
                return -1;
            }
            if (cd->line.len > 4096) {
                *err = HTTP_ERR_BAD_RESPONSE;
                return -1;
            }
            if (c == '\n') {
                if (cd->line.len < 2 || cd->line.data[cd->line.len - 2] != '\r') {
                    *err = HTTP_ERR_BAD_RESPONSE;
                    return -1;
                }
                size_t ll = cd->line.len;
                sb_clear(&cd->line);
                if (ll == 2) {
                    cd->state = RCH_DONE;
                    cd->over = len - off;
                    return 1;
                }
            }
        } else {
            return 1;
        }
    }
    return cd->state == RCH_DONE ? 1 : 0;
}

/* ------------------------------------------------------------------ response header parsing */

typedef struct {
    int status;
    HttpRespHeader *headers;
    size_t nheaders;
    int is_chunked;
    int has_content_length;
    int64_t content_length;
    int closes; /* the connection, after this reply */
} ParsedRespHead;

static int parse_resp_head(const char *buf, size_t hdr_end, ParsedRespHead *out)
{
    memset(out, 0, sizeof *out);
    out->content_length = -1;

    const char *end = buf + hdr_end;
    const char *nl = memchr(buf, '\n', hdr_end);
    const char *sl_end = nl ? nl : end;
    if (sl_end > buf && sl_end[-1] == '\r') sl_end--;

    /* HTTP/1.x NNN [Reason] */
    if ((size_t)(sl_end - buf) < 12 || memcmp(buf, "HTTP/", 5) != 0) return -1;
    const char *sp = memchr(buf, ' ', (size_t)(sl_end - buf));
    if (!sp) return -1;
    while (sp < sl_end && *sp == ' ') sp++;
    if (sl_end - sp < 3 ||
        !isdigit((unsigned char)sp[0]) || !isdigit((unsigned char)sp[1]) || !isdigit((unsigned char)sp[2])) {
        return -1;
    }
    if (sl_end - sp > 3 && sp[3] != ' ') return -1;
    out->status = (sp[0] - '0') * 100 + (sp[1] - '0') * 10 + (sp[2] - '0');
    if (out->status < 100 || out->status > 599) return -1;
    out->closes = memcmp(buf, "HTTP/1.1 ", 9) != 0;

    HttpRespHeader *hdrs = NULL;
    size_t cap = 0, n = 0;

    const char *p = nl ? nl + 1 : end;
    while (p < end) {
        const char *lnl = memchr(p, '\n', (size_t)(end - p));
        const char *le = lnl ? lnl : end;
        if (le > p && le[-1] == '\r') le--;
        if (le == p) break;

        const char *colon = memchr(p, ':', (size_t)(le - p));
        if (!colon || colon == p) {
            free_resp_headers(hdrs, n);
            return -1;
        }
        const char *vs = colon + 1;
        while (vs < le && (*vs == ' ' || *vs == '\t')) vs++;
        const char *ve = le;
        while (ve > vs && (ve[-1] == ' ' || ve[-1] == '\t')) ve--;

        if (n < MAX_RESP_HEADERS) {
            if (n == cap) {
                size_t ncap = cap ? cap * 2 : 16;
                HttpRespHeader *nh = realloc(hdrs, ncap * sizeof *nh);
                if (!nh) {
                    free_resp_headers(hdrs, n);
                    return -1;
                }
                hdrs = nh;
                cap = ncap;
            }
            hdrs[n].name = strndup(p, (size_t)(colon - p));
            hdrs[n].value = strndup(vs, (size_t)(ve - vs));
            if (!hdrs[n].name || !hdrs[n].value) {
                free(hdrs[n].name);
                free(hdrs[n].value);
                free_resp_headers(hdrs, n);
                return -1;
            }
            if (strcasecmp(hdrs[n].name, "Connection") == 0) {
                if (has_token_ci(hdrs[n].value, "close")) out->closes = 1;
            } else if (strcasecmp(hdrs[n].name, "Transfer-Encoding") == 0) {
                if (has_token_ci(hdrs[n].value, "chunked")) out->is_chunked = 1;
            } else if (strcasecmp(hdrs[n].name, "Content-Length") == 0) {
                int64_t cl = -1;
                if (parse_i64_strict(hdrs[n].value, &cl) != 0) {
                    free_resp_headers(hdrs, n + 1);
                    return -1;
                }
                if (out->has_content_length && out->content_length != cl) {
                    free_resp_headers(hdrs, n + 1);
                    return -1;
                }
                out->has_content_length = 1;
                out->content_length = cl;
            }
            n++;
        }
        p = lnl ? lnl + 1 : end;
    }

    if (out->is_chunked) {
        out->has_content_length = 0;
        out->content_length = -1;
    }
    out->headers = hdrs;
    out->nheaders = n;
    return 0;
}

/* ------------------------------------------------------------------ core fetch */

static void set_err(HttpClientResp *out, HttpClientErr err, const char *fmt, ...)
    __attribute__((format(printf, 3, 4)));

static void set_err(HttpClientResp *out, HttpClientErr err, const char *fmt, ...)
{
    out->err = err;
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(out->error, sizeof out->error, fmt, ap);
    va_end(ap);
}

static int append_basic_auth(StrBuf *sb, const char *userinfo)
{
    const char *colon = strchr(userinfo, ':');
    StrBuf dec;
    sb_init(&dec);
    if (colon) {
        if (url_decode_buf(userinfo, (size_t)(colon - userinfo), 0, &dec) != 0 ||
            sb_putc(&dec, ':') != 0 ||
            url_decode_buf(colon + 1, strlen(colon + 1), 0, &dec) != 0) {
            sb_free(&dec);
            return -1;
        }
    } else {
        if (url_decode_buf(userinfo, strlen(userinfo), 0, &dec) != 0 ||
            sb_putc(&dec, ':') != 0) {
            sb_free(&dec);
            return -1;
        }
    }
    char *b64 = base64_encode((const unsigned char *)(dec.data ? dec.data : ""), dec.len);
    sb_free(&dec);
    if (!b64) return -1;
    int rc = sb_printf(sb, "Authorization: Basic %s\r\n", b64);
    free(b64);
    return rc;
}

/* A header's value goes on one line: one with a line break in it would be two (Node refused it too) */
static int header_fits(const char *value)
{
    for (const unsigned char *p = (const unsigned char *)value; *p; p++) {
        if ((*p < 0x20 && *p != '\t') || *p == 0x7f) return 0;
    }
    return 1;
}

/* One request and its reply */
typedef struct {
    const HttpClientReq *req;
    HttpClientResp *out;
    ClientConn conn;
    char at[URL_HOST_MAX]; /* the server, for what's said of it */
    StrBuf raw;            /* read so far: the reply's head, then the start of its body */
    StrBuf body;
    int heard;             /* the server has said something */
    int whole;             /* the reply came to its end and no further, and the connection stays */
} Exchange;

/* The connection gave no more: called off, timed out, or else what's given. Returns -1. */
static int conn_failed(Exchange *x, HttpClientErr err, const char *what)
{
    if (x->conn.cancelled) set_err(x->out, HTTP_ERR_CANCELLED, "request cancelled");
    else if (x->conn.timed_out) set_err(x->out, HTTP_ERR_TIMEOUT, "timed out: %s", x->at);
    else set_err(x->out, err, "%s: %s", what, x->at);
    return -1;
}

static int cut_short(Exchange *x)
{
    return conn_failed(x, HTTP_ERR_TRUNCATED, "connection closed before the reply was complete");
}

static int open_conn(Exchange *x, const ParsedUrl *to, int block_local)
{
    int blocked = 0;
    if (client_connect_host(&x->conn, to, block_local, &blocked) != 0) {
        if (!blocked) return conn_failed(x, HTTP_ERR_CONNECT, x->conn.why[0] ? x->conn.why : "connect failed");
        set_err(x->out, HTTP_ERR_BLOCKED_LOCAL, "%s is the TV itself", x->at);
        return -1;
    }
    if (strcmp(to->scheme, "https") == 0 && client_tls_handshake(&x->conn, to->host) != 0) {
        return conn_failed(x, HTTP_ERR_TLS, x->conn.tls_err[0] ? x->conn.tls_err : "TLS handshake failed");
    }
    return 0;
}

/* A header of ours, unless the caller has its own */
static void put_header(StrBuf *sb, const HttpClientReq *req, const char *name, const char *value)
{
    if (!header_list_has(req->headers, req->nheaders, name)) sb_printf(sb, "%s: %s\r\n", name, value);
}

static int send_request(Exchange *x, const ParsedUrl *u, const ParsedUrl *to)
{
    const HttpClientReq *req = x->req;
    const char *method = req->method && req->method[0] ? req->method : "GET";
    char host[URL_HOST_MAX], length[24];
    url_host_port(to, host);
    snprintf(length, sizeof length, "%zu", req->body_len);

    StrBuf sb;
    sb_init(&sb);
    sb_printf(&sb, "%s %s%s%s HTTP/1.1\r\n", method, u->path, u->query[0] ? "?" : "", u->query);
    put_header(&sb, req, "Host", host);
    put_header(&sb, req, "User-Agent", "HomePlus (webOS)");
    put_header(&sb, req, "Connection", x->conn.ssl ? "keep-alive" : "close");
    if (u->userinfo[0] && !header_list_has(req->headers, req->nheaders, "Authorization")) append_basic_auth(&sb, u->userinfo);
    if (req->content_type && req->content_type[0]) put_header(&sb, req, "Content-Type", req->content_type);
    if (req->body_len > 0 || strcasecmp(method, "POST") == 0 || strcasecmp(method, "PUT") == 0) {
        put_header(&sb, req, "Content-Length", length);
    }
    for (size_t i = 0; i < req->nheaders; i++) {
        const HttpClientHeader *h = &req->headers[i];
        if (h->name && h->name[0] && h->value) sb_printf(&sb, "%s: %s\r\n", h->name, h->value);
    }
    int rc = sb_puts(&sb, "\r\n");
    if (rc == 0) rc = client_write_all(&x->conn, sb.data, sb.len);
    if (rc == 0 && req->body) rc = client_write_all(&x->conn, req->body, req->body_len);
    sb_free(&sb);
    return rc == 0 ? 0 : conn_failed(x, HTTP_ERR_IO, "write failed");
}

/* The reply's head, past any interim one (1xx). raw is left with what has come of the body. */
static int read_head(Exchange *x, ParsedRespHead *head)
{
    for (;;) {
        const char *end = x->raw.len ? strstr(x->raw.data, "\r\n\r\n") : NULL;
        if (!end) {
            if (x->raw.len >= MAX_RESP_HEADER_BYTES) {
                set_err(x->out, HTTP_ERR_BAD_RESPONSE, "response headers too large: %s", x->at);
                return -1;
            }
            char buf[4096];
            ssize_t n = client_read_some(&x->conn, buf, sizeof buf);
            if (n <= 0) return cut_short(x);
            x->heard = 1;
            if (sb_append(&x->raw, buf, (size_t)n) != 0) {
                set_err(x->out, HTTP_ERR_IO, "out of memory");
                return -1;
            }
            continue;
        }

        size_t len = (size_t)(end - x->raw.data);
        if (parse_resp_head(x->raw.data, len, head) != 0) {
            set_err(x->out, HTTP_ERR_BAD_RESPONSE, "malformed HTTP response: %s", x->at);
            return -1;
        }
        x->raw.len -= len + 4;
        memmove(x->raw.data, x->raw.data + len + 4, x->raw.len + 1); /* (and its NUL) */
        if (head->status >= 200) return 0;
        free_resp_headers(head->headers, head->nheaders);
        memset(head, 0, sizeof *head);
    }
}

static int read_body(Exchange *x, const ParsedRespHead *head)
{
    const HttpClientReq *req = x->req;
    BodySink sink = { .max_bytes = req->max_body_bytes ? req->max_body_bytes : DEFAULT_MAX_BODY,
                      .on_chunk = req->on_chunk, .stream_ctx = req->stream_ctx, .buf = &x->body };
    HttpClientErr err = HTTP_OK;
    RespChunkDec chunks;
    memset(&chunks, 0, sizeof chunks);

    /* what came with the head, then what's read: up to the length given, the last chunk or the connection's end */
    unsigned char buf[16384];
    const unsigned char *data = (const unsigned char *)x->raw.data;
    size_t n = x->raw.len;
    uint64_t left = head->has_content_length ? (uint64_t)head->content_length : UINT64_MAX;
    size_t over = 0;
    int done = 0; /* -1: failed, as err or out says */
    for (;;) {
        if (head->is_chunked) {
            done = chunk_dec_feed(&chunks, data, n, &sink, &err);
            over = chunks.over;
        } else {
            size_t take = n > left ? (size_t)left : n;
            if (sink_feed(&sink, data, take) != 0) err = sink.err;
            left -= take;
            over = n - take;
            done = err != HTTP_OK ? -1 : left == 0;
        }
        if (done) {
            x->whole = done == 1 && !over;
            break;
        }
        ssize_t got = client_read_some(&x->conn, buf, sizeof buf);
        if (got <= 0) {
            done = got == 0 && !head->is_chunked && !head->has_content_length ? 1 : cut_short(x);
            break;
        }
        data = buf;
        n = (size_t)got;
    }
    sb_free(&chunks.line);

    if (err == HTTP_ERR_TOO_LARGE) set_err(x->out, err, "response exceeds size limit");
    else if (err == HTTP_ERR_ABORTED) set_err(x->out, err, "aborted by caller");
    else if (err == HTTP_ERR_BAD_RESPONSE) set_err(x->out, err, "malformed response body: %s", x->at);
    else if (err != HTTP_OK) set_err(x->out, err, "out of memory");
    return done == 1 ? 0 : -1;
}

static int read_reply(Exchange *x)
{
    const HttpClientReq *req = x->req;
    size_t most = req->max_body_bytes ? req->max_body_bytes : DEFAULT_MAX_BODY;
    ParsedRespHead head;
    memset(&head, 0, sizeof head);
    int rc = read_head(x, &head);
    int empty = (req->method && strcasecmp(req->method, "HEAD") == 0) || head.status == 204 || head.status == 304;
    if (rc == 0 && !empty && head.has_content_length && (uint64_t)head.content_length > most) {
        set_err(x->out, HTTP_ERR_TOO_LARGE, "response exceeds size limit");
        rc = -1;
    }
    if (rc == 0 && req->on_headers &&
        req->on_headers(head.status, head.headers, head.nheaders, head.content_length, req->stream_ctx) != 0) {
        set_err(x->out, HTTP_ERR_ABORTED, "aborted by caller");
        rc = -1;
    }
    if (rc == 0 && !empty) rc = read_body(x, &head);
    else x->whole = !x->raw.len;
    if (head.closes) x->whole = 0;
    if (rc != 0) {
        free_resp_headers(head.headers, head.nheaders);
        return -1;
    }
    x->out->status = head.status;
    x->out->headers = head.headers;
    x->out->nheaders = head.nheaders;
    x->out->content_length = head.content_length;
    if (req->on_chunk) return 0;
    x->out->body_len = x->body.len;
    x->out->body = sb_take(&x->body);
    if (x->out->body) return 0;
    http_client_resp_free(x->out);
    set_err(x->out, HTTP_ERR_IO, "out of memory");
    return -1;
}

int http_fetch(const HttpClientReq *req, WorkTask *task, HttpClientResp *out)
{
    memset(out, 0, sizeof *out);
    out->content_length = -1;

    ParsedUrl u, stand_in;
    const ParsedUrl *to = &u;
    if (url_parse(req->url, &u) != 0) {
        set_err(out, HTTP_ERR_BAD_URL, "bad URL: %s", req->url ? req->url : "");
        return -1;
    }
    for (size_t i = 0; i < req->nheaders; i++) {
        const HttpClientHeader *h = &req->headers[i];
        if (!h->name || !h->value || header_fits(h->value)) continue;
        set_err(out, HTTP_ERR_BAD_URL, "Invalid character in header content [\"%s\"]", h->name);
        return -1;
    }
    if (req->block_local && on_this_tv(u.host)) {
        set_err(out, HTTP_ERR_BLOCKED_LOCAL, "refused local host: %s", u.host);
        return -1;
    }
    const char *preview = env_str("HOMEPLUS_PREVIEW_HTTPS", NULL); /* (the tests' own: it may be this machine) */
    if (preview && strcmp(u.scheme, "https") == 0) {
        if (url_parse(preview, &stand_in) != 0) {
            set_err(out, HTTP_ERR_BAD_URL, "bad HOMEPLUS_PREVIEW_HTTPS: %s", preview);
            return -1;
        }
        to = &stand_in;
    }

    const char *method = req->method && req->method[0] ? req->method : "GET";
    int64_t deadline_at = req->deadline_ms > 0 ? monotonic_ms() + req->deadline_ms : 0;
    int check = req->block_local && to == &u;
    /* what can be asked twice, should the server have closed the connection it's asked over */
    int again = strcmp(to->scheme, "https") == 0 && (strcasecmp(method, "GET") == 0 || strcasecmp(method, "HEAD") == 0);
    char at[URL_HOST_MAX];
    url_host_port(to, at);
    for (;;) {
        Exchange x = { .req = req, .out = out, .conn = {
            .fd = -1, .task = task, .deadline_at = deadline_at,
            .idle_timeout_ms = req->timeout_ms > 0 ? req->timeout_ms : DEFAULT_TIMEOUT_MS,
        } };
        url_host_port(&u, x.at);
        int kept = again && kept_take(&x.conn, at, check);
        int ok = (kept || open_conn(&x, to, check) == 0) && send_request(&x, &u, to) == 0 && read_reply(&x) == 0;
        if (ok && x.whole && x.conn.ssl && !SSL_has_pending(x.conn.ssl)) kept_put(&x.conn, at, check); /* (more than its reply is no reply) */
        else client_conn_close(&x.conn);
        sb_free(&x.raw);
        sb_free(&x.body);
        if (ok) return 0;
        if (!kept || x.heard || x.conn.cancelled || x.conn.timed_out) return -1;
        http_client_resp_free(out); /* closed, without a word: over a connection of its own */
        again = 0;
    }
}

/* ------------------------------------------------------------------ JSON convenience wrapper */

/* req for JSON, with headers in all: the caller's, after "Accept" if it has none. -1 if they're too many. */
static int json_request(HttpClientReq *req, HttpClientHeader all[HTTP_JSON_HEADERS + 1], const char *method,
                        const char *url, const HttpClientHeader *headers, size_t nheaders,
                        const void *body, size_t body_len, int timeout_ms)
{
    if (nheaders > HTTP_JSON_HEADERS) return -1;
    size_t n = 0;
    if (!header_list_has(headers, nheaders, "Accept")) all[n++] = (HttpClientHeader){ "Accept", "application/json" };
    for (size_t i = 0; i < nheaders; i++) all[n++] = headers[i];
    *req = (HttpClientReq){
        .method = method, .url = url, .headers = all, .nheaders = n, .body = body, .body_len = body_len,
        .content_type = body && body_len > 0 ? "application/json" : NULL, .timeout_ms = timeout_ms,
        .deadline_ms = JSON_IN_ALL * (timeout_ms > 0 ? timeout_ms : DEFAULT_TIMEOUT_MS),
    };
    return 0;
}

/* (no JSON is no error: NULL, beside the status) */
static void json_response(const HttpClientResp *resp, cJSON *json, HttpJsonResp *out)
{
    memset(out, 0, sizeof *out);
    out->err = resp->err;
    out->status = resp->status;
    snprintf(out->error, sizeof out->error, "%s", resp->error);
    out->json = json;
}

int http_request_json(const char *method, const char *url,
                      const HttpClientHeader *headers, size_t nheaders,
                      const void *body, size_t body_len,
                      int timeout_ms, WorkTask *task, HttpJsonResp *out)
{
    HttpClientHeader all[HTTP_JSON_HEADERS + 1];
    HttpClientReq req;
    HttpClientResp resp;
    int rc = -1;
    if (json_request(&req, all, method, url, headers, nheaders, body, body_len, timeout_ms) == 0) {
        rc = http_fetch(&req, task, &resp);
    } else {
        memset(&resp, 0, sizeof resp);
        set_err(&resp, HTTP_ERR_IO, "too many headers");
    }
    json_response(&resp, js_parse(resp.body, resp.body_len), out);
    http_client_resp_free(&resp);
    return rc;
}

void http_json_resp_free(HttpJsonResp *resp)
{
    if (!resp) return;
    if (resp->json) {
        cJSON_Delete(resp->json);
        resp->json = NULL;
    }
}

/* ------------------------------------------------------------------ async wrappers */

typedef struct {
    HttpClientReq req; /* what it points at is the job's own */
    HttpClientResp resp;
    HttpClientCb cb;
    HttpJsonCb json_cb; /* in place of cb: the reply's JSON */
    cJSON *json;
    void *user_ctx;
    WorkPool *pool;
} AsyncFetchJob;

static void async_fetch_free(AsyncFetchJob *j)
{
    http_client_resp_free(&j->resp);
    cJSON_Delete(j->json);
    free((char *)j->req.method);
    free((char *)j->req.url);
    free((char *)j->req.content_type);
    free((void *)j->req.body);
    for (size_t i = 0; i < j->req.nheaders; i++) {
        free((char *)j->req.headers[i].name);
        free((char *)j->req.headers[i].value);
    }
    free((HttpClientHeader *)j->req.headers);
    free(j);
}

/* JSON is read here too, and a big one let go of here: a library of thousands of titles takes a while, in which the
 * loop would answer nothing else */
static void async_fetch_work(WorkTask *task, void *ctx)
{
    AsyncFetchJob *j = ctx;
    http_fetch(&j->req, task, &j->resp);
    if (!j->json_cb) return;
    j->json = js_parse(j->resp.body, j->resp.body_len);
    free(j->resp.body);
    j->resp.body = NULL;
}

static void async_drop_work(WorkTask *task, void *ctx)
{
    (void)task;
    AsyncFetchJob *j = ctx;
    cJSON_Delete(j->json);
    j->json = NULL;
}

static void async_drop_done(Loop *loop, void *ctx, int cancelled)
{
    (void)loop;
    (void)cancelled;
    async_fetch_free(ctx);
}

static void async_fetch_done(Loop *loop, void *ctx, int cancelled)
{
    AsyncFetchJob *j = ctx;
    if (cancelled && j->resp.err == HTTP_OK && j->resp.status == 0) set_err(&j->resp, HTTP_ERR_CANCELLED, "request cancelled");
    if (j->json_cb) {
        HttpJsonResp r;
        json_response(&j->resp, j->json, &r);
        j->json_cb(loop, &r, j->user_ctx);
        j->json = r.json; /* (NULL if it was taken) */
        if (j->json && j->resp.body_len > 65536 && work_submit(j->pool, async_drop_work, async_drop_done, j)) return;
    } else {
        j->cb(loop, &j->resp, j->user_ctx);
    }
    async_fetch_free(j);
}

static char *dup_or_null(const char *s, int *ok)
{
    char *copy = s ? strdup(s) : NULL;
    if (s && !copy) *ok = 0;
    return copy;
}

static WorkId fetch_async(WorkPool *pool, const HttpClientReq *req, HttpClientCb cb, HttpJsonCb json_cb, void *ctx)
{
    if (!pool || !req->url || (!cb && !json_cb)) return 0;
    AsyncFetchJob *j = calloc(1, sizeof *j);
    if (!j) return 0;
    j->cb = cb;
    j->json_cb = json_cb;
    j->user_ctx = ctx;
    j->pool = pool;

    int ok = 1;
    HttpClientHeader *headers = req->nheaders ? calloc(req->nheaders, sizeof *headers) : NULL;
    void *body = req->body_len ? malloc(req->body_len) : NULL;
    j->req = *req;
    j->req.method = dup_or_null(req->method, &ok);
    j->req.url = dup_or_null(req->url, &ok);
    j->req.content_type = dup_or_null(req->content_type, &ok);
    j->req.headers = headers;
    j->req.nheaders = headers ? req->nheaders : 0;
    j->req.body = body;
    for (size_t i = 0; i < j->req.nheaders; i++) {
        headers[i].name = dup_or_null(req->headers[i].name, &ok);
        headers[i].value = dup_or_null(req->headers[i].value, &ok);
    }
    if (body) memcpy(body, req->body, req->body_len);

    WorkId id = ok && (headers || !req->nheaders) && (body || !req->body_len)
        ? work_submit(pool, async_fetch_work, async_fetch_done, j) : 0;
    if (id == 0) async_fetch_free(j);
    return id;
}

WorkId http_fetch_async(WorkPool *pool, Loop *loop, const HttpClientReq *req,
                        HttpClientCb cb, void *ctx)
{
    (void)loop;
    return fetch_async(pool, req, cb, NULL, ctx);
}

WorkId http_request_json_async(WorkPool *pool, Loop *loop,
                               const char *method, const char *url,
                               const HttpClientHeader *headers, size_t nheaders,
                               const void *body, size_t body_len,
                               int timeout_ms, HttpJsonCb cb, void *ctx)
{
    (void)loop;
    HttpClientHeader all[HTTP_JSON_HEADERS + 1];
    HttpClientReq req;
    return json_request(&req, all, method, url, headers, nheaders, body, body_len, timeout_ms) == 0
        ? fetch_async(pool, &req, NULL, cb, ctx) : 0;
}

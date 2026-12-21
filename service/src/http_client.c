/* Home+ native service: blocking HTTP/HTTPS client + WorkPool async wrapper. */
#include "http_client.h"
#include "util.h"

#include <arpa/inet.h>
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <netdb.h>
#include <netinet/in.h>
#include <poll.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <unistd.h>

#include <openssl/err.h>
#include <openssl/ssl.h>
#include <openssl/x509v3.h>
#include <zlib.h>

#ifndef MSG_NOSIGNAL
#define MSG_NOSIGNAL 0
#endif

#define DEFAULT_TIMEOUT_MS    10000
#define DEFAULT_MAX_BODY      (4 * 1024 * 1024)
#define MAX_RESP_HEADER_BYTES 65536
#define MAX_RESP_HEADERS      128
#define MAX_URL_LEN           4096

/* ------------------------------------------------------------------ global TLS context */

static pthread_mutex_t g_ssl_mu = PTHREAD_MUTEX_INITIALIZER;
static SSL_CTX *g_ssl_ctx = NULL;
static SSL_CTX *g_ssl_ctx_insecure = NULL;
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

static SSL_CTX *acquire_ssl_ctx(int insecure, char *err_buf, size_t err_cap)
{
    pthread_mutex_lock(&g_ssl_mu);

    if (insecure) {
        if (!g_ssl_ctx_insecure) {
            SSL_CTX *ctx = SSL_CTX_new(TLS_client_method());
            if (!ctx) {
                pthread_mutex_unlock(&g_ssl_mu);
                snprintf(err_buf, err_cap, "SSL_CTX_new failed");
                return NULL;
            }
            SSL_CTX_set_min_proto_version(ctx, TLS1_2_VERSION);
            SSL_CTX_set_verify(ctx, SSL_VERIFY_NONE, NULL);
            g_ssl_ctx_insecure = ctx;
        }
        SSL_CTX *ret = g_ssl_ctx_insecure;
        SSL_CTX_up_ref(ret);
        pthread_mutex_unlock(&g_ssl_mu);
        return ret;
    }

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
        SSL_CTX_set_default_verify_paths(ctx);
        if (ca_file[0]) {
            if (SSL_CTX_load_verify_locations(ctx, ca_file, NULL) != 1) {
                if (explicit_env) {
                    unsigned long e = ERR_get_error();
                    char eb[128] = "";
                    ERR_error_string_n(e, eb, sizeof eb);
                    SSL_CTX_free(ctx);
                    pthread_mutex_unlock(&g_ssl_mu);
                    snprintf(err_buf, err_cap, "failed to load CA file %s: %s", ca_file, eb);
                    return NULL;
                }
                ERR_clear_error();
            }
        }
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
    pthread_mutex_lock(&g_ssl_mu);
    if (g_ssl_ctx) {
        SSL_CTX_free(g_ssl_ctx);
        g_ssl_ctx = NULL;
    }
    if (g_ssl_ctx_insecure) {
        SSL_CTX_free(g_ssl_ctx_insecure);
        g_ssl_ctx_insecure = NULL;
    }
    g_ssl_ca_path[0] = '\0';
    pthread_mutex_unlock(&g_ssl_mu);
}

/* ------------------------------------------------------------------ small helpers */

static int set_client_sock_flags(int fd)
{
    int fl = fcntl(fd, F_GETFL, 0);
    if (fl < 0 || fcntl(fd, F_SETFL, fl | O_NONBLOCK) < 0) return -1;
    int fdfl = fcntl(fd, F_GETFD, 0);
    if (fdfl >= 0) fcntl(fd, F_SETFD, fdfl | FD_CLOEXEC);
#ifdef SO_NOSIGPIPE
    int one = 1;
    setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof one);
#endif
    return 0;
}

static int is_ip_literal(const char *host)
{
    struct in_addr a4;
    struct in6_addr a6;
    if (!host || !host[0]) return 0;
    return inet_pton(AF_INET, host, &a4) == 1 || inet_pton(AF_INET6, host, &a6) == 1;
}

static void format_host_port(const ParsedUrl *u, char *out, size_t cap)
{
    int def = (strcmp(u->scheme, "https") == 0 || strcmp(u->scheme, "wss") == 0) ? 443 : 80;
    int v6 = (strchr(u->host, ':') != NULL);
    int show_port = (u->port > 0 && u->port != def);
    if (v6 && show_port) snprintf(out, cap, "[%s]:%d", u->host, u->port);
    else if (v6) snprintf(out, cap, "[%s]", u->host);
    else if (show_port) snprintf(out, cap, "%s:%d", u->host, u->port);
    else snprintf(out, cap, "%s", u->host);
}

static int has_token_ci(const char *value, const char *token)
{
    if (!value || !token) return 0;
    size_t tlen = strlen(token);
    const char *p = value;
    while (*p) {
        while (*p == ' ' || *p == '\t' || *p == ',') p++;
        const char *start = p;
        while (*p && *p != ',') p++;
        const char *end = p;
        while (end > start && (end[-1] == ' ' || end[-1] == '\t')) end--;
        if ((size_t)(end - start) == tlen && strncasecmp(start, token, tlen) == 0) return 1;
    }
    return 0;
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

static char *dup_range(const char *s, size_t len)
{
    char *p = malloc(len + 1);
    if (!p) return NULL;
    if (len) memcpy(p, s, len);
    p[len] = '\0';
    return p;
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
    int eof_unexpected;
    char tls_err[256];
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

static int client_connect_host(ClientConn *c, const ParsedUrl *u, int check_resolved_local,
                               int *blocked_local)
{
    *blocked_local = 0;
    if (c->task && work_is_cancelled(c->task)) {
        c->cancelled = 1;
        return -1;
    }

    char port_str[16];
    snprintf(port_str, sizeof port_str, "%d", url_effective_port(u));

    struct addrinfo hints;
    memset(&hints, 0, sizeof hints);
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;

    struct addrinfo *res = NULL;
    int gai = getaddrinfo(u->host, port_str, &hints, &res);
    if (gai != 0 || !res) {
        return -1;
    }

    if (check_resolved_local) {
        for (struct addrinfo *ai = res; ai; ai = ai->ai_next) {
            if (on_this_tv_sockaddr(ai->ai_addr)) {
                freeaddrinfo(res);
                *blocked_local = 1;
                return -1;
            }
        }
    }

    int connected = 0;
    for (struct addrinfo *ai = res; ai && !connected; ai = ai->ai_next) {
        if (c->task && work_is_cancelled(c->task)) {
            c->cancelled = 1;
            break;
        }
        int64_t t0 = monotonic_ms();
        if (client_remaining_ms(c, t0) <= 0) break;

        int fd = socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol);
        if (fd < 0) continue;
        if (set_client_sock_flags(fd) != 0) {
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

        int rc = connect(fd, ai->ai_addr, ai->ai_addrlen);
        if (rc == 0) {
            connected = 1;
            break;
        }
        if (errno == EINPROGRESS) {
            if (client_wait_io(c, 1, t0) == 0) {
                int so_err = 0;
                socklen_t sl = sizeof so_err;
                if (getsockopt(fd, SOL_SOCKET, SO_ERROR, &so_err, &sl) == 0 && so_err == 0) {
                    connected = 1;
                    break;
                }
            }
        }
        client_conn_close(c);
        if (c->cancelled || c->timed_out) break;
    }

    freeaddrinfo(res);
    return connected ? 0 : -1;
}

static int client_tls_handshake(ClientConn *c, const char *host, int insecure)
{
    c->ssl_ctx = acquire_ssl_ctx(insecure, c->tls_err, sizeof c->tls_err);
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
    if (!insecure && host && host[0]) {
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
        if (!insecure && vr != X509_V_OK) {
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
            if (se == SSL_ERROR_ZERO_RETURN) return 0;
            if (se == SSL_ERROR_SYSCALL && k == 0) {
                c->eof_unexpected = 1;
                return 0;
            }
#ifdef SSL_R_UNEXPECTED_EOF_WHILE_READING
            if (se == SSL_ERROR_SSL &&
                ERR_GET_REASON(ERR_peek_last_error()) == SSL_R_UNEXPECTED_EOF_WHILE_READING) {
                c->eof_unexpected = 1;
                return 0;
            }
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

/* ------------------------------------------------------------------ body sink + zlib */

typedef enum {
    ENC_IDENTITY = 0,
    ENC_GZIP,
    ENC_DEFLATE
} ContentEnc;

typedef struct {
    size_t max_bytes;
    size_t out_bytes;
    HttpOnChunkCb on_chunk;
    void *stream_ctx;
    StrBuf *buf;
    ContentEnc enc;
    z_stream zs;
    int zs_init;
    int zs_tried_raw;
    int zs_done;
    HttpClientErr err;
} BodySink;

static void sink_init(BodySink *s, size_t max_bytes, ContentEnc enc,
                      HttpOnChunkCb on_chunk, void *stream_ctx, StrBuf *buf)
{
    memset(s, 0, sizeof *s);
    s->max_bytes = max_bytes;
    s->enc = enc;
    s->on_chunk = on_chunk;
    s->stream_ctx = stream_ctx;
    s->buf = buf;
    s->err = HTTP_OK;
}

static void sink_free(BodySink *s)
{
    if (s->zs_init) {
        inflateEnd(&s->zs);
        s->zs_init = 0;
    }
}

static int sink_emit(BodySink *s, const unsigned char *data, size_t len)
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

static int sink_feed(BodySink *s, const unsigned char *data, size_t len)
{
    if (len == 0) return 0;
    if (s->enc == ENC_IDENTITY) return sink_emit(s, data, len);

    if (!s->zs_init) {
        int wbits = (s->enc == ENC_GZIP) ? (15 + 32) : 15;
        if (inflateInit2(&s->zs, wbits) != Z_OK) {
            s->err = HTTP_ERR_IO;
            return -1;
        }
        s->zs_init = 1;
    }

    unsigned char out[16384];
    s->zs.next_in = (Bytef *)(uintptr_t)data;
    s->zs.avail_in = (uInt)len;

    while (s->zs.avail_in > 0 && !s->zs_done) {
        s->zs.next_out = out;
        s->zs.avail_out = (uInt)sizeof out;
        int zr = inflate(&s->zs, Z_NO_FLUSH);

        if (zr == Z_DATA_ERROR && s->enc == ENC_DEFLATE && !s->zs_tried_raw && s->out_bytes == 0) {
            /* Some servers send raw deflate without zlib wrapper */
            inflateEnd(&s->zs);
            memset(&s->zs, 0, sizeof s->zs);
            if (inflateInit2(&s->zs, -15) != Z_OK) {
                s->zs_init = 0;
                s->err = HTTP_ERR_IO;
                return -1;
            }
            s->zs_tried_raw = 1;
            s->zs.next_in = (Bytef *)(uintptr_t)data;
            s->zs.avail_in = (uInt)len;
            continue;
        }

        size_t produced = sizeof out - s->zs.avail_out;
        if (produced > 0 && sink_emit(s, out, produced) != 0) return -1;

        if (zr == Z_STREAM_END) {
            s->zs_done = 1;
            break;
        }
        if (zr != Z_OK && zr != Z_BUF_ERROR) {
            s->err = HTTP_ERR_BAD_RESPONSE;
            return -1;
        }
        if (zr == Z_BUF_ERROR && produced == 0) break;
    }
    return 0;
}

static int sink_finish(BodySink *s)
{
    if (!s->zs_init || s->zs_done) return 0;
    unsigned char out[4096];
    s->zs.next_in = Z_NULL;
    s->zs.avail_in = 0;
    for (;;) {
        s->zs.next_out = out;
        s->zs.avail_out = (uInt)sizeof out;
        int zr = inflate(&s->zs, Z_FINISH);
        size_t produced = sizeof out - s->zs.avail_out;
        if (produced > 0 && sink_emit(s, out, produced) != 0) return -1;
        if (zr == Z_STREAM_END) {
            s->zs_done = 1;
            return 0;
        }
        if (zr == Z_OK || (zr == Z_BUF_ERROR && produced > 0)) continue;
        s->err = HTTP_ERR_TRUNCATED;
        return -1;
    }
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
    ContentEnc enc;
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
            hdrs[n].name = dup_range(p, (size_t)(colon - p));
            hdrs[n].value = dup_range(vs, (size_t)(ve - vs));
            if (!hdrs[n].name || !hdrs[n].value) {
                free(hdrs[n].name);
                free(hdrs[n].value);
                free_resp_headers(hdrs, n);
                return -1;
            }
            if (strcasecmp(hdrs[n].name, "Transfer-Encoding") == 0) {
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
            } else if (strcasecmp(hdrs[n].name, "Content-Encoding") == 0) {
                if (has_token_ci(hdrs[n].value, "gzip") || has_token_ci(hdrs[n].value, "x-gzip")) {
                    out->enc = ENC_GZIP;
                } else if (has_token_ci(hdrs[n].value, "deflate")) {
                    out->enc = ENC_DEFLATE;
                }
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

int http_fetch(const HttpClientReq *req, WorkTask *task, HttpClientResp *out)
{
    if (!out) return -1;
    memset(out, 0, sizeof *out);
    out->content_length = -1;

    if (!req || !req->url || !req->url[0]) {
        set_err(out, HTTP_ERR_BAD_URL, "bad URL: %s", (req && req->url) ? req->url : "");
        return -1;
    }

    int idle_ms = req->timeout_ms > 0 ? req->timeout_ms : DEFAULT_TIMEOUT_MS;
    int64_t deadline_at = req->deadline_ms > 0 ? monotonic_ms() + req->deadline_ms : 0;
    size_t max_body = req->max_body_bytes > 0 ? req->max_body_bytes : DEFAULT_MAX_BODY;
    int max_redirects = req->max_redirects > 0 ? req->max_redirects : 0;

    char cur_url[MAX_URL_LEN];
    snprintf(cur_url, sizeof cur_url, "%s", req->url);

    char cur_method[16];
    snprintf(cur_method, sizeof cur_method, "%s", (req->method && req->method[0]) ? req->method : "GET");
    const void *cur_body = req->body;
    size_t cur_body_len = req->body_len;
    int cross_origin = 0;

    ParsedUrl init_u;
    int have_init_u = 0;

    const char *preview_https = env_str("HOMEPLUS_PREVIEW_HTTPS", NULL);

    for (int hop = 0; hop <= max_redirects; hop++) {
        if (task && work_is_cancelled(task)) {
            set_err(out, HTTP_ERR_CANCELLED, "request cancelled");
            return -1;
        }

        ParsedUrl orig_u;
        if (url_parse(cur_url, &orig_u) != 0) {
            set_err(out, HTTP_ERR_BAD_URL, "bad URL: %s", cur_url);
            return -1;
        }
        int is_http = (strcmp(orig_u.scheme, "http") == 0);
        int is_https = (strcmp(orig_u.scheme, "https") == 0);
        if (!is_http && !is_https) {
            set_err(out, HTTP_ERR_UNSUPPORTED_URL, "unsupported URL: %s", cur_url);
            return -1;
        }
        if (!have_init_u) {
            init_u = orig_u;
            have_init_u = 1;
        }

        char host_port[300];
        format_host_port(&orig_u, host_port, sizeof host_port);

        /* SSRF check on ORIGINAL URL host BEFORE HOMEPLUS_PREVIEW_HTTPS rewrite */
        int enforce_local = req->block_local && !(hop == 0 && req->allow_initial_local);
        if (enforce_local && on_this_tv(orig_u.host)) {
            set_err(out, HTTP_ERR_BLOCKED_LOCAL, "refused local host: %s", orig_u.host);
            return -1;
        }

        /* Optional HOMEPLUS_PREVIEW_HTTPS rewrite (https:// only; bypasses DNS local block ONLY for rewritten hop) */
        ParsedUrl conn_u = orig_u;
        int bypass_dns_local = 0;
        if (is_https && preview_https) {
            size_t plen = strlen(preview_https);
            while (plen > 0 && preview_https[plen - 1] == '/') plen--;
            char rw[MAX_URL_LEN];
            int n = snprintf(rw, sizeof rw, "%.*s%s", (int)plen, preview_https, orig_u.raw_path);
            if (n <= 0 || (size_t)n >= sizeof rw || url_parse(rw, &conn_u) != 0) {
                set_err(out, HTTP_ERR_BAD_URL, "bad HOMEPLUS_PREVIEW_HTTPS rewrite: %s", preview_https);
                return -1;
            }
            bypass_dns_local = 1;
        }

        int use_tls = (strcmp(conn_u.scheme, "https") == 0);

        ClientConn conn;
        memset(&conn, 0, sizeof conn);
        conn.fd = -1;
        conn.task = task;
        conn.idle_timeout_ms = idle_ms;
        conn.deadline_at = deadline_at;

        int blocked_local = 0;
        if (client_connect_host(&conn, &conn_u, enforce_local && !bypass_dns_local, &blocked_local) != 0) {
            if (blocked_local) {
                set_err(out, HTTP_ERR_BLOCKED_LOCAL, "%s is the TV itself", orig_u.host);
            } else if (conn.cancelled) {
                set_err(out, HTTP_ERR_CANCELLED, "request cancelled");
            } else if (conn.timed_out) {
                set_err(out, HTTP_ERR_TIMEOUT, "timed out: %s", host_port);
            } else {
                set_err(out, HTTP_ERR_CONNECT, "connect failed: %s", host_port);
            }
            client_conn_close(&conn);
            return -1;
        }

        if (use_tls) {
            if (client_tls_handshake(&conn, conn_u.host, req->insecure_skip_verify) != 0) {
                if (conn.cancelled) {
                    set_err(out, HTTP_ERR_CANCELLED, "request cancelled");
                } else if (conn.timed_out) {
                    set_err(out, HTTP_ERR_TIMEOUT, "timed out: %s", host_port);
                } else {
                    set_err(out, HTTP_ERR_TLS, "%s", conn.tls_err[0] ? conn.tls_err : "TLS handshake failed");
                }
                client_conn_close(&conn);
                return -1;
            }
        }

        /* Build HTTP/1.1 request */
        StrBuf rbuf;
        sb_init(&rbuf);
        char conn_host_hdr[300];
        format_host_port(&conn_u, conn_host_hdr, sizeof conn_host_hdr);

        int dropped_body = (cur_body == NULL && req->body != NULL);
        sb_printf(&rbuf, "%s %s HTTP/1.1\r\n", cur_method, conn_u.raw_path);
        if (!header_list_has(req->headers, req->nheaders, "Host")) {
            sb_printf(&rbuf, "Host: %s\r\n", conn_host_hdr);
        }
        if (!header_list_has(req->headers, req->nheaders, "User-Agent")) {
            sb_puts(&rbuf, "User-Agent: HomePlus (webOS)\r\n");
        }
        if (!header_list_has(req->headers, req->nheaders, "Connection")) {
            sb_puts(&rbuf, "Connection: close\r\n");
        }
        if (!header_list_has(req->headers, req->nheaders, "Accept-Encoding")) {
            sb_puts(&rbuf, "Accept-Encoding: gzip, deflate\r\n");
        }
        if (!cross_origin && orig_u.userinfo[0] &&
            !header_list_has(req->headers, req->nheaders, "Authorization")) {
            append_basic_auth(&rbuf, orig_u.userinfo);
        }
        if (!dropped_body && req->content_type && req->content_type[0] &&
            !header_list_has(req->headers, req->nheaders, "Content-Type")) {
            sb_printf(&rbuf, "Content-Type: %s\r\n", req->content_type);
        }
        if ((cur_body_len > 0 || strcasecmp(cur_method, "POST") == 0 || strcasecmp(cur_method, "PUT") == 0) &&
            !header_list_has(req->headers, req->nheaders, "Content-Length")) {
            sb_printf(&rbuf, "Content-Length: %zu\r\n", cur_body_len);
        }
        for (size_t i = 0; i < req->nheaders; i++) {
            const char *hn = req->headers[i].name;
            const char *hv = req->headers[i].value;
            if (!hn || !hn[0] || !hv) continue;
            if (cross_origin && (strcasecmp(hn, "Authorization") == 0 || strcasecmp(hn, "Cookie") == 0)) continue;
            if (dropped_body && (strcasecmp(hn, "Content-Length") == 0 || strcasecmp(hn, "Content-Type") == 0)) continue;
            sb_printf(&rbuf, "%s: %s\r\n", hn, hv);
        }
        sb_puts(&rbuf, "\r\n");

        int werr = client_write_all(&conn, rbuf.data, rbuf.len);
        sb_free(&rbuf);
        if (werr == 0 && cur_body && cur_body_len > 0) {
            werr = client_write_all(&conn, cur_body, cur_body_len);
        }
        if (werr != 0) {
            if (conn.cancelled) set_err(out, HTTP_ERR_CANCELLED, "request cancelled");
            else if (conn.timed_out) set_err(out, HTTP_ERR_TIMEOUT, "timed out: %s", host_port);
            else set_err(out, HTTP_ERR_IO, "write failed: %s", host_port);
            client_conn_close(&conn);
            return -1;
        }

        /* Read response headers (skipping any 1xx interim responses) */
        StrBuf raw;
        sb_init(&raw);
        ParsedRespHead head;
        memset(&head, 0, sizeof head);
        size_t body_off = 0;

        for (;;) {
            const char *sep = NULL;
            for (;;) {
                if (raw.len >= 4) {
                    for (size_t i = 0; i + 3 < raw.len; i++) {
                        if (raw.data[i] == '\r' && raw.data[i + 1] == '\n' &&
                            raw.data[i + 2] == '\r' && raw.data[i + 3] == '\n') {
                            sep = raw.data + i;
                            break;
                        }
                    }
                }
                if (sep) break;
                if (raw.len >= MAX_RESP_HEADER_BYTES) {
                    sb_free(&raw);
                    client_conn_close(&conn);
                    set_err(out, HTTP_ERR_BAD_RESPONSE, "response headers too large: %s", host_port);
                    return -1;
                }
                char tmp[4096];
                ssize_t k = client_read_some(&conn, tmp, sizeof tmp);
                if (k > 0) {
                    if (sb_append(&raw, tmp, (size_t)k) != 0) {
                        sb_free(&raw);
                        client_conn_close(&conn);
                        set_err(out, HTTP_ERR_IO, "out of memory");
                        return -1;
                    }
                    continue;
                }
                sb_free(&raw);
                if (conn.cancelled) set_err(out, HTTP_ERR_CANCELLED, "request cancelled");
                else if (conn.timed_out) set_err(out, HTTP_ERR_TIMEOUT, "timed out: %s", host_port);
                else if (k == 0) set_err(out, HTTP_ERR_TRUNCATED, "connection closed before the reply was complete: %s", host_port);
                else set_err(out, HTTP_ERR_IO, "read failed: %s", host_port);
                client_conn_close(&conn);
                return -1;
            }

            size_t hdr_end = (size_t)(sep - raw.data);
            body_off = hdr_end + 4;
            if (parse_resp_head(raw.data, hdr_end, &head) != 0) {
                sb_free(&raw);
                client_conn_close(&conn);
                set_err(out, HTTP_ERR_BAD_RESPONSE, "malformed HTTP response: %s", host_port);
                return -1;
            }

            if (head.status >= 100 && head.status < 200) {
                free_resp_headers(head.headers, head.nheaders);
                memset(&head, 0, sizeof head);
                size_t rem = raw.len - body_off;
                if (rem > 0) memmove(raw.data, raw.data + body_off, rem);
                raw.len = rem;
                if (raw.data) raw.data[rem] = '\0';
                continue;
            }
            break;
        }

        /* Handle 3xx redirects when max_redirects > 0 */
        const char *loc = http_headers_get(head.headers, head.nheaders, "Location");
        if (loc && loc[0] &&
            (head.status == 301 || head.status == 302 || head.status == 303 ||
             head.status == 307 || head.status == 308)) {
            if (hop < max_redirects) {
                char next_url[MAX_URL_LEN];
                int rrc = url_resolve(cur_url, loc, next_url, sizeof next_url);
                int status = head.status;
                free_resp_headers(head.headers, head.nheaders);
                sb_free(&raw);
                client_conn_close(&conn);
                if (rrc != 0) {
                    set_err(out, HTTP_ERR_BAD_URL, "bad redirect Location: %s", loc);
                    return -1;
                }
                ParsedUrl next_u;
                if (url_parse(next_url, &next_u) != 0) {
                    set_err(out, HTTP_ERR_BAD_URL, "bad redirect URL: %s", next_url);
                    return -1;
                }
                if (strcmp(next_u.scheme, "http") != 0 && strcmp(next_u.scheme, "https") != 0) {
                    set_err(out, HTTP_ERR_UNSUPPORTED_URL, "unsupported URL: %s", next_url);
                    return -1;
                }
                if (strcmp(next_u.scheme, init_u.scheme) != 0 ||
                    strcmp(next_u.host, init_u.host) != 0 ||
                    url_effective_port(&next_u) != url_effective_port(&init_u)) {
                    cross_origin = 1;
                }
                if (status == 303 || ((status == 301 || status == 302) && strcasecmp(cur_method, "POST") == 0)) {
                    snprintf(cur_method, sizeof cur_method, "GET");
                    cur_body = NULL;
                    cur_body_len = 0;
                }
                snprintf(cur_url, sizeof cur_url, "%s", next_url);
                continue;
            }
            /* Reached max_redirects: if caller enabled redirects and still got 3xx, report TOO_MANY_REDIRECTS */
            if (max_redirects > 0) {
                free_resp_headers(head.headers, head.nheaders);
                sb_free(&raw);
                client_conn_close(&conn);
                set_err(out, HTTP_ERR_TOO_MANY_REDIRECTS, "too many redirects");
                return -1;
            }
        }

        /* Final response: check declared Content-Length against max_body up front */
        int no_body = (strcasecmp(cur_method, "HEAD") == 0) ||
                      head.status == 204 || head.status == 304;
        if (!no_body && !head.is_chunked && head.has_content_length &&
            max_body > 0 && (uint64_t)head.content_length > (uint64_t)max_body) {
            free_resp_headers(head.headers, head.nheaders);
            sb_free(&raw);
            client_conn_close(&conn);
            set_err(out, HTTP_ERR_TOO_LARGE, "response exceeds size limit");
            return -1;
        }

        /* Notify streaming headers callback if supplied */
        if (req->on_headers) {
            int hr = req->on_headers(head.status, head.headers, head.nheaders,
                                     head.is_chunked ? -1 : head.content_length,
                                     req->stream_ctx);
            if (hr != 0) {
                free_resp_headers(head.headers, head.nheaders);
                sb_free(&raw);
                client_conn_close(&conn);
                set_err(out, HTTP_ERR_ABORTED, "aborted by caller");
                return -1;
            }
        }

        /* Read and decode body */
        StrBuf body_buf;
        sb_init(&body_buf);
        BodySink sink;
        sink_init(&sink, max_body, head.enc, req->on_chunk, req->stream_ctx, &body_buf);

        HttpClientErr berr = HTTP_OK;
        if (!no_body) {
            const unsigned char *leftover = (const unsigned char *)(raw.data + body_off);
            size_t leftover_len = raw.len - body_off;

            if (head.is_chunked) {
                RespChunkDec cd;
                memset(&cd, 0, sizeof cd);
                sb_init(&cd.line);

                int done = 0;
                if (leftover_len > 0) {
                    done = chunk_dec_feed(&cd, leftover, leftover_len, &sink, &berr);
                }
                while (done == 0) {
                    unsigned char tmp[16384];
                    ssize_t k = client_read_some(&conn, tmp, sizeof tmp);
                    if (k > 0) {
                        done = chunk_dec_feed(&cd, tmp, (size_t)k, &sink, &berr);
                        continue;
                    }
                    if (conn.cancelled) berr = HTTP_ERR_CANCELLED;
                    else if (conn.timed_out) berr = HTTP_ERR_TIMEOUT;
                    else if (k == 0) berr = HTTP_ERR_TRUNCATED;
                    else berr = HTTP_ERR_IO;
                    break;
                }
                sb_free(&cd.line);
            } else if (head.has_content_length) {
                uint64_t expected = (uint64_t)head.content_length;
                uint64_t got = 0;
                if (leftover_len > 0 && expected > 0) {
                    size_t take = (uint64_t)leftover_len > expected ? (size_t)expected : leftover_len;
                    if (sink_feed(&sink, leftover, take) != 0) berr = sink.err;
                    got += take;
                }
                while (berr == HTTP_OK && got < expected) {
                    unsigned char tmp[16384];
                    uint64_t rem = expected - got;
                    size_t want = rem < sizeof tmp ? (size_t)rem : sizeof tmp;
                    ssize_t k = client_read_some(&conn, tmp, want);
                    if (k > 0) {
                        if (sink_feed(&sink, tmp, (size_t)k) != 0) {
                            berr = sink.err;
                            break;
                        }
                        got += (uint64_t)k;
                        continue;
                    }
                    if (conn.cancelled) berr = HTTP_ERR_CANCELLED;
                    else if (conn.timed_out) berr = HTTP_ERR_TIMEOUT;
                    else if (k == 0) berr = HTTP_ERR_TRUNCATED;
                    else berr = HTTP_ERR_TRUNCATED;
                    break;
                }
            } else {
                /* Close-delimited body (HTTP/1.0 or Connection: close without Content-Length) */
                if (leftover_len > 0) {
                    if (sink_feed(&sink, leftover, leftover_len) != 0) berr = sink.err;
                }
                while (berr == HTTP_OK) {
                    unsigned char tmp[16384];
                    ssize_t k = client_read_some(&conn, tmp, sizeof tmp);
                    if (k > 0) {
                        if (sink_feed(&sink, tmp, (size_t)k) != 0) {
                            berr = sink.err;
                            break;
                        }
                        continue;
                    }
                    if (k == 0) break;
                    if (conn.cancelled) berr = HTTP_ERR_CANCELLED;
                    else if (conn.timed_out) berr = HTTP_ERR_TIMEOUT;
                    else berr = HTTP_ERR_IO;
                    break;
                }
            }

            if (berr == HTTP_OK && sink_finish(&sink) != 0) {
                berr = sink.err;
            }
        }

        sink_free(&sink);
        sb_free(&raw);
        client_conn_close(&conn);

        if (berr != HTTP_OK) {
            sb_free(&body_buf);
            free_resp_headers(head.headers, head.nheaders);
            switch (berr) {
            case HTTP_ERR_CANCELLED:
                set_err(out, berr, "request cancelled");
                break;
            case HTTP_ERR_TIMEOUT:
                set_err(out, berr, "timed out: %s", host_port);
                break;
            case HTTP_ERR_TRUNCATED:
                set_err(out, berr, "connection closed before the reply was complete: %s", host_port);
                break;
            case HTTP_ERR_TOO_LARGE:
                set_err(out, berr, "response exceeds size limit");
                break;
            case HTTP_ERR_ABORTED:
                set_err(out, berr, "aborted by caller");
                break;
            case HTTP_ERR_BAD_RESPONSE:
                set_err(out, berr, "malformed response body: %s", host_port);
                break;
            default:
                set_err(out, berr, "read failed: %s", host_port);
                break;
            }
            return -1;
        }

        out->err = HTTP_OK;
        out->status = head.status;
        out->headers = head.headers;
        out->nheaders = head.nheaders;
        out->content_length = head.content_length;
        if (!req->on_chunk) {
            out->body_len = body_buf.len;
            out->body = sb_take(&body_buf);
            if (!out->body) {
                http_client_resp_free(out);
                set_err(out, HTTP_ERR_IO, "out of memory");
                return -1;
            }
        } else {
            sb_free(&body_buf);
            out->body = NULL;
            out->body_len = 0;
        }
        return 0;
    }

    set_err(out, HTTP_ERR_TOO_MANY_REDIRECTS, "too many redirects");
    return -1;
}

/* ------------------------------------------------------------------ JSON convenience wrapper */

int http_request_json(const char *method, const char *url,
                      const HttpClientHeader *headers, size_t nheaders,
                      const void *body, size_t body_len,
                      int timeout_ms, WorkTask *task, HttpJsonResp *out)
{
    if (!out) return -1;
    memset(out, 0, sizeof *out);

    HttpClientHeader stack_hdrs[32];
    HttpClientHeader *all_hdrs = stack_hdrs;
    size_t extra = 0;
    int need_accept = !header_list_has(headers, nheaders, "Accept");
    if (need_accept) extra++;

    size_t total = nheaders + extra;
    if (total > sizeof stack_hdrs / sizeof stack_hdrs[0]) {
        all_hdrs = malloc(total * sizeof *all_hdrs);
        if (!all_hdrs) {
            out->err = HTTP_ERR_IO;
            snprintf(out->error, sizeof out->error, "out of memory");
            return -1;
        }
    }
    size_t idx = 0;
    if (need_accept) {
        all_hdrs[idx].name = "Accept";
        all_hdrs[idx].value = "application/json";
        idx++;
    }
    for (size_t i = 0; i < nheaders; i++) all_hdrs[idx++] = headers[i];

    HttpClientReq req;
    memset(&req, 0, sizeof req);
    req.method = method ? method : "GET";
    req.url = url;
    req.headers = all_hdrs;
    req.nheaders = total;
    req.body = body;
    req.body_len = body_len;
    req.content_type = (body && body_len > 0) ? "application/json" : NULL;
    req.timeout_ms = timeout_ms > 0 ? timeout_ms : DEFAULT_TIMEOUT_MS;
    req.max_body_bytes = DEFAULT_MAX_BODY;
    req.max_redirects = 0; /* matches service/net.js (no redirect following by default) */

    HttpClientResp resp;
    int rc = http_fetch(&req, task, &resp);
    if (all_hdrs != stack_hdrs) free(all_hdrs);

    out->err = resp.err;
    out->status = resp.status;
    snprintf(out->error, sizeof out->error, "%s", resp.error);
    if (rc == 0 && resp.body && resp.body_len > 0) {
        out->json = cJSON_ParseWithLength(resp.body, resp.body_len);
        /* Non-JSON body resolves with json = NULL and status intact (matches service/net.js) */
    }
    http_client_resp_free(&resp);
    return rc;
}

int http_request_json_obj(const char *method, const char *url,
                          const HttpClientHeader *headers, size_t nheaders,
                          const cJSON *body_json, int timeout_ms,
                          WorkTask *task, HttpJsonResp *out)
{
    char *s = body_json ? cJSON_PrintUnformatted(body_json) : NULL;
    if (body_json && !s) {
        if (out) {
            memset(out, 0, sizeof *out);
            out->err = HTTP_ERR_IO;
            snprintf(out->error, sizeof out->error, "out of memory");
        }
        return -1;
    }
    int rc = http_request_json(method, url, headers, nheaders, s, s ? strlen(s) : 0,
                               timeout_ms, task, out);
    free(s);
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
    char *method;
    char *url;
    char *content_type;
    HttpClientHeader *headers;
    char **hdr_names;
    char **hdr_vals;
    size_t nheaders;
    void *body;
    size_t body_len;

    HttpClientReq req;
    HttpClientResp resp;
    HttpClientCb cb;
    void *user_ctx;
} AsyncFetchJob;

static void async_fetch_free(AsyncFetchJob *j)
{
    if (!j) return;
    http_client_resp_free(&j->resp);
    free(j->method);
    free(j->url);
    free(j->content_type);
    for (size_t i = 0; i < j->nheaders; i++) {
        free(j->hdr_names[i]);
        free(j->hdr_vals[i]);
    }
    free(j->hdr_names);
    free(j->hdr_vals);
    free(j->headers);
    free(j->body);
    free(j);
}

static void async_fetch_work(WorkTask *task, void *ctx)
{
    AsyncFetchJob *j = ctx;
    http_fetch(&j->req, task, &j->resp);
}

static void async_fetch_done(Loop *loop, void *ctx, int cancelled)
{
    AsyncFetchJob *j = ctx;
    if (cancelled && j->resp.err == HTTP_OK && j->resp.status == 0) {
        j->resp.err = HTTP_ERR_CANCELLED;
        snprintf(j->resp.error, sizeof j->resp.error, "request cancelled");
    }
    if (j->cb) j->cb(loop, &j->resp, j->user_ctx);
    async_fetch_free(j);
}

WorkId http_fetch_async(WorkPool *pool, Loop *loop, const HttpClientReq *req,
                        HttpClientCb cb, void *ctx)
{
    (void)loop;
    if (!pool || !req || !req->url || !cb) return 0;

    AsyncFetchJob *j = calloc(1, sizeof *j);
    if (!j) return 0;

    j->req = *req;
    j->cb = cb;
    j->user_ctx = ctx;

    j->method = strdup((req->method && req->method[0]) ? req->method : "GET");
    j->url = strdup(req->url);
    if (!j->method || !j->url) goto oom;
    j->req.method = j->method;
    j->req.url = j->url;

    if (req->content_type) {
        j->content_type = strdup(req->content_type);
        if (!j->content_type) goto oom;
        j->req.content_type = j->content_type;
    }
    if (req->body && req->body_len > 0) {
        j->body = malloc(req->body_len);
        if (!j->body) goto oom;
        memcpy(j->body, req->body, req->body_len);
        j->body_len = req->body_len;
        j->req.body = j->body;
        j->req.body_len = j->body_len;
    } else {
        j->req.body = NULL;
        j->req.body_len = 0;
    }
    if (req->nheaders > 0 && req->headers) {
        j->headers = calloc(req->nheaders, sizeof *j->headers);
        j->hdr_names = calloc(req->nheaders, sizeof *j->hdr_names);
        j->hdr_vals = calloc(req->nheaders, sizeof *j->hdr_vals);
        if (!j->headers || !j->hdr_names || !j->hdr_vals) goto oom;
        j->nheaders = req->nheaders;
        for (size_t i = 0; i < req->nheaders; i++) {
            j->hdr_names[i] = strdup(req->headers[i].name ? req->headers[i].name : "");
            j->hdr_vals[i] = strdup(req->headers[i].value ? req->headers[i].value : "");
            if (!j->hdr_names[i] || !j->hdr_vals[i]) goto oom;
            j->headers[i].name = j->hdr_names[i];
            j->headers[i].value = j->hdr_vals[i];
        }
        j->req.headers = j->headers;
        j->req.nheaders = j->nheaders;
    } else {
        j->req.headers = NULL;
        j->req.nheaders = 0;
    }

    WorkId id = work_submit(pool, async_fetch_work, async_fetch_done, j);
    if (id == 0) goto oom;
    return id;

oom:
    async_fetch_free(j);
    return 0;
}

typedef struct {
    HttpJsonCb cb;
    void *user_ctx;
} AsyncJsonWrap;

static void async_json_cb(Loop *loop, HttpClientResp *resp, void *ctx)
{
    AsyncJsonWrap *w = ctx;
    HttpJsonResp jr;
    memset(&jr, 0, sizeof jr);
    jr.err = resp->err;
    jr.status = resp->status;
    snprintf(jr.error, sizeof jr.error, "%s", resp->error);
    if (resp->err == HTTP_OK && resp->body && resp->body_len > 0) {
        jr.json = cJSON_ParseWithLength(resp->body, resp->body_len);
    }
    if (w->cb) w->cb(loop, &jr, w->user_ctx);
    http_json_resp_free(&jr);
    free(w);
}

WorkId http_request_json_async(WorkPool *pool, Loop *loop,
                               const char *method, const char *url,
                               const HttpClientHeader *headers, size_t nheaders,
                               const void *body, size_t body_len,
                               int timeout_ms, HttpJsonCb cb, void *ctx)
{
    if (!pool || !url || !cb) return 0;

    AsyncJsonWrap *w = calloc(1, sizeof *w);
    if (!w) return 0;
    w->cb = cb;
    w->user_ctx = ctx;

    HttpClientHeader stack_hdrs[32];
    HttpClientHeader *all_hdrs = stack_hdrs;
    int need_accept = !header_list_has(headers, nheaders, "Accept");
    size_t total = nheaders + (need_accept ? 1 : 0);
    if (total > sizeof stack_hdrs / sizeof stack_hdrs[0]) {
        all_hdrs = malloc(total * sizeof *all_hdrs);
        if (!all_hdrs) {
            free(w);
            return 0;
        }
    }
    size_t idx = 0;
    if (need_accept) {
        all_hdrs[idx].name = "Accept";
        all_hdrs[idx].value = "application/json";
        idx++;
    }
    for (size_t i = 0; i < nheaders; i++) all_hdrs[idx++] = headers[i];

    HttpClientReq req;
    memset(&req, 0, sizeof req);
    req.method = method ? method : "GET";
    req.url = url;
    req.headers = all_hdrs;
    req.nheaders = total;
    req.body = body;
    req.body_len = body_len;
    req.content_type = (body && body_len > 0) ? "application/json" : NULL;
    req.timeout_ms = timeout_ms > 0 ? timeout_ms : DEFAULT_TIMEOUT_MS;
    req.max_body_bytes = DEFAULT_MAX_BODY;
    req.max_redirects = 0;

    WorkId id = http_fetch_async(pool, loop, &req, async_json_cb, w);
    if (all_hdrs != stack_hdrs) free(all_hdrs);
    if (id == 0) free(w);
    return id;
}

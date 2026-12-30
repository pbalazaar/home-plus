/* Home+ native service: core utilities. See util.h. */
#define _GNU_SOURCE /* pipe2(), accept4() */
#include "util.h"

#include <arpa/inet.h>
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#ifdef __APPLE__
#include <mach-o/dyld.h>
#endif

#include <openssl/crypto.h>
#include <openssl/evp.h>
#include <openssl/rand.h>

/* ------------------------------------------------------------------ StrBuf */

void sb_init(StrBuf *sb)
{
    sb->data = NULL;
    sb->len = 0;
    sb->cap = 0;
}

void sb_free(StrBuf *sb)
{
    free(sb->data);
    sb->data = NULL;
    sb->len = 0;
    sb->cap = 0;
}

void sb_clear(StrBuf *sb)
{
    sb->len = 0;
    if (sb->data) sb->data[0] = '\0';
}

int sb_reserve(StrBuf *sb, size_t need)
{
    if (need + 1 <= sb->cap) return 0;
    size_t cap = sb->cap ? sb->cap : 64;
    while (cap < need + 1) {
        if (cap > ((size_t)-1) / 2) return -1;
        cap *= 2;
    }
    char *p = realloc(sb->data, cap);
    if (!p) return -1;
    sb->data = p;
    sb->cap = cap;
    return 0;
}

int sb_append(StrBuf *sb, const void *data, size_t n)
{
    if (!n) {
        if (!sb->data && sb_reserve(sb, 0) < 0) return -1;
        sb->data[sb->len] = '\0';
        return 0;
    }
    if (sb->len > ((size_t)-1) - n - 1) return -1;
    if (sb_reserve(sb, sb->len + n) < 0) return -1;
    memcpy(sb->data + sb->len, data, n);
    sb->len += n;
    sb->data[sb->len] = '\0';
    return 0;
}

int sb_puts(StrBuf *sb, const char *s)
{
    return s ? sb_append(sb, s, strlen(s)) : 0;
}

int sb_putc(StrBuf *sb, char c)
{
    return sb_append(sb, &c, 1);
}

int sb_printf(StrBuf *sb, const char *fmt, ...)
{
    va_list ap, ap2;
    va_start(ap, fmt);
    va_copy(ap2, ap);
    int n = vsnprintf(NULL, 0, fmt, ap);
    va_end(ap);
    if (n < 0) {
        va_end(ap2);
        return -1;
    }
    if (sb_reserve(sb, sb->len + (size_t)n) < 0) {
        va_end(ap2);
        return -1;
    }
    vsnprintf(sb->data + sb->len, (size_t)n + 1, fmt, ap2);
    va_end(ap2);
    sb->len += (size_t)n;
    return 0;
}

char *sb_take(StrBuf *sb)
{
    char *out = sb->data ? sb->data : strdup("");
    sb->data = NULL;
    sb->len = 0;
    sb->cap = 0;
    return out;
}

/* ------------------------------------------------------------------ text */

int contains_ci(const char *s, const char *part)
{
    size_t n = part ? strlen(part) : 0;
    if (!s || !n) return 0;
    for (; *s; s++) {
        if (strncasecmp(s, part, n) == 0) return 1;
    }
    return 0;
}

int ends_with(const char *s, const char *end)
{
    size_t n = strlen(s), m = strlen(end);
    return m <= n && memcmp(s + n - m, end, m) == 0;
}

int has_token_ci(const char *list, const char *token)
{
    size_t n = strlen(token);
    for (const char *p = list ? list : ""; *p; ) {
        p += strspn(p, " \t,");
        size_t len = strcspn(p, ","), used = len;
        while (len && (p[len - 1] == ' ' || p[len - 1] == '\t')) len--;
        if (len == n && strncasecmp(p, token, n) == 0) return n > 0;
        p += used;
    }
    return 0;
}

int is_word_or_dash(char c)
{
    return isalnum((unsigned char)c) || c == '_' || c == '-';
}

int hex_digit(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

void strip_slashes(char *s)
{
    size_t n = strlen(s);
    while (n && s[n - 1] == '/') s[--n] = '\0';
}

/* ------------------------------------------------------------------ URL */

/* Puts a byte of an address in out, percent-encoded if it's a control, a space, outside ASCII or one of also. */
static int url_put(char *out, size_t *len, unsigned char c, const char *also)
{
    int odd = c <= 0x20 || c >= 0x7F || strchr(also, c) != NULL;
    size_t need = odd ? 3 : 1;
    if (*len + need >= URL_MAX) return -1;
    if (odd) snprintf(out + *len, 4, "%%%02X", c);
    else out[*len] = (char)c;
    *len += need;
    out[*len] = '\0';
    return 0;
}

/* An address without the spaces and controls around it, nor the tabs and line breaks in it, its "\" before the query
 * as "/". The caller frees it. */
static char *url_clean(const char *url)
{
    size_t n = strlen(url);
    while (n && (unsigned char)*url <= 0x20) { url++; n--; }
    while (n && (unsigned char)url[n - 1] <= 0x20) n--;
    char *s = malloc(n + 1);
    if (!s) return NULL;
    size_t k = 0;
    int query = 0;
    for (size_t i = 0; i < n; i++) {
        char c = url[i];
        if (c == '\t' || c == '\n' || c == '\r') continue;
        if (c == '?' || c == '#') query = 1;
        s[k++] = c == '\\' && !query ? '/' : c;
    }
    s[k] = '\0';
    return s;
}

/* How many dots a part of a path is, if that's all it is ("." or "..", a dot also written %2e), or 0 */
static int url_dots(const char *s, size_t len)
{
    int dots = 0;
    while (len) {
        size_t w = *s == '.' ? 1 : len >= 3 && !strncasecmp(s, "%2e", 3) ? 3 : 0;
        if (!w || ++dots > 2) return 0;
        s += w;
        len -= w;
    }
    return dots;
}

/* The path at p, up to its "?" or "#": returns where that is, or NULL if it's too long. */
static const char *url_parse_path(const char *p, char path[URL_MAX])
{
    size_t len = 0;
    if (*p == '/') p++;
    for (;; p++) {
        size_t n = strcspn(p, "/?#");
        int dots = url_dots(p, n);
        if (dots == 2) {
            while (len && path[--len] != '/') {}
            path[len] = '\0';
        }
        /* a part, or what "." and ".." leave at the path's end: a "/" */
        if ((!dots || p[n] != '/') && url_put(path, &len, '/', "") != 0) return NULL;
        for (size_t i = 0; !dots && i < n; i++) {
            if (url_put(path, &len, (unsigned char)p[i], "\"<>`{}^") != 0) return NULL;
        }
        p += n;
        if (*p != '/') return p;
    }
}

/* "[user[:password]@]host[:port]", up to end */
static int url_parse_host(const char *p, const char *end, ParsedUrl *out)
{
    const char *at = NULL;
    for (const char *q = p; q < end; q++) {
        if (*q == '@') at = q;
    }
    if (at) {
        size_t n = (size_t)(at - p);
        if (n >= sizeof out->userinfo) return -1;
        if (n && !(n == 1 && *p == ':')) memcpy(out->userinfo, p, n); /* (":" is neither a name nor a password) */
        p = at + 1;
    }

    const char *host_end, *colon;
    if (*p == '[') {
        p++;
        host_end = memchr(p, ']', (size_t)(end - p));
        if (!host_end || (host_end + 1 < end && host_end[1] != ':')) return -1;
        colon = host_end + 1 < end ? host_end + 1 : NULL;
    } else {
        colon = memchr(p, ':', (size_t)(end - p));
        host_end = colon ? colon : end;
    }
    size_t n = (size_t)(host_end - p);
    if (!n || n >= sizeof out->host) return -1;
    for (size_t i = 0; i < n; i++) {
        unsigned char c = (unsigned char)p[i];
        if (c <= 0x20 || c >= 0x7F || strchr("%<>[]^|", c)) return -1;
        out->host[i] = (char)tolower(c);
    }
    struct in6_addr a6;
    if (p[-1] == '[' && inet_pton(AF_INET6, out->host, &a6) != 1) return -1;

    if (!colon || colon + 1 == end) return 0;
    int port = 0;
    for (const char *q = colon + 1; q < end; q++) {
        if (!isdigit((unsigned char)*q)) return -1;
        port = port * 10 + (*q - '0');
        if (port > 65535) return -1;
    }
    if (!port) return -1;
    out->port = port == url_effective_port(out) ? 0 : port;
    return 0;
}

int url_parse(const char *url, ParsedUrl *out)
{
    memset(out, 0, sizeof *out);
    char *s = url_clean(url ? url : "");
    if (!s) return -1;

    int rc = -1;
    const char *p = s;
    if (!strncasecmp(p, "https:", 6)) { out->scheme = "https"; p += 6; }
    else if (!strncasecmp(p, "http:", 5)) { out->scheme = "http"; p += 5; }
    else goto done;
    p += strspn(p, "/");

    const char *end = p + strcspn(p, "/?#");
    if (url_parse_host(p, end, out) != 0 || !(p = url_parse_path(end, out->path))) goto done;
    size_t len = 0;
    if (*p == '?') {
        for (p++; *p && *p != '#'; p++) {
            if (url_put(out->query, &len, (unsigned char)*p, "\"<>'") != 0) goto done;
        }
    }
    rc = 0;
done:
    free(s);
    return rc;
}

int url_effective_port(const ParsedUrl *u)
{
    return u->port ? u->port : !strcmp(u->scheme, "https") ? 443 : 80;
}

void url_host_port(const ParsedUrl *u, char out[URL_HOST_MAX])
{
    int v6 = strchr(u->host, ':') != NULL;
    int n = snprintf(out, URL_HOST_MAX, "%s%s%s", v6 ? "[" : "", u->host, v6 ? "]" : "");
    if (u->port) snprintf(out + n, URL_HOST_MAX - (size_t)n, ":%d", u->port);
}

int url_resolve(const char *base, const char *ref, char *out, size_t cap)
{
    int rc = -1;
    ParsedUrl u;
    StrBuf full;
    sb_init(&full);
    char *s = url_clean(ref ? ref : "");
    if (!s) return -1;

    /* One with a scheme stands on its own; the rest is put after as much of base as it leaves out. */
    size_t scheme = isalpha((unsigned char)*s) ? strspn(s, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789+-.") : 0;
    if (!(scheme && s[scheme] == ':')) {
        char host[URL_HOST_MAX];
        if (url_parse(base, &u) != 0) goto done;
        url_host_port(&u, host);
        sb_printf(&full, "%s:", u.scheme);
        if (strncmp(s, "//", 2) != 0) {
            sb_printf(&full, "//%s%s%s", u.userinfo, u.userinfo[0] ? "@" : "", host);
            if (!*s || *s == '#') sb_printf(&full, "%s%s%s", u.path, u.query[0] ? "?" : "", u.query);
            else if (*s == '?') sb_puts(&full, u.path);
            else if (*s != '/') sb_append(&full, u.path, (size_t)(strrchr(u.path, '/') + 1 - u.path));
        }
    }
    if (sb_puts(&full, s) == 0 && url_parse(full.data, &u) == 0) {
        char host[URL_HOST_MAX];
        url_host_port(&u, host);
        int n = snprintf(out, cap, "%s://%s%s%s%s%s%s", u.scheme, u.userinfo, u.userinfo[0] ? "@" : "", host,
                         u.path, u.query[0] ? "?" : "", u.query);
        rc = n >= 0 && (size_t)n < cap ? 0 : -1;
    }
done:
    sb_free(&full);
    free(s);
    return rc;
}

/* Percent-encodes all but letters, digits and those in keep. */
static char *url_encode_but(const char *s, const char *keep)
{
    StrBuf sb;
    sb_init(&sb);
    for (const unsigned char *p = (const unsigned char *)(s ? s : ""); *p; p++) {
        int plain = (*p < 0x80 && isalnum(*p)) || strchr(keep, *p) != NULL;
        if ((plain ? sb_putc(&sb, (char)*p) : sb_printf(&sb, "%%%02X", *p)) < 0) {
            sb_free(&sb);
            return NULL;
        }
    }
    return sb_take(&sb);
}

char *url_encode(const char *s) { return url_encode_but(s, "-_.!~*'()"); }
char *url_encode_keep_colon(const char *s) { return url_encode_but(s, "-_.!~*'():"); }

int url_decode_buf(const char *src, size_t len, int plus_as_space, StrBuf *out)
{
    for (size_t i = 0; i < len; i++) {
        if (src[i] == '%') {
            if (i + 2 >= len) return -1;
            int hi = hex_digit(src[i + 1]), lo = hex_digit(src[i + 2]);
            if (hi < 0 || lo < 0) return -1;
            if (sb_putc(out, (char)((hi << 4) | lo)) < 0) return -1;
            i += 2;
        } else if (plus_as_space && src[i] == '+') {
            if (sb_putc(out, ' ') < 0) return -1;
        } else {
            if (sb_putc(out, src[i]) < 0) return -1;
        }
    }
    return 0;
}

char *url_decode(const char *s, int plus_as_space)
{
    if (!s) return NULL;
    StrBuf sb;
    sb_init(&sb);
    if (url_decode_buf(s, strlen(s), plus_as_space, &sb) < 0) {
        sb_free(&sb);
        return NULL;
    }
    return sb_take(&sb);
}

/* ------------------------------------------------------------------ encoding & crypto */

char *base64_encode(const unsigned char *in, size_t len)
{
    static const char T[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    size_t out_len = 4 * ((len + 2) / 3);
    char *out = malloc(out_len + 1);
    if (!out) return NULL;
    size_t j = 0;
    for (size_t i = 0; i < len; i += 3) {
        uint32_t v = ((uint32_t)in[i]) << 16;
        if (i + 1 < len) v |= ((uint32_t)in[i + 1]) << 8;
        if (i + 2 < len) v |= (uint32_t)in[i + 2];
        out[j++] = T[(v >> 18) & 63];
        out[j++] = T[(v >> 12) & 63];
        out[j++] = (i + 1 < len) ? T[(v >> 6) & 63] : '=';
        out[j++] = (i + 2 < len) ? T[v & 63] : '=';
    }
    out[j] = '\0';
    return out;
}

static int b64_val(unsigned char c)
{
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return c - 'a' + 26;
    if (c >= '0' && c <= '9') return c - '0' + 52;
    if (c == '+') return 62;
    if (c == '/') return 63;
    return -1;
}

int base64_decode(const char *in, unsigned char *out, size_t cap, size_t *out_len)
{
    if (!in || !out) return -1;
    uint32_t buf = 0;
    int bits = 0;
    size_t n = 0;
    for (const unsigned char *p = (const unsigned char *)in; *p; p++) {
        if (*p == '=' || isspace(*p)) continue;
        int v = b64_val(*p);
        if (v < 0) return -1;
        buf = (buf << 6) | (uint32_t)v;
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            if (n >= cap) return -1;
            out[n++] = (unsigned char)((buf >> bits) & 0xFF);
        }
    }
    if (out_len) *out_len = n;
    return 0;
}

void hex_encode(const unsigned char *in, size_t len, char *out)
{
    static const char H[] = "0123456789abcdef";
    for (size_t i = 0; i < len; i++) {
        out[i * 2] = H[in[i] >> 4];
        out[i * 2 + 1] = H[in[i] & 0xF];
    }
    out[len * 2] = '\0';
}

void openssl_start(void)
{
    OPENSSL_init_crypto(OPENSSL_INIT_NO_LOAD_CONFIG, NULL);
}

int random_bytes(unsigned char *out, size_t len)
{
    if (!len) return 0;
    if (RAND_bytes(out, (int)len) == 1) return 0;
    int fd = open("/dev/urandom", O_RDONLY | O_CLOEXEC);
    if (fd < 0) return -1;
    size_t got = 0;
    while (got < len) {
        ssize_t r = read(fd, out + got, len - got);
        if (r < 0 && errno == EINTR) continue;
        if (r <= 0) { close(fd); return -1; }
        got += (size_t)r;
    }
    close(fd);
    return 0;
}

int random_hex(char *out, size_t num_bytes)
{
    unsigned char stack_buf[64];
    unsigned char *buf = num_bytes <= sizeof stack_buf ? stack_buf : malloc(num_bytes);
    if (!buf) return -1;
    int rc = random_bytes(buf, num_bytes);
    if (rc == 0) hex_encode(buf, num_bytes, out);
    if (buf != stack_buf) free(buf);
    return rc;
}

void sha1_bytes(const void *data, size_t len, unsigned char out[20])
{
    unsigned int olen = 20;
    /* It fails only when there's no memory left, and a start afresh is better than two pictures with one key */
    if (EVP_Digest(data, len, out, &olen, EVP_sha1(), NULL) != 1) abort();
}

void sha1_hex(const void *data, size_t len, char out[41])
{
    unsigned char dig[20];
    sha1_bytes(data, len, dig);
    hex_encode(dig, 20, out);
}

int const_time_eq(const void *a, size_t alen, const void *b, size_t blen)
{
    if (alen != blen) return 0;
    if (alen == 0) return 1;
    return CRYPTO_memcmp(a, b, alen) == 0 ? 1 : 0;
}

/* ------------------------------------------------------------------ stable sort */

static void merge_sort_rec(unsigned char *arr, unsigned char *tmp, size_t lo, size_t hi,
                           size_t size, int (*cmp)(const void *, const void *))
{
    if (hi - lo <= 1) return;
    size_t mid = lo + (hi - lo) / 2;
    merge_sort_rec(arr, tmp, lo, mid, size, cmp);
    merge_sort_rec(arr, tmp, mid, hi, size, cmp);
    size_t i = lo, j = mid, k = lo;
    while (i < mid && j < hi) {
        if (cmp(arr + i * size, arr + j * size) <= 0) {
            memcpy(tmp + k * size, arr + i * size, size);
            i++;
        } else {
            memcpy(tmp + k * size, arr + j * size, size);
            j++;
        }
        k++;
    }
    while (i < mid) { memcpy(tmp + k * size, arr + i * size, size); i++; k++; }
    while (j < hi) { memcpy(tmp + k * size, arr + j * size, size); j++; k++; }
    memcpy(arr + lo * size, tmp + lo * size, (hi - lo) * size);
}

void stable_sort(void *base, size_t nmemb, size_t size, int (*cmp)(const void *, const void *))
{
    if (!base || nmemb <= 1 || size == 0 || !cmp) return;
    unsigned char *tmp = malloc(nmemb * size);
    if (!tmp) {
        /* Fallback insertion sort (still stable) on OOM */
        unsigned char *a = base;
        unsigned char *key = malloc(size);
        if (!key) return;
        for (size_t i = 1; i < nmemb; i++) {
            memcpy(key, a + i * size, size);
            size_t j = i;
            while (j > 0 && cmp(a + (j - 1) * size, key) > 0) {
                memcpy(a + j * size, a + (j - 1) * size, size);
                j--;
            }
            memcpy(a + j * size, key, size);
        }
        free(key);
        return;
    }
    merge_sort_rec(base, tmp, 0, nmemb, size, cmp);
    free(tmp);
}

/* ------------------------------------------------------------------ clocks */

static int64_t (*clock_override)(void);

void util_set_clock_fn(int64_t (*fn)(void))
{
    clock_override = fn;
}

int64_t monotonic_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

int64_t clock_now_ms(void)
{
    if (clock_override) return clock_override();
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

void iso_utc_now(char *out, size_t cap, int with_ms)
{
    int64_t ms = clock_now_ms();
    time_t sec = (time_t)(ms / 1000);
    int rem = (int)(ms % 1000);
    if (rem < 0) { sec--; rem += 1000; }
    struct tm tm;
    gmtime_r(&sec, &tm);
    if (with_ms) {
        snprintf(out, cap, "%04d-%02d-%02dT%02d:%02d:%02d.%03dZ",
                 tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday,
                 tm.tm_hour, tm.tm_min, tm.tm_sec, rem);
    } else {
        snprintf(out, cap, "%04d-%02d-%02dT%02d:%02d:%02dZ",
                 tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday,
                 tm.tm_hour, tm.tm_min, tm.tm_sec);
    }
}

#ifdef __APPLE__ /* (it has no clock to choose, but a wait that counts from now) */

void cond_init(pthread_cond_t *c)
{
    pthread_cond_init(c, NULL);
}

int cond_wait_ms(pthread_cond_t *c, pthread_mutex_t *mu, int ms)
{
    struct timespec left = { ms / 1000, (long)(ms % 1000) * 1000000L };
    return pthread_cond_timedwait_relative_np(c, mu, &left) != ETIMEDOUT;
}

#else

void cond_init(pthread_cond_t *c)
{
    pthread_condattr_t attr;
    pthread_condattr_init(&attr);
    pthread_condattr_setclock(&attr, CLOCK_MONOTONIC);
    pthread_cond_init(c, &attr);
    pthread_condattr_destroy(&attr);
}

int cond_wait_ms(pthread_cond_t *c, pthread_mutex_t *mu, int ms)
{
    struct timespec until;
    clock_gettime(CLOCK_MONOTONIC, &until);
    until.tv_sec += ms / 1000;
    until.tv_nsec += (long)(ms % 1000) * 1000000L;
    if (until.tv_nsec >= 1000000000L) {
        until.tv_sec++;
        until.tv_nsec -= 1000000000L;
    }
    return pthread_cond_timedwait(c, mu, &until) != ETIMEDOUT;
}

#endif

/* ------------------------------------------------------------------ SSRF / loopback */

static int is_ipv4_on_tv(uint32_t host_order_ip)
{
    uint8_t top = (uint8_t)(host_order_ip >> 24);
    return top == 127 || top == 0;
}

static int is_ipv6_on_tv(const struct in6_addr *a6)
{
    const uint8_t *b = a6->s6_addr;
    /* :: or ::1 */
    int zeros15 = 1;
    for (int i = 0; i < 15; i++) {
        if (b[i] != 0) { zeros15 = 0; break; }
    }
    if (zeros15 && (b[15] == 0 || b[15] == 1)) return 1;
    /* ::ffff:w.x.y.z (IPv4-mapped IPv6, covers ::ffff:7f00:1, ::ffff:0:0, etc.) */
    int mapped = 1;
    for (int i = 0; i < 10; i++) {
        if (b[i] != 0) { mapped = 0; break; }
    }
    if (mapped && b[10] == 0xFF && b[11] == 0xFF) {
        return b[12] == 127 || b[12] == 0;
    }
    return 0;
}

int on_this_tv(const char *host)
{
    if (!host || !*host) return 0;
    size_t len = strlen(host);
    if (len >= 256) return 0;
    char h[256];
    const char *s = host;
    if (len >= 2 && s[0] == '[' && s[len - 1] == ']') {
        s++;
        len -= 2;
    }
    while (len > 0 && s[len - 1] == '.') len--;
    if (len == 0) return 0;
    for (size_t i = 0; i < len; i++) {
        if (isspace((unsigned char)s[i])) return 0;
        h[i] = (char)tolower((unsigned char)s[i]);
    }
    h[len] = '\0';

    if (!strcmp(h, "localhost")) return 1;
    if (len > 10 && !strcmp(h + len - 10, ".localhost")) return 1;

    struct in6_addr a6;
    if (inet_pton(AF_INET6, h, &a6) == 1) {
        return is_ipv6_on_tv(&a6);
    }
    struct in_addr a4;
    if (inet_aton(h, &a4) != 0) {
        return is_ipv4_on_tv(ntohl(a4.s_addr));
    }
    return 0;
}

int on_this_tv_sockaddr(const struct sockaddr *sa)
{
    if (!sa) return 0;
    if (sa->sa_family == AF_INET) {
        const struct sockaddr_in *in = (const struct sockaddr_in *)sa;
        return is_ipv4_on_tv(ntohl(in->sin_addr.s_addr));
    }
    if (sa->sa_family == AF_INET6) {
        const struct sockaddr_in6 *in6 = (const struct sockaddr_in6 *)sa;
        return is_ipv6_on_tv(&in6->sin6_addr);
    }
    return 0;
}

/* ------------------------------------------------------------------ filesystem */

static int write_all_fd(int fd, const void *data, size_t len)
{
    const unsigned char *p = data;
    while (len > 0) {
        ssize_t w = write(fd, p, len);
        if (w < 0 && errno == EINTR) continue;
        if (w <= 0) return -1;
        p += (size_t)w;
        len -= (size_t)w;
    }
    return 0;
}

int mkdir_p(const char *path, mode_t mode)
{
    if (!path || !*path) return -1;
    char buf[2048];
    size_t len = strlen(path);
    if (len >= sizeof buf) { errno = ENAMETOOLONG; return -1; }
    memcpy(buf, path, len + 1);
    while (len > 1 && buf[len - 1] == '/') buf[--len] = '\0';

    for (char *p = buf + 1; *p; p++) {
        if (*p == '/') {
            *p = '\0';
            if (mkdir(buf, mode) < 0 && errno != EEXIST) return -1;
            *p = '/';
        }
    }
    if (mkdir(buf, mode) < 0) {
        if (errno != EEXIST) return -1;
        struct stat st;
        if (stat(buf, &st) < 0 || !S_ISDIR(st.st_mode)) {
            errno = ENOTDIR;
            return -1;
        }
    }
    return 0;
}

/* (on Linux it's so from the start: another thread may be starting a program right now) */
int sock_new(int family, int type, int protocol)
{
#ifdef __linux__
    return socket(family, type | SOCK_CLOEXEC, protocol);
#else
    int fd = socket(family, type, protocol);
    if (fd >= 0) (void)fcntl(fd, F_SETFD, FD_CLOEXEC);
    return fd;
#endif
}

int sock_accept(int listen_fd)
{
#ifdef __linux__
    return accept4(listen_fd, NULL, NULL, SOCK_CLOEXEC);
#else
    int fd = accept(listen_fd, NULL, NULL);
    if (fd >= 0) (void)fcntl(fd, F_SETFD, FD_CLOEXEC);
    return fd;
#endif
}

int sock_setup(int fd)
{
    int flags = fcntl(fd, F_GETFL, 0), one = 1;
    if (flags < 0 || fcntl(fd, F_SETFL, flags | O_NONBLOCK) < 0) return -1;
    (void)setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
#ifdef SO_NOSIGPIPE
    (void)setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof one);
#endif
    return 0;
}

/* By open folders, not by paths: with a look at a path first, a folder swapped for a link right after it would have this
 * (as root, on a TV) empty another folder. A link never opens here: it's removed itself. */
static int rm_at(int at, const char *name)
{
    if (unlinkat(at, name, 0) == 0 || errno == ENOENT) return 0;
    int why = errno; /* it's a folder, or it can't go */
    int fd = openat(at, name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0) {
        if (errno == ENOENT) return 0;
        if (errno == ENOTDIR || errno == ELOOP) errno = why; /* no folder: what kept it from going */
        return -1;
    }
    DIR *d = fdopendir(fd);
    if (!d) {
        why = errno;
        (void)close(fd);
        errno = why;
        return -1;
    }
    struct dirent *de;
    why = 0;
    while ((de = readdir(d)) != NULL) {
        if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, "..")) continue;
        if (rm_at(fd, de->d_name) < 0 && !why) why = errno; /* (the rest goes all the same) */
    }
    (void)closedir(d);
    if (why) {
        errno = why;
        return -1;
    }
    return (unlinkat(at, name, AT_REMOVEDIR) == 0 || errno == ENOENT) ? 0 : -1;
}

int rm_rf(const char *path)
{
    if (!path || !*path) return -1;
    return rm_at(AT_FDCWD, path);
}

/* All of fd, which it closes: in one read, into room for all of it (and for a byte more, to see its end by), when its
 * size is true. /proc's files say 0, and one may be growing. */
static char *read_whole(int fd, size_t max_bytes, size_t *out_len)
{
    struct stat st = { 0 };
    size_t cap = fstat(fd, &st) == 0 && st.st_size > 0 && st.st_size < (1 << 26) ? (size_t)st.st_size + 1 : 4096, len = 0;
    if (max_bytes && cap > max_bytes + 1) cap = max_bytes + 1;
    char *buf = malloc(cap + 1);
    int why = buf ? 0 : ENOMEM;
    while (!why) {
        if (len == cap) {
            char *more = cap < (1u << 30) ? realloc(buf, cap * 2 + 1) : NULL;
            if (!more) {
                why = ENOMEM;
                break;
            }
            buf = more;
            cap *= 2;
        }
        ssize_t r = read(fd, buf + len, cap - len);
        if (r < 0 && errno == EINTR) continue;
        if (r < 0) why = errno;
        if (r <= 0) break;
        len += (size_t)r;
        if (max_bytes && len > max_bytes) why = EFBIG;
    }
    close(fd);
    if (why) {
        free(buf);
        errno = why;
        return NULL;
    }
    buf[len] = '\0';
    if (out_len) *out_len = len;
    return buf;
}

char *read_file_all(const char *path, size_t max_bytes, size_t *out_len)
{
    if (out_len) *out_len = 0;
    if (!path) return NULL;
    int fd = open(path, O_RDONLY | O_CLOEXEC | O_NONBLOCK);
    if (fd < 0) return NULL;
    struct stat st = { 0 };
    if (fstat(fd, &st) < 0 || !S_ISREG(st.st_mode)) { /* (a pipe would never end, and the loop would wait for it) */
        close(fd);
        errno = S_ISDIR(st.st_mode) ? EISDIR : EINVAL;
        return NULL;
    }
    return read_whole(fd, max_bytes, out_len);
}

static void sync_parent_dir(const char *path)
{
    const char *slash = strrchr(path, '/');
    char dir[2048];
    if (!slash) {
        snprintf(dir, sizeof dir, ".");
    } else if (slash == path) {
        snprintf(dir, sizeof dir, "/");
    } else {
        size_t n = (size_t)(slash - path);
        if (n >= sizeof dir) return;
        memcpy(dir, path, n);
        dir[n] = '\0';
    }
    int dfd = open(dir, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (dfd >= 0) {
        (void)fsync(dfd);
        close(dfd);
    }
}

static int write_atomic_impl(const char *path, const void *data, size_t len,
                             mode_t mode, const char *suffix, int excl_nofollow, int sync, int sync_dir)
{
    if (!path) return -1;
    char tmp[2048];
    int n = snprintf(tmp, sizeof tmp, "%s.%ld.%s", path, (long)getpid(), suffix);
    if (n < 0 || (size_t)n >= sizeof tmp) { errno = ENAMETOOLONG; return -1; }

    int flags = O_WRONLY | O_CREAT | O_CLOEXEC;
    if (excl_nofollow) {
        unlink(tmp);
        flags |= O_EXCL | O_NOFOLLOW;
    } else {
        flags |= O_TRUNC;
    }
    int fd = open(tmp, flags, mode);
    if (fd < 0) return -1;
    if ((len > 0 && write_all_fd(fd, data, len) < 0) || fchmod(fd, mode) < 0 || (sync && fsync(fd) < 0)) {
        int saved = errno;
        close(fd);
        unlink(tmp);
        errno = saved;
        return -1;
    }
    if (close(fd) < 0) {
        int saved = errno;
        unlink(tmp);
        errno = saved;
        return -1;
    }
    if (rename(tmp, path) < 0) {
        int saved = errno;
        unlink(tmp);
        errno = saved;
        return -1;
    }
    if (sync_dir) sync_parent_dir(path);
    return 0;
}

int write_file_atomic(const char *path, const void *data, size_t len, mode_t mode)
{
    return write_atomic_impl(path, data, len, mode, "tmp", 0, 1, 0);
}

int write_file_durable(const char *path, const void *data, size_t len, mode_t mode)
{
    return write_atomic_impl(path, data, len, mode, "tmp", 1, 1, 1);
}

int write_file_nofollow(const char *path, const void *data, size_t len, mode_t mode)
{
    return write_atomic_impl(path, data, len, mode, "part", 1, 0, 0);
}

/* ------------------------------------------------------------------ safe /tmp */

static int tmp_fd_is_ours(int fd)
{
    struct stat st;
    if (fstat(fd, &st) < 0) return 0;
    return S_ISREG(st.st_mode) && st.st_uid == geteuid();
}

static int tmp_open(const char *path, int flags)
{
    if (!path) return -1;
    int extra = O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC;
    int fd = open(path, flags | extra, 0600);
    if (fd < 0) {
        if ((errno != ELOOP && errno != ENXIO) || !(flags & O_CREAT)) return -1;
    } else {
        if (tmp_fd_is_ours(fd)) {
            if (flags & O_CREAT) (void)fchmod(fd, 0600);
            return fd;
        }
        close(fd);
        if (!(flags & O_CREAT)) {
            errno = EPERM;
            return -1;
        }
    }
    if (unlink(path) < 0 && errno != ENOENT) return -1;
    return open(path, flags | extra | O_EXCL, 0600);
}

char *tmp_read(const char *path, size_t max_bytes, size_t *out_len)
{
    if (out_len) *out_len = 0;
    int fd = tmp_open(path, O_RDONLY);
    if (fd < 0) return NULL;
    return read_whole(fd, max_bytes, out_len);
}

int tmp_write(const char *path, const void *data, size_t len)
{
    int fd = tmp_open(path, O_WRONLY | O_CREAT);
    if (fd < 0) return -1;
    int rc = 0;
    if (ftruncate(fd, 0) < 0 || (len > 0 && write_all_fd(fd, data, len) < 0)) rc = -1;
    close(fd);
    return rc;
}

int tmp_append(const char *path, const void *data, size_t len, size_t max_size)
{
    int fd = tmp_open(path, O_WRONLY | O_CREAT | O_APPEND);
    if (fd < 0) return -1;
    struct stat st;
    int rc = 0;
    if (max_size > 0 && fstat(fd, &st) == 0 && st.st_size > (off_t)max_size) rc = ftruncate(fd, 0);
    if (len > 0 && write_all_fd(fd, data, len) < 0) rc = -1;
    close(fd);
    return rc;
}

int tmp_has(const char *path)
{
    int fd = tmp_open(path, O_RDONLY);
    if (fd < 0) return 0;
    close(fd);
    return 1;
}

int tmp_claim(const char *path)
{
    if (!path) return -1;
    int flags = O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC;
    int fd = open(path, flags, 0600);
    if (fd >= 0) { close(fd); return 1; }
    if (errno != EEXIST) return -1;
    if (tmp_has(path)) return 0;
    if (unlink(path) < 0 && errno != ENOENT) return -1;
    fd = open(path, flags, 0600);
    if (fd >= 0) { close(fd); return 1; }
    if (errno == EEXIST && tmp_has(path)) return 0;
    return -1;
}

/* ------------------------------------------------------------------ logging */

static pthread_mutex_t log_mu = PTHREAD_MUTEX_INITIALIZER;
static char log_file[1024] = "/tmp/homeplus-service.log";
static int log_initialized = 0;

void log_init(const char *path)
{
    pthread_mutex_lock(&log_mu);
    const char *p = (path && *path) ? path : env_str("HOMEPLUS_LOG", "/tmp/homeplus-service.log");
    snprintf(log_file, sizeof log_file, "%s", p);
    log_initialized = 1;

    char prev_path[1040];
    snprintf(prev_path, sizeof prev_path, "%s.1", log_file);
    size_t prev_len = 0;
    char *prev = tmp_read(log_file, 512 * 1024, &prev_len);
    if (prev) {
        (void)tmp_write(prev_path, prev, prev_len);
        free(prev);
    }
    (void)tmp_write(log_file, "", 0);
    pthread_mutex_unlock(&log_mu);
}

const char *log_path_get(void)
{
    return log_file;
}

void log_msg(const char *fmt, ...)
{
    char ts[32];
    iso_utc_now(ts, sizeof ts, 1);

    char body[2048];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(body, sizeof body, fmt, ap);
    va_end(ap);

    char line[2120];
    int n = snprintf(line, sizeof line, "%s %s\n", ts, body);
    if (n <= 0) return;
    if ((size_t)n >= sizeof line) n = (int)(sizeof line - 1);

    pthread_mutex_lock(&log_mu);
    if (!log_initialized) {
        const char *p = env_str("HOMEPLUS_LOG", "/tmp/homeplus-service.log");
        snprintf(log_file, sizeof log_file, "%s", p);
        log_initialized = 1;
    }
    (void)tmp_append(log_file, line, (size_t)n, 256 * 1024);
    pthread_mutex_unlock(&log_mu);
}

/* ------------------------------------------------------------------ env, uid & config */

const char *env_str(const char *name, const char *fallback)
{
    const char *v = getenv(name);
    return (v && *v) ? v : fallback;
}

void env_base(const char *name, const char *fallback, char *out, size_t cap)
{
    snprintf(out, cap, "%s", env_str(name, fallback));
    strip_slashes(out);
}

const char *env_str_raw(const char *name, const char *fallback)
{
    const char *v = getenv(name);
    return v ? v : fallback;
}

int env_int(const char *name, int fallback)
{
    const char *v = getenv(name);
    if (!v || !*v) return fallback;
    char *end = NULL;
    long n = strtol(v, &end, 10);
    if (end == v) return fallback;
    return (int)n;
}

int64_t env_i64(const char *name, int64_t fallback)
{
    const char *v = getenv(name);
    if (!v || !*v) return fallback;
    char *end = NULL;
    long long n = strtoll(v, &end, 10);
    if (end == v) return fallback;
    return (int64_t)n;
}

int is_root(void)
{
    const char *mock = getenv("HOMEPLUS_LUNA_MOCK");
    if (mock && *mock) {
        const char *muid = getenv("HOMEPLUS_MOCK_UID");
        if (muid && *muid) return atoi(muid) == 0;
    }
    return getuid() == 0;
}

static char cached_exe_dir[PATH_MAX];

const char *exe_dir(void)
{
    if (cached_exe_dir[0]) return cached_exe_dir;
    char raw[1024] = "";
#ifdef __APPLE__
    uint32_t sz = (uint32_t)sizeof raw;
    if (_NSGetExecutablePath(raw, &sz) != 0) raw[0] = '\0';
#else
    ssize_t n = readlink("/proc/self/exe", raw, sizeof raw - 1);
    if (n > 0) raw[n] = '\0';
#endif
    char resolved[PATH_MAX] = ""; /* (what realpath() may write) */
    /* (Linux writes " (deleted)" after the path of a program an update has replaced: its folder is right all the same) */
    snprintf(cached_exe_dir, sizeof cached_exe_dir, "%s", realpath(raw, resolved) ? resolved : raw);
    char *slash = strrchr(cached_exe_dir, '/');
    if (slash) slash[slash == cached_exe_dir] = '\0';
    else snprintf(cached_exe_dir, sizeof cached_exe_dir, ".");
    return cached_exe_dir;
}

#define CONFIG_DAMAGED_MOST 5 /* as many damaged ones are kept; after that nothing is saved until one is removed */

static char cached_cfg_dir[PATH_MAX + 8];
static char cached_cfg_file[PATH_MAX + 24];

void config_reset_cache(void)
{
    cached_cfg_dir[0] = '\0';
    cached_cfg_file[0] = '\0';
}

const char *config_dir_path(void)
{
    if (cached_cfg_dir[0]) return cached_cfg_dir;
    char data_dir[PATH_MAX + 8];
    snprintf(data_dir, sizeof data_dir, "%s/data", exe_dir());
    const char *candidates[3] = {
        env_str("HOMEPLUS_CONFIG_DIR", NULL),
        "/var/lib/homeplus",
        data_dir
    };
    for (int i = 0; i < 3; i++) {
        if (!candidates[i]) continue;
        if (mkdir_p(candidates[i], 0755) == 0 && access(candidates[i], W_OK) == 0) {
            snprintf(cached_cfg_dir, sizeof cached_cfg_dir, "%s", candidates[i]);
            snprintf(cached_cfg_file, sizeof cached_cfg_file, "%s/config.json", cached_cfg_dir);
            return cached_cfg_dir;
        }
    }
    return NULL;
}

const char *config_file_path(void)
{
    if (!cached_cfg_file[0] && !config_dir_path()) return NULL;
    return cached_cfg_file;
}

/* The last of two entries with one name counts, as in JSON.parse: cJSON keeps both, and finds the first. (Only a file
 * edited by hand has two.) */
static void last_counts(cJSON *v)
{
    for (cJSON *c = v->child, *next; c; c = next) {
        next = c->next;
        last_counts(c);
        for (const cJSON *later = cJSON_IsObject(v) ? next : NULL; later; later = later->next) {
            if (strcmp(later->string, c->string)) continue;
            cJSON_Delete(cJSON_DetachItemViaPointer(v, c));
            break;
        }
    }
}

/* config.json isn't what Home+ writes (a disk that failed, a mistake in an edit by hand): it's kept beside it under a name of
 * its own, as the sign-ins and the layout may still be had from it, and Home+ starts anew. -1: it's still there. */
static int config_set_aside(const char *p)
{
    char kept[PATH_MAX + 48];
    for (int i = 1; i <= CONFIG_DAMAGED_MOST; i++) {
        if (i == 1) snprintf(kept, sizeof kept, "%s.damaged", p);
        else snprintf(kept, sizeof kept, "%s.damaged-%d", p, i);
        if (link(p, kept) != 0) { /* (a link, not a rename: never over an earlier one) */
            if (errno == EEXIST) continue;
            return -1;
        }
        (void)chmod(kept, 0600);
        if (unlink(p) != 0) {
            int why = errno;
            (void)unlink(kept);
            errno = why;
            return -1;
        }
        log_msg("config.json is damaged: it's kept as %s, and Home+ starts with new settings", kept);
        return 0;
    }
    errno = EEXIST;
    return -1;
}

cJSON *config_read(void)
{
    const char *p = config_file_path();
    if (!p) return cJSON_CreateObject();
    char *raw = read_file_all(p, 4 * 1024 * 1024, NULL);
    if (!raw) {
        int why = errno;
        cJSON *none = cJSON_CreateObject();
        if (none && why != ENOENT) none->valueint = why; /* (an object has no number of its own) for config_unread() */
        return none;
    }
    errno = 0;
    cJSON *obj = cJSON_Parse(raw);
    int why = !obj && errno == ENOMEM ? ENOMEM : 0; /* (the file may be fine) */
    free(raw);
    if (!obj || !cJSON_IsObject(obj)) {
        cJSON_Delete(obj);
        if (!why && config_set_aside(p) != 0) why = errno ? errno : EIO;
        obj = cJSON_CreateObject();
        if (obj) obj->valueint = why;
        return obj;
    }
    last_counts(obj);
    return obj;
}

int config_unread(const cJSON *cfg)
{
    return cfg ? cfg->valueint : 0;
}

#define SLOW_SAVE_MS 50 /* worth a line in the log */

int config_write(const cJSON *cfg)
{
    const char *p = config_file_path();
    if (!p || !cfg) return -1;
    char *json = cJSON_Print(cfg);
    if (!json) return -1;
    int unread = config_unread(cfg); /* (why, too) */
    int64_t since = monotonic_ms();
    int rc = unread ? -1 : write_file_atomic(p, json, strlen(json), 0600), why = unread ? unread : errno;
    int64_t took = monotonic_ms() - since; /* (nobody is answered meanwhile) */
    free(json);
    if (took >= SLOW_SAVE_MS) log_msg("config.json: the disk took %lld ms to save it", (long long)took);
    if (rc != 0) {
        log_msg("%s: %s%s", CONFIG_NOT_WRITTEN, unread ? "it can't be read: " : "", strerror(why));
        errno = why;
    }
    return rc;
}

int config_writable(void)
{
    cJSON *cfg = config_read();
    int ok = config_write(cfg) == 0;
    cJSON_Delete(cfg);
    return ok;
}

/* ------------------------------------------------------------------ subprocess */

void child_signals(void)
{
    for (int sig = 1; sig < 32; sig++) (void)signal(sig, SIG_DFL);
    sigset_t none;
    sigemptyset(&none);
    (void)sigprocmask(SIG_SETMASK, &none, NULL);
}

/* No other program has its ends: from the start on Linux, as another thread may be starting one right now */
static int own_pipe(int fd[2])
{
#ifdef __linux__
    return pipe2(fd, O_CLOEXEC);
#else
    if (pipe(fd) < 0) return -1;
    for (int i = 0; i < 2; i++) (void)fcntl(fd[i], F_SETFD, FD_CLOEXEC);
    return 0;
#endif
}

int run_exec_capture(const char *cmd, char *const argv[], int timeout_ms,
                     char **out_buf, int *exit_code)
{
    if (out_buf) *out_buf = NULL;
    if (exit_code) *exit_code = -1;
    if (!cmd || !argv) return -1;

    int pfd[2];
    if (own_pipe(pfd) < 0) return -1;

    pid_t pid = fork();
    if (pid < 0) {
        close(pfd[0]);
        close(pfd[1]);
        return -1;
    }
    if (pid == 0) {
        child_signals();
        close(pfd[0]);
        dup2(pfd[1], STDOUT_FILENO);
        dup2(pfd[1], STDERR_FILENO);
        close(pfd[1]);
        execvp(cmd, argv);
        _exit(127);
    }
    close(pfd[1]);
    (void)fcntl(pfd[0], F_SETFL, O_NONBLOCK);

    StrBuf sb;
    sb_init(&sb);
    int64_t deadline = timeout_ms > 0 ? monotonic_ms() + timeout_ms : 0;
    int timed_out = 0;

    for (;;) {
        int wait_ms = -1;
        if (deadline > 0) {
            int64_t left = deadline - monotonic_ms();
            if (left <= 0) { timed_out = 1; break; }
            wait_ms = left > 1000 ? 1000 : (int)left;
        }
        struct pollfd p = { pfd[0], POLLIN, 0 };
        int pr = poll(&p, 1, wait_ms);
        if (pr < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (pr == 0) continue;
        char chunk[1024];
        ssize_t r = read(pfd[0], chunk, sizeof chunk);
        if (r > 0) {
            if (sb.len < 65536) {
                size_t take = (size_t)r;
                if (sb.len + take > 65536) take = 65536 - sb.len;
                (void)sb_append(&sb, chunk, take);
            }
        } else if (r == 0) {
            break;
        } else if (errno != EAGAIN && errno != EINTR) {
            break;
        }
    }
    close(pfd[0]);

    int st = 0;
    for (;;) {
        if (timed_out) kill(pid, SIGKILL);
        pid_t ended = waitpid(pid, &st, deadline > 0 && !timed_out ? WNOHANG : 0);
        if (ended == pid) break;
        if (ended < 0 && errno != EINTR) { /* (how it went can't be known) */
            sb_free(&sb);
            return -1;
        }
        if (ended == 0 && monotonic_ms() >= deadline) timed_out = 1; /* it has closed its output, and goes on */
        else if (ended == 0) usleep(2000);
    }
    if (timed_out) {
        sb_free(&sb);
        errno = ETIMEDOUT;
        return -1;
    }
    if (exit_code) {
        if (WIFEXITED(st)) *exit_code = WEXITSTATUS(st);
        else if (WIFSIGNALED(st)) *exit_code = 128 + WTERMSIG(st);
        else *exit_code = -1;
    }
    if (out_buf) *out_buf = sb_take(&sb);
    else sb_free(&sb);
    return 0;
}

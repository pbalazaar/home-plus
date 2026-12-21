/* Home+ native service: core utilities. See util.h. */
#include "util.h"

#include <arpa/inet.h>
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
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

/* ------------------------------------------------------------------ URL */

static int copy_lower(char *dst, size_t cap, const char *src, size_t len)
{
    if (len >= cap) return -1;
    for (size_t i = 0; i < len; i++) dst[i] = (char)tolower((unsigned char)src[i]);
    dst[len] = '\0';
    return 0;
}

int url_parse(const char *url, ParsedUrl *out)
{
    if (!url || !out) return -1;
    memset(out, 0, sizeof *out);

    const char *sep = strstr(url, "://");
    if (!sep || sep == url) return -1;
    size_t slen = (size_t)(sep - url);
    if (!isalpha((unsigned char)url[0])) return -1;
    for (size_t i = 1; i < slen; i++) {
        unsigned char c = (unsigned char)url[i];
        if (!isalnum(c) && c != '+' && c != '-' && c != '.') return -1;
    }
    if (copy_lower(out->scheme, sizeof out->scheme, url, slen) < 0) return -1;

    const char *p = sep + 3;
    /* End of authority: '/', '?', '#', or NUL */
    const char *auth_end = p;
    while (*auth_end && *auth_end != '/' && *auth_end != '?' && *auth_end != '#') auth_end++;

    /* Optional userinfo before last '@' in authority */
    const char *at = NULL;
    for (const char *q = p; q < auth_end; q++) {
        if (*q == '@') at = q;
    }
    const char *host_start = p;
    if (at) {
        size_t ulen = (size_t)(at - p);
        if (ulen >= sizeof out->userinfo) return -1;
        memcpy(out->userinfo, p, ulen);
        out->userinfo[ulen] = '\0';
        host_start = at + 1;
    }
    if (host_start >= auth_end) return -1;

    const char *host_end = auth_end;
    const char *port_start = NULL;
    if (*host_start == '[') {
        const char *rb = memchr(host_start, ']', (size_t)(auth_end - host_start));
        if (!rb) return -1;
        host_start++;
        host_end = rb;
        if (rb + 1 < auth_end) {
            if (rb[1] != ':') return -1;
            port_start = rb + 2;
        }
    } else {
        const char *colon = memchr(host_start, ':', (size_t)(auth_end - host_start));
        if (colon) {
            host_end = colon;
            port_start = colon + 1;
        }
    }
    if (host_end <= host_start) return -1;
    for (const char *q = host_start; q < host_end; q++) {
        if (isspace((unsigned char)*q)) return -1;
    }
    if (copy_lower(out->host, sizeof out->host, host_start, (size_t)(host_end - host_start)) < 0) return -1;

    if (port_start && port_start < auth_end) {
        int port = 0;
        for (const char *q = port_start; q < auth_end; q++) {
            if (!isdigit((unsigned char)*q)) return -1;
            port = port * 10 + (*q - '0');
            if (port > 65535) return -1;
        }
        if (port <= 0) return -1;
        out->port = port;
    }

    /* Path & query (drop #fragment) */
    const char *hash = strchr(auth_end, '#');
    const char *end = hash ? hash : auth_end + strlen(auth_end);
    const char *qmark = memchr(auth_end, '?', (size_t)(end - auth_end));
    const char *path_end = qmark ? qmark : end;

    if (path_end == auth_end) {
        snprintf(out->path, sizeof out->path, "/");
    } else {
        size_t plen = (size_t)(path_end - auth_end);
        if (plen >= sizeof out->path) return -1;
        memcpy(out->path, auth_end, plen);
        out->path[plen] = '\0';
    }
    if (qmark) {
        size_t qlen = (size_t)(end - (qmark + 1));
        if (qlen >= sizeof out->query) return -1;
        memcpy(out->query, qmark + 1, qlen);
        out->query[qlen] = '\0';
    }

    int rn = out->query[0]
        ? snprintf(out->raw_path, sizeof out->raw_path, "%s?%s", out->path, out->query)
        : snprintf(out->raw_path, sizeof out->raw_path, "%s", out->path);
    if (rn < 0 || (size_t)rn >= sizeof out->raw_path) return -1;
    return 0;
}

int url_effective_port(const ParsedUrl *u)
{
    if (!u) return 0;
    if (u->port > 0) return u->port;
    if (!strcmp(u->scheme, "https") || !strcmp(u->scheme, "wss")) return 443;
    if (!strcmp(u->scheme, "http") || !strcmp(u->scheme, "ws")) return 80;
    return 0;
}

static void normalize_dot_segments(const char *in, char *out, size_t cap)
{
    /* RFC 3986 remove_dot_segments for root-anchored path */
    const char *segs[128];
    size_t slens[128];
    int nseg = 0;
    int trailing_slash = 0;
    const char *p = in;
    if (*p == '/') p++;
    while (*p) {
        const char *s = p;
        while (*p && *p != '/') p++;
        size_t len = (size_t)(p - s);
        trailing_slash = (*p == '/');
        if (*p == '/') p++;
        if (len == 0 || (len == 1 && s[0] == '.')) {
            if (!*p) trailing_slash = 1;
            continue;
        }
        if (len == 2 && s[0] == '.' && s[1] == '.') {
            if (nseg > 0) nseg--;
            if (!*p) trailing_slash = 1;
            continue;
        }
        if (nseg < 128) {
            segs[nseg] = s;
            slens[nseg] = len;
            nseg++;
        }
    }
    size_t pos = 0;
    if (nseg == 0) {
        if (cap >= 2) { out[0] = '/'; out[1] = '\0'; }
        else if (cap) out[0] = '\0';
        return;
    }
    for (int i = 0; i < nseg; i++) {
        if (pos + 1 + slens[i] >= cap) break;
        out[pos++] = '/';
        memcpy(out + pos, segs[i], slens[i]);
        pos += slens[i];
    }
    if (trailing_slash && pos + 1 < cap) out[pos++] = '/';
    out[pos] = '\0';
}

static int format_origin(const ParsedUrl *b, char *out, size_t cap)
{
    int ipv6 = strchr(b->host, ':') != NULL;
    char port_s[16] = "";
    if (b->port > 0) snprintf(port_s, sizeof port_s, ":%d", b->port);
    int n = snprintf(out, cap, "%s://%s%s%s%s%s%s",
                     b->scheme,
                     b->userinfo[0] ? b->userinfo : "",
                     b->userinfo[0] ? "@" : "",
                     ipv6 ? "[" : "", b->host, ipv6 ? "]" : "",
                     port_s);
    return (n < 0 || (size_t)n >= cap) ? -1 : 0;
}

int url_resolve(const char *base, const char *ref, char *out, size_t cap)
{
    if (!ref || !out || !cap) return -1;
    /* Strip #fragment from ref */
    const char *hash = strchr(ref, '#');
    size_t rlen = hash ? (size_t)(hash - ref) : strlen(ref);
    char clean[4096];
    if (rlen >= sizeof clean) return -1;
    memcpy(clean, ref, rlen);
    clean[rlen] = '\0';

    /* Absolute URL with scheme? */
    ParsedUrl tmp;
    if (url_parse(clean, &tmp) == 0) {
        int n = snprintf(out, cap, "%s", clean);
        return (n < 0 || (size_t)n >= cap) ? -1 : 0;
    }
    if (!base) return -1;
    if (isalpha((unsigned char)clean[0])) { /* one with a scheme that can't be read is no path of base's */
        size_t i = 1;
        while (isalnum((unsigned char)clean[i]) || (clean[i] && strchr("+-.", clean[i]))) i++;
        if (clean[i] == ':') return -1;
    }

    ParsedUrl b;
    if (url_parse(base, &b) < 0) return -1;

    if (clean[0] == '/' && clean[1] == '/') {
        int n = snprintf(out, cap, "%s:%s", b.scheme, clean);
        return (n < 0 || (size_t)n >= cap) ? -1 : 0;
    }

    char origin[512];
    if (format_origin(&b, origin, sizeof origin) < 0) return -1;

    if (clean[0] == '\0') {
        int n = snprintf(out, cap, "%s%s", origin, b.raw_path);
        return (n < 0 || (size_t)n >= cap) ? -1 : 0;
    }
    if (clean[0] == '?') {
        int n = snprintf(out, cap, "%s%s%s", origin, b.path, clean);
        return (n < 0 || (size_t)n >= cap) ? -1 : 0;
    }

    const char *q = strchr(clean, '?');
    char rel_path[2048];
    size_t rplen = q ? (size_t)(q - clean) : strlen(clean);
    if (rplen >= sizeof rel_path) return -1;
    memcpy(rel_path, clean, rplen);
    rel_path[rplen] = '\0';

    char merged[4096];
    if (rel_path[0] == '/') {
        snprintf(merged, sizeof merged, "%s", rel_path);
    } else {
        const char *slash = strrchr(b.path, '/');
        size_t dlen = slash ? (size_t)(slash - b.path + 1) : 1;
        if (dlen + rplen >= sizeof merged) return -1;
        memcpy(merged, b.path, dlen);
        memcpy(merged + dlen, rel_path, rplen + 1);
    }

    char norm[2048];
    normalize_dot_segments(merged, norm, sizeof norm);
    int n = snprintf(out, cap, "%s%s%s", origin, norm, q ? q : "");
    return (n < 0 || (size_t)n >= cap) ? -1 : 0;
}

static char *url_encode_impl(const char *s, int keep_colon)
{
    if (!s) return strdup("");
    StrBuf sb;
    sb_init(&sb);
    static const char HEX[] = "0123456789ABCDEF";
    for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
        unsigned char c = *p;
        if (isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~' || (keep_colon && c == ':')) {
            if (sb_putc(&sb, (char)c) < 0) { sb_free(&sb); return NULL; }
        } else {
            char enc[3] = { '%', HEX[c >> 4], HEX[c & 0xF] };
            if (sb_append(&sb, enc, 3) < 0) { sb_free(&sb); return NULL; }
        }
    }
    return sb_take(&sb);
}

char *url_encode(const char *s) { return url_encode_impl(s, 0); }
char *url_encode_keep_colon(const char *s) { return url_encode_impl(s, 1); }

static int hex_val(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

int url_decode_buf(const char *src, size_t len, int plus_as_space, StrBuf *out)
{
    for (size_t i = 0; i < len; i++) {
        if (src[i] == '%') {
            if (i + 2 >= len) return -1;
            int hi = hex_val(src[i + 1]), lo = hex_val(src[i + 2]);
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
    EVP_Digest(data, len, out, &olen, EVP_sha1(), NULL);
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

int rm_rf(const char *path)
{
    if (!path || !*path) return -1;
    struct stat st;
    if (lstat(path, &st) < 0) return errno == ENOENT ? 0 : -1;
    if (!S_ISDIR(st.st_mode)) {
        return (unlink(path) == 0 || errno == ENOENT) ? 0 : -1;
    }
    DIR *d = opendir(path);
    if (!d) return errno == ENOENT ? 0 : -1;
    struct dirent *de;
    int rc = 0;
    while ((de = readdir(d)) != NULL) {
        if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, "..")) continue;
        char child[2048];
        int n = snprintf(child, sizeof child, "%s/%s", path, de->d_name);
        if (n < 0 || (size_t)n >= sizeof child) { rc = -1; continue; }
        if (rm_rf(child) < 0) rc = -1;
    }
    closedir(d);
    if (rc < 0) return -1;
    return (rmdir(path) == 0 || errno == ENOENT) ? 0 : -1;
}

char *read_file_all(const char *path, size_t max_bytes, size_t *out_len)
{
    if (out_len) *out_len = 0;
    if (!path) return NULL;
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return NULL;
    StrBuf sb;
    sb_init(&sb);
    char chunk[8192];
    for (;;) {
        ssize_t r = read(fd, chunk, sizeof chunk);
        if (r < 0 && errno == EINTR) continue;
        if (r < 0) { close(fd); sb_free(&sb); return NULL; }
        if (r == 0) break;
        if (max_bytes && sb.len + (size_t)r > max_bytes) {
            close(fd);
            sb_free(&sb);
            errno = EFBIG;
            return NULL;
        }
        if (sb_append(&sb, chunk, (size_t)r) < 0) { close(fd); sb_free(&sb); return NULL; }
    }
    close(fd);
    if (out_len) *out_len = sb.len;
    return sb_take(&sb);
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
                             mode_t mode, const char *suffix, int excl_nofollow, int sync_dir)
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
    if ((len > 0 && write_all_fd(fd, data, len) < 0) || fchmod(fd, mode) < 0 || fsync(fd) < 0) {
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
    return write_atomic_impl(path, data, len, mode, "tmp", 0, 0);
}

int write_file_durable(const char *path, const void *data, size_t len, mode_t mode)
{
    return write_atomic_impl(path, data, len, mode, "tmp", 1, 1);
}

int write_file_nofollow(const char *path, const void *data, size_t len, mode_t mode)
{
    return write_atomic_impl(path, data, len, mode, "part", 1, 0);
}

/* ------------------------------------------------------------------ safe /tmp (tmp.js) */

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
    StrBuf sb;
    sb_init(&sb);
    char chunk[8192];
    for (;;) {
        ssize_t r = read(fd, chunk, sizeof chunk);
        if (r < 0 && errno == EINTR) continue;
        if (r < 0) { close(fd); sb_free(&sb); return NULL; }
        if (r == 0) break;
        if (max_bytes && sb.len + (size_t)r > max_bytes) {
            close(fd);
            sb_free(&sb);
            errno = EFBIG;
            return NULL;
        }
        if (sb_append(&sb, chunk, (size_t)r) < 0) { close(fd); sb_free(&sb); return NULL; }
    }
    close(fd);
    if (out_len) *out_len = sb.len;
    return sb_take(&sb);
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
    if (max_size > 0 && fstat(fd, &st) == 0 && (size_t)st.st_size > max_size) {
        (void)ftruncate(fd, 0);
    }
    int rc = (len > 0 && write_all_fd(fd, data, len) < 0) ? -1 : 0;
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

static char cached_exe_dir[1024];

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
    char resolved[1024] = "";
    if (raw[0] && realpath(raw, resolved)) {
        char *slash = strrchr(resolved, '/');
        if (slash) {
            if (slash == resolved) slash[1] = '\0';
            else *slash = '\0';
        }
        snprintf(cached_exe_dir, sizeof cached_exe_dir, "%s", resolved);
    } else {
        snprintf(cached_exe_dir, sizeof cached_exe_dir, ".");
    }
    return cached_exe_dir;
}

static char cached_cfg_dir[1024];
static char cached_cfg_file[1056];

void config_reset_cache(void)
{
    cached_cfg_dir[0] = '\0';
    cached_cfg_file[0] = '\0';
}

const char *config_dir_path(void)
{
    if (cached_cfg_dir[0]) return cached_cfg_dir;
    char data_dir[1056];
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

cJSON *config_read(void)
{
    const char *p = config_file_path();
    if (!p) return cJSON_CreateObject();
    char *raw = read_file_all(p, 4 * 1024 * 1024, NULL);
    if (!raw) return cJSON_CreateObject();
    cJSON *obj = cJSON_Parse(raw);
    free(raw);
    if (!obj || !cJSON_IsObject(obj)) {
        cJSON_Delete(obj);
        return cJSON_CreateObject();
    }
    return obj;
}

int config_write(const cJSON *cfg)
{
    const char *p = config_file_path();
    if (!p || !cfg) return -1;
    char *json = cJSON_Print(cfg);
    if (!json) return -1;
    int rc = write_file_atomic(p, json, strlen(json), 0600);
    free(json);
    return rc;
}

/* ------------------------------------------------------------------ subprocess */

int run_exec_capture(const char *cmd, char *const argv[], int timeout_ms,
                     char **out_buf, int *exit_code)
{
    if (out_buf) *out_buf = NULL;
    if (exit_code) *exit_code = -1;
    if (!cmd || !argv) return -1;

    int pfd[2];
    if (pipe(pfd) < 0) return -1;
    (void)fcntl(pfd[0], F_SETFD, FD_CLOEXEC);
    (void)fcntl(pfd[1], F_SETFD, FD_CLOEXEC);

    pid_t pid = fork();
    if (pid < 0) {
        close(pfd[0]);
        close(pfd[1]);
        return -1;
    }
    if (pid == 0) {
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

    if (timed_out) {
        kill(pid, SIGKILL);
    }
    int st = 0;
    while (waitpid(pid, &st, 0) < 0 && errno == EINTR) {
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

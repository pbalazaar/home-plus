/* Home+ native service: core utilities (StrBuf, URL, encoding/crypto, stable sort,
 * clocks, SSRF/loopback check, atomic/safe fs, logging, config, env, subprocess). */
#ifndef HOMEPLUS_SVC_UTIL_H
#define HOMEPLUS_SVC_UTIL_H

#include <stddef.h>
#include <stdint.h>
#include <sys/socket.h>
#include <sys/types.h>

#include "cJSON.h"

/* ------------------------------------------------------------------ StrBuf */

typedef struct {
    char *data;
    size_t len;
    size_t cap;
} StrBuf;

void sb_init(StrBuf *sb);
void sb_free(StrBuf *sb);
void sb_clear(StrBuf *sb);
int sb_reserve(StrBuf *sb, size_t need);
int sb_append(StrBuf *sb, const void *data, size_t n);
int sb_puts(StrBuf *sb, const char *s);
int sb_putc(StrBuf *sb, char c);
int sb_printf(StrBuf *sb, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
/* Returns a malloc'd NUL-terminated buffer (never NULL unless OOM) and resets sb. */
char *sb_take(StrBuf *sb);

/* ------------------------------------------------------------------ URL */

typedef struct {
    char scheme[16];     /* lowercase, e.g. "http", "https" */
    char userinfo[256];  /* raw user:pass if present */
    char host[256];      /* lowercase, IPv6 brackets stripped, e.g. "::1" */
    int port;            /* explicit port, or 0 if omitted */
    char path[2048];     /* path starting with '/' (defaults to "/") */
    char query[2048];    /* query without leading '?', or "" */
    char raw_path[4096]; /* path + optional "?query" */
} ParsedUrl;

/* Parses an absolute http/https/ws/etc. URL. Returns 0 on success, -1 if invalid. */
int url_parse(const char *url, ParsedUrl *out);
/* Default port for scheme (80 for http/ws, 443 for https/wss) when port == 0. */
int url_effective_port(const ParsedUrl *u);
/* Resolves ref (absolute, scheme-relative, root-relative, or relative) against base.
 * Returns 0 on success, -1 on invalid URL or overflow. */
int url_resolve(const char *base, const char *ref, char *out, size_t cap);
/* Percent-encoding (RFC 3986 unreserved). Caller frees returned string. */
char *url_encode(const char *s);
/* Percent-encoding keeping ':' unescaped (for Stremio deep links). Caller frees. */
char *url_encode_keep_colon(const char *s);
/* Percent-decoding into StrBuf. Returns 0 on success, -1 on malformed %XX. */
int url_decode_buf(const char *src, size_t len, int plus_as_space, StrBuf *out);
/* Convenience wrapper returning malloc'd string, or NULL on malformed %XX / OOM. */
char *url_decode(const char *s, int plus_as_space);

/* ------------------------------------------------------------------ encoding & crypto */

char *base64_encode(const unsigned char *in, size_t len);
int base64_decode(const char *in, unsigned char *out, size_t cap, size_t *out_len);
/* Lowercase hex; out must hold at least 2*len + 1 bytes. */
void hex_encode(const unsigned char *in, size_t len, char *out);
/* CSPRNG via OpenSSL RAND_bytes with /dev/urandom fallback. Returns 0 on ok, -1 on error. */
int random_bytes(unsigned char *out, size_t len);
/* Generates num_bytes random bytes encoded as 2*num_bytes lowercase hex + NUL. */
int random_hex(char *out, size_t num_bytes);
void sha1_bytes(const void *data, size_t len, unsigned char out[20]);
void sha1_hex(const void *data, size_t len, char out[41]);
/* Constant-time byte comparison. Returns 1 if alen == blen and bytes match, else 0. */
int const_time_eq(const void *a, size_t alen, const void *b, size_t blen);

/* ------------------------------------------------------------------ sort */

/* Stable merge sort (C qsort is not guaranteed stable). */
void stable_sort(void *base, size_t nmemb, size_t size, int (*cmp)(const void *, const void *));

/* ------------------------------------------------------------------ clocks */

int64_t monotonic_ms(void);
int64_t clock_now_ms(void);
/* Test seam: override clock_now_ms() (NULL restores real CLOCK_REALTIME). */
void util_set_clock_fn(int64_t (*fn)(void));
/* Formats current UTC time as ISO-8601 ("...SS.mmmZ" if with_ms, else "...SSZ"). */
void iso_utc_now(char *out, size_t cap, int with_ms);

/* ------------------------------------------------------------------ SSRF / loopback */

/* 1 if host refers to this TV (localhost, *.localhost, 127/8, 0/8, ::, ::1,
 * IPv4-mapped IPv6 forms including hex, shorthand/hex/octal IPv4), else 0. */
int on_this_tv(const char *host);
/* 1 if resolved IPv4/IPv6 sockaddr is loopback or 0.0.0.0/8 or ::, else 0. */
int on_this_tv_sockaddr(const struct sockaddr *sa);

/* ------------------------------------------------------------------ filesystem */

int mkdir_p(const char *path, mode_t mode);
/* Recursive removal using lstat (never follows symlinks); ENOENT is success. */
int rm_rf(const char *path);
/* Reads whole file up to max_bytes into malloc'd NUL-terminated buffer (NULL on error/too big). */
char *read_file_all(const char *path, size_t max_bytes, size_t *out_len);
/* Atomic write: write <path>.<pid>.tmp, fchmod, fsync, close, rename. */
int write_file_atomic(const char *path, const void *data, size_t len, mode_t mode);
/* Durable atomic write: O_EXCL temp file, fsync file, rename, fsync parent dir. */
int write_file_durable(const char *path, const void *data, size_t len, mode_t mode);
/* Atomic write that never follows a symlink at <path>.<pid>.part (writeForLauncher). */
int write_file_nofollow(const char *path, const void *data, size_t len, mode_t mode);

/* Safe /tmp operations (service/tmp.js parity): O_NOFOLLOW|O_NONBLOCK, regular file
 * owned by geteuid(), chmod 0600, unlink+O_EXCL replacement on symlink/FIFO/foreign file. */
char *tmp_read(const char *path, size_t max_bytes, size_t *out_len);
int tmp_write(const char *path, const void *data, size_t len);
int tmp_append(const char *path, const void *data, size_t len, size_t max_size);
int tmp_has(const char *path);
/* Returns 1 if newly claimed, 0 if already ours, -1 on error. */
int tmp_claim(const char *path);

/* ------------------------------------------------------------------ logging */

/* Rotates existing log to <path>.1 and truncates <path> (safe /tmp ops). */
void log_init(const char *log_path);
void log_msg(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
const char *log_path_get(void);

/* ------------------------------------------------------------------ env, uid & config */

/* Returns fallback if env var is unset or empty. */
const char *env_str(const char *name, const char *fallback);
/* Returns fallback only if env var is unset (empty string "" is returned as ""). */
const char *env_str_raw(const char *name, const char *fallback);
int env_int(const char *name, int fallback);
int64_t env_i64(const char *name, int64_t fallback);
/* 1 if running as root. Honors HOMEPLUS_MOCK_UID ONLY when HOMEPLUS_LUNA_MOCK is set. */
int is_root(void);
/* Directory containing the running binary (no trailing slash unless "/"). */
const char *exe_dir(void);
/* Writable config dir: HOMEPLUS_CONFIG_DIR -> /var/lib/homeplus -> <exe_dir>/data. */
const char *config_dir_path(void);
const char *config_file_path(void);
/* Test seam: clear cached config path so tests changing HOMEPLUS_CONFIG_DIR re-resolve. */
void config_reset_cache(void);
/* Reads config.json; always returns a valid cJSON object ({} if missing/corrupt). */
cJSON *config_read(void);
/* Atomically writes config.json with mode 0600. Returns 0 on ok, -1 on error. */
int config_write(const cJSON *cfg);

/* ------------------------------------------------------------------ subprocess */

/* Blocking fork/execvp without shell (call on worker thread). Captures stdout+stderr
 * into *out_buf (malloc'd, may be NULL if caller passes NULL). Returns 0 if spawned,
 * -1 on fork/pipe error or timeout (kills child on timeout). */
int run_exec_capture(const char *cmd, char *const argv[], int timeout_ms,
                     char **out_buf, int *exit_code);

#endif /* HOMEPLUS_SVC_UTIL_H */

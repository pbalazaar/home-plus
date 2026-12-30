/* Home+ native service: core utilities (StrBuf, URL, encoding/crypto, stable sort,
 * clocks, SSRF/loopback check, atomic/safe fs, logging, config, env, subprocess). */
#ifndef HOMEPLUS_SVC_UTIL_H
#define HOMEPLUS_SVC_UTIL_H

#include <pthread.h>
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

/* ------------------------------------------------------------------ text */

int contains_ci(const char *s, const char *part);       /* part is in s, in any case (ASCII); an empty or missing one isn't */
int ends_with(const char *s, const char *end);
int has_token_ci(const char *list, const char *token);  /* token is one of a header's comma-separated values, in any case */
int is_word_or_dash(char c);                            /* [A-Za-z0-9_-] */
int hex_digit(char c);                                  /* 0 to 15, or -1 */
void strip_slashes(char *s);                            /* those at its end */

/* ------------------------------------------------------------------ URL */

#define URL_MAX       8192 /* the longest address read; a longer one isn't cut, it's refused */
#define URL_HOST_MAX  300  /* "host:port" */

/* An http or https address in its parts, ready to be asked for or checked */
typedef struct {
    const char *scheme;  /* "http" or "https" */
    char userinfo[256];  /* "user:password" as it was written, or "" */
    char host[256];      /* lower case, an IPv6 address without its brackets */
    int port;            /* 0: the scheme's own */
    char path[URL_MAX];  /* from its first "/" */
    char query[URL_MAX]; /* without its "?", or "" */
} ParsedUrl;

/* Reads an address as a browser does (and Node's URL did): spaces around it and line breaks in it don't count, "\"
 * is a "/", "." and ".." are taken as they come, what an address can't hold as it is (a space, a quote, a letter
 * outside ASCII) is percent-encoded, and the fragment is dropped. So what's checked is what's asked for. Returns -1 if
 * it's no http or https address. */
int url_parse(const char *url, ParsedUrl *out);
int url_effective_port(const ParsedUrl *u);
/* "host", or "host:port" where the port isn't the scheme's own; an IPv6 address in brackets */
void url_host_port(const ParsedUrl *u, char out[URL_HOST_MAX]);
/* ref as it's meant on base's page (a redirect's Location, say), read as above. Returns -1 if it's no address. */
int url_resolve(const char *base, const char *ref, char *out, size_t cap);
/* As JavaScript's encodeURIComponent: letters, digits and -_.!~*'() stay as they are. The caller frees it. */
char *url_encode(const char *s);
/* The same, but ":" stays too (Stremio's ids in its links). The caller frees it. */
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
/* OpenSSL goes by its own defaults, never by the TV's /etc/ssl/openssl.cnf, which it would read when it's first used: a
 * firmware's could ask for algorithms that aren't linked in here. Before anything in main() that uses it. */
void openssl_start(void);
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
/* A condition whose wait isn't touched when the TV sets its clock (it does once it's on the network). The wait's answer
 * is 0 once ms are over. */
void cond_init(pthread_cond_t *c);
int cond_wait_ms(pthread_cond_t *c, pthread_mutex_t *mu, int ms);

/* ------------------------------------------------------------------ SSRF / loopback */

/* 1 if host refers to this TV (localhost, *.localhost, 127/8, 0/8, ::, ::1,
 * IPv4-mapped IPv6 forms including hex, shorthand/hex/octal IPv4), else 0. */
int on_this_tv(const char *host);
/* 1 if resolved IPv4/IPv6 sockaddr is loopback or 0.0.0.0/8 or ::, else 0. */
int on_this_tv_sockaddr(const struct sockaddr *sa);

/* ------------------------------------------------------------------ sockets */

/* As socket() and accept(), for one that no program the service starts gets */
int sock_new(int family, int type, int protocol);
int sock_accept(int listen_fd);
/* A TCP socket as the service uses them: it doesn't block, and a small message goes at once (left to TCP, one sent right
 * after another waits up to 40 ms for the first to be acknowledged) */
int sock_setup(int fd);

/* ------------------------------------------------------------------ filesystem */

int mkdir_p(const char *path, mode_t mode);
/* Recursive removal using lstat (never follows symlinks); ENOENT is success. */
int rm_rf(const char *path);
/* Reads whole file up to max_bytes into malloc'd NUL-terminated buffer (NULL on error/too big, or if it's no plain
 * file). */
char *read_file_all(const char *path, size_t max_bytes, size_t *out_len);
/* Atomic write: write <path>.<pid>.tmp, fchmod, fsync, close, rename. */
int write_file_atomic(const char *path, const void *data, size_t len, mode_t mode);
/* Durable atomic write: O_EXCL temp file, fsync file, rename, fsync parent dir. */
int write_file_durable(const char *path, const void *data, size_t len, mode_t mode);
/* Atomic write that never follows a symlink at <path>.<pid>.part (writeForLauncher). */
int write_file_nofollow(const char *path, const void *data, size_t len, mode_t mode); /* (nor waits for the disk) */

/* Safe /tmp operations: O_NOFOLLOW|O_NONBLOCK, regular file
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
void env_base(const char *name, const char *fallback, char *out, size_t cap); /* an address, without slashes at its end */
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
/* Reads config.json; always returns a valid cJSON object ({} if it's missing, damaged, or can't be read). A damaged one
 * (not JSON, or no object) is moved to config.json.damaged first, so that nothing is written over it. */
cJSON *config_read(void);
/* Whether that's what it made of a file that's there but couldn't be read: what's in it isn't known. */
int config_unread(const cJSON *cfg);
/* Atomically writes config.json with mode 0600. Returns 0 on ok, -1 on error: nothing has changed then, and
 * CONFIG_NOT_WRITTEN is what to say to whoever asked (errno, and the log, have the reason). What config_read() made of
 * a file that's there but couldn't be read is refused: it would take the place of everything in it. */
int config_write(const cJSON *cfg);
#define CONFIG_NOT_WRITTEN "config.json can't be written"
/* Whether it can be: it's written as it is, to see. */
int config_writable(void);

/* ------------------------------------------------------------------ subprocess */

/* For a child about to become another program: every signal as it is for a new one. (What's ignored, as SIGPIPE is
 * here, would stay ignored.) */
void child_signals(void);
/* Blocking fork/execvp without shell (call on worker thread). Captures stdout+stderr
 * into *out_buf (malloc'd, may be NULL if caller passes NULL). Returns 0 once it has ended,
 * -1 if it couldn't be run or how it ended can't be known, or on timeout (kills child on timeout). */
int run_exec_capture(const char *cmd, char *const argv[], int timeout_ms,
                     char **out_buf, int *exit_code);

#endif /* HOMEPLUS_SVC_UTIL_H */

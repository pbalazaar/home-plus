/* Home+ native service: remote image proxy (/img/<16-hex>) & 64 MB disk cache. */
#include "images.h"
#include "http_client.h"
#include "util.h"

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <unistd.h>

typedef struct LruEntry {
    char key[17];
    char *url;
    char *fallback;
    int never; /* it turned out too large, or broken, once part of it had been passed on: not fetched again */
    struct LruEntry *prev;
    struct LruEntry *next;
} LruEntry;

typedef struct ImgJob ImgJob;

struct Images {
    Loop *loop;
    WorkPool *work;
    char cache_dir[1024];
    int cache_dir_explicit;
    int cache_dir_made;
    size_t max_entries;
    size_t max_image_bytes;
    size_t cache_max_bytes;
    int timeout_ms;
    int deadline_ms;
    int trim_delay_ms;

    LruEntry *lru_head; /* MRU */
    LruEntry *lru_tail; /* LRU */
    size_t lru_count;

    LoopTimerId trim_timer;
    uint64_t part_seq;

    ImgJob *jobs;
    int stopping;
};

struct ImgJob {
    Images *im;
    Loop *loop;
    HttpReq *req; /* loop-thread only; NULL once client hung up or replied */
    WorkId work_id;

    char key[17];
    char *url;
    char *fallback;
    char cache_file[1100];
    char part_file[1150];
    int has_cache;
    int allow_initial_local;
    int64_t started_ms;
    int idle_ms;
    int deadline_ms;
    size_t max_bytes;

    /* worker-side state */
    int part_fd;
    int part_failed;
    size_t written_bytes;
    int upstream_status;
    int depth;      /* redirects followed */
    char *location; /* where the answer under way redirects to */
    int bad_reply;  /* a header no HTTP answer may carry */
    int sent_headers_worker;
    int cached_ok;
    int ok;
    int fail_status;
    int not_now; /* (a fallback's) the first address couldn't be had now, but may be later */

    /* loop-side state */
    int sent_headers_loop;
    int finished;

    /* shared cancellation/disconnect visibility */
    atomic_int client_gone;
    atomic_int refcount;

    ImgJob *prev;
    ImgJob *next;
};

typedef struct {
    ImgJob *job;
    char *content_type;
    int64_t length; /* -1: its server doesn't say */
} BeginMsg;

typedef struct {
    ImgJob *job;
    size_t len;
    unsigned char data[];
} ChunkMsg;

/* ------------------------------------------------------------------ helpers */

static int is_valid_key(const char *key)
{
    if (!key || strlen(key) != 16) return 0;
    for (int i = 0; i < 16; i++) {
        unsigned char c = (unsigned char)key[i];
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) return 0;
    }
    return 1;
}

void images_key(const char *url, const char *fallback_url, char out[17])
{
    char full[41];
    if (fallback_url && fallback_url[0]) {
        size_t ul = strlen(url), fl = strlen(fallback_url);
        char *buf = malloc(ul + 1 + fl);
        if (buf) {
            memcpy(buf, url, ul);
            buf[ul] = '\0';
            memcpy(buf + ul + 1, fallback_url, fl);
            sha1_hex(buf, ul + 1 + fl, full);
            free(buf);
        } else {
            sha1_hex(url, ul, full);
        }
    } else {
        sha1_hex(url ? url : "", url ? strlen(url) : 0, full);
    }
    memcpy(out, full, 16);
    out[16] = '\0';
}

static int ensure_cache_dir(Images *im, char *out, size_t cap)
{
    if (!im->cache_dir[0]) {
        const char *cfg = config_dir_path();
        if (!cfg || !cfg[0]) return 0;
        int n = snprintf(im->cache_dir, sizeof im->cache_dir, "%s/images", cfg);
        if (n <= 0 || (size_t)n >= sizeof im->cache_dir) {
            im->cache_dir[0] = '\0';
            return 0;
        }
    }
    struct stat st;
    if (stat(im->cache_dir, &st) != 0) {
        if (im->cache_dir_made) return 0; /* Remove Home+ took it away: what was watched doesn't come back */
        if (mkdir_p(im->cache_dir, 0700) != 0 || stat(im->cache_dir, &st) != 0) return 0;
    }
    if (!S_ISDIR(st.st_mode)) return 0;
    im->cache_dir_made = 1;
    if (strlen(im->cache_dir) >= cap) return 0;
    memcpy(out, im->cache_dir, strlen(im->cache_dir) + 1);
    return 1;
}

/* http or https, and not on this TV (servers on the network are fine: Jellyfin's and Plex's are) */
static int may_fetch(const char *url, int ours)
{
    ParsedUrl u;
    return url_parse(url, &u) == 0 && (ours || !on_this_tv(u.host));
}

static int is_preview_art_url(const char *url)
{
    if (env_str("HOMEPLUS_PREVIEW_ART_STRICT", NULL) != NULL) return 0;
    const char *base = env_str("HOMEPLUS_PREVIEW_ART", NULL);
    if (!base || !base[0] || !url) return 0;
    size_t blen = strlen(base);
    return strncmp(url, base, blen) == 0 && url[blen] == '/';
}

/* ------------------------------------------------------------------ LRU map */

static void lru_unlink(Images *im, LruEntry *e)
{
    if (e->prev) e->prev->next = e->next;
    else if (im->lru_head == e) im->lru_head = e->next;
    if (e->next) e->next->prev = e->prev;
    else if (im->lru_tail == e) im->lru_tail = e->prev;
    e->prev = e->next = NULL;
}

static void lru_push_front(Images *im, LruEntry *e)
{
    e->prev = NULL;
    e->next = im->lru_head;
    if (im->lru_head) im->lru_head->prev = e;
    else im->lru_tail = e;
    im->lru_head = e;
}

static LruEntry *lru_find(Images *im, const char *key)
{
    for (LruEntry *e = im->lru_head; e; e = e->next) {
        if (strcmp(e->key, key) == 0) return e;
    }
    return NULL;
}

static void lru_entry_free(LruEntry *e)
{
    if (!e) return;
    free(e->url);
    free(e->fallback);
    free(e);
}

/* ------------------------------------------------------------------ disk cache trimming */

typedef struct {
    char *name;
    int64_t mtime_ns;
    size_t size;
} CacheFile;

static int cmp_cache_file(const void *a, const void *b)
{
    const CacheFile *ca = a;
    const CacheFile *cb = b;
    if (ca->mtime_ns < cb->mtime_ns) return -1;
    if (ca->mtime_ns > cb->mtime_ns) return 1;
    return 0;
}

void images_trim_now(Images *im)
{
    if (!im) return;
    char dir[1024];
    if (!ensure_cache_dir(im, dir, sizeof dir)) return;

    DIR *d = opendir(dir);
    if (!d) {
        log_msg("image cache: %s", strerror(errno));
        return;
    }

    CacheFile *files = NULL;
    size_t n = 0, cap = 0;
    size_t total = 0;
    struct dirent *de;
    while ((de = readdir(d)) != NULL) {
        if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, "..")) continue;

        char full[1280];
        snprintf(full, sizeof full, "%s/%s", dir, de->d_name);
        struct stat st;
        if (stat(full, &st) != 0 || !S_ISREG(st.st_mode)) continue;

        if (n == cap) {
            size_t nc = cap ? cap * 2 : 32;
            CacheFile *nf = realloc(files, nc * sizeof *nf);
            if (!nf) break;
            files = nf;
            cap = nc;
        }
        files[n].name = strdup(de->d_name);
        if (!files[n].name) break;
#ifdef __APPLE__
        files[n].mtime_ns = (int64_t)st.st_mtimespec.tv_sec * 1000000000LL + st.st_mtimespec.tv_nsec;
#else
        files[n].mtime_ns = (int64_t)st.st_mtim.tv_sec * 1000000000LL + st.st_mtim.tv_nsec;
#endif
        files[n].size = (size_t)st.st_size;
        total += (size_t)st.st_size;
        n++;
    }
    closedir(d);

    if (total > im->cache_max_bytes && n > 0) {
        stable_sort(files, n, sizeof *files, cmp_cache_file);
        size_t target = (im->cache_max_bytes * 8) / 10;
        for (size_t i = 0; i < n && total > target; i++) {
            char full[1280];
            snprintf(full, sizeof full, "%s/%s", dir, files[i].name);
            if (unlink(full) != 0 && errno != ENOENT) {
                log_msg("image cache: %s", strerror(errno));
                break;
            }
            total = total >= files[i].size ? total - files[i].size : 0;
        }
    }

    for (size_t i = 0; i < n; i++) free(files[i].name);
    free(files);
}

static void on_trim_timer(Loop *loop, void *ctx)
{
    (void)loop;
    Images *im = ctx;
    im->trim_timer = 0;
    images_trim_now(im);
}

static void schedule_trim(Images *im)
{
    if (!im || im->stopping || im->trim_timer) return;
    im->trim_timer = loop_timer_add(im->loop, im->trim_delay_ms, 0, on_trim_timer, im);
}

/* ------------------------------------------------------------------ ImgJob refcount & list */

static void job_ref(ImgJob *j)
{
    atomic_fetch_add(&j->refcount, 1);
}

static void job_unref(ImgJob *j)
{
    if (atomic_fetch_sub(&j->refcount, 1) == 1) {
        if (j->part_fd >= 0) {
            close(j->part_fd);
            j->part_fd = -1;
        }
        free(j->url);
        free(j->fallback);
        free(j->location);
        free(j);
    }
}

static void job_unlink(ImgJob *j)
{
    Images *im = j->im;
    if (!im) return;
    if (j->prev) j->prev->next = j->next;
    else if (im->jobs == j) im->jobs = j->next;
    if (j->next) j->next->prev = j->prev;
    j->prev = j->next = NULL;
    j->im = NULL;
}

static void on_loop_begin(Loop *loop, void *ctx)
{
    (void)loop;
    BeginMsg *m = ctx;
    ImgJob *j = m->job;
    if (!atomic_load(&j->client_gone) && j->req && http_req_is_open(j->req) && !j->finished) {
        j->sent_headers_loop = 1;
        if (http_reply_begin(j->req, 200, m->content_type,
                             "Cache-Control: max-age=86400\r\n", m->length) != 0) {
            j->req = NULL;
            atomic_store(&j->client_gone, 1);
        }
    }
    free(m->content_type);
    free(m);
    job_unref(j);
}

static void on_loop_chunk(Loop *loop, void *ctx)
{
    (void)loop;
    ChunkMsg *m = ctx;
    ImgJob *j = m->job;
    if (!atomic_load(&j->client_gone) && j->req && http_req_is_open(j->req) &&
        j->sent_headers_loop && !j->finished) {
        if (http_reply_write(j->req, m->data, m->len) != 0) {
            j->req = NULL;
            atomic_store(&j->client_gone, 1);
        }
    }
    free(m);
    job_unref(j);
}

/* ------------------------------------------------------------------ worker callbacks */

static int write_all_fd(int fd, const unsigned char *p, size_t len)
{
    while (len > 0) {
        ssize_t k = write(fd, p, len);
        if (k < 0 && errno == EINTR) continue;
        if (k <= 0) return -1;
        p += k;
        len -= (size_t)k;
    }
    return 0;
}

static void drop_part(ImgJob *j)
{
    if (j->part_fd >= 0) {
        close(j->part_fd);
        j->part_fd = -1;
    }
    if (j->part_file[0]) {
        unlink(j->part_file);
        j->part_file[0] = '\0';
    }
    j->part_failed = 1;
}

/* what a header value may hold, as Node's HTTP parser holds it to */
static int header_ok(const char *v)
{
    for (; *v; v++) {
        unsigned char c = (unsigned char)*v;
        if ((c < 0x20 && c != '\t') || c == 0x7F) return 0;
    }
    return 1;
}

static int worker_on_headers(int status, const HttpRespHeader *headers, size_t nheaders,
                             int64_t content_length, void *ctx)
{
    ImgJob *j = ctx;
    j->upstream_status = status;
    const char *ct = http_headers_get(headers, nheaders, "Content-Type");
    const char *location = http_headers_get(headers, nheaders, "Location");
    if ((ct && !header_ok(ct)) || (location && !header_ok(location))) {
        j->bad_reply = 1;
        return 1;
    }
    if (status >= 300 && status < 400 && location && location[0] && j->depth < IMAGES_MAX_REDIRECTS) {
        j->location = strdup(location);
        return 1;
    }
    if (status != 200) return 1; /* abort before streaming so fallback can run */

    if (j->has_cache && j->part_file[0]) {
        /* (a part a power cut left under the same name is written over) */
        int fd = open(j->part_file, O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW | O_CLOEXEC, 0600);
        if (fd >= 0) {
            j->part_fd = fd;
        } else {
            j->part_failed = 1;
            j->part_file[0] = '\0';
        }
    }

    j->sent_headers_worker = 1;
    if (!atomic_load(&j->client_gone)) {
        BeginMsg *m = calloc(1, sizeof *m);
        if (m) {
            m->content_type = strdup((ct && ct[0]) ? ct : "image/jpeg");
            m->length = content_length;
            m->job = j;
            job_ref(j);
            if (!m->content_type || loop_post(j->loop, on_loop_begin, m) != 0) {
                free(m->content_type);
                free(m);
                job_unref(j);
            }
        }
    }
    return 0;
}

static int worker_on_chunk(const void *data, size_t len, void *ctx)
{
    ImgJob *j = ctx;
    if (j->part_fd >= 0) {
        if (write_all_fd(j->part_fd, data, len) != 0) {
            drop_part(j);
        } else {
            j->written_bytes += len;
        }
    } else {
        j->written_bytes += len;
    }

    if (!atomic_load(&j->client_gone) && len > 0) {
        ChunkMsg *m = malloc(sizeof *m + len);
        if (m) {
            m->job = j;
            m->len = len;
            memcpy(m->data, data, len);
            job_ref(j);
            if (loop_post(j->loop, on_loop_chunk, m) != 0) {
                free(m);
                job_unref(j);
            }
        }
    } else if (atomic_load(&j->client_gone) && !j->has_cache) {
        return 1; /* no cache and client hung up: stop downloading immediately */
    }
    return 0;
}

/* What the launcher is told when there's no picture. 503: not now, so it asks again (the TV's network isn't up yet or its clock not
 * set, or the server is down, starting or busy); 404: its server has none; 502: never (too large, broken, from the TV itself). */
static int failed_as(const ImgJob *j, HttpClientErr err)
{
    int said = j->upstream_status;
    switch (err) {
    case HTTP_ERR_ABORTED: /* (by worker_on_headers) */
        if (j->bad_reply || said == 200) return 502;
        return said == 408 || said == 425 || said == 429 || said >= 500 ? 503 : 404;
    case HTTP_ERR_CONNECT:
    case HTTP_ERR_TLS:
    case HTTP_ERR_TIMEOUT:
    case HTTP_ERR_TRUNCATED:
    case HTTP_ERR_IO:
    case HTTP_ERR_CANCELLED:
        return 503;
    default:
        return 502;
    }
}

static void img_work_fn(WorkTask *task, void *ctx)
{
    ImgJob *j = ctx;
    char *url = strdup(j->url);
    if (!url) j->fail_status = 502;
    while (url) {
        int64_t elapsed = monotonic_ms() - j->started_ms;
        int rem_deadline = j->deadline_ms - (int)elapsed;
        if (rem_deadline <= 0) {
            j->fail_status = 503;
            break;
        }

        HttpClientReq hreq;
        memset(&hreq, 0, sizeof hreq);
        hreq.method = "GET";
        hreq.url = url;
        hreq.timeout_ms = j->idle_ms;
        hreq.deadline_ms = rem_deadline;
        hreq.max_body_bytes = j->max_bytes;
        hreq.block_local = j->depth > 0 || !j->allow_initial_local; /* (by name and by each address it resolves to) */
        hreq.on_headers = worker_on_headers;
        hreq.on_chunk = worker_on_chunk;
        hreq.stream_ctx = j;

        j->upstream_status = 0;
        HttpClientResp resp;
        int rc = http_fetch(&hreq, task, &resp);
        if (j->location) {
            char next[URL_MAX];
            int ok = url_resolve(url, j->location, next, sizeof next) == 0 && may_fetch(next, 0);
            free(j->location);
            j->location = NULL;
            http_client_resp_free(&resp);
            if (ok) {
                free(url);
                url = strdup(next);
                j->depth++;
                if (url) continue;
            }
            log_msg("image: a redirect to the TV itself, or not to a web server, refused");
            j->fail_status = 502;
            break;
        }

        if (rc == 0 && resp.status == 200) {
            j->ok = 1;
            if (j->part_fd >= 0) {
                int ok_close = (close(j->part_fd) == 0);
                j->part_fd = -1;
                if (ok_close && j->written_bytes > 0 && rename(j->part_file, j->cache_file) == 0) {
                    j->cached_ok = 1;
                    j->part_file[0] = '\0';
                } else {
                    drop_part(j);
                }
            }
        } else {
            j->fail_status = failed_as(j, resp.err);
        }
        http_client_resp_free(&resp);
        break;
    }
    free(url);
    if (!j->ok) drop_part(j);
}

static void start_fetch_or_cached(Images *im, HttpReq *req, const char *key, const char *url,
                                  const char *fallback, int64_t started_ms, int not_now);

static void on_client_disconnect(HttpReq *req, void *ctx)
{
    (void)req;
    ImgJob *j = ctx;
    j->req = NULL;
    atomic_store(&j->client_gone, 1);
    /* With no cache, abort upstream immediately; with a cache, let it finish into the cache. */
    if (!j->has_cache && j->im && j->work_id) {
        work_cancel(j->im->work, j->work_id);
    }
}

static void img_work_done(Loop *loop, void *ctx, int cancelled)
{
    (void)loop;
    ImgJob *j = ctx;
    Images *im = j->im;
    j->finished = 1;
    j->work_id = 0;

    HttpReq *req = j->req;
    j->req = NULL;
    if (req) http_req_set_on_close(req, NULL, NULL);
    if (req && !http_req_is_open(req)) req = NULL;

    if (im) job_unlink(j);

    LruEntry *asked = im && !j->ok && j->sent_headers_worker && j->fail_status == 502 ? lru_find(im, j->key) : NULL;
    if (asked) asked->never = 1; /* (the launcher asks again for one that was cut short) */

    if (j->cached_ok && im && !im->stopping) {
        schedule_trim(im);
    }

    /* (a server that answered 200 had its say: a failure after that is no reason for the fallback) */
    int fall_back = !cancelled && im && !im->stopping && !j->ok && !j->sent_headers_worker && j->fallback &&
                    (req || j->has_cache) && monotonic_ms() - j->started_ms < im->deadline_ms;
    if (fall_back) {
        char fb_key[17];
        images_key(j->fallback, NULL, fb_key);
        start_fetch_or_cached(im, req, fb_key, j->fallback, NULL, j->started_ms, j->fail_status == 503);
    } else if (req && cancelled) {
        http_reply_abort(req);
    } else if (req) {
        if (j->ok && j->sent_headers_loop) http_reply_end(req);
        else if (j->sent_headers_loop) http_reply_abort(req); /* cut short: so is the launcher's */
        else http_reply_empty(req, j->not_now ? 503 : j->fail_status ? j->fail_status : 502);
    }

    job_unref(j);
}

/* req NULL: only into the cache, for the next time it's on show */
static void start_fetch_or_cached(Images *im, HttpReq *req, const char *key, const char *url,
                                  const char *fallback, int64_t started_ms, int not_now)
{
    /* 1. Try disk cache first */
    char dir[1024];
    char cache_file[1100] = "";
    int has_cache = ensure_cache_dir(im, dir, sizeof dir);
    if (has_cache) {
        int n = snprintf(cache_file, sizeof cache_file, "%s/%s", dir, key);
        if (n <= 0 || (size_t)n >= sizeof cache_file) {
            has_cache = 0;
            cache_file[0] = '\0';
        }
    }

    if (has_cache) {
        size_t len = 0;
        char *buf = read_file_all(cache_file, im->max_image_bytes, &len);
        if (buf && len > 0) {
            struct stat st;
            if (stat(cache_file, &st) == 0 && time(NULL) - st.st_mtime > 86400)
                utimes(cache_file, NULL); /* recently shown (to the day: not a write to the flash each time; and never back, by a
                                           * clock that isn't set yet, or it would be the first to go) */
            const char *ct = ((unsigned char)buf[0] == 0x89) ? "image/png" : "image/jpeg";
            if (req) http_reply(req, 200, ct, "Cache-Control: max-age=86400\r\n", buf, len);
            free(buf);
            return;
        }
        free(buf);
    }
    if (!req && !has_cache) return;

    /* 2. The first address: refused unless it's another web server's */
    char first[URL_MAX];
    if (url_resolve(NULL, url, first, sizeof first) != 0) first[0] = '\0';
    int allow_local = is_preview_art_url(first);
    if (!may_fetch(first, allow_local)) {
        log_msg("image: a picture from the TV itself, or not from a web server, refused");
        if (fallback && fallback[0] && monotonic_ms() - started_ms < im->deadline_ms) {
            char fb_key[17];
            images_key(fallback, NULL, fb_key);
            start_fetch_or_cached(im, req, fb_key, fallback, NULL, started_ms, not_now);
            return;
        }
        if (req) http_reply_empty(req, not_now ? 503 : 404);
        return;
    }

    /* 3. Spawn streaming fetch on WorkPool */
    ImgJob *j = calloc(1, sizeof *j);
    if (!j) {
        if (req) http_reply_empty(req, 500);
        return;
    }
    j->im = im;
    j->loop = im->loop;
    j->req = req;
    memcpy(j->key, key, 17);
    j->url = strdup(first);
    j->fallback = (fallback && fallback[0]) ? strdup(fallback) : NULL;
    j->has_cache = has_cache;
    j->allow_initial_local = allow_local;
    j->started_ms = started_ms;
    j->not_now = not_now;
    j->idle_ms = im->timeout_ms;
    j->deadline_ms = im->deadline_ms;
    j->max_bytes = im->max_image_bytes;
    j->part_fd = -1;
    atomic_store(&j->refcount, 1);
    atomic_store(&j->client_gone, !req);

    if (has_cache) {
        snprintf(j->cache_file, sizeof j->cache_file, "%s", cache_file);
        snprintf(j->part_file, sizeof j->part_file, "%s.%llu.part",
                 cache_file, (unsigned long long)(++im->part_seq));
    }

    if (!j->url || (fallback && fallback[0] && !j->fallback)) {
        job_unref(j);
        if (req) http_reply_empty(req, 500);
        return;
    }

    if (req) http_req_hold(req, on_client_disconnect, j);

    j->next = im->jobs;
    if (im->jobs) im->jobs->prev = j;
    im->jobs = j;

    j->work_id = work_submit(im->work, img_work_fn, img_work_done, j);
    if (j->work_id == 0) {
        if (req) http_req_set_on_close(req, NULL, NULL);
        job_unlink(j);
        job_unref(j);
        if (req) http_reply_empty(req, 502);
    }
}

/* ------------------------------------------------------------------ public API */

Images *images_new(Loop *loop, WorkPool *work, const ImagesOpts *opts)
{
    if (!loop || !work) return NULL;
    Images *im = calloc(1, sizeof *im);
    if (!im) return NULL;
    im->loop = loop;
    im->work = work;

    if (opts && opts->cache_dir && opts->cache_dir[0]) {
        snprintf(im->cache_dir, sizeof im->cache_dir, "%s", opts->cache_dir);
        im->cache_dir_explicit = 1;
    }

    int env_max = env_int("HOMEPLUS_REMOTE_IMAGES_MAX", IMAGES_DEFAULT_MAX_ENTRIES);
    if (env_max == 0) env_max = IMAGES_DEFAULT_MAX_ENTRIES;
    if (env_max < 1) env_max = 1;
    im->max_entries = (opts && opts->max_entries > 0) ? opts->max_entries : (size_t)env_max;
    im->max_image_bytes = (opts && opts->max_image_bytes > 0) ? opts->max_image_bytes : IMAGES_DEFAULT_MAX_BYTES;
    im->cache_max_bytes = (opts && opts->cache_max_bytes > 0) ? opts->cache_max_bytes : IMAGES_DEFAULT_CACHE_MAX;

    int env_to = env_int("HOMEPLUS_FETCH_TIMEOUT_MS", IMAGES_DEFAULT_TIMEOUT_MS);
    int env_dl = env_int("HOMEPLUS_FETCH_DEADLINE_MS", IMAGES_DEFAULT_DEADLINE_MS);
    im->timeout_ms = (opts && opts->timeout_ms > 0) ? opts->timeout_ms : (env_to > 0 ? env_to : IMAGES_DEFAULT_TIMEOUT_MS);
    im->deadline_ms = (opts && opts->deadline_ms > 0) ? opts->deadline_ms : (env_dl > 0 ? env_dl : IMAGES_DEFAULT_DEADLINE_MS);
    im->trim_delay_ms = (opts && opts->trim_delay_ms > 0) ? opts->trim_delay_ms : 10000;
    return im;
}

void images_free(Images *im)
{
    if (!im) return;
    im->stopping = 1;
    if (im->trim_timer) {
        loop_timer_cancel(im->loop, im->trim_timer);
        im->trim_timer = 0;
    }
    while (im->jobs) {
        ImgJob *j = im->jobs;
        WorkId wid = j->work_id;
        HttpReq *req = j->req;
        j->req = NULL;
        atomic_store(&j->client_gone, 1);
        job_unlink(j);
        if (req && http_req_is_open(req)) {
            http_reply_abort(req);
        }
        if (wid) work_cancel(im->work, wid);
    }
    LruEntry *e = im->lru_head;
    while (e) {
        LruEntry *next = e->next;
        lru_entry_free(e);
        e = next;
    }
    im->lru_head = im->lru_tail = NULL;
    im->lru_count = 0;
    free(im);
}

int images_register(Images *im, const char *url, const char *fallback_url,
                    char *out_path, size_t out_cap)
{
    if (out_path && out_cap > 0) out_path[0] = '\0';
    if (!im || !url || !url[0]) return 0;

    char key[17];
    images_key(url, fallback_url, key);

    LruEntry *existing = lru_find(im, key);
    if (existing) {
        lru_unlink(im, existing);
        lru_push_front(im, existing);
    } else {
        LruEntry *e = calloc(1, sizeof *e);
        if (!e) return -1;
        memcpy(e->key, key, 17);
        e->url = strdup(url);
        e->fallback = (fallback_url && fallback_url[0]) ? strdup(fallback_url) : NULL;
        if (!e->url || (fallback_url && fallback_url[0] && !e->fallback)) {
            lru_entry_free(e);
            return -1;
        }
        lru_push_front(im, e);
        im->lru_count++;

        while (im->lru_count > im->max_entries && im->lru_tail) {
            LruEntry *old = im->lru_tail;
            lru_unlink(im, old);
            lru_entry_free(old);
            im->lru_count--;
        }
    }

    if (out_path && out_cap > 0) {
        snprintf(out_path, out_cap, "/img/%s", key);
    }
    return 1;
}

char *images_register_dup(Images *im, const char *url, const char *fallback_url)
{
    char buf[32];
    int r = images_register(im, url, fallback_url, buf, sizeof buf);
    if (r < 0) return NULL;
    return strdup(r > 0 ? buf : "");
}

void images_serve(Images *im, HttpReq *req, const char *key)
{
    if (!req) return;
    LruEntry *e = im && !im->stopping && is_valid_key(key) ? lru_find(im, key) : NULL;
    if (!e) {
        http_reply_json_str(req, 404, "{\"returnValue\":false,\"errorText\":\"not found\"}");
        return;
    }
    /* Promote to MRU */
    lru_unlink(im, e);
    lru_push_front(im, e);

    if (e->never) {
        http_reply_empty(req, 502);
        return;
    }
    start_fetch_or_cached(im, req, e->key, e->url, e->fallback, monotonic_ms(), 0);
}

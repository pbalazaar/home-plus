/* Home+ native service: shared Jellyfin / Emby media-server foundation. See media_server.h. */
#include "media_server.h"
#include "service.h"
#include "util.h"

#include <arpa/inet.h>
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <netinet/in.h>
#include <poll.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <unistd.h>

#define TICKS_PER_MIN       600000000LL
#define CACHE_TTL_MS        (60 * 1000LL)
#define DISCOVER_DEFAULT_MS 2500
#define DISCOVER_PORT       7359
#define DISCOVER_ADDR       "255.255.255.255"
#define LOGOUT_TIMEOUT_MS   4000
#define MAX_RESUME_ROUTES   4
#define MAX_CONTINUE_ITEMS  16

static const char RESUME_QUERY[] =
    "limit=16&mediaTypes=Video&enableImageTypes=Primary,Backdrop,Thumb,Logo&imageTypeLimit=1&enableUserData=true";

typedef struct TrackedWork {
    WorkId wid;
    struct TrackedWork *next;
} TrackedWork;

struct MediaServer {
    int refs;
    int destroyed;

    Loop *loop;
    WorkPool *work;

    char id[32];
    char name[64];
    char api[64];
    char version[64];
    char resume_route_fmts[MAX_RESUME_ROUTES][128];
    int resume_route_count;

    void (*on_forgotten)(void *ctx);
    void *forgotten_ctx;
    MediaHooks hooks;

    /* 60s Continue Watching cache (loop thread only) */
    int64_t cache_at;
    cJSON *cache_items; /* cJSON array, or NULL if uncached */

    /* Active worker jobs (cancelled on media_server_free) */
    TrackedWork *works;

    /* Test seams */
    char discover_host[64];
    int discover_port;
    int discover_default_ms;
    MediaDiscoverMockFn discover_mock;
    void *discover_mock_ctx;
    MediaHttpMockFn http_mock;
    void *http_mock_ctx;
};

/* ------------------------------------------------------------------ refcount & helpers */

static void ms_ref(MediaServer *ms)
{
    if (ms) ms->refs++;
}

static void ms_unref(MediaServer *ms)
{
    if (!ms) return;
    ms->refs--;
    if (ms->refs > 0) return;
    if (ms->cache_items) cJSON_Delete(ms->cache_items);
    while (ms->works) {
        TrackedWork *w = ms->works;
        ms->works = w->next;
        free(w);
    }
    free(ms);
}

static void ms_track_work(MediaServer *ms, WorkId wid)
{
    if (!ms || wid == 0) return;
    TrackedWork *node = malloc(sizeof *node);
    if (!node) return;
    node->wid = wid;
    node->next = ms->works;
    ms->works = node;
}

static void ms_untrack_work(MediaServer *ms, WorkId wid)
{
    if (!ms || wid == 0) return;
    TrackedWork **pp = &ms->works;
    while (*pp) {
        if ((*pp)->wid == wid) {
            TrackedWork *hit = *pp;
            *pp = hit->next;
            free(hit);
            return;
        }
        pp = &(*pp)->next;
    }
}

static cJSON *ms_read_cfg(MediaServer *ms)
{
    cJSON *cfg = (ms && ms->hooks.read_config)
        ? ms->hooks.read_config(ms->hooks.ctx)
        : config_read();
    if (!cfg || !cJSON_IsObject(cfg)) {
        cJSON_Delete(cfg);
        return cJSON_CreateObject();
    }
    return cfg;
}

static int ms_write_cfg(MediaServer *ms, const cJSON *cfg)
{
    if (!cfg) return -1;
    if (ms && ms->hooks.write_config) return ms->hooks.write_config(cfg, ms->hooks.ctx);
    return config_write(cfg);
}

void media_server_log(MediaServer *ms, const char *fmt, ...)
{
    char buf[1024];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);

    if (ms && ms->hooks.log_fn) ms->hooks.log_fn(buf, ms->hooks.ctx);
    else log_msg("%s", buf);
}

static const char *json_str(const cJSON *obj, const char *key)
{
    if (!obj || !cJSON_IsObject(obj)) return "";
    const cJSON *it = cJSON_GetObjectItemCaseSensitive(obj, key);
    return (cJSON_IsString(it) && it->valuestring) ? it->valuestring : "";
}

static int64_t json_i64(const cJSON *obj, const char *key)
{
    if (!obj || !cJSON_IsObject(obj)) return 0;
    const cJSON *it = cJSON_GetObjectItemCaseSensitive(obj, key);
    return cJSON_IsNumber(it) ? (int64_t)it->valuedouble : 0;
}

static double json_num(const cJSON *obj, const char *key)
{
    if (!obj || !cJSON_IsObject(obj)) return 0.0;
    const cJSON *it = cJSON_GetObjectItemCaseSensitive(obj, key);
    return cJSON_IsNumber(it) ? it->valuedouble : 0.0;
}

static void strip_trailing_slashes(char *s)
{
    size_t len = strlen(s);
    while (len > 0 && s[len - 1] == '/') s[--len] = '\0';
}

/* ------------------------------------------------------------------ lifecycle */

MediaServer *media_server_new(const MediaServerOpts *opts)
{
    if (!opts || !opts->loop || !opts->work || !opts->id || !opts->id[0] || !opts->name || !opts->name[0]) {
        return NULL;
    }
    MediaServer *ms = calloc(1, sizeof *ms);
    if (!ms) return NULL;
    ms->refs = 1;
    ms->loop = opts->loop;
    ms->work = opts->work;
    snprintf(ms->id, sizeof ms->id, "%s", opts->id);
    snprintf(ms->name, sizeof ms->name, "%s", opts->name);
    snprintf(ms->api, sizeof ms->api, "%s", opts->api ? opts->api : "");
    ms->hooks = opts->hooks;
    const char *ver = (opts->hooks.version && opts->hooks.version[0]) ? opts->hooks.version : HOMEPLUS_VERSION;
    snprintf(ms->version, sizeof ms->version, "%s", ver);
    ms->on_forgotten = opts->on_forgotten;
    ms->forgotten_ctx = opts->forgotten_ctx;

    int n = opts->resume_route_count;
    if (n > MAX_RESUME_ROUTES) n = MAX_RESUME_ROUTES;
    for (int i = 0; i < n; i++) {
        snprintf(ms->resume_route_fmts[i], sizeof ms->resume_route_fmts[i], "%s",
                 opts->resume_route_fmts[i] ? opts->resume_route_fmts[i] : "");
    }
    ms->resume_route_count = n;

    snprintf(ms->discover_host, sizeof ms->discover_host, "%s", DISCOVER_ADDR);
    ms->discover_port = DISCOVER_PORT;
    ms->discover_default_ms = DISCOVER_DEFAULT_MS;
    return ms;
}

void media_server_free(MediaServer *ms)
{
    if (!ms || ms->destroyed) return;
    ms->destroyed = 1;
    for (TrackedWork *w = ms->works; w; w = w->next) {
        work_cancel(ms->work, w->wid);
    }
    ms_unref(ms);
}

Loop *media_server_loop(const MediaServer *ms) { return ms ? ms->loop : NULL; }
WorkPool *media_server_work(const MediaServer *ms) { return ms ? ms->work : NULL; }
int media_server_destroyed(const MediaServer *ms) { return !ms || ms->destroyed; }

char *media_uri_component(const char *s)
{
    if (!s) return strdup("");
    StrBuf sb;
    sb_init(&sb);
    static const char HEX[] = "0123456789ABCDEF";
    for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
        unsigned char c = *p;
        if (isalnum(c) || c == '-' || c == '_' || c == '.' || c == '!' ||
            c == '~' || c == '*' || c == '\'' || c == '(' || c == ')') {
            if (sb_putc(&sb, (char)c) < 0) { sb_free(&sb); return NULL; }
        } else {
            char enc[3] = { '%', HEX[c >> 4], HEX[c & 0xF] };
            if (sb_append(&sb, enc, 3) < 0) { sb_free(&sb); return NULL; }
        }
    }
    return sb_take(&sb);
}

void media_server_set_discover_target(MediaServer *ms, const char *host, int port, int default_ms)
{
    if (!ms) return;
    if (host && host[0]) snprintf(ms->discover_host, sizeof ms->discover_host, "%s", host);
    if (port > 0) ms->discover_port = port;
    if (default_ms > 0) ms->discover_default_ms = default_ms;
}

void media_server_set_discover_mock(MediaServer *ms, MediaDiscoverMockFn fn, void *ctx)
{
    if (!ms) return;
    ms->discover_mock = fn;
    ms->discover_mock_ctx = ctx;
}

void media_server_set_http_mock(MediaServer *ms, MediaHttpMockFn fn, void *ctx)
{
    if (!ms) return;
    ms->http_mock = fn;
    ms->http_mock_ctx = ctx;
}

/* ------------------------------------------------------------------ account / auth / status */

int media_server_account(MediaServer *ms, MediaAccount *out)
{
    if (out) memset(out, 0, sizeof *out);
    if (!ms || !out) return 0;

    cJSON *cfg = ms_read_cfg(ms);
    const cJSON *a = cJSON_GetObjectItemCaseSensitive(cfg, ms->id);
    if (cJSON_IsObject(a)) {
        out->valid = 1;
        snprintf(out->url, sizeof out->url, "%s", json_str(a, "url"));
        snprintf(out->name, sizeof out->name, "%s", json_str(a, "name"));
        snprintf(out->user_id, sizeof out->user_id, "%s", json_str(a, "userId"));
        snprintf(out->user, sizeof out->user, "%s", json_str(a, "user"));
        snprintf(out->token, sizeof out->token, "%s", json_str(a, "token"));
    }
    cJSON_Delete(cfg);
    return out->valid;
}

const char *media_server_device_id(MediaServer *ms, char *buf, size_t cap)
{
    if (!buf || cap == 0) return "";
    buf[0] = '\0';
    if (!ms) return buf;

    char key[64];
    snprintf(key, sizeof key, "%sDevice", ms->id);
    cJSON *cfg = ms_read_cfg(ms);
    const cJSON *cur = cJSON_GetObjectItemCaseSensitive(cfg, key);
    if (cJSON_IsString(cur) && cur->valuestring && cur->valuestring[0]) {
        snprintf(buf, cap, "%s", cur->valuestring);
        cJSON_Delete(cfg);
        return buf;
    }

    char hex[17];
    if (random_hex(hex, 8) != 0) {
        snprintf(hex, sizeof hex, "0000000000000000");
    }
    cJSON_DeleteItemFromObjectCaseSensitive(cfg, key);
    cJSON_AddStringToObject(cfg, key, hex);
    (void)ms_write_cfg(ms, cfg);
    cJSON_Delete(cfg);
    snprintf(buf, cap, "%s", hex);
    return buf;
}

int media_server_auth_header(MediaServer *ms, const char *token, char *buf, size_t cap)
{
    if (!ms || !buf || cap == 0) return -1;
    char dev[64];
    media_server_device_id(ms, dev, sizeof dev);
    int n;
    if (token && token[0]) {
        n = snprintf(buf, cap,
                     "MediaBrowser Client=\"Home+\", Device=\"LG TV\", DeviceId=\"%s\", Version=\"%s\", Token=\"%s\"",
                     dev, ms->version, token);
    } else {
        n = snprintf(buf, cap,
                     "MediaBrowser Client=\"Home+\", Device=\"LG TV\", DeviceId=\"%s\", Version=\"%s\"",
                     dev, ms->version);
    }
    return (n < 0 || (size_t)n >= cap) ? -1 : 0;
}

cJSON *media_server_status(MediaServer *ms)
{
    cJSON *st = cJSON_CreateObject();
    if (!st) return NULL;
    if (!ms) return st;

    MediaAccount a;
    int has = media_server_account(ms, &a);
    char srv_key[64];
    snprintf(srv_key, sizeof srv_key, "%sServer", ms->id);
    cJSON *cfg = ms_read_cfg(ms);
    const char *srv_url = json_str(cfg, srv_key);

    cJSON_AddBoolToObject(st, "connected", has && a.token[0] != '\0');
    cJSON_AddStringToObject(st, "server", has ? a.name : "");
    cJSON_AddStringToObject(st, "user", has ? a.user : "");
    cJSON_AddStringToObject(st, "serverUrl", srv_url);
    cJSON_Delete(cfg);
    return st;
}

/* ------------------------------------------------------------------ URL validation */

int media_server_on_network(const char *address)
{
    if (!address || !address[0]) return 0;
    ParsedUrl u;
    if (url_parse(address, &u) != 0) return 0;
    if (strcmp(u.scheme, "http") != 0 && strcmp(u.scheme, "https") != 0) return 0;
    return !on_this_tv(u.host);
}

int media_server_address(const char *typed, char *out, size_t cap, LangProblem **err_out)
{
    if (err_out) *err_out = NULL;
    if (out && cap > 0) out[0] = '\0';

    const char *s = typed ? typed : "";
    while (*s && isspace((unsigned char)*s)) s++;
    size_t len = strlen(s);
    while (len > 0 && isspace((unsigned char)s[len - 1])) len--;

    char u[1024];
    if (len >= sizeof u) {
        if (err_out) *err_out = problem_raw(tn("That doesn’t look like a valid server URL"));
        return -1;
    }
    memcpy(u, s, len);
    u[len] = '\0';

    /* Case-insensitively lowercase leading http:// or https:// */
    if (len >= 7 && strncasecmp(u, "http://", 7) == 0) {
        memcpy(u, "http://", 7);
    } else if (len >= 8 && strncasecmp(u, "https://", 8) == 0) {
        memcpy(u, "https://", 8);
    } else if (len > 0) {
        if (err_out) *err_out = problem_raw(tn("The server URL must start with http:// or https://"));
        return -1;
    }

    ParsedUrl parsed;
    if (len == 0 || url_parse(u, &parsed) != 0 || !parsed.host[0]) {
        if (err_out) *err_out = problem_raw(tn("That doesn’t look like a valid server URL"));
        return -1;
    }

    strip_trailing_slashes(u);
    if (out && cap > 0) {
        int n = snprintf(out, cap, "%s", u);
        if (n < 0 || (size_t)n >= cap) {
            if (err_out) *err_out = problem_raw(tn("That doesn’t look like a valid server URL"));
            return -1;
        }
    }
    return 0;
}

int media_server_set_server(MediaServer *ms, const char *url, LangProblem **err_out)
{
    if (err_out) *err_out = NULL;
    if (!ms) return -1;

    const char *s = url ? url : "";
    while (*s && isspace((unsigned char)*s)) s++;

    char key[64];
    snprintf(key, sizeof key, "%sServer", ms->id);

    if (*s) {
        char norm[1024];
        if (media_server_address(url, norm, sizeof norm, err_out) != 0) return -1;
        cJSON *cfg = ms_read_cfg(ms);
        cJSON_DeleteItemFromObjectCaseSensitive(cfg, key);
        cJSON_AddStringToObject(cfg, key, norm);
        (void)ms_write_cfg(ms, cfg);
        cJSON_Delete(cfg);
    } else {
        cJSON *cfg = ms_read_cfg(ms);
        cJSON_DeleteItemFromObjectCaseSensitive(cfg, key);
        (void)ms_write_cfg(ms, cfg);
        cJSON_Delete(cfg);
    }
    return 0;
}

/* ------------------------------------------------------------------ persistence */

void media_server_remember(MediaServer *ms, const MediaAccount *acct)
{
    if (!ms || !acct) return;
    cJSON *cfg = ms_read_cfg(ms);
    cJSON *obj = cJSON_CreateObject();
    if (!obj) {
        cJSON_Delete(cfg);
        return;
    }
    cJSON_AddStringToObject(obj, "url", acct->url);
    cJSON_AddStringToObject(obj, "name", acct->name);
    cJSON_AddStringToObject(obj, "userId", acct->user_id);
    cJSON_AddStringToObject(obj, "user", acct->user);
    cJSON_AddStringToObject(obj, "token", acct->token);

    cJSON_DeleteItemFromObjectCaseSensitive(cfg, ms->id);
    cJSON_AddItemToObject(cfg, ms->id, obj);
    (void)ms_write_cfg(ms, cfg);
    cJSON_Delete(cfg);

    if (ms->cache_items) {
        cJSON_Delete(ms->cache_items);
        ms->cache_items = NULL;
    }
    ms->cache_at = 0;
    media_server_log(ms, "%s: connected to %s as %s", ms->id, acct->name, acct->user);
}

void media_server_forget(MediaServer *ms)
{
    if (!ms) return;
    cJSON *cfg = ms_read_cfg(ms);
    cJSON_DeleteItemFromObjectCaseSensitive(cfg, ms->id);
    (void)ms_write_cfg(ms, cfg);
    cJSON_Delete(cfg);

    if (ms->cache_items) {
        cJSON_Delete(ms->cache_items);
        ms->cache_items = NULL;
    }
    ms->cache_at = 0;
    if (ms->on_forgotten) ms->on_forgotten(ms->forgotten_ctx);
}

/* ------------------------------------------------------------------ UDP discovery */

typedef struct {
    MediaDiscovered *items;
    int count;
    int cap;
    char default_name[64];
} DiscoverList;

static void discover_list_add_msg(const char *msg, size_t len, void *feed_ctx)
{
    DiscoverList *dl = feed_ctx;
    if (!dl || !msg || len == 0) return;

    cJSON *s = cJSON_ParseWithLength(msg, len);
    if (!s || !cJSON_IsObject(s)) {
        cJSON_Delete(s);
        return;
    }
    const char *addr = json_str(s, "Address");
    if (!addr[0] || !media_server_on_network(addr)) {
        cJSON_Delete(s);
        return;
    }

    char key[256] = "";
    const cJSON *id_it = cJSON_GetObjectItemCaseSensitive(s, "Id");
    if (cJSON_IsString(id_it) && id_it->valuestring && id_it->valuestring[0]) {
        snprintf(key, sizeof key, "%s", id_it->valuestring);
    } else if (cJSON_IsNumber(id_it)) {
        snprintf(key, sizeof key, "%lld", (long long)id_it->valuedouble);
    } else {
        snprintf(key, sizeof key, "%s", addr);
    }

    char clean_url[1024];
    snprintf(clean_url, sizeof clean_url, "%s", addr);
    strip_trailing_slashes(clean_url);

    const char *sname = json_str(s, "Name");
    char use_name[256];
    snprintf(use_name, sizeof use_name, "%s", sname[0] ? sname : dl->default_name);
    cJSON_Delete(s);

    /* Map.set(key, val): update in place if key already seen, else append */
    for (int i = 0; i < dl->count; i++) {
        if (strcmp(dl->items[i].id, key) == 0) {
            snprintf(dl->items[i].url, sizeof dl->items[i].url, "%s", clean_url);
            snprintf(dl->items[i].name, sizeof dl->items[i].name, "%s", use_name);
            return;
        }
    }
    if (dl->count >= dl->cap) {
        int ncap = dl->cap ? dl->cap * 2 : 8;
        MediaDiscovered *ni = realloc(dl->items, (size_t)ncap * sizeof *ni);
        if (!ni) return;
        dl->items = ni;
        dl->cap = ncap;
    }
    MediaDiscovered *d = &dl->items[dl->count++];
    memset(d, 0, sizeof *d);
    snprintf(d->id, sizeof d->id, "%s", key);
    snprintf(d->url, sizeof d->url, "%s", clean_url);
    snprintf(d->name, sizeof d->name, "%s", use_name);
}

typedef struct {
    MediaServer *ms;
    WorkId wid;
    char payload[128];
    char dest_host[64];
    int dest_port;
    int window_ms;
    char err_msg[128];
    DiscoverList found;
    MediaDiscoverCb cb;
    void *user_ctx;
} DiscoverJob;

static void discover_job_free(DiscoverJob *j)
{
    if (!j) return;
    free(j->found.items);
    ms_unref(j->ms);
    free(j);
}

static void discover_work(WorkTask *task, void *arg)
{
    DiscoverJob *j = arg;
    int fd = socket(AF_INET, SOCK_DGRAM, 0);
    if (fd < 0) {
        snprintf(j->err_msg, sizeof j->err_msg, "%s", strerror(errno));
        return;
    }
    (void)fcntl(fd, F_SETFD, FD_CLOEXEC);

    struct sockaddr_in local;
    memset(&local, 0, sizeof local);
    local.sin_family = AF_INET;
    local.sin_addr.s_addr = htonl(INADDR_ANY);
    local.sin_port = 0;
    if (bind(fd, (struct sockaddr *)&local, sizeof local) < 0) {
        snprintf(j->err_msg, sizeof j->err_msg, "%s", strerror(errno));
        close(fd);
        return;
    }

    int yes = 1;
    if (setsockopt(fd, SOL_SOCKET, SO_BROADCAST, &yes, sizeof yes) < 0) {
        snprintf(j->err_msg, sizeof j->err_msg, "%s", strerror(errno));
        close(fd);
        return;
    }

    struct sockaddr_in dst;
    memset(&dst, 0, sizeof dst);
    dst.sin_family = AF_INET;
    dst.sin_port = htons((uint16_t)j->dest_port);
    if (inet_pton(AF_INET, j->dest_host, &dst.sin_addr) != 1) {
        snprintf(j->err_msg, sizeof j->err_msg, "invalid broadcast address");
        close(fd);
        return;
    }

    work_set_fd(task, fd);
    ssize_t sent = sendto(fd, j->payload, strlen(j->payload), 0,
                          (struct sockaddr *)&dst, sizeof dst);
    if (sent < 0) {
        snprintf(j->err_msg, sizeof j->err_msg, "%s", strerror(errno));
        work_set_fd(task, -1);
        close(fd);
        return;
    }

    int64_t deadline = monotonic_ms() + j->window_ms;
    for (;;) {
        if (work_is_cancelled(task)) break;
        int64_t rem = deadline - monotonic_ms();
        if (rem <= 0) break;
        int wait_ms = rem > 200 ? 200 : (int)rem;
        struct pollfd pfd;
        pfd.fd = fd;
        pfd.events = POLLIN;
        pfd.revents = 0;
        int pr = poll(&pfd, 1, wait_ms);
        if (pr < 0) {
            if (errno == EINTR) continue;
            snprintf(j->err_msg, sizeof j->err_msg, "%s", strerror(errno));
            break;
        }
        if (pr == 0) continue;
        if (pfd.revents & (POLLERR | POLLHUP | POLLNVAL)) break;
        if (pfd.revents & POLLIN) {
            char buf[4096];
            ssize_t n = recvfrom(fd, buf, sizeof buf - 1, 0, NULL, NULL);
            if (n < 0) {
                if (errno == EINTR) continue;
                break;
            }
            if (n == 0) continue;
            buf[n] = '\0';
            discover_list_add_msg(buf, (size_t)n, &j->found);
        }
    }

    work_set_fd(task, -1);
    close(fd);
}

static void discover_done_common(Loop *loop, DiscoverJob *j, int cancelled)
{
    ms_untrack_work(j->ms, j->wid);
    if (!j->ms->destroyed && j->err_msg[0]) {
        media_server_log(j->ms, "%s: discovery failed %s", j->ms->id, j->err_msg);
    }
    if (j->cb) {
        if (cancelled || j->ms->destroyed) {
            j->cb(loop, NULL, 0, j->user_ctx);
        } else {
            j->cb(loop, j->found.items, j->found.count, j->user_ctx);
        }
    }
    discover_job_free(j);
}

static void discover_work_done(Loop *loop, void *arg, int cancelled)
{
    discover_done_common(loop, arg, cancelled);
}

static void discover_mock_async(Loop *loop, void *arg)
{
    DiscoverJob *j = arg;
    if (!j->ms->destroyed && j->ms->discover_mock) {
        j->ms->discover_mock(j->payload, j->dest_port, j->dest_host,
                             discover_list_add_msg, &j->found,
                             j->ms->discover_mock_ctx);
    }
    discover_done_common(loop, j, 0);
}

int media_server_discover(MediaServer *ms, int window_ms, MediaDiscoverCb cb, void *ctx)
{
    if (!ms || ms->destroyed || !cb) return -1;
    DiscoverJob *j = calloc(1, sizeof *j);
    if (!j) return -1;
    j->ms = ms;
    ms_ref(ms);
    snprintf(j->payload, sizeof j->payload, "who is %sServer?", ms->name);
    snprintf(j->dest_host, sizeof j->dest_host, "%s", ms->discover_host);
    j->dest_port = ms->discover_port;
    j->window_ms = window_ms > 0 ? window_ms : ms->discover_default_ms;
    snprintf(j->found.default_name, sizeof j->found.default_name, "%s", ms->name);
    j->cb = cb;
    j->user_ctx = ctx;

    if (ms->discover_mock) {
        if (loop_post(ms->loop, discover_mock_async, j) < 0) {
            discover_job_free(j);
            return -1;
        }
        return 0;
    }

    j->wid = work_submit(ms->work, discover_work, discover_work_done, j);
    if (j->wid == 0) {
        discover_job_free(j);
        return -1;
    }
    ms_track_work(ms, j->wid);
    return 0;
}

/* ------------------------------------------------------------------ raw & authenticated HTTP JSON */

typedef struct {
    MediaServer *ms;
    WorkId wid;
    HttpJsonCb cb;
    void *user_ctx;
    /* For mock seam only */
    char *method;
    char *url;
    HttpClientHeader *headers;
    char **hdr_names;
    char **hdr_vals;
    size_t nheaders;
    void *body;
    size_t body_len;
    int timeout_ms;
} RawHttpWrap;

static void raw_http_wrap_free(RawHttpWrap *w)
{
    if (!w) return;
    free(w->method);
    free(w->url);
    for (size_t i = 0; i < w->nheaders; i++) {
        free(w->hdr_names[i]);
        free(w->hdr_vals[i]);
    }
    free(w->hdr_names);
    free(w->hdr_vals);
    free(w->headers);
    if (w->body && w->body_len > 0) {
        volatile unsigned char *p = w->body;
        for (size_t i = 0; i < w->body_len; i++) p[i] = 0;
    }
    free(w->body);
    ms_unref(w->ms);
    free(w);
}

static void on_raw_http_done(Loop *loop, HttpJsonResp *resp, void *ctx)
{
    RawHttpWrap *w = ctx;
    ms_untrack_work(w->ms, w->wid);
    if (w->cb) {
        if (w->ms->destroyed) {
            HttpJsonResp cancelled_resp;
            memset(&cancelled_resp, 0, sizeof cancelled_resp);
            cancelled_resp.err = HTTP_ERR_CANCELLED;
            snprintf(cancelled_resp.error, sizeof cancelled_resp.error, "request cancelled");
            w->cb(loop, &cancelled_resp, w->user_ctx);
        } else {
            w->cb(loop, resp, w->user_ctx);
        }
    }
    raw_http_wrap_free(w);
}

static void on_raw_http_mock(Loop *loop, void *ctx)
{
    RawHttpWrap *w = ctx;
    if (w->cb) {
        HttpJsonResp resp;
        memset(&resp, 0, sizeof resp);
        if (w->ms->destroyed || !w->ms->http_mock) {
            resp.err = HTTP_ERR_CANCELLED;
            snprintf(resp.error, sizeof resp.error, "request cancelled");
            w->cb(loop, &resp, w->user_ctx);
        } else {
            w->ms->http_mock(w->method, w->url, w->headers, w->nheaders,
                             w->body, w->body_len, w->timeout_ms,
                             &resp, w->ms->http_mock_ctx);
            w->cb(loop, &resp, w->user_ctx);
            http_json_resp_free(&resp);
        }
    }
    raw_http_wrap_free(w);
}

WorkId media_server_request_json(MediaServer *ms, const char *method, const char *url,
                                 const HttpClientHeader *headers, size_t nheaders,
                                 const void *body, size_t body_len,
                                 int timeout_ms, HttpJsonCb cb, void *ctx)
{
    if (!ms || ms->destroyed || !url || !cb) return 0;

    RawHttpWrap *w = calloc(1, sizeof *w);
    if (!w) return 0;
    w->ms = ms;
    ms_ref(ms);
    w->cb = cb;
    w->user_ctx = ctx;

    if (ms->http_mock) {
        w->method = strdup((method && method[0]) ? method : "GET");
        w->url = strdup(url);
        w->timeout_ms = timeout_ms > 0 ? timeout_ms : 10000;
        if (!w->method || !w->url) {
            raw_http_wrap_free(w);
            return 0;
        }
        if (body && body_len > 0) {
            w->body = malloc(body_len);
            if (!w->body) { raw_http_wrap_free(w); return 0; }
            memcpy(w->body, body, body_len);
            w->body_len = body_len;
        }
        if (nheaders > 0 && headers) {
            w->headers = calloc(nheaders, sizeof *w->headers);
            w->hdr_names = calloc(nheaders, sizeof *w->hdr_names);
            w->hdr_vals = calloc(nheaders, sizeof *w->hdr_vals);
            if (!w->headers || !w->hdr_names || !w->hdr_vals) {
                raw_http_wrap_free(w);
                return 0;
            }
            w->nheaders = nheaders;
            for (size_t i = 0; i < nheaders; i++) {
                w->hdr_names[i] = strdup(headers[i].name ? headers[i].name : "");
                w->hdr_vals[i] = strdup(headers[i].value ? headers[i].value : "");
                if (!w->hdr_names[i] || !w->hdr_vals[i]) {
                    raw_http_wrap_free(w);
                    return 0;
                }
                w->headers[i].name = w->hdr_names[i];
                w->headers[i].value = w->hdr_vals[i];
            }
        }
        if (loop_post(ms->loop, on_raw_http_mock, w) < 0) {
            raw_http_wrap_free(w);
            return 0;
        }
        return 1; /* non-zero sentinel for mock */
    }

    w->wid = http_request_json_async(ms->work, ms->loop, method, url,
                                     headers, nheaders, body, body_len,
                                     timeout_ms, on_raw_http_done, w);
    if (w->wid == 0) {
        raw_http_wrap_free(w);
        return 0;
    }
    ms_track_work(ms, w->wid);
    return w->wid;
}

typedef struct {
    MediaServer *ms;
    MediaAccount acct; /* the sign-in the request was made with */
    MediaCallCb cb;
    void *user_ctx;
} CallWrap;

/* Is a, an account read before something was awaited, still the one signed in? (not after a sign-out, or
 * another sign-in) */
static int still_current(MediaServer *ms, const MediaAccount *a)
{
    MediaAccount now;
    return media_server_account(ms, &now) && strcmp(now.token, a->token) == 0 && strcmp(now.url, a->url) == 0;
}

static void on_call_done(Loop *loop, HttpJsonResp *resp, void *ctx)
{
    CallWrap *cw = ctx;
    MediaServer *ms = cw->ms;
    int signed_out = 0;
    if (!ms->destroyed && resp->err == HTTP_OK && resp->status == 401) {
        if (still_current(ms, &cw->acct)) { /* (the token of a sign-in that's over: the one there is now stays) */
            media_server_log(ms, "%s: token rejected; sign in again", ms->id);
            media_server_forget(ms);
        }
        signed_out = 1;
    }
    if (cw->cb) {
        cw->cb(loop, resp, signed_out, cw->user_ctx);
    }
    ms_unref(ms);
    free(cw);
}

WorkId media_server_call(MediaServer *ms, const char *method,
                         const MediaAccount *acct, const char *path,
                         int timeout_ms, MediaCallCb cb, void *ctx)
{
    if (!ms || ms->destroyed || !acct || !path || !cb) return 0;

    char url[2048];
    int un = snprintf(url, sizeof url, "%s%s%s", acct->url, ms->api, path);
    if (un < 0 || (size_t)un >= sizeof url) return 0;

    char auth_val[MEDIA_TOKEN_MAX + 512];
    if (media_server_auth_header(ms, acct->token, auth_val, sizeof auth_val) != 0) return 0;

    HttpClientHeader hdrs[2] = {
        { "Authorization", auth_val },
        { "X-Emby-Authorization", auth_val }
    };

    CallWrap *cw = calloc(1, sizeof *cw);
    if (!cw) return 0;
    cw->ms = ms;
    ms_ref(ms);
    cw->acct = *acct;
    cw->cb = cb;
    cw->user_ctx = ctx;

    WorkId wid = media_server_request_json(ms, method, url, hdrs, 2, NULL, 0,
                                           timeout_ms, on_call_done, cw);
    if (wid == 0) {
        ms_unref(ms);
        free(cw);
        return 0;
    }
    return wid;
}

WorkId media_server_get(MediaServer *ms, const MediaAccount *acct,
                        const char *path, MediaCallCb cb, void *ctx)
{
    return media_server_call(ms, "GET", acct, path, 0, cb, ctx);
}

/* ------------------------------------------------------------------ signOut */

typedef struct {
    MediaServer *ms;
    MediaSignOutCb cb;
    void *user_ctx;
} SignOutCtx;

static void on_sign_out_http(Loop *loop, HttpJsonResp *resp, void *ctx)
{
    (void)resp;
    SignOutCtx *sc = ctx;
    if (!sc->ms->destroyed) {
        media_server_forget(sc->ms);
    }
    if (sc->cb) sc->cb(loop, sc->user_ctx);
    ms_unref(sc->ms);
    free(sc);
}

static void on_sign_out_immediate(Loop *loop, void *ctx)
{
    SignOutCtx *sc = ctx;
    if (sc->cb) sc->cb(loop, sc->user_ctx);
    ms_unref(sc->ms);
    free(sc);
}

int media_server_sign_out(MediaServer *ms, MediaSignOutCb cb, void *ctx)
{
    if (!ms || ms->destroyed) return -1;
    SignOutCtx *sc = calloc(1, sizeof *sc);
    if (!sc) return -1;
    sc->ms = ms;
    ms_ref(ms);
    sc->cb = cb;
    sc->user_ctx = ctx;

    MediaAccount a;
    if (media_server_account(ms, &a) && a.token[0]) {
        char url[2048];
        char auth_val[MEDIA_TOKEN_MAX + 512];
        int un = snprintf(url, sizeof url, "%s%s/Sessions/Logout", a.url, ms->api);
        if (un > 0 && (size_t)un < sizeof url &&
            media_server_auth_header(ms, a.token, auth_val, sizeof auth_val) == 0) {
            HttpClientHeader hdrs[2] = {
                { "Authorization", auth_val },
                { "X-Emby-Authorization", auth_val }
            };
            if (media_server_request_json(ms, "POST", url, hdrs, 2, NULL, 0,
                                          LOGOUT_TIMEOUT_MS, on_sign_out_http, sc) != 0) {
                return 0;
            }
        }
    }
    /* With nothing to tell the server, it's forgotten at once: a code's answer that's already waiting
     * can't sign in after this. */
    media_server_forget(ms);
    if (loop_post(ms->loop, on_sign_out_immediate, sc) < 0) {
        ms_unref(ms);
        free(sc);
        return -1;
    }
    return 0;
}

/* ------------------------------------------------------------------ toItem */

static void build_img_url(const MediaServer *ms, const MediaAccount *acct,
                          const char *item_id, const char *type, int max_w,
                          const char *tag, char *out, size_t cap)
{
    if (!item_id || !item_id[0]) {
        out[0] = '\0';
        return;
    }
    if (tag && tag[0]) {
        snprintf(out, cap, "%s%s/Items/%s/Images/%s?maxWidth=%d&quality=85&tag=%s&api_key=%s",
                 acct->url, ms->api, item_id, type, max_w, tag, acct->token);
    } else {
        snprintf(out, cap, "%s%s/Items/%s/Images/%s?maxWidth=%d&quality=85&api_key=%s",
                 acct->url, ms->api, item_id, type, max_w, acct->token);
    }
}

static const char *first_array_str(const cJSON *obj, const char *key)
{
    if (!obj || !cJSON_IsObject(obj)) return NULL;
    const cJSON *arr = cJSON_GetObjectItemCaseSensitive(obj, key);
    if (!cJSON_IsArray(arr) || cJSON_GetArraySize(arr) <= 0) return NULL;
    const cJSON *el = cJSON_GetArrayItem(arr, 0);
    return (cJSON_IsString(el) && el->valuestring) ? el->valuestring : NULL;
}

cJSON *media_server_to_item(const MediaServer *ms, const MediaAccount *acct,
                            const cJSON *it)
{
    if (!ms || !acct || !it || !cJSON_IsObject(it)) return NULL;

    const char *id = json_str(it, "Id");
    const char *type_s = json_str(it, "Type");
    int ep = (strcmp(type_s, "Episode") == 0);
    const cJSON *ud = cJSON_GetObjectItemCaseSensitive(it, "UserData");
    const cJSON *tags = cJSON_GetObjectItemCaseSensitive(it, "ImageTags");

    int64_t run = json_i64(it, "RunTimeTicks");
    int64_t pos = json_i64(ud, "PlaybackPositionTicks");

    const char *tag_primary = json_str(tags, "Primary");
    const char *tag_thumb = json_str(tags, "Thumb");
    const char *tag_logo = json_str(tags, "Logo");

    const char *bd0 = first_array_str(it, "BackdropImageTags");
    const char *pbd_id = json_str(it, "ParentBackdropItemId");
    const char *pbd0 = first_array_str(it, "ParentBackdropImageTags");
    const char *pth_id = json_str(it, "ParentThumbItemId");
    const char *pth_tag = json_str(it, "ParentThumbImageTag");
    const char *plg_id = json_str(it, "ParentLogoItemId");
    const char *plg_tag = json_str(it, "ParentLogoImageTag");

    char background[2048] = "";
    if (bd0) {
        build_img_url(ms, acct, id, "Backdrop", 1920, bd0, background, sizeof background);
    } else if (pbd_id[0]) {
        build_img_url(ms, acct, pbd_id, "Backdrop", 1920, pbd0, background, sizeof background);
    } else if (ep && tag_primary[0]) {
        build_img_url(ms, acct, id, "Primary", 1920, tag_primary, background, sizeof background);
    } else if (tag_thumb[0]) {
        build_img_url(ms, acct, id, "Thumb", 1920, tag_thumb, background, sizeof background);
    } else if (pth_id[0]) {
        build_img_url(ms, acct, pth_id, "Thumb", 1920, pth_tag, background, sizeof background);
    }

    char thumbnail[2048] = "";
    if (ep && tag_primary[0]) {
        build_img_url(ms, acct, id, "Primary", 480, tag_primary, thumbnail, sizeof thumbnail);
    } else if (tag_thumb[0]) {
        build_img_url(ms, acct, id, "Thumb", 480, tag_thumb, thumbnail, sizeof thumbnail);
    } else if (pth_id[0]) {
        build_img_url(ms, acct, pth_id, "Thumb", 480, pth_tag, thumbnail, sizeof thumbnail);
    } else if (background[0]) {
        const char *pos_w = strstr(background, "maxWidth=1920");
        if (pos_w) {
            size_t pref = (size_t)(pos_w - background);
            snprintf(thumbnail, sizeof thumbnail, "%.*smaxWidth=480%s",
                     (int)pref, background, pos_w + 13);
        } else {
            snprintf(thumbnail, sizeof thumbnail, "%s", background);
        }
    }

    char logo[2048] = "";
    if (tag_logo[0]) {
        build_img_url(ms, acct, id, "Logo", 500, tag_logo, logo, sizeof logo);
    } else if (plg_id[0]) {
        build_img_url(ms, acct, plg_id, "Logo", 500, plg_tag, logo, sizeof logo);
    }

    const char *series_name = json_str(it, "SeriesName");
    const char *item_name = json_str(it, "Name");
    const char *name = (ep && series_name[0]) ? series_name : item_name;

    double progress = 0.0;
    if (run != 0) {
        progress = (double)pos / (double)run;
        if (progress < 0.0) progress = 0.0;
        if (progress > 1.0) progress = 1.0;
    } else {
        progress = json_num(ud, "PlayedPercentage") / 100.0;
    }

    int remaining_min = 0;
    if (run != 0) {
        double mins = (double)(run - pos) / (double)TICKS_PER_MIN;
        int rounded = (int)floor(mins + 0.5);
        remaining_min = rounded > 1 ? rounded : 1;
    }

    cJSON *out = cJSON_CreateObject();
    if (!out) return NULL;
    cJSON_AddStringToObject(out, "id", id);
    cJSON_AddStringToObject(out, "source", ms->id);
    cJSON_AddStringToObject(out, "type", ep ? "series" : "movie");
    cJSON_AddStringToObject(out, "name", name);
    cJSON_AddStringToObject(out, "background", background);
    cJSON_AddStringToObject(out, "thumbnail", thumbnail);
    cJSON_AddStringToObject(out, "logo", logo);
    cJSON_AddStringToObject(out, "poster", "");
    cJSON_AddNumberToObject(out, "season", ep ? (double)json_i64(it, "ParentIndexNumber") : 0);
    cJSON_AddNumberToObject(out, "episode", ep ? (double)json_i64(it, "IndexNumber") : 0);
    cJSON_AddNumberToObject(out, "positionTicks", (double)pos);
    cJSON_AddNumberToObject(out, "progress", progress);
    cJSON_AddNumberToObject(out, "remainingMin", remaining_min);
    cJSON_AddStringToObject(out, "lastWatched", json_str(ud, "LastPlayedDate"));
    cJSON_AddStringToObject(out, "deepLink", "");
    return out;
}

/* ------------------------------------------------------------------ items & known */

typedef struct {
    MediaServer *ms;
    MediaAccount acct;
    int route_idx;
    cJSON *resume_items; /* array of mapped items from resume */
    MediaItemsCb cb;
    void *user_ctx;
    /* For immediate cached / empty delivery */
    cJSON *immediate_items;
    char immediate_err[256];
} ItemsFetchCtx;

static void items_ctx_free(ItemsFetchCtx *fc)
{
    if (!fc) return;
    if (fc->resume_items) cJSON_Delete(fc->resume_items);
    if (fc->immediate_items) cJSON_Delete(fc->immediate_items);
    ms_unref(fc->ms);
    free(fc);
}

static void items_fail_or_keep(Loop *loop, ItemsFetchCtx *fc, const char *err_msg)
{
    MediaServer *ms = fc->ms;
    if (ms->cache_items) {
        media_server_log(ms, "%s: refresh failed, keeping the last list: %s", ms->id, err_msg);
        ms->cache_at = clock_now_ms();
        cJSON *clone = cJSON_Duplicate(ms->cache_items, 1);
        if (fc->cb) fc->cb(loop, clone, NULL, fc->user_ctx);
        else cJSON_Delete(clone);
    } else {
        if (fc->cb) fc->cb(loop, NULL, err_msg, fc->user_ctx);
    }
    items_ctx_free(fc);
}

static int json_list_has_id(const cJSON *arr, const char *id)
{
    if (!arr || !id) return 0;
    const cJSON *el = NULL;
    cJSON_ArrayForEach(el, arr) {
        if (strcmp(json_str(el, "id"), id) == 0) return 1;
    }
    return 0;
}

static void on_nextup_resp(Loop *loop, const HttpJsonResp *resp, int signed_out, void *ctx)
{
    ItemsFetchCtx *fc = ctx;
    MediaServer *ms = fc->ms;
    if (ms->destroyed) {
        if (fc->cb) fc->cb(loop, NULL, "cancelled", fc->user_ctx);
        items_ctx_free(fc);
        return;
    }

    if (resp->err != HTTP_OK) {
        items_fail_or_keep(loop, fc, resp->error[0] ? resp->error : "NextUp request failed");
        return;
    }
    if (signed_out) {
        cJSON *empty = cJSON_CreateArray();
        if (fc->cb) fc->cb(loop, empty, NULL, fc->user_ctx);
        else cJSON_Delete(empty);
        items_ctx_free(fc);
        return;
    }

    cJSON *list = fc->resume_items;
    fc->resume_items = NULL;
    if (!list) list = cJSON_CreateArray();

    /* Track IDs already present in resume list (matching JS: seen built from resume list) */
    cJSON *resume_ids = cJSON_Duplicate(list, 1);
    if (resp->status == 200 && resp->json && cJSON_IsObject(resp->json)) {
        const cJSON *next_arr = cJSON_GetObjectItemCaseSensitive(resp->json, "Items");
        if (cJSON_IsArray(next_arr)) {
            const cJSON *it = NULL;
            cJSON_ArrayForEach(it, next_arr) {
                if (cJSON_GetArraySize(list) >= MAX_CONTINUE_ITEMS) break;
                const char *id = json_str(it, "Id");
                if (!json_list_has_id(resume_ids, id)) {
                    cJSON *mapped = media_server_to_item(ms, &fc->acct, it);
                    if (mapped) cJSON_AddItemToArray(list, mapped);
                }
            }
        }
    }
    cJSON_Delete(resume_ids);

    /* Cap at 16 items */
    while (cJSON_GetArraySize(list) > MAX_CONTINUE_ITEMS) {
        cJSON_DeleteItemFromArray(list, cJSON_GetArraySize(list) - 1);
    }

    /* Signed out (or in as another) while the server answered: that list isn't kept, nor shown. */
    if (!still_current(ms, &fc->acct)) {
        cJSON_Delete(list);
        cJSON *none = cJSON_CreateArray();
        if (fc->cb) fc->cb(loop, none, NULL, fc->user_ctx);
        else cJSON_Delete(none);
        items_ctx_free(fc);
        return;
    }

    if (ms->cache_items) cJSON_Delete(ms->cache_items);
    ms->cache_items = list;
    ms->cache_at = clock_now_ms();

    cJSON *out = cJSON_Duplicate(ms->cache_items, 1);
    if (fc->cb) fc->cb(loop, out, NULL, fc->user_ctx);
    else cJSON_Delete(out);
    items_ctx_free(fc);
}

static void fetch_resume_step(ItemsFetchCtx *fc);

static void on_resume_resp(Loop *loop, const HttpJsonResp *resp, int signed_out, void *ctx)
{
    ItemsFetchCtx *fc = ctx;
    MediaServer *ms = fc->ms;
    if (ms->destroyed) {
        if (fc->cb) fc->cb(loop, NULL, "cancelled", fc->user_ctx);
        items_ctx_free(fc);
        return;
    }

    if (resp->err != HTTP_OK) {
        items_fail_or_keep(loop, fc, resp->error[0] ? resp->error : "resume request failed");
        return;
    }
    if (signed_out) {
        cJSON *empty = cJSON_CreateArray();
        if (fc->cb) fc->cb(loop, empty, NULL, fc->user_ctx);
        else cJSON_Delete(empty);
        items_ctx_free(fc);
        return;
    }
    if (resp->status == 404 && fc->route_idx + 1 < ms->resume_route_count) {
        fc->route_idx++;
        fetch_resume_step(fc);
        return;
    }
    if (resp->status != 200 || !resp->json || cJSON_IsNull(resp->json)) {
        char msg[128];
        snprintf(msg, sizeof msg, "%s resume failed (%d)", ms->name, resp->status);
        items_fail_or_keep(loop, fc, msg);
        return;
    }

    fc->resume_items = cJSON_CreateArray();
    const cJSON *raw_items = cJSON_GetObjectItemCaseSensitive(resp->json, "Items");
    if (cJSON_IsArray(raw_items)) {
        const cJSON *it = NULL;
        cJSON_ArrayForEach(it, raw_items) {
            if (cJSON_GetArraySize(fc->resume_items) >= MAX_CONTINUE_ITEMS) break;
            cJSON *mapped = media_server_to_item(ms, &fc->acct, it);
            if (mapped) cJSON_AddItemToArray(fc->resume_items, mapped);
        }
    }

    char next_path[512];
    snprintf(next_path, sizeof next_path,
             "/Shows/NextUp?userId=%s&limit=10&enableImageTypes=Primary,Backdrop,Thumb,Logo&imageTypeLimit=1&enableUserData=true",
             fc->acct.user_id);
    if (media_server_get(ms, &fc->acct, next_path, on_nextup_resp, fc) == 0) {
        items_fail_or_keep(loop, fc, "out of memory");
    }
}

static void fetch_resume_step(ItemsFetchCtx *fc)
{
    MediaServer *ms = fc->ms;
    char prefix[256];
    snprintf(prefix, sizeof prefix, ms->resume_route_fmts[fc->route_idx], fc->acct.user_id);
    char path[512];
    snprintf(path, sizeof path, "%s%s", prefix, RESUME_QUERY);
    if (media_server_get(ms, &fc->acct, path, on_resume_resp, fc) == 0) {
        items_fail_or_keep(ms->loop, fc, "out of memory");
    }
}

static void on_items_immediate(Loop *loop, void *ctx)
{
    ItemsFetchCtx *fc = ctx;
    if (fc->cb) {
        if (fc->ms->destroyed) {
            fc->cb(loop, NULL, "cancelled", fc->user_ctx);
        } else {
            cJSON *out = fc->immediate_items;
            fc->immediate_items = NULL;
            fc->cb(loop, out, fc->immediate_err[0] ? fc->immediate_err : NULL, fc->user_ctx);
        }
    }
    items_ctx_free(fc);
}

int media_server_items(MediaServer *ms, int fresh, MediaItemsCb cb, void *ctx)
{
    if (!ms || ms->destroyed || !cb) return -1;

    ItemsFetchCtx *fc = calloc(1, sizeof *fc);
    if (!fc) return -1;
    fc->ms = ms;
    ms_ref(ms);
    fc->cb = cb;
    fc->user_ctx = ctx;

    if (!fresh && ms->cache_items && (clock_now_ms() - ms->cache_at) < CACHE_TTL_MS) {
        fc->immediate_items = cJSON_Duplicate(ms->cache_items, 1);
        if (loop_post(ms->loop, on_items_immediate, fc) < 0) {
            items_ctx_free(fc);
            return -1;
        }
        return 0;
    }

    if (!media_server_account(ms, &fc->acct) || !fc->acct.token[0]) {
        fc->immediate_items = cJSON_CreateArray();
        if (loop_post(ms->loop, on_items_immediate, fc) < 0) {
            items_ctx_free(fc);
            return -1;
        }
        return 0;
    }

    if (ms->resume_route_count <= 0) {
        snprintf(fc->immediate_err, sizeof fc->immediate_err, "no resume route configured");
        if (loop_post(ms->loop, on_items_immediate, fc) < 0) {
            items_ctx_free(fc);
            return -1;
        }
        return 0;
    }

    fetch_resume_step(fc);
    return 0;
}

typedef struct {
    MediaServer *ms;
    char title_id[256];
    MediaKnownCb cb;
    void *user_ctx;
    cJSON *immediate_item;
} KnownCtx;

static void known_ctx_free(KnownCtx *kc)
{
    if (!kc) return;
    if (kc->immediate_item) cJSON_Delete(kc->immediate_item);
    ms_unref(kc->ms);
    free(kc);
}

static cJSON *find_item_by_id_dup(const cJSON *arr, const char *id)
{
    if (!arr || !cJSON_IsArray(arr) || !id) return NULL;
    const cJSON *el = NULL;
    cJSON_ArrayForEach(el, arr) {
        if (strcmp(json_str(el, "id"), id) == 0) {
            return cJSON_Duplicate(el, 1);
        }
    }
    return NULL;
}

static void on_known_immediate(Loop *loop, void *ctx)
{
    KnownCtx *kc = ctx;
    if (kc->cb) {
        if (kc->ms->destroyed) {
            kc->cb(loop, NULL, "cancelled", kc->user_ctx);
        } else {
            cJSON *out = kc->immediate_item;
            kc->immediate_item = NULL;
            kc->cb(loop, out, NULL, kc->user_ctx);
        }
    }
    known_ctx_free(kc);
}

static void on_known_items(Loop *loop, cJSON *items, const char *err, void *ctx)
{
    KnownCtx *kc = ctx;
    if (kc->cb) {
        if (kc->ms->destroyed) {
            kc->cb(loop, NULL, "cancelled", kc->user_ctx);
        } else if (err) {
            kc->cb(loop, NULL, err, kc->user_ctx);
        } else {
            cJSON *found = find_item_by_id_dup(items, kc->title_id);
            kc->cb(loop, found, NULL, kc->user_ctx);
        }
    }
    cJSON_Delete(items);
    known_ctx_free(kc);
}

int media_server_known(MediaServer *ms, const char *title_id, MediaKnownCb cb, void *ctx)
{
    if (!ms || ms->destroyed || !cb) return -1;
    KnownCtx *kc = calloc(1, sizeof *kc);
    if (!kc) return -1;
    kc->ms = ms;
    ms_ref(ms);
    snprintf(kc->title_id, sizeof kc->title_id, "%s", title_id ? title_id : "");
    kc->cb = cb;
    kc->user_ctx = ctx;

    /* Return from cached list however old without asking the server (matching media-server.js). */
    if (ms->cache_items) {
        kc->immediate_item = find_item_by_id_dup(ms->cache_items, kc->title_id);
        if (loop_post(ms->loop, on_known_immediate, kc) < 0) {
            known_ctx_free(kc);
            return -1;
        }
        return 0;
    }

    if (media_server_items(ms, 0, on_known_items, kc) != 0) {
        known_ctx_free(kc);
        return -1;
    }
    return 0;
}

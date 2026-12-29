/* Home+ native service: Stremio API, TV link-code auth, item normalization,
 * and Stremio + Trakt Continue Watching merge. */
#include "stremio.h"

#include <ctype.h>
#include <math.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "http_client.h"
#include "js.h"
#include "people.h"
#include "lang.h"
#include "media_server.h"
#include "titles.h"
#include "util.h"

#define DEFAULT_STREMIO_API  "https://api.strem.io"
#define DEFAULT_STREMIO_LINK "https://link.stremio.com"
#define DEFAULT_METAHUB      "https://images.metahub.space"
#define STREMIO_API_TIMEOUT  15000
#define STREMIO_LINK_TIMEOUT 10000
#define STREMIO_CACHE_MS     60000
#define STREMIO_LINK_TTL_MS  (10LL * 60LL * 1000LL)
#define STREMIO_LINK_POLL_MS 3000
#define STREMIO_LIB_MAX      15
#define CONTINUE_MERGE_MAX   16

typedef struct StremioJob StremioJob;
typedef struct MergeOp MergeOp;
typedef struct KnownOp KnownOp;

enum {
    SJOB_LINK_CREATE = 1,
    SJOB_LINK_POLL   = 2,
    SJOB_LOGIN       = 3,
    SJOB_LOGOUT      = 4,
    SJOB_DATASTORE   = 5
};

struct StremioJob {
    int kind;
    Stremio *st; /* NULL once detached/aborted */
    int aborted;
    WorkId wid;
    uint64_t poll_gen;
    unsigned turn; /* who was in use as a code, or a sign-in with a password, was asked for (people_turn) */

    StremioStatusCb status_cb;
    StremioLoginCb login_cb;
    StremioItemsCb items_cb;
    void *user_ctx;

    char *email;    /* signing in with a password */
    char *auth_key; /* the account a list was asked for */
    char url[1024]; /* the API's, for what's said about a failure */

    struct StremioJob *next;
};

struct MergeOp {
    Stremio *st;
    int aborted;
    int pending;
    cJSON *stremio_items;
    cJSON *trakt_items;
    int last; /* one of the two is there with its last list */
    unsigned turn; /* whose it is (people_turn) */
    StremioItemsCb cb;
    void *user_ctx;
    struct MergeOp *next;
};

struct KnownOp {
    Stremio *st;
    int aborted;
    char *id;
    StremioKnownCb cb;
    void *user_ctx;
    struct KnownOp *next;
};

struct Stremio {
    Loop *loop;
    WorkPool *work;
    int link_poll_ms;

    int has_pending;
    cJSON *pending_code; /* as Stremio sent it */
    cJSON *pending_qr;   /* NULL when it sent none */
    int64_t pending_expires_at;
    char *link_error; /* what's said about the last try, in the language it was said in */
    LoopTimerId poll_timer;
    uint64_t poll_gen;

    int64_t cache_at;
    cJSON *cache_items; /* last Stremio datastoreGet result (already normalized) */
    cJSON *continued;   /* last merged Continue Watching array (raw unproxied items) */
    int failures;       /* how often a list couldn't be had */

    StremioJob *jobs;
    MergeOp *merges;
    KnownOp *knowns;
};

/* ------------------------------------------------------------------ URL & helpers */

/* Accepts either "https://api.strem.io" or "http://127.0.0.1:PORT/api/" (harness.js). */
static void stremio_api_url(const char *method, char *out, size_t cap)
{
    char base[512];
    env_base("HOMEPLUS_STREMIO_API", DEFAULT_STREMIO_API, base, sizeof base);
    size_t n = strlen(base);
    if (n >= 4 && strcmp(base + n - 4, "/api") == 0) {
        snprintf(out, cap, "%s/%s", base, method ? method : "");
    } else {
        snprintf(out, cap, "%s/api/%s", base, method ? method : "");
    }
}

static void job_link(Stremio *st, StremioJob *j)
{
    j->st = st;
    j->next = st->jobs;
    st->jobs = j;
}

static void job_unlink(Stremio *st, StremioJob *j)
{
    if (!st) return;
    StremioJob **pp = &st->jobs;
    while (*pp) {
        if (*pp == j) {
            *pp = j->next;
            return;
        }
        pp = &(*pp)->next;
    }
}

static void job_free(StremioJob *j)
{
    free(j->email);
    free(j->auth_key);
    free(j);
}

static void cancel_poll_jobs(Stremio *st)
{
    if (st->poll_timer) {
        loop_timer_cancel(st->loop, st->poll_timer);
        st->poll_timer = 0;
    }
    st->poll_gen++;
    StremioJob **pp = &st->jobs;
    while (*pp) {
        StremioJob *j = *pp;
        if (j->kind == SJOB_LINK_POLL) {
            *pp = j->next;
            j->aborted = 1;
            j->st = NULL;
            if (j->wid) work_cancel(st->work, j->wid);
        } else {
            pp = &j->next;
        }
    }
}

/* What the API answered: 0 with its "result" (NULL if it gave none), else -1 with what went wrong. */
static int extract_stremio_result(const HttpJsonResp *resp, const char *url,
                                  const cJSON **out_result, char *err_buf, size_t err_cap)
{
    *out_result = NULL;
    switch (resp->err) {
    case HTTP_OK:
        break;
    case HTTP_ERR_TIMEOUT:
        snprintf(err_buf, err_cap, "Request timed out");
        return -1;
    case HTTP_ERR_TRUNCATED:
        snprintf(err_buf, err_cap, "Connection closed before the reply was complete: %s", url);
        return -1;
    case HTTP_ERR_TOO_LARGE:
        snprintf(err_buf, err_cap, "Response too large from %s", url);
        return -1;
    default:
        snprintf(err_buf, err_cap, "%s", resp->error[0] ? resp->error : "Request failed");
        return -1;
    }
    if (!resp->json || cJSON_IsNull(resp->json)) {
        snprintf(err_buf, err_cap, "Bad response from %s", url);
        return -1;
    }
    if (!cJSON_IsObject(resp->json)) return 0; /* a list or a bare value says neither */
    const cJSON *err = cJSON_GetObjectItemCaseSensitive(resp->json, "error");
    if (js_yes(err)) {
        const char *msg = cJSON_IsObject(err)
            ? cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(err, "message"))
            : NULL;
        if (msg && msg[0]) {
            snprintf(err_buf, err_cap, "%s", msg);
        } else {
            char *s = cJSON_PrintUnformatted(err);
            snprintf(err_buf, err_cap, "%s", s ? s : "Stremio API error");
            free(s);
        }
        return -1;
    }
    *out_result = cJSON_GetObjectItemCaseSensitive(resp->json, "result");
    return 0;
}

static WorkId stremio_post_async(Stremio *st, const char *method, const cJSON *body_obj,
                                 HttpJsonCb cb, StremioJob *j)
{
    stremio_api_url(method, j->url, sizeof j->url);
    char *body_str = body_obj ? cJSON_PrintUnformatted(body_obj) : strdup("{}");
    if (!body_str) return 0;
    WorkId wid = http_request_json_async(st->work, st->loop, "POST", j->url,
                                         NULL, 0, body_str, strlen(body_str),
                                         STREMIO_API_TIMEOUT, cb, j);
    free(body_str);
    return wid;
}

/* ------------------------------------------------------------------ pure normalization & merge */

void stremio_parse_video_id(const char *video_id, int *season_out, int *episode_out)
{
    if (season_out) *season_out = 0;
    if (episode_out) *episode_out = 0;
    if (!video_id || !video_id[0]) return;

    const char *c2 = strrchr(video_id, ':');
    if (!c2 || c2 == video_id || !isdigit((unsigned char)c2[1])) return;
    for (const char *p = c2 + 1; *p; p++) {
        if (!isdigit((unsigned char)*p)) return;
    }

    const char *c1 = NULL;
    for (const char *p = c2 - 1; p > video_id; p--) {
        if (*p == ':') { c1 = p; break; }
    }
    if (!c1 || c1 == video_id || c1 + 1 == c2) return;
    for (const char *p = c1 + 1; p < c2; p++) {
        if (!isdigit((unsigned char)*p)) return;
    }

    size_t plen = (size_t)(c1 - video_id);
    int n1 = atoi(c1 + 1);
    int n2 = atoi(c2 + 1);

    if ((plen == 5 && memcmp(video_id, "kitsu", 5) == 0) ||
        (plen == 3 && memcmp(video_id, "mal", 3) == 0) ||
        (plen == 7 && memcmp(video_id, "anilist", 7) == 0) ||
        (plen == 5 && memcmp(video_id, "anidb", 5) == 0)) {
        if (season_out) *season_out = 0;
        if (episode_out) *episode_out = n2;
        return;
    }
    if (season_out) *season_out = n1;
    if (episode_out) *episode_out = n2;
}

/* The formatted text, malloc'd ("" when fmt is NULL). */
static char *text_of(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static char *text_of(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(NULL, 0, fmt, ap);
    va_end(ap);
    char *out = n < 0 ? NULL : malloc((size_t)n + 1);
    if (!out) return NULL;
    va_start(ap, fmt);
    vsnprintf(out, (size_t)n + 1, fmt, ap);
    va_end(ap);
    return out;
}

/* Metahub's small and medium pictures, asked for large; any other address as it is. Caller frees. */
static char *large_meta_url(const char *u, const char *meta)
{
    if (!u || !u[0]) return text_of("%s", "");

    static const char *const PREFIXES[] = {
        "https://images.metahub.space/background/small/",
        "https://images.metahub.space/background/medium/",
        "https://images.metahub.space/poster/small/",
        "https://images.metahub.space/poster/medium/"
    };
    static const char *const KINDS[] = {
        "background", "background", "poster", "poster"
    };
    for (size_t i = 0; i < sizeof PREFIXES / sizeof PREFIXES[0]; i++) {
        size_t plen = strlen(PREFIXES[i]);
        if (strncmp(u, PREFIXES[i], plen) == 0) return text_of("%s/%s/large/%s", meta, KINDS[i], u + plen);
    }
    return text_of("%s", u);
}

cJSON *stremio_to_item(const cJSON *li)
{
    if (!li || !cJSON_IsObject(li)) return NULL;
    const cJSON *st = cJSON_GetObjectItemCaseSensitive(li, "state");
    if (!cJSON_IsObject(st)) st = NULL;

    const char *id = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(li, "_id"));
    if (!id) id = "";
    const char *type = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(li, "type"));
    if (!type) type = "";
    const char *name = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(li, "name"));
    if (!name) name = "";
    const char *poster = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(li, "poster"));
    if (!poster) poster = "";
    const char *raw_bg = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(li, "background"));
    const char *raw_logo = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(li, "logo"));

    int imdb = is_imdb_id(id);
    const char *st_vid = st ? cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(st, "video_id")) : NULL;
    const char *vid = (st_vid && st_vid[0]) ? st_vid : (strcmp(type, "movie") == 0 ? id : "");

    int season = 0, episode = 0;
    stremio_parse_video_id(vid, &season, &episode);

    double duration = js_number_or_0(js_get(st, "duration")), offset = js_number_or_0(js_get(st, "timeOffset"));

    char meta[512];
    env_base("HOMEPLUS_METAHUB", DEFAULT_METAHUB, meta, sizeof meta);

    char *lbg = large_meta_url(raw_bg, meta);
    char *lposter = large_meta_url(poster, meta);
    char *bg = lbg && lbg[0] ? text_of("%s", lbg)
             : imdb ? text_of("%s/background/large/%s/img", meta, id) : NULL;
    char *thumb = imdb ? text_of("%s/background/medium/%s/img", meta, id)
                : lbg && lbg[0] ? text_of("%s", lbg)
                : lposter && lposter[0] ? text_of("%s", lposter) : NULL;
    char *logo = raw_logo && raw_logo[0] ? text_of("%s", raw_logo)
               : imdb ? text_of("%s/logo/medium/%s/img", meta, id) : NULL;
    free(lbg);
    free(lposter);

    double progress = 0.0;
    int remaining_min = 0;
    if (duration != 0.0) {
        progress = offset / duration;
        if (progress > 1.0) progress = 1.0;
        int r = js_to_int(floor((duration - offset) / 60000.0 + 0.5));
        remaining_min = r < 1 ? 1 : r;
    }
    int position = js_to_int(floor(offset / 1000.0));

    const char *lw = st ? cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(st, "lastWatched")) : NULL;
    if (!lw || !lw[0]) lw = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(li, "_mtime"));
    if (!lw) lw = "";

    char *enc_type = url_encode_keep_colon(type);
    char *enc_id = url_encode_keep_colon(id);
    char *enc_vid = vid[0] ? url_encode_keep_colon(vid) : NULL;
    StrBuf dl;
    sb_init(&dl);
    sb_printf(&dl, "stremio:///detail/%s/%s", enc_type ? enc_type : "", enc_id ? enc_id : "");
    if (enc_vid && enc_vid[0]) sb_printf(&dl, "/%s", enc_vid);
    free(enc_type);
    free(enc_id);
    free(enc_vid);

    cJSON *it = cJSON_CreateObject();
    if (!it) {
        sb_free(&dl);
        free(bg);
        free(thumb);
        free(logo);
        return NULL;
    }
    cJSON_AddStringToObject(it, "source", "stremio");
    cJSON_AddStringToObject(it, "id", id);
    cJSON_AddStringToObject(it, "type", type);
    cJSON_AddStringToObject(it, "name", name);
    cJSON_AddStringToObject(it, "poster", poster);
    cJSON_AddStringToObject(it, "background", bg ? bg : "");
    cJSON_AddStringToObject(it, "thumbnail", thumb ? thumb : "");
    cJSON_AddStringToObject(it, "logo", logo ? logo : "");
    free(bg);
    free(thumb);
    free(logo);
    cJSON_AddNumberToObject(it, "season", season);
    cJSON_AddNumberToObject(it, "episode", episode);
    cJSON_AddNumberToObject(it, "progress", progress);
    cJSON_AddNumberToObject(it, "remainingMin", remaining_min);
    cJSON_AddStringToObject(it, "videoId", vid[0] ? vid : id);
    cJSON_AddNumberToObject(it, "position", position);
    cJSON_AddStringToObject(it, "lastWatched", lw);
    cJSON_AddStringToObject(it, "deepLink", dl.data ? dl.data : "");
    sb_free(&dl);
    return it;
}

typedef struct {
    const cJSON *node;
    const char *last_watched;
} SortEntry;

static int cmp_last_watched_desc(const void *a, const void *b)
{
    const SortEntry *ea = a, *eb = b;
    return strcmp(eb->last_watched, ea->last_watched);
}

cJSON *stremio_continue_from_lib(const cJSON *lib)
{
    cJSON *out = cJSON_CreateArray();
    if (!out || !lib || !cJSON_IsArray(lib)) return out;

    size_t cap = (size_t)cJSON_GetArraySize(lib);
    if (cap == 0) return out;

    SortEntry *entries = malloc(cap * sizeof *entries);
    if (!entries) return out;
    size_t n = 0;

    const cJSON *li = NULL;
    cJSON_ArrayForEach(li, lib) {
        if (!cJSON_IsObject(li)) continue;
        int removed = js_yes(cJSON_GetObjectItemCaseSensitive(li, "removed"));
        int temp = js_yes(cJSON_GetObjectItemCaseSensitive(li, "temp"));
        if (removed && !temp) continue;
        const cJSON *st = cJSON_GetObjectItemCaseSensitive(li, "state");
        if (!cJSON_IsObject(st)) continue;
        if (!(js_number(js_get(st, "timeOffset")) > 0)) continue;

        const char *lw = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(st, "lastWatched"));
        entries[n].node = li;
        entries[n].last_watched = lw ? lw : "";
        n++;
    }

    stable_sort(entries, n, sizeof *entries, cmp_last_watched_desc);

    size_t limit = n < STREMIO_LIB_MAX ? n : STREMIO_LIB_MAX;
    for (size_t i = 0; i < limit; i++) {
        cJSON *it = stremio_to_item(entries[i].node);
        if (it) cJSON_AddItemToArray(out, it);
    }
    free(entries);
    return out;
}

typedef struct {
    const char *id;
    const char *last_watched;
    const cJSON *item;
} DedupeEntry;

static void dedupe_add_list(DedupeEntry **arr, size_t *len, size_t *cap, const cJSON *list)
{
    if (!list || !cJSON_IsArray(list)) return;
    const cJSON *it = NULL;
    cJSON_ArrayForEach(it, list) {
        if (!cJSON_IsObject(it)) continue;
        const char *id = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(it, "id"));
        if (!id || !id[0]) continue;
        const char *lw = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(it, "lastWatched"));
        if (!lw) lw = "";

        int found = -1;
        for (size_t i = 0; i < *len; i++) {
            if (strcmp((*arr)[i].id, id) == 0) {
                found = (int)i;
                break;
            }
        }
        if (found >= 0) {
            if (strcmp(lw, (*arr)[found].last_watched) > 0) {
                (*arr)[found].last_watched = lw;
                (*arr)[found].item = it;
            }
        } else {
            if (*len == *cap) {
                size_t nc = *cap ? *cap * 2 : 32;
                DedupeEntry *p = realloc(*arr, nc * sizeof *p);
                if (!p) return;
                *arr = p;
                *cap = nc;
            }
            (*arr)[*len].id = id;
            (*arr)[*len].last_watched = lw;
            (*arr)[*len].item = it;
            (*len)++;
        }
    }
}

static int cmp_dedupe_desc(const void *a, const void *b)
{
    const DedupeEntry *ea = a, *eb = b;
    return strcmp(eb->last_watched, ea->last_watched);
}

cJSON *stremio_merge_continue(const cJSON *stremio_items, const cJSON *trakt_items)
{
    cJSON *out = cJSON_CreateArray();
    if (!out) return NULL;

    DedupeEntry *arr = NULL;
    size_t len = 0, cap = 0;
    dedupe_add_list(&arr, &len, &cap, stremio_items);
    dedupe_add_list(&arr, &len, &cap, trakt_items);

    stable_sort(arr, len, sizeof *arr, cmp_dedupe_desc);

    size_t limit = len < CONTINUE_MERGE_MAX ? len : CONTINUE_MERGE_MAX;
    for (size_t i = 0; i < limit; i++) {
        cJSON *dup = cJSON_Duplicate(arr[i].item, 1);
        if (dup) cJSON_AddItemToArray(out, dup);
    }
    free(arr);
    return out;
}

/* ------------------------------------------------------------------ status / link / login / logout */

static void clear_pending(Stremio *st)
{
    st->has_pending = 0;
    cJSON_Delete(st->pending_code);
    cJSON_Delete(st->pending_qr);
    st->pending_code = st->pending_qr = NULL;
}

static void prune_pending(Stremio *st)
{
    if (st->has_pending && clock_now_ms() > st->pending_expires_at) clear_pending(st);
}

cJSON *stremio_status_json(Stremio *st)
{
    if (st) prune_pending(st);

    cJSON *o = cJSON_CreateObject();
    if (!o) return NULL;
    cJSON *cfg = config_read();
    const char *key = cfg ? cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(cfg, "stremioAuthKey")) : NULL;
    const char *email = cfg ? cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(cfg, "stremioEmail")) : NULL;
    cJSON_AddBoolToObject(o, "connected", key && key[0]);
    cJSON_AddStringToObject(o, "user", email ? email : "");
    cJSON_Delete(cfg);

    if (st && st->has_pending) {
        cJSON *p = cJSON_AddObjectToObject(o, "pending");
        cJSON_AddItemToObject(p, "code", cJSON_Duplicate(st->pending_code, 1));
        cJSON_AddStringToObject(p, "url", "link.stremio.com");
        if (st->pending_qr) cJSON_AddItemToObject(p, "qr", cJSON_Duplicate(st->pending_qr, 1));
    } else {
        cJSON_AddNullToObject(o, "pending");
    }
    cJSON_AddStringToObject(o, "error", st && st->link_error ? st->link_error : "");
    return o;
}

static void report_status(Stremio *st, StremioStatusCb cb, void *uctx)
{
    cJSON *status = stremio_status_json(st);
    if (cb) cb(status, NULL, uctx);
    cJSON_Delete(status);
}

cJSON *stremio_luna_status_json(Stremio *st)
{
    (void)st;
    cJSON *o = cJSON_CreateObject();
    if (!o) return NULL;
    cJSON *cfg = config_read();
    const char *key = cfg ? cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(cfg, "stremioAuthKey")) : NULL;
    const char *email = cfg ? cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(cfg, "stremioEmail")) : NULL;
    cJSON_AddTrueToObject(o, "returnValue");
    cJSON_AddBoolToObject(o, "connected", key && key[0]);
    cJSON_AddStringToObject(o, "email", email ? email : "");
    cJSON_Delete(cfg);
    return o;
}

int stremio_is_connected(Stremio *st)
{
    (void)st;
    cJSON *cfg = config_read();
    const char *key = cfg ? cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(cfg, "stremioAuthKey")) : NULL;
    int ok = (key && key[0] != '\0');
    cJSON_Delete(cfg);
    return ok;
}

static void on_link_poll_timer(Loop *loop, void *ctx);

static void schedule_link_poll(Stremio *st)
{
    if (st->poll_timer) loop_timer_cancel(st->loop, st->poll_timer);
    int ms = st->link_poll_ms > 0 ? st->link_poll_ms : STREMIO_LINK_POLL_MS;
    st->poll_timer = loop_timer_add(st->loop, ms, 0, on_link_poll_timer, st);
}

static void on_link_poll_resp(Loop *loop, HttpJsonResp *resp, void *ctx)
{
    (void)loop;
    StremioJob *j = ctx;
    if (j->aborted || !j->st) {
        job_free(j);
        return;
    }
    Stremio *st = j->st;
    uint64_t gen = j->poll_gen;
    job_unlink(st, j);
    job_free(j);

    /* a sign-out or another code asked for meanwhile: nothing kept, and nothing asked again */
    if (gen != st->poll_gen || !st->has_pending) return;

    if (resp->err != HTTP_OK) {
        log_msg("stremio: link poll error %s", resp->error[0] ? resp->error : "request failed");
        schedule_link_poll(st);
        return;
    }
    const cJSON *res = resp->json ? cJSON_GetObjectItemCaseSensitive(resp->json, "result") : NULL;
    const char *key = cJSON_IsObject(res)
        ? cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(res, "authKey"))
        : NULL;
    if (key && key[0]) {
        cJSON *cfg = config_read();
        cJSON_DeleteItemFromObjectCaseSensitive(cfg, "stremioAuthKey");
        cJSON_AddStringToObject(cfg, "stremioAuthKey", key);
        int rc = config_write(cfg);
        cJSON_Delete(cfg);
        if (rc != 0) {
            log_msg("stremio: link poll error %s", CONFIG_NOT_WRITTEN);
            schedule_link_poll(st);
            return;
        }
        cJSON_Delete(st->cache_items);
        st->cache_items = NULL;
        st->cache_at = 0;
        clear_pending(st);
        log_msg("stremio: signed in with a code");
        return;
    }

    schedule_link_poll(st);
}

static void on_link_poll_timer(Loop *loop, void *ctx)
{
    (void)loop;
    Stremio *st = ctx;
    st->poll_timer = 0;
    prune_pending(st);
    if (!st->has_pending) return;

    char base[512];
    env_base("HOMEPLUS_STREMIO_LINK", DEFAULT_STREMIO_LINK, base, sizeof base);
    char *code = cJSON_IsString(st->pending_code) ? strdup(st->pending_code->valuestring)
                                                  : cJSON_PrintUnformatted(st->pending_code);
    char *enc = code ? url_encode(code) : NULL;
    char *url = enc ? text_of("%s/api/v2/read?type=Read&code=%s", base, enc) : NULL;
    free(code);
    free(enc);
    StremioJob *j = url ? calloc(1, sizeof *j) : NULL;
    if (!j) {
        free(url);
        schedule_link_poll(st);
        return;
    }
    j->kind = SJOB_LINK_POLL;
    j->poll_gen = st->poll_gen;

    job_link(st, j);
    j->wid = http_request_json_async(st->work, st->loop, "GET", url,
                                     NULL, 0, NULL, 0, STREMIO_LINK_TIMEOUT,
                                     on_link_poll_resp, j);
    free(url);
    if (j->wid == 0) {
        job_unlink(st, j);
        job_free(j);
        schedule_link_poll(st);
    }
}

static void on_link_create_resp(Loop *loop, HttpJsonResp *resp, void *ctx)
{
    (void)loop;
    StremioJob *j = ctx;
    StremioStatusCb cb = j->status_cb;
    void *uctx = j->user_ctx;
    if (j->aborted || !j->st) {
        job_free(j);
        if (cb) cb(NULL, "cancelled", uctx);
        return;
    }
    Stremio *st = j->st;
    int theirs = j->turn != people_turn();
    job_unlink(st, j);
    job_free(j);
    if (theirs) { /* a code for someone who isn't in use any more */
        if (cb) cb(NULL, "cancelled", uctx);
        return;
    }

    if (resp->err != HTTP_OK) {
        if (cb) cb(NULL, resp->error[0] ? resp->error : "Stremio link request failed", uctx);
        return;
    }

    const cJSON *res = resp->json ? cJSON_GetObjectItemCaseSensitive(resp->json, "result") : NULL;
    const cJSON *code = cJSON_IsObject(res) ? cJSON_GetObjectItemCaseSensitive(res, "code") : NULL;
    if (resp->status != 200 || !js_yes(code)) {
        free(st->link_error);
        st->link_error = strdup(tr("Stremio didn\xE2\x80\x99t give a sign-in code. Try again."));
        report_status(st, cb, uctx);
        return;
    }

    cancel_poll_jobs(st);
    clear_pending(st);
    st->has_pending = 1;
    st->pending_code = cJSON_Duplicate(code, 1);
    st->pending_qr = cJSON_Duplicate(cJSON_GetObjectItemCaseSensitive(res, "qrcode"), 1);
    st->pending_expires_at = clock_now_ms() + STREMIO_LINK_TTL_MS;
    log_msg("stremio: link code issued");
    schedule_link_poll(st);
    report_status(st, cb, uctx);
}

void stremio_start_link(Stremio *st, StremioStatusCb cb, void *ctx)
{
    if (!st) {
        if (cb) cb(NULL, "Stremio not initialized", ctx);
        return;
    }
    free(st->link_error);
    st->link_error = NULL;

    StremioJob *j = calloc(1, sizeof *j);
    if (!j) {
        if (cb) cb(NULL, "out of memory", ctx);
        return;
    }
    j->kind = SJOB_LINK_CREATE;
    j->turn = people_turn();
    j->status_cb = cb;
    j->user_ctx = ctx;

    char base[512];
    env_base("HOMEPLUS_STREMIO_LINK", DEFAULT_STREMIO_LINK, base, sizeof base);
    snprintf(j->url, sizeof j->url, "%s/api/v2/create?type=Create", base);

    job_link(st, j);
    j->wid = http_request_json_async(st->work, st->loop, "GET", j->url,
                                     NULL, 0, NULL, 0, STREMIO_LINK_TIMEOUT,
                                     on_link_create_resp, j);
    if (j->wid == 0) {
        job_unlink(st, j);
        job_free(j);
        if (cb) cb(NULL, "failed to schedule request", ctx);
    }
}

static void on_login_resp(Loop *loop, HttpJsonResp *resp, void *ctx)
{
    (void)loop;
    StremioJob *j = ctx;
    StremioLoginCb cb = j->login_cb;
    void *uctx = j->user_ctx;
    if (j->aborted || !j->st) {
        job_free(j);
        if (cb) cb(0, "cancelled", uctx);
        return;
    }
    Stremio *st = j->st;
    job_unlink(st, j);
    if (j->turn != people_turn()) {
        job_free(j);
        if (cb) cb(0, "cancelled", uctx);
        return;
    }

    const cJSON *res = NULL;
    char err[1200];
    if (extract_stremio_result(resp, j->url, &res, err, sizeof err) != 0) {
        job_free(j);
        if (cb) cb(0, err, uctx);
        return;
    }
    const char *key = cJSON_IsObject(res)
        ? cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(res, "authKey"))
        : NULL;
    if (!key || !key[0]) {
        job_free(j);
        if (cb) cb(0, "No auth key returned", uctx);
        return;
    }

    cJSON *cfg = config_read();
    cJSON_DeleteItemFromObjectCaseSensitive(cfg, "stremioAuthKey");
    cJSON_DeleteItemFromObjectCaseSensitive(cfg, "stremioEmail");
    cJSON_AddStringToObject(cfg, "stremioAuthKey", key);
    cJSON_AddStringToObject(cfg, "stremioEmail", j->email);
    int rc = config_write(cfg);
    cJSON_Delete(cfg);
    job_free(j);
    if (rc != 0) {
        if (cb) cb(0, CONFIG_NOT_WRITTEN, uctx);
        return;
    }
    cJSON_Delete(st->cache_items);
    st->cache_items = NULL;
    st->cache_at = 0;

    if (cb) cb(1, NULL, uctx);
}

void stremio_login(Stremio *st, const char *email, const char *password,
                   StremioLoginCb cb, void *ctx)
{
    if (!st) {
        if (cb) cb(0, "Stremio not initialized", ctx);
        return;
    }
    if (!email || !email[0] || !password || !password[0]) {
        if (cb) cb(0, "email and password are required", ctx);
        return;
    }

    StremioJob *j = calloc(1, sizeof *j);
    if (j) j->email = strdup(email);
    if (!j || !j->email) {
        if (j) job_free(j);
        if (cb) cb(0, "out of memory", ctx);
        return;
    }
    j->kind = SJOB_LOGIN;
    j->turn = people_turn();
    j->login_cb = cb;
    j->user_ctx = ctx;
    job_link(st, j);

    cJSON *body = cJSON_CreateObject();
    cJSON_AddStringToObject(body, "type", "Login");
    cJSON_AddStringToObject(body, "email", email);
    cJSON_AddStringToObject(body, "password", password);
    cJSON_AddFalseToObject(body, "facebook");

    j->wid = stremio_post_async(st, "login", body, on_login_resp, j);
    cJSON_Delete(body);
    if (j->wid == 0) {
        job_unlink(st, j);
        job_free(j);
        if (cb) cb(0, "failed to schedule request", ctx);
    }
}

static void on_logout_resp(Loop *loop, HttpJsonResp *resp, void *ctx)
{
    (void)loop;
    (void)resp; /* best effort: signed out here already */
    StremioJob *j = ctx;
    StremioStatusCb cb = j->status_cb;
    void *uctx = j->user_ctx;
    if (j->aborted || !j->st) {
        job_free(j);
        if (cb) cb(NULL, "cancelled", uctx);
        return;
    }
    Stremio *st = j->st;
    job_unlink(st, j);
    job_free(j);
    report_status(st, cb, uctx);
}

void stremio_switched(Stremio *st)
{
    if (!st) return;
    cJSON_Delete(st->cache_items);
    cJSON_Delete(st->continued);
    st->cache_items = st->continued = NULL;
    st->cache_at = 0;
    cancel_poll_jobs(st);
    clear_pending(st);
    free(st->link_error);
    st->link_error = NULL;
}

/* Signed out here at once, then Stremio is told: nothing is written once it has answered, so what's saved while it's
 * asked (a setting, another sign-in) stays, and a code still on show isn't a sign-in any more. Someone else here who has
 * the same sign-in keeps it: Stremio is told only once nobody does. */
void stremio_sign_out(Stremio *st, StremioStatusCb cb, void *ctx)
{
    if (!st) {
        if (cb) cb(NULL, "Stremio not initialized", ctx);
        return;
    }
    char *key = NULL;
    cJSON *cfg = config_read();
    const char *k = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(cfg, "stremioAuthKey"));
    if (k && k[0]) key = strdup(k);
    cJSON_DeleteItemFromObjectCaseSensitive(cfg, "stremioAuthKey");
    cJSON_DeleteItemFromObjectCaseSensitive(cfg, "stremioEmail");
    int rc = config_write(cfg), shared = people_holder(cfg, "stremioAuthKey", key) != NULL;
    cJSON_Delete(cfg);
    if (rc != 0) {
        free(key);
        if (cb) cb(NULL, CONFIG_NOT_WRITTEN, ctx);
        return;
    }
    cJSON_Delete(st->cache_items);
    st->cache_items = NULL;
    st->cache_at = 0;
    cancel_poll_jobs(st);
    clear_pending(st);

    StremioJob *j = key && !shared ? calloc(1, sizeof *j) : NULL;
    if (j) {
        j->kind = SJOB_LOGOUT;
        j->status_cb = cb;
        j->user_ctx = ctx;
        job_link(st, j);

        cJSON *body = cJSON_CreateObject();
        cJSON_AddStringToObject(body, "type", "Logout");
        cJSON_AddStringToObject(body, "authKey", key);
        j->wid = stremio_post_async(st, "logout", body, on_logout_resp, j);
        cJSON_Delete(body);
        if (j->wid != 0) {
            free(key);
            return;
        }
        job_unlink(st, j);
        job_free(j);
    }
    free(key);
    report_status(st, cb, ctx);
}

/* ------------------------------------------------------------------ datastoreGet & Continue Watching */

static int same_account(const char *auth_key)
{
    cJSON *cfg = config_read();
    const char *k = cfg ? cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(cfg, "stremioAuthKey")) : NULL;
    int same = k && strcmp(k, auth_key) == 0;
    cJSON_Delete(cfg);
    return same;
}

static void on_datastore_resp(Loop *loop, HttpJsonResp *resp, void *ctx)
{
    (void)loop;
    StremioJob *j = ctx;
    StremioItemsCb cb = j->items_cb;
    void *uctx = j->user_ctx;
    if (j->aborted || !j->st) {
        job_free(j);
        if (cb) cb(NULL, "cancelled", uctx);
        return;
    }
    Stremio *st = j->st;
    job_unlink(st, j);

    const cJSON *res = NULL;
    char err[1200];
    int failed = extract_stremio_result(resp, j->url, &res, err, sizeof err) != 0;
    if (!failed && js_yes(res) && !cJSON_IsArray(res)) {
        snprintf(err, sizeof err, "Stremio's answer is no list");
        failed = 1;
    }
    if (failed) {
        const cJSON *last = same_account(j->auth_key) ? st->cache_items : NULL; /* (not another person's) */
        job_free(j);
        if (last) log_msg("stremio: refresh failed, keeping the last list: %s", err);
        if (cb) cb(last, err, uctx); /* (it gets no younger: the next question goes to Stremio) */
        return;
    }

    /* signed out (or in as another) meanwhile: not this account's list to keep */
    int same = same_account(j->auth_key);
    job_free(j);
    if (!same) {
        cJSON *empty = cJSON_CreateArray();
        if (cb) cb(empty, NULL, uctx);
        cJSON_Delete(empty);
        return;
    }

    cJSON *items = stremio_continue_from_lib(res);
    cJSON_Delete(st->cache_items);
    st->cache_items = items;
    st->cache_at = clock_now_ms();
    if (cb) cb(st->cache_items, NULL, uctx);
}

void stremio_library_continue(Stremio *st, StremioItemsCb cb, void *ctx)
{
    if (!st) {
        if (cb) cb(NULL, "Stremio not initialized", ctx);
        return;
    }
    cJSON *cfg = config_read();
    const char *key = cfg ? cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(cfg, "stremioAuthKey")) : NULL;
    char *key_copy = key && key[0] ? strdup(key) : NULL;
    cJSON_Delete(cfg);

    if (!key_copy) {
        cJSON *empty = cJSON_CreateArray();
        if (cb) cb(empty, NULL, ctx);
        cJSON_Delete(empty);
        return;
    }

    if (st->cache_items && clock_now_ms() - st->cache_at <= STREMIO_CACHE_MS) {
        free(key_copy);
        if (cb) cb(st->cache_items, NULL, ctx);
        return;
    }

    StremioJob *j = calloc(1, sizeof *j);
    if (!j) {
        free(key_copy);
        if (cb) cb(NULL, "out of memory", ctx);
        return;
    }
    j->kind = SJOB_DATASTORE;
    j->items_cb = cb;
    j->user_ctx = ctx;
    j->auth_key = key_copy;
    job_link(st, j);

    cJSON *body = cJSON_CreateObject();
    cJSON_AddStringToObject(body, "authKey", key_copy);
    cJSON_AddStringToObject(body, "collection", "libraryItem");
    cJSON_AddArrayToObject(body, "ids");
    cJSON_AddTrueToObject(body, "all");

    j->wid = stremio_post_async(st, "datastoreGet", body, on_datastore_resp, j);
    cJSON_Delete(body);
    if (j->wid == 0) {
        job_unlink(st, j);
        job_free(j);
        if (cb) cb(NULL, "failed to schedule request", ctx);
    }
}

static void merge_unlink(Stremio *st, MergeOp *op)
{
    if (!st) return;
    MergeOp **pp = &st->merges;
    while (*pp) {
        if (*pp == op) {
            *pp = op->next;
            return;
        }
        pp = &(*pp)->next;
    }
}

static void merge_maybe_finish(MergeOp *op)
{
    if (op->pending > 0) return;

    Stremio *st = op->st;
    int aborted = op->aborted || op->turn != people_turn(), last = op->last; /* (another person's) */
    cJSON *si = op->stremio_items;
    cJSON *ti = op->trakt_items;
    StremioItemsCb cb = op->cb;
    void *uctx = op->user_ctx;

    if (st) merge_unlink(st, op);
    free(op);

    if (aborted || !st) {
        cJSON_Delete(si);
        cJSON_Delete(ti);
        if (cb) cb(NULL, "cancelled", uctx);
        return;
    }

    cJSON *merged = stremio_merge_continue(si, ti);
    cJSON_Delete(si);
    cJSON_Delete(ti);

    cJSON_Delete(st->continued);
    st->continued = merged;
    if (cb) cb(st->continued, last ? "in part a last list" : NULL, uctx);
}

/* One of the two has answered: with a list (its last one, if there's an error too), or with why there's none */
static void merge_take(MergeOp *op, cJSON **into, const cJSON *items, const char *err)
{
    if (items) {
        *into = cJSON_Duplicate(items, 1);
        if (err) op->last = 1;
    } else if (err && err[0]) {
        if (!op->aborted) log_msg("continue source failed %s", err);
        if (op->st) op->st->failures++;
    }
    op->pending--;
    merge_maybe_finish(op);
}

static void merge_on_stremio(const cJSON *items, const char *err, void *ctx)
{
    MergeOp *op = ctx;
    merge_take(op, &op->stremio_items, items, err);
}

static void merge_on_trakt(const cJSON *items, const char *err, void *ctx)
{
    MergeOp *op = ctx;
    merge_take(op, &op->trakt_items, items, err);
}

void stremio_continue_watching(Stremio *st, Trakt *trakt, StremioItemsCb cb, void *ctx)
{
    if (!st) {
        if (cb) cb(NULL, "Stremio not initialized", ctx);
        return;
    }

    int has_stremio = stremio_is_connected(st);
    int has_trakt = (trakt != NULL);

    if (!has_stremio && !has_trakt) {
        cJSON_Delete(st->continued);
        st->continued = cJSON_CreateArray();
        if (cb) cb(st->continued, NULL, ctx);
        return;
    }

    MergeOp *op = calloc(1, sizeof *op);
    if (!op) {
        if (cb) cb(NULL, "out of memory", ctx);
        return;
    }
    op->st = st;
    op->turn = people_turn();
    op->pending = (has_stremio ? 1 : 0) + (has_trakt ? 1 : 0);
    op->cb = cb;
    op->user_ctx = ctx;
    op->next = st->merges;
    st->merges = op;

    /* Launch both in parallel; pending >= 2 protects op if first completes synchronously. */
    if (has_stremio) stremio_library_continue(st, merge_on_stremio, op);
    if (has_trakt) trakt_playback(trakt, merge_on_trakt, op);
}

int stremio_failures(const Stremio *st) { return st ? st->failures : 0; }

const cJSON *stremio_known_get(const Stremio *st, const char *id)
{
    if (!st || !st->continued || !id || !id[0]) return NULL;
    if (strncmp(id, "trakt-", 6) == 0) return NULL;
    const cJSON *it = NULL;
    cJSON_ArrayForEach(it, st->continued) {
        const char *it_id = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(it, "id"));
        if (it_id && strcmp(it_id, id) == 0) return it;
    }
    return NULL;
}

static void known_unlink(Stremio *st, KnownOp *op)
{
    if (!st) return;
    KnownOp **pp = &st->knowns;
    while (*pp) {
        if (*pp == op) {
            *pp = op->next;
            return;
        }
        pp = &(*pp)->next;
    }
}

static void known_on_continue(const cJSON *items, const char *err, void *ctx)
{
    (void)items;
    (void)err;
    KnownOp *op = ctx;
    Stremio *st = op->st;
    int aborted = op->aborted;
    char *id = op->id;
    StremioKnownCb cb = op->cb;
    void *uctx = op->user_ctx;

    if (st) known_unlink(st, op);
    free(op);
    if (cb) cb(aborted || !st ? NULL : stremio_known_get(st, id), uctx);
    free(id);
}

/* In the last list, as one of Trakt's own too: there's no asking again about those. */
static int is_listed(const Stremio *st, const char *id)
{
    const cJSON *it = NULL;
    cJSON_ArrayForEach(it, st->continued) {
        const char *it_id = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(it, "id"));
        if (it_id && strcmp(it_id, id) == 0) return 1;
    }
    return 0;
}

void stremio_known(Stremio *st, Trakt *trakt, const char *id,
                   StremioKnownCb cb, void *ctx)
{
    if (!st || !id || !id[0]) {
        if (cb) cb(NULL, ctx);
        return;
    }
    if (is_listed(st, id)) {
        if (cb) cb(stremio_known_get(st, id), ctx);
        return;
    }

    KnownOp *op = calloc(1, sizeof *op);
    if (op) op->id = strdup(id);
    if (!op || !op->id) {
        free(op);
        if (cb) cb(NULL, ctx);
        return;
    }
    op->st = st;
    op->cb = cb;
    op->user_ctx = ctx;
    op->next = st->knowns;
    st->knowns = op;

    stremio_continue_watching(st, trakt, known_on_continue, op);
}

/* ------------------------------------------------------------------ lifecycle */

Stremio *stremio_new(Loop *loop, WorkPool *work)
{
    if (!loop || !work) return NULL;
    Stremio *st = calloc(1, sizeof *st);
    if (!st) return NULL;
    st->loop = loop;
    st->work = work;
    st->link_poll_ms = STREMIO_LINK_POLL_MS;
    return st;
}

void stremio_set_link_poll_ms(Stremio *st, int poll_ms)
{
    if (st) st->link_poll_ms = poll_ms > 0 ? poll_ms : STREMIO_LINK_POLL_MS;
}

void stremio_free(Stremio *st)
{
    if (!st) return;
    if (st->poll_timer) {
        loop_timer_cancel(st->loop, st->poll_timer);
        st->poll_timer = 0;
    }
    /* What waits on an answer still hears back, once, as cancelled: from its own request's end. */
    while (st->jobs) {
        StremioJob *j = st->jobs;
        st->jobs = j->next;
        j->aborted = 1;
        j->st = NULL;
        if (j->wid) work_cancel(st->work, j->wid);
    }
    while (st->merges) {
        MergeOp *op = st->merges;
        st->merges = op->next;
        op->aborted = 1;
        op->st = NULL;
    }
    while (st->knowns) {
        KnownOp *op = st->knowns;
        st->knowns = op->next;
        op->aborted = 1;
        op->st = NULL;
    }
    clear_pending(st);
    free(st->link_error);
    cJSON_Delete(st->cache_items);
    cJSON_Delete(st->continued);
    free(st);
}

/* service/src/youtube.c: sign-in and the subscriptions' videos, and what JavaScript did by itself */
#include "youtube.h"
#include "http_client.h"
#include "http_server.h"
#include "lang.h"
#include "loop.h"
#include "util.h"
#include "work.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

static int failures;

#define CHECK(cond, ...)                                    \
    do {                                                    \
        if (!(cond)) {                                      \
            failures++;                                     \
            printf("  FAIL (line %d): ", __LINE__);         \
            printf(__VA_ARGS__);                            \
            printf("\n");                                   \
        }                                                   \
    } while (0)

#define SAME(got, want, msg) same((got), (want), (msg), __LINE__)

static void same(const char *got, const char *want, const char *msg, int line)
{
    CHECK(got != NULL && strcmp(got, want) == 0, "line %d: %s: got '%s', want '%s'", line, msg, got ? got : "(null)", want);
}

#define YT_APP_ID "youtube.leanback.v4"
#define YT_CLIENT "123-abc.apps.googleusercontent.com"
#define YT_SCOPE  "https://www.googleapis.com/auth/youtube.readonly"
#define MIN_MS    (60LL * 1000LL)
#define HOUR_MS   (60LL * MIN_MS)

static int64_t g_clock_offset_ms = 0;

static int64_t mock_clock_ms(void)
{
    util_set_clock_fn(NULL);
    int64_t real = clock_now_ms();
    util_set_clock_fn(mock_clock_ms);
    return real + g_clock_offset_ms;
}

static const char *jstr(const cJSON *o, const char *k)
{
    const char *s = o ? cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(o, k)) : NULL;
    return s ? s : "";
}

static char *form_get(const char *form, const char *name)
{
    if (!form || !name) return NULL;
    size_t nlen = strlen(name);
    const char *p = form;
    while (*p) {
        const char *amp = strchr(p, '&');
        size_t len = amp ? (size_t)(amp - p) : strlen(p);
        const char *eq = memchr(p, '=', len);
        if (eq && (size_t)(eq - p) == nlen && memcmp(p, name, nlen) == 0) {
            StrBuf sb;
            sb_init(&sb);
            url_decode_buf(eq + 1, len - nlen - 1, 1, &sb);
            return sb_take(&sb);
        }
        if (!amp) break;
        p = amp + 1;
    }
    return NULL;
}

static void format_iso_utc(int64_t ms, char out[32])
{
    time_t sec = (time_t)(ms / 1000LL);
    int rem = (int)(ms % 1000LL);
    if (rem < 0) { sec--; rem += 1000; }
    struct tm tm;
    gmtime_r(&sec, &tm);
    size_t n = strftime(out, 32, "%Y-%m-%dT%H:%M:%S", &tm);
    snprintf(out + n, 32 - n, ".%03dZ", rem);
}

/* ------------------------------------------------------------------ Mock Google / YouTube World */

typedef struct {
    char path[256];
    char query[1024];
    char body[1024];
    char auth[256];
} Hit;

typedef struct {
    char id[16];
    double hours;
    int seconds;
    char live[16]; /* "" or "live" or "upcoming" */
    int gone;
    char title[128];
    char desc[512];
    int custom_thumbs_http_maxres; /* test 4: maxres over http://, high over https:// */
} MockVideo;

typedef struct {
    char id[32];
    char title[64];
    int is_long;
    int unreadable;
    MockVideo videos[8];
    size_t nvideos;
} MockChannel;

typedef struct {
    int64_t base_now;
    char subs[210][32];
    size_t nsubs;
    int page_size;

    MockChannel channels[210];
    size_t nchannels;

    char token[64];
    int split_token_for_subs; /* test 9: subscriptions takes access-2, others take access-3 */
    int refuse;

    /* OAuth behavior */
    int device_status;
    char device_json[512];
    int token_mode; /* 0=custom json, 1=2x428 then ok, 2=incrementing access-N */
    int token_polls;
    int token_issued;
    int token_status;
    char token_json[512];
    int revoke_enabled;
    int broken; /* 1: playlistItems', 2: subscriptions' items aren't a list */

    const char *cut; /* a request for a path that begins so gets no answer: the connection is closed */

    /* Hold mechanism for tests 14 & 15 */
    char hold_path[128];
    HttpReq *held_req;
    int held_status;
    char held_json[4096];

    Hit *hits;
    size_t nhits;
    size_t hits_cap;
} MockGoogle;

static void mock_world_reset(MockGoogle *w)
{
    Hit *hits = w->hits;
    size_t nhits = w->nhits;
    size_t hcap = w->hits_cap;
    memset(w, 0, sizeof *w);
    w->hits = hits;
    w->nhits = nhits;
    w->hits_cap = hcap;
    w->base_now = clock_now_ms();
    w->page_size = 50;
    snprintf(w->token, sizeof w->token, "access-1");
    w->device_status = 200;
    snprintf(w->device_json, sizeof w->device_json,
             "{\"device_code\":\"device-1\",\"user_code\":\"WXYZ-ABCD\","
             "\"verification_url\":\"https://www.google.com/device\","
             "\"expires_in\":1800,\"interval\":0.01}");
}

static void record_hit(MockGoogle *w, HttpReq *req)
{
    if (w->nhits == w->hits_cap) {
        size_t nc = w->hits_cap ? w->hits_cap * 2 : 256;
        Hit *nh = realloc(w->hits, nc * sizeof *nh);
        if (!nh) return;
        w->hits = nh;
        w->hits_cap = nc;
    }
    Hit *h = &w->hits[w->nhits++];
    snprintf(h->path, sizeof h->path, "%s", http_req_path(req));
    snprintf(h->query, sizeof h->query, "%s", http_req_query(req));
    const char *body = http_req_body(req, NULL);
    snprintf(h->body, sizeof h->body, "%s", body ? body : "");
    const char *auth = http_req_header(req, "Authorization");
    snprintf(h->auth, sizeof h->auth, "%s", auth ? auth : "");
}

static size_t count_since(const MockGoogle *w, size_t start, const char *path)
{
    size_t c = 0;
    for (size_t i = start; i < w->nhits; i++) {
        if (!path || strcmp(w->hits[i].path, path) == 0) c++;
    }
    return c;
}

static size_t count_yt_since(const MockGoogle *w, size_t start)
{
    size_t c = 0;
    for (size_t i = start; i < w->nhits; i++) {
        if (strncmp(w->hits[i].path, "/youtube/", 9) == 0) c++;
    }
    return c;
}

static MockChannel *find_channel(MockGoogle *w, const char *id)
{
    for (size_t i = 0; i < w->nchannels; i++) {
        if (strcmp(w->channels[i].id, id) == 0) return &w->channels[i];
    }
    return NULL;
}

static void reply_yt_error(HttpReq *req, int status, const char *reason)
{
    char buf[256];
    snprintf(buf, sizeof buf, "{\"error\":{\"code\":%d,\"errors\":[{\"reason\":\"%s\"}]}}",
             status, reason);
    http_reply_json_str(req, status, buf);
}

static void make_chan_id(char c, char out[32])
{
    out[0] = 'U';
    out[1] = 'C';
    memset(out + 2, c, 22);
    out[24] = '\0';
}

static void google_handler(HttpReq *req, void *ctx)
{
    MockGoogle *w = ctx;
    record_hit(w, req);
    const char *path = http_req_path(req);
    if (w->cut && !strncmp(path, w->cut, strlen(w->cut))) {
        http_reply_abort(req);
        return;
    }

    if (w->hold_path[0] && strcmp(path, w->hold_path) == 0 && !w->held_req) {
        /* Compute response or wait for manual release */
        if (strcmp(path, "/token") == 0) {
            w->held_req = req;
            http_req_hold(req, NULL, NULL);
            return;
        }
    }

    if (strcmp(path, "/device/code") == 0) {
        http_reply_json_str(req, w->device_status, w->device_json);
        return;
    }
    if (strcmp(path, "/token") == 0) {
        if (w->token_mode == 1) {
            if (++w->token_polls < 3) {
                http_reply_json_str(req, 428,
                    "{\"error\":\"authorization_pending\",\"error_description\":\"Precondition Required\"}");
            } else {
                http_reply_json_str(req, 200,
                    "{\"access_token\":\"access-1\",\"refresh_token\":\"refresh-1\","
                    "\"expires_in\":3599,\"scope\":\"" YT_SCOPE "\",\"token_type\":\"Bearer\"}");
            }
            return;
        }
        if (w->token_mode == 2) {
            char buf[256];
            snprintf(buf, sizeof buf,
                     "{\"access_token\":\"access-%d\",\"expires_in\":3599,"
                     "\"scope\":\"" YT_SCOPE "\",\"token_type\":\"Bearer\"}",
                     ++w->token_issued);
            http_reply_json_str(req, 200, buf);
            return;
        }
        http_reply_json_str(req, w->token_status ? w->token_status : 200,
                            w->token_json[0] ? w->token_json : "{}");
        return;
    }
    if (strcmp(path, "/revoke") == 0 && w->revoke_enabled) {
        http_reply_json_str(req, 200, "{}");
        return;
    }

    if (strncmp(path, "/youtube/v3/", 12) != 0) {
        http_reply_json_str(req, 404, "{}");
        return;
    }
    const char *name = path + 12;

    const char *want_tok = w->token;
    if (w->split_token_for_subs) {
        want_tok = (strcmp(name, "subscriptions") == 0) ? "access-2" : "access-3";
    }
    char want_auth[128];
    snprintf(want_auth, sizeof want_auth, "Bearer %s", want_tok);
    const char *got_auth = http_req_header(req, "Authorization");
    if (!got_auth || strcmp(got_auth, want_auth) != 0) {
        reply_yt_error(req, 401, "authError");
        return;
    }
    if (w->refuse) {
        reply_yt_error(req, 403, "quotaExceeded");
        return;
    }

    if ((w->broken == 1 && strcmp(name, "playlistItems") == 0) ||
        (w->broken == 2 && strcmp(name, "subscriptions") == 0)) {
        http_reply_json_str(req, 200, w->broken == 1 ? "{\"items\":5}" : "{\"items\":{}}");
        return;
    }

    cJSON *out = NULL;
    if (strcmp(name, "subscriptions") == 0) {
        char *pt = http_req_query_param(req, "pageToken");
        size_t at = pt ? (size_t)atoi(pt) : 0;
        free(pt);
        size_t per = (size_t)(w->page_size > 0 ? w->page_size : 50);
        out = cJSON_CreateObject();
        cJSON *items = cJSON_CreateArray();
        for (size_t i = at; i < w->nsubs && i < at + per; i++) {
            cJSON *it = cJSON_CreateObject();
            cJSON *sn = cJSON_CreateObject();
            cJSON *rid = cJSON_CreateObject();
            cJSON_AddStringToObject(rid, "kind", "youtube#channel");
            cJSON_AddStringToObject(rid, "channelId", w->subs[i]);
            cJSON_AddItemToObject(sn, "resourceId", rid);
            cJSON_AddItemToObject(it, "snippet", sn);
            cJSON_AddItemToArray(items, it);
        }
        cJSON_AddItemToObject(out, "items", items);
        if (at + per < w->nsubs) {
            char next_tok[32];
            snprintf(next_tok, sizeof next_tok, "%zu", at + per);
            cJSON_AddStringToObject(out, "nextPageToken", next_tok);
        }
    } else if (strcmp(name, "playlistItems") == 0) {
        char *pl = http_req_query_param(req, "playlistId");
        char *mr = http_req_query_param(req, "maxResults");
        int maxr = mr ? atoi(mr) : 3;
        free(mr);
        int is_long = pl && strncmp(pl, "UULF", 4) == 0;
        char cid[32] = "";
        if (pl && strlen(pl) > (size_t)(is_long ? 4 : 2)) {
            snprintf(cid, sizeof cid, "UC%s", pl + (is_long ? 4 : 2));
        }
        free(pl);
        MockChannel *c = find_channel(w, cid);
        if (c && c->unreadable) {
            reply_yt_error(req, 403, "playlistItemsNotAccessible");
            return;
        }
        if (!c || (is_long && !c->is_long)) {
            reply_yt_error(req, 404, "playlistNotFound");
            return;
        }
        out = cJSON_CreateObject();
        cJSON *items = cJSON_CreateArray();
        for (size_t i = 0; i < c->nvideos && (int)i < maxr; i++) {
            cJSON *it = cJSON_CreateObject();
            cJSON *cd = cJSON_CreateObject();
            cJSON_AddStringToObject(cd, "videoId", c->videos[i].id);
            char iso[32];
            format_iso_utc(w->base_now - (int64_t)(c->videos[i].hours * (double)HOUR_MS), iso);
            cJSON_AddStringToObject(cd, "videoPublishedAt", iso);
            cJSON_AddItemToObject(it, "contentDetails", cd);
            cJSON_AddItemToArray(items, it);
        }
        cJSON_AddItemToObject(out, "items", items);
    } else if (strcmp(name, "videos") == 0) {
        char *ids = http_req_query_param(req, "id");
        out = cJSON_CreateObject();
        cJSON *items = cJSON_CreateArray();
        for (size_t ci = 0; ci < w->nchannels; ci++) {
            MockChannel *c = &w->channels[ci];
            for (size_t vi = 0; vi < c->nvideos; vi++) {
                MockVideo *v = &c->videos[vi];
                if (v->gone || !ids) continue;
                /* Check exact comma-separated match */
                int matched = 0;
                const char *p = ids;
                while (*p) {
                    const char *cm = strchr(p, ',');
                    size_t len = cm ? (size_t)(cm - p) : strlen(p);
                    if (len == strlen(v->id) && memcmp(p, v->id, len) == 0) { matched = 1; break; }
                    if (!cm) break;
                    p = cm + 1;
                }
                if (!matched) continue;
                cJSON *it = cJSON_CreateObject();
                cJSON_AddStringToObject(it, "id", v->id);
                cJSON *sn = cJSON_CreateObject();
                char def_title[64];
                snprintf(def_title, sizeof def_title, "Video %s", v->id);
                cJSON_AddStringToObject(sn, "title", v->title[0] ? v->title : def_title);
                cJSON_AddStringToObject(sn, "channelTitle", c->title);
                cJSON_AddStringToObject(sn, "description", v->desc);
                cJSON_AddStringToObject(sn, "liveBroadcastContent", v->live[0] ? v->live : "none");
                cJSON *th = cJSON_CreateObject();
                char u1[128], u2[128];
                if (v->custom_thumbs_http_maxres) {
                    snprintf(u1, sizeof u1, "http://i.ytimg.com/vi/%s/maxresdefault.jpg", v->id);
                    snprintf(u2, sizeof u2, "https://i.ytimg.com/vi/%s/hqdefault.jpg", v->id);
                    cJSON *m = cJSON_CreateObject(); cJSON_AddStringToObject(m, "url", u1);
                    cJSON *h = cJSON_CreateObject(); cJSON_AddStringToObject(h, "url", u2);
                    cJSON_AddItemToObject(th, "maxres", m);
                    cJSON_AddItemToObject(th, "high", h);
                } else {
                    snprintf(u1, sizeof u1, "https://i.ytimg.com/vi/%s/default.jpg", v->id);
                    snprintf(u2, sizeof u2, "https://i.ytimg.com/vi/%s/maxresdefault.jpg", v->id);
                    cJSON *d = cJSON_CreateObject(); cJSON_AddStringToObject(d, "url", u1);
                    cJSON *m = cJSON_CreateObject(); cJSON_AddStringToObject(m, "url", u2);
                    cJSON_AddItemToObject(th, "default", d);
                    cJSON_AddItemToObject(th, "maxres", m);
                }
                cJSON_AddItemToObject(sn, "thumbnails", th);
                cJSON_AddItemToObject(it, "snippet", sn);

                cJSON *cd = cJSON_CreateObject();
                char dur[32];
                if (v->live[0]) snprintf(dur, sizeof dur, "P0D");
                else snprintf(dur, sizeof dur, "PT%dM%dS", v->seconds / 60, v->seconds % 60);
                cJSON_AddStringToObject(cd, "duration", dur);
                cJSON_AddItemToObject(it, "contentDetails", cd);
                cJSON_AddItemToArray(items, it);
            }
        }
        free(ids);
        cJSON_AddItemToObject(out, "items", items);
    }

    if (!out) {
        http_reply_json_str(req, 404, "{}");
        return;
    }

    if (w->hold_path[0] && strcmp(path, w->hold_path) == 0 && !w->held_req) {
        char *s = cJSON_PrintUnformatted(out);
        snprintf(w->held_json, sizeof w->held_json, "%s", s ? s : "{}");
        free(s);
        w->held_status = 200;
        w->held_req = req;
        cJSON_Delete(out);
        http_req_hold(req, NULL, NULL);
        return;
    }

    http_reply_json(req, 200, out);
    cJSON_Delete(out);
}

/* ------------------------------------------------------------------ Test harness */

typedef struct {
    cJSON *cfg;
    int locked; /* it can't be written */
    char emitted[32][32];
    size_t nemitted;
    char logs[64][256];
    size_t nlogs;
} YtEnv;

static cJSON *env_read(void *ctx)
{
    YtEnv *e = ctx;
    return cJSON_Duplicate(e->cfg, 1);
}

static int env_write(const cJSON *cfg, void *ctx)
{
    YtEnv *e = ctx;
    if (e->locked) return -1;
    cJSON_Delete(e->cfg);
    e->cfg = cJSON_Duplicate(cfg, 1);
    return 0;
}

static void env_emit(const char *ev, void *ctx)
{
    YtEnv *e = ctx;
    if (e->nemitted < 32) snprintf(e->emitted[e->nemitted++], 32, "%s", ev);
}

static void env_log(const char *line, void *ctx)
{
    YtEnv *e = ctx;
    if (e->nlogs < 64) snprintf(e->logs[e->nlogs++], 256, "%s", line);
}

/* The config, whole: these keys and no others */
static int cfg_is(const YtEnv *e, const char *want)
{
    cJSON *w = cJSON_Parse(want);
    int same = cJSON_Compare(e->cfg, w, 1);
    cJSON_Delete(w);
    return same;
}

#define CLIENT_ONLY "{\"youtubeClientId\":\"" YT_CLIENT "\",\"youtubeClientSecret\":\"GOCSPX-secret\"}"

/* A form (a body or a query) with these fields, and no others */
static int form_is(const char *form, const char *const (*want)[2], size_t n)
{
    size_t fields = *form ? 1 : 0;
    for (const char *p = form; (p = strchr(p, '&')); p++) fields++;
    int same = fields == n;
    for (size_t i = 0; i < n && same; i++) {
        char *v = form_get(form, want[i][0]);
        same = v && !strcmp(v, want[i][1]);
        free(v);
    }
    return same;
}

static int form_has(const char *form, const char *name, const char *want)
{
    char *v = form_get(form, name);
    int same = want ? v && !strcmp(v, want) : !v;
    free(v);
    return same;
}

static int by_string(const void *a, const void *b)
{
    return strcmp(*(const char *const *)a, *(const char *const *)b);
}

/* The playlists asked for since a hit, sorted and joined */
static void lists_since(const MockGoogle *w, size_t start, char *out, size_t size)
{
    char *ids[256];
    size_t n = 0;
    for (size_t i = start; i < w->nhits && n < 256; i++) {
        if (strcmp(w->hits[i].path, "/youtube/v3/playlistItems") == 0) ids[n++] = form_get(w->hits[i].query, "playlistId");
    }
    qsort(ids, n, sizeof ids[0], by_string);
    out[0] = '\0';
    for (size_t i = 0; i < n; i++) {
        size_t len = strlen(out);
        snprintf(out + len, size - len, "%s%s", i ? "," : "", ids[i] ? ids[i] : "");
        free(ids[i]);
    }
}

/* A shelf's ids, in order, joined */
static const char *ids_of(const cJSON *shelf)
{
    static char out[1024];
    const cJSON *it;
    out[0] = '\0';
    cJSON_ArrayForEach(it, cJSON_GetObjectItemCaseSensitive(shelf, "items")) {
        size_t len = strlen(out);
        snprintf(out + len, sizeof out - len, "%s%s", len ? "," : "", jstr(it, "id"));
    }
    return out;
}

static int has_log(const YtEnv *e, const char *exact)
{
    for (size_t i = 0; i < e->nlogs; i++) {
        if (strcmp(e->logs[i], exact) == 0) return 1;
    }
    return 0;
}

static YouTube *make_yt(Loop *loop, WorkPool *work, YtEnv *e, int signed_in, int64_t expires_at)
{
    memset(e, 0, sizeof *e);
    e->cfg = cJSON_CreateObject();
    if (signed_in) {
        cJSON_AddStringToObject(e->cfg, "youtubeClientId", YT_CLIENT);
        cJSON_AddStringToObject(e->cfg, "youtubeClientSecret", "GOCSPX-secret");
        cJSON_AddStringToObject(e->cfg, "youtubeAccess", "access-1");
        cJSON_AddStringToObject(e->cfg, "youtubeRefresh", "refresh-1");
        cJSON_AddNumberToObject(e->cfg, "youtubeExpires", (double)expires_at);
    }
    YouTubeOpts opts = {
        .loop = loop, .work = work,
        .read_config = env_read, .write_config = env_write,
        .emit = env_emit, .log = env_log, .cb_ctx = e
    };
    return youtube_new(&opts);
}

typedef struct {
    int done;
    cJSON *json;
} AsyncJson;

static void on_async_json(cJSON *j, void *ctx)
{
    AsyncJson *a = ctx;
    a->json = j;
    a->done = 1;
}

static cJSON *signed_out(YouTube *yt)
{
    LangProblem *err = NULL;
    cJSON *st = youtube_disconnect(yt, &err);
    CHECK(st && !err, "signed out");
    problem_free(err);
    return st;
}

static cJSON *start_device_sync(Loop *loop, YouTube *yt)
{
    AsyncJson a = { 0 };
    youtube_start_device(yt, on_async_json, &a);
    int64_t end = monotonic_ms() + 5000;
    while (!a.done && monotonic_ms() < end) loop_step(loop, 15);
    CHECK(a.done, "start_device completed");
    return a.json;
}

static cJSON *featured_sync(Loop *loop, YouTube *yt, const char *app_id)
{
    AsyncJson a = { 0 };
    youtube_featured(yt, app_id, on_async_json, &a);
    int64_t end = monotonic_ms() + 10000;
    while (!a.done && monotonic_ms() < end) loop_step(loop, 15);
    CHECK(a.done, "youtube_featured completed");
    return a.json;
}

static void pump_ms(Loop *loop, int ms)
{
    int64_t end = monotonic_ms() + ms;
    while (monotonic_ms() < end) loop_step(loop, 15);
}

int main(void)
{
    lang_clear();
    Loop *loop = loop_new();
    WorkPool *work = work_pool_new(loop, 16);
    MockGoogle w = { 0 };
    mock_world_reset(&w);
    HttpServer *srv = http_server_start(loop, "127.0.0.1", 0, google_handler, &w);
    CHECK(srv != NULL, "mock Google server started");

    int port = http_server_port(srv);
    char oauth_url[128], api_url[128];
    snprintf(oauth_url, sizeof oauth_url, "http://127.0.0.1:%d", port);
    snprintf(api_url, sizeof api_url, "http://127.0.0.1:%d/youtube/v3", port);
    setenv("HOMEPLUS_GOOGLE_OAUTH", oauth_url, 1);
    setenv("HOMEPLUS_YOUTUBE_API", api_url, 1);

    /* 1. signing in shows Google's code and asks only to read; secret goes to /token alone */
    {
        mock_world_reset(&w);
        w.token_mode = 1;
        YtEnv e;
        YouTube *yt = make_yt(loop, work, &e, 0, 0);
        cJSON *st = youtube_status(yt);
        CHECK(cJSON_IsFalse(cJSON_GetObjectItemCaseSensitive(st, "configured")), "not configured");
        CHECK(cJSON_IsFalse(cJSON_GetObjectItemCaseSensitive(st, "connected")), "not connected");
        CHECK(cJSON_IsNull(cJSON_GetObjectItemCaseSensitive(st, "pending")), "pending null");
        SAME(jstr(st, "error"), "", "no error");
        cJSON_Delete(st);

        LangProblem *err = NULL;
        cJSON_Delete(youtube_setup(yt, " " YT_CLIENT " ", " GOCSPX-secret ", &err));
        CHECK(err == NULL, "setup ok");

        size_t start = w.nhits;
        st = start_device_sync(loop, yt);
        CHECK(cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(st, "configured")), "configured");
        cJSON *pend = cJSON_GetObjectItemCaseSensitive(st, "pending");
        SAME(jstr(pend, "code"), "WXYZ-ABCD", "user_code");
        SAME(jstr(pend, "url"), "google.com/device", "stripped url");
        CHECK(cJSON_IsFalse(cJSON_GetObjectItemCaseSensitive(st, "connected")) && !*jstr(st, "error"),
              "not connected yet, and nothing wrong");
        cJSON_Delete(st);

        int64_t end = monotonic_ms() + 3000;
        while (monotonic_ms() < end) {
            st = youtube_status(yt);
            int conn = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(st, "connected"));
            cJSON_Delete(st);
            if (conn) break;
            loop_step(loop, 15);
        }
        st = youtube_status(yt);
        CHECK(cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(st, "connected")), "connected after poll");
        CHECK(cJSON_IsNull(cJSON_GetObjectItemCaseSensitive(st, "pending")), "pending cleared");
        cJSON_Delete(st);

        CHECK(count_since(&w, start, "/device/code") == 1, "1 device/code");
        CHECK(count_since(&w, start, "/token") == 3, "3 token polls");
        static const char *const code_form[][2] = { { "client_id", YT_CLIENT }, { "scope", YT_SCOPE } };
        static const char *const poll_form[][2] = {
            { "client_id", YT_CLIENT }, { "client_secret", "GOCSPX-secret" }, { "device_code", "device-1" },
            { "grant_type", "urn:ietf:params:oauth:grant-type:device_code" } };
        for (size_t i = start; i < w.nhits; i++) {
            if (strcmp(w.hits[i].path, "/device/code") == 0) {
                CHECK(form_is(w.hits[i].body, code_form, 2), "asks only to read: %s", w.hits[i].body);
            } else if (strcmp(w.hits[i].path, "/token") == 0) {
                CHECK(form_is(w.hits[i].body, poll_form, 4), "the poll: %s", w.hits[i].body);
            }
        }
        double expires = cJSON_GetNumberValue(cJSON_GetObjectItemCaseSensitive(e.cfg, "youtubeExpires"));
        double late = expires - (double)(clock_now_ms() + 3599 * 1000);
        CHECK(late > -5000 && late < 5000, "expires in 3599 s (%.0f ms off)", late);
        SAME(jstr(e.cfg, "youtubeAccess"), "access-1", "access saved");
        SAME(jstr(e.cfg, "youtubeRefresh"), "refresh-1", "refresh saved");

        end = monotonic_ms() + 3000;
        while (count_since(&w, start, "/youtube/v3/subscriptions") == 0 && monotonic_ms() < end) {
            loop_step(loop, 15);
        }
        CHECK(count_since(&w, start, "/youtube/v3/subscriptions") >= 1, "first list fetched at once");

        for (size_t i = start; i < w.nhits; i++) {
            if (strcmp(w.hits[i].path, "/token") != 0) {
                CHECK(strstr(w.hits[i].body, "GOCSPX-secret") == NULL &&
                      strstr(w.hits[i].query, "GOCSPX-secret") == NULL &&
                      strstr(w.hits[i].auth, "GOCSPX-secret") == NULL,
                      "secret never sent outside /token (%s)", w.hits[i].path);
            } else {
                char *gt = form_get(w.hits[i].body, "grant_type");
                SAME(gt, "urn:ietf:params:oauth:grant-type:device_code", "device grant_type");
                free(gt);
            }
        }
        youtube_free(yt);
        cJSON_Delete(e.cfg);
    }

    /* 2. a no on the phone, wrong client/secret, rate limit, or expired code */
    {
        struct {
            int at_token;
            int status;
            const char *json;
            const char *want_err;
        } cases[6] = {
            { 1, 403, "{\"error\":\"access_denied\"}",
              "You said no on your phone, so YouTube isn\xE2\x80\x99t connected" },
            { 1, 401, "{\"error\":\"invalid_client\"}",
              "Google didn\xE2\x80\x99t take the client\xE2\x80\x99s secret. Paste it again on the keys page" },
            { 1, 400, "{\"error\":\"expired_token\"}", "" },
            { 0, 401, "{\"error\":\"invalid_client\"}",
              "Google doesn\xE2\x80\x99t know that client. It must be a \xE2\x80\x9CTVs and Limited Input devices\xE2\x80\x9D client" },
            { 0, 400, "{\"error\":\"invalid_scope\"}",
              "That client can\xE2\x80\x99t sign in on a TV. Make it a \xE2\x80\x9CTVs and Limited Input devices\xE2\x80\x9D client" },
            { 0, 403, "{\"error_code\":\"rate_limit_exceeded\"}",
              "Google has had too many sign-ins from this client. Try again later" }
        };
        for (int i = 0; i < 6; i++) {
            mock_world_reset(&w);
            if (cases[i].at_token) {
                w.token_mode = 0;
                w.token_status = cases[i].status;
                snprintf(w.token_json, sizeof w.token_json, "%s", cases[i].json);
            } else {
                w.device_status = cases[i].status;
                snprintf(w.device_json, sizeof w.device_json, "%s", cases[i].json);
            }
            YtEnv e;
            YouTube *yt = make_yt(loop, work, &e, 0, 0);
            cJSON_AddStringToObject(e.cfg, "youtubeClientId", YT_CLIENT);
            cJSON_AddStringToObject(e.cfg, "youtubeClientSecret", "GOCSPX-secret");

            cJSON *shown = start_device_sync(loop, yt);
            if (cases[i].at_token) {
                SAME(jstr(cJSON_GetObjectItemCaseSensitive(shown, "pending"), "code"), "WXYZ-ABCD", "pending code");
                int64_t end = monotonic_ms() + 3000;
                while (monotonic_ms() < end) {
                    cJSON *s = youtube_status(yt);
                    int done = cJSON_IsNull(cJSON_GetObjectItemCaseSensitive(s, "pending"));
                    cJSON_Delete(s);
                    if (done) break;
                    loop_step(loop, 15);
                }
            }
            cJSON_Delete(shown);
            cJSON *st = youtube_status(yt);
            CHECK(cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(st, "configured")), "case %d configured", i);
            CHECK(cJSON_IsFalse(cJSON_GetObjectItemCaseSensitive(st, "connected")), "case %d not connected", i);
            CHECK(cJSON_IsNull(cJSON_GetObjectItemCaseSensitive(st, "pending")), "case %d pending null", i);
            SAME(jstr(st, "error"), cases[i].want_err, "refusal error message");
            CHECK(!cJSON_GetObjectItemCaseSensitive(e.cfg, "youtubeAccess"), "case %d no token", i);
            cJSON_Delete(st);
            youtube_free(yt);
            cJSON_Delete(e.cfg);
        }
    }

    /* 3. without a client there's no sign-in to start, nothing is asked of Google */
    {
        mock_world_reset(&w);
        YtEnv e;
        YouTube *yt = make_yt(loop, work, &e, 0, 0);
        size_t start = w.nhits;
        cJSON *st = start_device_sync(loop, yt);
        SAME(jstr(st, "error"), "YouTube isn\xE2\x80\x99t set up: add its client on the keys page first", "unconfigured error");
        CHECK(cJSON_IsFalse(cJSON_GetObjectItemCaseSensitive(st, "configured")) &&
              cJSON_IsFalse(cJSON_GetObjectItemCaseSensitive(st, "connected")) &&
              cJSON_IsNull(cJSON_GetObjectItemCaseSensitive(st, "pending")), "nothing under way");
        cJSON_Delete(st);
        CHECK(featured_sync(loop, yt, YT_APP_ID) == NULL, "featured NULL");
        CHECK(w.nhits == start, "no requests without client");
        youtube_free(yt);
        cJSON_Delete(e.cfg);
    }

    /* 4. Top Shelf is newest long videos from subscriptions, newest first */
    {
        mock_world_reset(&w);
        char ca[32], cb[32], cc[32];
        make_chan_id('a', ca);
        make_chan_id('b', cb);
        make_chan_id('c', cc);
        w.page_size = 2;
        snprintf(w.subs[0], 32, "%s", ca);
        snprintf(w.subs[1], 32, "not-a-channel");
        snprintf(w.subs[2], 32, "%s", cb);
        snprintf(w.subs[3], 32, "%s", ca);
        snprintf(w.subs[4], 32, "%s", cc);
        w.nsubs = 5;

        w.nchannels = 3;
        snprintf(w.channels[0].id, 32, "%s", ca);
        snprintf(w.channels[0].title, 64, "Channel A");
        w.channels[0].is_long = 1;
        w.channels[0].nvideos = 4;
        snprintf(w.channels[0].videos[0].id, 16, "aaaaaaaaaa1");
        w.channels[0].videos[0].hours = 3; w.channels[0].videos[0].seconds = 754;
        snprintf(w.channels[0].videos[0].title, 128, "How Stars Die");
        snprintf(w.channels[0].videos[0].desc, 512,
                 "Every star ends.\nhttps://example.com/sources\n#space #stars\n00:00 Intro\n02:10 Red giants\nHere is how.");
        snprintf(w.channels[0].videos[1].id, 16, "aaaaaaaaaa2");
        w.channels[0].videos[1].hours = 30; w.channels[0].videos[1].seconds = 45;
        snprintf(w.channels[0].videos[2].id, 16, "aaaaaaaaaa3");
        w.channels[0].videos[2].hours = 50; w.channels[0].videos[2].seconds = 3725;
        snprintf(w.channels[0].videos[3].id, 16, "aaaaaaaaaa4");
        w.channels[0].videos[3].hours = 60; w.channels[0].videos[3].seconds = 900;

        snprintf(w.channels[1].id, 32, "%s", cb);
        snprintf(w.channels[1].title, 64, "Channel B");
        w.channels[1].is_long = 0;
        w.channels[1].nvideos = 3;
        snprintf(w.channels[1].videos[0].id, 16, "bbbbbbbbbb1");
        w.channels[1].videos[0].hours = 0.5; snprintf(w.channels[1].videos[0].live, 16, "live");
        snprintf(w.channels[1].videos[1].id, 16, "bbbbbbbbbb2");
        w.channels[1].videos[1].hours = 1; w.channels[1].videos[1].seconds = 170;
        snprintf(w.channels[1].videos[2].id, 16, "bbbbbbbbbb3");
        w.channels[1].videos[2].hours = 2; w.channels[1].videos[2].seconds = 240;

        snprintf(w.channels[2].id, 32, "%s", cc);
        snprintf(w.channels[2].title, 64, "Channel C");
        w.channels[2].is_long = 1;
        w.channels[2].nvideos = 3;
        snprintf(w.channels[2].videos[0].id, 16, "cccccccccc1");
        w.channels[2].videos[0].hours = 0.2; snprintf(w.channels[2].videos[0].live, 16, "upcoming");
        snprintf(w.channels[2].videos[1].id, 16, "cccccccccc2");
        w.channels[2].videos[1].hours = 4; w.channels[2].videos[1].seconds = 1800;
        w.channels[2].videos[1].custom_thumbs_http_maxres = 1;
        snprintf(w.channels[2].videos[2].id, 16, "cccccccccc3");
        w.channels[2].videos[2].hours = 5; w.channels[2].videos[2].seconds = 600;
        w.channels[2].videos[2].gone = 1;

        YtEnv e;
        YouTube *yt = make_yt(loop, work, &e, 1, clock_now_ms() + HOUR_MS);
        size_t start = w.nhits;
        cJSON *shelf = featured_sync(loop, yt, YT_APP_ID);
        CHECK(shelf != NULL, "shelf returned");
        SAME(jstr(shelf, "kind"), "subscriptions", "kind");
        SAME(jstr(shelf, "provider"), "", "provider");
        cJSON *items = cJSON_GetObjectItemCaseSensitive(shelf, "items");
        CHECK(cJSON_GetArraySize(items) == 4, "4 filtered videos");
        SAME(jstr(cJSON_GetArrayItem(items, 0), "id"), "yt:bbbbbbbbbb3", "item 0");
        SAME(jstr(cJSON_GetArrayItem(items, 1), "id"), "yt:aaaaaaaaaa1", "item 1");
        SAME(jstr(cJSON_GetArrayItem(items, 2), "id"), "yt:cccccccccc2", "item 2");
        SAME(jstr(cJSON_GetArrayItem(items, 3), "id"), "yt:aaaaaaaaaa3", "item 3");

        cJSON *it1 = cJSON_GetArrayItem(items, 1);
        SAME(jstr(it1, "name"), "How Stars Die", "it1 name");
        SAME(jstr(it1, "genre"), "Channel A", "it1 channel");
        SAME(jstr(it1, "overview"), "Every star ends. Here is how.", "it1 blurb");
        SAME(jstr(it1, "note"), "13 min  \xC2\xB7  3 hours ago", "it1 note");
        SAME(jstr(it1, "background"), "https://i.ytimg.com/vi/aaaaaaaaaa1/maxresdefault.jpg", "it1 bg");
        SAME(jstr(cJSON_GetArrayItem(items, 0), "note"), "4 min  \xC2\xB7  2 hours ago", "it0 note");
        SAME(jstr(cJSON_GetArrayItem(items, 2), "background"),
             "https://i.ytimg.com/vi/cccccccccc2/hqdefault.jpg", "https thumbnails only");
        SAME(jstr(cJSON_GetArrayItem(items, 3), "note"), "1 hr 2 min  \xC2\xB7  2 days ago", "it3 note");
        CHECK(e.nemitted == 1 && strcmp(e.emitted[0], "featured") == 0, "emitted featured");
        CHECK(count_since(&w, start, "/youtube/v3/subscriptions") == 3, "3 sub pages");
        CHECK(count_since(&w, start, "/youtube/v3/playlistItems") == 4, "UULF a, UULF b, UU b, UULF c");
        CHECK(count_since(&w, start, "/youtube/v3/videos") == 1, "1 videos batch");
        cJSON *whole = cJSON_Parse("{\"id\":\"yt:aaaaaaaaaa1\",\"name\":\"How Stars Die\",\"type\":\"\","
            "\"genre\":\"Channel A\",\"year\":0,\"rating\":0,\"overview\":\"Every star ends. Here is how.\","
            "\"note\":\"13 min  \xC2\xB7  3 hours ago\","
            "\"background\":\"https://i.ytimg.com/vi/aaaaaaaaaa1/maxresdefault.jpg\",\"logo\":\"\"}");
        CHECK(cJSON_Compare(it1, whole, 1), "a title, with these fields and no others");
        cJSON_Delete(whole);
        char asked_lists[1024], pages[64] = "";
        lists_since(&w, start, asked_lists, sizeof asked_lists);
        SAME(asked_lists, "UULFaaaaaaaaaaaaaaaaaaaaaa,UULFbbbbbbbbbbbbbbbbbbbbbb,UULFcccccccccccccccccccccc,"
             "UUbbbbbbbbbbbbbbbbbbbbbb", "the lists asked for");
        for (size_t i = start; i < w.nhits; i++) {
            const Hit *h = &w.hits[i];
            SAME(h->auth, "Bearer access-1", "every request with the token");
            if (strcmp(h->path, "/youtube/v3/subscriptions") == 0) {
                char *token = form_get(h->query, "pageToken");
                snprintf(pages + strlen(pages), sizeof pages - strlen(pages), "[%s]", token ? token : "none");
                free(token);
                CHECK(form_has(h->query, "part", "snippet") && form_has(h->query, "mine", "true") &&
                      form_has(h->query, "maxResults", "50"), "the subscriptions' query: %s", h->query);
            } else if (strcmp(h->path, "/youtube/v3/playlistItems") == 0) {
                CHECK(form_has(h->query, "part", "contentDetails") && form_has(h->query, "maxResults", "3"),
                      "a list's query: %s", h->query);
            } else if (strcmp(h->path, "/youtube/v3/videos") == 0) {
                CHECK(form_has(h->query, "part", "snippet,contentDetails") &&
                      form_has(h->query, "id", "cccccccccc1,bbbbbbbbbb1,bbbbbbbbbb2,bbbbbbbbbb3,aaaaaaaaaa1,"
                               "cccccccccc2,cccccccccc3,aaaaaaaaaa2,aaaaaaaaaa3"),
                      "the videos' query, newest first: %s", h->query);
            }
        }
        SAME(pages, "[none][2][4]", "the pages of subscriptions");
        CHECK(featured_sync(loop, yt, "netflix") == NULL, "only YouTube app");
        cJSON_Delete(shelf);
        youtube_free(yt);
        cJSON_Delete(e.cfg);
    }

    /* 5. at most 15 videos, from the first 200 channels */
    {
        mock_world_reset(&w);
        w.nsubs = 205;
        w.nchannels = 205;
        for (int i = 0; i < 205; i++) {
            snprintf(w.subs[i], 32, "UC%022d", i);
            snprintf(w.channels[i].id, 32, "UC%022d", i);
            snprintf(w.channels[i].title, 64, "Channel %d", i);
            w.channels[i].is_long = 1;
            w.channels[i].nvideos = 1;
            snprintf(w.channels[i].videos[0].id, 16, "v%010d", i);
            w.channels[i].videos[0].hours = (double)(i + 1);
            w.channels[i].videos[0].seconds = 600;
        }
        YtEnv e;
        YouTube *yt = make_yt(loop, work, &e, 1, clock_now_ms() + HOUR_MS);
        size_t start = w.nhits;
        cJSON_Delete(featured_sync(loop, yt, YT_APP_ID));
        int64_t end = monotonic_ms() + 15000;
        while (e.nemitted == 0 && monotonic_ms() < end) loop_step(loop, 15);
        CHECK(e.nemitted == 1, "200-channel feed finished");
        cJSON *shelf = featured_sync(loop, yt, YT_APP_ID);
        cJSON *items = cJSON_GetObjectItemCaseSensitive(shelf, "items");
        CHECK(cJSON_GetArraySize(items) == 15, "capped at 15 videos");
        SAME(jstr(cJSON_GetArrayItem(items, 0), "id"), "yt:v0000000000", "newest first");
        SAME(jstr(cJSON_GetArrayItem(items, 14), "id"), "yt:v0000000014", "15th video");
        char fifteen[512] = "";
        for (int i = 0; i < 15; i++) {
            snprintf(fifteen + strlen(fifteen), sizeof fifteen - strlen(fifteen), "%syt:v%010d", i ? "," : "", i);
        }
        SAME(ids_of(shelf), fifteen, "the 15 newest, in order");
        for (size_t i = start; i < w.nhits; i++) {
            if (strcmp(w.hits[i].path, "/youtube/v3/videos") != 0) continue;
            char *asked = form_get(w.hits[i].query, "id");
            size_t n = asked && *asked ? 1 : 0;
            for (const char *c = asked; c && (c = strchr(c, ',')); c++) n++;
            CHECK(n == 50, "the 50 newest asked about (%zu)", n);
            free(asked);
            break;
        }
        cJSON_Delete(shelf);
        CHECK(count_since(&w, start, "/youtube/v3/subscriptions") == 4, "4 sub pages for 200 cap");
        CHECK(count_since(&w, start, "/youtube/v3/playlistItems") == 200, "200 channels fetched");
        youtube_free(yt);
        cJSON_Delete(e.cfg);
    }

    /* 6. a channel whose lists can't be read is passed over */
    {
        mock_world_reset(&w);
        char ca[32], cb[32];
        make_chan_id('a', ca);
        make_chan_id('b', cb);
        snprintf(w.subs[0], 32, "%s", cb);
        snprintf(w.subs[1], 32, "%s", ca);
        w.nsubs = 2;
        w.nchannels = 2;
        snprintf(w.channels[0].id, 32, "%s", ca);
        snprintf(w.channels[0].title, 64, "Channel A");
        w.channels[0].is_long = 1; w.channels[0].nvideos = 1;
        snprintf(w.channels[0].videos[0].id, 16, "aaaaaaaaaa1");
        w.channels[0].videos[0].hours = 1; w.channels[0].videos[0].seconds = 600;
        snprintf(w.channels[1].id, 32, "%s", cb);
        snprintf(w.channels[1].title, 64, "Channel B");
        w.channels[1].is_long = 1; w.channels[1].unreadable = 1; w.channels[1].nvideos = 1;
        snprintf(w.channels[1].videos[0].id, 16, "bbbbbbbbbb1");
        w.channels[1].videos[0].hours = 0.5; w.channels[1].videos[0].seconds = 600;

        YtEnv e;
        YouTube *yt = make_yt(loop, work, &e, 1, clock_now_ms() + HOUR_MS);
        size_t start = w.nhits;
        cJSON *shelf = featured_sync(loop, yt, YT_APP_ID);
        cJSON *items = cJSON_GetObjectItemCaseSensitive(shelf, "items");
        CHECK(cJSON_GetArraySize(items) == 1, "only readable channel");
        SAME(jstr(cJSON_GetArrayItem(items, 0), "id"), "yt:aaaaaaaaaa1", "Channel A kept");
        CHECK(count_since(&w, start, "/youtube/v3/playlistItems") == 3, "UULF a, UULF b, UU b");
        char asked_lists[256];
        lists_since(&w, start, asked_lists, sizeof asked_lists);
        SAME(asked_lists, "UULFaaaaaaaaaaaaaaaaaaaaaa,UULFbbbbbbbbbbbbbbbbbbbbbb,UUbbbbbbbbbbbbbbbbbbbbbb", "those three");
        cJSON_Delete(shelf);
        youtube_free(yt);
        cJSON_Delete(e.cfg);
    }

    /* 7. next list waits for what the last one cost (adaptive daily quota TTL) */
    {
        mock_world_reset(&w);
        w.nsubs = 100;
        w.nchannels = 100;
        for (int i = 0; i < 100; i++) {
            snprintf(w.subs[i], 32, "UC%022d", i);
            snprintf(w.channels[i].id, 32, "UC%022d", i);
            snprintf(w.channels[i].title, 64, "Channel %d", i);
            w.channels[i].is_long = 0;
            w.channels[i].nvideos = 1;
            snprintf(w.channels[i].videos[0].id, 16, "v%010d", i);
            w.channels[i].videos[0].hours = (double)(i + 1);
            w.channels[i].videos[0].seconds = 600;
        }
        g_clock_offset_ms = 0;
        util_set_clock_fn(mock_clock_ms);
        YtEnv e;
        YouTube *yt = make_yt(loop, work, &e, 1, clock_now_ms() + 24 * HOUR_MS);
        size_t start = w.nhits;
        cJSON_Delete(featured_sync(loop, yt, YT_APP_ID));
        int64_t end = monotonic_ms() + 15000;
        while (e.nemitted == 0 && monotonic_ms() < end) loop_step(loop, 15);
        CHECK(count_since(&w, start, "/youtube/v3/playlistItems") == 200, "200 playlist fetches");
        CHECK(has_log(&e, "youtube: 15 videos from 100 channels (203 units)"), "logged 203 units");

        g_clock_offset_ms = 40 * MIN_MS;
        cJSON_Delete(featured_sync(loop, yt, YT_APP_ID));
        pump_ms(loop, 200);
        CHECK(count_since(&w, start, "/youtube/v3/playlistItems") == 200, "kept past 30m (needs 42m)");

        g_clock_offset_ms = 43 * MIN_MS;
        cJSON_Delete(featured_sync(loop, yt, YT_APP_ID));
        end = monotonic_ms() + 15000;
        while (!has_log(&e, "youtube: 15 videos from 100 channels (201 units)") && monotonic_ms() < end) {
            loop_step(loop, 15);
        }
        CHECK(has_log(&e, "youtube: 15 videos from 100 channels (201 units)"), "refreshed at 43m using cached subs");
        CHECK(count_since(&w, start, "/youtube/v3/playlistItems") == 400, "400 total playlist fetches");

        util_set_clock_fn(NULL);
        g_clock_offset_ms = 0;
        youtube_free(yt);
        cJSON_Delete(e.cfg);
    }

    /* 8. list kept till old, shown while next comes, kept while YouTube refuses */
    {
        mock_world_reset(&w);
        char ca[32];
        make_chan_id('a', ca);
        snprintf(w.subs[0], 32, "%s", ca);
        w.nsubs = 1; w.nchannels = 1;
        snprintf(w.channels[0].id, 32, "%s", ca);
        snprintf(w.channels[0].title, 64, "Channel A");
        w.channels[0].is_long = 1; w.channels[0].nvideos = 1;
        snprintf(w.channels[0].videos[0].id, 16, "aaaaaaaaaa1");
        w.channels[0].videos[0].hours = 1; w.channels[0].videos[0].seconds = 600;

        g_clock_offset_ms = 0;
        util_set_clock_fn(mock_clock_ms);
        YtEnv e;
        YouTube *yt = make_yt(loop, work, &e, 1, clock_now_ms() + 24 * HOUR_MS);
        size_t start = w.nhits;

        cJSON *s = featured_sync(loop, yt, YT_APP_ID);
        SAME(jstr(cJSON_GetArrayItem(cJSON_GetObjectItemCaseSensitive(s, "items"), 0), "id"), "yt:aaaaaaaaaa1", "initial");
        cJSON_Delete(s);
        size_t first = count_yt_since(&w, start);

        g_clock_offset_ms = 29 * MIN_MS;
        s = featured_sync(loop, yt, YT_APP_ID);
        SAME(ids_of(s), "yt:aaaaaaaaaa1", "the same list at 29m");
        cJSON_Delete(s);
        pump_ms(loop, 150);
        CHECK(count_yt_since(&w, start) == first, "under 30m kept");

        /* Add new video */
        w.channels[0].videos[1] = w.channels[0].videos[0];
        snprintf(w.channels[0].videos[0].id, 16, "aaaaaaaaaa0");
        w.channels[0].videos[0].hours = 0; w.channels[0].videos[0].seconds = 900;
        w.channels[0].nvideos = 2;

        g_clock_offset_ms = 31 * MIN_MS;
        s = featured_sync(loop, yt, YT_APP_ID);
        CHECK(cJSON_GetArraySize(cJSON_GetObjectItemCaseSensitive(s, "items")) == 1, "old list served while refreshing");
        SAME(ids_of(s), "yt:aaaaaaaaaa1", "the old one");
        cJSON_Delete(s);
        int64_t end = monotonic_ms() + 3000;
        while (e.nemitted < 2 && monotonic_ms() < end) loop_step(loop, 15);
        CHECK(e.nemitted == 2, "new list announced");
        s = featured_sync(loop, yt, YT_APP_ID);
        CHECK(cJSON_GetArraySize(cJSON_GetObjectItemCaseSensitive(s, "items")) == 2, "new list now served");
        SAME(ids_of(s), "yt:aaaaaaaaaa0,yt:aaaaaaaaaa1", "the new one, newest first");
        cJSON_Delete(s);
        CHECK(count_since(&w, start, "/youtube/v3/subscriptions") == 1, "subs kept for 6h");

        w.refuse = 1;
        g_clock_offset_ms = 62 * MIN_MS;
        s = featured_sync(loop, yt, YT_APP_ID);
        CHECK(cJSON_GetArraySize(cJSON_GetObjectItemCaseSensitive(s, "items")) == 2, "old list kept on refusal");
        SAME(ids_of(s), "yt:aaaaaaaaaa0,yt:aaaaaaaaaa1", "the last one");
        cJSON_Delete(s);
        end = monotonic_ms() + 3000;
        while (!has_log(&e, "youtube: list not updated: YouTube playlistItems: 403 quotaExceeded") &&
               monotonic_ms() < end) loop_step(loop, 15);
        CHECK(has_log(&e, "youtube: list not updated: YouTube playlistItems: 403 quotaExceeded"), "refusal logged");
        size_t refused = count_yt_since(&w, start);

        g_clock_offset_ms = 70 * MIN_MS;
        s = featured_sync(loop, yt, YT_APP_ID);
        SAME(ids_of(s), "yt:aaaaaaaaaa0,yt:aaaaaaaaaa1", "still the last one");
        cJSON_Delete(s);
        pump_ms(loop, 150);
        CHECK(count_yt_since(&w, start) == refused, "no retry within 10m of refusal");

        w.refuse = 0;
        g_clock_offset_ms = 73 * MIN_MS;
        cJSON_Delete(featured_sync(loop, yt, YT_APP_ID));
        end = monotonic_ms() + 3000;
        while (count_yt_since(&w, start) <= refused && monotonic_ms() < end) loop_step(loop, 15);
        CHECK(count_yt_since(&w, start) > refused, "retried after 10m");
        pump_ms(loop, 150);
        CHECK(e.nemitted == 2, "unchanged list does not re-emit");
        SAME(e.emitted[0], "featured", "the first announcement");
        SAME(e.emitted[1], "featured", "the second");

        util_set_clock_fn(NULL);
        g_clock_offset_ms = 0;
        youtube_free(yt);
        cJSON_Delete(e.cfg);
    }

    /* 8b. nobody at Google answers (the TV's network isn't up yet): that has cost nothing, so the list is asked for again
     * as soon as it's wanted. Once Google has said something it may have, and the ten minutes are kept */
    {
        static const struct { const char *cut, *token; int64_t good_for; int rests; } GONE[] = {
            { "/", "", HOUR_MS, 0 },                                /* the network */
            { "/token", "", 0, 0 },                                 /* as the sign-in is renewed */
            { "/youtube/v3/videos", "", HOUR_MS, 1 },               /* halfway */
            { "/youtube/v3/", "{\"error\":\"backend_error\"}", 0, 1 }, /* the renewal is answered, with no */
        };
        for (size_t i = 0; i < sizeof GONE / sizeof *GONE; i++) {
            mock_world_reset(&w);
            make_chan_id('a', w.subs[0]);
            w.nsubs = 1;
            w.nchannels = 1;
            snprintf(w.channels[0].id, 32, "%s", w.subs[0]);
            w.channels[0].is_long = 1; w.channels[0].nvideos = 1;
            snprintf(w.channels[0].videos[0].id, 16, "aaaaaaaaaa1");
            w.channels[0].videos[0].hours = 1; w.channels[0].videos[0].seconds = 600;
            w.cut = GONE[i].cut;
            if (*GONE[i].token) w.token_status = 500, snprintf(w.token_json, sizeof w.token_json, "%s", GONE[i].token);
            YtEnv e;
            YouTube *yt = make_yt(loop, work, &e, 1, GONE[i].good_for ? clock_now_ms() + GONE[i].good_for : 0);
            cJSON *s = featured_sync(loop, yt, YT_APP_ID);
            CHECK(s == NULL && youtube_expected(yt, YT_APP_ID), "gone %zu: none yet, and one is still to come", i);
            cJSON_Delete(s);
            w.cut = NULL;
            w.token_mode = 2;
            s = featured_sync(loop, yt, YT_APP_ID);
            if (GONE[i].rests) CHECK(s == NULL, "gone %zu: it rests", i);
            else SAME(ids_of(s), "yt:aaaaaaaaaa1", "asked for again at once");
            cJSON_Delete(s);
            youtube_free(yt);
            cJSON_Delete(e.cfg);
        }
    }

    /* 9. expired token renewed, and early 401 renewed once for all concurrent requests */
    {
        mock_world_reset(&w);
        w.nsubs = 6; w.nchannels = 6;
        for (int i = 0; i < 6; i++) {
            make_chan_id((char)('a' + i), w.subs[i]);
            make_chan_id((char)('a' + i), w.channels[i].id);
            snprintf(w.channels[i].title, 64, "Channel %d", i);
            w.channels[i].is_long = 1; w.channels[i].nvideos = 1;
            snprintf(w.channels[i].videos[0].id, 16, "video00000%c", '0' + i);
            w.channels[i].videos[0].hours = (double)(i + 1);
            w.channels[i].videos[0].seconds = 600;
        }
        w.split_token_for_subs = 1;
        w.token_mode = 2;
        w.token_issued = 1;

        YtEnv e;
        YouTube *yt = make_yt(loop, work, &e, 1, clock_now_ms() - 1000);
        size_t start = w.nhits;
        cJSON *shelf = featured_sync(loop, yt, YT_APP_ID);
        CHECK(cJSON_GetArraySize(cJSON_GetObjectItemCaseSensitive(shelf, "items")) == 6, "all 6 videos fetched");
        cJSON_Delete(shelf);
        CHECK(count_since(&w, start, "/token") == 2, "exactly 2 renewals (expired + 401 burst)");
        static const char *const renewal[][2] = {
            { "client_id", YT_CLIENT }, { "client_secret", "GOCSPX-secret" }, { "refresh_token", "refresh-1" },
            { "grant_type", "refresh_token" } };
        for (size_t i = start; i < w.nhits; i++) {
            if (strcmp(w.hits[i].path, "/token") == 0) {
                CHECK(form_is(w.hits[i].body, renewal, 4), "a renewal: %s", w.hits[i].body);
            }
        }
        SAME(jstr(e.cfg, "youtubeAccess"), "access-3", "access-3 saved");
        SAME(jstr(e.cfg, "youtubeRefresh"), "refresh-1", "refresh token preserved");

        size_t retried = 0;
        for (size_t i = start; i < w.nhits; i++) {
            if (strcmp(w.hits[i].path, "/youtube/v3/playlistItems") == 0 &&
                strcmp(w.hits[i].auth, "Bearer access-3") == 0) retried++;
        }
        CHECK(retried == 6, "all 6 playlists retried with access-3");
        youtube_free(yt);
        cJSON_Delete(e.cfg);
    }

    /* 10. sign-in Google ended signs Home+ out, keeps client, sets error & emits featured */
    {
        mock_world_reset(&w);
        make_chan_id('a', w.subs[0]); w.nsubs = 1; w.nchannels = 1;
        snprintf(w.channels[0].id, 32, "%s", w.subs[0]);
        w.channels[0].is_long = 1;
        w.token_mode = 0;
        w.token_status = 400;
        snprintf(w.token_json, sizeof w.token_json, "{\"error\":\"invalid_grant\"}");

        YtEnv e;
        YouTube *yt = make_yt(loop, work, &e, 1, 0);
        CHECK(featured_sync(loop, yt, YT_APP_ID) == NULL, "signed out returns NULL");
        cJSON *st = youtube_status(yt);
        CHECK(cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(st, "configured")), "client kept");
        CHECK(cJSON_IsFalse(cJSON_GetObjectItemCaseSensitive(st, "connected")), "disconnected");
        CHECK(cJSON_IsNull(cJSON_GetObjectItemCaseSensitive(st, "pending")), "no code on show");
        SAME(jstr(st, "error"),
             "Google ended the YouTube sign-in. Sign in again in Settings \xE2\x86\x92 Accounts", "revoked msg");
        cJSON_Delete(st);
        CHECK(cJSON_GetObjectItemCaseSensitive(e.cfg, "youtubeAccess") == NULL, "access deleted");
        CHECK(cJSON_GetObjectItemCaseSensitive(e.cfg, "youtubeRefresh") == NULL, "refresh deleted");
        SAME(jstr(e.cfg, "youtubeClientId"), YT_CLIENT, "client id kept");
        CHECK(cfg_is(&e, CLIENT_ONLY), "only the client is left");
        CHECK(e.nemitted == 1 && strcmp(e.emitted[0], "featured") == 0, "featured emitted");
        youtube_free(yt);
        cJSON_Delete(e.cfg);
    }

    /* 11. a video of the list opens in YouTube by its content ID */
    {
        char out[32];
        CHECK(yt_content_id(YT_APP_ID, "yt:aaaaaaaaaa1", out, sizeof out) == 1, "valid yt id");
        SAME(out, "v=aaaaaaaaaa1", "v=aaaaaaaaaa1");
        CHECK(yt_content_id(YT_APP_ID, "yt:a-b_c-d_e-f", out, sizeof out) == 1, "dash/underscore valid");
        SAME(out, "v=a-b_c-d_e-f", "v=a-b_c-d_e-f");
        const char *bad[] = {
            "yt:short", "yt:aaaaaaaaaa1&list=x", "yt:aaaaaaaaaa1 ",
            "rec:0000000000000000000000000000000000000000", "aaaaaaaaaa1", NULL
        };
        for (size_t i = 0; i < sizeof bad / sizeof bad[0]; i++) {
            CHECK(yt_content_id(YT_APP_ID, bad[i], out, sizeof out) == 0, "bad id %zu rejected", i);
        }
        CHECK(yt_content_id("netflix", "yt:aaaaaaaaaa1", out, sizeof out) == 0, "YouTube app only");
    }

    /* 12. signing out forgets sign-in, keeps client, revokes at Google in POST body */
    {
        mock_world_reset(&w);
        w.revoke_enabled = 1;
        YtEnv e;
        YouTube *yt = make_yt(loop, work, &e, 1, clock_now_ms() + HOUR_MS);
        size_t start = w.nhits;
        cJSON *st = signed_out(yt);
        CHECK(cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(st, "configured")), "configured");
        CHECK(cJSON_IsFalse(cJSON_GetObjectItemCaseSensitive(st, "connected")), "disconnected");
        CHECK(cJSON_IsNull(cJSON_GetObjectItemCaseSensitive(st, "pending")), "no code on show");
        SAME(jstr(st, "error"), "", "error cleared");
        cJSON_Delete(st);

        int64_t end = monotonic_ms() + 3000;
        while (count_since(&w, start, "/revoke") == 0 && monotonic_ms() < end) loop_step(loop, 15);
        CHECK(count_since(&w, start, "/revoke") == 1, "revoke sent");
        const Hit *rh = &w.hits[w.nhits - 1];
        char *btok = form_get(rh->body, "token");
        char *qtok = form_get(rh->query, "token");
        SAME(btok, "refresh-1", "token in POST body");
        CHECK(qtok == NULL, "token not in URL query");
        free(btok); free(qtok);
        static const char *const revoked[][2] = { { "token", "refresh-1" } };
        CHECK(form_is(rh->body, revoked, 1), "nothing else sent with it: %s", rh->body);
        CHECK(cfg_is(&e, CLIENT_ONLY), "only the client is left");
        CHECK(e.nemitted == 1 && strcmp(e.emitted[0], "featured") == 0, "featured emitted");
        CHECK(featured_sync(loop, yt, YT_APP_ID) == NULL, "featured NULL after disconnect");
        cJSON_Delete(signed_out(yt));
        CHECK(e.nemitted == 1, "second disconnect doesn't re-emit");
        youtube_free(yt);
        cJSON_Delete(e.cfg);
    }

    /* 13. client checked and trimmed, another client forgets old sign-in */
    {
        YtEnv e;
        YouTube *yt = make_yt(loop, work, &e, 1, clock_now_ms() + HOUR_MS);
        LangProblem *err = NULL;
        CHECK(youtube_setup(yt, "AIzaSyD-an-api-key", "x", &err) == NULL && err != NULL, "bad client id rejected");
        CHECK(strstr(problem_message(err), "Google OAuth Client ID") != NULL, "client id err msg");
        problem_free(err);

        err = NULL;
        CHECK(youtube_setup(yt, YT_CLIENT, "  ", &err) == NULL && err != NULL, "empty secret rejected");
        CHECK(strstr(problem_message(err), "secret too") != NULL, "secret err msg");
        problem_free(err);

        SAME(jstr(e.cfg, "youtubeAccess"), "access-1", "failed setup left tokens intact");

        cJSON *st = youtube_setup(yt, " " YT_CLIENT, "GOCSPX-new ", &err);
        CHECK(st != NULL && err == NULL, "same client updated");
        CHECK(cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(st, "connected")), "same client stays connected");
        CHECK(cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(st, "configured")) &&
              cJSON_IsNull(cJSON_GetObjectItemCaseSensitive(st, "pending")) && !*jstr(st, "error"), "and nothing else");
        cJSON_Delete(st);
        SAME(jstr(e.cfg, "youtubeClientSecret"), "GOCSPX-new", "secret trimmed");
        SAME(jstr(e.cfg, "youtubeRefresh"), "refresh-1", "refresh kept");
        CHECK(e.nemitted == 0, "no emit on same client");

        st = youtube_setup(yt, "456-def.apps.googleusercontent.com", "GOCSPX-other", &err);
        CHECK(st != NULL && err == NULL, "new client saved");
        CHECK(cJSON_IsFalse(cJSON_GetObjectItemCaseSensitive(st, "connected")), "new client forgets sign-in");
        CHECK(cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(st, "configured")) &&
              cJSON_IsNull(cJSON_GetObjectItemCaseSensitive(st, "pending")) && !*jstr(st, "error"), "and nothing else");
        cJSON_Delete(st);
        CHECK(cJSON_GetObjectItemCaseSensitive(e.cfg, "youtubeAccess") == NULL, "old access removed");
        CHECK(cfg_is(&e, "{\"youtubeClientId\":\"456-def.apps.googleusercontent.com\","
                         "\"youtubeClientSecret\":\"GOCSPX-other\"}"), "the new client, and nothing of the old");
        CHECK(e.nemitted == 1 && strcmp(e.emitted[0], "featured") == 0, "featured emitted");
        youtube_free(yt);
        cJSON_Delete(e.cfg);
    }

    /* 14. renewal answered after sign-out or client change isn't kept (3 subcases) */
    {
        for (int sub = 0; sub < 3; sub++) {
            mock_world_reset(&w);
            w.revoke_enabled = 1;
            make_chan_id('a', w.subs[0]); w.nsubs = 1; w.nchannels = 1;
            snprintf(w.channels[0].id, 32, "%s", w.subs[0]);
            w.channels[0].is_long = 1; w.channels[0].nvideos = 1;
            snprintf(w.channels[0].videos[0].id, 16, "videoA00000");
            w.channels[0].videos[0].hours = 1; w.channels[0].videos[0].seconds = 600;
            snprintf(w.token, sizeof w.token, "access-2");
            snprintf(w.hold_path, sizeof w.hold_path, "/token");

            YtEnv e;
            YouTube *yt = make_yt(loop, work, &e, 1, 0);
            size_t start = w.nhits;
            AsyncJson shelf = { 0 };
            youtube_featured(yt, YT_APP_ID, on_async_json, &shelf);
            int64_t end = monotonic_ms() + 3000;
            while (!w.held_req && monotonic_ms() < end) loop_step(loop, 15);
            CHECK(w.held_req != NULL, "sub %d: /token held", sub);

            if (sub < 2) {
                cJSON_Delete(signed_out(yt));
            } else {
                LangProblem *err = NULL;
                cJSON_Delete(youtube_setup(yt, "456-def.apps.googleusercontent.com", "GOCSPX-other", &err));
                CHECK(err == NULL, "setup other client");
            }

            if (sub == 1) {
                http_reply_json_str(w.held_req, 400, "{\"error\":\"invalid_grant\"}");
            } else {
                http_reply_json_str(w.held_req, 200,
                    "{\"access_token\":\"access-2\",\"expires_in\":3599,\"scope\":\"" YT_SCOPE "\",\"token_type\":\"Bearer\"}");
            }
            w.held_req = NULL;

            end = monotonic_ms() + 3000;
            while (!shelf.done && monotonic_ms() < end) loop_step(loop, 15);
            CHECK(shelf.done && shelf.json == NULL, "sub %d: shelf NULL", sub);
            CHECK(cJSON_GetObjectItemCaseSensitive(e.cfg, "youtubeAccess") == NULL, "sub %d: no token kept", sub);
            cJSON *st = youtube_status(yt);
            CHECK(cJSON_IsFalse(cJSON_GetObjectItemCaseSensitive(st, "connected")), "sub %d: not connected", sub);
            CHECK(cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(st, "configured")) &&
                  cJSON_IsNull(cJSON_GetObjectItemCaseSensitive(st, "pending")), "sub %d: the client kept", sub);
            CHECK(strcmp(jstr(st, "error"), "") == 0, "sub %d: no error shown, got '%s'", sub, jstr(st, "error"));
            CHECK(cfg_is(&e, sub < 2 ? CLIENT_ONLY
                             : "{\"youtubeClientId\":\"456-def.apps.googleusercontent.com\","
                               "\"youtubeClientSecret\":\"GOCSPX-other\"}"),
                  "sub %d: nothing of the old sign-in comes back", sub);
            cJSON_Delete(st);
            CHECK(e.nemitted == 1, "sub %d: emitted once", sub);
            CHECK(count_since(&w, start, "/youtube/v3/subscriptions") == 0, "sub %d: no subs fetched", sub);
            youtube_free(yt);
            cJSON_Delete(e.cfg);
        }
    }

    /* 15. list YouTube sends after sign-out isn't kept for the next sign-in */
    {
        const char *held_paths[2] = { "/youtube/v3/subscriptions", "/youtube/v3/videos" };
        for (int hp = 0; hp < 2; hp++) {
            mock_world_reset(&w);
            w.revoke_enabled = 1;
            char ca[32], cb[32];
            make_chan_id('a', ca); make_chan_id('b', cb);
            snprintf(w.subs[0], 32, "%s", ca); w.nsubs = 1;
            w.nchannels = 2;
            snprintf(w.channels[0].id, 32, "%s", ca); snprintf(w.channels[0].title, 64, "Channel A");
            w.channels[0].is_long = 1; w.channels[0].nvideos = 1;
            snprintf(w.channels[0].videos[0].id, 16, "videoA00000");
            w.channels[0].videos[0].hours = 1; w.channels[0].videos[0].seconds = 600;
            snprintf(w.channels[1].id, 32, "%s", cb); snprintf(w.channels[1].title, 64, "Channel B");
            w.channels[1].is_long = 1; w.channels[1].nvideos = 1;
            snprintf(w.channels[1].videos[0].id, 16, "videoB00000");
            w.channels[1].videos[0].hours = 1; w.channels[1].videos[0].seconds = 600;
            w.token_mode = 0; w.token_status = 200;
            snprintf(w.token_json, sizeof w.token_json,
                     "{\"access_token\":\"access-2\",\"refresh_token\":\"refresh-2\","
                     "\"expires_in\":3599,\"scope\":\"" YT_SCOPE "\",\"token_type\":\"Bearer\"}");
            snprintf(w.hold_path, sizeof w.hold_path, "%s", held_paths[hp]);

            YtEnv e;
            YouTube *yt = make_yt(loop, work, &e, 1, clock_now_ms() + HOUR_MS);
            AsyncJson shelf = { 0 };
            youtube_featured(yt, YT_APP_ID, on_async_json, &shelf);
            int64_t end = monotonic_ms() + 3000;
            while (!w.held_req && monotonic_ms() < end) loop_step(loop, 15);
            CHECK(w.held_req != NULL, "hp %d: held %s", hp, held_paths[hp]);

            cJSON_Delete(signed_out(yt));
            w.hold_path[0] = '\0';
            http_reply_json_str(w.held_req, w.held_status, w.held_json);
            w.held_req = NULL;

            end = monotonic_ms() + 3000;
            while (!shelf.done && monotonic_ms() < end) loop_step(loop, 15);
            CHECK(shelf.done && shelf.json == NULL, "hp %d: old shelf NULL", hp);
            CHECK(e.nemitted == 1, "hp %d: no new list emitted for old sign-in", hp);

            snprintf(w.subs[0], 32, "%s", cb);
            snprintf(w.token, sizeof w.token, "access-2");
            cJSON_Delete(start_device_sync(loop, yt));
            end = monotonic_ms() + 3000;
            while (e.nemitted < 2 && monotonic_ms() < end) loop_step(loop, 15);
            CHECK(e.nemitted == 2, "hp %d: new sign-in list emitted", hp);
            cJSON *s2 = featured_sync(loop, yt, YT_APP_ID);
            CHECK(s2 != NULL, "hp %d: new shelf returned", hp);
            SAME(ids_of(s2), "yt:videoB00000", "new account subscriptions");
            cJSON_Delete(s2);
            youtube_free(yt);
            cJSON_Delete(e.cfg);
        }
    }

    /* 16. lengths, ages, synopses and cuts */
    {
        CHECK(yt_duration("PT1H2M3S") == 3723, "PT1H2M3S");
        CHECK(yt_duration("PT45S") == 45, "PT45S");
        CHECK(yt_duration("P1DT2H") == 93600, "P1DT2H");
        CHECK(yt_duration("P0D") == 0, "P0D");
        CHECK(yt_duration("nonsense") == 0, "nonsense");
        CHECK(yt_duration(NULL) == 0, "NULL duration");

        char *s;
        s = yt_play_time(20); SAME(s, "1 min", "20s"); free(s);
        s = yt_play_time(61); SAME(s, "1 min", "61s"); free(s);
        s = yt_play_time(59 * 60); SAME(s, "59 min", "59m"); free(s);
        s = yt_play_time(3600); SAME(s, "1 hr", "1h"); free(s);
        s = yt_play_time(2 * 3600 + 5 * 60); SAME(s, "2 hr 5 min", "2h5m"); free(s);

        s = yt_age(10 * 1000); SAME(s, "Just now", "10s"); free(s);
        s = yt_age(-5000); SAME(s, "Just now", "negative age"); free(s);
        s = yt_age(MIN_MS); SAME(s, "1 minute ago", "1m"); free(s);
        s = yt_age(59 * MIN_MS); SAME(s, "59 minutes ago", "59m"); free(s);
        s = yt_age(HOUR_MS); SAME(s, "1 hour ago", "1h"); free(s);
        s = yt_age(23 * HOUR_MS); SAME(s, "23 hours ago", "23h"); free(s);
        s = yt_age(24 * HOUR_MS); SAME(s, "1 day ago", "1d"); free(s);
        s = yt_age(6 * 24 * HOUR_MS); SAME(s, "6 days ago", "6d"); free(s);
        s = yt_age(7 * 24 * HOUR_MS); SAME(s, "1 week ago", "1w"); free(s);
        s = yt_age(30 * 24 * HOUR_MS); SAME(s, "4 weeks ago", "4w"); free(s);
        s = yt_age(45 * 24 * HOUR_MS); SAME(s, "1 month ago", "1mo"); free(s);
        s = yt_age(400 * 24 * HOUR_MS); SAME(s, "1 year ago", "1y"); free(s);

        /* in the language in use, and in English again after */
        char ldir[] = "/tmp/homeplus-yt-words-XXXXXX", zz[128];
        CHECK(mkdtemp(ldir) != NULL, "mkdtemp");
        snprintf(zz, sizeof zz, "%s/zz.json", ldir);
        const char *marked = "{\"name\":\"Z\",\"strings\":{\"%d hr %d min\":\"‹%d hr %d min›\","
                             "\"%d hours ago\":\"‹%d hours ago›\",\"%d minute ago\":\"‹%d minute ago›\","
                             "\"Just now\":\"‹Just now›\"}}";
        CHECK(write_file_atomic(zz, marked, strlen(marked), 0600) == 0 && lang_use("zz", ldir) == 1, "a language");
        s = yt_play_time(3720); SAME(s, "‹1 hr 2 min›", "a length in it"); free(s);
        s = yt_age(2 * HOUR_MS); SAME(s, "‹2 hours ago›", "an age in it"); free(s);
        s = yt_age(MIN_MS); SAME(s, "‹1 minute ago›", "one of them"); free(s);
        s = yt_age(0); SAME(s, "‹Just now›", "now in it"); free(s);
        lang_clear();
        s = yt_play_time(3720); SAME(s, "1 hr 2 min", "English again"); free(s);
        rm_rf(ldir);

        s = yt_blurb("Subscribe!\nhttps://x.y/z\nwww.shop.example\n#a #b\n0:00 Intro\n(1:23) Part two\nThe end.");
        SAME(s, "Subscribe! The end.", "blurb filters links/hashtags/chapters"); free(s);
        s = yt_blurb("#c#d\n#e and more\nThe end.");
        SAME(s, "#e and more The end.", "hashtag-only dropped, words kept"); free(s);
        s = yt_blurb(""); SAME(s, "", "empty blurb"); free(s);

        StrBuf many, expect5;
        sb_init(&many); sb_init(&expect5);
        for (int i = 0; i < 10; i++) {
            char line[80];
            snprintf(line, sizeof line, "Line %d: xxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxx.", i);
            if (i > 0) sb_putc(&many, '\n');
            sb_puts(&many, line);
            if (i < 5) {
                if (i > 0) sb_putc(&expect5, ' ');
                sb_puts(&expect5, line);
            }
        }
        s = yt_blurb(many.data);
        SAME(s, expect5.data, "about 300 chars in whole lines"); free(s);
        sb_free(&many); sb_free(&expect5);

        char y500[501];
        memset(y500, 'y', 500); y500[500] = '\0';
        s = yt_blurb(y500);
        CHECK(strlen(s) == 400, "500 y's fitted to 400 bytes (%zu)", strlen(s));
        free(s);

        s = yt_fit("short", 10); SAME(s, "short", "fit short"); free(s);
        s = yt_fit("abc def", 6); SAME(s, "abc\xE2\x80\xA6", "fit trims trailing space"); free(s);
        s = yt_fit("\xC3\xA9\xC3\xA9\xC3\xA9", 5); SAME(s, "\xC3\xA9\xE2\x80\xA6", "fit UTF-8 char boundary"); free(s);

        StrBuf emojis;
        sb_init(&emojis);
        for (int i = 0; i < 100; i++) sb_puts(&emojis, "\xF0\x9F\x98\x80");
        s = yt_fit(emojis.data, 190);
        CHECK(strlen(s) <= 190 && strlen(s) > 180, "fit 4-byte emoji <= 190 bytes (%zu)", strlen(s));
        free(s);
        sb_free(&emojis);
    }

    /* 17. ties and namesakes in channel order, the query as URLSearchParams writes it, a time kept as text,
     * and a list of the wrong shape leaving the one before */
    {
        mock_world_reset(&w);
        char ca[32], cb[32];
        make_chan_id('a', ca);
        make_chan_id('b', cb);
        snprintf(w.subs[0], 32, "%s", ca);
        snprintf(w.subs[1], 32, "%s", cb);
        w.nsubs = 2;
        w.nchannels = 2;
        MockChannel *a = &w.channels[0], *b = &w.channels[1];
        snprintf(a->id, 32, "%s", ca);
        snprintf(b->id, 32, "%s", cb);
        snprintf(a->title, sizeof a->title, "Channel A");
        snprintf(b->title, sizeof b->title, "Channel B");
        a->is_long = b->is_long = 1;
        a->nvideos = b->nvideos = 2;
        const char *ids[4] = { "videoX00000", "videoY00000", "videoZ00000", "videoX00000" };
        const double hours[4] = { 2, 5, 2, 1 };
        for (int i = 0; i < 4; i++) {
            MockVideo *v = &w.channels[i / 2].videos[i % 2];
            snprintf(v->id, sizeof v->id, "%s", ids[i]);
            v->hours = hours[i];
            v->seconds = 600;
        }

        YtEnv e;
        YouTube *yt = make_yt(loop, work, &e, 1, 0);
        char later[32];
        snprintf(later, sizeof later, "%lld", (long long)(clock_now_ms() + 2 * HOUR_MS));
        cJSON_ReplaceItemInObjectCaseSensitive(e.cfg, "youtubeExpires", cJSON_CreateString(later));
        g_clock_offset_ms = 0;
        util_set_clock_fn(mock_clock_ms);

        size_t start = w.nhits;
        cJSON *s1 = featured_sync(loop, yt, YT_APP_ID);
        CHECK(count_since(&w, start, "/token") == 0, "a time written as text still counts");
        cJSON *items = cJSON_GetObjectItemCaseSensitive(s1, "items");
        const char *want[] = { "yt:videoX00000", "yt:videoZ00000", "yt:videoY00000" };
        CHECK(cJSON_GetArraySize(items) == 3, "3 videos, got %d", cJSON_GetArraySize(items));
        for (int i = 0; i < 3; i++) SAME(jstr(cJSON_GetArrayItem(items, i), "id"), want[i], "order");
        /* (the two replies for videoX: the later one is kept, as a Map keeps it) */
        SAME(jstr(cJSON_GetArrayItem(items, 0), "genre"), "Channel B", "namesake");
        cJSON_Delete(s1);
        int videos = 0;
        for (size_t i = start; i < w.nhits; i++) {
            if (strcmp(w.hits[i].path, "/youtube/v3/videos") != 0) continue;
            videos++;
            SAME(w.hits[i].query,
                 "part=snippet%2CcontentDetails&id=videoX00000%2CvideoZ00000%2CvideoY00000&maxResults=50",
                 "videos query");
        }
        CHECK(videos == 1, "one videos.list");

        w.broken = 1;
        g_clock_offset_ms = 31 * MIN_MS;
        cJSON *s2 = featured_sync(loop, yt, YT_APP_ID);
        CHECK(s2 != NULL, "the old list is shown while the new one comes");
        cJSON_Delete(s2);
        int64_t end = monotonic_ms() + 3000;
        const char *said = "youtube: list not updated: YouTube's answer has no list where one should be";
        while (!has_log(&e, said) && monotonic_ms() < end) loop_step(loop, 15);
        CHECK(has_log(&e, said), "the wrong shape is said");
        cJSON *s3 = featured_sync(loop, yt, YT_APP_ID);
        CHECK(cJSON_GetArraySize(cJSON_GetObjectItemCaseSensitive(s3, "items")) == 3, "and the list kept");
        cJSON_Delete(s3);

        w.broken = 2;
        e.nlogs = 0;
        snprintf(w.token_json, sizeof w.token_json, "{\"access_token\":\"access-1\",\"expires_in\":3599}");
        g_clock_offset_ms = 7 * HOUR_MS; /* the token is renewed, the subscriptions asked for again */
        cJSON *s4 = featured_sync(loop, yt, YT_APP_ID);
        cJSON_Delete(s4);
        end = monotonic_ms() + 3000;
        while (!has_log(&e, said) && monotonic_ms() < end) loop_step(loop, 15);
        CHECK(has_log(&e, said), "subscriptions of the wrong shape");

        youtube_free(yt);
        cJSON_Delete(e.cfg);
        util_set_clock_fn(NULL);
        g_clock_offset_ms = 0;
    }

    /* 18. a stale list whose renewal ends the sign-in at once: one refresh, nothing shown */
    {
        mock_world_reset(&w);
        make_chan_id('a', w.subs[0]);
        w.nsubs = 1;
        w.nchannels = 1;
        snprintf(w.channels[0].id, 32, "%s", w.subs[0]);
        w.channels[0].is_long = 1;
        w.channels[0].nvideos = 1;
        snprintf(w.channels[0].videos[0].id, 16, "videoA00000");
        w.channels[0].videos[0].hours = 1;
        w.channels[0].videos[0].seconds = 600;

        YtEnv e;
        YouTube *yt = make_yt(loop, work, &e, 1, clock_now_ms() + HOUR_MS);
        cJSON_DeleteItemFromObjectCaseSensitive(e.cfg, "youtubeRefresh");
        g_clock_offset_ms = 0;
        util_set_clock_fn(mock_clock_ms);
        cJSON *s1 = featured_sync(loop, yt, YT_APP_ID);
        CHECK(s1 != NULL, "the list comes while the token is good");
        cJSON_Delete(s1);

        size_t start = w.nhits, logged = e.nlogs;
        g_clock_offset_ms = 2 * HOUR_MS;
        CHECK(featured_sync(loop, yt, YT_APP_ID) == NULL, "signed out: nothing");
        pump_ms(loop, 100);
        CHECK(count_since(&w, start, NULL) == 0, "nothing was asked of Google");
        size_t ended = 0, failed = 0;
        for (size_t i = logged; i < e.nlogs; i++) {
            if (strcmp(e.logs[i], "youtube: signed out by Google: no refresh token") == 0) ended++;
            if (strncmp(e.logs[i], "youtube: list not updated:", 26) == 0) failed++;
        }
        CHECK(ended == 1 && failed == 1, "one refresh, one ending (%zu, %zu)", ended, failed);
        cJSON *st = youtube_status(yt);
        CHECK(cJSON_IsFalse(cJSON_GetObjectItemCaseSensitive(st, "connected")), "not connected");
        CHECK(strstr(jstr(st, "error"), "Google ended the YouTube sign-in") != NULL, "says so");
        cJSON_Delete(st);

        youtube_free(yt);
        cJSON_Delete(e.cfg);
        util_set_clock_fn(NULL);
        g_clock_offset_ms = 0;
    }

    /* 19. config.json can't be written: a sign-in Google ended isn't signed out of here, and nobody is told to look (the
     * launcher would ask for the list again, and Google again, without end); a new client isn't taken; and a code that's
     * approved ends without signing in */
    {
        mock_world_reset(&w);
        w.token_status = 400;
        snprintf(w.token_json, sizeof w.token_json, "{\"error\":\"invalid_grant\"}");
        YtEnv e;
        YouTube *yt = make_yt(loop, work, &e, 1, 0);
        util_set_clock_fn(mock_clock_ms);
        e.locked = 1;
        CHECK(featured_sync(loop, yt, YT_APP_ID) == NULL, "no list");
        LangProblem *err = NULL;
        CHECK(!youtube_setup(yt, "456-def.apps.googleusercontent.com", "GOCSPX-other", &err) && err &&
              !strcmp(problem_message(err), CONFIG_NOT_WRITTEN), "why the client isn't kept");
        problem_free(err);
        cJSON *st = youtube_status(yt);
        CHECK(cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(st, "connected")), "still signed in");
        SAME(jstr(st, "error"), "", "nothing said in Settings");
        cJSON_Delete(st);
        SAME(jstr(e.cfg, "youtubeClientId"), YT_CLIENT, "the client there was");
        CHECK(e.nemitted == 0, "and nobody told");
        e.locked = 0;
        g_clock_offset_ms = HOUR_MS; /* (a list that didn't come isn't asked for again at once) */
        CHECK(featured_sync(loop, yt, YT_APP_ID) == NULL && e.nemitted == 1, "signed out once it can be written");

        w.token_status = 200;
        snprintf(w.token_json, sizeof w.token_json, "{\"access_token\":\"access-1\",\"refresh_token\":\"refresh-1\"}");
        cJSON_Delete(start_device_sync(loop, yt));
        e.locked = 1;
        int said = 0;
        for (int64_t end = monotonic_ms() + 5000; !said && monotonic_ms() < end;) {
            loop_step(loop, 15);
            for (size_t i = 0; i < e.nlogs; i++)
                said |= !strcmp(e.logs[i], "youtube: save tokens error " CONFIG_NOT_WRITTEN);
        }
        CHECK(said, "the log says why");
        st = youtube_status(yt);
        CHECK(cJSON_IsFalse(cJSON_GetObjectItemCaseSensitive(st, "connected")) &&
              cJSON_IsNull(cJSON_GetObjectItemCaseSensitive(st, "pending")), "not signed in, and the code is gone");
        SAME(jstr(st, "error"), CONFIG_NOT_WRITTEN, "and Settings says why");
        cJSON_Delete(st);
        youtube_free(yt);
        cJSON_Delete(e.cfg);
        util_set_clock_fn(NULL);
        g_clock_offset_ms = 0;
    }

    /* 20. nor does a sign-out that can't be kept, a new client, or Google's ending the sign-in, forget the list: asking
     * Google for it again costs units */
    {
        mock_world_reset(&w);
        make_chan_id('a', w.subs[0]); w.nsubs = 1; w.nchannels = 1;
        snprintf(w.channels[0].id, 32, "%s", w.subs[0]);
        w.channels[0].is_long = 1; w.channels[0].nvideos = 1;
        snprintf(w.channels[0].videos[0].id, 16, "videoA00000");
        w.channels[0].videos[0].hours = 1; w.channels[0].videos[0].seconds = 600;
        YtEnv e;
        YouTube *yt = make_yt(loop, work, &e, 1, clock_now_ms() + HOUR_MS);
        cJSON *before = featured_sync(loop, yt, YT_APP_ID);
        size_t start = w.nhits;
        e.locked = 1;
        LangProblem *err = NULL;
        CHECK(!youtube_disconnect(yt, &err) && err && !strcmp(problem_message(err), CONFIG_NOT_WRITTEN), "why it's still signed in");
        problem_free(err);
        err = NULL;
        CHECK(!youtube_setup(yt, "456-def.apps.googleusercontent.com", "GOCSPX-other", &err) && err, "and has the old client");
        problem_free(err);
        cJSON *after = featured_sync(loop, yt, YT_APP_ID);
        CHECK(before && cJSON_Compare(before, after, 1), "the list there was");
        for (int64_t end = monotonic_ms() + 50; monotonic_ms() < end;) loop_step(loop, 15);
        CHECK(w.nhits == start, "Google wasn't asked (%zu requests)", w.nhits - start);
        cJSON_Delete(after);

        w.token_status = 400;
        snprintf(w.token_json, sizeof w.token_json, "{\"error\":\"invalid_grant\"}");
        util_set_clock_fn(mock_clock_ms);
        g_clock_offset_ms = 2 * HOUR_MS; /* (the list is due again, and the sign-in with it) */
        cJSON_Delete(featured_sync(loop, yt, YT_APP_ID));
        for (int64_t end = monotonic_ms() + 5000; w.nhits == start && monotonic_ms() < end;) loop_step(loop, 15);
        for (int64_t end = monotonic_ms() + 100; monotonic_ms() < end;) loop_step(loop, 15);
        CHECK(w.nhits > start, "Google was asked");
        after = featured_sync(loop, yt, YT_APP_ID);
        SAME(jstr(cJSON_GetArrayItem(cJSON_GetObjectItemCaseSensitive(after, "items"), 0), "id"), "yt:videoA00000", "the list there was, still");
        cJSON_Delete(before);
        cJSON_Delete(after);
        util_set_clock_fn(NULL);
        g_clock_offset_ms = 0;
        youtube_free(yt);
        cJSON_Delete(e.cfg);
    }

    free(w.hits);
    http_server_stop(srv);
    work_pool_free(work);
    loop_free(loop);
    http_client_global_cleanup();

    if (failures) {
        printf("youtube_test: %d FAILED\n", failures);
        return 1;
    }
    printf("youtube_test: ALL CASES PASSED\n");
    return 0;
}

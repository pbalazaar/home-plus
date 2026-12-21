/* Home+ native service: Trakt.tv device sign-in and Continue Watching playback. */
#include "trakt.h"

#include <ctype.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "http_client.h"
#include "util.h"

#define DEFAULT_TRAKT_API "https://api.trakt.tv"
#define DEFAULT_METAHUB   "https://images.metahub.space"
#define TRAKT_OOB_URI     "urn:ietf:wg:oauth:2.0:oob"
#define TRAKT_LOCAL_URI   "http://localhost"
#define TRAKT_TIMEOUT_MS  15000
#define TRAKT_CACHE_MS    60000
#define TRAKT_REFRESH_ADV (3600LL * 1000LL)
#define TOKEN_MAX         4096 /* (a JWT may be some thousand characters; one longer is no sign-in) */

typedef struct TraktJob TraktJob;

enum {
    JOB_DEVICE_CODE = 1,
    JOB_DEVICE_POLL = 2,
    JOB_TOKEN_REFRESH = 3,
    JOB_PLAYBACK = 4
};

struct TraktJob {
    int kind;
    Trakt *t; /* NULL once detached/aborted */
    int aborted;
    WorkId wid;
    uint64_t poll_gen;
    uint64_t was; /* the sign-in a list was asked for (struct Trakt's sign_in) */

    TraktStatusCb status_cb;
    TraktPlaybackCb playback_cb;
    void *user_ctx;

    /* Carried across refresh -> playback */
    char client_id[256];
    char client_secret[256];
    char access_token[TOKEN_MAX];
    char refresh_token[TOKEN_MAX];

    struct TraktJob *next;
};

struct Trakt {
    Loop *loop;
    WorkPool *work;

    int has_pending;
    char pending_user_code[64];
    char pending_url[256];
    char pending_device_code[256];
    char pending_client_id[256];
    char pending_client_secret[256];
    int64_t pending_expires_at;
    int64_t poll_interval_ms;
    LoopTimerId poll_timer;
    uint64_t poll_gen;

    /* Which sign-in it is: what Trakt says to the one before (new tokens, a list, "that token's no good")
     * isn't kept. */
    uint64_t sign_in;

    int64_t cache_at;
    cJSON *cache_items;

    TraktJob *jobs;
};

/* ------------------------------------------------------------------ helpers */

static void strip_trailing_slash(const char *src, char *out, size_t cap)
{
    if (!out || cap == 0) return;
    snprintf(out, cap, "%s", src ? src : "");
    size_t n = strlen(out);
    while (n > 0 && out[n - 1] == '/') out[--n] = '\0';
}

static void trakt_api_url(const char *path, char *out, size_t cap)
{
    char base[512];
    strip_trailing_slash(env_str("HOMEPLUS_TRAKT_API", DEFAULT_TRAKT_API), base, sizeof base);
    snprintf(out, cap, "%s%s", base, path ? path : "");
}

static void metahub_base(char *out, size_t cap)
{
    strip_trailing_slash(env_str("HOMEPLUS_METAHUB", DEFAULT_METAHUB), out, cap);
}

static void trim_copy(const char *src, char *out, size_t cap)
{
    if (!out || cap == 0) return;
    out[0] = '\0';
    if (!src) return;
    while (*src && isspace((unsigned char)*src)) src++;
    size_t n = strlen(src);
    while (n > 0 && isspace((unsigned char)src[n - 1])) n--;
    if (n >= cap) n = cap - 1;
    memcpy(out, src, n);
    out[n] = '\0';
}

static void job_link(Trakt *t, TraktJob *j)
{
    j->t = t;
    j->next = t->jobs;
    t->jobs = j;
}

static void job_unlink(Trakt *t, TraktJob *j)
{
    if (!t) return;
    TraktJob **pp = &t->jobs;
    while (*pp) {
        if (*pp == j) {
            *pp = j->next;
            return;
        }
        pp = &(*pp)->next;
    }
}

static void cancel_poll_jobs(Trakt *t)
{
    if (t->poll_timer) {
        loop_timer_cancel(t->loop, t->poll_timer);
        t->poll_timer = 0;
    }
    t->poll_gen++;
    TraktJob **pp = &t->jobs;
    while (*pp) {
        TraktJob *j = *pp;
        if (j->kind == JOB_DEVICE_POLL) {
            *pp = j->next;
            j->aborted = 1;
            j->t = NULL;
            if (j->wid) work_cancel(t->work, j->wid);
        } else {
            pp = &j->next;
        }
    }
}

static WorkId trakt_http_async(Trakt *t, const char *method, const char *path,
                               const cJSON *body_obj, const char *client_id,
                               const char *bearer_token, HttpJsonCb cb, TraktJob *j)
{
    char url[1024];
    trakt_api_url(path, url, sizeof url);

    HttpClientHeader hdrs[6];
    size_t nh = 0;
    hdrs[nh++] = (HttpClientHeader){ "Content-Type", "application/json" };
    hdrs[nh++] = (HttpClientHeader){ "User-Agent", "HomePlus/1.4 (webOS)" };
    hdrs[nh++] = (HttpClientHeader){ "trakt-api-version", "2" };
    if (client_id && client_id[0]) {
        hdrs[nh++] = (HttpClientHeader){ "trakt-api-key", client_id };
    }
    char auth_buf[TOKEN_MAX + 8];
    if (bearer_token && bearer_token[0]) {
        snprintf(auth_buf, sizeof auth_buf, "Bearer %s", bearer_token);
        hdrs[nh++] = (HttpClientHeader){ "Authorization", auth_buf };
    }

    char *body_str = body_obj ? cJSON_PrintUnformatted(body_obj) : NULL;
    size_t body_len = body_str ? strlen(body_str) : 0;

    WorkId wid = http_request_json_async(t->work, t->loop, method, url,
                                         hdrs, nh, body_str, body_len,
                                         TRAKT_TIMEOUT_MS, cb, j);
    free(body_str);
    return wid;
}

/* The words for a request that failed (they're logged, and said to whoever asked). */
static const char *request_error(const HttpJsonResp *resp)
{
    if (resp->err == HTTP_ERR_TIMEOUT) return "Trakt request timed out";
    if (resp->err == HTTP_ERR_TRUNCATED) return "Trakt connection closed before the reply was complete";
    if (resp->err == HTTP_ERR_TOO_LARGE) return "Trakt response too large";
    return resp->error[0] ? resp->error : "Trakt request failed";
}

/* A token too long to carry is refused: cut short, it would only be turned down later */
static int token_fits(const cJSON *tok_json, const char *name)
{
    const char *tok = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(tok_json, name));
    return !tok || strlen(tok) < sizeof(((TraktJob *)0)->access_token);
}

static void save_tokens(Trakt *t, const cJSON *tok_json)
{
    const char *acc = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(tok_json, "access_token"));
    const char *ref = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(tok_json, "refresh_token"));
    const cJSON *exp = cJSON_GetObjectItemCaseSensitive(tok_json, "expires_in");
    double exp_s = (cJSON_IsNumber(exp) && exp->valuedouble > 0) ? exp->valuedouble : 86400.0;
    int64_t expires_ms = clock_now_ms() + (int64_t)(exp_s * 1000.0);

    cJSON *cfg = config_read();
    if (cfg) {
        cJSON_DeleteItemFromObjectCaseSensitive(cfg, "traktAccess");
        cJSON_DeleteItemFromObjectCaseSensitive(cfg, "traktRefresh");
        cJSON_DeleteItemFromObjectCaseSensitive(cfg, "traktExpires");
        cJSON_AddStringToObject(cfg, "traktAccess", acc ? acc : "");
        if (ref) cJSON_AddStringToObject(cfg, "traktRefresh", ref);
        cJSON_AddNumberToObject(cfg, "traktExpires", (double)expires_ms);
        config_write(cfg);
        cJSON_Delete(cfg);
    }

    cJSON_Delete(t->cache_items);
    t->cache_items = NULL;
    t->cache_at = 0;
}

/* ------------------------------------------------------------------ status / setup / disconnect */

static void prune_pending(Trakt *t)
{
    if (t->has_pending && clock_now_ms() > t->pending_expires_at) {
        t->has_pending = 0;
    }
}

cJSON *trakt_status_json(Trakt *t)
{
    cJSON *cfg = config_read();
    const char *cid = cfg ? cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(cfg, "traktClientId")) : NULL;
    const char *acc = cfg ? cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(cfg, "traktAccess")) : NULL;
    int configured = (cid && cid[0] != '\0');
    int connected = (acc && acc[0] != '\0');
    cJSON_Delete(cfg);

    if (t) prune_pending(t);

    cJSON *st = cJSON_CreateObject();
    if (!st) return NULL;
    cJSON_AddBoolToObject(st, "configured", configured);
    cJSON_AddBoolToObject(st, "connected", connected);
    if (t && t->has_pending) {
        cJSON *p = cJSON_AddObjectToObject(st, "pending");
        cJSON_AddStringToObject(p, "code", t->pending_user_code);
        cJSON_AddStringToObject(p, "url", t->pending_url);
    } else {
        cJSON_AddNullToObject(st, "pending");
    }
    return st;
}

int trakt_is_configured(Trakt *t)
{
    (void)t;
    cJSON *cfg = config_read();
    const char *cid = cfg ? cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(cfg, "traktClientId")) : NULL;
    int ok = (cid && cid[0] != '\0');
    cJSON_Delete(cfg);
    return ok;
}

int trakt_is_connected(Trakt *t)
{
    (void)t;
    cJSON *cfg = config_read();
    const char *acc = cfg ? cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(cfg, "traktAccess")) : NULL;
    int ok = (acc && acc[0] != '\0');
    cJSON_Delete(cfg);
    return ok;
}

cJSON *trakt_setup(Trakt *t, const char *client_id, const char *client_secret)
{
    char cid[256], sec[256];
    trim_copy(client_id, cid, sizeof cid);
    trim_copy(client_secret, sec, sizeof sec);

    cJSON *cfg = config_read();
    if (cfg) {
        cJSON_DeleteItemFromObjectCaseSensitive(cfg, "traktClientId");
        cJSON_DeleteItemFromObjectCaseSensitive(cfg, "traktClientSecret");
        cJSON_AddStringToObject(cfg, "traktClientId", cid);
        cJSON_AddStringToObject(cfg, "traktClientSecret", sec);
        config_write(cfg);
        cJSON_Delete(cfg);
    }
    return trakt_status_json(t);
}

cJSON *trakt_disconnect(Trakt *t)
{
    cJSON *cfg = config_read();
    if (cfg) {
        cJSON_DeleteItemFromObjectCaseSensitive(cfg, "traktAccess");
        cJSON_DeleteItemFromObjectCaseSensitive(cfg, "traktRefresh");
        cJSON_DeleteItemFromObjectCaseSensitive(cfg, "traktExpires");
        config_write(cfg);
        cJSON_Delete(cfg);
    }
    if (t) {
        t->sign_in++;
        cancel_poll_jobs(t);
        t->has_pending = 0;
        cJSON_Delete(t->cache_items);
        t->cache_items = NULL;
        t->cache_at = 0;
    }
    return trakt_status_json(t);
}

/* ------------------------------------------------------------------ device OAuth flow */

static void on_poll_timer(Loop *loop, void *ctx);

static void schedule_poll(Trakt *t)
{
    if (t->poll_timer) loop_timer_cancel(t->loop, t->poll_timer);
    int64_t ms = t->poll_interval_ms > 0 ? t->poll_interval_ms : 5000;
    t->poll_timer = loop_timer_add(t->loop, ms, 0, on_poll_timer, t);
}

static void on_device_poll_resp(Loop *loop, HttpJsonResp *resp, void *ctx)
{
    (void)loop;
    TraktJob *j = ctx;
    if (j->aborted || !j->t) {
        free(j);
        return;
    }
    Trakt *t = j->t;
    uint64_t gen = j->poll_gen;
    job_unlink(t, j);
    free(j);

    if (gen != t->poll_gen || !t->has_pending) return;

    if (resp->err != HTTP_OK) {
        log_msg("trakt: poll error %s", request_error(resp));
        schedule_poll(t);
        return;
    }
    if (resp->status == 200 && resp->json) {
        const char *acc = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(resp->json, "access_token"));
        if (acc && acc[0] && token_fits(resp->json, "access_token") && token_fits(resp->json, "refresh_token")) {
            t->sign_in++;
            save_tokens(t, resp->json);
            t->has_pending = 0;
            log_msg("trakt: connected");
            return;
        }
    }
    if (resp->status == 404 || resp->status == 409 || resp->status == 410 || resp->status == 418) {
        log_msg("trakt: device flow ended %d", resp->status);
        t->has_pending = 0;
        return;
    }
    schedule_poll(t); /* 400 = still waiting, 429 = slow down */
}

static void on_poll_timer(Loop *loop, void *ctx)
{
    (void)loop;
    Trakt *t = ctx;
    t->poll_timer = 0;
    if (!t->has_pending || clock_now_ms() > t->pending_expires_at) {
        t->has_pending = 0;
        return;
    }

    TraktJob *j = calloc(1, sizeof *j);
    if (!j) return;
    j->kind = JOB_DEVICE_POLL;
    j->poll_gen = t->poll_gen;
    job_link(t, j);

    cJSON *body = cJSON_CreateObject();
    cJSON_AddStringToObject(body, "code", t->pending_device_code);
    cJSON_AddStringToObject(body, "client_id", t->pending_client_id);
    if (t->pending_client_secret[0]) {
        cJSON_AddStringToObject(body, "client_secret", t->pending_client_secret);
    }

    j->wid = trakt_http_async(t, "POST", "/oauth/device/token", body, NULL, NULL,
                              on_device_poll_resp, j);
    cJSON_Delete(body);
    if (j->wid == 0) {
        job_unlink(t, j);
        free(j);
        schedule_poll(t);
    }
}

static void on_device_code_resp(Loop *loop, HttpJsonResp *resp, void *ctx)
{
    (void)loop;
    TraktJob *j = ctx;
    if (j->aborted || !j->t) { /* trakt_free(): whoever asked still hears back */
        if (j->status_cb) j->status_cb(NULL, "cancelled", j->user_ctx);
        free(j);
        return;
    }
    Trakt *t = j->t;
    TraktStatusCb cb = j->status_cb;
    void *uctx = j->user_ctx;
    char cid[256], sec[256];
    snprintf(cid, sizeof cid, "%s", j->client_id);
    snprintf(sec, sizeof sec, "%s", j->client_secret);
    job_unlink(t, j);
    free(j);

    if (resp->err != HTTP_OK) {
        if (cb) cb(NULL, request_error(resp), uctx);
        return;
    }
    if (resp->status != 200 || !resp->json || !cJSON_IsObject(resp->json)) {
        char err[64];
        snprintf(err, sizeof err, "Trakt device code failed (%d)", resp->status);
        if (cb) cb(NULL, err, uctx);
        return;
    }

    const char *ucode = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(resp->json, "user_code"));
    const char *vurl = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(resp->json, "verification_url"));
    const char *dcode = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(resp->json, "device_code"));
    const cJSON *exp = cJSON_GetObjectItemCaseSensitive(resp->json, "expires_in");
    const cJSON *iv = cJSON_GetObjectItemCaseSensitive(resp->json, "interval");

    if ((ucode && strlen(ucode) >= sizeof t->pending_user_code) || (vurl && strlen(vurl) >= sizeof t->pending_url) ||
        (dcode && strlen(dcode) >= sizeof t->pending_device_code)) {
        if (cb) cb(NULL, "Trakt device code failed (200)", uctx);
        return;
    }

    double expires_s = (cJSON_IsNumber(exp) && exp->valuedouble > 0) ? exp->valuedouble : 600.0;
    double interval_s = (cJSON_IsNumber(iv) && iv->valuedouble > 0) ? iv->valuedouble : 5.0;
    int64_t interval_ms = (int64_t)(interval_s * 1000.0);
    if (interval_ms < 1) interval_ms = 1;

    cancel_poll_jobs(t);
    t->has_pending = 1;
    snprintf(t->pending_user_code, sizeof t->pending_user_code, "%s", ucode ? ucode : "");
    snprintf(t->pending_url, sizeof t->pending_url, "%s", vurl ? vurl : "");
    snprintf(t->pending_device_code, sizeof t->pending_device_code, "%s", dcode ? dcode : "");
    snprintf(t->pending_client_id, sizeof t->pending_client_id, "%s", cid);
    snprintf(t->pending_client_secret, sizeof t->pending_client_secret, "%s", sec);
    t->pending_expires_at = clock_now_ms() + (int64_t)(expires_s * 1000.0);
    t->poll_interval_ms = interval_ms;

    log_msg("trakt: device code issued %s", t->pending_user_code);
    schedule_poll(t);

    cJSON *st = trakt_status_json(t);
    if (cb) cb(st, NULL, uctx);
    cJSON_Delete(st);
}

void trakt_start_device(Trakt *t, TraktStatusCb cb, void *ctx)
{
    if (!t) {
        if (cb) cb(NULL, "Trakt not initialized", ctx);
        return;
    }
    cJSON *cfg = config_read();
    const char *cid = cfg ? cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(cfg, "traktClientId")) : NULL;
    const char *sec = cfg ? cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(cfg, "traktClientSecret")) : NULL;
    if (!cid || !cid[0]) {
        cJSON_Delete(cfg);
        if (cb) cb(NULL, "Trakt is not set up: run traktSetup with your Client ID", ctx);
        return;
    }

    TraktJob *j = calloc(1, sizeof *j);
    if (!j) {
        cJSON_Delete(cfg);
        if (cb) cb(NULL, "out of memory", ctx);
        return;
    }
    j->kind = JOB_DEVICE_CODE;
    j->status_cb = cb;
    j->user_ctx = ctx;
    snprintf(j->client_id, sizeof j->client_id, "%s", cid);
    snprintf(j->client_secret, sizeof j->client_secret, "%s", sec ? sec : "");
    cJSON_Delete(cfg);

    job_link(t, j);

    cJSON *body = cJSON_CreateObject();
    cJSON_AddStringToObject(body, "client_id", j->client_id);
    j->wid = trakt_http_async(t, "POST", "/oauth/device/code", body, NULL, NULL,
                              on_device_code_resp, j);
    cJSON_Delete(body);
    if (j->wid == 0) {
        job_unlink(t, j);
        free(j);
        if (cb) cb(NULL, "failed to schedule request", ctx);
    }
}

/* ------------------------------------------------------------------ toItem() & playback() */

cJSON *trakt_to_item(const cJSON *p)
{
    if (!p || !cJSON_IsObject(p)) return NULL;
    const char *ptype = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(p, "type"));
    int ep = (ptype && strcmp(ptype, "episode") == 0);
    const cJSON *media = cJSON_GetObjectItemCaseSensitive(p, ep ? "show" : "movie");
    if (!cJSON_IsObject(media)) return NULL;
    const cJSON *ids = cJSON_GetObjectItemCaseSensitive(media, "ids");
    if (!cJSON_IsObject(ids)) return NULL;

    const char *imdb = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(ids, "imdb"));
    if (!imdb) imdb = "";

    const cJSON *ep_obj = ep ? cJSON_GetObjectItemCaseSensitive(p, "episode") : NULL;
    double runtime = 0.0;
    const cJSON *rt_node = ep ? (cJSON_IsObject(ep_obj) ? cJSON_GetObjectItemCaseSensitive(ep_obj, "runtime") : NULL)
                              : cJSON_GetObjectItemCaseSensitive(media, "runtime");
    if (cJSON_IsNumber(rt_node) && rt_node->valuedouble > 0) runtime = rt_node->valuedouble;

    const cJSON *prog_node = cJSON_GetObjectItemCaseSensitive(p, "progress");
    double progress = cJSON_IsNumber(prog_node) ? prog_node->valuedouble / 100.0 : 0.0;
    if (progress < 0.0) progress = 0.0;
    if (progress > 1.0) progress = 1.0;

    int season = 0, episode = 0;
    if (ep && cJSON_IsObject(ep_obj)) {
        const cJSON *sn = cJSON_GetObjectItemCaseSensitive(ep_obj, "season");
        const cJSON *en = cJSON_GetObjectItemCaseSensitive(ep_obj, "number");
        if (cJSON_IsNumber(sn)) season = (int)sn->valuedouble;
        if (cJSON_IsNumber(en)) episode = (int)en->valuedouble;
    }

    char id_buf[128];
    if (imdb[0]) {
        snprintf(id_buf, sizeof id_buf, "%s", imdb);
    } else {
        const cJSON *tid = cJSON_GetObjectItemCaseSensitive(ids, "trakt");
        if (cJSON_IsNumber(tid)) {
            snprintf(id_buf, sizeof id_buf, "trakt-%lld", (long long)tid->valuedouble);
        } else if (cJSON_IsString(tid) && tid->valuestring) {
            snprintf(id_buf, sizeof id_buf, "trakt-%s", tid->valuestring);
        } else {
            snprintf(id_buf, sizeof id_buf, "trakt-undefined");
        }
    }

    char vid_buf[160];
    if (ep) {
        snprintf(vid_buf, sizeof vid_buf, "%s:%d:%d", imdb, season, episode);
    } else {
        snprintf(vid_buf, sizeof vid_buf, "%s", imdb);
    }

    char meta[512];
    metahub_base(meta, sizeof meta);

    char bg[640] = "", thumb[640] = "", logo[640] = "", deep[512] = "";
    if (imdb[0]) {
        snprintf(bg, sizeof bg, "%s/background/large/%s/img", meta, imdb);
        snprintf(thumb, sizeof thumb, "%s/background/medium/%s/img", meta, imdb);
        snprintf(logo, sizeof logo, "%s/logo/medium/%s/img", meta, imdb);
        snprintf(deep, sizeof deep, "stremio:///detail/%s/%s/%s",
                 ep ? "series" : "movie", imdb, vid_buf);
    }

    int remaining_min = 0;
    int position = 0;
    if (runtime > 0.0) {
        int r = (int)floor(runtime * (1.0 - progress) + 0.5);
        remaining_min = r < 1 ? 1 : r;
        position = (int)floor(runtime * 60.0 * progress);
    }

    const char *title = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(media, "title"));
    const char *paused_at = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(p, "paused_at"));

    cJSON *it = cJSON_CreateObject();
    if (!it) return NULL;
    cJSON_AddStringToObject(it, "id", id_buf);
    cJSON_AddStringToObject(it, "source", "trakt");
    cJSON_AddStringToObject(it, "type", ep ? "series" : "movie");
    if (title) cJSON_AddStringToObject(it, "name", title);
    else cJSON_AddStringToObject(it, "name", "");
    cJSON_AddStringToObject(it, "background", bg);
    cJSON_AddStringToObject(it, "thumbnail", thumb);
    cJSON_AddStringToObject(it, "logo", logo);
    cJSON_AddStringToObject(it, "poster", "");
    cJSON_AddNumberToObject(it, "season", season);
    cJSON_AddNumberToObject(it, "episode", episode);
    cJSON_AddNumberToObject(it, "progress", progress);
    cJSON_AddNumberToObject(it, "remainingMin", remaining_min);
    cJSON_AddStringToObject(it, "videoId", vid_buf);
    cJSON_AddNumberToObject(it, "position", position);
    cJSON_AddStringToObject(it, "lastWatched", paused_at ? paused_at : "");
    cJSON_AddStringToObject(it, "deepLink", deep);
    return it;
}

static void playback_fail_or_stale(Trakt *t, const char *err, TraktPlaybackCb cb, void *uctx)
{
    if (t->cache_items) {
        log_msg("trakt: refresh failed, keeping the last list: %s", err ? err : "");
        t->cache_at = clock_now_ms();
        if (cb) cb(t->cache_items, NULL, uctx);
    } else {
        if (cb) cb(NULL, err ? err : "Trakt playback failed", uctx);
    }
}

static void playback_none(TraktPlaybackCb cb, void *uctx)
{
    cJSON *empty = cJSON_CreateArray();
    if (cb) cb(empty, NULL, uctx);
    cJSON_Delete(empty);
}

static void on_playback_resp(Loop *loop, HttpJsonResp *resp, void *ctx)
{
    (void)loop;
    TraktJob *j = ctx;
    if (j->aborted || !j->t) {
        if (j->playback_cb) j->playback_cb(NULL, "cancelled", j->user_ctx);
        free(j);
        return;
    }
    Trakt *t = j->t;
    TraktPlaybackCb cb = j->playback_cb;
    void *uctx = j->user_ctx;
    uint64_t was = j->was;
    job_unlink(t, j);
    free(j);

    if (resp->err != HTTP_OK) {
        playback_fail_or_stale(t, request_error(resp), cb, uctx);
        return;
    }
    if (was != t->sign_in) { /* signed out (or in again) while Trakt answered: what it said isn't kept */
        playback_none(cb, uctx);
        return;
    }
    if (resp->status == 401) {
        log_msg("trakt: token rejected; sign in again");
        cJSON *st = trakt_disconnect(t);
        cJSON_Delete(st);
        playback_none(cb, uctx);
        return;
    }
    if (resp->status != 200 || !cJSON_IsArray(resp->json)) {
        char err[64];
        snprintf(err, sizeof err, "Trakt playback failed (%d)", resp->status);
        playback_fail_or_stale(t, err, cb, uctx);
        return;
    }

    cJSON *items = cJSON_CreateArray();
    if (!items) {
        playback_fail_or_stale(t, "out of memory", cb, uctx);
        return;
    }
    const cJSON *elem = NULL;
    cJSON_ArrayForEach(elem, resp->json) {
        cJSON *it = trakt_to_item(elem);
        if (it) cJSON_AddItemToArray(items, it);
    }

    cJSON_Delete(t->cache_items);
    t->cache_items = items;
    t->cache_at = clock_now_ms();
    if (cb) cb(t->cache_items, NULL, uctx);
}

static void start_playback_fetch(Trakt *t, const char *client_id, const char *access_token,
                                 uint64_t was, TraktPlaybackCb cb, void *uctx)
{
    if (!client_id[0] || !access_token[0]) {
        playback_none(cb, uctx);
        return;
    }
    TraktJob *j = calloc(1, sizeof *j);
    if (!j) {
        playback_fail_or_stale(t, "out of memory", cb, uctx);
        return;
    }
    j->kind = JOB_PLAYBACK;
    j->was = was;
    j->playback_cb = cb;
    j->user_ctx = uctx;
    job_link(t, j);

    j->wid = trakt_http_async(t, "GET", "/sync/playback?extended=full&limit=20",
                              NULL, client_id, access_token, on_playback_resp, j);
    if (j->wid == 0) {
        job_unlink(t, j);
        free(j);
        playback_fail_or_stale(t, "failed to schedule request", cb, uctx);
    }
}

static void on_token_refresh_resp(Loop *loop, HttpJsonResp *resp, void *ctx)
{
    (void)loop;
    TraktJob *j = ctx;
    if (j->aborted || !j->t) {
        if (j->playback_cb) j->playback_cb(NULL, "cancelled", j->user_ctx);
        free(j);
        return;
    }
    Trakt *t = j->t;
    TraktPlaybackCb cb = j->playback_cb;
    void *uctx = j->user_ctx;
    char cid[256], tok[TOKEN_MAX];
    snprintf(cid, sizeof cid, "%s", j->client_id);
    snprintf(tok, sizeof tok, "%s", j->access_token);
    uint64_t was = j->was;
    job_unlink(t, j);
    free(j);

    if (resp->err != HTTP_OK) {
        playback_fail_or_stale(t, request_error(resp), cb, uctx);
        return;
    }

    if (was != t->sign_in) { /* signed out (or in again) while Trakt answered: these tokens aren't kept */
        cJSON *cfg = config_read();
        const char *now = cfg ? cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(cfg, "traktAccess")) : NULL;
        snprintf(tok, sizeof tok, "%s", now ? now : "");
        cJSON_Delete(cfg);
        start_playback_fetch(t, cid, tok, was, cb, uctx); /* (its list isn't kept either) */
        return;
    }

    if (resp->status == 200 && resp->json) {
        const char *new_acc = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(resp->json, "access_token"));
        if (new_acc && new_acc[0] && token_fits(resp->json, "access_token") &&
            token_fits(resp->json, "refresh_token")) {
            save_tokens(t, resp->json);
            log_msg("trakt: token refreshed");
            snprintf(tok, sizeof tok, "%s", new_acc);
            start_playback_fetch(t, cid, tok, was, cb, uctx);
            return;
        }
    }

    log_msg("trakt: refresh failed %d", resp->status);
    /* Try the old token; a 401 below disconnects cleanly. */
    start_playback_fetch(t, cid, tok, was, cb, uctx);
}

void trakt_playback(Trakt *t, TraktPlaybackCb cb, void *ctx)
{
    if (!t) {
        if (cb) cb(NULL, "Trakt not initialized", ctx);
        return;
    }
    if (t->cache_items && clock_now_ms() - t->cache_at < TRAKT_CACHE_MS) {
        if (cb) cb(t->cache_items, NULL, ctx);
        return;
    }

    cJSON *cfg = config_read();
    const char *cid = cfg ? cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(cfg, "traktClientId")) : NULL;
    const char *sec = cfg ? cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(cfg, "traktClientSecret")) : NULL;
    const char *acc = cfg ? cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(cfg, "traktAccess")) : NULL;
    const char *ref = cfg ? cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(cfg, "traktRefresh")) : NULL;
    const cJSON *exp = cfg ? cJSON_GetObjectItemCaseSensitive(cfg, "traktExpires") : NULL;
    int64_t expires_ms = cJSON_IsNumber(exp) ? (int64_t)exp->valuedouble : 0;

    if (!acc || !acc[0]) {
        cJSON_Delete(cfg);
        playback_none(cb, ctx);
        return;
    }

    char cid_copy[256], sec_copy[256], acc_copy[TOKEN_MAX], ref_copy[TOKEN_MAX];
    int has_cid = cid != NULL, has_ref = ref != NULL;
    snprintf(cid_copy, sizeof cid_copy, "%s", cid ? cid : "");
    snprintf(sec_copy, sizeof sec_copy, "%s", sec ? sec : "");
    snprintf(acc_copy, sizeof acc_copy, "%s", acc);
    snprintf(ref_copy, sizeof ref_copy, "%s", ref ? ref : "");
    cJSON_Delete(cfg);

    if (clock_now_ms() < expires_ms - TRAKT_REFRESH_ADV) {
        start_playback_fetch(t, cid_copy, acc_copy, t->sign_in, cb, ctx);
        return;
    }

    /* Refresh an hour before expiry */
    TraktJob *j = calloc(1, sizeof *j);
    if (!j) {
        playback_fail_or_stale(t, "out of memory", cb, ctx);
        return;
    }
    j->kind = JOB_TOKEN_REFRESH;
    j->was = t->sign_in;
    j->playback_cb = cb;
    j->user_ctx = ctx;
    snprintf(j->client_id, sizeof j->client_id, "%s", cid_copy);
    snprintf(j->client_secret, sizeof j->client_secret, "%s", sec_copy);
    snprintf(j->access_token, sizeof j->access_token, "%s", acc_copy);
    snprintf(j->refresh_token, sizeof j->refresh_token, "%s", ref_copy);
    job_link(t, j);

    cJSON *body = cJSON_CreateObject();
    if (has_ref) cJSON_AddStringToObject(body, "refresh_token", ref_copy);
    if (has_cid) cJSON_AddStringToObject(body, "client_id", cid_copy);
    cJSON_AddStringToObject(body, "redirect_uri", sec_copy[0] ? TRAKT_OOB_URI : TRAKT_LOCAL_URI);
    cJSON_AddStringToObject(body, "grant_type", "refresh_token");
    if (sec_copy[0]) cJSON_AddStringToObject(body, "client_secret", sec_copy);

    j->wid = trakt_http_async(t, "POST", "/oauth/token", body, NULL, NULL,
                              on_token_refresh_resp, j);
    cJSON_Delete(body);
    if (j->wid == 0) {
        job_unlink(t, j);
        free(j);
        playback_fail_or_stale(t, "failed to schedule refresh", cb, ctx);
    }
}

/* ------------------------------------------------------------------ lifecycle */

Trakt *trakt_new(Loop *loop, WorkPool *work)
{
    if (!loop || !work) return NULL;
    Trakt *t = calloc(1, sizeof *t);
    if (!t) return NULL;
    t->loop = loop;
    t->work = work;
    return t;
}

void trakt_free(Trakt *t)
{
    if (!t) return;
    if (t->poll_timer) {
        loop_timer_cancel(t->loop, t->poll_timer);
        t->poll_timer = 0;
    }
    while (t->jobs) {
        TraktJob *j = t->jobs;
        t->jobs = j->next;
        j->aborted = 1;
        j->t = NULL;
        if (j->wid) work_cancel(t->work, j->wid);
    }
    cJSON_Delete(t->cache_items);
    free(t);
}

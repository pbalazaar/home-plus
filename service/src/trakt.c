/* Home+ native service: Trakt.tv device sign-in and Continue Watching playback. */
#include "trakt.h"

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "http_client.h"
#include "js.h"
#include "people.h"
#include "util.h"

#define DEFAULT_TRAKT_API "https://api.trakt.tv"
#define DEFAULT_METAHUB   "https://images.metahub.space"
#define TRAKT_OOB_URI     "urn:ietf:wg:oauth:2.0:oob"
#define TRAKT_LOCAL_URI   "http://localhost"
#define TRAKT_TIMEOUT_MS  15000
#define TRAKT_CACHE_MS    60000
#define TRAKT_REFRESH_ADV (3600LL * 1000LL)
#define TOKEN_MAX         4096 /* a key or a token (a JWT may be some thousand characters; one longer is no sign-in) */

typedef struct TraktJob TraktJob;

/* Someone who asked for the list */
typedef struct Waiter {
    TraktPlaybackCb cb;
    void *ctx;
    struct Waiter *next;
} Waiter;

enum {
    JOB_DEVICE_CODE = 1,
    JOB_DEVICE_POLL = 2,
    JOB_LIST = 3 /* (its sign-in renewed first, when that's due) */
};

struct TraktJob {
    int kind;
    Trakt *t; /* NULL once detached/aborted */
    int aborted;
    WorkId wid;
    uint64_t poll_gen;
    uint64_t was; /* the sign-in a list was asked for (struct Trakt's sign_in) */
    unsigned turn; /* a code's: who was in use as it was asked for (people_turn) */
    char *refresh; /* a list's sign-in being renewed: with this, which Trakt takes once */

    TraktStatusCb status_cb;
    void *user_ctx;
    Waiter *waiters; /* a list's, in the order they asked */

    char client_id[TOKEN_MAX];
    char client_secret[TOKEN_MAX];
    char access_token[TOKEN_MAX];

    struct TraktJob *next;
};

struct Trakt {
    Loop *loop;
    WorkPool *work;

    int has_pending;
    char pending_user_code[64];
    char pending_url[256];
    char pending_device_code[256];
    char pending_client_id[TOKEN_MAX];
    char pending_client_secret[TOKEN_MAX];
    int64_t pending_expires_at;
    int64_t poll_interval_ms;
    LoopTimerId poll_timer;
    uint64_t poll_gen;
    cJSON *unsaved; /* what Trakt gave for the code, while config.json can't be written: it gives it once */

    /* Which sign-in it is: what Trakt says to the one before (new tokens, a list, "that token's no good")
     * isn't kept. */
    uint64_t sign_in;

    int64_t cache_at;
    cJSON *cache_items;

    TraktJob *jobs;
};

/* ------------------------------------------------------------------ helpers */

static void trakt_api_url(const char *path, char *out, size_t cap)
{
    char base[512];
    env_base("HOMEPLUS_TRAKT_API", DEFAULT_TRAKT_API, base, sizeof base);
    snprintf(out, cap, "%s%s", base, path ? path : "");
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
    cJSON_Delete(t->unsaved);
    t->unsaved = NULL;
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

/* 0, or -1 when config.json can't be written. Trakt gives new tokens once, for a code that's approved and for a refresh
 * token as it's used: those of a code wait until they can be saved, and a refresh is asked for only while
 * config_writable(). renewed: the refresh token they're for, whose sign-in may be put away by now (NULL: a code's). */
static int save_tokens(Trakt *t, const cJSON *tok_json, const char *renewed)
{
    const char *acc = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(tok_json, "access_token"));
    const char *ref = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(tok_json, "refresh_token"));
    double exp_s = js_number_or_0(js_get(tok_json, "expires_in"));
    if (exp_s <= 0) exp_s = 86400.0;
    int64_t expires_ms = clock_now_ms() + js_to_int64(exp_s * 1000.0);

    cJSON *cfg = config_read(), *own = renewed ? people_holder(cfg, "traktRefresh", renewed) : cfg;
    if (!own) own = cfg;
    cJSON_DeleteItemFromObjectCaseSensitive(own, "traktAccess");
    cJSON_DeleteItemFromObjectCaseSensitive(own, "traktRefresh");
    cJSON_DeleteItemFromObjectCaseSensitive(own, "traktExpires");
    cJSON_AddStringToObject(own, "traktAccess", acc ? acc : "");
    if (ref) cJSON_AddStringToObject(own, "traktRefresh", ref);
    cJSON_AddNumberToObject(own, "traktExpires", (double)expires_ms);
    int theirs = own != cfg;
    int rc = config_write(cfg);
    cJSON_Delete(cfg);
    if (rc != 0) return -1;
    if (theirs) return 0;

    cJSON_Delete(t->cache_items);
    t->cache_items = NULL;
    t->cache_at = 0;
    return 0;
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

cJSON *trakt_setup(Trakt *t, const char *client_id, const char *client_secret, LangProblem **err)
{
    char *cid = js_trimmed(client_id), *sec = js_trimmed(client_secret);
    cJSON *cfg = config_read();
    cJSON_DeleteItemFromObjectCaseSensitive(cfg, "traktClientId");
    cJSON_DeleteItemFromObjectCaseSensitive(cfg, "traktClientSecret");
    cJSON_AddStringToObject(cfg, "traktClientId", cid);
    cJSON_AddStringToObject(cfg, "traktClientSecret", sec);
    int rc = config_write(cfg);
    cJSON_Delete(cfg);
    free(cid);
    free(sec);
    if (rc == 0) return trakt_status_json(t);
    *err = problem_raw(CONFIG_NOT_WRITTEN);
    return NULL;
}

/* 0, or -1 when config.json can't be written: then it's still signed in */
static int sign_out(Trakt *t)
{
    cJSON *cfg = config_read();
    cJSON_DeleteItemFromObjectCaseSensitive(cfg, "traktAccess");
    cJSON_DeleteItemFromObjectCaseSensitive(cfg, "traktRefresh");
    cJSON_DeleteItemFromObjectCaseSensitive(cfg, "traktExpires");
    int rc = config_write(cfg);
    cJSON_Delete(cfg);
    if (rc != 0) return -1;
    trakt_switched(t);
    return 0;
}

void trakt_switched(Trakt *t)
{
    if (!t) return;
    t->sign_in++;
    cancel_poll_jobs(t);
    t->has_pending = 0;
    cJSON_Delete(t->cache_items);
    t->cache_items = NULL;
    t->cache_at = 0;
}

cJSON *trakt_disconnect(Trakt *t, LangProblem **err)
{
    if (sign_out(t) == 0) return trakt_status_json(t);
    *err = problem_raw(CONFIG_NOT_WRITTEN);
    return NULL;
}

/* ------------------------------------------------------------------ device OAuth flow */

static void on_poll_timer(Loop *loop, void *ctx);

static void schedule_poll(Trakt *t)
{
    if (t->poll_timer) loop_timer_cancel(t->loop, t->poll_timer);
    int64_t ms = t->poll_interval_ms > 0 ? t->poll_interval_ms : 5000;
    t->poll_timer = loop_timer_add(t->loop, ms, 0, on_poll_timer, t);
}

/* The code was approved, for these tokens. While they can't be saved they're kept, and the code stays on show. */
static void on_approved(Trakt *t, const cJSON *tokens)
{
    if (save_tokens(t, tokens, NULL) != 0) {
        log_msg("trakt: poll error %s", CONFIG_NOT_WRITTEN);
        if (!t->unsaved) t->unsaved = cJSON_Duplicate(tokens, 1);
        schedule_poll(t);
        return;
    }
    cJSON_Delete(t->unsaved);
    t->unsaved = NULL;
    t->sign_in++;
    t->has_pending = 0;
    log_msg("trakt: connected");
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
            on_approved(t, resp->json);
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
    if (t->unsaved) {
        on_approved(t, t->unsaved);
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
    if (j->t && j->turn != people_turn()) { /* a code for someone who isn't in use any more */
        job_unlink(j->t, j);
        j->t = NULL;
    }
    if (j->aborted || !j->t) { /* trakt_free(): whoever asked still hears back */
        if (j->status_cb) j->status_cb(NULL, "cancelled", j->user_ctx);
        free(j);
        return;
    }
    Trakt *t = j->t;
    TraktStatusCb cb = j->status_cb;
    void *uctx = j->user_ctx;
    char cid[TOKEN_MAX], sec[TOKEN_MAX];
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

    if ((ucode && strlen(ucode) >= sizeof t->pending_user_code) || (vurl && strlen(vurl) >= sizeof t->pending_url) ||
        (dcode && strlen(dcode) >= sizeof t->pending_device_code)) {
        if (cb) cb(NULL, "Trakt device code failed (200)", uctx);
        return;
    }

    double expires_s = js_number_or_0(js_get(resp->json, "expires_in"));
    double interval_s = js_number_or_0(js_get(resp->json, "interval"));
    if (expires_s <= 0) expires_s = 600.0;
    if (interval_s <= 0) interval_s = 5.0;
    int64_t interval_ms = js_to_int64(interval_s * 1000.0);
    if (interval_ms < 1) interval_ms = 1;

    cancel_poll_jobs(t);
    t->has_pending = 1;
    snprintf(t->pending_user_code, sizeof t->pending_user_code, "%s", ucode ? ucode : "");
    snprintf(t->pending_url, sizeof t->pending_url, "%s", vurl ? vurl : "");
    snprintf(t->pending_device_code, sizeof t->pending_device_code, "%s", dcode ? dcode : "");
    snprintf(t->pending_client_id, sizeof t->pending_client_id, "%s", cid);
    snprintf(t->pending_client_secret, sizeof t->pending_client_secret, "%s", sec);
    t->pending_expires_at = clock_now_ms() + js_to_int64(expires_s * 1000.0);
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
    j->turn = people_turn();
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
    double runtime = js_number_or_0(js_get(ep ? ep_obj : media, "runtime"));
    double progress = js_number_or_0(js_get(p, "progress")) / 100.0;
    if (progress < 0.0) progress = 0.0;
    if (progress > 1.0) progress = 1.0;

    int season = js_to_int(js_number(js_get(ep_obj, "season"))), episode = js_to_int(js_number(js_get(ep_obj, "number")));

    char id_buf[128];
    if (imdb[0]) {
        snprintf(id_buf, sizeof id_buf, "%s", imdb);
    } else {
        const cJSON *tid = cJSON_GetObjectItemCaseSensitive(ids, "trakt");
        if (cJSON_IsNumber(tid)) {
            snprintf(id_buf, sizeof id_buf, "trakt-%lld", (long long)js_to_int64(tid->valuedouble));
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
    env_base("HOMEPLUS_METAHUB", DEFAULT_METAHUB, meta, sizeof meta);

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
        int r = js_to_int(floor(runtime * (1.0 - progress) + 0.5));
        remaining_min = r < 1 ? 1 : r;
        position = js_to_int(floor(runtime * 60.0 * progress));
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

/* Everyone who asked hears the same: the list, or why there's no new one. items and err are borrowed. The job is gone by
 * then, and the list a copy: an answer may lead to another question, or to a sign-out. */
static void list_answer(TraktJob *j, const cJSON *items, const char *err)
{
    cJSON *list = items ? cJSON_Duplicate(items, 1) : NULL;
    Waiter *w = j->waiters;
    job_unlink(j->t, j);
    free(j->refresh);
    free(j);
    while (w) {
        Waiter *next = w->next;
        if (w->cb) w->cb(list, err ? err : list ? NULL : "out of memory", w->ctx);
        free(w);
        w = next;
    }
    cJSON_Delete(list);
}

/* An outage doesn't empty the shelf: the last list stays. (It gets no younger: the next question goes to Trakt.) */
static void list_failed(TraktJob *j, const char *err)
{
    Trakt *t = j->t;
    if (t->cache_items) log_msg("trakt: refresh failed, keeping the last list: %s", err);
    list_answer(j, t->cache_items, err);
}

static void list_empty(TraktJob *j)
{
    cJSON *none = cJSON_CreateArray();
    list_answer(j, none, NULL);
    cJSON_Delete(none);
}

static void on_list_resp(Loop *loop, HttpJsonResp *resp, void *ctx)
{
    (void)loop;
    TraktJob *j = ctx;
    if (j->aborted) {
        list_answer(j, NULL, "cancelled");
        return;
    }
    Trakt *t = j->t;
    if (j->was != t->sign_in) { /* signed out (or in again) while Trakt answered: what it said isn't kept */
        list_empty(j);
        return;
    }
    if (resp->err != HTTP_OK) {
        list_failed(j, request_error(resp));
        return;
    }
    if (resp->status == 401) {
        log_msg("trakt: token rejected; sign in again");
        if (sign_out(t) == 0) list_empty(j);
        else list_failed(j, CONFIG_NOT_WRITTEN);
        return;
    }
    if (resp->status != 200 || !cJSON_IsArray(resp->json)) {
        char err[64];
        snprintf(err, sizeof err, "Trakt playback failed (%d)", resp->status);
        list_failed(j, err);
        return;
    }

    cJSON *items = cJSON_CreateArray();
    const cJSON *elem = NULL;
    cJSON_ArrayForEach(elem, resp->json) {
        cJSON *it = trakt_to_item(elem);
        if (it) cJSON_AddItemToArray(items, it);
    }
    cJSON_Delete(t->cache_items);
    t->cache_items = items;
    t->cache_at = clock_now_ms();
    list_answer(j, items, NULL);
}

static void list_fetch(TraktJob *j)
{
    if (!j->client_id[0]) {
        list_empty(j);
        return;
    }
    j->wid = trakt_http_async(j->t, "GET", "/sync/playback?extended=full&limit=20",
                              NULL, j->client_id, j->access_token, on_list_resp, j);
    if (j->wid == 0) list_failed(j, "failed to schedule request");
}

static void on_renewal_resp(Loop *loop, HttpJsonResp *resp, void *ctx)
{
    (void)loop;
    TraktJob *j = ctx;
    if (j->aborted) {
        list_answer(j, NULL, "cancelled");
        return;
    }
    Trakt *t = j->t;
    j->wid = 0;
    const char *acc = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(resp->json, "access_token"));
    int renewed = resp->err == HTTP_OK && resp->status == 200 && acc && acc[0] && token_fits(resp->json, "access_token") &&
                  token_fits(resp->json, "refresh_token");
    if (j->was != t->sign_in) {
        /* Another person came into use while Trakt answered: the tokens are kept for whoever they're of, as Trakt gives them
         * once. Is that the one in use again, the list goes on as theirs. Signed out (or in again), they're nobody's. */
        cJSON *cfg = config_read(), *own = people_holder(cfg, "traktRefresh", j->refresh);
        int here = own == cfg, away = own && !here;
        cJSON_Delete(cfg);
        if (away && renewed && save_tokens(t, resp->json, j->refresh) == 0) log_msg("trakt: token refreshed, of someone not in use");
        if (!here) {
            list_empty(j);
            return;
        }
        j->was = t->sign_in;
    }
    if (resp->err != HTTP_OK) {
        list_failed(j, request_error(resp));
        return;
    }
    if (renewed) {
        if (save_tokens(t, resp->json, j->refresh) != 0) {
            list_failed(j, CONFIG_NOT_WRITTEN);
            return;
        }
        log_msg("trakt: token refreshed");
        snprintf(j->access_token, sizeof j->access_token, "%s", acc);
    } else { /* the old token is tried: a 401 signs out */
        log_msg("trakt: refresh failed %d", resp->status);
    }
    free(j->refresh);
    j->refresh = NULL;
    list_fetch(j);
}

static void list_renew(TraktJob *j, const char *refresh)
{
    j->refresh = refresh ? strdup(refresh) : NULL;
    cJSON *body = cJSON_CreateObject();
    if (refresh) cJSON_AddStringToObject(body, "refresh_token", refresh);
    if (j->client_id[0]) cJSON_AddStringToObject(body, "client_id", j->client_id);
    cJSON_AddStringToObject(body, "redirect_uri", j->client_secret[0] ? TRAKT_OOB_URI : TRAKT_LOCAL_URI);
    cJSON_AddStringToObject(body, "grant_type", "refresh_token");
    if (j->client_secret[0]) cJSON_AddStringToObject(body, "client_secret", j->client_secret);
    j->wid = trakt_http_async(j->t, "POST", "/oauth/token", body, NULL, NULL, on_renewal_resp, j);
    cJSON_Delete(body);
    if (j->wid == 0) list_failed(j, "failed to schedule refresh");
}

/* The list is asked for once at a time, and whoever wants it meanwhile hears with the one who asked. (Two at once could
 * both renew the sign-in: Trakt takes a refresh token once, so the second would lose it.) */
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

    Waiter *w = calloc(1, sizeof *w);
    if (!w) {
        if (cb) cb(NULL, "out of memory", ctx);
        return;
    }
    *w = (Waiter){ cb, ctx, NULL };
    cJSON *cfg = config_read();
    for (TraktJob *j = t->jobs; j; j = j->next) {
        /* (or this sign-in is being renewed since before someone else was in use for a while) */
        if (j->kind != JOB_LIST || (j->was != t->sign_in && !(j->refresh && !strcmp(j->refresh, js_str(cfg, "traktRefresh"))))) continue;
        cJSON_Delete(cfg);
        Waiter **last = &j->waiters;
        while (*last) last = &(*last)->next;
        *last = w;
        return;
    }

    TraktJob *j = calloc(1, sizeof *j);
    if (!j) {
        cJSON_Delete(cfg);
        free(w);
        if (cb) cb(NULL, "out of memory", ctx);
        return;
    }
    j->kind = JOB_LIST;
    j->was = t->sign_in;
    j->waiters = w;
    job_link(t, j);

    snprintf(j->client_id, sizeof j->client_id, "%s", js_str(cfg, "traktClientId"));
    snprintf(j->client_secret, sizeof j->client_secret, "%s", js_str(cfg, "traktClientSecret"));
    snprintf(j->access_token, sizeof j->access_token, "%s", js_str(cfg, "traktAccess"));
    const cJSON *exp = cJSON_GetObjectItemCaseSensitive(cfg, "traktExpires");
    int64_t expires_ms = cJSON_IsNumber(exp) ? js_to_int64(exp->valuedouble) : 0;
    if (!j->access_token[0]) list_empty(j);
    else if (clock_now_ms() < expires_ms - TRAKT_REFRESH_ADV) list_fetch(j);
    else if (!config_writable()) list_failed(j, CONFIG_NOT_WRITTEN);
    else list_renew(j, cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(cfg, "traktRefresh")));
    cJSON_Delete(cfg);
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
    cJSON_Delete(t->unsaved);
    free(t);
}

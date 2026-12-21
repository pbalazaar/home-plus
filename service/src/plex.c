/* Home+ native service: Plex PIN sign-in, server ranking, Continue Watching. See plex.h. */
#include "plex.h"
#include "http_client.h"
#include "lang.h"
#include "service.h"
#include "util.h"

#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define PLEX_CACHE_TTL_MS   (60 * 1000LL)
#define PLEX_POLL_DEFAULT_MS 3000
#define PLEX_IDENTITY_MS    4000
#define PLEX_MAX_ITEMS      16

typedef struct {
    int active;
    int finishing; /* approved, its sign-in under way: it doesn't run out any more */
    char id[64];
    char code[64];
    char qr[1024];
    int64_t expires_at;
} PlexPending;

typedef struct {
    int valid;
    char token[MEDIA_TOKEN_MAX];
    char url[1024];
    char server[256];
    char server_token[MEDIA_TOKEN_MAX];
    char user[256];
} PlexAccount;

typedef struct PlexWorkNode {
    WorkId wid;
    struct PlexWorkNode *next;
} PlexWorkNode;

struct Plex {
    int refs;
    int destroyed;

    Loop *loop;
    WorkPool *work;
    MediaHooks hooks;
    char version[64];

    char plex_tv[512];
    char plex_clients[512];
    int allow_loopback;

    PlexPending pending;
    char error[512];

    LoopTimerId poll_timer;
    WorkId poll_wid;
    uint64_t poll_gen;
    int link_poll_ms;

    int64_t cache_at;
    cJSON *cache_items;

    PlexWorkNode *works;
};

/* ------------------------------------------------------------------ helpers */

static void plex_ref(Plex *p)
{
    if (p) p->refs++;
}

static void plex_unref(Plex *p)
{
    if (!p) return;
    p->refs--;
    if (p->refs > 0) return;
    if (p->cache_items) cJSON_Delete(p->cache_items);
    while (p->works) {
        PlexWorkNode *w = p->works;
        p->works = w->next;
        free(w);
    }
    free(p);
}

static void plex_track_work(Plex *p, WorkId wid)
{
    if (!p || wid == 0) return;
    PlexWorkNode *n = malloc(sizeof *n);
    if (!n) return;
    n->wid = wid;
    n->next = p->works;
    p->works = n;
}

static void plex_untrack_work(Plex *p, WorkId wid)
{
    if (!p || wid == 0) return;
    PlexWorkNode **pp = &p->works;
    while (*pp) {
        if ((*pp)->wid == wid) {
            PlexWorkNode *hit = *pp;
            *pp = hit->next;
            free(hit);
            return;
        }
        pp = &(*pp)->next;
    }
}

static cJSON *plex_read_cfg(Plex *p)
{
    cJSON *cfg = (p && p->hooks.read_config)
        ? p->hooks.read_config(p->hooks.ctx)
        : config_read();
    if (!cfg || !cJSON_IsObject(cfg)) {
        cJSON_Delete(cfg);
        return cJSON_CreateObject();
    }
    return cfg;
}

static int plex_write_cfg(Plex *p, const cJSON *cfg)
{
    if (!cfg) return -1;
    if (p && p->hooks.write_config) return p->hooks.write_config(cfg, p->hooks.ctx);
    return config_write(cfg);
}

static void plex_log(Plex *p, const char *fmt, ...)
    __attribute__((format(printf, 2, 3)));

static void plex_log(Plex *p, const char *fmt, ...)
{
    char buf[1024];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    if (p && p->hooks.log_fn) p->hooks.log_fn(buf, p->hooks.ctx);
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

static int json_truthy(const cJSON *obj, const char *key)
{
    if (!obj || !cJSON_IsObject(obj)) return 0;
    const cJSON *it = cJSON_GetObjectItemCaseSensitive(obj, key);
    if (!it) return 0;
    if (cJSON_IsTrue(it)) return 1;
    if (cJSON_IsNumber(it)) return it->valuedouble != 0.0;
    if (cJSON_IsString(it) && it->valuestring) return it->valuestring[0] != '\0';
    return 0;
}

static void strip_trailing_slashes(char *s)
{
    size_t len = strlen(s);
    while (len > 0 && s[len - 1] == '/') s[--len] = '\0';
}

/* ------------------------------------------------------------------ lifecycle */

Plex *plex_new(Loop *loop, WorkPool *work, const MediaHooks *hooks)
{
    if (!loop || !work) return NULL;
    Plex *p = calloc(1, sizeof *p);
    if (!p) return NULL;
    p->refs = 1;
    p->loop = loop;
    p->work = work;
    p->link_poll_ms = PLEX_POLL_DEFAULT_MS;
    if (hooks) p->hooks = *hooks;
    const char *ver = (hooks && hooks->version && hooks->version[0]) ? hooks->version : HOMEPLUS_VERSION;
    snprintf(p->version, sizeof p->version, "%s", ver);

    const char *tv = env_str("HOMEPLUS_PLEX_TV", "https://plex.tv");
    const char *cli = env_str("HOMEPLUS_PLEX_CLIENTS", "https://clients.plex.tv");
    const char *env_cli = env_str("HOMEPLUS_PLEX_CLIENTS", NULL);
    const char *env_strict = env_str("HOMEPLUS_PLEX_STRICT", NULL);
    snprintf(p->plex_tv, sizeof p->plex_tv, "%s", tv);
    snprintf(p->plex_clients, sizeof p->plex_clients, "%s", cli);
    p->allow_loopback = (env_cli != NULL && env_strict == NULL) ? 1 : 0;
    return p;
}

void plex_free(Plex *p)
{
    if (!p || p->destroyed) return;
    p->destroyed = 1;
    if (p->poll_timer) {
        loop_timer_cancel(p->loop, p->poll_timer);
        p->poll_timer = 0;
    }
    p->poll_gen++;
    for (PlexWorkNode *w = p->works; w; w = w->next) {
        work_cancel(p->work, w->wid);
    }
    plex_unref(p);
}

void plex_set_link_poll_ms(Plex *p, int poll_ms)
{
    if (p && poll_ms > 0) p->link_poll_ms = poll_ms;
}

int plex_valid_server_uri(const Plex *p, const char *uri)
{
    if (!p || !uri || !uri[0]) return 0;
    ParsedUrl u;
    if (url_parse(uri, &u) != 0) return 0;
    if (strcmp(u.scheme, "http") != 0 && strcmp(u.scheme, "https") != 0) return 0;
    return p->allow_loopback || !on_this_tv(u.host);
}

/* ------------------------------------------------------------------ account / headers / status */

static int plex_account(Plex *p, PlexAccount *out)
{
    memset(out, 0, sizeof *out);
    cJSON *cfg = plex_read_cfg(p);
    const cJSON *a = cJSON_GetObjectItemCaseSensitive(cfg, "plex");
    if (cJSON_IsObject(a)) {
        out->valid = 1;
        snprintf(out->token, sizeof out->token, "%s", json_str(a, "token"));
        snprintf(out->url, sizeof out->url, "%s", json_str(a, "url"));
        snprintf(out->server, sizeof out->server, "%s", json_str(a, "server"));
        snprintf(out->server_token, sizeof out->server_token, "%s", json_str(a, "serverToken"));
        snprintf(out->user, sizeof out->user, "%s", json_str(a, "user"));
    }
    cJSON_Delete(cfg);
    return out->valid;
}

static void plex_client_id(Plex *p, char *buf, size_t cap)
{
    buf[0] = '\0';
    cJSON *cfg = plex_read_cfg(p);
    const cJSON *cur = cJSON_GetObjectItemCaseSensitive(cfg, "plexClient");
    if (cJSON_IsString(cur) && cur->valuestring && cur->valuestring[0]) {
        snprintf(buf, cap, "%s", cur->valuestring);
        cJSON_Delete(cfg);
        return;
    }
    char hex[25];
    if (random_hex(hex, 12) != 0) snprintf(hex, sizeof hex, "000000000000000000000000");
    cJSON_DeleteItemFromObjectCaseSensitive(cfg, "plexClient");
    cJSON_AddStringToObject(cfg, "plexClient", hex);
    (void)plex_write_cfg(p, cfg);
    cJSON_Delete(cfg);
    snprintf(buf, cap, "%s", hex);
}

typedef struct {
    Plex *p;
    WorkId wid;
    HttpJsonCb cb;
    void *user_ctx;
} PlexHttpWrap;

static void on_plex_http_done(Loop *loop, HttpJsonResp *resp, void *ctx)
{
    PlexHttpWrap *w = ctx;
    plex_untrack_work(w->p, w->wid);
    if (w->cb) {
        if (w->p->destroyed) {
            HttpJsonResp cr;
            memset(&cr, 0, sizeof cr);
            cr.err = HTTP_ERR_CANCELLED;
            snprintf(cr.error, sizeof cr.error, "request cancelled");
            w->cb(loop, &cr, w->user_ctx);
        } else {
            w->cb(loop, resp, w->user_ctx);
        }
    }
    plex_unref(w->p);
    free(w);
}

static WorkId plex_http_json(Plex *p, const char *method, const char *url,
                             const char *token, int timeout_ms,
                             HttpJsonCb cb, void *ctx)
{
    if (!p || p->destroyed || !url || !cb) return 0;

    char cid[64];
    plex_client_id(p, cid, sizeof cid);

    HttpClientHeader hdrs[7];
    size_t n = 0;
    hdrs[n++] = (HttpClientHeader){ "X-Plex-Product", "Home+" };
    hdrs[n++] = (HttpClientHeader){ "X-Plex-Version", p->version };
    hdrs[n++] = (HttpClientHeader){ "X-Plex-Client-Identifier", cid };
    hdrs[n++] = (HttpClientHeader){ "X-Plex-Platform", "webOS" };
    hdrs[n++] = (HttpClientHeader){ "X-Plex-Device", "LG TV" };
    hdrs[n++] = (HttpClientHeader){ "X-Plex-Device-Name", "Home+" };
    if (token && token[0]) {
        hdrs[n++] = (HttpClientHeader){ "X-Plex-Token", token };
    }

    PlexHttpWrap *w = calloc(1, sizeof *w);
    if (!w) return 0;
    w->p = p;
    plex_ref(p);
    w->cb = cb;
    w->user_ctx = ctx;

    w->wid = http_request_json_async(p->work, p->loop, method, url, hdrs, n,
                                     NULL, 0, timeout_ms, on_plex_http_done, w);
    if (w->wid == 0) {
        plex_unref(p);
        free(w);
        return 0;
    }
    plex_track_work(p, w->wid);
    return w->wid;
}

cJSON *plex_status(Plex *p)
{
    cJSON *st = cJSON_CreateObject();
    if (!st) return NULL;
    if (!p || p->destroyed) return st;

    PlexAccount a;
    int has = plex_account(p, &a);
    if (p->pending.active && !p->pending.finishing && clock_now_ms() > p->pending.expires_at) {
        p->pending.active = 0;
    }

    cJSON_AddBoolToObject(st, "connected", has && a.server_token[0] != '\0');
    cJSON_AddStringToObject(st, "server", has ? a.server : "");
    cJSON_AddStringToObject(st, "user", has ? a.user : "");
    if (p->pending.active) {
        cJSON *pend = cJSON_CreateObject();
        cJSON_AddStringToObject(pend, "code", p->pending.code);
        cJSON_AddStringToObject(pend, "url", "plex.tv/link");
        cJSON_AddStringToObject(pend, "qr", p->pending.qr);
        cJSON_AddItemToObject(st, "pending", pend);
    } else {
        cJSON_AddNullToObject(st, "pending");
    }
    cJSON_AddStringToObject(st, "error", p->error);
    return st;
}

cJSON *plex_disconnect(Plex *p)
{
    if (!p || p->destroyed) return cJSON_CreateObject();
    cJSON *cfg = plex_read_cfg(p);
    cJSON_DeleteItemFromObjectCaseSensitive(cfg, "plex");
    (void)plex_write_cfg(p, cfg);
    cJSON_Delete(cfg);

    if (p->poll_timer) {
        loop_timer_cancel(p->loop, p->poll_timer);
        p->poll_timer = 0;
    }
    /* A sign-in being finished runs its course and is dropped then (the servers are tried either way) */
    if (p->poll_wid && !p->pending.finishing) work_cancel(p->work, p->poll_wid);
    p->poll_wid = 0;
    p->poll_gen++;
    memset(&p->pending, 0, sizeof p->pending);
    p->error[0] = '\0';
    if (p->cache_items) {
        cJSON_Delete(p->cache_items);
        p->cache_items = NULL;
    }
    p->cache_at = 0;
    return plex_status(p);
}

/* ------------------------------------------------------------------ server discovery & finish */

typedef struct {
    char uri[1024];
    int local;
    int relay;
} PlexConn;

typedef struct {
    const cJSON *obj;
    int owned;
} PlexSrv;

typedef struct {
    char uri[1024];
    char server[256];
    char server_token[MEDIA_TOKEN_MAX];
} PlexCandidate;

static int provides_server(const char *provides)
{
    if (!provides || !provides[0]) return 0;
    const char *p = provides;
    while (*p) {
        const char *comma = strchr(p, ',');
        size_t len = comma ? (size_t)(comma - p) : strlen(p);
        if (len == 6 && memcmp(p, "server", 6) == 0) return 1;
        if (!comma) break;
        p = comma + 1;
    }
    return 0;
}

static int cmp_plex_srv(const void *a, const void *b)
{
    const PlexSrv *sa = a, *sb = b;
    return (sb->owned ? 1 : 0) - (sa->owned ? 1 : 0);
}

static int cmp_plex_conn(const void *a, const void *b)
{
    const PlexConn *ca = a, *cb = b;
    int ra = ca->relay ? 2 : (ca->local ? 0 : 1);
    int rb = cb->relay ? 2 : (cb->local ? 0 : 1);
    return ra - rb;
}

typedef struct {
    Plex *p;
    uint64_t gen;
    char auth_token[MEDIA_TOKEN_MAX];
    PlexCandidate *cands;
    int ncands;
    int idx;
    PlexCandidate chosen;
} FinishCtx;

/* The sign-in is over, done or not: its code goes, unless a sign-out or another code has taken its place. */
static void finish_ctx_free(FinishCtx *fc)
{
    if (!fc) return;
    if (!fc->p->destroyed && fc->gen == fc->p->poll_gen) memset(&fc->p->pending, 0, sizeof fc->p->pending);
    free(fc->cands);
    plex_unref(fc->p);
    free(fc);
}

static void on_user_resp(Loop *loop, HttpJsonResp *resp, void *ctx)
{
    (void)loop;
    FinishCtx *fc = ctx;
    Plex *p = fc->p;
    if (fc->gen == p->poll_gen) p->poll_wid = 0;
    if (p->destroyed || fc->gen != p->poll_gen) {
        finish_ctx_free(fc);
        return;
    }

    char user[256] = "";
    if (resp->err == HTTP_OK && resp->json && cJSON_IsObject(resp->json)) {
        const char *u = json_str(resp->json, "username");
        const char *t = json_str(resp->json, "title");
        snprintf(user, sizeof user, "%s", u[0] ? u : t);
    }

    cJSON *cfg = plex_read_cfg(p);
    cJSON *obj = cJSON_CreateObject();
    if (obj) {
        cJSON_AddStringToObject(obj, "token", fc->auth_token);
        cJSON_AddStringToObject(obj, "user", user);
        cJSON_AddStringToObject(obj, "url", fc->chosen.uri);
        cJSON_AddStringToObject(obj, "server", fc->chosen.server);
        cJSON_AddStringToObject(obj, "serverToken", fc->chosen.server_token);
        cJSON_DeleteItemFromObjectCaseSensitive(cfg, "plex");
        cJSON_AddItemToObject(cfg, "plex", obj);
        (void)plex_write_cfg(p, cfg);
    }
    cJSON_Delete(cfg);

    if (p->cache_items) {
        cJSON_Delete(p->cache_items);
        p->cache_items = NULL;
    }
    p->cache_at = 0;
    plex_log(p, "plex: connected to %s at %s", fc->chosen.server, fc->chosen.uri);
    finish_ctx_free(fc);
}

static void probe_next_candidate(FinishCtx *fc);

static void on_identity_resp(Loop *loop, HttpJsonResp *resp, void *ctx)
{
    (void)loop;
    FinishCtx *fc = ctx;
    Plex *p = fc->p;
    if (fc->gen == p->poll_gen) p->poll_wid = 0;
    if (p->destroyed) {
        finish_ctx_free(fc);
        return;
    }

    if (resp->err == HTTP_OK && resp->status == 200) {
        if (fc->gen != p->poll_gen) { /* signed out, or another code asked for: nothing is kept */
            finish_ctx_free(fc);
            return;
        }
        fc->chosen = fc->cands[fc->idx];
        strip_trailing_slashes(fc->chosen.uri);

        char user_url[1024];
        snprintf(user_url, sizeof user_url, "%s/api/v2/user", p->plex_tv);
        WorkId wid = plex_http_json(p, "GET", user_url, fc->auth_token, 0, on_user_resp, fc);
        if (wid == 0) {
            /* Save account with empty user name if user lookup couldn't be scheduled */
            HttpJsonResp empty;
            memset(&empty, 0, sizeof empty);
            empty.err = HTTP_ERR_IO;
            on_user_resp(p->loop, &empty, fc);
            return;
        }
        p->poll_wid = wid;
        return;
    }

    fc->idx++;
    probe_next_candidate(fc);
}

static void probe_next_candidate(FinishCtx *fc)
{
    Plex *p = fc->p;
    while (fc->idx < fc->ncands) {
        const PlexCandidate *c = &fc->cands[fc->idx];
        char id_url[1280];
        snprintf(id_url, sizeof id_url, "%s/identity", c->uri);
        WorkId wid = plex_http_json(p, "GET", id_url, c->server_token, PLEX_IDENTITY_MS,
                                    on_identity_resp, fc);
        if (wid != 0) {
            if (fc->gen == p->poll_gen) p->poll_wid = wid;
            return;
        }
        fc->idx++;
    }

    /* No candidate answered */
    if (fc->gen == p->poll_gen) {
        snprintf(p->error, sizeof p->error, "%s",
                 tr("Signed in, but none of your Plex servers answered from this TV."));
    }
    finish_ctx_free(fc);
}

static void on_resources_resp(Loop *loop, HttpJsonResp *resp, void *ctx)
{
    (void)loop;
    FinishCtx *fc = ctx;
    Plex *p = fc->p;
    if (fc->gen == p->poll_gen) p->poll_wid = 0;
    if (p->destroyed) {
        finish_ctx_free(fc);
        return;
    }

    if (resp->err != HTTP_OK) {
        plex_log(p, "plex: poll error %s", resp->error);
        finish_ctx_free(fc);
        return;
    }
    if (resp->status != 200 || !cJSON_IsArray(resp->json)) {
        plex_log(p, "plex: poll error Plex didn't list your servers (%d)", resp->status);
        finish_ctx_free(fc);
        return;
    }

    int total = cJSON_GetArraySize(resp->json);
    PlexSrv *srvs = total > 0 ? calloc((size_t)total, sizeof *srvs) : NULL;
    int nsrvs = 0;
    if (srvs) {
        const cJSON *d = NULL;
        cJSON_ArrayForEach(d, resp->json) {
            if (!cJSON_IsObject(d)) continue;
            if (!provides_server(json_str(d, "provides"))) continue;
            srvs[nsrvs].obj = d;
            srvs[nsrvs].owned = json_truthy(d, "owned");
            nsrvs++;
        }
        stable_sort(srvs, (size_t)nsrvs, sizeof *srvs, cmp_plex_srv);
    }

    int cand_cap = 0;
    for (int i = 0; i < nsrvs; i++) {
        const cJSON *s = srvs[i].obj;
        const cJSON *conns_json = cJSON_GetObjectItemCaseSensitive(s, "connections");
        if (!cJSON_IsArray(conns_json)) continue;
        int nconns = cJSON_GetArraySize(conns_json);
        if (nconns <= 0) continue;

        PlexConn *conns = calloc((size_t)nconns, sizeof *conns);
        if (!conns) continue;
        int k = 0;
        const cJSON *c = NULL;
        cJSON_ArrayForEach(c, conns_json) {
            if (!cJSON_IsObject(c)) continue;
            const char *uri = json_str(c, "uri");
            if (!uri[0] || strlen(uri) >= sizeof conns[k].uri) continue;
            snprintf(conns[k].uri, sizeof conns[k].uri, "%s", uri);
            conns[k].local = json_truthy(c, "local");
            conns[k].relay = json_truthy(c, "relay");
            k++;
        }
        stable_sort(conns, (size_t)k, sizeof *conns, cmp_plex_conn);

        const char *sname = json_str(s, "name");
        const char *stok = json_str(s, "accessToken");
        const char *use_tok = stok[0] ? stok : fc->auth_token;
        if (strlen(use_tok) >= sizeof(((PlexAccount *)0)->server_token)) continue;

        for (int j = 0; j < k; j++) {
            if (!plex_valid_server_uri(p, conns[j].uri)) continue;
            if (fc->ncands >= cand_cap) {
                int ncap = cand_cap ? cand_cap * 2 : 8;
                PlexCandidate *nc = realloc(fc->cands, (size_t)ncap * sizeof *nc);
                if (!nc) break;
                fc->cands = nc;
                cand_cap = ncap;
            }
            PlexCandidate *dst = &fc->cands[fc->ncands++];
            memset(dst, 0, sizeof *dst);
            snprintf(dst->uri, sizeof dst->uri, "%s", conns[j].uri);
            snprintf(dst->server, sizeof dst->server, "%s", sname);
            snprintf(dst->server_token, sizeof dst->server_token, "%s", use_tok);
        }
        free(conns);
    }
    free(srvs);

    fc->idx = 0;
    probe_next_candidate(fc);
}

static void start_finish(Plex *p, uint64_t gen, const char *auth_token)
{
    FinishCtx *fc = calloc(1, sizeof *fc);
    if (!fc) {
        memset(&p->pending, 0, sizeof p->pending);
        return;
    }
    fc->p = p;
    plex_ref(p);
    fc->gen = gen;
    snprintf(fc->auth_token, sizeof fc->auth_token, "%s", auth_token);

    char url[1024];
    snprintf(url, sizeof url, "%s/api/v2/resources?includeHttps=1&includeRelay=1", p->plex_clients);
    WorkId wid = plex_http_json(p, "GET", url, auth_token, 0, on_resources_resp, fc);
    if (wid == 0) {
        finish_ctx_free(fc);
        return;
    }
    p->poll_wid = wid;
}

/* ------------------------------------------------------------------ PIN sign-in & polling */

typedef struct {
    Plex *p;
    uint64_t gen;
} PinPollCtx;

static void plex_schedule_poll(Plex *p);

static void on_pin_poll_resp(Loop *loop, HttpJsonResp *resp, void *ctx)
{
    (void)loop;
    PinPollCtx *pc = ctx;
    Plex *p = pc->p;
    uint64_t gen = pc->gen;
    free(pc);

    if (gen == p->poll_gen) p->poll_wid = 0;
    if (p->destroyed || gen != p->poll_gen || !p->pending.active) {
        plex_unref(p);
        return;
    }
    if (resp->err != HTTP_OK) {
        plex_log(p, "plex: poll error %s", resp->error);
        plex_schedule_poll(p);
        plex_unref(p);
        return;
    }
    const char *tok = json_str(resp->json, "authToken");
    if (resp->status == 200 && resp->json && tok[0] && strlen(tok) < sizeof(((PlexAccount *)0)->token)) {
        /* The code stays on show until the sign-in is finished (or has failed), so a look at the status
         * meanwhile doesn't find neither a code nor an account. */
        p->pending.finishing = 1;
        start_finish(p, gen, tok);
        plex_unref(p);
        return;
    }
    if (resp->status == 404) {
        snprintf(p->error, sizeof p->error, "%s", tr("The code expired. Try again."));
        memset(&p->pending, 0, sizeof p->pending);
        plex_unref(p);
        return;
    }

    plex_schedule_poll(p);
    plex_unref(p);
}

static void on_pin_poll_timer(Loop *loop, void *ctx)
{
    (void)loop;
    Plex *p = ctx;
    p->poll_timer = 0;
    if (p->destroyed || !p->pending.active) return;
    if (clock_now_ms() > p->pending.expires_at) {
        memset(&p->pending, 0, sizeof p->pending);
        return;
    }

    PinPollCtx *pc = calloc(1, sizeof *pc);
    if (!pc) {
        plex_schedule_poll(p);
        return;
    }
    pc->p = p;
    plex_ref(p);
    pc->gen = p->poll_gen;

    char url[1024];
    snprintf(url, sizeof url, "%s/api/v2/pins/%s", p->plex_tv, p->pending.id);
    WorkId wid = plex_http_json(p, "GET", url, NULL, 0, on_pin_poll_resp, pc);
    if (wid == 0) {
        plex_unref(p);
        free(pc);
        plex_schedule_poll(p);
        return;
    }
    p->poll_wid = wid;
}

static void plex_schedule_poll(Plex *p)
{
    if (!p || p->destroyed || !p->pending.active) return;
    if (p->poll_timer) loop_timer_cancel(p->loop, p->poll_timer);
    p->poll_timer = loop_timer_add(p->loop, p->link_poll_ms, 0, on_pin_poll_timer, p);
}

typedef struct {
    Plex *p;
    PlexStatusCb cb;
    void *user_ctx;
} StartPinCtx;

static void on_create_pin_resp(Loop *loop, HttpJsonResp *resp, void *ctx)
{
    StartPinCtx *sc = ctx;
    Plex *p = sc->p;
    if (p->destroyed) {
        if (sc->cb) sc->cb(loop, NULL, "cancelled", sc->user_ctx);
        plex_unref(p);
        free(sc);
        return;
    }
    if (resp->err != HTTP_OK) {
        if (sc->cb) sc->cb(loop, NULL, resp->error[0] ? resp->error : "Plex PIN request failed", sc->user_ctx);
        plex_unref(p);
        free(sc);
        return;
    }
    const char *code = json_str(resp->json, "code");
    if ((resp->status != 200 && resp->status != 201) || !resp->json || !code[0] ||
        strlen(code) >= sizeof p->pending.code || strlen(json_str(resp->json, "id")) >= sizeof p->pending.id) {
        char *msg = lang_fmt_dup(tr("Plex didn't give a code (%d)."), resp->status);
        snprintf(p->error, sizeof p->error, "%s", msg ? msg : "");
        free(msg);
        if (sc->cb) sc->cb(loop, plex_status(p), NULL, sc->user_ctx);
        plex_unref(p);
        free(sc);
        return;
    }

    int finishing = p->pending.finishing; /* (the code before this one was approved, and is being finished) */
    memset(&p->pending, 0, sizeof p->pending);
    p->pending.active = 1;
    const cJSON *id_it = cJSON_GetObjectItemCaseSensitive(resp->json, "id");
    if (cJSON_IsString(id_it) && id_it->valuestring) {
        snprintf(p->pending.id, sizeof p->pending.id, "%s", id_it->valuestring);
    } else if (cJSON_IsNumber(id_it)) {
        snprintf(p->pending.id, sizeof p->pending.id, "%lld", (long long)id_it->valuedouble);
    }
    snprintf(p->pending.code, sizeof p->pending.code, "%s", code);
    snprintf(p->pending.qr, sizeof p->pending.qr, "%s", json_str(resp->json, "qr"));
    int64_t exp_s = json_i64(resp->json, "expiresIn");
    if (exp_s <= 0) exp_s = 900;
    p->pending.expires_at = clock_now_ms() + exp_s * 1000LL;
    plex_log(p, "plex: link code issued");

    if (p->poll_timer) {
        loop_timer_cancel(p->loop, p->poll_timer);
        p->poll_timer = 0;
    }
    if (p->poll_wid && !finishing) work_cancel(p->work, p->poll_wid);
    p->poll_wid = 0;
    p->poll_gen++;
    plex_schedule_poll(p);

    if (sc->cb) sc->cb(loop, plex_status(p), NULL, sc->user_ctx);
    plex_unref(p);
    free(sc);
}

int plex_start_link(Plex *p, PlexStatusCb cb, void *ctx)
{
    if (!p || p->destroyed || !cb) return -1;
    p->error[0] = '\0';

    StartPinCtx *sc = calloc(1, sizeof *sc);
    if (!sc) return -1;
    sc->p = p;
    plex_ref(p);
    sc->cb = cb;
    sc->user_ctx = ctx;

    char url[1024];
    snprintf(url, sizeof url, "%s/api/v2/pins", p->plex_tv);
    if (plex_http_json(p, "POST", url, NULL, 0, on_create_pin_resp, sc) == 0) {
        plex_unref(p);
        free(sc);
        return -1;
    }
    return 0;
}

/* ------------------------------------------------------------------ toItem & items */

static void build_photo_url(const PlexAccount *a, const char *path,
                            int w, int h, char *out, size_t cap)
{
    out[0] = '\0';
    if (!path || !path[0]) return;
    char *enc = media_uri_component(path);
    if (!enc) return;
    snprintf(out, cap,
             "%s/photo/:/transcode?width=%d&height=%d&minSize=1&upscale=1&url=%s&X-Plex-Token=%s",
             a->url, w, h, enc, a->server_token);
    free(enc);
}

static void format_iso_epoch_sec(int64_t sec, char *out, size_t cap)
{
    if (sec <= 0) {
        out[0] = '\0';
        return;
    }
    time_t t = (time_t)sec;
    struct tm tm;
    gmtime_r(&t, &tm);
    snprintf(out, cap, "%04d-%02d-%02dT%02d:%02d:%02d.000Z",
             tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday,
             tm.tm_hour, tm.tm_min, tm.tm_sec);
}

static cJSON *plex_to_item(const PlexAccount *a, const cJSON *m)
{
    if (!a || !m || !cJSON_IsObject(m)) return NULL;

    int ep = (strcmp(json_str(m, "type"), "episode") == 0);
    const char *art = json_str(m, "art");
    if (!art[0]) art = json_str(m, "grandparentArt");
    const char *thumb = json_str(m, "thumb");

    int64_t duration = json_i64(m, "duration");
    int64_t offset = json_i64(m, "viewOffset");

    const char *clear_url = "";
    const cJSON *images = cJSON_GetObjectItemCaseSensitive(m, "Image");
    if (cJSON_IsArray(images)) {
        const cJSON *im = NULL;
        cJSON_ArrayForEach(im, images) {
            if (cJSON_IsObject(im) && strcmp(json_str(im, "type"), "clearLogo") == 0) {
                clear_url = json_str(im, "url");
                break;
            }
        }
    }

    char id_buf[128] = "";
    const cJSON *rk = cJSON_GetObjectItemCaseSensitive(m, "ratingKey");
    if (cJSON_IsString(rk) && rk->valuestring) {
        snprintf(id_buf, sizeof id_buf, "%s", rk->valuestring);
    } else if (cJSON_IsNumber(rk)) {
        snprintf(id_buf, sizeof id_buf, "%lld", (long long)rk->valuedouble);
    }

    const char *gp_title = json_str(m, "grandparentTitle");
    const char *title = json_str(m, "title");
    const char *name = (ep && gp_title[0]) ? gp_title : title;

    char background[MEDIA_TOKEN_MAX + 2048] = "";
    build_photo_url(a, art[0] ? art : thumb, 1920, 1080, background, sizeof background);

    char thumbnail[MEDIA_TOKEN_MAX + 2048] = "";
    const char *thumb_src = ep ? (thumb[0] ? thumb : art) : (art[0] ? art : thumb);
    build_photo_url(a, thumb_src, 480, 270, thumbnail, sizeof thumbnail);

    char logo[MEDIA_TOKEN_MAX + 2048] = "";
    if (clear_url[0]) {
        const char *sep = strchr(clear_url, '?') ? "&" : "?";
        snprintf(logo, sizeof logo, "%s%s%sX-Plex-Token=%s",
                 a->url, clear_url, sep, a->server_token);
    }

    double progress = 0.0;
    if (duration != 0) {
        progress = (double)offset / (double)duration;
        if (progress < 0.0) progress = 0.0;
        if (progress > 1.0) progress = 1.0;
    }

    int remaining_min = 0;
    if (duration != 0) {
        double mins = (double)(duration - offset) / 60000.0;
        int rounded = (int)floor(mins + 0.5);
        remaining_min = rounded > 1 ? rounded : 1;
    }

    char last_watched[64] = "";
    format_iso_epoch_sec(json_i64(m, "lastViewedAt"), last_watched, sizeof last_watched);

    cJSON *out = cJSON_CreateObject();
    if (!out) return NULL;
    cJSON_AddStringToObject(out, "id", id_buf);
    cJSON_AddStringToObject(out, "source", "plex");
    cJSON_AddStringToObject(out, "type", ep ? "series" : "movie");
    cJSON_AddStringToObject(out, "name", name);
    cJSON_AddStringToObject(out, "background", background);
    cJSON_AddStringToObject(out, "thumbnail", thumbnail);
    cJSON_AddStringToObject(out, "logo", logo);
    cJSON_AddStringToObject(out, "poster", "");
    cJSON_AddNumberToObject(out, "season", ep ? (double)json_i64(m, "parentIndex") : 0);
    cJSON_AddNumberToObject(out, "episode", ep ? (double)json_i64(m, "index") : 0);
    cJSON_AddNumberToObject(out, "progress", progress);
    cJSON_AddNumberToObject(out, "remainingMin", remaining_min);
    cJSON_AddStringToObject(out, "lastWatched", last_watched);
    cJSON_AddStringToObject(out, "deepLink", "");
    return out;
}

typedef struct {
    Plex *p;
    PlexAccount acct;
    PlexItemsCb cb;
    void *user_ctx;
    cJSON *immediate_items;
} PlexItemsCtx;

/* Is a, an account read before something was awaited, still the one signed in? (not after a sign-out, or
 * another sign-in) */
static int plex_current(Plex *p, const PlexAccount *a)
{
    PlexAccount now;
    return plex_account(p, &now) && strcmp(now.server_token, a->server_token) == 0 && strcmp(now.url, a->url) == 0;
}

static void plex_items_ctx_free(PlexItemsCtx *ic)
{
    if (!ic) return;
    if (ic->immediate_items) cJSON_Delete(ic->immediate_items);
    plex_unref(ic->p);
    free(ic);
}

static void plex_items_fail_or_keep(Loop *loop, PlexItemsCtx *ic, const char *err_msg)
{
    Plex *p = ic->p;
    if (p->cache_items) {
        plex_log(p, "plex: refresh failed, keeping the last list: %s", err_msg);
        p->cache_at = clock_now_ms();
        cJSON *clone = cJSON_Duplicate(p->cache_items, 1);
        if (ic->cb) ic->cb(loop, clone, NULL, ic->user_ctx);
        else cJSON_Delete(clone);
    } else {
        if (ic->cb) ic->cb(loop, NULL, err_msg, ic->user_ctx);
    }
    plex_items_ctx_free(ic);
}

/* Signed out (or in as another) while the server answered: what it said isn't kept, nor acted on. */
static void plex_items_dropped(Loop *loop, PlexItemsCtx *ic)
{
    cJSON *empty = cJSON_CreateArray();
    if (ic->cb) ic->cb(loop, empty, NULL, ic->user_ctx);
    else cJSON_Delete(empty);
    plex_items_ctx_free(ic);
}

static void plex_finish_items_list(Loop *loop, PlexItemsCtx *ic, cJSON *mapped_items)
{
    Plex *p = ic->p;
    if (p->cache_items) cJSON_Delete(p->cache_items);
    p->cache_items = mapped_items;
    p->cache_at = clock_now_ms();
    cJSON *clone = cJSON_Duplicate(p->cache_items, 1);
    if (ic->cb) ic->cb(loop, clone, NULL, ic->user_ctx);
    else cJSON_Delete(clone);
    plex_items_ctx_free(ic);
}

static void on_ondeck_resp(Loop *loop, HttpJsonResp *resp, void *ctx)
{
    PlexItemsCtx *ic = ctx;
    Plex *p = ic->p;
    if (p->destroyed) {
        if (ic->cb) ic->cb(loop, NULL, "cancelled", ic->user_ctx);
        plex_items_ctx_free(ic);
        return;
    }
    if (resp->err != HTTP_OK) {
        plex_items_fail_or_keep(loop, ic, resp->error[0] ? resp->error : "On Deck failed");
        return;
    }
    if (!plex_current(p, &ic->acct)) {
        plex_items_dropped(loop, ic);
        return;
    }
    if (resp->status == 401) {
        plex_log(p, "plex: token rejected; sign in again");
        cJSON *st = plex_disconnect(p);
        cJSON_Delete(st);
        cJSON *empty = cJSON_CreateArray();
        if (ic->cb) ic->cb(loop, empty, NULL, ic->user_ctx);
        else cJSON_Delete(empty);
        plex_items_ctx_free(ic);
        return;
    }
    if (resp->status != 200) {
        char msg[128];
        snprintf(msg, sizeof msg, "Plex Continue Watching failed (%d)", resp->status);
        plex_items_fail_or_keep(loop, ic, msg);
        return;
    }

    cJSON *out = cJSON_CreateArray();
    const cJSON *mc = resp->json ? cJSON_GetObjectItemCaseSensitive(resp->json, "MediaContainer") : NULL;
    const cJSON *meta = mc ? cJSON_GetObjectItemCaseSensitive(mc, "Metadata") : NULL;
    if (cJSON_IsArray(meta)) {
        const cJSON *m = NULL;
        cJSON_ArrayForEach(m, meta) {
            if (cJSON_GetArraySize(out) >= PLEX_MAX_ITEMS) break;
            cJSON *it = plex_to_item(&ic->acct, m);
            if (it) cJSON_AddItemToArray(out, it);
        }
    }
    plex_finish_items_list(loop, ic, out);
}

static void on_hubs_resp(Loop *loop, HttpJsonResp *resp, void *ctx)
{
    PlexItemsCtx *ic = ctx;
    Plex *p = ic->p;
    if (p->destroyed) {
        if (ic->cb) ic->cb(loop, NULL, "cancelled", ic->user_ctx);
        plex_items_ctx_free(ic);
        return;
    }
    if (resp->err != HTTP_OK) {
        plex_items_fail_or_keep(loop, ic, resp->error[0] ? resp->error : "Continue Watching failed");
        return;
    }
    if (resp->status == 404) {
        char url[1280];
        snprintf(url, sizeof url, "%s/library/onDeck", ic->acct.url);
        if (plex_http_json(p, "GET", url, ic->acct.server_token, 0, on_ondeck_resp, ic) == 0) {
            plex_items_fail_or_keep(loop, ic, "out of memory");
        }
        return;
    }
    if (!plex_current(p, &ic->acct)) {
        plex_items_dropped(loop, ic);
        return;
    }
    if (resp->status == 401) {
        plex_log(p, "plex: token rejected; sign in again");
        cJSON *st = plex_disconnect(p);
        cJSON_Delete(st);
        cJSON *empty = cJSON_CreateArray();
        if (ic->cb) ic->cb(loop, empty, NULL, ic->user_ctx);
        else cJSON_Delete(empty);
        plex_items_ctx_free(ic);
        return;
    }
    if (resp->status != 200) {
        char msg[128];
        snprintf(msg, sizeof msg, "Plex Continue Watching failed (%d)", resp->status);
        plex_items_fail_or_keep(loop, ic, msg);
        return;
    }

    cJSON *out = cJSON_CreateArray();
    const cJSON *mc = resp->json ? cJSON_GetObjectItemCaseSensitive(resp->json, "MediaContainer") : NULL;
    const cJSON *hubs = mc ? cJSON_GetObjectItemCaseSensitive(mc, "Hub") : NULL;
    if (cJSON_IsArray(hubs)) {
        const cJSON *hub = NULL;
        cJSON_ArrayForEach(hub, hubs) {
            const cJSON *meta = cJSON_IsObject(hub) ? cJSON_GetObjectItemCaseSensitive(hub, "Metadata") : NULL;
            if (!cJSON_IsArray(meta)) continue;
            const cJSON *m = NULL;
            cJSON_ArrayForEach(m, meta) {
                if (cJSON_GetArraySize(out) >= PLEX_MAX_ITEMS) break;
                cJSON *it = plex_to_item(&ic->acct, m);
                if (it) cJSON_AddItemToArray(out, it);
            }
            if (cJSON_GetArraySize(out) >= PLEX_MAX_ITEMS) break;
        }
    }
    plex_finish_items_list(loop, ic, out);
}

static void on_plex_items_immediate(Loop *loop, void *ctx)
{
    PlexItemsCtx *ic = ctx;
    if (ic->cb) {
        if (ic->p->destroyed) {
            ic->cb(loop, NULL, "cancelled", ic->user_ctx);
        } else {
            cJSON *out = ic->immediate_items;
            ic->immediate_items = NULL;
            ic->cb(loop, out, NULL, ic->user_ctx);
        }
    }
    plex_items_ctx_free(ic);
}

int plex_items(Plex *p, PlexItemsCb cb, void *ctx)
{
    if (!p || p->destroyed || !cb) return -1;

    PlexItemsCtx *ic = calloc(1, sizeof *ic);
    if (!ic) return -1;
    ic->p = p;
    plex_ref(p);
    ic->cb = cb;
    ic->user_ctx = ctx;

    if (p->cache_items && (clock_now_ms() - p->cache_at) < PLEX_CACHE_TTL_MS) {
        ic->immediate_items = cJSON_Duplicate(p->cache_items, 1);
        if (loop_post(p->loop, on_plex_items_immediate, ic) < 0) {
            plex_items_ctx_free(ic);
            return -1;
        }
        return 0;
    }

    if (!plex_account(p, &ic->acct) || !ic->acct.server_token[0]) {
        ic->immediate_items = cJSON_CreateArray();
        if (loop_post(p->loop, on_plex_items_immediate, ic) < 0) {
            plex_items_ctx_free(ic);
            return -1;
        }
        return 0;
    }

    char url[1280];
    snprintf(url, sizeof url, "%s/hubs/continueWatching?count=16", ic->acct.url);
    if (plex_http_json(p, "GET", url, ic->acct.server_token, 0, on_hubs_resp, ic) == 0) {
        plex_items_ctx_free(ic);
        return -1;
    }
    return 0;
}

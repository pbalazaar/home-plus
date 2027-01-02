/* Home+ native service: Jellyfin Quick Connect, Continue Watching, and PlayNow. See jellyfin.h. */
#include "jellyfin.h"
#include "js.h"
#include "people.h"
#include "util.h"

#include <ctype.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#define TV_DEVICE          "LG Smart TV"
/* Native Jelly's own name for this TV: a title goes to it only when it's the app that was opened, and never to another */
#define NATIVE_JELLY_APP    "com.sostk.nativejelly"
#define NATIVE_JELLY_DEVICE "Native Jelly (LG TV)"
#define SESSION_WAIT_MS    25000
#define START_WAIT_MS      15000
#define POLL_MS            1000
#define REGISTER_MS        4000
#define QC_POLL_DEFAULT_MS 3000
#define QC_TTL_MS          (10 * 60 * 1000LL)

static const char *const JELLYFIN_RESUME_ROUTES[] = {
    "/UserItems/Resume?userId=%s&",
    "/Users/%s/Items/Resume?"
};

typedef struct {
    int active;
    int finishing; /* approved, its sign-in under way: it doesn't run out meanwhile */
    char code[128];
    char secret[256];
    char url[1024];
    char name[256];
    int64_t expires_at;
} QcPending;

typedef struct PlayRun PlayRun;

struct Jellyfin {
    int refs;
    int destroyed;

    Loop *loop;
    WorkPool *work;
    MediaServer *server;

    QcPending pending;
    char error[512];
    int not_found;

    LoopTimerId poll_timer;
    WorkId poll_wid;
    uint64_t poll_gen;
    char app_user[256]; /* jellyfin_app_user() */
    int link_poll_ms;

    JellyfinPlayId next_play_id;
    PlayRun *plays;
};

/* ------------------------------------------------------------------ helpers */

static void jf_ref(Jellyfin *jf)
{
    if (jf) jf->refs++;
}

static void jf_unref(Jellyfin *jf)
{
    if (!jf) return;
    jf->refs--;
    if (jf->refs > 0) return;
    free(jf);
}

static void on_jf_forgotten(void *ctx)
{
    Jellyfin *jf = ctx;
    if (!jf) return;
    if (jf->poll_timer) {
        loop_timer_cancel(jf->loop, jf->poll_timer);
        jf->poll_timer = 0;
    }
    if (jf->poll_wid) {
        work_cancel(jf->work, jf->poll_wid);
        jf->poll_wid = 0;
    }
    jf->poll_gen++;
    memset(&jf->pending, 0, sizeof jf->pending);
    jf->error[0] = '\0';
    jf->not_found = 0;
}

/* ------------------------------------------------------------------ lifecycle */

Jellyfin *jellyfin_new(Loop *loop, WorkPool *work, const MediaHooks *hooks)
{
    if (!loop || !work) return NULL;
    Jellyfin *jf = calloc(1, sizeof *jf);
    if (!jf) return NULL;
    jf->refs = 1;
    jf->loop = loop;
    jf->work = work;
    jf->link_poll_ms = QC_POLL_DEFAULT_MS;
    jf->next_play_id = 1;

    MediaServerOpts opts;
    memset(&opts, 0, sizeof opts);
    opts.loop = loop;
    opts.work = work;
    opts.id = "jellyfin";
    opts.name = "Jellyfin";
    opts.api = "";
    opts.resume_route_fmts = JELLYFIN_RESUME_ROUTES;
    opts.resume_route_count = (int)(sizeof JELLYFIN_RESUME_ROUTES / sizeof JELLYFIN_RESUME_ROUTES[0]);
    opts.on_forgotten = on_jf_forgotten;
    opts.forgotten_ctx = jf;
    if (hooks) opts.hooks = *hooks;

    jf->server = media_server_new(&opts);
    if (!jf->server) {
        free(jf);
        return NULL;
    }
    return jf;
}

static void play_cancel_all(Jellyfin *jf);

const char *jellyfin_app_user(const Jellyfin *jf) { return jf ? jf->app_user : ""; }

void jellyfin_switched(Jellyfin *jf)
{
    if (jf && !jf->destroyed) media_server_switched(jf->server);
}

void jellyfin_free(Jellyfin *jf)
{
    if (!jf || jf->destroyed) return;
    jf->destroyed = 1;
    if (jf->poll_timer) {
        loop_timer_cancel(jf->loop, jf->poll_timer);
        jf->poll_timer = 0;
    }
    if (jf->poll_wid) {
        work_cancel(jf->work, jf->poll_wid);
        jf->poll_wid = 0;
    }
    jf->poll_gen++;
    play_cancel_all(jf);
    if (jf->server) {
        media_server_free(jf->server);
        jf->server = NULL;
    }
    jf_unref(jf);
}

MediaServer *jellyfin_server(Jellyfin *jf)
{
    return jf ? jf->server : NULL;
}

void jellyfin_set_link_poll_ms(Jellyfin *jf, int poll_ms)
{
    if (jf && poll_ms > 0) jf->link_poll_ms = poll_ms;
}

/* ------------------------------------------------------------------ status / setServer / disconnect / items */

cJSON *jellyfin_status(Jellyfin *jf)
{
    if (!jf || jf->destroyed || !jf->server) return cJSON_CreateObject();
    if (jf->pending.active && !jf->pending.finishing && clock_now_ms() > jf->pending.expires_at) {
        jf->pending.active = 0;
    }
    cJSON *st = media_server_status(jf->server);
    if (!st) return NULL;
    if (jf->pending.active) {
        cJSON *p = cJSON_CreateObject();
        cJSON_AddStringToObject(p, "code", jf->pending.code);
        cJSON_AddStringToObject(p, "server", jf->pending.name);
        cJSON_AddItemToObject(st, "pending", p);
    } else {
        cJSON_AddNullToObject(st, "pending");
    }
    cJSON_AddBoolToObject(st, "notFound", jf->not_found != 0);
    cJSON_AddStringToObject(st, "error", jf->error);
    return st;
}

cJSON *jellyfin_set_server(Jellyfin *jf, const char *url, LangProblem **err_out)
{
    if (err_out) *err_out = NULL;
    if (!jf || jf->destroyed || !jf->server) return NULL;
    if (media_server_set_server(jf->server, url, err_out) != 0) return NULL;
    jf->error[0] = '\0';
    jf->not_found = 0;
    return jellyfin_status(jf);
}

typedef struct {
    Jellyfin *jf;
    JellyfinStatusCb cb;
    void *user_ctx;
} DisconnectCtx;

static void on_disconnect_done(Loop *loop, const char *err, void *ctx)
{
    DisconnectCtx *dc = ctx;
    if (dc->jf->destroyed) err = "cancelled";
    if (dc->cb) dc->cb(loop, err ? NULL : jellyfin_status(dc->jf), err, dc->user_ctx);
    jf_unref(dc->jf);
    free(dc);
}

int jellyfin_disconnect(Jellyfin *jf, JellyfinStatusCb cb, void *ctx)
{
    if (!jf || jf->destroyed || !jf->server) return -1;
    DisconnectCtx *dc = calloc(1, sizeof *dc);
    if (!dc) return -1;
    dc->jf = jf;
    jf_ref(jf);
    dc->cb = cb;
    dc->user_ctx = ctx;
    if (media_server_sign_out(jf->server, on_disconnect_done, dc) != 0) {
        jf_unref(jf);
        free(dc);
        return -1;
    }
    return 0;
}

int jellyfin_items(Jellyfin *jf, int fresh, MediaItemsCb cb, void *ctx)
{
    if (!jf || jf->destroyed || !jf->server) return -1;
    return media_server_items(jf->server, fresh, cb, ctx);
}

int jellyfin_known(Jellyfin *jf, const char *title_id, MediaKnownCb cb, void *ctx)
{
    if (!jf || jf->destroyed || !jf->server) return -1;
    return media_server_known(jf->server, title_id, cb, ctx);
}

/* ------------------------------------------------------------------ Quick Connect */

typedef struct {
    Jellyfin *jf;
    uint64_t gen;
    char url[1024];
    char name[256];
    char secret[256];
} QcPollCtx;

static void qc_schedule_poll(Jellyfin *jf);

static void on_qc_finish_resp(Loop *loop, HttpJsonResp *resp, void *ctx)
{
    (void)loop;
    QcPollCtx *pc = ctx;
    Jellyfin *jf = pc->jf;
    if (pc->gen == jf->poll_gen) {
        jf->poll_wid = 0;
        jf->pending.finishing = 0;
    }

    if (jf->destroyed || pc->gen != jf->poll_gen) {
        jf_unref(jf);
        free(pc);
        return;
    }
    if (resp->err != HTTP_OK) {
        media_server_log(jf->server, "jellyfin: poll error %s", resp->error);
        qc_schedule_poll(jf);
        jf_unref(jf);
        free(pc);
        return;
    }
    const char *tok = js_str(resp->json, "AccessToken");
    const cJSON *user = cJSON_GetObjectItemCaseSensitive(resp->json, "User");
    if (resp->status != 200 || !resp->json || !tok[0] || strlen(tok) >= sizeof(((MediaAccount *)0)->token) ||
        strlen(js_str(user, "Id")) >= sizeof(((MediaAccount *)0)->user_id)) { /* (one cut short is no sign-in) */
        media_server_log(jf->server, "jellyfin: poll error sign-in failed (%d)", resp->status);
        qc_schedule_poll(jf);
        jf_unref(jf);
        free(pc);
        return;
    }

    MediaAccount acct;
    memset(&acct, 0, sizeof acct);
    acct.valid = 1;
    snprintf(acct.url, sizeof acct.url, "%s", pc->url);
    snprintf(acct.name, sizeof acct.name, "%s", pc->name);
    snprintf(acct.user_id, sizeof acct.user_id, "%s", js_str(user, "Id"));
    snprintf(acct.user, sizeof acct.user, "%s", js_str(user, "Name"));
    snprintf(acct.token, sizeof acct.token, "%s", tok);

    if (media_server_remember(jf->server, &acct) == 0) {
        memset(&jf->pending, 0, sizeof jf->pending);
    } else {
        media_server_log(jf->server, "jellyfin: poll error %s", CONFIG_NOT_WRITTEN);
        qc_schedule_poll(jf);
    }
    jf_unref(jf);
    free(pc);
}

static void on_qc_connect_resp(Loop *loop, HttpJsonResp *resp, void *ctx)
{
    (void)loop;
    QcPollCtx *pc = ctx;
    Jellyfin *jf = pc->jf;
    if (pc->gen == jf->poll_gen) jf->poll_wid = 0;

    if (jf->destroyed || pc->gen != jf->poll_gen || !jf->pending.active) {
        jf_unref(jf);
        free(pc);
        return;
    }
    if (resp->err != HTTP_OK) {
        media_server_log(jf->server, "jellyfin: poll error %s", resp->error);
        qc_schedule_poll(jf);
        jf_unref(jf);
        free(pc);
        return;
    }
    if (resp->status == 200 && resp->json && js_yes(js_get(resp->json, "Authenticated"))) {
        char url[1280];
        snprintf(url, sizeof url, "%s/Users/AuthenticateWithQuickConnect", pc->url);
        char auth_val[512];
        media_server_auth_header(jf->server, NULL, auth_val, sizeof auth_val);
        HttpClientHeader hdrs[2] = {
            { "Authorization", auth_val },
            { "X-Emby-Authorization", auth_val }
        };
        cJSON *body = cJSON_CreateObject();
        cJSON_AddStringToObject(body, "Secret", pc->secret);
        char *body_str = cJSON_PrintUnformatted(body);
        cJSON_Delete(body);
        if (!body_str) {
            qc_schedule_poll(jf);
            jf_unref(jf);
            free(pc);
            return;
        }
        WorkId wid = media_server_request_json(jf->server, "POST", url, hdrs, 2,
                                               body_str, strlen(body_str), 0,
                                               on_qc_finish_resp, pc);
        free(body_str);
        if (wid == 0) {
            qc_schedule_poll(jf);
            jf_unref(jf);
            free(pc);
            return;
        }
        jf->poll_wid = wid;
        jf->pending.finishing = 1; /* one that ran out while the server signs it in would look like one signed out of */
        return;
    }
    if (resp->status == 404) {
        snprintf(jf->error, sizeof jf->error, "%s", tr("The code expired. Try again."));
        memset(&jf->pending, 0, sizeof jf->pending);
        jf_unref(jf);
        free(pc);
        return;
    }

    qc_schedule_poll(jf);
    jf_unref(jf);
    free(pc);
}

static void on_qc_poll_timer(Loop *loop, void *ctx)
{
    (void)loop;
    Jellyfin *jf = ctx;
    jf->poll_timer = 0;
    if (jf->destroyed || !jf->pending.active) return;
    if (clock_now_ms() > jf->pending.expires_at) {
        memset(&jf->pending, 0, sizeof jf->pending);
        return;
    }

    QcPollCtx *pc = calloc(1, sizeof *pc);
    if (!pc) {
        qc_schedule_poll(jf);
        return;
    }
    pc->jf = jf;
    jf_ref(jf);
    pc->gen = jf->poll_gen;
    snprintf(pc->url, sizeof pc->url, "%s", jf->pending.url);
    snprintf(pc->name, sizeof pc->name, "%s", jf->pending.name);
    snprintf(pc->secret, sizeof pc->secret, "%s", jf->pending.secret);

    char *enc = url_encode(pc->secret);
    if (!enc) {
        jf_unref(jf);
        free(pc);
        qc_schedule_poll(jf);
        return;
    }
    char url[1536];
    snprintf(url, sizeof url, "%s/QuickConnect/Connect?secret=%s", pc->url, enc);
    free(enc);

    char auth_val[512];
    media_server_auth_header(jf->server, NULL, auth_val, sizeof auth_val);
    HttpClientHeader hdrs[2] = {
        { "Authorization", auth_val },
        { "X-Emby-Authorization", auth_val }
    };
    WorkId wid = media_server_request_json(jf->server, "GET", url, hdrs, 2, NULL, 0, 0,
                                           on_qc_connect_resp, pc);
    if (wid == 0) {
        jf_unref(jf);
        free(pc);
        qc_schedule_poll(jf);
        return;
    }
    jf->poll_wid = wid;
}

static void qc_schedule_poll(Jellyfin *jf)
{
    if (!jf || jf->destroyed || !jf->pending.active) return;
    if (jf->poll_timer) loop_timer_cancel(jf->loop, jf->poll_timer);
    jf->poll_timer = loop_timer_add(jf->loop, jf->link_poll_ms, 0, on_qc_poll_timer, jf);
}

typedef struct {
    Jellyfin *jf;
    char url[1024];
    char name[256];
    JellyfinStatusCb cb;
    void *user_ctx;
    unsigned turn; /* who's in use (people_turn) */
} StartLinkCtx;

static void start_link_free(StartLinkCtx *sc)
{
    if (!sc) return;
    jf_unref(sc->jf);
    free(sc);
}

static void on_initiate_resp(Loop *loop, HttpJsonResp *resp, void *ctx)
{
    StartLinkCtx *sc = ctx;
    Jellyfin *jf = sc->jf;
    if (jf->destroyed || sc->turn != people_turn()) {
        if (sc->cb) sc->cb(loop, NULL, "cancelled", sc->user_ctx);
        start_link_free(sc);
        return;
    }
    if (resp->err != HTTP_OK) {
        if (sc->cb) sc->cb(loop, NULL, resp->error[0] ? resp->error : "Quick Connect failed", sc->user_ctx);
        start_link_free(sc);
        return;
    }
    if (resp->status == 401 || resp->status == 403) {
        snprintf(jf->error, sizeof jf->error, "%s",
                 tr("Quick Connect is off on this server. Turn it on in Jellyfin: Dashboard → General."));
        if (sc->cb) sc->cb(loop, jellyfin_status(jf), NULL, sc->user_ctx);
        start_link_free(sc);
        return;
    }
    const char *secret = js_str(resp->json, "Secret");
    if (resp->status != 200 || !resp->json || !secret[0] || strlen(secret) >= sizeof jf->pending.secret ||
        strlen(js_str(resp->json, "Code")) >= sizeof jf->pending.code) {
        char *msg = lang_fmt_dup(tr("%s didn't start Quick Connect (%d)."), sc->name, resp->status);
        snprintf(jf->error, sizeof jf->error, "%s", msg ? msg : "");
        free(msg);
        if (sc->cb) sc->cb(loop, jellyfin_status(jf), NULL, sc->user_ctx);
        start_link_free(sc);
        return;
    }

    memset(&jf->pending, 0, sizeof jf->pending);
    jf->pending.active = 1;
    snprintf(jf->pending.code, sizeof jf->pending.code, "%s", js_str(resp->json, "Code"));
    snprintf(jf->pending.secret, sizeof jf->pending.secret, "%s", secret);
    snprintf(jf->pending.url, sizeof jf->pending.url, "%s", sc->url);
    snprintf(jf->pending.name, sizeof jf->pending.name, "%s", sc->name);
    jf->pending.expires_at = clock_now_ms() + QC_TTL_MS;
    media_server_log(jf->server, "jellyfin: Quick Connect code issued by %s", sc->name);

    if (jf->poll_timer) {
        loop_timer_cancel(jf->loop, jf->poll_timer);
        jf->poll_timer = 0;
    }
    if (jf->poll_wid) {
        work_cancel(jf->work, jf->poll_wid);
        jf->poll_wid = 0;
    }
    jf->poll_gen++;
    qc_schedule_poll(jf);

    if (sc->cb) sc->cb(loop, jellyfin_status(jf), NULL, sc->user_ctx);
    start_link_free(sc);
}

static void start_link_initiate(StartLinkCtx *sc)
{
    Jellyfin *jf = sc->jf;
    char url[1280];
    snprintf(url, sizeof url, "%s/QuickConnect/Initiate", sc->url);

    char auth_val[512];
    media_server_auth_header(jf->server, NULL, auth_val, sizeof auth_val);
    HttpClientHeader hdrs[2] = {
        { "Authorization", auth_val },
        { "X-Emby-Authorization", auth_val }
    };
    if (media_server_request_json(jf->server, "POST", url, hdrs, 2, NULL, 0, 0,
                                  on_initiate_resp, sc) == 0) {
        if (sc->cb) sc->cb(jf->loop, NULL, "out of memory", sc->user_ctx);
        start_link_free(sc);
    }
}

static void on_start_link_discover(Loop *loop, const MediaDiscovered *servers,
                                   int count, void *ctx)
{
    StartLinkCtx *sc = ctx;
    Jellyfin *jf = sc->jf;
    if (jf->destroyed || sc->turn != people_turn()) {
        if (sc->cb) sc->cb(loop, NULL, "cancelled", sc->user_ctx);
        start_link_free(sc);
        return;
    }
    media_server_log(jf->server, "jellyfin: found %d server(s)", count);
    if (count <= 0 || !servers) {
        jf->not_found = 1;
        snprintf(jf->error, sizeof jf->error, "%s", tr("No Jellyfin server found on this network."));
        if (sc->cb) sc->cb(loop, jellyfin_status(jf), NULL, sc->user_ctx);
        start_link_free(sc);
        return;
    }
    snprintf(sc->url, sizeof sc->url, "%s", servers[0].url);
    snprintf(sc->name, sizeof sc->name, "%s", servers[0].name[0] ? servers[0].name : "Jellyfin");
    start_link_initiate(sc);
}

int jellyfin_start_link(Jellyfin *jf, JellyfinStatusCb cb, void *ctx)
{
    if (!jf || jf->destroyed || !jf->server || !cb) return -1;
    jf->error[0] = '\0';
    jf->not_found = 0;

    StartLinkCtx *sc = calloc(1, sizeof *sc);
    if (!sc) return -1;
    sc->turn = people_turn();
    sc->jf = jf;
    jf_ref(jf);
    sc->cb = cb;
    sc->user_ctx = ctx;

    cJSON *st = media_server_status(jf->server);
    const char *given = js_str(st, "serverUrl");
    if (given[0]) {
        snprintf(sc->url, sizeof sc->url, "%s", given);
        snprintf(sc->name, sizeof sc->name, "Jellyfin");
        cJSON_Delete(st);
        start_link_initiate(sc);
        return 0;
    }
    cJSON_Delete(st);

    if (media_server_discover(jf->server, 0, on_start_link_discover, sc) != 0) {
        start_link_free(sc);
        return -1;
    }
    return 0;
}

/* ------------------------------------------------------------------ session matching */

/* Normalize IPv4-mapped IPv6 addresses (::ffff:192.168.1.50 -> 192.168.1.50). */
static void normalize_endpoint(const char *ep, char *out, size_t cap)
{
    if (!out || cap == 0) return;
    out[0] = '\0';
    if (!ep) return;
    while (*ep && isspace((unsigned char)*ep)) ep++;
    size_t len = strlen(ep);
    while (len > 0 && isspace((unsigned char)ep[len - 1])) len--;

    char tmp[256];
    if (len >= sizeof tmp) len = sizeof tmp - 1;
    for (size_t i = 0; i < len; i++) tmp[i] = (char)tolower((unsigned char)ep[i]);
    tmp[len] = '\0';

    const char *p = tmp;
    if (strncmp(p, "::ffff:", 7) == 0) p += 7;
    size_t plen = strlen(p);
    if (plen >= cap) plen = cap - 1;
    memcpy(out, p, plen);
    out[plen] = '\0';
}

static int is_word_char(unsigned char c)
{
    return isalnum(c) || c == '_';
}

/* Case-insensitive substring search; if whole_word != 0, enforces \b boundaries. */
static int contains_word_ci(const char *haystack, const char *needle, int whole_word)
{
    if (!haystack || !needle || !needle[0]) return 0;
    size_t nlen = strlen(needle);
    size_t hlen = strlen(haystack);
    if (nlen > hlen) return 0;
    for (size_t i = 0; i + nlen <= hlen; i++) {
        if (strncasecmp(haystack + i, needle, nlen) == 0) {
            if (!whole_word) return 1;
            int left_ok = (i == 0) || !is_word_char((unsigned char)haystack[i - 1]);
            int right_ok = (i + nlen == hlen) || !is_word_char((unsigned char)haystack[i + nlen]);
            if (left_ok && right_ok) return 1;
        }
    }
    return 0;
}

static int is_tv_session(const cJSON *s, const char *my_dev_id, int native_jelly)
{
    if (!s || !cJSON_IsObject(s)) return 0;
    if (strcmp(js_str(s, "DeviceId"), my_dev_id) == 0) return 0;
    const char *dev = js_str(s, "DeviceName");
    const char *client = js_str(s, "Client");
    if (native_jelly || !strcmp(dev, NATIVE_JELLY_DEVICE)) return native_jelly && !strcmp(dev, NATIVE_JELLY_DEVICE);
    size_t tv_len = strlen(TV_DEVICE);
    if (strncmp(dev, TV_DEVICE, tv_len) == 0) return 1;
    if (contains_word_ci(dev, "webos", 1)) return 1;
    if (contains_word_ci(client, "webos", 0)) return 1;
    return 0;
}

static const cJSON *find_my_session(const cJSON *list, const char *my_dev_id,
                                    char *mine_ep, size_t mine_cap)
{
    mine_ep[0] = '\0';
    if (!list || !cJSON_IsArray(list)) return NULL;
    const cJSON *s = NULL;
    cJSON_ArrayForEach(s, list) {
        if (cJSON_IsObject(s) && strcmp(js_str(s, "DeviceId"), my_dev_id) == 0) {
            normalize_endpoint(js_str(s, "RemoteEndPoint"), mine_ep, mine_cap);
            return s;
        }
    }
    return NULL;
}

static void describe_sessions(const cJSON *list, const char *my_dev_id,
                              char *out, size_t cap)
{
    char mine[128];
    const cJSON *me = find_my_session(list, my_dev_id, mine, sizeof mine);

    StrBuf sb;
    sb_init(&sb);
    sb_printf(&sb, "me=%s others=[", me ? (mine[0] ? "ok" : "no-ip") : "missing");

    int shown = 0;
    if (list && cJSON_IsArray(list)) {
        const cJSON *s = NULL;
        cJSON_ArrayForEach(s, list) {
            if (!cJSON_IsObject(s)) continue;
            if (strcmp(js_str(s, "DeviceId"), my_dev_id) == 0) continue;
            if (shown >= 6) break;
            if (shown > 0) sb_puts(&sb, ", ");
            const char *cl = js_str(s, "Client");
            const char *dn = js_str(s, "DeviceName");
            char ep[128];
            normalize_endpoint(js_str(s, "RemoteEndPoint"), ep, sizeof ep);
            int remote = js_yes(js_get(s, "SupportsRemoteControl"));
            int same = (mine[0] && strcmp(ep, mine) == 0);
            sb_printf(&sb, "%s/%s(remote=%s,same=%s)",
                      cl[0] ? cl : "?",
                      dn[0] ? dn : "?",
                      remote ? "true" : "false",
                      same ? "true" : "false");
            shown++;
        }
    }
    sb_putc(&sb, ']');
    snprintf(out, cap, "%s", sb.data ? sb.data : "");
    sb_free(&sb);
}

/* ------------------------------------------------------------------ playOnTV */

typedef enum {
    PLAY_STAGE_REGISTER = 0,
    PLAY_STAGE_ITEMS,
    PLAY_STAGE_SESSIONS_WAIT,
    PLAY_STAGE_SESSIONS_SLEEP,
    PLAY_STAGE_PLAYNOW,
    PLAY_STAGE_CONFIRM_SLEEP,
    PLAY_STAGE_CONFIRM_CHECK
} PlayStage;

struct PlayRun {
    JellyfinPlayId id;
    Jellyfin *jf;
    struct PlayRun *next;

    char item_id[256];
    int from_start;
    int native_jelly; /* the app opened is Native Jelly */
    MediaAccount acct;
    char my_dev_id[64];

    int session_ms;
    int start_ms;
    int poll_ms;
    int register_ms;

    int64_t began_ms;
    int64_t session_end;
    int64_t start_until;
    int64_t position_ticks;
    int doubled;

    char session_id[256];
    char session_client[256];

    PlayStage stage;
    WorkId wid;
    LoopTimerId timer;
    int cancelled;
    int finished;

    JellyfinStillWantedFn still_wanted;
    void *wanted_ctx;
    JellyfinPlayCb cb;
    void *cb_ctx;
};

static void play_say(PlayRun *pr, const char *fmt, ...)
    __attribute__((format(printf, 2, 3)));

static void play_say(PlayRun *pr, const char *fmt, ...)
{
    if (!pr || !pr->jf || !pr->jf->server) return;
    double elapsed = (double)(monotonic_ms() - pr->began_ms) / 1000.0;
    char msg[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof msg, fmt, ap);
    va_end(ap);
    media_server_log(pr->jf->server, "jellyfin: resume %s (%.1f s): %s",
                     pr->item_id, elapsed, msg);
}

static void play_unlink(PlayRun *pr)
{
    if (!pr || !pr->jf) return;
    PlayRun **pp = &pr->jf->plays;
    while (*pp) {
        if (*pp == pr) {
            *pp = pr->next;
            pr->next = NULL;
            return;
        }
        pp = &(*pp)->next;
    }
}

static void play_finish(Loop *loop, PlayRun *pr, int started)
{
    if (!pr || pr->finished) return;
    pr->finished = 1;
    if (pr->timer) {
        loop_timer_cancel(pr->jf->loop, pr->timer);
        pr->timer = 0;
    }
    play_unlink(pr);
    JellyfinPlayCb cb = pr->cb;
    void *cb_ctx = pr->cb_ctx;
    Jellyfin *jf = pr->jf;
    free(pr);
    if (cb) cb(loop, started, cb_ctx);
    jf_unref(jf);
}

static int play_is_wanted(PlayRun *pr)
{
    if (!pr || pr->cancelled || pr->jf->destroyed) return 0;
    if (pr->still_wanted && !pr->still_wanted(pr->wanted_ctx)) return 0;
    return 1;
}

static void play_on_confirm_resp(Loop *loop, const HttpJsonResp *resp, int signed_out, void *ctx);
static void play_on_sessions_resp(Loop *loop, const HttpJsonResp *resp, int signed_out, void *ctx);

static void play_confirm_schedule(Loop *loop, PlayRun *pr);

static void play_on_confirm_timer(Loop *loop, void *ctx)
{
    PlayRun *pr = ctx;
    pr->timer = 0;
    if (!play_is_wanted(pr)) {
        play_finish(loop, pr, 0);
        return;
    }
    pr->stage = PLAY_STAGE_CONFIRM_CHECK;
    pr->wid = media_server_get(pr->jf->server, &pr->acct, "/Sessions",
                               play_on_confirm_resp, pr);
    if (pr->wid == 0) {
        play_say(pr, "failed: out of memory");
        play_finish(loop, pr, 0);
    }
}

static void play_confirm_schedule(Loop *loop, PlayRun *pr)
{
    if (!play_is_wanted(pr)) {
        play_finish(loop, pr, 0);
        return;
    }
    if (monotonic_ms() >= pr->start_until) {
        play_say(pr, "it didn't start");
        play_finish(loop, pr, 0);
        return;
    }
    pr->stage = PLAY_STAGE_CONFIRM_SLEEP;
    pr->timer = loop_timer_add(loop, pr->poll_ms, 0, play_on_confirm_timer, pr);
    if (pr->timer == 0) {
        play_say(pr, "failed: out of memory");
        play_finish(loop, pr, 0);
    }
}

static void play_on_confirm_resp(Loop *loop, const HttpJsonResp *resp, int signed_out, void *ctx)
{
    PlayRun *pr = ctx;
    pr->wid = 0;
    if (pr->cancelled || pr->jf->destroyed) {
        play_finish(loop, pr, 0);
        return;
    }
    if (resp->err != HTTP_OK) {
        play_say(pr, "failed: %s", resp->error[0] ? resp->error : "sessions failed");
        play_finish(loop, pr, 0);
        return;
    }
    if (signed_out) {
        play_say(pr, "failed: signed out");
        play_finish(loop, pr, 0);
        return;
    }
    if (resp->status != 200 || !cJSON_IsArray(resp->json)) {
        play_say(pr, "failed: sessions failed (%d)", resp->status);
        play_finish(loop, pr, 0);
        return;
    }

    char mine[128];
    if (find_my_session(resp->json, pr->my_dev_id, mine, sizeof mine) && mine[0]) {
        const cJSON *s = NULL;
        cJSON_ArrayForEach(s, resp->json) {
            if (!is_tv_session(s, pr->my_dev_id, pr->native_jelly)) continue;
            char ep[128];
            normalize_endpoint(js_str(s, "RemoteEndPoint"), ep, sizeof ep);
            if (strcmp(ep, mine) != 0) continue;
            const cJSON *np = cJSON_GetObjectItemCaseSensitive(s, "NowPlayingItem");
            if (cJSON_IsObject(np) && strcmp(js_str(np, "Id"), pr->item_id) == 0) {
                play_say(pr, "playing on %s %s", js_str(s, "Client"), js_str(s, "Id"));
                play_finish(loop, pr, 1);
                return;
            }
        }
    }

    play_confirm_schedule(loop, pr);
}

static void play_on_playnow_resp(Loop *loop, const HttpJsonResp *resp, int signed_out, void *ctx)
{
    PlayRun *pr = ctx;
    pr->wid = 0;
    if (pr->cancelled || pr->jf->destroyed) {
        play_finish(loop, pr, 0);
        return;
    }
    if (resp->err != HTTP_OK) {
        play_say(pr, "failed: %s", resp->error[0] ? resp->error : "PlayNow failed");
        play_finish(loop, pr, 0);
        return;
    }
    if (signed_out) {
        play_say(pr, "failed: PlayNow failed (signed out)");
        play_finish(loop, pr, 0);
        return;
    }
    if (resp->status >= 300) {
        play_say(pr, "failed: PlayNow failed (%d)", resp->status);
        play_finish(loop, pr, 0);
        return;
    }

    pr->start_until = monotonic_ms() + pr->start_ms;
    play_confirm_schedule(loop, pr);
}

static void play_send_playnow(Loop *loop, PlayRun *pr)
{
    if (!play_is_wanted(pr)) {
        play_finish(loop, pr, 0);
        return;
    }
    int64_t ticks = pr->from_start ? 0 : pr->position_ticks;
    play_say(pr, "PlayNow from %lld to %s %s",
             (long long)ticks, pr->session_client, pr->session_id);

    char *enc_sid = url_encode(pr->session_id);
    char *enc_iid = url_encode(pr->item_id);
    if (!enc_sid || !enc_iid) {
        free(enc_sid);
        free(enc_iid);
        play_say(pr, "failed: out of memory");
        play_finish(loop, pr, 0);
        return;
    }
    char path[1024];
    snprintf(path, sizeof path,
             "/Sessions/%s/Playing?playCommand=PlayNow&itemIds=%s&startPositionTicks=%lld",
             enc_sid, enc_iid, (long long)ticks);
    free(enc_sid);
    free(enc_iid);

    pr->stage = PLAY_STAGE_PLAYNOW;
    pr->wid = media_server_call(pr->jf->server, "POST", &pr->acct, path, 0,
                                play_on_playnow_resp, pr);
    if (pr->wid == 0) {
        play_say(pr, "failed: out of memory");
        play_finish(loop, pr, 0);
    }
}

static void play_fetch_sessions(Loop *loop, PlayRun *pr)
{
    if (!play_is_wanted(pr)) {
        play_finish(loop, pr, 0);
        return;
    }
    pr->stage = PLAY_STAGE_SESSIONS_WAIT;
    pr->wid = media_server_get(pr->jf->server, &pr->acct, "/Sessions",
                               play_on_sessions_resp, pr);
    if (pr->wid == 0) {
        play_say(pr, "failed: out of memory");
        play_finish(loop, pr, 0);
    }
}

static void play_on_sessions_timer(Loop *loop, void *ctx)
{
    PlayRun *pr = ctx;
    pr->timer = 0;
    play_fetch_sessions(loop, pr);
}

/* The app on this TV may be signed in as another of the household: the title would go on in their list */
static int is_others(const PlayRun *pr, const cJSON *session)
{
    const char *user = js_str(session, "UserId");
    if (!*user || !strcasecmp(user, pr->acct.user_id)) return 0;
    cJSON *cfg = config_read();
    int more = people_count(cfg) > 1;
    cJSON_Delete(cfg);
    return more;
}

static void play_on_sessions_resp(Loop *loop, const HttpJsonResp *resp, int signed_out, void *ctx)
{
    PlayRun *pr = ctx;
    pr->wid = 0;
    if (pr->cancelled || pr->jf->destroyed) {
        play_finish(loop, pr, 0);
        return;
    }
    if (resp->err != HTTP_OK) {
        play_say(pr, "failed: %s", resp->error[0] ? resp->error : "sessions failed");
        play_finish(loop, pr, 0);
        return;
    }
    if (signed_out) {
        play_say(pr, "failed: signed out");
        play_finish(loop, pr, 0);
        return;
    }
    if (resp->status != 200 || !cJSON_IsArray(resp->json)) {
        play_say(pr, "failed: sessions failed (%d)", resp->status);
        play_finish(loop, pr, 0);
        return;
    }

    char mine[128];
    const cJSON *matched = NULL;
    int open_count = 0;
    if (find_my_session(resp->json, pr->my_dev_id, mine, sizeof mine) && mine[0]) {
        const cJSON *s = NULL;
        cJSON_ArrayForEach(s, resp->json) {
            if (!is_tv_session(s, pr->my_dev_id, pr->native_jelly)) continue;
            if (!js_yes(js_get(s, "SupportsRemoteControl"))) continue;
            char ep[128];
            normalize_endpoint(js_str(s, "RemoteEndPoint"), ep, sizeof ep);
            if (strcmp(ep, mine) != 0) continue;
            matched = s;
            open_count++;
        }
    }

    if (open_count == 1 && matched && is_others(pr, matched)) {
        snprintf(pr->jf->app_user, sizeof pr->jf->app_user, "%s", js_str(matched, "UserName"));
        play_say(pr, "the app is signed in as someone else: not played");
        play_finish(loop, pr, JELLYFIN_OTHERS);
        return;
    }
    if (open_count == 1 && matched) {
        snprintf(pr->session_id, sizeof pr->session_id, "%s", js_str(matched, "Id"));
        snprintf(pr->session_client, sizeof pr->session_client, "%s", js_str(matched, "Client"));
        play_send_playnow(loop, pr);
        return;
    }
    if (open_count > 1 && !pr->doubled) {
        pr->doubled = 1;
        play_say(pr, "two sessions at this address: picking neither");
    }
    if (monotonic_ms() >= pr->session_end) {
        char desc[512];
        describe_sessions(resp->json, pr->my_dev_id, desc, sizeof desc);
        play_say(pr, "no session for this TV; %s", desc);
        play_finish(loop, pr, 0);
        return;
    }

    pr->stage = PLAY_STAGE_SESSIONS_SLEEP;
    pr->timer = loop_timer_add(loop, pr->poll_ms, 0, play_on_sessions_timer, pr);
    if (pr->timer == 0) {
        play_say(pr, "failed: out of memory");
        play_finish(loop, pr, 0);
    }
}

static void play_on_items(Loop *loop, cJSON *items, const char *err, void *ctx)
{
    PlayRun *pr = ctx;
    if (pr->cancelled || pr->jf->destroyed) {
        cJSON_Delete(items);
        play_finish(loop, pr, 0);
        return;
    }
    if (!items) { /* (the last list does: where the title was then) */
        play_say(pr, "failed: %s", err ? err : "no list");
        play_finish(loop, pr, 0);
        return;
    }

    const cJSON *found = NULL;
    if (items && cJSON_IsArray(items)) {
        const cJSON *el = NULL;
        cJSON_ArrayForEach(el, items) {
            if (strcmp(js_str(el, "id"), pr->item_id) == 0) {
                found = el;
                break;
            }
        }
    }
    if (!found) {
        cJSON_Delete(items);
        play_say(pr, "it has left the list");
        play_finish(loop, pr, 0);
        return;
    }
    pr->position_ticks = js_int(found, "positionTicks");
    cJSON_Delete(items);

    pr->session_end = monotonic_ms() + pr->session_ms;
    play_fetch_sessions(loop, pr);
}

static void play_on_register_resp(Loop *loop, const HttpJsonResp *resp, int signed_out, void *ctx)
{
    PlayRun *pr = ctx;
    pr->wid = 0;
    if (pr->cancelled || pr->jf->destroyed) {
        play_finish(loop, pr, 0);
        return;
    }
    if (resp->err != HTTP_OK) {
        play_say(pr, "failed: %s", resp->error[0] ? resp->error : "registering failed");
        play_finish(loop, pr, 0);
        return;
    }
    if (signed_out) {
        play_say(pr, "failed: registering failed (signed out)");
        play_finish(loop, pr, 0);
        return;
    }
    if (resp->status >= 300) {
        play_say(pr, "failed: registering failed (%d)", resp->status);
        play_finish(loop, pr, 0);
        return;
    }

    pr->stage = PLAY_STAGE_ITEMS;
    if (media_server_items(pr->jf->server, 1, play_on_items, pr) != 0) {
        play_say(pr, "failed: out of memory");
        play_finish(loop, pr, 0);
    }
}

static void play_on_immediate_stop(Loop *loop, void *ctx)
{
    PlayRun *pr = ctx;
    play_finish(loop, pr, 0);
}

JellyfinPlayId jellyfin_play_on_tv(Jellyfin *jf, const char *item_id, int from_start,
                                   JellyfinStillWantedFn still_wanted, void *wanted_ctx,
                                   const JellyfinPlayOpts *opts,
                                   JellyfinPlayCb cb, void *cb_ctx)
{
    if (!jf || jf->destroyed || !jf->server || !item_id || !cb) return 0;

    PlayRun *pr = calloc(1, sizeof *pr);
    if (!pr) return 0;
    pr->id = jf->next_play_id++;
    if (pr->id == 0) pr->id = jf->next_play_id++;
    pr->jf = jf;
    jf_ref(jf);
    snprintf(pr->item_id, sizeof pr->item_id, "%s", item_id);
    pr->from_start = from_start ? 1 : 0;
    pr->native_jelly = opts && opts->app && !strcmp(opts->app, NATIVE_JELLY_APP);
    pr->session_ms = (opts && opts->session_ms > 0) ? opts->session_ms : SESSION_WAIT_MS;
    pr->start_ms = (opts && opts->start_ms > 0) ? opts->start_ms : START_WAIT_MS;
    pr->poll_ms = (opts && opts->poll_ms > 0) ? opts->poll_ms : POLL_MS;
    pr->register_ms = (opts && opts->register_ms > 0) ? opts->register_ms : REGISTER_MS;
    pr->began_ms = monotonic_ms();
    pr->still_wanted = still_wanted;
    pr->wanted_ctx = wanted_ctx;
    pr->cb = cb;
    pr->cb_ctx = cb_ctx;

    pr->next = jf->plays;
    jf->plays = pr;

    if (!media_server_account(jf->server, &pr->acct)) {
        play_say(pr, "signed out");
        if (loop_post(jf->loop, play_on_immediate_stop, pr) < 0) {
            play_unlink(pr);
            jf_unref(jf);
            free(pr);
            return 0;
        }
        return pr->id;
    }

    media_server_device_id(jf->server, pr->my_dev_id, sizeof pr->my_dev_id);

    pr->stage = PLAY_STAGE_REGISTER;
    pr->wid = media_server_call(jf->server, "POST", &pr->acct, "/Sessions/Capabilities",
                                pr->register_ms, play_on_register_resp, pr);
    if (pr->wid == 0) {
        play_say(pr, "failed: out of memory");
        if (loop_post(jf->loop, play_on_immediate_stop, pr) < 0) {
            play_unlink(pr);
            jf_unref(jf);
            free(pr);
            return 0;
        }
    }
    return pr->id;
}

static void play_cancel_one(PlayRun *pr)
{
    if (!pr || pr->cancelled || pr->finished) return;
    pr->cancelled = 1;
    if (pr->timer) {
        loop_timer_cancel(pr->jf->loop, pr->timer);
        pr->timer = 0;
        /* Timer was the only thing holding this run alive: finish via loop_post */
        if (loop_post(pr->jf->loop, play_on_immediate_stop, pr) < 0) {
            play_finish(pr->jf->loop, pr, 0);
        }
        return;
    }
    if (pr->wid) {
        work_cancel(pr->jf->work, pr->wid);
    }
    /* If wid or items() is in flight, its callback is guaranteed to arrive and call play_finish. */
}

void jellyfin_play_cancel(Jellyfin *jf, JellyfinPlayId id)
{
    if (!jf || id == 0) return;
    for (PlayRun *pr = jf->plays; pr; pr = pr->next) {
        if (pr->id == id) {
            play_cancel_one(pr);
            return;
        }
    }
}

static void play_cancel_all(Jellyfin *jf)
{
    /* Snapshot list heads because play_cancel_one may unlink if loop_post fails */
    PlayRun *pr = jf->plays;
    while (pr) {
        PlayRun *next = pr->next;
        play_cancel_one(pr);
        pr = next;
    }
}

/* Home+ native service: Emby sign-in, suggestion, and Continue Watching. See emby.h. */
#include "emby.h"
#include "js.h"
#include "util.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

static const char *const EMBY_RESUME_ROUTES[] = {
    "/Users/%s/Items/Resume?"
};

struct Emby {
    int refs;
    int destroyed;
    Loop *loop;
    MediaServer *server;
};

static void emby_ref(Emby *emby)
{
    if (emby) emby->refs++;
}

static void emby_unref(Emby *emby)
{
    if (!emby) return;
    emby->refs--;
    if (emby->refs > 0) return;
    free(emby);
}

static void secure_wipe(void *ptr, size_t len)
{
    if (!ptr || len == 0) return;
    volatile unsigned char *p = ptr;
    for (size_t i = 0; i < len; i++) p[i] = 0;
}

/* ------------------------------------------------------------------ lifecycle */

Emby *emby_new(Loop *loop, WorkPool *work, const MediaHooks *hooks)
{
    if (!loop || !work) return NULL;
    Emby *emby = calloc(1, sizeof *emby);
    if (!emby) return NULL;
    emby->refs = 1;
    emby->loop = loop;

    MediaServerOpts opts;
    memset(&opts, 0, sizeof opts);
    opts.loop = loop;
    opts.work = work;
    opts.id = "emby";
    opts.name = "Emby";
    opts.api = "/emby";
    opts.resume_route_fmts = EMBY_RESUME_ROUTES;
    opts.resume_route_count = (int)(sizeof EMBY_RESUME_ROUTES / sizeof EMBY_RESUME_ROUTES[0]);
    if (hooks) opts.hooks = *hooks;

    emby->server = media_server_new(&opts);
    if (!emby->server) {
        free(emby);
        return NULL;
    }
    return emby;
}

void emby_free(Emby *emby)
{
    if (!emby || emby->destroyed) return;
    emby->destroyed = 1;
    if (emby->server) {
        media_server_free(emby->server);
        emby->server = NULL;
    }
    emby_unref(emby);
}

MediaServer *emby_server(Emby *emby)
{
    return emby ? emby->server : NULL;
}

cJSON *emby_status(Emby *emby)
{
    if (!emby || emby->destroyed || !emby->server) return cJSON_CreateObject();
    return media_server_status(emby->server);
}

void emby_switched(Emby *emby)
{
    if (emby && !emby->destroyed) media_server_switched(emby->server);
}

/* ------------------------------------------------------------------ URL normalization */

/* The address typed, down to the folder the server is in: what's before "web" (its own pages), and without the "emby"
 * its API answers under too. */
int emby_base_url(const char *typed, char *out, size_t cap, LangProblem **err_out)
{
    if (err_out) *err_out = NULL;
    if (out && cap > 0) out[0] = '\0';

    char addr[1024], host[URL_HOST_MAX];
    if (media_server_address(typed, addr, sizeof addr, err_out) != 0) return -1;
    ParsedUrl u;
    if (url_parse(addr, &u) != 0) goto bad;

    char *folder[64], *rest = NULL;
    int n = 0;
    for (char *f = strtok_r(u.path, "/", &rest); f; f = strtok_r(NULL, "/", &rest)) {
        if (n == 64) goto bad;
        folder[n++] = f;
    }
    for (int i = n - 1; i >= 0; i--) {
        if (strcasecmp(folder[i], "web") != 0) continue;
        n = i;
        break;
    }
    if (n > 0 && strcasecmp(folder[n - 1], "emby") == 0) n--;

    StrBuf sb;
    sb_init(&sb);
    url_host_port(&u, host);
    sb_printf(&sb, "%s://%s", u.scheme, host);
    for (int i = 0; i < n; i++) sb_printf(&sb, "/%s", folder[i]);
    int fits = sb.data && sb.len < cap;
    if (fits) memcpy(out, sb.data, sb.len + 1);
    sb_free(&sb);
    if (fits) return 0;
bad:
    if (err_out) *err_out = problem_raw(tn("That doesn’t look like a valid server URL"));
    return -1;
}

/* ------------------------------------------------------------------ signIn */

typedef struct {
    Emby *emby;
    char at[1024];
    char user[256];
    EmbyStillWantedFn still_wanted;
    void *wanted_ctx;
    EmbySignInCb cb;
    void *cb_ctx;
    LangProblem *immediate_err;
} SignInCtx;

static void sign_in_ctx_free(SignInCtx *sc)
{
    if (!sc) return;
    if (sc->immediate_err) problem_free(sc->immediate_err);
    emby_unref(sc->emby);
    free(sc);
}

static void on_sign_in_immediate_err(Loop *loop, void *ctx)
{
    SignInCtx *sc = ctx;
    LangProblem *err = sc->immediate_err;
    sc->immediate_err = NULL;
    if (sc->cb) sc->cb(loop, NULL, err, sc->cb_ctx);
    else problem_free(err);
    sign_in_ctx_free(sc);
}

static void on_sign_in_resp(Loop *loop, HttpJsonResp *resp, void *ctx)
{
    SignInCtx *sc = ctx;
    Emby *emby = sc->emby;
    if (emby->destroyed) {
        if (sc->cb) sc->cb(loop, NULL, problem_raw("cancelled"), sc->cb_ctx);
        sign_in_ctx_free(sc);
        return;
    }
    if (resp->err != HTTP_OK) {
        media_server_log(emby->server, "emby: sign-in failed: %s", resp->error);
        if (sc->cb) sc->cb(loop, NULL, problem("Home+ couldn’t reach that server"), sc->cb_ctx);
        sign_in_ctx_free(sc);
        return;
    }

    const char *token = js_str(resp->json, "AccessToken");
    const cJSON *who = resp->json ? cJSON_GetObjectItemCaseSensitive(resp->json, "User") : NULL;
    const char *who_id = js_str(who, "Id");
    const char *who_name = js_str(who, "Name");

    if (resp->status == 200 && token[0] && who_id[0] && strlen(token) < sizeof(((MediaAccount *)0)->token) &&
        strlen(who_id) < sizeof(((MediaAccount *)0)->user_id)) { /* (one cut short is no sign-in) */
        if (!sc->still_wanted || sc->still_wanted(sc->wanted_ctx)) {
            MediaAccount acct;
            memset(&acct, 0, sizeof acct);
            acct.valid = 1;
            snprintf(acct.url, sizeof acct.url, "%s", sc->at);
            snprintf(acct.name, sizeof acct.name, "Emby");
            snprintf(acct.user_id, sizeof acct.user_id, "%s", who_id);
            snprintf(acct.user, sizeof acct.user, "%s", who_name[0] ? who_name : sc->user);
            snprintf(acct.token, sizeof acct.token, "%s", token);
            if (media_server_remember(emby->server, &acct) != 0) {
                if (sc->cb) sc->cb(loop, NULL, problem_raw(CONFIG_NOT_WRITTEN), sc->cb_ctx);
                sign_in_ctx_free(sc);
                return;
            }
            (void)media_server_set_server(emby->server, sc->at, NULL); /* (to suggest next time) */
        }
        if (sc->cb) sc->cb(loop, emby_status(emby), NULL, sc->cb_ctx);
        sign_in_ctx_free(sc);
        return;
    }

    media_server_log(emby->server, "emby: sign-in failed: %d", resp->status);
    LangProblem *err;
    if (resp->status == 401 || resp->status == 403) {
        err = problem("Wrong user name or password");
    } else if (resp->status == 404 || resp->status == 200) {
        err = problem("That doesn’t look like an Emby server");
    } else {
        err = problem("Home+ couldn’t sign in there (%d)", resp->status);
    }
    if (sc->cb) sc->cb(loop, NULL, err, sc->cb_ctx);
    else problem_free(err);
    sign_in_ctx_free(sc);
}

int emby_sign_in(Emby *emby, const char *url, const char *user, const char *password,
                 EmbyStillWantedFn still_wanted, void *wanted_ctx,
                 EmbySignInCb cb, void *cb_ctx)
{
    if (!emby || emby->destroyed || !emby->server || !cb) return -1;

    SignInCtx *sc = calloc(1, sizeof *sc);
    if (!sc) return -1;
    sc->emby = emby;
    emby_ref(emby);
    sc->still_wanted = still_wanted;
    sc->wanted_ctx = wanted_ctx;
    sc->cb = cb;
    sc->cb_ctx = cb_ctx;

    if (emby_base_url(url, sc->at, sizeof sc->at, &sc->immediate_err) != 0) {
        if (loop_post(emby->loop, on_sign_in_immediate_err, sc) < 0) {
            sign_in_ctx_free(sc);
            return -1;
        }
        return 0;
    }

    if (!user || !user[0]) {
        sc->immediate_err = problem("Wrong user name or password");
        if (loop_post(emby->loop, on_sign_in_immediate_err, sc) < 0) {
            sign_in_ctx_free(sc);
            return -1;
        }
        return 0;
    }
    snprintf(sc->user, sizeof sc->user, "%s", user);

    /* Build JSON body containing password for this single request only, then wipe immediately. */
    cJSON *body = cJSON_CreateObject();
    if (!body) {
        sign_in_ctx_free(sc);
        return -1;
    }
    cJSON_AddStringToObject(body, "Username", user);
    cJSON_AddStringToObject(body, "Pw", password ? password : "");
    char *body_str = cJSON_PrintUnformatted(body);
    cJSON_Delete(body);
    if (!body_str) {
        sign_in_ctx_free(sc);
        return -1;
    }

    char auth_url[1280];
    snprintf(auth_url, sizeof auth_url, "%s/emby/Users/AuthenticateByName", sc->at);

    char auth_val[512];
    media_server_auth_header(emby->server, NULL, auth_val, sizeof auth_val);
    HttpClientHeader hdrs[2] = {
        { "Authorization", auth_val },
        { "X-Emby-Authorization", auth_val }
    };

    size_t body_len = strlen(body_str);
    /* (a redirect isn't followed: the password goes to the address typed, and no further) */
    WorkId wid = media_server_request_json(emby->server, "POST", auth_url, hdrs, 2,
                                           body_str, body_len, 0,
                                           on_sign_in_resp, sc);
    secure_wipe(body_str, body_len);
    free(body_str);
    if (wid == 0) {
        sign_in_ctx_free(sc);
        return -1;
    }
    return 0;
}

/* ------------------------------------------------------------------ suggest / disconnect / items */

typedef struct {
    Emby *emby;
    char url[1024];
    EmbySuggestCb cb;
    void *user_ctx;
} SuggestCtx;

static void on_suggest_immediate(Loop *loop, void *ctx)
{
    SuggestCtx *sc = ctx;
    if (sc->cb) sc->cb(loop, sc->emby->destroyed ? "" : sc->url, sc->user_ctx);
    emby_unref(sc->emby);
    free(sc);
}

static void on_suggest_discover(Loop *loop, const MediaDiscovered *servers,
                                int count, void *ctx)
{
    SuggestCtx *sc = ctx;
    if (sc->emby->destroyed) {
        if (sc->cb) sc->cb(loop, "", sc->user_ctx);
        emby_unref(sc->emby);
        free(sc);
        return;
    }
    media_server_log(sc->emby->server, "emby: found %d server(s)", count);
    const char *url = (count > 0 && servers) ? servers[0].url : "";
    if (sc->cb) sc->cb(loop, url, sc->user_ctx);
    emby_unref(sc->emby);
    free(sc);
}

int emby_suggest(Emby *emby, EmbySuggestCb cb, void *ctx)
{
    if (!emby || emby->destroyed || !emby->server || !cb) return -1;
    SuggestCtx *sc = calloc(1, sizeof *sc);
    if (!sc) return -1;
    sc->emby = emby;
    emby_ref(emby);
    sc->cb = cb;
    sc->user_ctx = ctx;

    cJSON *st = media_server_status(emby->server);
    const char *last = js_str(st, "serverUrl");
    if (last[0]) {
        snprintf(sc->url, sizeof sc->url, "%s", last);
        cJSON_Delete(st);
        if (loop_post(emby->loop, on_suggest_immediate, sc) < 0) {
            emby_unref(emby);
            free(sc);
            return -1;
        }
        return 0;
    }
    cJSON_Delete(st);

    if (media_server_discover(emby->server, 0, on_suggest_discover, sc) != 0) {
        emby_unref(emby);
        free(sc);
        return -1;
    }
    return 0;
}

typedef struct {
    Emby *emby;
    EmbyStatusCb cb;
    void *user_ctx;
} EmbyDisconnectCtx;

static void on_emby_disconnect(Loop *loop, const char *err, void *ctx)
{
    EmbyDisconnectCtx *dc = ctx;
    if (dc->emby->destroyed) err = "cancelled";
    if (dc->cb) dc->cb(loop, err ? NULL : emby_status(dc->emby), err, dc->user_ctx);
    emby_unref(dc->emby);
    free(dc);
}

int emby_disconnect(Emby *emby, EmbyStatusCb cb, void *ctx)
{
    if (!emby || emby->destroyed || !emby->server) return -1;
    EmbyDisconnectCtx *dc = calloc(1, sizeof *dc);
    if (!dc) return -1;
    dc->emby = emby;
    emby_ref(emby);
    dc->cb = cb;
    dc->user_ctx = ctx;
    if (media_server_sign_out(emby->server, on_emby_disconnect, dc) != 0) {
        emby_unref(emby);
        free(dc);
        return -1;
    }
    return 0;
}

int emby_items(Emby *emby, int fresh, MediaItemsCb cb, void *ctx)
{
    if (!emby || emby->destroyed || !emby->server) return -1;
    return media_server_items(emby->server, fresh, cb, ctx);
}

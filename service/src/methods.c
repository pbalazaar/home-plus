/* The luna methods: for a terminal (Trakt, Stremio, Jellyfin, TMDB), a remote's buttons (the Control Center's, through
 * LG Input Hook) and the boot script (home.c's own). */
#include "state.h"

#include "js.h"
#include "luna_bus.h"
#include "service.h"
#include "util.h"

#include <stdlib.h>
#include <unistd.h>

/* {"returnValue": true, ...status}; takes status */
static void answer(LunaReq *req, cJSON *status)
{
    cJSON *o = cJSON_CreateObject();
    cJSON_AddTrueToObject(o, "returnValue");
    while (cJSON_GetArraySize(status)) {
        cJSON *v = cJSON_DetachItemFromArray(status, 0);
        char *key = v->string;
        v->string = NULL;
        js_set(o, key, v);
        cJSON_free(key);
    }
    cJSON_Delete(status);
    luna_reply_obj(req, o);
    cJSON_Delete(o);
}

static void refuse(LunaReq *req, const char *why)
{
    luna_reply_fail(req, why);
}

/* status, or why it couldn't be done; takes both (why by its address, as reply_or_fail() in api.c) */
static void answer_or_refuse(LunaReq *req, cJSON *status, LangProblem **why)
{
    if (status) answer(req, status);
    else refuse(req, *why ? problem_message(*why) : "failed");
    problem_free(*why);
}

/* ------------------------------------------------------------------ the Control Center's actions */

/* {"action": "powerOff" | "screenOff" | "sound" | "sleepTimer" | "input", "value": ...} (see control.c) */
static void on_control_state(cJSON *state, const char *err, void *ctx)
{
    if (err) refuse(ctx, err);
    else answer(ctx, state);
}

static void on_control_done(cJSON *result, const char *err, void *ctx)
{
    cJSON_Delete(result);
    if (err) refuse(ctx, err);
    else control_state(S.control, on_control_state, ctx);
}

static void control(LunaReq *req, const cJSON *p, void *ctx)
{
    (void)ctx;
    control_act_body(S.control, p, on_control_done, req);
}

/* ------------------------------------------------------------------ TMDB */

static void on_tmdb_key(cJSON *status, LangProblem *err, void *ctx)
{
    answer_or_refuse(ctx, status, &err);
}

/* For what's popular on streaming apps: {"key"} is a v3 API key or a Read Access Token ("" removes it); {"region"} the
 * country whose catalogs to show ("" is the TV's store country). */
static void tmdb_setup(LunaReq *req, const cJSON *p, void *ctx)
{
    (void)ctx;
    cJSON *status = NULL;
    if (js_get(p, "region")) {
        char why[256] = "";
        status = tmdb_set_region(S.tmdb, js_str(p, "region"), why, sizeof why);
        if (!status) {
            refuse(req, why);
            return;
        }
    }
    if (js_get(p, "key")) {
        cJSON_Delete(status);
        tmdb_set_key(S.tmdb, js_str(p, "key"), on_tmdb_key, req);
        return;
    }
    answer(req, status ? status : tmdb_status(S.tmdb));
}

/* ------------------------------------------------------------------ Trakt */

static void trakt_setup_method(LunaReq *req, const cJSON *p, void *ctx)
{
    (void)ctx;
    const char *id = js_str(p, "clientId");
    if (!*id) {
        refuse(req, "clientId is required");
        return;
    }
    LangProblem *err = NULL;
    answer_or_refuse(req, trakt_setup(S.trakt, id, js_str(p, "clientSecret"), &err), &err);
}

static void trakt_status_method(LunaReq *req, const cJSON *p, void *ctx)
{
    answer(req, trakt_status_json(S.trakt));
}

static void on_trakt_code(const cJSON *status, const char *error, void *ctx)
{
    if (error) refuse(ctx, error);
    else answer(ctx, cJSON_Duplicate(status, 1));
}

static void trakt_link(LunaReq *req, const cJSON *p, void *ctx)
{
    trakt_start_device(S.trakt, on_trakt_code, req);
}

static void trakt_disconnect_method(LunaReq *req, const cJSON *p, void *ctx)
{
    LangProblem *err = NULL;
    answer_or_refuse(req, trakt_disconnect(S.trakt, &err), &err);
    shelf_forget();
}

/* ------------------------------------------------------------------ Stremio and Jellyfin */

static void stremio_status_method(LunaReq *req, const cJSON *p, void *ctx)
{
    cJSON *status = stremio_luna_status_json(S.stremio);
    luna_reply_obj(req, status);
    cJSON_Delete(status);
}

static void say_connected(LunaReq *req, int connected)
{
    cJSON *o = cJSON_CreateObject();
    cJSON_AddBoolToObject(o, "connected", connected);
    answer(req, o);
}

static void on_stremio_login(int ok, const char *error, void *ctx)
{
    if (ok) say_connected(ctx, 1);
    else refuse(ctx, error ? error : "No auth key returned");
}

static void stremio_login_method(LunaReq *req, const cJSON *p, void *ctx)
{
    (void)ctx;
    const char *email = js_str(p, "email"), *password = js_str(p, "password");
    if (!*email || !*password) refuse(req, "email and password are required");
    else stremio_login(S.stremio, email, password, on_stremio_login, req);
}

static void on_stremio_logout(const cJSON *status, const char *error, void *ctx)
{
    if (error) refuse(ctx, error);
    else say_connected(ctx, 0);
}

static void stremio_logout(LunaReq *req, const cJSON *p, void *ctx)
{
    stremio_sign_out(S.stremio, on_stremio_logout, req);
    shelf_forget();
}

/* A Jellyfin server Home+ can't find by itself (another network, a reverse proxy); "" forgets it. */
static void jellyfin_server_method(LunaReq *req, const cJSON *p, void *ctx)
{
    (void)ctx;
    LangProblem *err = NULL;
    answer_or_refuse(req, jellyfin_set_server(S.jellyfin, js_str(p, "url"), &err), &err);
}

/* ------------------------------------------------------------------ and whether the service is up */

static void ping(LunaReq *req, const cJSON *p, void *ctx)
{
    cJSON *o = cJSON_CreateObject();
    cJSON_AddStringToObject(o, "version", HOMEPLUS_VERSION);
    cJSON_AddNumberToObject(o, "uid", is_root() ? 0 : getuid());
    cJSON_AddNumberToObject(o, "imagePort", S.port);
    answer(req, o);
}

void methods_register(void)
{
    luna_register("control", 1, control, NULL);
    luna_register("tmdbSetup", 1, tmdb_setup, NULL);
    luna_register("traktSetup", 1, trakt_setup_method, NULL);
    luna_register("traktStatus", 1, trakt_status_method, NULL);
    luna_register("traktLink", 1, trakt_link, NULL);
    luna_register("traktDisconnect", 1, trakt_disconnect_method, NULL);
    luna_register("stremioStatus", 1, stremio_status_method, NULL);
    luna_register("stremioLogin", 1, stremio_login_method, NULL);
    luna_register("stremioLogout", 1, stremio_logout, NULL);
    luna_register("jellyfinServer", 1, jellyfin_server_method, NULL);
    luna_register("ping", 0, ping, NULL); /* (anyone's: the launcher wakes the service with it) */
    home_register_luna(S.home);
}

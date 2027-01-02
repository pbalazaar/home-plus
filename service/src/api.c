/* The HTTP API on 127.0.0.1: the launcher's, the Control Center's over other apps, and LG's key filter's (docs/ARCHITECTURE.md).
 *
 * The service runs as root, and any other app, or a web page through DNS rebinding, could reach 127.0.0.1. So only the
 * launcher may use it: each request needs this start's token, which is written into the launcher's own folder (other
 * apps are jailed and can't read it), and requests from a browser (an Origin header) or for another host are refused. */
#include "state.h"

#include "about.h"
#include "faces.h"
#include "js.h"
#include "service.h"
#include "util.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* ------------------------------------------------------------------ answers */

static void reply(HttpReq *req, int status, cJSON *json) /* takes json */
{
    http_reply_json(req, status, json);
    cJSON_Delete(json);
}

static cJSON *refusal(const char *why)
{
    cJSON *o = cJSON_CreateObject();
    cJSON_AddFalseToObject(o, "returnValue");
    cJSON_AddStringToObject(o, "errorText", why);
    return o;
}

static void refuse(HttpReq *req, int status, const char *why)
{
    reply(req, status, refusal(why));
}

/* A failure: English in the log, the language in use for the launcher, which shows it */
static cJSON *failure(const char *path, const LangProblem *why)
{
    const char *message = why ? problem_message(why) : "failed";
    char *shown = lang_shown(why);
    log_msg("api error %s %s", path, message ? message : "failed");
    cJSON *o = refusal(shown ? shown : "failed");
    free(shown);
    return o;
}

static void fail(HttpReq *req, LangProblem *why) /* takes why */
{
    reply(req, 500, failure(http_req_raw_pathname(req), why));
    problem_free(why);
}

/* What was asked for (answer), or why it couldn't be done; takes both. (why by its address: what makes the answer sets
 * it, and which of a call's arguments is worked out first is the compiler's choice.) */
static void reply_or_fail(HttpReq *req, cJSON *answer, LangProblem **why)
{
    if (answer) reply(req, 200, answer);
    else fail(req, *why);
}

/* A request answered later, by one of the later_ functions, which end it. The launcher may hang up first: then its
 * answer goes nowhere. */
typedef struct {
    HttpReq *req;
    char *path;
    cJSON *body;     /* what it asked, where the answer still needs it */
    uint64_t frame;  /* a wait for the overlay's next frame, called off with the request */
} Later;

static void later_free(Later *l)
{
    cJSON_Delete(l->body);
    free(l->path);
    free(l);
}

static void on_hung_up(HttpReq *req, void *ctx)
{
    (void)req;
    Later *l = ctx;
    l->req = NULL;
    if (!l->frame) return;
    overlay_cancel_wait(S.overlay, l->frame);
    later_free(l);
}

static Later *later(HttpReq *req)
{
    Later *l = calloc(1, sizeof *l);
    l->req = req;
    l->path = strdup(http_req_raw_pathname(req));
    http_req_hold(req, on_hung_up, l);
    return l;
}

static void later_json(Later *l, int status, cJSON *json) /* takes json */
{
    if (l->req) http_reply_json(l->req, status, json);
    cJSON_Delete(json);
    later_free(l);
}

static void later_fail(Later *l, const LangProblem *why)
{
    later_json(l, 500, failure(l->path, why));
}

static void later_fail_text(Later *l, const char *why)
{
    LangProblem *p = problem_raw(why);
    later_fail(l, p);
    problem_free(p);
}

/* The shapes the parts answer in */
static void on_answer(cJSON *json, void *ctx)
{
    later_json(ctx, 200, json);
}

static void on_reply(int status, cJSON *json, void *ctx)
{
    if (status != 500) {
        later_json(ctx, status, json);
        return;
    }
    later_fail_text(ctx, js_str(json, "errorText"));
    cJSON_Delete(json);
}

static void on_json_or_text(cJSON *json, const char *err, void *ctx)
{
    if (err) {
        cJSON_Delete(json);
        later_fail_text(ctx, err);
    } else {
        later_json(ctx, 200, json);
    }
}

static void on_borrowed_or_text(const cJSON *json, const char *err, void *ctx)
{
    on_json_or_text(err ? NULL : cJSON_Duplicate(json, 1), err, ctx);
}

static void on_apps_json(int err, const cJSON *json, const LangProblem *why, void *ctx)
{
    if (err) later_fail(ctx, why);
    else later_json(ctx, 200, cJSON_Duplicate(json, 1));
}

static void reply_png(HttpReq *req, uint8_t *png, size_t len) /* takes png */
{
    http_reply(req, 200, "image/png", "Cache-Control: no-store\r\n", png, len);
    free(png);
}

/* ------------------------------------------------------------------ routes: body is NULL but for a POST */

static void updates(HttpReq *req, const cJSON *body)
{
    LangProblem *err = NULL;
    if (!body && strcmp(http_req_method(req), "GET")) {
        refuse(req, 405, "Method not allowed");
        return;
    }
    cJSON *state = body ? updates_act(S.updates, body, &err) : updates_state_json(S.updates);
    if (state) reply(req, 200, state);
    else fail(req, err);
}

/* The picture on show, and the name of the album it's from: "" for one with no name, and no "album" for a picture of a
 * phone's */
static cJSON *wallpaper_now(void)
{
    cJSON *o = wallpaper_status(S.wallpaper);
    char *album = immich_album(S.immich);
    if (album) cJSON_AddStringToObject(o, "album", album);
    free(album);
    return o;
}

static void on_apps(int err, const cJSON *list, const LangProblem *why, void *ctx)
{
    if (err) {
        later_fail(ctx, why);
        return;
    }
    cJSON *o = cJSON_CreateObject(), *wall = wallpaper_now();
    cJSON_AddItemToObject(o, "apps", cJSON_Duplicate(list, 1));
    cJSON_AddStringToObject(o, "wallpaper", js_str(wall, "path"));
    if (js_get(wall, "album")) cJSON_AddStringToObject(o, "wallpaperAlbum", js_str(wall, "album"));
    cJSON_Delete(wall);
    later_json(ctx, 200, o);
}

static void apps(HttpReq *req, const cJSON *body)
{
    apps_list_with_inputs(S.apps, on_apps, later(req));
}

static void continue_watching(HttpReq *req, const cJSON *body)
{
    char *source = http_req_query_param(req, "source");
    if (source && shelf_is_media(source)) shelf_media(source, on_answer, later(req));
    else shelf_continue(on_answer, later(req));
    free(source);
}

/* Who's signed in, which config.json alone says: at once, where Continue Watching's answer, which says it too, can take as long
 * as the accounts' servers do */
static void accounts(HttpReq *req, const cJSON *body)
{
    reply(req, 200, accounts_status());
}

/* The household: {"use": id}, {"remove": id}, {"id": ..., "color": n}, {"id": ..., "picture": false} (their initial again), {"chosen": n} ("Who's Watching?" is answered). A name and a picture come from a phone (/api/keys/open). The answer is
 * who there is, and whose accounts are signed in now. */
static void people(HttpReq *req, const cJSON *body)
{
    LangProblem *why = NULL;
    const cJSON *color = js_get(body, "color"), *asked = js_get(body, "chosen");
    if (cJSON_IsNumber(asked)) person_chosen(js_to_int(asked->valuedouble));
    if (*js_str(body, "use")) why = person_use(js_str(body, "use"));
    else if (*js_str(body, "remove")) why = person_remove(js_str(body, "remove"));
    else if (cJSON_IsNumber(color)) why = person_color(js_str(body, "id"), js_to_int(color->valuedouble));
    else if (cJSON_IsFalse(js_get(body, "picture"))) why = person_no_picture(js_str(body, "id"));
    if (why) fail(req, why);
    else reply(req, 200, accounts_status());
}

static void featured(HttpReq *req, const cJSON *body)
{
    char *app = http_req_query_param(req, "app");
    shelf_featured(app ? app : "", on_answer, later(req));
    free(app);
}

static void on_overlay(cJSON *json, const char *err, void *ctx)
{
    if (!json && !err) {
        json = cJSON_CreateObject();
        cJSON_AddTrueToObject(json, "returnValue");
    }
    on_json_or_text(json, err, ctx);
}

static void overlay(HttpReq *req, const cJSON *body)
{
    Later *l = later(req);
    uint64_t frame = overlay_event(S.overlay, body, on_overlay, l);
    if (frame) l->frame = frame; /* (0: l is answered already, or will be) */
}

static void on_control_state(cJSON *state, const char *err, void *ctx)
{
    on_json_or_text(state, err, ctx);
}

static void on_control_done(cJSON *result, const char *err, void *ctx)
{
    Later *l = ctx;
    cJSON_Delete(result);
    if (err) {
        later_fail_text(l, err);
        return;
    }
    const cJSON *value = js_get(l->body, "value");
    char *text = cJSON_IsString(value) ? strdup(value->valuestring) : value ? cJSON_PrintUnformatted(value) : NULL;
    log_msg("control: %s %s", js_str(l->body, "action"), text ? text : "");
    free(text);
    cJSON *now = cJSON_IsTrue(js_get(l->body, "quick")) ? control_last(S.control) : NULL;
    if (now) { /* the change, at once */
        cJSON_AddTrueToObject(now, "quick");
        on_control_state(now, NULL, l);
        return;
    }
    control_state(S.control, on_control_state, l);
}

/* The Control Center: GET its state (POST {action: "state"} the same), POST {action, value}, answered with the state
 * after it; with quick: true, with the last one known and what the action changed ("quick": true in it: what else
 * changed with it, the caller asks for next) */
static void control(HttpReq *req, const cJSON *body)
{
    Later *l = later(req);
    if (!body || !strcmp(js_str(body, "action"), "state")) {
        control_state(S.control, on_control_state, l);
        return;
    }
    l->body = cJSON_Duplicate(body, 1);
    if (!strcmp(js_str(body, "action"), "input")) home_clear_wake(S.home);
    control_act_body(S.control, l->body, on_control_done, l);
}

static void system_apps(HttpReq *req, const cJSON *body)
{
    apps_system_settings(S.apps, on_apps_json, later(req));
}

static void running(HttpReq *req, const cJSON *body)
{
    apps_running(S.apps, on_apps_json, later(req));
}

static void close_apps(HttpReq *req, const cJSON *body)
{
    apps_close(S.apps, js_str(body, "id"), js_yes(js_get(body, "all")), on_apps_json, later(req));
}

static void remove_app(HttpReq *req, const cJSON *body)
{
    apps_remove(S.apps, js_str(body, "id"), on_apps_json, later(req));
}

static void on_uninstalled(int ok, cJSON *steps, const LangProblem *why, void *ctx)
{
    if (!ok) {
        cJSON_Delete(steps);
        later_fail(ctx, why);
        return;
    }
    cJSON *o = cJSON_CreateObject();
    cJSON_AddTrueToObject(o, "returnValue");
    while (cJSON_GetArraySize(steps)) {
        cJSON *step = cJSON_DetachItemFromArray(steps, 0);
        cJSON_AddItemToObject(o, step->string, step);
    }
    cJSON_Delete(steps);
    later_json(ctx, 200, o);
}

static void uninstall(HttpReq *req, const cJSON *body)
{
    home_uninstall(S.home, on_uninstalled, later(req));
}

static void on_home_state(int ok, cJSON *state, const LangProblem *why, void *ctx)
{
    if (ok) {
        later_json(ctx, 200, state);
        return;
    }
    cJSON_Delete(state);
    later_fail(ctx, why);
}

static void on_home_set(int ok, const LangProblem *why, void *ctx)
{
    if (ok) home_state(S.home, on_home_state, ctx);
    else later_fail(ctx, why);
}

static void home(HttpReq *req, const cJSON *body)
{
    Later *l = later(req);
    if (body) home_set(S.home, body, on_home_set, l);
    else home_state(S.home, on_home_state, l);
}

static void on_settings_state(cJSON *state, const char *err, void *ctx)
{
    if (state) {
        char frame[1200];
        overlay_frame_file(S.overlay, frame, sizeof frame);
        js_set(state, "frame", cJSON_CreateString(frame));
    }
    on_json_or_text(state, err, ctx);
}

static void on_setting(const LangProblem *why, void *ctx)
{
    if (why) later_fail(ctx, why);
    else settings_state(S.settings, on_settings_state, ctx);
}

/* Settings over other apps: its pages; {row, dir} changes one first */
static void settings(HttpReq *req, const cJSON *body)
{
    Later *l = later(req);
    const char *row = js_str(body, "row");
    if (*row) settings_act(S.settings, row, settings_parse_dir(js_get(body, "dir")), on_setting, l);
    else settings_state(S.settings, on_settings_state, l);
}

static void events(HttpReq *req, const cJSON *body)
{
    events_handle_poll(S.events, req);
}

/* ------------------------------------------------------------------ the remote's Settings and Input keys */

/* The Settings key: Home+'s Control Center; the Input key: its inputs, on their own. In front of Home+ the launcher
 * opens its own; over anything else it's a system UI that LG's compositor runs (native/qml/), as it runs LG's Quick
 * Settings, so the video underneath keeps playing. LG's Quick Settings (or Input picker) if that can't open. The Input
 * key again, while it's open, turns it to its inputs, or closes it if they're on show; it's asked of the open panel,
 * which keeps its frames. */
static void later_opened(Later *l, const char *what)
{
    cJSON *o = cJSON_CreateObject();
    cJSON_AddStringToObject(o, "opened", what);
    later_json(l, 200, o);
}

static void on_home_opened(const cJSON *payload, void *ctx)
{
    if (js_yes(js_get(payload, "returnValue"))) later_opened(ctx, "home");
    else later_fail(ctx, NULL);
}

static void on_quick_settings(const cJSON *payload, void *ctx)
{
    later_opened(ctx, "quickSettings");
}

static void on_input_picker(const cJSON *payload, void *ctx)
{
    later_opened(ctx, "inputPicker");
}

static void on_asked_again(const char *err, void *ctx)
{
    if (err) later_fail_text(ctx, err);
    else later_opened(ctx, "overlay");
}

static void open_lgs(Later *l, int input)
{
    if (input) home_input_picker(S.home, on_input_picker, l);
    else home_quick_settings(S.home, on_quick_settings, l);
}

static void on_overlay_open(int open, const char *err, void *ctx)
{
    Later *l = ctx;
    if (!err) {
        later_opened(l, open ? "overlay" : "nothing"); /* (nothing: another app came to the front) */
        return;
    }
    log_msg("control center overlay: %s", err);
    open_lgs(l, !strcmp(js_str(l->body, "key"), "input"));
}

static void remote_key(HttpReq *req, const cJSON *body)
{
    const char *key = js_str(body, "key");
    int input = !strcmp(key, "input");
    if (!strcmp(key, "home")) { /* (LG Input Hook's bind: the key filter opens Home+ itself) */
        home_open(S.home, on_home_opened, later(req));
        return;
    }
    if (!input && strcmp(key, "settings")) {
        char why[256];
        snprintf(why, sizeof why, "not a key Home+ handles: %s", key);
        fail(req, problem_raw(why));
        return;
    }
    Later *l = later(req);
    home_reload_guard_asked(S.home, input ? INPUT_PICKER_ID : QUICK_SETTINGS_ID); /* (LG's, if it ends there, is the owner's) */
    if (!strcmp(home_last_foreground(S.home), NATIVE_ID)) {
        overlay_close(S.overlay); /* (the panel's page may be being read ahead, in a window over Home+) */
        emit(input ? "inputs" : "controlCenter");
        later_opened(l, "controlCenter");
    } else if (input && overlay_is_open(S.overlay)) {
        overlay_again_input(S.overlay, on_asked_again, l);
    } else {
        l->body = cJSON_Duplicate(body, 1);
        overlay_open(S.overlay, input ? "inputs" : "", on_overlay_open, l);
    }
}

/* ------------------------------------------------------------------ the wallpaper, and the page a phone opens */

static void on_next_picture(LangProblem *err, void *ctx)
{
    if (err) later_fail(ctx, err);
    else later_json(ctx, 200, wallpaper_now());
    problem_free(err);
}

static void wallpaper(HttpReq *req, const cJSON *body)
{
    if (cJSON_IsTrue(js_get(body, "next"))) {
        immich_next(S.immich, on_next_picture, later(req));
        return;
    }
    if (cJSON_IsTrue(js_get(body, "remove"))) {
        if (immich_forget(S.immich) != 0) { /* (first: with its picture gone, an album brings another) */
            fail(req, problem_raw(CONFIG_NOT_WRITTEN));
            return;
        }
        if (wallpaper_remove(S.wallpaper) != 0) {
            char why[256];
            snprintf(why, sizeof why, "the wallpaper can't be removed: %s", strerror(errno));
            fail(req, problem_raw(why));
            return;
        }
    }
    reply(req, 200, wallpaper_now());
}

static void keys(HttpReq *req, const cJSON *body)
{
    reply(req, 200, keys_status_json(S.keys));
}

static void open_keys(HttpReq *req, const cJSON *body)
{
    LangProblem *why = NULL;
    const char *what = js_str(body, "for");
    if ((!strcmp(what, "person") ? keys_open_person(S.keys, js_str(body, "id"), cJSON_IsTrue(js_get(body, "stay")), &why) : keys_open(S.keys, what, &why)) == 0) {
        keys(req, body);
        return;
    }
    char *shown = lang_shown(why);
    cJSON *o = cJSON_CreateObject();
    cJSON_AddFalseToObject(o, "open");
    cJSON_AddStringToObject(o, "errorText", shown ? shown : "");
    reply(req, 200, o);
    free(shown);
    problem_free(why);
}

static void close_keys(HttpReq *req, const cJSON *body)
{
    keys_close(S.keys);
    keys(req, body);
}

static void keys_qr(HttpReq *req, const cJSON *body)
{
    uint8_t *png;
    size_t len;
    if (keys_qr_png(S.keys, &png, &len) == 0) reply_png(req, png, len);
    else refuse(req, 404, "the keys page isn't open");
}

/* ------------------------------------------------------------------ accounts */

/* A sign-in's code, its QR code through us */
static cJSON *with_qr(cJSON *status)
{
    cJSON *pending = (cJSON *)js_get(status, "pending");
    if (*js_str(pending, "qr")) shelf_proxy(pending, "qr", NULL);
    return status;
}

static void on_link(cJSON *status, const char *err, void *ctx)
{
    on_json_or_text(with_qr(status), err, ctx);
}

static void on_stremio_link(const cJSON *status, const char *err, void *ctx)
{
    on_link(err ? NULL : cJSON_Duplicate(status, 1), err, ctx);
}

static void on_media_link(Loop *loop, cJSON *status, const char *err, void *ctx)
{
    on_link(status, err, ctx);
}

static void on_media_status(Loop *loop, cJSON *status, const char *err, void *ctx)
{
    on_json_or_text(status, err, ctx);
}

/* A media server that can't be asked (it's stopping) says how it is */
static void asked(int rc, Later *l, cJSON *(*status)(void))
{
    if (rc != 0) later_json(l, 200, status());
}

static cJSON *jellyfin_now(void) { return jellyfin_status(S.jellyfin); }
static cJSON *plex_now(void) { return plex_status(S.plex); }
static cJSON *emby_now(void) { return emby_status(S.emby); }

/* Before a code is asked for: whether its sign-in could be kept. If not, the answer is the account as it is, and why. */
static int can_sign_in(HttpReq *req, cJSON *now) /* takes now */
{
    if (config_writable()) {
        cJSON_Delete(now);
        return 1;
    }
    js_set(now, "pending", cJSON_CreateNull());
    js_set(now, "error", cJSON_CreateString(CONFIG_NOT_WRITTEN));
    reply(req, 200, now);
    return 0;
}

/* Signing in: a code (and a QR code, for Stremio and Plex) approved on another device; Emby's is the keys page's.
 * 0 if there's no such thing. */
static int account(HttpReq *req, const char *who, const char *what, const cJSON *body)
{
    int stremio = !strcmp(who, "stremio"), jellyfin = !strcmp(who, "jellyfin"), plex = !strcmp(who, "plex");
    if (!stremio && !shelf_is_media(who)) return 0;
    if (!strcmp(what, "status")) {
        reply(req, 200, with_qr(stremio ? stremio_status_json(S.stremio) : jellyfin ? jellyfin_now() : plex ? plex_now() : emby_now()));
        return 1;
    }
    int link = !strcmp(what, "link"), out = !strcmp(what, "disconnect"), server = !strcmp(what, "server");
    if (!link && !out && !server) return 0;
    if (!body) {
        refuse(req, 405, "POST only");
        return 1;
    }
    if (link && stremio) {
        if (can_sign_in(req, stremio_status_json(S.stremio))) stremio_start_link(S.stremio, on_stremio_link, later(req));
    } else if (link && (jellyfin || plex)) {
        if (!can_sign_in(req, jellyfin ? jellyfin_now() : plex_now())) return 1;
        Later *l = later(req);
        asked(jellyfin ? jellyfin_start_link(S.jellyfin, on_media_link, l) : plex_start_link(S.plex, on_media_link, l), l, jellyfin ? jellyfin_now : plex_now);
    } else if (out && stremio) {
        stremio_sign_out(S.stremio, on_borrowed_or_text, later(req));
    } else if (out && plex) {
        LangProblem *why = NULL;
        reply_or_fail(req, plex_disconnect(S.plex, &why), &why);
    } else if (out) {
        Later *l = later(req);
        asked(jellyfin ? jellyfin_disconnect(S.jellyfin, on_media_status, l) : emby_disconnect(S.emby, on_media_status, l), l, jellyfin ? jellyfin_now : emby_now);
    } else if (server && jellyfin) {
        LangProblem *why = NULL;
        reply_or_fail(req, jellyfin_set_server(S.jellyfin, js_str(body, "url"), &why), &why);
    } else {
        return 0;
    }
    if (out) shelf_forget();
    return 1;
}

static void trakt_now(HttpReq *req, const cJSON *body)
{
    reply(req, 200, trakt_status_json(S.trakt));
}

static void trakt_link(HttpReq *req, const cJSON *body)
{
    if (can_sign_in(req, trakt_status_json(S.trakt))) trakt_start_device(S.trakt, on_borrowed_or_text, later(req));
}

static void trakt_out(HttpReq *req, const cJSON *body)
{
    LangProblem *why = NULL;
    reply_or_fail(req, trakt_disconnect(S.trakt, &why), &why);
    shelf_forget();
}

static void youtube_now(HttpReq *req, const cJSON *body)
{
    reply(req, 200, youtube_status(S.youtube));
}

static void youtube_link(HttpReq *req, const cJSON *body)
{
    if (can_sign_in(req, youtube_status(S.youtube))) youtube_start_device(S.youtube, on_answer, later(req));
}

static void youtube_out(HttpReq *req, const cJSON *body)
{
    LangProblem *why = NULL;
    reply_or_fail(req, youtube_disconnect(S.youtube, &why), &why);
    shelf_forget();
}

/* ------------------------------------------------------------------ opening things */

static void launch(HttpReq *req, const cJSON *body)
{
    const char *id = js_str(body, "id");
    if (!*id) {
        refuse(req, 400, "id is required");
        return;
    }
    cJSON *input = control_input_launch(id); /* (an input behind an AV receiver: its port, told which device) */
    const cJSON *params = js_get(input, "params");
    open_app(js_str(input, "id"), params ? params : js_get(body, "params"), js_str(body, "toast"), js_str(body, "recommendationId"), on_answer, later(req));
    cJSON_Delete(input);
}

/* OK on a Jellyfin or Stremio card */
static void resume(HttpReq *req, const cJSON *body)
{
    open_resume(body, on_reply, later(req));
}

static void on_origin_code(int paired, const char *error, void *ctx)
{
    cJSON *o = cJSON_CreateObject();
    if (paired) cJSON_AddTrueToObject(o, "paired");
    else cJSON_AddStringToObject(o, "error", error ? error : "expired");
    later_json(ctx, 200, o);
}

/* Pairing with Stremio Origin: it shows a code, typed in Home+. 0 if there's no such thing. */
static int stremio_origin(HttpReq *req, const char *what, const cJSON *body)
{
    static const char *const ALL[] = { "status", "pair", "code", "cancel", "forget" };
    size_t i = 0;
    while (i < sizeof ALL / sizeof *ALL && strcmp(what, ALL[i])) i++;
    if (i == sizeof ALL / sizeof *ALL) return 0;
    if (i && !body) {
        refuse(req, 405, "POST");
        return 1;
    }
    if (!strcmp(what, "pair")) {
        open_pair_origin(on_reply, later(req));
        return 1;
    }
    if (!strcmp(what, "code")) {
        stremio_origin_code(S.origin, js_str(body, "code"), on_origin_code, later(req));
        return 1;
    }
    if (!strcmp(what, "cancel")) stremio_origin_cancel(S.origin);
    if (!strcmp(what, "forget") && stremio_origin_forget(S.origin, "in Settings") != 0) {
        fail(req, problem_raw(CONFIG_NOT_WRITTEN));
        return 1;
    }
    reply(req, 200, stremio_origin_status_json(S.origin));
    return 1;
}

/* ------------------------------------------------------------------ what's kept for the launcher */

static cJSON *texts_of(const cJSON *list)
{
    cJSON *out = cJSON_CreateArray();
    const cJSON *v;
    if (!cJSON_IsArray(list)) return out;
    cJSON_ArrayForEach(v, list) {
        char *text = cJSON_IsString(v) ? strdup(v->valuestring) : cJSON_PrintUnformatted(v);
        cJSON_AddItemToArray(out, cJSON_CreateString(text ? text : ""));
        free(text);
    }
    return out;
}

static cJSON *new_layout(const cJSON *order, const cJSON *hidden)
{
    cJSON *o = cJSON_CreateObject();
    cJSON_AddItemToObject(o, "order", texts_of(order));
    cJSON_AddItemToObject(o, "hidden", texts_of(hidden));
    return o;
}

static void layout(HttpReq *req, const cJSON *body)
{
    cJSON *cfg = config_read();
    LangProblem *why = NULL;
    if (!body && config_unread(cfg)) why = problem_raw("config.json can't be read"); /* (not "no layout": the launcher would save one over it) */
    if (body) {
        js_set(cfg, "layout", new_layout(js_get(body, "order"), js_get(body, "hidden")));
        why = config_save(cfg);
    }
    const cJSON *kept = js_get(cfg, "layout");
    if (why) fail(req, why);
    else reply(req, 200, js_yes(kept) ? cJSON_Duplicate(kept, 1) : new_layout(NULL, NULL));
    cJSON_Delete(cfg);
}

static void language(HttpReq *req, const cJSON *body)
{
    LangProblem *why = body ? language_set(body) : NULL;
    if (why) fail(req, why);
    else reply(req, 200, language_state());
}

static void on_spoken(int err, const LangProblem *why, void *ctx)
{
    if (err) {
        later_fail(ctx, why);
        return;
    }
    cJSON *o = cJSON_CreateObject();
    cJSON_AddTrueToObject(o, "returnValue");
    later_json(ctx, 200, o);
}

static void speak(HttpReq *req, const cJSON *body)
{
    cJSON *cfg = config_read();
    speech_speak(S.speech, js_str(body, "text"), cfg, on_spoken, later(req));
    cJSON_Delete(cfg);
}

static void on_prefs(cJSON *prefs, const LangProblem *why, void *ctx)
{
    if (why) later_fail(ctx, why);
    else later_json(ctx, 200, prefs);
}

/* e.g. {"sounds": false} */
static void prefs(HttpReq *req, const cJSON *body)
{
    if (body) prefs_save(body, on_prefs, later(req));
    else reply(req, 200, prefs_now());
}

/* The launcher's shader programs as the TV's driver compiled them, kept beside the token for its next start: it can't write
 * there itself. Only it knows what's in the file (native/src/programs.c), and it checks it as it reads it. */
#define SHADERS_MAX (1024 * 1024)

static void shaders(HttpReq *req, const cJSON *body)
{
    (void)body;
    size_t len = 0;
    const char *data = http_req_body(req, &len);
    if (http_req_body_large(req)) {
        refuse(req, 413, "too large");
        return;
    }
    if (len < 4 || memcmp(data, "HPSP", 4)) {
        refuse(req, 400, "not shader programs");
        return;
    }
    cJSON *o = cJSON_CreateObject();
    cJSON_AddBoolToObject(o, "returnValue", launcher_file_data("shaders.bin", env_str("HOMEPLUS_SHADERS_FILE", NULL), data, len));
    reply(req, 200, o);
}

static void native_log(HttpReq *req, const cJSON *body)
{
    char *line = js_first(js_str(body, "message"), 500);
    log_msg("native: %s", line ? line : "");
    free(line);
    cJSON *o = cJSON_CreateObject();
    cJSON_AddTrueToObject(o, "returnValue");
    reply(req, 200, o);
}

/* ------------------------------------------------------------------ which of them */

typedef struct {
    const char *path;
    int post; /* for a POST alone */
    void (*run)(HttpReq *req, const cJSON *body);
} Route;

static const Route ROUTES[] = {
    { "/api/updates", 0, updates },
    { "/api/apps", 0, apps },
    { "/api/stremio", 0, continue_watching },
    { "/api/continue", 0, continue_watching },
    { "/api/accounts", 0, accounts },
    { "/api/people", 0, people },
    { "/api/featured", 0, featured },
    { "/api/overlay", 1, overlay },
    { "/api/control", 0, control },
    { "/api/system", 0, system_apps },
    { "/api/running", 0, running },
    { "/api/close", 1, close_apps },
    { "/api/remove", 1, remove_app },
    { "/api/uninstall", 1, uninstall },
    { "/api/home", 0, home },
    { "/api/settings", 1, settings },
    { "/api/events", 0, events },
    { "/api/key", 1, remote_key },
    { "/api/wallpaper", 0, wallpaper },
    { "/api/keys", 0, keys },
    { "/api/keys/open", 1, open_keys },
    { "/api/keys/close", 1, close_keys },
    { "/api/keys/qr", 0, keys_qr },
    { "/api/trakt/status", 0, trakt_now },
    { "/api/trakt/link", 1, trakt_link },
    { "/api/trakt/disconnect", 1, trakt_out },
    { "/api/youtube/status", 0, youtube_now },
    { "/api/youtube/link", 1, youtube_link },
    { "/api/youtube/disconnect", 1, youtube_out },
    { "/api/launch", 1, launch },
    { "/api/resume", 1, resume },
    { "/api/layout", 0, layout },
    { "/api/language", 0, language },
    { "/api/speak", 1, speak },
    { "/api/prefs", 0, prefs },
    { "/api/log", 1, native_log },
    { "/api/shaders", 1, shaders },
};

static const char *after(const char *s, const char *start)
{
    size_t n = strlen(start);
    return strncmp(s, start, n) ? NULL : s + n;
}

/* The paths with a name in them: 0 if it's none of them */
static int named_route(HttpReq *req, const char *path, const cJSON *body)
{
    const char *rest;
    if ((rest = after(path, "/api/about/qr/"))) { /* for a phone: Home+'s GitHub page, a compatibility report, a wrong translation (about.c) */
        uint8_t *png;
        size_t len;
        if (about_qr_png(rest, NULL, lang_tag(), &png, &len) != 0) return 0;
        reply_png(req, png, len);
        return 1;
    }
    if ((rest = after(path, "/api/stremio-origin/"))) return stremio_origin(req, rest, body);
    if ((rest = after(path, "/img/"))) {
        images_serve(S.images, req, rest);
        return 1;
    }
    char who[16];
    int end = 0;
    if (sscanf(path, "/api/%15[a-z]/%n", who, &end) != 1 || !end) return 0;
    return account(req, who, path + end, body);
}

static void handle(HttpReq *req)
{
    int post = !strcmp(http_req_method(req), "POST");
    const char *path = http_req_raw_pathname(req);
    cJSON *body = post ? http_req_json(req) : NULL;
    const Route *r = ROUTES, *end = ROUTES + sizeof ROUTES / sizeof *ROUTES;
    while (r < end && (strcmp(r->path, path) || (r->post && !post))) r++;
    if (r < end) r->run(req, body);
    else if (!named_route(req, path, body)) refuse(req, 404, "not found");
    cJSON_Delete(body);
}

/* ------------------------------------------------------------------ before the token */

/* Only whether Home+ is set up: the launcher asks before it has a token */
static void status(HttpReq *req)
{
    int token = token_write(); /* again: installing the launcher replaces its folder */
    language_write();
    cJSON *cfg = config_read(), *o = cJSON_CreateObject();
    cJSON_AddStringToObject(o, "id", S.service_id); /* (the launcher checks it's its own: the old Home+'s, still installed, takes the same port) */
    cJSON_AddStringToObject(o, "version", HOMEPLUS_VERSION);
    cJSON_AddBoolToObject(o, "elevated", is_root());
    cJSON_AddBoolToObject(o, "token", token);
    cJSON_AddBoolToObject(o, "bootScript", home_boot_script_exists(S.home));
    cJSON_AddBoolToObject(o, "homeAsked", js_yes(js_get(cfg, "homeAsked")));
    cJSON_AddStringToObject(o, "homeMode", home_mode(S.home, cfg));
    cJSON_AddBoolToObject(o, "onboarded", home_onboarded(cfg));
    cJSON_AddBoolToObject(o, "tmdbConfigured", js_yes(js_get(cfg, "tmdbKey")));
    cJSON_AddStringToObject(o, "language", lang_tag()); /* (before the launcher asks for anything else: what it shows next is in it) */
    cJSON_Delete(cfg);
    reply(req, 200, o);
}

static void on_restart(Loop *loop, void *ctx)
{
    (void)loop;
    (void)ctx;
    _exit(0);
}

/* The launcher just had Homebrew Channel elevate us: exit, so the next start runs as root */
static void restart(HttpReq *req)
{
    log_msg("restart requested (not elevated yet)");
    cJSON *o = cJSON_CreateObject();
    cJSON_AddTrueToObject(o, "returnValue");
    reply(req, 200, o);
    loop_timer_add(S.loop, 200, 0, on_restart, NULL);
}

/* The wallpaper, by its version: a new picture is a new address, so this one never changes */
static void wallpaper_picture(HttpReq *req, const char *version)
{
    size_t len = 0;
    uint8_t *jpeg = wallpaper_read(S.wallpaper, version, &len);
    if (jpeg) http_reply(req, 200, "image/jpeg", "Cache-Control: no-store\r\n", jpeg, len);
    else http_reply_empty(req, 404);
    free(jpeg);
}

/* A person's: /face/<id>/<version> */
static void face_picture(HttpReq *req, const char *which)
{
    char id[16];
    size_t len = 0, n = strcspn(which, "/");
    uint8_t *jpeg = NULL;
    if (which[n] && n < sizeof id) {
        snprintf(id, sizeof id, "%.*s", (int)n, which);
        jpeg = face_load(id, which + n + 1, &len);
    }
    if (jpeg) http_reply(req, 200, "image/jpeg", "Cache-Control: no-store\r\n", jpeg, len);
    else http_reply_empty(req, 404);
    free(jpeg);
}

/* The panel's page on webOS 26 is the service's own (/panel/), so its browser names the service as the Origin. Only that
 * one, which no other page can have: and it needs the token all the same */
static int from_panel(HttpReq *req)
{
    char own[64];
    const char *origin = http_req_header(req, "Origin");
    snprintf(own, sizeof own, "http://127.0.0.1:%d", S.port);
    return origin && !strcmp(origin, own) && http_is_local_host(http_req_header(req, "Host"));
}

/* That page and what it's drawn with, files of the package: for anyone on the TV, as there's nothing in them */
static void panel_file(HttpReq *req, const char *name)
{
    char path[1300], glyph[32];
    int end = 0;
    const char *type = "font/ttf";
    if (!*name) {
        type = "text/html; charset=utf-8";
        overlay_page_asked(S.overlay);
        snprintf(path, sizeof path, "%s/panel/panel.html", S.app_dir);
    } else if (!strcmp(name, "Inter-Medium.ttf") || !strcmp(name, "Inter-SemiBold.ttf")) {
        snprintf(path, sizeof path, "%s/assets/fonts/%s", S.app_dir, name);
    } else if (sscanf(name, "glyphs/%31[A-Za-z].png%n", glyph, &end) == 1 && end && !name[end]) {
        type = "image/png";
        snprintf(path, sizeof path, "%s/qml/glyphs/%s.png", S.app_dir, glyph);
    } else {
        http_reply_empty(req, 404);
        return;
    }
    size_t len = 0;
    char *file = read_file_all(path, 1024 * 1024, &len);
    if (file) http_reply(req, 200, type, *name ? "Cache-Control: max-age=86400\r\n" : "Cache-Control: no-store\r\nX-Frame-Options: DENY\r\n", file, len);
    else http_reply_empty(req, 404);
    free(file);
}

static int allowed(HttpReq *req)
{
    if (!http_req_is_local(req) && !from_panel(req)) return 0;
    if (http_req_token_eq(req, S.token)) return 1;
    return !strcmp(http_req_method(req), "POST") && !strcmp(http_req_raw_path(req), "/api/key") && http_req_token_eq(req, home_key_token(S.home)); /* (the key filter's) */
}

void api_headers(HttpReq *req, void *ctx)
{
    (void)ctx;
    if (!strcmp(http_req_raw_path(req), "/api/shaders") && allowed(req)) http_req_set_max_body(req, SHADERS_MAX);
}

void api_handle(HttpReq *req, void *ctx)
{
    (void)ctx;
    const char *url = http_req_raw_path(req), *rest;
    if (!strcmp(url, "/api/status") && http_req_is_local(req)) {
        status(req);
        return;
    }
    /* (refused once elevated, so it can't be used to knock a working service over) */
    if (!strcmp(url, "/api/restart") && !strcmp(http_req_method(req), "POST") && http_req_is_local(req) && !is_root()) {
        restart(req);
        return;
    }
    if ((rest = after(http_req_raw_pathname(req), "/panel/")) && !strcmp(http_req_method(req), "GET") && http_is_local_host(http_req_header(req, "Host"))) {
        panel_file(req, rest);
        return;
    }
    if (!allowed(req)) {
        http_reply_empty(req, 403);
        return;
    }
    if (after(url, "/api/") || after(url, "/img/")) {
        handle(req);
        return;
    }
    if ((rest = after(url, "/wallpaper/"))) {
        wallpaper_picture(req, rest);
        return;
    }
    if ((rest = after(url, "/face/"))) {
        face_picture(req, rest);
        return;
    }
    int art = (rest = after(url, "/art/")) != NULL;
    if (!art) rest = after(url, "/icon/");
    size_t n = rest ? strcspn(rest, "/?") : 0;
    if (!n) {
        http_reply_empty(req, 404);
        return;
    }
    char *id = strndup(rest, n);
    if (art) apps_serve_art(S.apps, req, id);
    else apps_serve_icon(S.apps, req, id);
    free(id);
}

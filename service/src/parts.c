/* The service's parts, and what each needs of the others. What one asks of another is a hook here: none of them knows
 * who answers it. */
#include "state.h"

#include "faces.h"
#include "js.h"
#include "luna_bus.h"
#include "service.h"
#include "util.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

State S;

void emit(const char *event)
{
    events_emit(S.events, event);
}

/* Whoever's at the TV as it comes on picks their profile, as on an Apple TV (Settings has the switch): each such time has a
 * number, given with who there is until the launcher says that one is answered, or somebody is in use by another way. */
static int came_on, chosen;

static void people_ask_who(void)
{
    cJSON *cfg = config_read();
    if (people_count(cfg) > 1 && !cJSON_IsFalse(js_get(js_get(cfg, "prefs"), "chooseProfile"))) {
        if (!came_on) chosen = came_on = (int)(time(NULL) & 0x3fffffff); /* (a restarted service doesn't give a number it gave before) */
        came_on++;
        emit("people");
    }
    cJSON_Delete(cfg);
}

void person_chosen(int asked) { if (asked > chosen && asked <= came_on) chosen = asked; }

static void on_emit(const char *event, void *ctx)
{
    if (!strcmp(event, "featured")) shelf_again();
    if (!strcmp(event, "on")) { /* (the TV, not a word for the launcher) */
        people_ask_who();
        return;
    }
    if (!strcmp(event, "wake")) apps_look(S.apps);
    emit(event);
}

static void release_checked(void *ctx) { emit("release"); }

LangProblem *config_save(const cJSON *c)
{
    return config_write(c) == 0 ? NULL : problem_raw(CONFIG_NOT_WRITTEN);
}

static int is_uninstalling(void *ctx)
{
    return home_is_uninstalling(S.home);
}

/* For Settings -> Accounts, and whose they are */
cJSON *accounts_status(void)
{
    cJSON *o = cJSON_CreateObject(), *cfg = config_read();
    cJSON *people = people_json(cfg);
    if (came_on != chosen && people_count(cfg) > 1) cJSON_AddNumberToObject(people, "choose", came_on);
    cJSON_AddItemToObject(o, "people", people);
    cJSON_Delete(cfg);
    cJSON_AddItemToObject(o, "stremio", stremio_status_json(S.stremio));
    cJSON_AddItemToObject(o, "trakt", trakt_status_json(S.trakt));
    cJSON_AddItemToObject(o, "jellyfin", jellyfin_status(S.jellyfin));
    cJSON_AddItemToObject(o, "plex", plex_status(S.plex));
    cJSON_AddItemToObject(o, "emby", emby_status(S.emby));
    cJSON_AddItemToObject(o, "tmdb", tmdb_status(S.tmdb));
    cJSON_AddItemToObject(o, "youtube", youtube_status(S.youtube));
    cJSON_AddItemToObject(o, "stremioOrigin", stremio_origin_status_json(S.origin)); /* (and whether OK on a card plays it there) */
    return o;
}

/* ------------------------------------------------------------------ the people of the household */

/* config.json has the sign-ins and settings of the one in use now: each part lets go of what it had of the one before. What's on its way
 * for them is dropped as it comes (people_turn). The lists go last, as those waited for are asked for at once. */
static void switched(const char *was, const char *now)
{
    people_turned();
    log_msg("people: %s in use", now);
    open_nothing();
    keys_person_changed(S.keys);
    stremio_switched(S.stremio);
    trakt_switched(S.trakt);
    jellyfin_switched(S.jellyfin);
    plex_switched(S.plex);
    emby_switched(S.emby);
    youtube_switched(S.youtube, was, now);
    prefs_person();
    wallpaper_person(S.wallpaper, now);
    immich_person(S.immich);
    control_person(S.control);
    language_person();
    shelf_person();
}

static LangProblem *person_saved(cJSON *cfg, int rc, LangProblem *err) /* takes cfg */
{
    cJSON *before = config_read();
    char *was = strdup(people_now(before)), *now = strdup(people_now(cfg));
    cJSON_Delete(before);
    if (rc == 0) err = config_save(cfg);
    cJSON_Delete(cfg);
    if (!err) {
        chosen = came_on;
        if (strcmp(was, now)) switched(was, now);
        emit("people");
    }
    free(was);
    free(now);
    return err;
}

LangProblem *person_use(const char *id)
{
    LangProblem *err = NULL;
    cJSON *cfg = config_read();
    if (!strcmp(people_now(cfg), id) && people_count(cfg)) { /* (pressed twice) */
        cJSON_Delete(cfg);
        return NULL;
    }
    prefs_leaving(cfg);
    int rc = people_use(cfg, id, &err);
    return person_saved(cfg, rc, err);
}

/* The file first: config.json never names one that isn't there */
static int put_picture(cJSON *cfg, const char *id, const uint8_t *jpeg, size_t len, LangProblem **err)
{
    char version[17];
    if (!jpeg) return 0;
    if (face_save(id, jpeg, len, version) == 0) return people_picture(cfg, id, version, err);
    *err = problem("Couldn’t save the picture");
    return -1;
}

LangProblem *person_add(const char *mine, const char *mine_picture, const char *name, const char *picture, int stay)
{
    uint8_t *my_jpeg = NULL, *jpeg = NULL;
    size_t my_len = 0, len = 0;
    LangProblem *err = face_read_form(mine_picture, &my_jpeg, &my_len);
    if (!err) err = face_read_form(picture, &jpeg, &len);
    if (err) {
        free(my_jpeg);
        return err;
    }
    cJSON *cfg = config_read();
    int first = !people_count(cfg);
    prefs_leaving(cfg);
    int rc = people_add(cfg, mine, name, &err);
    if (rc == 0 && first) rc = put_picture(cfg, PEOPLE_FIRST, my_jpeg, my_len, &err);
    if (rc == 0) rc = put_picture(cfg, people_last(cfg), jpeg, len, &err);
    free(my_jpeg);
    free(jpeg);
    if (rc == 0) {
        char *id = strdup(people_last(cfg));
        wallpaper_person_new(S.wallpaper, id, people_now(cfg));
        if (!stay) rc = people_use(cfg, id, &err); /* (what's next is signing them in) */
        free(id);
    }
    return person_saved(cfg, rc, err);
}

LangProblem *person_edit(const char *id, const char *name, const char *picture)
{
    uint8_t *jpeg = NULL;
    size_t len = 0;
    LangProblem *err = face_read_form(picture, &jpeg, &len);
    if (err) return err;
    cJSON *cfg = config_read();
    int rc = people_rename(cfg, id, name, &err);
    if (rc == 0) rc = put_picture(cfg, id, jpeg, len, &err);
    free(jpeg);
    return person_saved(cfg, rc, err);
}

LangProblem *person_no_picture(const char *id)
{
    LangProblem *err = NULL;
    cJSON *cfg = config_read();
    int rc = people_picture(cfg, id, "", &err);
    err = person_saved(cfg, rc, err);
    if (!err) face_gone(id);
    return err;
}

LangProblem *person_color(const char *id, int color)
{
    LangProblem *err = NULL;
    cJSON *cfg = config_read();
    int rc = people_color(cfg, id, color, &err);
    return person_saved(cfg, rc, err);
}

LangProblem *person_remove(const char *id)
{
    LangProblem *err = NULL;
    cJSON *cfg = config_read();
    int rc = 0;
    if (!strcmp(people_now(cfg), id) && people_other(cfg)) {
        char *other = strdup(people_other(cfg));
        prefs_leaving(cfg);
        rc = people_use(cfg, other, &err);
        free(other);
    }
    if (rc == 0) rc = people_remove(cfg, id, &err);
    err = person_saved(cfg, rc, err);
    if (!err) {
        youtube_person_gone(S.youtube, id);
        shelf_person_gone(id);
        wallpaper_person_gone(S.wallpaper, id);
        face_gone(id);
    }
    return err;
}

static LangProblem *keys_person_save(const char *id, const char *mine, const char *mine_picture, const char *name, const char *picture, int stay, void *ctx)
{
    return *id ? person_edit(id, name, picture) : person_add(mine, mine_picture, name, picture, stay);
}

static void keys_person_asked(const char *id, char *name, size_t cap, int *wants_mine, void *ctx)
{
    cJSON *cfg = config_read(), *all = people_json(cfg), *p;
    *wants_mine = !*id && !people_count(cfg);
    snprintf(name, cap, "%s", "");
    cJSON_ArrayForEach(p, js_get(all, "list")) if (!strcmp(js_str(p, "id"), id)) snprintf(name, cap, "%s", js_str(p, "name"));
    cJSON_Delete(all);
    cJSON_Delete(cfg);
}

/* ------------------------------------------------------------------ the Home button's: what's in front, and what quit */

static void on_foreground(const char *app_id, void *ctx)
{
    open_foreground(app_id);
    overlay_close(S.overlay);
    overlay_in_front(S.overlay, app_id);
    apps_note_foreground(S.apps, app_id);
    if (!strcmp(app_id, NATIVE_ID)) apps_look(S.apps);
    if (home_on_screen(S.home)) immich_seen(S.immich);
}

static void on_app_life(const char *app_id, const char *event, void *ctx)
{
    stremio_server_on_life(S.stremio_server, app_id, event);
}

static void on_life_subscribed(void *ctx)
{
    stremio_server_check(S.stremio_server); /* (a Stremio that closed while it wasn't watched is caught up) */
}

static void on_stop_overlay(void *ctx)
{
    overlay_stop(S.overlay);
}

static void probe_piccap(HomePiccapDone done, void *done_ctx, void *ctx)
{
    done(ambient_piccap_installed(S.ambient), done_ctx);
}

/* ------------------------------------------------------------------ TMDB's region: the TV's store country (LG's, which matches the apps it offers) */

typedef struct {
    TmdbRegionDoneCb done;
    void *ctx;
} Region;

static char *country; /* NULL until the TV has been asked */

static void on_country(const cJSON *p, void *ctx)
{
    Region r = *(Region *)ctx;
    free(ctx);
    if (!country) country = strdup(js_str(js_get(p, "settings"), "smartServiceCountryCode2"));
    r.done(country, r.ctx);
}

static void tv_region(TmdbRegionDoneCb done, void *done_ctx, void *ctx)
{
    if (country) {
        done(country, done_ctx);
        return;
    }
    Region *r = malloc(sizeof *r);
    *r = (Region){ done, done_ctx };
    if (!luna_call("luna://com.webos.settingsservice/getSystemSettings", "{\"category\":\"option\",\"keys\":[\"smartServiceCountryCode2\"]}", 0, on_country, r)) {
        free(r);
        done("", done_ctx);
    }
}

/* ------------------------------------------------------------------ the page a phone opens */

static int is_yes(cJSON *status, const char *key) /* takes status */
{
    int yes = js_yes(js_get(status, key));
    cJSON_Delete(status);
    return yes;
}

static int keys_tmdb(void *ctx) { return is_yes(tmdb_status(S.tmdb), "configured"); }
static int keys_trakt(void *ctx) { return trakt_is_configured(S.trakt); }
static int keys_youtube(void *ctx) { return is_yes(youtube_status(S.youtube), "configured"); }
static int keys_emby(void *ctx) { return is_yes(emby_status(S.emby), "connected"); }

static const char *keys_jellyfin_url(void *ctx)
{
    static char url[1024];
    cJSON *status = jellyfin_status(S.jellyfin);
    snprintf(url, sizeof url, "%s", js_str(status, "serverUrl"));
    cJSON_Delete(status);
    return url;
}

typedef struct {
    KeysDoneCb done;
    void *ctx;
} KeysDone;

static void on_tmdb_key(cJSON *status, LangProblem *err, void *ctx)
{
    KeysDone k = *(KeysDone *)ctx;
    free(ctx);
    cJSON_Delete(status);
    k.done(!err, err, k.ctx);
}

static void keys_set_tmdb(const char *key, KeysDoneCb done, void *done_ctx, void *ctx)
{
    KeysDone *k = malloc(sizeof *k);
    *k = (KeysDone){ done, done_ctx };
    tmdb_set_key(S.tmdb, key, on_tmdb_key, k);
}

static int keys_set_trakt(const char *id, const char *secret, LangProblem **err, void *ctx)
{
    cJSON *status = trakt_setup(S.trakt, id, secret, err);
    cJSON_Delete(status);
    return status ? 0 : -1;
}

static int keys_set_youtube(const char *id, const char *secret, LangProblem **err, void *ctx)
{
    cJSON *status = youtube_setup(S.youtube, id, secret, err);
    cJSON_Delete(status);
    return status ? 0 : -1;
}

static int keys_set_jellyfin(const char *url, LangProblem **err, void *ctx)
{
    cJSON *status = jellyfin_set_server(S.jellyfin, url, err);
    cJSON_Delete(status);
    return status ? 0 : -1;
}

typedef struct {
    KeysStrCb done;
    void *ctx;
} Suggest;

static void on_emby_found(Loop *loop, const char *url, void *ctx)
{
    Suggest s = *(Suggest *)ctx;
    free(ctx);
    s.done(url, s.ctx);
}

static void keys_find_emby(KeysStrCb done, void *done_ctx, void *ctx)
{
    Suggest *s = malloc(sizeof *s);
    *s = (Suggest){ done, done_ctx };
    if (emby_suggest(S.emby, on_emby_found, s) != 0) on_emby_found(S.loop, "", s);
}

static void on_emby_signed_in(Loop *loop, cJSON *status, LangProblem *err, void *ctx)
{
    KeysDone k = *(KeysDone *)ctx;
    free(ctx);
    cJSON_Delete(status);
    k.done(!err, err, k.ctx);
}

static void keys_sign_in_emby(const char *url, const char *user, const char *password, KeysStillOpenFn still_open, void *still_open_ctx,
                              KeysDoneCb done, void *done_ctx, void *ctx)
{
    KeysDone *k = malloc(sizeof *k);
    *k = (KeysDone){ done, done_ctx };
    if (emby_sign_in(S.emby, url, user, password, still_open, still_open_ctx, on_emby_signed_in, k) != 0) {
        on_emby_signed_in(S.loop, NULL, problem("Home+ couldn’t reach that server"), k);
    }
}

/* A picture of its own takes the place of an album's. (Looked at first: an album that can't be forgotten would bring
 * another of its own, with this one on the TV already.) */
static LangProblem *keys_save_wallpaper(const void *data, size_t len, void *ctx)
{
    if (!config_writable()) return problem_raw(CONFIG_NOT_WRITTEN);
    LangProblem *err = wallpaper_save(S.wallpaper, data, len);
    return err || immich_forget(S.immich) == 0 ? err : problem_raw(CONFIG_NOT_WRITTEN);
}

static void on_album(LangProblem *err, void *ctx)
{
    KeysDone k = *(KeysDone *)ctx;
    free(ctx);
    k.done(!err, err, k.ctx);
}

static void keys_use_album(const char *link, KeysStillOpenFn still_open, void *still_open_ctx, KeysDoneCb done, void *done_ctx, void *ctx)
{
    KeysDone *k = malloc(sizeof *k);
    *k = (KeysDone){ done, done_ctx };
    immich_use(S.immich, link, still_open, still_open_ctx, on_album, k);
}

static void on_wallpaper(void *ctx)
{
    emit("wallpaper");
}

static int home_shown(void *ctx)
{
    return home_on_screen(S.home);
}

static int phone_page_open(void *ctx)
{
    return keys_wallpaper_open(S.keys);
}

/* ------------------------------------------------------------------ the Control Center over other apps */

/* Settings apps for the Control Center (no inputs: the remote's Input key has LG's own menu): apps.c has their names */
static const char *const SETTINGS_APPS[] = {
    "com.palm.app.settings", "com.webos.app.quicksettings", "com.webos.app.picturesettings", "com.webos.app.soundsettings", "com.webos.app.inputmgr"
};

/* What it may have Home+ open: each an event the launcher knows */
static const char *const HOME_TARGETS[] = {
    "recents", "accessibility", "settings", "general", "accounts", "about", "updates", "display", "homeButton", "remoteGuide",
    "remoteAdvanced", "presets", "textDisplay", "focusSettings", "motionSettings", "remoteControls", "audioHints"
};

typedef struct {
    OverlayDoneCb cb;
    void *ctx;
} OverlayDone;

static OverlayDone *overlay_done(OverlayDoneCb cb, void *ctx)
{
    OverlayDone *d = malloc(sizeof *d);
    *d = (OverlayDone){ cb, ctx };
    return d;
}

static int chooser_installed(void *ctx)
{
    return home_chooser_installed(home_get_chooser(S.home));
}

static void on_chooser_asked(int ok, const LangProblem *err, void *ctx)
{
    OverlayDone d = *(OverlayDone *)ctx;
    free(ctx);
    if (d.cb) d.cb(ok ? NULL : err ? problem_message(err) : "no answer", d.ctx);
}

static void chooser_ask(const char *app_id, void *ctx, OverlayDoneCb cb, void *cb_ctx)
{
    home_chooser_request(home_get_chooser(S.home), app_id, on_chooser_asked, overlay_done(cb, cb_ctx));
}

/* LG's own Quick Settings and Input picker, where the Control Center can't open: what they answer isn't waited on */
static void on_system_ui(const cJSON *payload, void *ctx)
{
    OverlayDone d = *(OverlayDone *)ctx;
    free(ctx);
    if (d.cb) d.cb(NULL, d.ctx);
}

static void lg_quick_settings(void *ctx, OverlayDoneCb cb, void *cb_ctx)
{
    home_quick_settings(S.home, on_system_ui, overlay_done(cb, cb_ctx));
}

static void lg_input_picker(void *ctx, OverlayDoneCb cb, void *cb_ctx)
{
    home_input_picker(S.home, on_system_ui, overlay_done(cb, cb_ctx));
}

static int web_panel(void *ctx)
{
    return home_lg_panels_are_apps(S.home);
}

static int preload_keys_on(void *ctx)
{
    return home_settings_key_state(S.home).on || home_key_state(S.home, HOME_KEY_INPUT).on;
}

typedef struct {
    OverlayJsonCb cb;
    void *ctx;
} OverlayJson;

static void on_running(int err, const cJSON *result, const LangProblem *why, void *ctx)
{
    OverlayJson j = *(OverlayJson *)ctx;
    free(ctx);
    if (err) j.cb(NULL, why ? problem_message(why) : "no answer", j.ctx);
    else j.cb(cJSON_Duplicate(result, 1), NULL, j.ctx);
}

static void overlay_running(void *ctx, OverlayJsonCb cb, void *cb_ctx)
{
    OverlayJson *j = malloc(sizeof *j);
    *j = (OverlayJson){ cb, cb_ctx };
    apps_running(S.apps, on_running, j);
}

typedef struct {
    OverlayStrCb cb;
    void *ctx;
} OverlayStr;

static void on_image_file(const char *file, void *ctx)
{
    OverlayStr s = *(OverlayStr *)ctx;
    free(ctx);
    s.cb(file, s.ctx);
}

static void overlay_image_file(const char *kind, const char *id, void *ctx, OverlayStrCb cb, void *cb_ctx)
{
    OverlayStr *s = malloc(sizeof *s);
    *s = (OverlayStr){ cb, cb_ctx };
    apps_image_file(S.apps, !strcmp(kind, "art") ? APPS_IMG_ART : APPS_IMG_ICON, id, on_image_file, s);
}

static void clear_wake(void *ctx)
{
    home_clear_wake(S.home);
}

static int has_live_tv(void *ctx)
{
    return apps_has(S.apps, CONTROL_LIVE_TV);
}

static const char *in_front(void *ctx)
{
    return home_last_foreground(S.home);
}

static void piccap_pause(void *ctx, ControlBoolCb cb, void *cb_ctx)
{
    ambient_pause_capture(S.ambient, cb, cb_ctx);
}

static void piccap_resume(void *ctx)
{
    ambient_resume_capture(S.ambient);
}

/* ------------------------------------------------------------------ Settings over other apps */

typedef struct {
    SettingsJsonCb json;
    SettingsDoneCb done;
    void *ctx;
} Asked;

static Asked *asked(SettingsJsonCb json, SettingsDoneCb done, void *ctx)
{
    Asked *a = malloc(sizeof *a);
    *a = (Asked){ json, done, ctx };
    return a;
}

static cJSON *settings_config(void *ctx)
{
    cJSON *cfg = config_read();
    js_set(cfg, "prefs", speech_effective_prefs(S.speech, cfg));
    return cfg;
}

static LangProblem *settings_set_prefs(const cJSON *patch, void *ctx)
{
    return prefs_set(patch);
}

static cJSON *settings_accounts(void *ctx)
{
    return accounts_status();
}

static int settings_elevated(void *ctx)
{
    return is_root();
}

static cJSON *settings_language(void *ctx)
{
    return language_state();
}

static cJSON *settings_updates(void *ctx)
{
    return updates_state_json(S.updates);
}

static int settings_wallpaper(void *ctx)
{
    return wallpaper_is_set(S.wallpaper);
}

static int settings_wallpaper_album(void *ctx)
{
    char *album = immich_album(S.immich);
    free(album);
    return album != NULL;
}

static void on_settings_home(int ok, cJSON *state, const LangProblem *err, void *ctx)
{
    Asked a = *(Asked *)ctx;
    free(ctx);
    a.json(state, ok ? NULL : err ? problem_message(err) : "no answer", a.ctx);
}

static void settings_home(void *ctx, SettingsJsonCb cb, void *cb_ctx)
{
    home_state(S.home, on_settings_home, asked(cb, NULL, cb_ctx));
}

static void on_settings_home_set(int ok, const LangProblem *err, void *ctx)
{
    Asked a = *(Asked *)ctx;
    free(ctx);
    LangProblem *unsaid = ok || err ? NULL : problem_raw("no answer");
    a.done(ok ? NULL : err ? err : unsaid, a.ctx);
    problem_free(unsaid);
}

/* Home Chooser is asked once the panel has closed: its window opens under it (overlay.c) */
static void settings_set_home(const cJSON *body, void *ctx, SettingsDoneCb cb, void *cb_ctx)
{
    if (!cJSON_IsTrue(js_get(body, "chooser")) || !overlay_is_open(S.overlay)) {
        home_set(S.home, body, on_settings_home_set, asked(NULL, cb, cb_ctx));
        return;
    }
    char why[256] = "";
    LangProblem *err = overlay_defer_home_chooser(S.overlay, why, sizeof why) == 0 ? NULL : problem_raw(why);
    cb(err, cb_ctx);
    problem_free(err);
}

static void on_settings_apps(int err, const cJSON *result, const LangProblem *why, void *ctx)
{
    Asked a = *(Asked *)ctx;
    free(ctx);
    if (err) a.json(NULL, why ? problem_message(why) : "no answer", a.ctx);
    else a.json(cJSON_Duplicate(cJSON_IsObject(result) ? js_get(result, "settings") : result, 1), NULL, a.ctx);
}

static void settings_apps(void *ctx, SettingsJsonCb cb, void *cb_ctx)
{
    apps_list_known(S.apps, on_settings_apps, asked(cb, NULL, cb_ctx));
}

static void settings_tv_apps(void *ctx, SettingsJsonCb cb, void *cb_ctx)
{
    apps_system_settings(S.apps, on_settings_apps, asked(cb, NULL, cb_ctx));
}

static void settings_updates_act(const cJSON *body, void *ctx, SettingsDoneCb cb, void *cb_ctx)
{
    LangProblem *err = NULL;
    cJSON_Delete(updates_act(S.updates, body, &err));
    emit("release"); /* (from the panel over another app: the launcher shows it too) */
    cb(err, cb_ctx);
    problem_free(err);
}

/* ------------------------------------------------------------------ all of them */

#define COUNT(a) ((int)(sizeof(a) / sizeof *(a)))

void parts_new(void)
{
    S.events = events_new(S.loop);
    S.inputs = inputs_new(&(InputsOpts){ .loop = S.loop, .emit = on_emit });
    S.apps = apps_new(S.loop, NULL, S.inputs);
    S.images = images_new(S.loop, S.work, NULL);
    S.ambient = ambient_new(S.loop, S.work);
    S.home = home_new(&(HomeOpts){
        .loop = S.loop, .work = S.work, .port = S.port, .app_dir = S.app_dir, .service_dir = S.service_dir,
        .on_emit = on_emit, .on_foreground_changed = on_foreground, .on_app_life = on_app_life,
        .on_life_subscribed = on_life_subscribed, .on_stop_overlay = on_stop_overlay, .probe_piccap = probe_piccap,
    });
    S.speech = speech_new(S.loop, &(SpeechOpts){ .emit = on_emit, .is_uninstalling = is_uninstalling });
    S.stremio = stremio_new(S.loop, S.work);
    S.stremio_server = stremio_server_new(S.loop, NULL, NULL);
    S.origin = stremio_origin_new(S.loop);
    S.trakt = trakt_new(S.loop, S.work);
    S.youtube = youtube_new(&(YouTubeOpts){ .loop = S.loop, .work = S.work, .emit = on_emit });
    S.tmdb = tmdb_new(&(TmdbOpts){ .loop = S.loop, .work = S.work, .tv_region = tv_region });
    S.artwork = artwork_fallback_new(S.loop, S.work);
    S.recommendations = recommendations_new(&(RecommendationsOpts){ .loop = S.loop, .tmdb = S.tmdb, .artwork_fallback = S.artwork });
    S.jellyfin = jellyfin_new(S.loop, S.work, NULL);
    S.plex = plex_new(S.loop, S.work, NULL);
    S.emby = emby_new(S.loop, S.work, NULL);
    S.wallpaper = wallpaper_new(&(WallpaperOpts){ .changed = on_wallpaper });
    cJSON *cfg = config_read();
    wallpaper_person(S.wallpaper, people_now(cfg));
    cJSON_Delete(cfg);
    S.immich = immich_new(&(ImmichOpts){
        .loop = S.loop, .work = S.work, .wallpaper = S.wallpaper, .in_front = home_shown, .busy = phone_page_open,
    });
    S.keys = keys_new(&(KeysOpts){
        .loop = S.loop, .tmdb_configured = keys_tmdb, .trakt_configured = keys_trakt, .youtube_configured = keys_youtube,
        .jellyfin_server_url = keys_jellyfin_url, .emby_connected = keys_emby, .tmdb_set_key = keys_set_tmdb,
        .trakt_setup = keys_set_trakt, .youtube_setup = keys_set_youtube, .jellyfin_set_server = keys_set_jellyfin,
        .emby_suggest = keys_find_emby, .emby_sign_in = keys_sign_in_emby, .wallpaper_save = keys_save_wallpaper,
        .wallpaper_album = keys_use_album, .person_save = keys_person_save, .person_asked = keys_person_asked, .emit = on_emit,
    });
    int extras = 0;
    const ControlExtra *extra = ambient_controls(S.ambient, &extras);
    S.control = control_new(&(ControlOpts){ .live_tv = has_live_tv, .extra = extra, .extra_count = extras }); /* the TV's controls, and ambient light (HyperHDR, PicCap) */
    S.overlay = overlay_new(&(OverlayOpts){
        .loop = S.loop, .control = S.control, .app_dir = S.app_dir, .port = S.port, .token = S.token,
        .settings_apps = SETTINGS_APPS, .settings_apps_count = COUNT(SETTINGS_APPS),
        .home_targets = HOME_TARGETS, .home_targets_count = COUNT(HOME_TARGETS),
        .wants_frames = prefs_want_frames, .state_for_prefs = prefs_for_overlay,
        .hc_installed = chooser_installed, .hc_request = chooser_ask, .pic_pause = piccap_pause, .pic_resume = piccap_resume,
        .web_panel = web_panel, .preload_keys_on = preload_keys_on, .api_running = overlay_running, .image_file = overlay_image_file,
        .emit = on_emit, .clear_wake = clear_wake, .is_uninstalling = is_uninstalling, .get_last_foreground = in_front,
        .quick_settings = lg_quick_settings, .input_picker = lg_input_picker,
    });
    S.updates = updates_new(&(UpdatesOpts){ .loop = S.loop, .work = S.work, .startup_delay_ms = -1, .on_checked = release_checked });
    S.settings = settings_new(&(SettingsOpts){
        .read_config = settings_config, .set_prefs = settings_set_prefs, .accounts = settings_accounts, .elevated = settings_elevated,
        .language = settings_language, .updates_state = settings_updates, .wallpaper = settings_wallpaper,
        .wallpaper_album = settings_wallpaper_album, .home = settings_home,
        .set_home = settings_set_home, .apps = settings_apps, .tv_apps = settings_tv_apps, .updates_act = settings_updates_act,
    });
}

void parts_start(void)
{
    apps_look(S.apps); /* (the launcher, which asks next, needn't wait for it) */
    home_start(S.home);
    inputs_start(S.inputs);
    language_watch();
    speech_start(S.speech);
    youtube_start(S.youtube);
    overlay_start_preload(S.overlay);
    updates_start(S.updates);
    immich_start(S.immich);
}

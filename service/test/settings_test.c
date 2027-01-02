/* Unit tests for service/src/settings.c: the pages and their rows, changing one (update checks too), and that
 * a change of language asks for the apps again. */
#include "lang.h"
#include "settings.h"
#include "util.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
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

#define CHECK_STR(got, want, ...)                                                 \
    do {                                                                          \
        const char *_g = (got);                                                   \
        const char *_w = (want);                                                  \
        if (!_g || !_w || strcmp(_g, _w) != 0) {                                  \
            failures++;                                                           \
            printf("  FAIL (line %d): got \"%s\", want \"%s\" — ", __LINE__,      \
                   _g ? _g : "(null)", _w ? _w : "(null)");                       \
            printf(__VA_ARGS__);                                                  \
            printf("\n");                                                         \
        }                                                                         \
    } while (0)

typedef struct {
    cJSON *cfg;
    cJSON *home_obj;
    cJSON *apps_arr;
    cJSON *tv_arr;
    cJSON *accounts_obj;
    cJSON *language_obj;
    cJSON *home_asked;
    cJSON *updates_asked;
    int has_updates;
    int updates_auto;
    int elevated;
    int apps_calls;
    int wallpaper; /* -1: the service has no wallpaper to ask about */
    int album;     /* ...and it's from an Immich album */
    /* What fails, and how */
    const char *home_fails; /* the TV's answer about Home */
    int set_home_fails, set_prefs_fails, updates_fail;
    const LangProblem *gave; /* the one set_home or updates_act passed on */
} MockEnv;

static void env_init(MockEnv *e)
{
    memset(e, 0, sizeof *e);
    e->cfg = cJSON_CreateObject();
    e->home_obj = cJSON_Parse(
        "{\"mode\":\"watch\",\"noFlashActive\":false,\"noFlashAvailable\":true,"
        "\"settingsKey\":{\"available\":true,\"on\":true},"
        "\"inputKey\":{\"available\":true,\"on\":false},\"piccap\":true}");
    e->apps_arr = cJSON_CreateArray();
    e->tv_arr = cJSON_Parse("[{\"id\":\"com.palm.app.settings\",\"label\":\"All Settings\"}]");
    e->accounts_obj = cJSON_Parse(
        "{\"stremio\":{\"connected\":false},\"trakt\":{\"configured\":false,\"connected\":false},"
        "\"jellyfin\":{\"connected\":false},\"plex\":{\"connected\":false},"
        "\"emby\":{\"connected\":false},\"tmdb\":{\"configured\":false}}");
    e->home_asked = cJSON_CreateArray();
    e->updates_asked = cJSON_CreateArray();
    e->elevated = 1;
}

static void env_free(MockEnv *e)
{
    cJSON_Delete(e->cfg);
    cJSON_Delete(e->home_obj);
    cJSON_Delete(e->apps_arr);
    cJSON_Delete(e->tv_arr);
    cJSON_Delete(e->accounts_obj);
    cJSON_Delete(e->language_obj);
    cJSON_Delete(e->home_asked);
    cJSON_Delete(e->updates_asked);
}

static cJSON *mock_read_cfg(void *ctx)
{
    MockEnv *e = ctx;
    return cJSON_Duplicate(e->cfg, 1);
}

static LangProblem *mock_set_prefs(const cJSON *patch, void *ctx)
{
    MockEnv *e = ctx;
    if (e->set_prefs_fails) return problem_raw("No writable config directory");
    cJSON *prefs = cJSON_GetObjectItemCaseSensitive(e->cfg, "prefs");
    if (!cJSON_IsObject(prefs)) {
        cJSON_DeleteItemFromObjectCaseSensitive(e->cfg, "prefs");
        prefs = cJSON_CreateObject();
        cJSON_AddItemToObject(e->cfg, "prefs", prefs);
    }
    const cJSON *it = NULL;
    cJSON_ArrayForEach(it, patch) {
        if (!it->string) continue;
        cJSON_DeleteItemFromObjectCaseSensitive(prefs, it->string);
        cJSON_AddItemToObject(prefs, it->string, cJSON_Duplicate(it, 1));
    }
    return NULL;
}

static void mock_home(void *ctx, SettingsJsonCb cb, void *cb_ctx)
{
    MockEnv *e = ctx;
    if (e->home_fails) cb(NULL, e->home_fails, cb_ctx);
    else cb(cJSON_Duplicate(e->home_obj, 1), NULL, cb_ctx);
}

/* A change that fails, the way the service's own do: with a value in the words. */
static void fail_with(MockEnv *e, const char *english, SettingsDoneCb cb, void *cb_ctx)
{
    LangProblem *p = problem(english, "no answer");
    e->gave = p;
    cb(p, cb_ctx);
    problem_free(p);
}

static void mock_set_home(const cJSON *body, void *ctx, SettingsDoneCb cb, void *cb_ctx)
{
    MockEnv *e = ctx;
    cJSON_AddItemToArray(e->home_asked, cJSON_Duplicate(body, 1));
    if (e->set_home_fails) fail_with(e, "Home Chooser didn't open: %s", cb, cb_ctx);
    else cb(NULL, cb_ctx);
}

static void mock_apps(void *ctx, SettingsJsonCb cb, void *cb_ctx)
{
    MockEnv *e = ctx;
    e->apps_calls++;
    cb(cJSON_Duplicate(e->apps_arr, 1), NULL, cb_ctx);
}

static void mock_tv_apps(void *ctx, SettingsJsonCb cb, void *cb_ctx)
{
    MockEnv *e = ctx;
    cb(cJSON_Duplicate(e->tv_arr, 1), NULL, cb_ctx);
}

static cJSON *mock_accounts(void *ctx)
{
    MockEnv *e = ctx;
    return cJSON_Duplicate(e->accounts_obj, 1);
}

static int mock_wallpaper(void *ctx)
{
    MockEnv *e = ctx;
    return e->wallpaper;
}

static int mock_album(void *ctx)
{
    MockEnv *e = ctx;
    return e->album;
}

static int mock_elevated(void *ctx)
{
    MockEnv *e = ctx;
    return e->elevated;
}

static cJSON *mock_language(void *ctx)
{
    MockEnv *e = ctx;
    return e->language_obj ? cJSON_Duplicate(e->language_obj, 1) : NULL;
}

static cJSON *mock_updates_state(void *ctx)
{
    MockEnv *e = ctx;
    cJSON *o = cJSON_CreateObject();
    cJSON_AddBoolToObject(o, "automatic", e->updates_auto);
    return o;
}

static void mock_updates_act(const cJSON *body, void *ctx, SettingsDoneCb cb, void *cb_ctx)
{
    MockEnv *e = ctx;
    cJSON_AddItemToArray(e->updates_asked, cJSON_Duplicate(body, 1));
    if (e->updates_fail) {
        fail_with(e, "No release list: %s", cb, cb_ctx);
        return;
    }
    e->updates_auto = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(body, "enabled"));
    cb(NULL, cb_ctx);
}

static Settings *make_settings(MockEnv *e, const char *version)
{
    SettingsOpts opts = {
        .ctx = e,
        .read_config = mock_read_cfg,
        .set_prefs = mock_set_prefs,
        .accounts = mock_accounts,
        .elevated = mock_elevated,
        .language = e->language_obj ? mock_language : NULL,
        .updates_state = e->has_updates ? mock_updates_state : NULL,
        .home = mock_home,
        .set_home = mock_set_home,
        .apps = mock_apps,
        .tv_apps = mock_tv_apps,
        .updates_act = e->has_updates ? mock_updates_act : NULL,
        .wallpaper = e->wallpaper < 0 ? NULL : mock_wallpaper,
        .wallpaper_album = e->wallpaper < 0 ? NULL : mock_album,
        .version = version ? version : "1.2.3"
    };
    return settings_new(&opts);
}

typedef struct {
    int done;
    cJSON *res;
    char err[512];   /* in English, as the log has it */
    char shown[512]; /* as the screen has it */
    const LangProblem *got;
    int has_err;
} SyncSt;

static void on_st(cJSON *res, const char *err, void *ctx)
{
    SyncSt *s = ctx;
    s->done = 1;
    s->res = res;
    if (err) { s->has_err = 1; snprintf(s->err, sizeof s->err, "%s", err); }
}

static void on_done(const LangProblem *err, void *ctx)
{
    SyncSt *s = ctx;
    s->done = 1;
    if (!err) return;
    s->has_err = 1;
    s->got = err;
    snprintf(s->err, sizeof s->err, "%s", problem_message(err));
    char *shown = lang_shown(err);
    snprintf(s->shown, sizeof s->shown, "%s", shown ? shown : "");
    free(shown);
}

static cJSON *get_state(Settings *st)
{
    SyncSt s = { 0 };
    settings_state(st, on_st, &s);
    CHECK(s.done && !s.has_err && s.res, "settings_state ok");
    return s.res;
}

static SyncSt do_act(Settings *st, const char *row, int dir)
{
    SyncSt s = { 0 };
    settings_act(st, row, dir, on_done, &s);
    CHECK(s.done == 1, "settings_act %s done", row);
    return s;
}

static const cJSON *find_id(const cJSON *arr, const char *id)
{
    const cJSON *it = NULL;
    cJSON_ArrayForEach(it, arr) {
        const char *g = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(it, "id"));
        if (g && strcmp(g, id) == 0) return it;
    }
    return NULL;
}

static const cJSON *find_row(const cJSON *state, const char *page_id, const char *row_id)
{
    const cJSON *pages = cJSON_GetObjectItemCaseSensitive(state, "pages");
    const cJSON *page = find_id(pages, page_id);
    if (!page) return NULL;
    return find_id(cJSON_GetObjectItemCaseSensitive(page, "rows"), row_id);
}

static const char *str_of(const cJSON *o, const char *k)
{
    return o ? cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(o, k)) : NULL;
}

/* The one asked of a mock, and nothing else */
static int asked_is(const cJSON *got, const char *want)
{
    cJSON *w = cJSON_Parse(want);
    int same = cJSON_Compare(got, w, 1);
    cJSON_Delete(w);
    return same;
}

/* Changing a row that isn't offered says so */
static int not_offered(Settings *st, const char *row, int dir)
{
    SyncSt s = do_act(st, row, dir);
    return s.has_err && strstr(s.err, "not a setting") != NULL;
}

/* The ids of a page's rows, joined: what's on it, in order */
static void row_ids(const cJSON *state, const char *page_id, char *out, size_t size)
{
    const cJSON *r = NULL;
    out[0] = '\0';
    cJSON_ArrayForEach(r, cJSON_GetObjectItemCaseSensitive(
                              find_id(cJSON_GetObjectItemCaseSensitive(state, "pages"), page_id), "rows")) {
        size_t n = strlen(out);
        snprintf(out + n, size - n, "%s%s", n ? "," : "", str_of(r, "id"));
    }
}

static void patch_obj(cJSON *dst, const char *json)
{
    cJSON *p = cJSON_Parse(json);
    const cJSON *it = NULL;
    cJSON_ArrayForEach(it, p) {
        if (!it->string) continue;
        cJSON_DeleteItemFromObjectCaseSensitive(dst, it->string);
        cJSON_AddItemToObject(dst, it->string, cJSON_Duplicate(it, 1));
    }
    cJSON_Delete(p);
}

/* ------------------------------------------------------------------ 21+ tests */

static void test_01_page_order_and_conditional(void)
{
    MockEnv e; env_init(&e);
    Settings *st = make_settings(&e, NULL);
    cJSON *res = get_state(st);
    const cJSON *pages = cJSON_GetObjectItemCaseSensitive(res, "pages");
    const char *want[] = { "remote", "display", "tiles", "controlCenter", "general", "accessibility", "accounts", "tv", "about" };
    CHECK(cJSON_GetArraySize(pages) == 9, "t1 9 pages");
    for (int i = 0; i < 9; i++) CHECK_STR(str_of(cJSON_GetArrayItem(pages, i), "id"), want[i], "t1 page %d", i);
    cJSON_Delete(res);
    settings_free(st);

    /* No PicCap -> no controlCenter */
    patch_obj(e.home_obj, "{\"piccap\":false}");
    st = make_settings(&e, NULL);
    res = get_state(st);
    CHECK(find_id(cJSON_GetObjectItemCaseSensitive(res, "pages"), "controlCenter") == NULL, "t1 no piccap");
    cJSON_Delete(res);
    settings_free(st);

    /* settingsKey unavailable -> no controlCenter */
    patch_obj(e.home_obj, "{\"piccap\":true,\"settingsKey\":{\"available\":false,\"on\":false}}");
    st = make_settings(&e, NULL);
    res = get_state(st);
    CHECK(find_id(cJSON_GetObjectItemCaseSensitive(res, "pages"), "controlCenter") == NULL, "t1 no settingsKey");
    cJSON_Delete(res);
    settings_free(st);

    /* No TV apps -> no tv page */
    cJSON_Delete(e.tv_arr);
    e.tv_arr = cJSON_CreateArray();
    st = make_settings(&e, NULL);
    res = get_state(st);
    CHECK(find_id(cJSON_GetObjectItemCaseSensitive(res, "pages"), "tv") == NULL, "t1 no tv");
    cJSON_Delete(res);
    settings_free(st);
    env_free(&e);
}

static void test_02_rows_have_id_kind_label_no_set(void)
{
    MockEnv e; env_init(&e);
    Settings *st = make_settings(&e, NULL);
    cJSON *res = get_state(st);
    const cJSON *p = NULL;
    cJSON_ArrayForEach(p, cJSON_GetObjectItemCaseSensitive(res, "pages")) {
        const cJSON *r = NULL;
        cJSON_ArrayForEach(r, cJSON_GetObjectItemCaseSensitive(p, "rows")) {
            CHECK(str_of(r, "id") && *str_of(r, "id") && str_of(r, "kind") && *str_of(r, "kind") &&
                  str_of(r, "label") && *str_of(r, "label"), "t2 row fields");
            CHECK(cJSON_GetObjectItemCaseSensitive(r, "set") == NULL, "t2 no set field");
        }
    }
    cJSON_Delete(res);
    settings_free(st);
    env_free(&e);
}

static void test_03_time_steps_both_ways_and_wraps(void)
{
    MockEnv e; env_init(&e);
    patch_obj(e.cfg, "{\"prefs\":{\"dimMinutes\":10}}");
    Settings *st = make_settings(&e, NULL);

    cJSON *res = get_state(st);
    CHECK_STR(str_of(find_row(res, "display", "dimAfter"), "value"), "10 min", "t3 10 min");
    cJSON_Delete(res);

    CHECK(!do_act(st, "dimAfter", 1).has_err, "t3 +1");
    CHECK((int)cJSON_GetNumberValue(cJSON_GetObjectItemCaseSensitive(cJSON_GetObjectItemCaseSensitive(e.cfg, "prefs"), "dimMinutes")) == -1, "t3 -1");
    res = get_state(st);
    CHECK_STR(str_of(find_row(res, "display", "dimAfter"), "value"), "Never", "t3 Never");
    cJSON_Delete(res);

    CHECK(!do_act(st, "dimAfter", 1).has_err, "t3 wrap");
    CHECK((int)cJSON_GetNumberValue(cJSON_GetObjectItemCaseSensitive(cJSON_GetObjectItemCaseSensitive(e.cfg, "prefs"), "dimMinutes")) == 1, "t3 1");

    CHECK(!do_act(st, "dimAfter", -1).has_err, "t3 back");
    CHECK((int)cJSON_GetNumberValue(cJSON_GetObjectItemCaseSensitive(cJSON_GetObjectItemCaseSensitive(e.cfg, "prefs"), "dimMinutes")) == -1, "t3 -1 back");

    settings_free(st);
    env_free(&e);
}

static void test_04_default_times(void)
{
    MockEnv e; env_init(&e);
    Settings *st = make_settings(&e, NULL);
    cJSON *res = get_state(st);
    CHECK_STR(str_of(find_row(res, "display", "dimAfter"), "value"), "2 min", "t4 dim 2");
    CHECK_STR(str_of(find_row(res, "display", "offAfter"), "value"), "10 min", "t4 off 10");
    cJSON_Delete(res);

    do_act(st, "dimAfter", 1);
    do_act(st, "offAfter", -1);
    const cJSON *prefs = cJSON_GetObjectItemCaseSensitive(e.cfg, "prefs");
    CHECK((int)cJSON_GetNumberValue(cJSON_GetObjectItemCaseSensitive(prefs, "dimMinutes")) == 5, "t4 dim 5");
    CHECK((int)cJSON_GetNumberValue(cJSON_GetObjectItemCaseSensitive(prefs, "offMinutes")) == 5, "t4 off 5");

    settings_free(st);
    env_free(&e);
}

static void test_05_defaults_on_and_toggles(void)
{
    MockEnv e; env_init(&e);
    Settings *st = make_settings(&e, NULL);
    const char *pairs[][3] = { { "pixelShift", "display", "pixelShift" }, { "calmColours", "display", "calmColours" } };
    for (int i = 0; i < 2; i++) {
        cJSON *res = get_state(st);
        CHECK_STR(str_of(find_row(res, pairs[i][1], pairs[i][0]), "value"), "On", "t5 %s on", pairs[i][0]);
        cJSON_Delete(res);
        do_act(st, pairs[i][0], 1);
        CHECK(cJSON_IsFalse(cJSON_GetObjectItemCaseSensitive(cJSON_GetObjectItemCaseSensitive(e.cfg, "prefs"), pairs[i][2])), "t5 %s false", pairs[i][0]);
        res = get_state(st);
        CHECK_STR(str_of(find_row(res, pairs[i][1], pairs[i][0]), "value"), "Off", "t5 %s off", pairs[i][0]);
        cJSON_Delete(res);
    }

    cJSON *res = get_state(st);
    CHECK_STR(str_of(find_row(res, "general", "sounds"), "value"), "On", "t5 sounds on");
    cJSON_Delete(res);
    do_act(st, "sounds", -1);
    CHECK(cJSON_IsFalse(cJSON_GetObjectItemCaseSensitive(cJSON_GetObjectItemCaseSensitive(e.cfg, "prefs"), "sounds")), "t5 sounds false");

    res = get_state(st);
    CHECK_STR(str_of(find_row(res, "display", "topShelf"), "value"), "Turns Pages", "t5 turns");
    cJSON_Delete(res);
    do_act(st, "topShelf", 1);
    CHECK(cJSON_IsFalse(cJSON_GetObjectItemCaseSensitive(cJSON_GetObjectItemCaseSensitive(e.cfg, "prefs"), "shelfTurns")), "t5 shelfTurns false");
    res = get_state(st);
    CHECK_STR(str_of(find_row(res, "accessibility", "presets"), "value"), "Custom", "t5 preset Custom");
    CHECK_STR(str_of(find_row(res, "display", "topShelf"), "value"), "Stays Still", "t5 stays still");
    CHECK_STR(str_of(find_row(res, "general", "clock"), "value"), "12-Hour", "t5 12h");
    cJSON_Delete(res);

    do_act(st, "clock", 1);
    res = get_state(st);
    CHECK_STR(str_of(find_row(res, "general", "clock"), "value"), "24-Hour", "t5 24h");
    cJSON_Delete(res);

    const char *qids[] = { "reduceMotion", "reduceTransparency" };
    for (int i = 0; i < 2; i++) {
        res = get_state(st);
        CHECK_STR(str_of(find_row(res, "accessibility", qids[i]), "value"), "Off", "t5 %s off", qids[i]);
        cJSON_Delete(res);
        do_act(st, qids[i], 1);
        CHECK(cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(cJSON_GetObjectItemCaseSensitive(e.cfg, "prefs"), qids[i])), "t5 %s true", qids[i]);
        res = get_state(st);
        CHECK_STR(str_of(find_row(res, "accessibility", qids[i]), "value"), "On", "t5 %s on", qids[i]);
        cJSON_Delete(res);
    }

    settings_free(st);
    env_free(&e);
}

static void test_06_accessibility_sections_and_presets(void)
{
    MockEnv e; env_init(&e);
    Settings *st = make_settings(&e, NULL);
    cJSON *res = get_state(st);
    const cJSON *acc = find_id(cJSON_GetObjectItemCaseSensitive(res, "pages"), "accessibility");
    const cJSON *rows = cJSON_GetObjectItemCaseSensitive(acc, "rows");
    const char *want_lbl[] = { "Presets", "Text & Display", "Focus", "Motion", "Remote Controls", "Audio & Hints", "Reduce Motion", "Reduce Transparency" };
    const char *want_kind[] = { "home", "home", "home", "home", "home", "home", "step", "step" };
    const char *want_id[] = { "presets", "textDisplay", "focusSettings", "motionSettings", "remoteControls", "audioHints", "reduceMotion", "reduceTransparency" };
    CHECK(cJSON_GetArraySize(rows) == 8, "t6 8 rows");
    for (int i = 0; i < 8; i++) {
        const cJSON *r = cJSON_GetArrayItem(rows, i);
        CHECK_STR(str_of(r, "label"), want_lbl[i], "t6 lbl %d", i);
        CHECK_STR(str_of(r, "kind"), want_kind[i], "t6 kind %d", i);
        CHECK_STR(str_of(r, i < 6 ? "page" : "id"), want_id[i], "t6 page/id %d", i);
        CHECK(str_of(r, "icon") && str_of(r, "icon")[0], "t6 icon %d", i);
        if (i < 6) CHECK(str_of(r, "desc") && str_of(r, "desc")[0], "t6 desc %d", i);
    }
    CHECK_STR(str_of(find_row(res, "accessibility", "presets"), "value"), "Standard", "t6 Standard");
    cJSON_Delete(res);

    const char *cases[][3] = {
        { "read",     "Easy to Read",     "Easy to Read is on." },
        { "calm",     "Calm",             "Calm is on." },
        { "navigate", "Easy to Navigate", "Easy to Navigate is on." },
        { "custom",   "Custom",           "Pick a preset or adjust each setting yourself." },
        { "invalid",  "Standard",         "Pick a preset or adjust each setting yourself." }
    };
    for (int i = 0; i < 5; i++) {
        char buf[128];
        snprintf(buf, sizeof buf, "{\"prefs\":{\"accessibilityPreset\":\"%s\"}}", cases[i][0]);
        cJSON_Delete(e.cfg);
        e.cfg = cJSON_Parse(buf);
        res = get_state(st);
        CHECK_STR(str_of(find_row(res, "accessibility", "presets"), "value"), cases[i][1], "t6 preset %s", cases[i][0]);
        CHECK_STR(str_of(find_id(cJSON_GetObjectItemCaseSensitive(res, "pages"), "accessibility"), "about"), cases[i][2], "t6 about %s", cases[i][0]);
        cJSON_Delete(res);
    }
    SyncSt bad = do_act(st, "presets", 1);
    CHECK(bad.has_err && strstr(bad.err, "not a setting"), "t6 presets not actable");

    settings_free(st);
    env_free(&e);
}

static void test_07_top_shelf_details(void)
{
    MockEnv e; env_init(&e);
    Settings *st = make_settings(&e, NULL);
    cJSON *res = get_state(st);
    CHECK_STR(str_of(find_row(res, "display", "topShelfDetails"), "value"), "Full", "t7 Full");
    cJSON_Delete(res);

    do_act(st, "topShelfDetails", 1);
    CHECK_STR(str_of(cJSON_GetObjectItemCaseSensitive(e.cfg, "prefs"), "topShelfDetails"), "off", "t7 off");
    do_act(st, "topShelfDetails", -1);
    CHECK_STR(str_of(cJSON_GetObjectItemCaseSensitive(e.cfg, "prefs"), "topShelfDetails"), "full", "t7 full");
    do_act(st, "topShelfDetails", -1);
    res = get_state(st);
    CHECK_STR(str_of(find_row(res, "display", "topShelfDetails"), "value"), "Compact", "t7 Compact");
    cJSON_Delete(res);

    settings_free(st);
    env_free(&e);
}

static void test_08_remote_and_startup(void)
{
    MockEnv e; env_init(&e);
    Settings *st = make_settings(&e, NULL);
    cJSON *res = get_state(st);
    const cJSON *rem = find_id(cJSON_GetObjectItemCaseSensitive(res, "pages"), "remote");
    CHECK_STR(str_of(rem, "name"), "Remote & Startup", "t8 name");
    const cJSON *rows = cJSON_GetObjectItemCaseSensitive(rem, "rows");
    const char *want[] = { "homeButton", "startupHome", "settingsButton", "inputButton", "remoteGuide", "remoteAdvanced" };
    CHECK(cJSON_GetArraySize(rows) == 6, "t8 6 rows");
    for (int i = 0; i < 6; i++) CHECK_STR(str_of(cJSON_GetArrayItem(rows, i), "id"), want[i], "t8 row %d", i);
    CHECK_STR(str_of(cJSON_GetArrayItem(rows, 0), "value"), "Home+", "t8 Home+");
    char pages_of[128] = "";
    const cJSON *row = NULL;
    cJSON_ArrayForEach(row, rows) {
        if (strcmp(str_of(row, "kind"), "home") != 0) continue;
        size_t n = strlen(pages_of);
        snprintf(pages_of + n, sizeof pages_of - n, "%s%s", n ? "," : "", str_of(row, "page"));
    }
    CHECK_STR(pages_of, "homeButton,remoteGuide,remoteAdvanced", "t8 what opens Home+");
    cJSON_Delete(res);

    CHECK(not_offered(st, "homeButton", 1), "t8 homeButton reject");
    CHECK(not_offered(st, "noFlash", 1), "t8 noFlash reject");
    CHECK(not_offered(st, "defaultHome", 1), "t8 defaultHome reject");

    CHECK(!do_act(st, "settingsButton", 1).has_err, "t8 settingsButton");
    CHECK(!do_act(st, "inputButton", 1).has_err, "t8 inputButton");
    CHECK(cJSON_GetArraySize(e.home_asked) == 2, "t8 2 home calls");
    CHECK(asked_is(e.home_asked, "[{\"settingsKey\":false},{\"inputKey\":true}]"), "t8 what's asked of Home");
    settings_free(st);
    env_free(&e);

    /* mode: off */
    env_init(&e);
    patch_obj(e.home_obj, "{\"mode\":\"off\"}");
    st = make_settings(&e, NULL);
    res = get_state(st);
    CHECK_STR(str_of(find_row(res, "remote", "homeButton"), "value"), "LG Home", "t8 LG Home");
    cJSON_Delete(res);
    CHECK(not_offered(st, "homeButton", 1), "t8 homeButton off reject");
    CHECK(cJSON_GetArraySize(e.home_asked) == 0, "t8 no home calls");
    settings_free(st);
    env_free(&e);
}

static void test_09_unavailable_keys_open_advanced(void)
{
    MockEnv e; env_init(&e);
    patch_obj(e.home_obj, "{\"noFlashAvailable\":false,\"settingsKey\":{\"available\":false,\"on\":false},\"inputKey\":{\"available\":false,\"on\":false}}");
    Settings *st = make_settings(&e, NULL);
    cJSON *res = get_state(st);
    CHECK_STR(str_of(find_row(res, "remote", "settingsButton"), "value"), "LG Quick Settings", "t9 sk val");
    CHECK_STR(str_of(find_row(res, "remote", "settingsButton"), "page"), "remoteAdvanced", "t9 sk page");
    CHECK_STR(str_of(find_row(res, "remote", "inputButton"), "value"), "LG Input Picker", "t9 ik val");
    CHECK_STR(str_of(find_row(res, "remote", "inputButton"), "page"), "remoteAdvanced", "t9 ik page");
    const cJSON *rows = cJSON_GetObjectItemCaseSensitive(find_id(cJSON_GetObjectItemCaseSensitive(res, "pages"), "remote"), "rows");
    CHECK_STR(str_of(cJSON_GetArrayItem(rows, 2), "id"), "settingsButton", "t9 third");
    CHECK_STR(str_of(cJSON_GetArrayItem(rows, 3), "id"), "inputButton", "t9 fourth");
    cJSON_Delete(res);
    CHECK(not_offered(st, "settingsButton", 1), "t9 sk reject");
    CHECK(not_offered(st, "inputButton", 1), "t9 ik reject");
    settings_free(st);
    env_free(&e);
}

static void test_10_home_chooser_mode(void)
{
    MockEnv e; env_init(&e);
    patch_obj(e.home_obj, "{\"mode\":\"chooser\",\"noFlashAvailable\":false,\"defaultHomeAvailable\":true}");
    Settings *st = make_settings(&e, NULL);
    cJSON *res = get_state(st);
    const cJSON *rows = cJSON_GetObjectItemCaseSensitive(find_id(cJSON_GetObjectItemCaseSensitive(res, "pages"), "remote"), "rows");
    const char *want[] = { "homeButton", "settingsButton", "inputButton", "remoteGuide", "remoteAdvanced" };
    CHECK(cJSON_GetArraySize(rows) == 5, "t10 5 rows");
    for (int i = 0; i < 5; i++) CHECK_STR(str_of(cJSON_GetArrayItem(rows, i), "id"), want[i], "t10 row %d", i);
    const cJSON *hb = cJSON_GetArrayItem(rows, 0);
    CHECK_STR(str_of(hb, "kind"), "check", "t10 check");
    CHECK_STR(str_of(hb, "value"), "Home Chooser", "t10 Home Chooser");
    CHECK(cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(hb, "closes")), "t10 closes true");
    cJSON_Delete(res);

    CHECK(!do_act(st, "homeButton", 1).has_err, "t10 act homeButton");
    CHECK(asked_is(e.home_asked, "[{\"chooser\":true}]"), "t10 asks Home Chooser");
    CHECK(not_offered(st, "startupHome", 1), "t10 startupHome reject");
    settings_free(st);
    env_free(&e);
}

static void test_11_startup_independent(void)
{
    MockEnv e; env_init(&e);
    patch_obj(e.home_obj, "{\"defaultHomeAvailable\":true,\"defaultHomeEnabled\":false,\"startupEnabled\":false}");
    Settings *st = make_settings(&e, NULL);
    cJSON *res = get_state(st);
    CHECK(find_row(res, "remote", "defaultHome") == NULL, "t11 no defaultHome");
    cJSON_Delete(res);
    CHECK(!do_act(st, "startupHome", 1).has_err, "t11 startup on");
    CHECK(asked_is(e.home_asked, "[{\"startupEnabled\":true}]"), "t11 true");
    settings_free(st);
    env_free(&e);

    env_init(&e);
    patch_obj(e.home_obj, "{\"mode\":\"system\",\"defaultHomeEnabled\":true,\"startupEnabled\":true}");
    st = make_settings(&e, NULL);
    res = get_state(st);
    CHECK(find_row(res, "remote", "noFlash") == NULL, "t11 no noFlash");
    CHECK_STR(str_of(find_row(res, "remote", "homeButton"), "value"), "Home+", "t11 Home+");
    cJSON_Delete(res);
    CHECK(!do_act(st, "startupHome", -1).has_err, "t11 startup off");
    CHECK(asked_is(e.home_asked, "[{\"startupEnabled\":false}]"), "t11 false");
    settings_free(st);
    env_free(&e);
}

static void test_12_app_tiles_and_tint_row(void)
{
    MockEnv e; env_init(&e);
    Settings *st = make_settings(&e, NULL);
    cJSON *res = get_state(st);
    const cJSON *rows = cJSON_GetObjectItemCaseSensitive(find_id(cJSON_GetObjectItemCaseSensitive(res, "pages"), "tiles"), "rows");
    CHECK(cJSON_GetArraySize(rows) == 4, "t12 4 looks");
    const char *looks[] = { "Default", "Dark", "Clear", "Tinted" };
    for (int i = 0; i < 4; i++) {
        const cJSON *r = cJSON_GetArrayItem(rows, i);
        CHECK_STR(str_of(r, "label"), looks[i], "t12 look %d", i);
        CHECK(i ? cJSON_IsFalse(cJSON_GetObjectItemCaseSensitive(r, "on"))
                : cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(r, "on")), "t12 only the default is on: %d", i);
    }
    cJSON_Delete(res);

    do_act(st, "look-tinted", 1);
    CHECK_STR(str_of(cJSON_GetObjectItemCaseSensitive(e.cfg, "prefs"), "iconLook"), "tinted", "t12 tinted");
    res = get_state(st);
    const cJSON *tint = find_row(res, "tiles", "tint");
    CHECK(tint != NULL, "t12 tint present");
    CHECK_STR(str_of(tint, "kind"), "tint", "t12 kind tint");
    CHECK_STR(str_of(tint, "label"), "Indigo", "t12 default Indigo");
    int on_idx = (int)cJSON_GetNumberValue(cJSON_GetObjectItemCaseSensitive(tint, "on"));
    CHECK_STR(cJSON_GetStringValue(cJSON_GetArrayItem(cJSON_GetObjectItemCaseSensitive(tint, "colours"), on_idx)), "#5e5ce6", "t12 indigo hex");
    cJSON_Delete(res);

    do_act(st, "look-dark", 1);
    res = get_state(st);
    CHECK(find_row(res, "tiles", "tint") == NULL, "t12 tint gone");
    cJSON_Delete(res);
    settings_free(st);
    env_free(&e);
}

static void test_13_tint_bounds_and_wrap(void)
{
    MockEnv e; env_init(&e);
    patch_obj(e.cfg, "{\"prefs\":{\"iconLook\":\"tinted\",\"iconTint\":\"Red\"}}");
    Settings *st = make_settings(&e, NULL);

    do_act(st, "tint", SETTINGS_DIR_PREV);
    CHECK_STR(str_of(cJSON_GetObjectItemCaseSensitive(e.cfg, "prefs"), "iconTint"), "Red", "t13 clamp left");
    do_act(st, "tint", SETTINGS_DIR_NEXT);
    CHECK_STR(str_of(cJSON_GetObjectItemCaseSensitive(e.cfg, "prefs"), "iconTint"), "Orange", "t13 right");
    do_act(st, "tint", SETTINGS_DIR_WRAP);
    cJSON *res = get_state(st);
    CHECK_STR(str_of(find_row(res, "tiles", "tint"), "label"), "Yellow", "t13 next Yellow");
    cJSON_Delete(res);

    cJSON_Delete(e.cfg);
    e.cfg = cJSON_Parse("{\"prefs\":{\"iconLook\":\"tinted\",\"iconTint\":\"Graphite\"}}");
    do_act(st, "tint", SETTINGS_DIR_NEXT);
    CHECK_STR(str_of(cJSON_GetObjectItemCaseSensitive(e.cfg, "prefs"), "iconTint"), "Graphite", "t13 clamp right");
    do_act(st, "tint", SETTINGS_DIR_WRAP);
    CHECK_STR(str_of(cJSON_GetObjectItemCaseSensitive(e.cfg, "prefs"), "iconTint"), "Red", "t13 wrap Red");

    settings_free(st);
    env_free(&e);
}

static void test_14_hidden_apps(void)
{
    MockEnv e; env_init(&e);
    Settings *st = make_settings(&e, NULL);
    cJSON *res = get_state(st);
    CHECK(find_row(res, "general", "hidden") == NULL, "t14 none hidden");
    cJSON_Delete(res);
    settings_free(st);

    patch_obj(e.cfg, "{\"layout\":{\"order\":[],\"hidden\":[\"a\",\"b\"]}}");
    st = make_settings(&e, NULL);
    res = get_state(st);
    const cJSON *h = find_row(res, "general", "hidden");
    CHECK_STR(str_of(h, "value"), "2", "t14 hidden 2");
    CHECK_STR(str_of(h, "kind"), "home", "t14 kind home");
    CHECK_STR(str_of(h, "page"), "general", "t14 page general");
    cJSON_Delete(res);
    settings_free(st);
    env_free(&e);
}

static void test_15_language_row(void)
{
    MockEnv e; env_init(&e);
    /* No language callback */
    Settings *st = make_settings(&e, NULL);
    cJSON *res = get_state(st);
    CHECK(find_row(res, "general", "language") == NULL, "t15 no lang cb");
    CHECK_STR(str_of(find_id(cJSON_GetObjectItemCaseSensitive(res, "pages"), "general"), "about"),
              "Sounds, the clock and hidden apps.", "t15 about without lang");
    cJSON_Delete(res);
    settings_free(st);

    /* English alone */
    e.language_obj = cJSON_Parse("{\"language\":\"en\",\"choice\":\"auto\",\"tv\":\"de-DE\",\"languages\":[{\"tag\":\"en\",\"name\":\"English\",\"status\":\"checked\"}]}");
    st = make_settings(&e, NULL);
    res = get_state(st);
    CHECK(find_row(res, "general", "language") == NULL, "t15 english alone");
    CHECK_STR(str_of(find_id(cJSON_GetObjectItemCaseSensitive(res, "pages"), "general"), "about"),
              "Sounds, the clock and hidden apps.", "t15 about with English alone");
    cJSON_Delete(res);
    settings_free(st);

    /* Auto with de + en */
    cJSON_Delete(e.language_obj);
    e.language_obj = cJSON_Parse("{\"language\":\"en\",\"choice\":\"auto\",\"tv\":\"de-DE\",\"languages\":[{\"tag\":\"de\",\"name\":\"Deutsch\",\"status\":\"draft\"},{\"tag\":\"en\",\"name\":\"English\",\"status\":\"checked\"}]}");
    st = make_settings(&e, NULL);
    res = get_state(st);
    const cJSON *gen = find_id(cJSON_GetObjectItemCaseSensitive(res, "pages"), "general");
    CHECK_STR(str_of(gen, "about"), "Language, sounds, the clock and hidden apps.", "t15 about with lang");
    const cJSON *lr = cJSON_GetArrayItem(cJSON_GetObjectItemCaseSensitive(gen, "rows"), 0);
    CHECK_STR(str_of(lr, "id"), "language", "t15 first row");
    CHECK_STR(str_of(lr, "kind"), "home", "t15 kind");
    CHECK_STR(str_of(lr, "label"), "Language", "t15 label");
    CHECK(cJSON_GetArraySize(lr) == 6, "t15 and nothing else: %d fields", cJSON_GetArraySize(lr));
    CHECK_STR(str_of(lr, "value"), "Automatic", "t15 Automatic");
    CHECK_STR(str_of(lr, "desc"), "Follows the TV’s language. Now: English.", "t15 desc auto");
    CHECK_STR(str_of(lr, "page"), "general", "t15 page general");
    cJSON_Delete(res);
    settings_free(st);

    /* Picked de */
    cJSON_Delete(e.language_obj);
    e.language_obj = cJSON_Parse("{\"language\":\"de\",\"choice\":\"de\",\"tv\":\"fr-FR\",\"languages\":[{\"tag\":\"de\",\"name\":\"Deutsch\",\"status\":\"draft\"},{\"tag\":\"en\",\"name\":\"English\",\"status\":\"checked\"}]}");
    st = make_settings(&e, NULL);
    res = get_state(st);
    lr = find_row(res, "general", "language");
    CHECK_STR(str_of(lr, "value"), "Deutsch", "t15 Deutsch");
    CHECK_STR(str_of(lr, "desc"), "Home+ stays in this language, whatever the TV’s is.", "t15 desc picked");
    cJSON_Delete(res);
    SyncSt bad = do_act(st, "language", 1);
    CHECK(bad.has_err && strstr(bad.err, "not a setting: language"), "t15 reject language act");
    settings_free(st);
    env_free(&e);
}

static void test_16_accounts_detection_and_labels(void)
{
    MockEnv e; env_init(&e);
    Settings *st = make_settings(&e, NULL);
    cJSON *res = get_state(st);
    const cJSON *rows = cJSON_GetObjectItemCaseSensitive(find_id(cJSON_GetObjectItemCaseSensitive(res, "pages"), "accounts"), "rows");
    CHECK(cJSON_GetArraySize(rows) == 2, "t16 default trakt+tmdb");
    CHECK_STR(str_of(cJSON_GetArrayItem(rows, 0), "id"), "trakt", "t16 trakt");
    CHECK_STR(str_of(cJSON_GetArrayItem(rows, 1), "id"), "tmdb", "t16 tmdb");
    cJSON_Delete(res);
    settings_free(st);

    /* Stremio + Moonfin + cdp-30 (Plex) */
    cJSON_Delete(e.apps_arr);
    e.apps_arr = cJSON_Parse("[{\"id\":\"io.strem.tv\",\"title\":\"Stremio\"},{\"id\":\"org.moonfin.webos\",\"title\":\"Moonfin\"},{\"id\":\"cdp-30\",\"title\":\"Plex\"}]");
    st = make_settings(&e, NULL);
    res = get_state(st);
    rows = cJSON_GetObjectItemCaseSensitive(find_id(cJSON_GetObjectItemCaseSensitive(res, "pages"), "accounts"), "rows");
    const char *w1[] = { "stremio", "trakt", "jellyfin", "plex", "tmdb" };
    CHECK(cJSON_GetArraySize(rows) == 5, "t16 5 rows");
    for (int i = 0; i < 5; i++) CHECK_STR(str_of(cJSON_GetArrayItem(rows, i), "id"), w1[i], "t16 id %d", i);
    cJSON_Delete(res);
    settings_free(st);

    /* Signed in without app stays */
    cJSON_Delete(e.apps_arr); e.apps_arr = cJSON_CreateArray();
    patch_obj(e.accounts_obj, "{\"jellyfin\":{\"connected\":true}}");
    st = make_settings(&e, NULL);
    res = get_state(st);
    char ids[128];
    row_ids(res, "accounts", ids, sizeof ids);
    CHECK_STR(ids, "trakt,jellyfin,tmdb", "t16 jellyfin connected");
    cJSON_Delete(res);
    settings_free(st);
    patch_obj(e.accounts_obj, "{\"jellyfin\":{\"connected\":false}}");

    /* Emby by title */
    cJSON_Delete(e.apps_arr);
    e.apps_arr = cJSON_Parse("[{\"id\":\"tv.example\",\"title\":\"Emby Theater\"}]");
    st = make_settings(&e, NULL);
    res = get_state(st);
    row_ids(res, "accounts", ids, sizeof ids);
    CHECK_STR(ids, "trakt,emby,tmdb", "t16 emby by title");
    cJSON_Delete(res);
    settings_free(st);

    /* Native Jelly by id: its name doesn't say Jellyfin */
    cJSON_Delete(e.apps_arr);
    e.apps_arr = cJSON_Parse("[{\"id\":\"com.sostk.nativejelly\",\"title\":\"Native Jelly\"}]");
    st = make_settings(&e, NULL);
    res = get_state(st);
    row_ids(res, "accounts", ids, sizeof ids);
    CHECK_STR(ids, "trakt,jellyfin,tmdb", "t16 native jelly");
    cJSON_Delete(res);
    settings_free(st);

    /* YouTube by exact id, not YouTube Kids */
    cJSON_Delete(e.apps_arr);
    e.apps_arr = cJSON_Parse("[{\"id\":\"com.google.youtube.kids\",\"title\":\"YouTube Kids\"}]");
    st = make_settings(&e, NULL);
    res = get_state(st);
    row_ids(res, "accounts", ids, sizeof ids);
    CHECK_STR(ids, "trakt,tmdb", "t16 yt kids excluded");
    cJSON_Delete(res);
    settings_free(st);

    /* YouTube signed in stays with no app of its own */
    cJSON_Delete(e.apps_arr); e.apps_arr = cJSON_CreateArray();
    patch_obj(e.accounts_obj, "{\"youtube\":{\"connected\":true}}");
    st = make_settings(&e, NULL);
    res = get_state(st);
    row_ids(res, "accounts", ids, sizeof ids);
    CHECK_STR(ids, "trakt,youtube,tmdb", "t16 yt signed in");
    cJSON_Delete(res);
    settings_free(st);
    cJSON_DeleteItemFromObjectCaseSensitive(e.accounts_obj, "youtube");

    cJSON_Delete(e.apps_arr);
    e.apps_arr = cJSON_Parse("[{\"id\":\"youtube.leanback.v4\",\"title\":\"YouTube\"}]");
    st = make_settings(&e, NULL);
    res = get_state(st);
    row_ids(res, "accounts", ids, sizeof ids);
    CHECK_STR(ids, "trakt,youtube,tmdb", "t16 yt with its app");
    cJSON_Delete(res);
    settings_free(st);
    const char *yt_states[][2] = {
        { "{}", "Not Set Up" },
        { "{\"configured\":true}", "Not Connected" },
        { "{\"configured\":true,\"connected\":true}", "Connected" }
    };
    for (int i = 0; i < 3; i++) {
        char buf[128];
        snprintf(buf, sizeof buf, "{\"youtube\":%s}", yt_states[i][0]);
        patch_obj(e.accounts_obj, buf);
        st = make_settings(&e, NULL);
        res = get_state(st);
        CHECK_STR(str_of(find_row(res, "accounts", "youtube"), "value"), yt_states[i][1], "t16 yt %d", i);
        cJSON_Delete(res);
        settings_free(st);
    }

    /* Values & body */
    env_free(&e); env_init(&e);
    cJSON_Delete(e.apps_arr);
    e.apps_arr = cJSON_Parse("[{\"id\":\"io.strem.tv\",\"title\":\"Stremio\"}]");
    patch_obj(e.accounts_obj, "{\"stremio\":{\"connected\":true},\"trakt\":{\"configured\":true,\"connected\":false},\"tmdb\":{\"configured\":true}}");
    st = make_settings(&e, NULL);
    res = get_state(st);
    const cJSON *acc = find_id(cJSON_GetObjectItemCaseSensitive(res, "pages"), "accounts");
    rows = cJSON_GetObjectItemCaseSensitive(acc, "rows");
    CHECK_STR(str_of(cJSON_GetArrayItem(rows, 0), "value"), "Signed In", "t16 stremio signed in");
    CHECK_STR(str_of(cJSON_GetArrayItem(rows, 1), "value"), "Not Connected", "t16 trakt");
    CHECK_STR(str_of(cJSON_GetArrayItem(rows, 2), "value"), "Set Up", "t16 tmdb");
    const cJSON *each = NULL;
    cJSON_ArrayForEach(each, rows) {
        CHECK_STR(str_of(each, "kind"), "home", "t16 kind");
        CHECK_STR(str_of(each, "page"), "accounts", "t16 opens in Home+");
    }
    CHECK(str_of(acc, "body") && str_of(acc, "body")[0], "t16 body");
    cJSON_Delete(res);
    settings_free(st);
    env_free(&e);
}

static int64_t g_fake_clock = 1000000;
static int64_t fake_clock_fn(void) { return g_fake_clock; }

static void test_17_apps_cache_and_lang_invalidation(void)
{
    util_set_clock_fn(fake_clock_fn);
    MockEnv e; env_init(&e);
    Settings *st = make_settings(&e, NULL);

    cJSON *r1 = get_state(st); cJSON_Delete(r1);
    do_act(st, "clock", 1);
    cJSON *r2 = get_state(st); cJSON_Delete(r2);
    CHECK(e.apps_calls == 1, "t17 cached across state/act/state (got %d)", e.apps_calls);

    /* Advance past 60s -> refetches */
    g_fake_clock += 60001;
    cJSON *r3 = get_state(st); cJSON_Delete(r3);
    CHECK(e.apps_calls == 2, "t17 refetched after 60s (got %d)", e.apps_calls);

    /* Change lang_tag() -> refetches immediately even within 60s */
    char ldir[] = "/tmp/homeplus-st-lang-XXXXXX";
    CHECK(mkdtemp(ldir) != NULL, "t17 mkdtemp");
    char lpath[256];
    snprintf(lpath, sizeof lpath, "%s/de.json", ldir);
    const char *de_json = "{\"name\":\"Deutsch\",\"status\":\"draft\",\"tmdb\":\"de-DE\",\"strings\":{\"Clock\":\"Uhr\"}}";
    write_file_atomic(lpath, de_json, strlen(de_json), 0600);
    CHECK(lang_use("de", ldir) == 1, "t17 lang_use de");

    cJSON *r4 = get_state(st);
    CHECK_STR(str_of(find_row(r4, "general", "clock"), "label"), "Uhr", "t17 translated label");
    cJSON_Delete(r4);
    CHECK(e.apps_calls == 3, "t17 refetched on lang_tag change (got %d)", e.apps_calls);

    lang_clear();
    rm_rf(ldir);
    settings_free(st);
    env_free(&e);
    util_set_clock_fn(NULL);
}

static void test_18_tv_settings_apps(void)
{
    MockEnv e; env_init(&e);
    Settings *st = make_settings(&e, NULL);
    cJSON *res = get_state(st);
    const cJSON *r = cJSON_GetArrayItem(cJSON_GetObjectItemCaseSensitive(
        find_id(cJSON_GetObjectItemCaseSensitive(res, "pages"), "tv"), "rows"), 0);
    CHECK_STR(str_of(r, "kind"), "app", "t18 kind");
    CHECK_STR(str_of(r, "app"), "com.palm.app.settings", "t18 app");
    CHECK_STR(str_of(r, "label"), "All Settings", "t18 label");
    cJSON_Delete(res);
    settings_free(st);
    env_free(&e);
}

static void test_19_about_page(void)
{
    MockEnv e; env_init(&e);
    Settings *st = make_settings(&e, "1.2.3");
    cJSON *res = get_state(st);
    const cJSON *ab = find_id(cJSON_GetObjectItemCaseSensitive(res, "pages"), "about");
    CHECK_STR(str_of(ab, "body"),
              "Home+ 1.2.3, set up with Homebrew Channel\nMIT licence · github.com/pbalazaar/home-plus",
              "t19 body");
    const cJSON *rows = cJSON_GetObjectItemCaseSensitive(ab, "rows");
    CHECK(cJSON_GetArraySize(rows) == 4, "t19 4 rows");
    const char *wids[] = { "github", "report", "acknowledgements", "remove" };
    for (int i = 0; i < 4; i++) {
        const cJSON *r = cJSON_GetArrayItem(rows, i);
        CHECK_STR(str_of(r, "id"), wids[i], "t19 id %d", i);
        CHECK_STR(str_of(r, "kind"), "home", "t19 kind %d", i);
        CHECK_STR(str_of(r, "page"), "about", "t19 page %d", i);
        CHECK(cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(r, "destructive")) == (i == 3), "t19 destr %d", i);
    }
    cJSON_Delete(res);
    settings_free(st);
    env_free(&e);
}

static void test_20_only_offered_can_be_changed(void)
{
    MockEnv e; env_init(&e);
    Settings *st = make_settings(&e, NULL);
    CHECK(not_offered(st, "nothing", 1), "t20 nothing");
    CHECK(not_offered(st, "remove", 1), "t20 remove: what opens Home+ changes nothing here");
    CHECK(not_offered(st, "tv-com.palm.app.settings", 1), "t20 tv app");
    settings_free(st);
    env_free(&e);
}

static void test_21_updates_rows_in_about(void)
{
    MockEnv e; env_init(&e);
    e.has_updates = 1;
    e.updates_auto = 0;
    Settings *st = make_settings(&e, "0.26.0");

    cJSON *res = get_state(st);
    CHECK_STR(str_of(find_row(res, "about", "checkUpdates"), "page"), "updates", "t21 checkUpdates page");
    CHECK_STR(str_of(find_row(res, "about", "checkUpdates"), "value"), "Home+ 0.26.0", "t21 version");
    CHECK_STR(str_of(find_row(res, "about", "automaticUpdates"), "value"), "Off", "t21 auto Off");
    cJSON_Delete(res);

    CHECK(!do_act(st, "automaticUpdates", 1).has_err, "t21 act auto");
    CHECK(asked_is(e.updates_asked, "[{\"action\":\"automatic\",\"enabled\":true}]"), "t21 one act, to turn it on");

    res = get_state(st);
    CHECK_STR(str_of(find_row(res, "about", "automaticUpdates"), "value"), "On", "t21 auto On");
    cJSON_Delete(res);

    settings_free(st);
    env_free(&e);
}

/* The ids of the Display page's rows, joined: what's on it, in order. */
static void display_ids(MockEnv *e, char *out, size_t size)
{
    Settings *st = make_settings(e, NULL);
    cJSON *res = get_state(st);
    const cJSON *r = NULL;
    out[0] = '\0';
    cJSON_ArrayForEach(r, cJSON_GetObjectItemCaseSensitive(
                              find_id(cJSON_GetObjectItemCaseSensitive(res, "pages"), "display"), "rows")) {
        size_t n = strlen(out);
        snprintf(out + n, size - n, "%s%s", n ? "," : "", str_of(r, "id"));
    }
    cJSON_Delete(res);
    settings_free(st);
}

#define USUAL "dimAfter,offAfter,pixelShift,calmColours,topShelf,topShelfDetails,wallpaper"
#define LAST  ",inputsRow"

static void test_22_wallpaper_and_apps_without_artwork(void)
{
    MockEnv e; env_init(&e);
    char ids[256];
    display_ids(&e, ids, sizeof ids);
    CHECK_STR(ids, USUAL LAST, "t22 none");
    e.wallpaper = 1;
    display_ids(&e, ids, sizeof ids);
    CHECK_STR(ids, USUAL LAST, "t22 no TMDB key: nothing would be trending");
    e.wallpaper = 0;
    patch_obj(e.accounts_obj, "{\"tmdb\":{\"configured\":true}}");
    display_ids(&e, ids, sizeof ids);
    CHECK_STR(ids, USUAL LAST, "t22 no picture: nothing to choose between");
    patch_obj(e.cfg, "{\"prefs\":{\"appsWithoutArtwork\":\"trending\"}}");
    display_ids(&e, ids, sizeof ids);
    CHECK_STR(ids, USUAL LAST, "t22 nor once it's removed");

    Settings *st = make_settings(&e, NULL);
    cJSON *res = get_state(st);
    const cJSON *wall = find_row(res, "display", "wallpaper");
    CHECK_STR(str_of(wall, "kind"), "home", "t22 kind");
    CHECK_STR(str_of(wall, "value"), "Off", "t22 Off");
    CHECK_STR(str_of(wall, "page"), "display", "t22 its QR code needs Home+'s own screen");
    cJSON_Delete(res);
    CHECK(do_act(st, "appsWithoutArtwork", 1).has_err, "t22 a row that isn't there can't be changed");
    settings_free(st);
    env_free(&e);

    env_init(&e);
    e.wallpaper = 1;
    patch_obj(e.accounts_obj, "{\"tmdb\":{\"configured\":true}}");
    display_ids(&e, ids, sizeof ids);
    CHECK_STR(ids, USUAL ",appsWithoutArtwork" LAST, "t22 both");
    st = make_settings(&e, NULL);
    res = get_state(st);
    CHECK_STR(str_of(find_row(res, "display", "wallpaper"), "value"), "On", "t22 On");
    CHECK_STR(str_of(find_row(res, "display", "appsWithoutArtwork"), "value"), "Wallpaper", "t22 the picture, until Settings says otherwise");
    cJSON_Delete(res);

    SyncSt ok = do_act(st, "appsWithoutArtwork", 1);
    CHECK(!ok.has_err, "t22 step");
    CHECK_STR(str_of(cJSON_GetObjectItemCaseSensitive(e.cfg, "prefs"), "appsWithoutArtwork"), "trending", "t22 trending");
    res = get_state(st);
    CHECK_STR(str_of(find_row(res, "display", "appsWithoutArtwork"), "value"), "Trending Now", "t22 Trending Now");
    cJSON_Delete(res);
    do_act(st, "appsWithoutArtwork", SETTINGS_DIR_PREV);
    CHECK_STR(str_of(cJSON_GetObjectItemCaseSensitive(e.cfg, "prefs"), "appsWithoutArtwork"), "wallpaper",
              "t22 two choices: either way is the other one");

    SyncSt bad = do_act(st, "wallpaper", 1);
    CHECK(bad.has_err && strstr(bad.err, "not a setting: wallpaper"), "t22 the picture isn't changed from over another app");
    settings_free(st);
    env_free(&e);

    /* A service without the wallpaper has none. */
    env_init(&e);
    e.wallpaper = -1;
    patch_obj(e.accounts_obj, "{\"tmdb\":{\"configured\":true}}");
    display_ids(&e, ids, sizeof ids);
    CHECK_STR(ids, USUAL LAST, "t22 no callback");
    env_free(&e);
}

/* How often an album's picture changes: a row only while there's an album */
static void test_22a_new_picture(void)
{
    MockEnv e; env_init(&e);
    char ids[256];
    e.wallpaper = 1;
    e.album = 1;
    patch_obj(e.accounts_obj, "{\"tmdb\":{\"configured\":true}}");
    display_ids(&e, ids, sizeof ids);
    CHECK_STR(ids, USUAL ",wallpaperEvery,appsWithoutArtwork" LAST, "t22a under the wallpaper");
    Settings *st = make_settings(&e, NULL);
    static const struct { int dir, minutes; const char *value; } steps[] = {
        { SETTINGS_DIR_NEXT, 15, "Every 15 Minutes" }, { SETTINGS_DIR_NEXT, 60, "Every Hour" }, { SETTINGS_DIR_NEXT, 1440, "Every Day" },
        { SETTINGS_DIR_PREV, 60, "Every Hour" }, { SETTINGS_DIR_PREV, 15, "Every 15 Minutes" }, { SETTINGS_DIR_PREV, 1440, "Every Day" }
    };
    cJSON *res = get_state(st);
    const cJSON *row = find_row(res, "display", "wallpaperEvery");
    CHECK_STR(str_of(row, "value"), "Every Day", "t22a every day, to start with");
    CHECK_STR(str_of(row, "kind"), "step", "t22a changed in place");
    cJSON_Delete(res);
    for (size_t i = 0; i < sizeof steps / sizeof steps[0]; i++) {
        CHECK(!do_act(st, "wallpaperEvery", steps[i].dir).has_err, "t22a step");
        const cJSON *m = cJSON_GetObjectItemCaseSensitive(cJSON_GetObjectItemCaseSensitive(e.cfg, "prefs"), "wallpaperMinutes");
        CHECK(cJSON_IsNumber(m) && m->valueint == steps[i].minutes, "t22a its minutes");
        res = get_state(st);
        CHECK_STR(str_of(find_row(res, "display", "wallpaperEvery"), "value"), steps[i].value, "t22a its words");
        cJSON_Delete(res);
    }
    e.album = 0;
    display_ids(&e, ids, sizeof ids);
    CHECK_STR(ids, USUAL ",appsWithoutArtwork" LAST, "t22a a picture from a phone doesn't change");
    CHECK(do_act(st, "wallpaperEvery", SETTINGS_DIR_NEXT).has_err, "t22a nor can the row that isn't there");
    settings_free(st);
    env_free(&e);
}

/* The inputs' row above the apps: off until it's asked for, whatever else is in its place in config.json */
static void test_22b_inputs_row(void)
{
    MockEnv e; env_init(&e);
    Settings *st = make_settings(&e, NULL);
    cJSON *res = get_state(st);
    const cJSON *row = find_row(res, "display", "inputsRow");
    CHECK_STR(str_of(row, "kind"), "step", "t22b kind");
    CHECK_STR(str_of(row, "label"), "Inputs", "t22b label");
    CHECK_STR(str_of(row, "value"), "Off", "t22b off until it's asked for");
    CHECK_STR(str_of(row, "desc"), "No inputs row or extra input tiles.", "t22b Off description");
    cJSON_Delete(res);

    CHECK(!do_act(st, "inputsRow", 1).has_err, "t22b on");
    CHECK(cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(cJSON_GetObjectItemCaseSensitive(e.cfg, "prefs"), "inputsRow")),
          "t22b true is what turns it on");
    res = get_state(st);
    CHECK_STR(str_of(find_row(res, "display", "inputsRow"), "value"), "Row", "t22b Row");
    cJSON_Delete(res);
    const char *modes[] = { "Tiles", "Both", "Off", "Row" };
    const char *descs[] = { "Put Live TV and HDMI inputs in the app grid.",
                            "Show the inputs row and add input tiles to the grid.",
                            "No inputs row or extra input tiles.",
                            "Show Live TV and connected inputs above your apps." };
    for (int i = 0; i < 4; i++) {
        CHECK(!do_act(st, "inputsRow", 1).has_err, "step inputs");
        res = get_state(st);
        row = find_row(res, "display", "inputsRow");
        CHECK_STR(str_of(row, "value"), modes[i], "inputs mode");
        CHECK_STR(str_of(row, "desc"), descs[i], "inputs mode description");
        cJSON_Delete(res);
    }
    CHECK(!do_act(st, "inputsRow", SETTINGS_DIR_PREV).has_err, "t22b off");
    CHECK(cJSON_IsFalse(cJSON_GetObjectItemCaseSensitive(cJSON_GetObjectItemCaseSensitive(e.cfg, "prefs"), "inputsRow")),
          "t22b left from Row returns to Off");

    patch_obj(e.cfg, "{\"prefs\":{\"inputsRow\":1}}");
    res = get_state(st);
    CHECK_STR(str_of(find_row(res, "display", "inputsRow"), "value"), "Off", "t22b only true is on, as in the launcher");
    cJSON_Delete(res);
    settings_free(st);
    env_free(&e);
}

static char log_path[256];

/* What's been logged since the log was so long. */
static char *logged_since(long *size)
{
    size_t n = 0;
    char *all = read_file_all(log_path, 1 << 20, &n);
    char *rest = strdup(all && (long)n > *size ? all + *size : "");
    *size = (long)n;
    free(all);
    return rest;
}

static void test_23_why_a_change_failed(void)
{
    MockEnv e; env_init(&e);
    e.has_updates = 1;
    Settings *st = make_settings(&e, NULL);

    char dir[] = "/tmp/homeplus-st-why-XXXXXX";
    CHECK(mkdtemp(dir) != NULL, "t23 mkdtemp");
    char path[256];
    snprintf(path, sizeof path, "%s/zz.json", dir);
    const char *json = "{\"name\":\"Z\",\"strings\":{\"Home Chooser didn't open: %s\":\"Kein Chooser: %s\"}}";
    write_file_atomic(path, json, strlen(json), 0600);
    CHECK(lang_use("zz", dir) == 1, "t23 lang_use zz");

    long size = 0;
    free(logged_since(&size));
    e.set_home_fails = 1;
    SyncSt why = do_act(st, "startupHome", 1);
    CHECK(why.has_err && why.got == e.gave, "t23 handed on as it was given");
    CHECK_STR(why.err, "Home Chooser didn't open: no answer", "t23 the log's English");
    CHECK_STR(why.shown, "Kein Chooser: no answer", "t23 the screen's language");
    lang_clear();

    e.set_home_fails = 0;
    e.updates_fail = 1;
    why = do_act(st, "automaticUpdates", 1);
    CHECK(why.has_err && why.got == e.gave, "t23 updates");
    CHECK_STR(why.err, "No release list: no answer", "t23 updates' why");

    e.set_prefs_fails = 1;
    why = do_act(st, "dimAfter", 1);
    CHECK(why.has_err, "t23 not saved");
    CHECK_STR(why.err, "No writable config directory", "t23 why not saved");
    CHECK(cJSON_GetObjectItemCaseSensitive(e.cfg, "prefs") == NULL, "t23 nothing saved");
    char *log = logged_since(&size);
    CHECK(!strstr(log, "settings:"), "t23 a change that failed isn't logged as made");
    free(log);
    e.set_prefs_fails = 0;
    do_act(st, "dimAfter", 1);
    log = logged_since(&size);
    CHECK(strstr(log, "settings: dimAfter") != NULL, "t23 one that's made is");
    free(log);

    /* What the TV couldn't say about Home, whole, however long */
    char longer[400];
    memset(longer, 'x', sizeof longer - 1);
    longer[sizeof longer - 1] = '\0';
    e.home_fails = longer;
    why = do_act(st, "dimAfter", 1);
    CHECK(why.has_err, "t23 act without Home");
    CHECK_STR(why.err, longer, "t23 act's why");
    SyncSt s = { 0 };
    settings_state(st, on_st, &s);
    CHECK(s.done && s.has_err && !s.res, "t23 state without Home");
    CHECK_STR(s.err, longer, "t23 state's why");

    settings_free(st);
    env_free(&e);
    rm_rf(dir);
}

/* A language with every text Home+ has, each between ‹ and ›, so a word without them was never looked up. The
 * texts are the language files' keys: whole, where the C's literals come in pieces. */
static int every_text(const char *dir)
{
    char *de = read_file_all("../native/assets/locales/de.json", 1 << 20, NULL);
    if (!de) de = read_file_all("native/assets/locales/de.json", 1 << 20, NULL);
    cJSON *german = de ? cJSON_Parse(de) : NULL;
    cJSON *strings = cJSON_CreateObject(), *file = cJSON_CreateObject();
    const cJSON *s;
    cJSON_ArrayForEach(s, cJSON_GetObjectItemCaseSensitive(german, "strings")) {
        char *marked = lang_fmt_dup("‹%s›", s->string);
        if (marked) cJSON_AddStringToObject(strings, s->string, marked);
        free(marked);
    }
    int n = cJSON_GetArraySize(strings);
    cJSON_AddStringToObject(file, "name", "Every text");
    cJSON_AddStringToObject(file, "status", "draft");
    cJSON_AddItemToObject(file, "strings", strings);
    char *json = cJSON_PrintUnformatted(file);
    char path[256];
    snprintf(path, sizeof path, "%s/qps.json", dir);
    if (!json || write_file_atomic(path, json, strlen(json), 0600) != 0) n = 0;
    free(json);
    free(de);
    cJSON_Delete(file);
    cJSON_Delete(german);
    return n;
}

/* Every word of an answer that a screen shows: how many, how many between ‹ and ›, and those never looked up
 * (what's another's name, and what the stand-in TV calls its own things, aside). */
static void words_of(const cJSON *o, int *said, int *marked, StrBuf *out)
{
    static const char *const shown[] = { "title", "name", "value", "group", "label", "about", "body", "desc",
                                         "summary", "message" };
    static const char *const own[] = { "", "Home+", "HDMI ARC", "Stremio", "Trakt", "TMDB", "Jellyfin", "Plex",
                                       "Emby", "YouTube" };
    const cJSON *v;
    cJSON_ArrayForEach(v, o) {
        if (!cJSON_IsString(v)) {
            words_of(v, said, marked, out);
            continue;
        }
        int word = 0, elsewhere = 0;
        for (size_t i = 0; i < sizeof shown / sizeof *shown; i++) word |= v->string && !strcmp(v->string, shown[i]);
        if (!word) continue;
        const char *t = v->valuestring;
        for (size_t i = 0; i < sizeof own / sizeof *own; i++) elsewhere |= !strcmp(t, own[i]);
        elsewhere |= !strncmp(t, "tv:", 3) || (!strncmp(t, "Home+ ", 6) && t[6] >= '0' && t[6] <= '9') ||
                     (*t && !t[strspn(t, "0123456789")]);
        size_t n = strlen(t), mark = strlen("‹");
        int ours = n >= 2 * mark && !strncmp(t, "‹", mark) && !strcmp(t + n - mark, "›");
        (*said)++;
        *marked += ours;
        if (!ours && !elsewhere) sb_printf(out, "[%s=%s] ", v->string, t);
    }
}

/* what's sent to be shown is in the language in use, and in English again after */
static void test_24_in_a_language(void)
{
    MockEnv e; env_init(&e);
    e.has_updates = 1;
    e.wallpaper = 1;
    e.album = 1;
    cJSON_Delete(e.tv_arr);
    e.tv_arr = cJSON_Parse("[{\"id\":\"com.palm.app.settings\",\"label\":\"tv:All Settings\"}]");
    cJSON_Delete(e.apps_arr);
    e.apps_arr = cJSON_Parse("[{\"id\":\"io.strem.tv\",\"title\":\"tv:Stremio\"}]");
    cJSON_AddItemToObject(e.cfg, "prefs", cJSON_Parse("{\"iconLook\":\"tinted\"}"));
    Settings *st = make_settings(&e, NULL);
    char dir[] = "/tmp/homeplus-st-words-XXXXXX";
    CHECK(mkdtemp(dir) != NULL, "t24 mkdtemp");

    SyncSt english = { 0 };
    settings_state(st, on_st, &english);
    char *was = cJSON_PrintUnformatted(english.res);
    int said = 0, marked = 0, other_said = 0;
    StrBuf left;
    sb_init(&left);
    words_of(english.res, &said, &marked, &left);
    CHECK(marked == 0, "t24 English has none of the marks");
    sb_clear(&left);

    CHECK(every_text(dir) > 250, "t24 every text of Home+'s");
    CHECK(lang_use("qps", dir) == 1, "t24 language");
    SyncSt other = { 0 };
    settings_state(st, on_st, &other);
    words_of(other.res, &other_said, &marked, &left);
    CHECK(left.len == 0, "t24 never looked up: %s", left.data ? left.data : "");
    CHECK(other_said == said && marked > 100, "t24 %d words as in English's %d, %d of them Home+'s", other_said, said, marked);

    lang_clear();
    SyncSt again = { 0 };
    settings_state(st, on_st, &again);
    char *back = cJSON_PrintUnformatted(again.res);
    CHECK_STR(back, was, "t24 English again, to the byte");
    free(back);
    free(was);
    sb_free(&left);
    cJSON_Delete(english.res);
    cJSON_Delete(other.res);
    cJSON_Delete(again.res);
    settings_free(st);
    env_free(&e);
    rm_rf(dir);
}

int main(void)
{
    char logdir[] = "/tmp/homeplus-settings-test-XXXXXX";
    if (mkdtemp(logdir)) {
        snprintf(log_path, sizeof log_path, "%s/test.log", logdir);
        log_init(log_path);
    }
    lang_clear();

    test_01_page_order_and_conditional();
    test_02_rows_have_id_kind_label_no_set();
    test_03_time_steps_both_ways_and_wraps();
    test_04_default_times();
    test_05_defaults_on_and_toggles();
    test_06_accessibility_sections_and_presets();
    test_07_top_shelf_details();
    test_08_remote_and_startup();
    test_09_unavailable_keys_open_advanced();
    test_10_home_chooser_mode();
    test_11_startup_independent();
    test_12_app_tiles_and_tint_row();
    test_13_tint_bounds_and_wrap();
    test_14_hidden_apps();
    test_15_language_row();
    test_16_accounts_detection_and_labels();
    test_17_apps_cache_and_lang_invalidation();
    test_18_tv_settings_apps();
    test_19_about_page();
    test_20_only_offered_can_be_changed();
    test_21_updates_rows_in_about();
    test_22_wallpaper_and_apps_without_artwork();
    test_22a_new_picture();
    test_22b_inputs_row();
    test_23_why_a_change_failed();
    test_24_in_a_language();

    rm_rf(logdir);
    if (failures) {
        printf("settings_test: %d failure(s)\n", failures);
        return 1;
    }
    printf("settings_test: ok (23 cases)\n");
    return 0;
}

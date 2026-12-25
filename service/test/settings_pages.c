/* Prints Settings' pages as the panel over other apps gets them, for the checks that need them without a service
 * running: test/qml-sizes.test.js (their words are the launcher's) and tools/qml-check (it draws them).
 *   settings-pages '{"prefs": {...}, "home": {...}, "apps": [...], "tvApps": [...], "accounts": {...}, "language": {...},
 *                    "wallpaper": true, "wallpaperAlbum": true}'
 * What isn't given is the least a TV would say. */
#include "cJSON.h"
#include "settings.h"

#include <stdio.h>
#include <stdlib.h>

/* A copy of what was given under name, else of what the TV says otherwise */
static cJSON *given(void *ctx, const char *name, const char *otherwise)
{
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(ctx, name);
    return v ? cJSON_Duplicate(v, 1) : cJSON_Parse(otherwise);
}

static cJSON *read_config(void *ctx)
{
    cJSON *cfg = cJSON_CreateObject();
    cJSON_AddItemToObject(cfg, "prefs", given(ctx, "prefs", "{}"));
    cJSON_AddItemToObject(cfg, "layout", given(ctx, "layout", "{}"));
    return cfg;
}

static cJSON *accounts(void *ctx) { return given(ctx, "accounts", "{}"); }
static cJSON *language(void *ctx) { return given(ctx, "language", "null"); }
static int elevated(void *ctx) { return 1; }
static int wallpaper(void *ctx) { return cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(ctx, "wallpaper")); }
static int wallpaper_album(void *ctx) { return cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(ctx, "wallpaperAlbum")); }
static LangProblem *set_prefs(const cJSON *patch, void *ctx) { return NULL; }
static void set_home(const cJSON *body, void *ctx, SettingsDoneCb cb, void *cb_ctx) { cb(NULL, cb_ctx); }

static void home(void *ctx, SettingsJsonCb cb, void *cb_ctx)
{
    cb(given(ctx, "home", "{\"mode\":\"off\"}"), NULL, cb_ctx);
}

static void apps(void *ctx, SettingsJsonCb cb, void *cb_ctx) { cb(given(ctx, "apps", "[]"), NULL, cb_ctx); }
static void tv_apps(void *ctx, SettingsJsonCb cb, void *cb_ctx) { cb(given(ctx, "tvApps", "[]"), NULL, cb_ctx); }

static void print_state(cJSON *state, const char *err, void *ctx)
{
    char *text = err ? NULL : cJSON_PrintUnformatted(state);
    if (text) puts(text);
    else fprintf(stderr, "settings-pages: %s\n", err ? err : "out of memory");
    *(int *)ctx = text ? 0 : 1;
    free(text);
    cJSON_Delete(state);
}

int main(int argc, char **argv)
{
    cJSON *tv = cJSON_Parse(argc > 1 ? argv[1] : "{}");
    if (!cJSON_IsObject(tv)) {
        fprintf(stderr, "settings-pages: not a JSON object\n");
        return 2;
    }
    int status = 1;
    Settings *st = settings_new(&(SettingsOpts){
        .ctx = tv, .read_config = read_config, .set_prefs = set_prefs, .accounts = accounts, .elevated = elevated,
        .language = language, .wallpaper = wallpaper, .wallpaper_album = wallpaper_album, .home = home, .set_home = set_home, .apps = apps, .tv_apps = tv_apps, .version = "1.0.0"
    });
    if (st) settings_state(st, print_state, &status);
    settings_free(st);
    cJSON_Delete(tv);
    return status;
}

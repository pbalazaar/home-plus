/* Home+ native service: Settings over other apps: the launcher's Settings pages as data, for the
 * Control Center, and what changes a row. The TV's apps are asked for at most once a minute, or again when the
 * language changes. */
#ifndef HOMEPLUS_SVC_SETTINGS_H
#define HOMEPLUS_SVC_SETTINGS_H

#include "cJSON.h"
#include "lang.h"

typedef struct Settings Settings;

/* Direction passed to settings_act(): -1 (Left), 1 (Right/OK), 2 ("next": wrap tint). */
enum {
    SETTINGS_DIR_PREV = -1,
    SETTINGS_DIR_NEXT = 1,
    SETTINGS_DIR_WRAP = 2
};

/* Callback receiving a newly allocated cJSON object/array (callee takes ownership
 * and deletes it after processing). err == NULL on success. */
typedef void (*SettingsJsonCb)(cJSON *result, const char *err, void *ctx);
/* err == NULL on success, else why not: borrowed, as the one who calls this frees it. A LangProblem, as the log has it
 * in English and the screen in its own language, a value in it either way. */
typedef void (*SettingsDoneCb)(const LangProblem *err, void *ctx);

typedef struct {
    void *ctx;
    /* Sync providers (returned cJSON* is owned by Settings and freed via cJSON_Delete). */
    cJSON *(*read_config)(void *ctx);
    LangProblem *(*set_prefs)(const cJSON *patch, void *ctx); /* NULL: saved; else why not (Settings frees it) */
    cJSON *(*accounts)(void *ctx);
    int (*elevated)(void *ctx);
    cJSON *(*language)(void *ctx);      /* optional; NULL -> English only */
    cJSON *(*updates_state)(void *ctx); /* optional; NULL -> no Updates rows */
    int (*wallpaper)(void *ctx);        /* whether there's a picture behind apps; optional, NULL -> none */
    int (*wallpaper_album)(void *ctx);  /* whether it comes from an Immich album; optional, NULL -> it doesn't */

    /* Async providers (must invoke cb on the event-loop thread; may be synchronous). */
    void (*home)(void *ctx, SettingsJsonCb cb, void *cb_ctx);
    void (*set_home)(const cJSON *body, void *ctx, SettingsDoneCb cb, void *cb_ctx);
    void (*apps)(void *ctx, SettingsJsonCb cb, void *cb_ctx);
    void (*tv_apps)(void *ctx, SettingsJsonCb cb, void *cb_ctx);
    void (*updates_act)(const cJSON *body, void *ctx, SettingsDoneCb cb, void *cb_ctx);

    const char *version;                /* NULL -> HOMEPLUS_VERSION */
} SettingsOpts;

Settings *settings_new(const SettingsOpts *opts);
void settings_free(Settings *st);

/* Parses JSON `dir` field (-1 -> PREV, "next" -> WRAP, anything else -> NEXT). */
int settings_parse_dir(const cJSON *dir_val);

/* Builds { returnValue: true, pages: [...], prefs: {...} }. Caller owns result. */
void settings_state(Settings *st, SettingsJsonCb cb, void *ctx);

/* Mutates a single setting row by id and direction (PREV / NEXT / WRAP).
 * Calls cb(NULL, ctx) on success, or with why not: "not a setting: <id>", or what stopped it. */
void settings_act(Settings *st, const char *row_id, int dir, SettingsDoneCb cb, void *ctx);

#endif /* HOMEPLUS_SVC_SETTINGS_H */

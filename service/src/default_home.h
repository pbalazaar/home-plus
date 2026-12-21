/* Home+ native service: opt-in System Default Home (service/default-home.js parity). */
#ifndef HOMEPLUS_SVC_DEFAULT_HOME_H
#define HOMEPLUS_SVC_DEFAULT_HOME_H

#include "cJSON.h"
#include "lang.h"
#include "loop.h"

typedef struct DefaultHome DefaultHome;

typedef void (*DefaultHomeCb)(int ok, const LangProblem *err, void *ctx);
typedef void (*DefaultHomeStatusCb)(cJSON *status_obj, void *ctx);
typedef void (*DefaultHomeBoolCb)(int val, void *ctx);
typedef void (*DefaultHomeStartupCb)(int ok, int launched, const LangProblem *err, void *ctx);

/* Async hook signature for suspend/resume/start_guard. Invoke done(ok, err_str, dctx). */
typedef void (*DefaultHomeHookDone)(int ok, const char *err, void *dctx);
typedef void (*DefaultHomeHookFn)(DefaultHomeHookDone done, void *dctx, void *ctx);

typedef struct {
    Loop *loop;
    const char *app_dir;
    const char *init_dir;
    const char *state_dir;   /* NULL -> HOMEPLUS_DEFAULT_HOME_DIR or /var/lib/webosbrew/homeplus-default-home */
    const char *runtime_dir; /* NULL -> HOMEPLUS_RUNTIME_DIR or /tmp */
    int timeout_ms;          /* 0 -> default 4000 */
    int startup_timeout_ms;  /* 0 -> default 20000 */

    /* Optional callbacks / test seams (NULL -> production defaults) */
    void (*power_fn)(int *on, int *generation, void *ctx);
    DefaultHomeHookFn suspend_fn;
    DefaultHomeHookFn resume_fn;
    DefaultHomeHookFn start_guard_fn; /* test seam to bypass real daemon spawn */
    cJSON *(*read_config_fn)(void *ctx);
    int (*write_config_fn)(const cJSON *cfg, void *ctx);
    const char *(*config_path_fn)(void *ctx);
    int (*is_root_fn)(void *ctx);
    void *ctx;
} DefaultHomeOpts;

DefaultHome *default_home_new(const DefaultHomeOpts *opts);
void default_home_free(DefaultHome *dh);

/* Queries (30s cached) compatibility and current enabled/startup flags.
 * Callback receives a newly allocated cJSON object (caller deletes). */
void default_home_status(DefaultHome *dh, DefaultHomeStatusCb cb, void *ctx);

/* Enables (preflight + 30s guarded live trial) or disables (restores snapshot) System Default Home. */
void default_home_set_enabled(DefaultHome *dh, int enabled, DefaultHomeCb cb, void *ctx);

/* Checks whether the TV woke from a user power-on (remoteKey/localKey/lastPowerOn). */
void default_home_power_on_home(DefaultHome *dh, DefaultHomeBoolCb cb, void *ctx);

/* Boot script "startup" handler: opens Home+ once per boot if TV is idle/blank. */
void default_home_startup(DefaultHome *dh, DefaultHomeStartupCb cb, void *ctx);

/* Remove Home+: restores original Home and removes recovery state directory. */
void default_home_remove(DefaultHome *dh, DefaultHomeCb cb, void *ctx);

/* Startup recovery: finishes interrupted trial or ensures detached guard is running. */
void default_home_recover(DefaultHome *dh, DefaultHomeCb cb, void *ctx);

int default_home_is_busy(const DefaultHome *dh);

#endif /* HOMEPLUS_SVC_DEFAULT_HOME_H */

/* Home+'s service: Home+ as the TV's own default Home app, opt-in (service/default-home.js was the old one). A change
 * is tried first, within 30 s, while a guard outside the package (default_home_guard.h) is ready to undo it.
 * Each request calls back once, some before the function returns; the LangProblem a callback gets is only lent. */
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

/* What suspend, resume and start_guard call when they're done, once: done(ok, err, dctx), which takes err over. */
typedef void (*DefaultHomeHookDone)(int ok, LangProblem *err, void *dctx);
typedef void (*DefaultHomeHookFn)(DefaultHomeHookDone done, void *dctx, void *ctx);

typedef struct {
    Loop *loop;
    const char *app_dir;
    const char *init_dir;
    const char *state_dir;   /* NULL -> HOMEPLUS_DEFAULT_HOME_DIR or /var/lib/webosbrew/homeplus-default-home */
    const char *runtime_dir; /* NULL -> HOMEPLUS_RUNTIME_DIR or /tmp */
    int timeout_ms;          /* 0 -> default 4000 */
    int startup_timeout_ms;  /* 0 -> default 20000 */

    /* All may be NULL */
    void (*power_fn)(int *on, int *generation, void *ctx); /* is the TV on, and how often that has changed */
    DefaultHomeHookFn suspend_fn;     /* Home+'s own takeover of the Home button stops */
    DefaultHomeHookFn resume_fn;      /* and is again what config.json says */
    DefaultHomeHookFn start_guard_fn; /* tests: in place of a real guard */
    cJSON *(*read_config_fn)(void *ctx);
    int (*write_config_fn)(const cJSON *cfg, void *ctx);
    const char *(*config_path_fn)(void *ctx);
    int (*is_root_fn)(void *ctx);
    void *ctx;
} DefaultHomeOpts;

DefaultHome *default_home_new(const DefaultHomeOpts *opts);
/* Whoever still waits is called first, with a failure. What suspend_fn, resume_fn or start_guard_fn still do must have
 * ended before. The guard goes on: it's not this process's to stop. */
void default_home_free(DefaultHome *dh);

/* defaultHomeEnabled, defaultHomeAvailable (asked of the TV at most every 30 s), defaultHomeReason and startupEnabled:
 * a new object, the callback's to delete. */
void default_home_status(DefaultHome *dh, DefaultHomeStatusCb cb, void *ctx);

/* On: checks the TV, then tries it. Off: gives the TV the Home app it had. */
void default_home_set_enabled(DefaultHome *dh, int enabled, DefaultHomeCb cb, void *ctx);

/* 1 if Home+ should open now: startup and Default Home are on, and somebody turned the TV on (its remote or its own
 * button, or its power came back; not an app or an input that woke it). */
void default_home_power_on_home(DefaultHome *dh, DefaultHomeBoolCb cb, void *ctx);

/* The boot script's "startup": opens Home+, once a start-up of the TV, unless an app is open already. */
void default_home_startup(DefaultHome *dh, DefaultHomeStartupCb cb, void *ctx);

/* Remove Home+: gives the TV the Home app it had and deletes what was kept for that. */
void default_home_remove(DefaultHome *dh, DefaultHomeCb cb, void *ctx);

/* At the service's start: undoes a change that never finished, or sees to it that a confirmed one has its guard. */
void default_home_recover(DefaultHome *dh, DefaultHomeCb cb, void *ctx);

int default_home_is_busy(const DefaultHome *dh);

#endif /* HOMEPLUS_SVC_DEFAULT_HOME_H */

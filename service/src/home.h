/* Home+'s service: the Home button. LG's home screen replaced as it comes up ("watch") or before it does (No Flash: its
 * start page redirected, or the key filter), a minute's trial of either, Home+ back when an app quits and as the TV wakes;
 * the Settings and Input keys; the boot script; and Remove Home+, which undoes all of it.
 *
 * All of it is the loop's thread's. Each request calls back once, maybe before the function returns; a LangProblem a
 * callback gets is only lent, unless it says otherwise. */
#ifndef HOMEPLUS_SVC_HOME_H
#define HOMEPLUS_SVC_HOME_H

#include <stddef.h>

#include "boot_history.h"
#include "cJSON.h"
#include "default_home.h"
#include "home_chooser.h"
#include "keyfilter.h"
#include "lang.h"
#include "loop.h"
#include "luna_bus.h"
#include "reload_guard.h"
#include "work.h"

#define HOME_NATIVE_ID      "com.github.pbalazaar.homeplus"
#define HOME_OLD_ID         "com.github.pmiraka.homeplus"
#define HOME_LG_ID          "com.webos.app.home"
#define HOME_LG_NEW_ID      "com.webos.app.fullhome" /* webOS 4.5 and 5 have this one too, the "New Home", and come with it */
#define HOME_KEY_HOME       "773"
#define HOME_KEY_SETTINGS   "139"
#define HOME_KEY_INPUT      "241"
#define HOME_INPUT_PICKER   "com.webos.app.quickinputpicker"
#define HOME_QUICK_SETTINGS "com.webos.app.quicksettings"

typedef struct Home Home;

typedef struct {
    int available;
    int on;
} HomeKeyState;

typedef void (*HomeDoneCb)(int ok, const LangProblem *err, void *ctx);
typedef void (*HomeJsonCb)(int ok, cJSON *json, const LangProblem *err, void *ctx);
typedef void (*HomePiccapDone)(int available, void *dctx);

typedef struct {
    Loop *loop;
    WorkPool *work; /* mount, umount and ls-control run there; NULL: here, and they block */
    int port;       /* 0 -> HOMEPLUS_PORT or 47823 */
    const char *version;          /* NULL -> HOMEPLUS_VERSION */
    const char *app_dir;          /* NULL -> HOMEPLUS_APP_DIR or the launcher's folder beside the service's */
    const char *service_dir;      /* NULL -> HOMEPLUS_SERVICE_DIR or exe_dir(): where homeplus-key is */
    const char *initd_dir;        /* NULL -> HOMEPLUS_INITD_DIR or /var/lib/webosbrew/init.d */
    const char *inputhook_binds;  /* NULL -> HOMEPLUS_INPUTHOOK_BINDS or /home/root/.config/lginputhook/keybinds.json */
    const char *inputhook_service; /* NULL -> HOMEPLUS_INPUTHOOK_SERVICE or its service's folder beside Home+'s */
    const char *inputhook_mark;   /* NULL -> HOMEPLUS_INPUTHOOK_MARK or /tmp/inputhook: there while it's loaded */
    const char *inputhook_tries;  /* NULL -> HOMEPLUS_INPUTHOOK_TRIES or /tmp/homeplus-inputhook-tries */
    const char *elevation_dir;    /* NULL -> HOMEPLUS_ELEVATION_DIR or /var/luna-service2-dev */
    const char *mounts_file;      /* NULL -> HOMEPLUS_MOUNTS_FILE or /proc/mounts */
    const char *mountinfo_file;   /* NULL -> HOMEPLUS_MOUNTINFO_FILE or /proc/self/mountinfo */
    const char *mount_bin;        /* NULL -> HOMEPLUS_MOUNT_BIN or "mount" */
    const char *umount_bin;       /* NULL -> HOMEPLUS_UMOUNT_BIN or "umount" */
    const char *ls_control_bin;   /* NULL -> HOMEPLUS_LS_CONTROL_BIN or "ls-control" */
    const char *default_home_dir; /* NULL -> as default_home.h says, */
    const char *runtime_dir;      /* and this */
    const char *boot_script_mark; /* NULL -> HOMEPLUS_BOOT_SCRIPT_MARK */
    const char *boot_id_file;     /* NULL -> HOMEPLUS_BOOT_ID_FILE */
    const char *uptime_file;      /* NULL -> HOMEPLUS_UPTIME_FILE */
    const char *release_file;     /* NULL -> HOMEPLUS_STARFISH_RELEASE or /etc/starfish-release */
    const char *home_chooser_dir; /* NULL -> as home_chooser.h says */

    int home_chooser_check_ms; /* 0 -> HOMEPLUS_HOME_CHOOSER_CHECK_MS or 60000 */
    int binds_retry_ms;        /* 0 -> HOMEPLUS_BINDS_RETRY_MS or 60000 */
    int trial_ms;              /* 0 -> HOMEPLUS_HOME_TRIAL_MS or 60000 */
    int uninstall_delay_ms;    /* 0 -> HOMEPLUS_UNINSTALL_DELAY_MS or 800; less -> none */
    int uninstall_wait_ms;     /* 0 -> HOMEPLUS_UNINSTALL_WAIT_MS or 15000 */
    int uninstall_poll_ms;     /* 0 -> HOMEPLUS_UNINSTALL_POLL_MS or 250 */
    int start_ms;              /* 0 -> 120000: how long the TV is starting for, after home_startup() */
    int coming_ms;             /* 0 -> 10000: an app that webOS opens is in front by then, or isn't coming */
    int skip_startup_timers;   /* tests: nothing by itself 0, 1.5 and 2 s after home_start() */

    /* What the rest of the service does with what's seen here; all may be NULL */
    void (*on_emit)(const char *event, void *ctx);
    void (*on_foreground_changed)(const char *app_id, void *ctx); /* another app came to the front */
    void (*on_app_life)(const char *app_id, const char *event, void *ctx);
    void (*on_life_subscribed)(void *ctx); /* each time: what happened while it wasn't is to be caught up */
    void (*on_stop_overlay)(void *ctx);    /* Remove Home+ */
    void (*probe_piccap)(HomePiccapDone done, void *dctx, void *ctx);

    /* In place of config.json's own functions and is_root() (util.h), where they're not NULL */
    int (*is_root_fn)(void *ctx);
    cJSON *(*read_config_fn)(void *ctx);
    int (*write_config_fn)(const cJSON *cfg, void *ctx);
    const char *(*config_dir_fn)(void *ctx);
    const char *(*config_path_fn)(void *ctx);
    void *ctx;
} HomeOpts;

Home *home_new(const HomeOpts *opts);
void home_start(Home *h);
/* Whoever still waits is called first, with a failure (a panel's launch with no answer). A probe_piccap under way must have
 * ended before; and not from one of its own callbacks. */
void home_free(Home *h);

/* The luna methods "startup" (the boot script's) and "setHomeOverride", for root alone */
void home_register_luna(Home *h);

const char *home_mode(const Home *h, const cJSON *cfg); /* what the Home button does, by config.json: good for as long as cfg */
int home_onboarded(const cJSON *cfg);
int home_boot_script_exists(const Home *h);
const char *home_key_token(Home *h);
const char *home_last_foreground(const Home *h); /* the app in front, "" for none: good until another is */
int home_on_screen(const Home *h);               /* Home+ is what the TV shows: in front, and the TV isn't in standby */
int home_is_uninstalling(const Home *h);
void home_clear_wake(Home *h); /* the owner has done something: the TV isn't just waking any more */
HomeKeyState home_key_state(Home *h, const char *key);
HomeKeyState home_settings_key_state(Home *h);
int home_install_boot_script(Home *h);

/* Home+ itself, for the Home button; then LG's own panels. cb's answer is NULL when the bus couldn't be asked. */
void home_open(Home *h, LunaCallCb cb, void *ctx);
int home_lg_panels_are_apps(Home *h); /* (webOS 26: and no Control Center over other apps) */
void home_quick_settings(Home *h, LunaCallCb cb, void *ctx);
void home_input_picker(Home *h, LunaCallCb cb, void *ctx);
void home_reload_guard_asked(Home *h, const char *app_id);

HomeChooser *home_get_chooser(Home *h);

/* GET and POST /api/home, the luna methods, and Remove Home+. A cJSON a callback gets is its to delete. */
void home_state(Home *h, HomeJsonCb cb, void *ctx);
void home_set(Home *h, const cJSON *body, HomeDoneCb cb, void *ctx);
void home_set_override(Home *h, const cJSON *payload, HomeJsonCb cb, void *ctx);
void home_startup(Home *h, HomeJsonCb cb, void *ctx);
void home_uninstall(Home *h, HomeJsonCb cb, void *ctx);

/* The TV made to do what config.json says; cb takes err over */
void home_apply_mode(Home *h, DefaultHomeHookDone cb, void *ctx);

/* What webOS says, as the subscriptions of home_start() hear it */
void home_on_foreground(Home *h, const char *app_id);
void home_on_no_foreground(Home *h);
void home_on_app_life_event(Home *h, const char *app_id, const char *event);
void home_on_power_state(Home *h, const char *state, int processing);

int home_unoctal(const char *src, char *dst, size_t cap); /* "\040" and the like, as the mount tables write a space; dst may be src */
char *home_redirect_page(const char *target);             /* the page that opens target; the caller frees it */
int home_upgrade_binds(Home *h);                          /* how many of LG Input Hook's binds were made Home+'s own */

#endif /* HOMEPLUS_SVC_HOME_H */

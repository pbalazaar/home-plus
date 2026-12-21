/* Home+ native service: Home button takeover, No Flash redirect, keybinds,
 * 60s Home trial, standby wake, quit-return, boot script & uninstall teardown
 * (service/service.js Home subsystem parity). */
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
    WorkPool *work; /* optional: runs blocking mount/umount/ls-control off the Loop thread */
    int port;       /* 0 -> HOMEPLUS_PORT or 47823 */
    const char *version;          /* NULL -> HOMEPLUS_VERSION */
    const char *app_dir;          /* NULL -> HOMEPLUS_APP_DIR or default */
    const char *service_dir;      /* NULL -> HOMEPLUS_SERVICE_DIR or exe_dir() */
    const char *initd_dir;        /* NULL -> HOMEPLUS_INITD_DIR or /var/lib/webosbrew/init.d */
    const char *inputhook_binds;  /* NULL -> HOMEPLUS_INPUTHOOK_BINDS or /home/root/.config/lginputhook/keybinds.json */
    const char *elevation_dir;    /* NULL -> HOMEPLUS_ELEVATION_DIR or /var/luna-service2-dev */
    const char *mounts_file;      /* NULL -> HOMEPLUS_MOUNTS_FILE or /proc/mounts */
    const char *mountinfo_file;   /* NULL -> HOMEPLUS_MOUNTINFO_FILE or /proc/self/mountinfo */
    const char *mount_bin;        /* NULL -> HOMEPLUS_MOUNT_BIN or "mount" */
    const char *umount_bin;       /* NULL -> HOMEPLUS_UMOUNT_BIN or "umount" */
    const char *ls_control_bin;   /* NULL -> HOMEPLUS_LS_CONTROL_BIN or "ls-control" */
    const char *default_home_dir; /* NULL -> HOMEPLUS_DEFAULT_HOME_DIR or default */
    const char *runtime_dir;      /* NULL -> HOMEPLUS_RUNTIME_DIR or /tmp */
    const char *boot_id_file;     /* NULL -> HOMEPLUS_BOOT_ID_FILE */
    const char *uptime_file;      /* NULL -> HOMEPLUS_UPTIME_FILE */
    const char *release_file;     /* NULL -> HOMEPLUS_STARFISH_RELEASE or /etc/starfish-release */

    int home_chooser_check_ms; /* 0 -> HOMEPLUS_HOME_CHOOSER_CHECK_MS or 60000 */
    int binds_retry_ms;        /* 0 -> HOMEPLUS_BINDS_RETRY_MS or 60000 */
    int trial_ms;              /* 0 -> HOMEPLUS_HOME_TRIAL_MS or 60000 */
    int uninstall_delay_ms;    /* 0 -> HOMEPLUS_UNINSTALL_DELAY_MS or 800; <0 -> 0ms */
    int uninstall_wait_ms;     /* 0 -> HOMEPLUS_UNINSTALL_WAIT_MS or 15000 */
    int uninstall_poll_ms;     /* 0 -> HOMEPLUS_UNINSTALL_POLL_MS or 250 */
    int skip_startup_timers;   /* nonzero for deterministic unit tests */

    /* Integration hooks for main.c / overlay / events / recents / stremio-server */
    void (*on_emit)(const char *event, void *ctx);
    void (*on_foreground_changed)(const char *app_id, void *ctx);
    void (*on_app_life)(const char *app_id, const char *event, void *ctx);
    void (*on_life_subscribed)(void *ctx);
    void (*on_stop_overlay)(void *ctx);
    void (*probe_piccap)(HomePiccapDone done, void *dctx, void *ctx);

    /* Optional config/root seams (NULL -> util.h production defaults) */
    int (*is_root_fn)(void *ctx);
    cJSON *(*read_config_fn)(void *ctx);
    int (*write_config_fn)(const cJSON *cfg, void *ctx);
    const char *(*config_dir_fn)(void *ctx);
    const char *(*config_path_fn)(void *ctx);
    void *ctx;
} HomeOpts;

Home *home_new(const HomeOpts *opts);
void home_start(Home *h);
void home_stop(Home *h);
void home_free(Home *h);

/* Registers trusted Luna methods "startup" and "setHomeOverride" on luna_bus. */
void home_register_luna(Home *h);

/* Synchronous queries & helpers */
const char *home_mode(const Home *h, const cJSON *cfg);
int home_onboarded(const cJSON *cfg);
int home_boot_script_exists(const Home *h);
const char *home_key_token(Home *h);
const char *home_last_foreground(const Home *h);
int home_is_uninstalling(const Home *h);
void home_clear_wake(Home *h);
HomeKeyState home_key_state(const Home *h, const char *key);
HomeKeyState home_settings_key_state(const Home *h);
int home_install_boot_script(Home *h);
int home_drop_elevation(const Home *h, const char *const *ids, int nids);

/* System UI helpers (marks reload_guard before launching) */
void home_quick_settings(Home *h, LunaCallCb cb, void *ctx);
void home_input_picker(Home *h, LunaCallCb cb, void *ctx);
void home_reload_guard_asked(Home *h, const char *app_id);

/* Sub-module accessors */
HomeChooser *home_get_chooser(Home *h);
KeyFilter *home_get_keyfilter(Home *h);
ReloadGuard *home_get_reload_guard(Home *h);
DefaultHome *home_get_default_home(Home *h);

/* Async operations (HTTP /api/home, /api/uninstall, Luna startup & setHomeOverride) */
void home_state(Home *h, HomeJsonCb cb, void *ctx);
void home_set(Home *h, const cJSON *body, HomeDoneCb cb, void *ctx);
void home_set_override(Home *h, const cJSON *payload, HomeJsonCb cb, void *ctx);
void home_startup(Home *h, HomeJsonCb cb, void *ctx);
void home_uninstall(Home *h, HomeJsonCb cb, void *ctx);
void home_apply_mode(Home *h, HomeDoneCb cb, void *ctx);

/* Event feeders (called by internal subscriptions, also exposed for unit tests) */
void home_on_foreground(Home *h, const char *app_id);
void home_on_no_foreground(Home *h);
void home_on_app_life_event(Home *h, const char *app_id, const char *event);
void home_on_power_state(Home *h, const char *state, int processing);

/* Pure / testable utilities */
int home_unoctal(const char *src, char *dst, size_t cap);
char *home_redirect_page(const char *target);
int home_upgrade_binds(Home *h);

#endif /* HOMEPLUS_SVC_HOME_H */

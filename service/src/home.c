/* Home+ native service: Home button takeover, No Flash, keybinds, trials, wake, uninstall.
 * See home.h and service/service.js. */
#include "home.h"
#include "util.h"

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#ifdef __linux__
#include <sys/inotify.h>
#elif defined(__APPLE__)
#include <sys/event.h>
#endif

#define APPMGR "luna://com.webos.applicationManager"
#define SYSUI  "luna://com.webos.service.systemUIManager"
#define QUIT_GRACE_MS 50

typedef struct {
    char id[160];
    int64_t at;
} AppStamp;

typedef struct ApplyReq {
    HomeDoneCb cb;
    void *ctx;
    struct ApplyReq *next;
} ApplyReq;

typedef struct LeftWaiter {
    void (*cb)(void *ctx);
    void *ctx;
    struct LeftWaiter *next;
} LeftWaiter;

typedef struct LgEntryWaiter {
    void (*cb)(int ok, const char *main_path, const char *err, void *ctx);
    void *ctx;
    struct LgEntryWaiter *next;
} LgEntryWaiter;

struct Home {
    Loop *loop;
    WorkPool *work;
    int port;
    char version[64];
    char app_dir[1024];
    char service_dir[1024];
    char initd_dir[1024];
    char initd_link[1080];
    char boot_log[1080];
    char boots_log[1080];
    char inputhook_binds[1024];
    char inputhook_dir[1024];
    char home_script[1080];
    char settings_script[1080];
    char input_script[1080];
    char settings_key_script[1080];
    char input_key_script[1080];
    char elevation_dir[1024];
    char mounts_file[1024];
    char mountinfo_file[1024];
    char mount_bin[1024];
    char umount_bin[1024];
    char ls_control_bin[1024];
    char default_home_dir[1024];
    char runtime_dir[1024];

    int binds_retry_ms;
    int trial_ms;
    int uninstall_delay_ms;
    int uninstall_wait_ms;
    int uninstall_poll_ms;
    int skip_startup_timers;

    void (*on_emit)(const char *event, void *ctx);
    void (*on_foreground_changed)(const char *app_id, void *ctx);
    void (*on_app_life)(const char *app_id, const char *event, void *ctx);
    void (*on_life_subscribed)(void *ctx);
    void (*on_stop_overlay)(void *ctx);
    void (*probe_piccap)(HomePiccapDone done, void *dctx, void *ctx);

    int (*is_root_fn)(void *ctx);
    cJSON *(*read_config_fn)(void *ctx);
    int (*write_config_fn)(const cJSON *cfg, void *ctx);
    const char *(*config_dir_fn)(void *ctx);
    const char *(*config_path_fn)(void *ctx);
    void *ctx;

    /* Owned sub-modules */
    BootHistory *boot_history;
    ReloadGuard *reload_guard;
    KeyFilter *keyfilter;
    HomeChooser *chooser;
    DefaultHome *default_home;

    /* Key token (persistent 48-hex) */
    char key_token[64];

    /* Foreground / takeover / quit-return / standby-wake state */
    char last_foreground[160];
    int uninstalling;
    int64_t last_takeover;
    int takeover_landed;

    AppStamp coming[64];
    int ncoming;
    AppStamp quit[64];
    int nquit;
    char emptied_app[160];
    int64_t emptied_at;
    LoopTimerId quit_timer;

    int tv_on;
    char power_state[64];
    int power_generation;
    int64_t wake_until;
    int home_before_standby;
    int wake_from_home;
    LoopTimerId wake_timer;
    LoopTimerId wake_init_timer;
    LoopTimerId wake_end_timer;
    char wake_timer_app[160];
    int wake_generation;
    int wake_pending;
    int wake_direct;
    char wake_input[160];

    /* No Flash redirect state */
    int lg_home_checked;
    int lg_home_ok;
    int lg_home_probing;
    char lg_home_main[1080];
    char lg_home_err[256];
    LgEntryWaiter *lg_waiters;

    char redirect_target[1080];
    int left_unmount_running;
    LeftWaiter *left_waiters;

    /* Serialized applyHomeMode queue */
    int apply_running;
    ApplyReq *apply_head;
    ApplyReq *apply_tail;

    /* Home button 60s trial state */
    int trial_active;
    char trial_id[64];
    char trial_mode[32];
    int trial_welcome;
    int64_t trial_until; /* monotonic_ms deadline */
    LoopTimerId trial_timer;
    LoopTimerId trial_retry_timer;
    int changing_home;

    /* Keybinds watcher state */
    char binds_bad[256];
    int binds_watch_fd;
#ifdef __APPLE__
    int binds_dir_fd;
    int binds_file_fd;
#endif
    LoopTimerId binds_debounce_timer;
    LoopTimerId binds_retry_timer;

    /* Startup & subscription timers / handles */
    LoopTimerId home_mode_timer;
    LoopTimerId boot_script_timer;
    LoopTimerId recover_timer;
    LoopTimerId uninstall_timer;
    LoopTimerId uninstall_poll_timer;
    void *uninstall_poll_op;
    LunaSubId sub_life;
    LunaSubId sub_power;
    LunaSubId sub_fg;
    LoopTimerId retry_life_timer;
    LoopTimerId retry_power_timer;
    LoopTimerId retry_fg_timer;
};

static const char *const OUR_IDS[] = {
    HOME_NATIVE_ID,
    HOME_OLD_ID,
    "com.atvlauncher.native",
    "com.atvlauncher.app"
};

/* ------------------------------------------------------------------ Config / path helpers */

static int h_is_root(const Home *h)
{
    return h->is_root_fn ? h->is_root_fn(h->ctx) : is_root();
}

static cJSON *h_read_cfg(const Home *h)
{
    cJSON *c = h->read_config_fn ? h->read_config_fn(h->ctx) : config_read();
    return c ? c : cJSON_CreateObject();
}

static int h_write_cfg(const Home *h, const cJSON *cfg)
{
    return h->write_config_fn ? h->write_config_fn(cfg, h->ctx) : config_write(cfg);
}

static const char *h_cfg_dir(const Home *h)
{
    return h->config_dir_fn ? h->config_dir_fn(h->ctx) : config_dir_path();
}

static const char *h_cfg_path(const Home *h)
{
    return h->config_path_fn ? h->config_path_fn(h->ctx) : config_file_path();
}

static int cfg_bool_true(const cJSON *cfg, const char *key)
{
    return cfg && cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(cfg, key));
}

static int cfg_bool_false(const cJSON *cfg, const char *key)
{
    return cfg && cJSON_IsFalse(cJSON_GetObjectItemCaseSensitive(cfg, key));
}

static const char *home_target_for(const cJSON *cfg)
{
    const char *t = cfg ? cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(cfg, "homeTarget")) : NULL;
    return (t && *t) ? t : HOME_NATIVE_ID;
}

static int is_home_app(const cJSON *cfg, const char *app_id)
{
    if (!app_id || !*app_id) return 0;
    const cJSON *arr = cfg ? cJSON_GetObjectItemCaseSensitive(cfg, "homeApps") : NULL;
    if (cJSON_IsArray(arr) && cJSON_GetArraySize(arr) > 0) {
        int n = cJSON_GetArraySize(arr);
        for (int i = 0; i < n; i++) {
            const char *s = cJSON_GetStringValue(cJSON_GetArrayItem(arr, i));
            if (s && strcmp(s, app_id) == 0) return 1;
        }
        return 0;
    }
    return strcmp(app_id, HOME_LG_ID) == 0;
}

static int is_hdmi_app(const char *id)
{
    if (!id || strncmp(id, "com.webos.app.hdmi", 18) != 0) return 0;
    if (!isdigit((unsigned char)id[18])) return 0;
    for (const char *p = id + 18; *p; p++) {
        if (!isdigit((unsigned char)*p)) return 0;
    }
    return 1;
}

static int is_wake_idle(const char *id)
{
    if (!id || !*id) return 1;
    if (strcmp(id, HOME_LG_ID) == 0 || strcmp(id, "com.webos.app.livetv") == 0) return 1;
    return is_hdmi_app(id);
}

static int is_standby_state(const char *st)
{
    if (!st) return 0;
    return strcmp(st, "Active Standby") == 0 ||
           strcmp(st, "Suspend") == 0 ||
           strcmp(st, "Power Off") == 0;
}

static int dir_exists(const char *path)
{
    struct stat st;
    return path && stat(path, &st) == 0 && S_ISDIR(st.st_mode);
}

static void parent_dir(const char *path, char *out, size_t cap)
{
    snprintf(out, cap, "%s", path ? path : "");
    size_t len = strlen(out);
    while (len > 1 && out[len - 1] == '/') out[--len] = '\0';
    char *slash = strrchr(out, '/');
    if (!slash) {
        snprintf(out, cap, ".");
    } else if (slash == out) {
        out[1] = '\0';
    } else {
        *slash = '\0';
    }
}

static void trim_ws_inplace(char *s)
{
    if (!s) return;
    char *start = s;
    while (*start && isspace((unsigned char)*start)) start++;
    if (start != s) memmove(s, start, strlen(start) + 1);
    size_t len = strlen(s);
    while (len > 0 && isspace((unsigned char)s[len - 1])) s[--len] = '\0';
}

/* ------------------------------------------------------------------ Pure utilities */

int home_unoctal(const char *src, char *dst, size_t cap)
{
    if (!src || !dst || cap == 0) return -1;
    size_t j = 0;
    for (size_t i = 0; src[i] != '\0'; ) {
        if (j + 1 >= cap) { dst[j] = '\0'; return -1; }
        if (src[i] == '\\' &&
            src[i + 1] >= '0' && src[i + 1] <= '7' &&
            src[i + 2] >= '0' && src[i + 2] <= '7' &&
            src[i + 3] >= '0' && src[i + 3] <= '7') {
            int val = (src[i + 1] - '0') * 64 + (src[i + 2] - '0') * 8 + (src[i + 3] - '0');
            dst[j++] = (char)(unsigned char)val;
            i += 4;
        } else {
            dst[j++] = src[i++];
        }
    }
    dst[j] = '\0';
    return 0;
}

char *home_redirect_page(const char *target)
{
    cJSON *arr = cJSON_CreateArray();
    cJSON_AddItemToArray(arr, cJSON_CreateString(target ? target : HOME_NATIVE_ID));
    char *raw_ids = cJSON_PrintUnformatted(arr);
    cJSON_Delete(arr);
    if (!raw_ids) return NULL;

    StrBuf ids;
    sb_init(&ids);
    for (const char *p = raw_ids; *p; p++) {
        if (*p == '<') sb_puts(&ids, "\\u003c");
        else sb_putc(&ids, *p);
    }
    free(raw_ids);

    StrBuf page;
    sb_init(&page);
    sb_printf(&page,
        "<!doctype html><html><head><meta charset=\"utf-8\">\n"
        "<style>html,body{margin:0;width:100%%;height:100%%;background:#000}</style></head><body><script>\n"
        "// Home+ no-flash page: LG's home app now just opens Home+ (see the Home+ service).\n"
        "var ids = %s, bridges = [];\n"
        "function open(i) {\n"
        "  if (i >= ids.length) return;\n"
        "  var b = new PalmServiceBridge();\n"
        "  bridges.push(b);\n"
        "  b.onservicecallback = function (m) {\n"
        "    try { if (JSON.parse(m).returnValue === false) open(i + 1); } catch (e) { open(i + 1); }\n"
        "  };\n"
        "  b.call('luna://com.webos.applicationManager/launch', JSON.stringify({ id: ids[i] }));\n"
        "}\n"
        "open(0);\n"
        "document.addEventListener('webOSRelaunch', function () { open(0); });\n"
        "document.addEventListener('visibilitychange', function () { if (!document.hidden) open(0); });\n"
        "</script></body></html>",
        ids.data ? ids.data : "[]");
    sb_free(&ids);
    return sb_take(&page);
}

/* ------------------------------------------------------------------ Key token */

static int is_valid_key_token(const char *s)
{
    if (!s || strlen(s) != 48) return 0;
    for (int i = 0; i < 48; i++) {
        char c = s[i];
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) return 0;
    }
    return 1;
}

const char *home_key_token(Home *h)
{
    if (!h) return "";
    if (h->key_token[0]) return h->key_token;
    const char *cdir = h_cfg_dir(h);
    char file[1120] = "";
    if (cdir && *cdir) {
        snprintf(file, sizeof file, "%s/key-token", cdir);
        char *kept = read_file_all(file, 256, NULL);
        if (kept) {
            trim_ws_inplace(kept);
            if (is_valid_key_token(kept)) {
                snprintf(h->key_token, sizeof h->key_token, "%s", kept);
                free(kept);
                return h->key_token;
            }
            free(kept);
        }
    }
    char made[49];
    if (random_hex(made, 24) == 0) {
        snprintf(h->key_token, sizeof h->key_token, "%s", made);
        if (file[0] && write_file_atomic(file, h->key_token, strlen(h->key_token), 0600) < 0) {
            log_msg("key filter: its token not kept: %s", strerror(errno));
        }
    }
    return h->key_token;
}

/* ------------------------------------------------------------------ Subprocess helper (async via WorkPool) */

typedef struct {
    char cmd[1024];
    char args[4][1080];
    int nargs;
    int rc;
    int exit_code;
    char *out;
    void (*cb)(int ok, const char *out, void *ctx);
    void *ctx;
} ExecJob;

static void exec_job_run(void *arg)
{
    ExecJob *j = arg;
    char *argv[6];
    argv[0] = j->cmd;
    for (int i = 0; i < j->nargs && i < 4; i++) argv[i + 1] = j->args[i];
    argv[j->nargs + 1] = NULL;
    j->rc = run_exec_capture(j->cmd, argv, 10000, &j->out, &j->exit_code);
}

static void exec_job_done(void *arg)
{
    ExecJob *j = arg;
    int ok = (j->rc == 0 && j->exit_code == 0);
    if (j->out) trim_ws_inplace(j->out);
    char fallback[128];
    const char *msg = (j->out && j->out[0]) ? j->out : fallback;
    if (!j->out || !j->out[0]) snprintf(fallback, sizeof fallback, "exit %d", j->exit_code);
    void (*cb)(int, const char *, void *) = j->cb;
    void *ctx = j->ctx;
    if (cb) cb(ok, msg, ctx);
    free(j->out);
    free(j);
}

static void run_cmd_async(Home *h, const char *cmd, const char *a1, const char *a2, const char *a3,
                          void (*cb)(int ok, const char *out, void *ctx), void *ctx)
{
    ExecJob *j = calloc(1, sizeof *j);
    if (!j) { if (cb) cb(0, "out of memory", ctx); return; }
    snprintf(j->cmd, sizeof j->cmd, "%s", cmd);
    if (a1) { snprintf(j->args[j->nargs++], sizeof j->args[0], "%s", a1); }
    if (a2) { snprintf(j->args[j->nargs++], sizeof j->args[0], "%s", a2); }
    if (a3) { snprintf(j->args[j->nargs++], sizeof j->args[0], "%s", a3); }
    j->cb = cb;
    j->ctx = ctx;

    if (h->work) {
        if (work_submit(h->work, exec_job_run, exec_job_done, j) < 0) {
            exec_job_run(j);
            exec_job_done(j);
        }
    } else {
        exec_job_run(j);
        exec_job_done(j);
    }
}

/* ------------------------------------------------------------------ Keybinds & wrapper scripts */

static cJSON *read_binds(Home *h, int *valid_out)
{
    if (valid_out) *valid_out = 1;
    errno = 0;
    char *raw = read_file_all(h->inputhook_binds, 1024 * 1024, NULL);
    if (!raw) {
        if (errno == ENOENT) return cJSON_CreateObject();
        const char *msg = strerror(errno);
        if (strcmp(h->binds_bad, msg) != 0) {
            log_msg("keybinds.json isn't valid JSON; leaving it alone: %s", msg);
            snprintf(h->binds_bad, sizeof h->binds_bad, "%s", msg);
        }
        if (valid_out) *valid_out = 0;
        return NULL;
    }
    cJSON *binds = cJSON_Parse(raw);
    free(raw);
    if (!cJSON_IsObject(binds)) {
        cJSON_Delete(binds);
        const char *msg = "not an object of binds";
        if (strcmp(h->binds_bad, msg) != 0) {
            log_msg("keybinds.json isn't valid JSON; leaving it alone: %s", msg);
            snprintf(h->binds_bad, sizeof h->binds_bad, "%s", msg);
        }
        if (valid_out) *valid_out = 0;
        return NULL;
    }
    h->binds_bad[0] = '\0';
    return binds;
}

static int write_binds(const Home *h, const cJSON *binds)
{
    mode_t mode = 0644;
    struct stat st;
    if (stat(h->inputhook_binds, &st) == 0) mode = st.st_mode & 0777;
    char *json = cJSON_Print(binds);
    if (!json) return -1;
    int rc = write_file_atomic(h->inputhook_binds, json, strlen(json), mode);
    free(json);
    return rc;
}

static void our_bind_command(const Home *h, const char *key, char *out, size_t cap)
{
    if (strcmp(key, HOME_KEY_HOME) == 0) snprintf(out, cap, "sh %s", h->home_script);
    else if (strcmp(key, HOME_KEY_SETTINGS) == 0) snprintf(out, cap, "sh %s", h->settings_script);
    else if (strcmp(key, HOME_KEY_INPUT) == 0) snprintf(out, cap, "sh %s", h->input_script);
    else out[0] = '\0';
}

static int is_old_bind(const Home *h, const cJSON *b, const char *key)
{
    if (!cJSON_IsObject(b) || !key) return 0;
    const char *act = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(b, "action"));
    if (!act) return 0;
    if (strcmp(key, HOME_KEY_HOME) == 0) {
        if (strcmp(act, "launch") != 0) return 0;
        const char *id = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(b, "id"));
        if (!id) return 0;
        for (size_t i = 0; i < sizeof OUR_IDS / sizeof OUR_IDS[0]; i++) {
            if (strcmp(id, OUR_IDS[i]) == 0) return 1;
        }
        return 0;
    }
    if (strcmp(key, HOME_KEY_SETTINGS) == 0) {
        if (strcmp(act, "exec") != 0) return 0;
        const char *cmd = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(b, "command"));
        char want[1120];
        snprintf(want, sizeof want, "sh %s", h->settings_key_script);
        return cmd && strcmp(cmd, want) == 0;
    }
    return 0;
}

static int is_our_bind(const Home *h, const cJSON *b, const char *key)
{
    if (!cJSON_IsObject(b) || !key) return 0;
    char want_cmd[1120];
    our_bind_command(h, key, want_cmd, sizeof want_cmd);
    if (!want_cmd[0]) return 0;
    const char *act = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(b, "action"));
    const char *cmd = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(b, "command"));
    if (act && strcmp(act, "exec") == 0 && cmd && strcmp(cmd, want_cmd) == 0) return 1;
    return is_old_bind(h, b, key);
}

static cJSON *make_our_bind_obj(const Home *h, const char *key)
{
    char cmd[1120];
    our_bind_command(h, key, cmd, sizeof cmd);
    cJSON *o = cJSON_CreateObject();
    cJSON_AddStringToObject(o, "action", "exec");
    cJSON_AddStringToObject(o, "command", cmd);
    return o;
}

static int write_script_if_changed(const char *path, const char *text)
{
    char *had = read_file_all(path, 65536, NULL);
    int same = had && strcmp(had, text) == 0;
    free(had);
    if (same) return 0;
    return write_file_atomic(path, text, strlen(text), 0755);
}

static int write_key_scripts(const Home *h)
{
    char buf[2048];
    int rc = 0;

    snprintf(buf, sizeof buf,
             "#!/bin/sh\n"
             "# Home+'s Home button, run by LG Input Hook: Home+, or LG's home screen once Home+ is gone.\n"
             "[ -f %s/appinfo.json ] && exec luna-send -n 1 " APPMGR "/launch '{\"id\":\"" HOME_NATIVE_ID "\"}'\n"
             "exec luna-send -n 1 " APPMGR "/launch '{\"id\":\"" HOME_LG_ID "\"}'\n",
             h->app_dir);
    if (write_script_if_changed(h->home_script, buf) < 0) rc = -1;

    snprintf(buf, sizeof buf,
             "#!/bin/sh\n"
             "# Home+'s Settings button, run by LG Input Hook: Home+'s Control Center, or LG's Quick Settings once Home+ is gone.\n"
             "[ -f %s ] && exec sh %s\n"
             "exec luna-send -n 1 " SYSUI "/launch '{\"appId\":\"" HOME_QUICK_SETTINGS "\"}'\n",
             h->settings_key_script, h->settings_key_script);
    if (write_script_if_changed(h->settings_script, buf) < 0) rc = -1;

    snprintf(buf, sizeof buf,
             "#!/bin/sh\n"
             "# Home+'s Input button, run by LG Input Hook: Home+'s inputs, or LG's Input picker once Home+ is gone.\n"
             "[ -f %s ] && exec sh %s\n"
             "exec luna-send -n 1 " SYSUI "/launch '{\"appId\":\"" HOME_INPUT_PICKER "\"}'\n",
             h->input_key_script, h->input_key_script);
    if (write_script_if_changed(h->input_script, buf) < 0) rc = -1;

    return rc;
}

static int hook_home(const Home *h)
{
    cJSON *binds = read_binds((Home *)h, NULL);
    if (!binds) return 0;
    int yes = is_our_bind(h, cJSON_GetObjectItemCaseSensitive(binds, HOME_KEY_HOME), HOME_KEY_HOME);
    cJSON_Delete(binds);
    return yes;
}

static const char *key_pref_name(const char *key)
{
    if (strcmp(key, HOME_KEY_SETTINGS) == 0) return "settingsKey";
    if (strcmp(key, HOME_KEY_INPUT) == 0) return "inputKey";
    return NULL;
}

static const char *filter_key_name(const char *key)
{
    if (strcmp(key, HOME_KEY_SETTINGS) == 0) return "settings";
    if (strcmp(key, HOME_KEY_INPUT) == 0) return "input";
    return NULL;
}

static int key_on(const Home *h, const char *key, const cJSON *cfg)
{
    cJSON *binds = read_binds((Home *)h, NULL);
    int in_binds = binds && is_our_bind(h, cJSON_GetObjectItemCaseSensitive(binds, key), key);
    cJSON_Delete(binds);
    if (in_binds) return 1;
    const char *pref = key_pref_name(key);
    return pref && cfg_bool_true(cfg, pref);
}

static int keyfilter_usable(const Home *h)
{
    return h->keyfilter && keyfilter_available(h->keyfilter) &&
           !(h->chooser && home_chooser_owns_key_filters(h->chooser));
}

HomeKeyState home_key_state(const Home *h, const char *key)
{
    HomeKeyState st = { 0, 0 };
    if (!h || !key) return st;
    int hook = dir_exists(h->inputhook_dir);
    st.available = hook || keyfilter_usable(h);
    cJSON *cfg = h_read_cfg(h);
    int on = key_on(h, key, cfg);
    cJSON_Delete(cfg);
    const char *fk = filter_key_name(key);
    st.on = on && (hook || (fk && h->keyfilter && keyfilter_takes(h->keyfilter, fk)));
    return st;
}

HomeKeyState home_settings_key_state(const Home *h)
{
    return home_key_state(h, HOME_KEY_SETTINGS);
}

static int drop_home_bind(Home *h, char *err, size_t errcap)
{
    int valid = 1;
    cJSON *binds = read_binds(h, &valid);
    if (!binds) {
        snprintf(err, errcap, "%s", tn("LG Input Hook's keybinds.json isn't valid JSON"));
        return -1;
    }
    const cJSON *cur = cJSON_GetObjectItemCaseSensitive(binds, HOME_KEY_HOME);
    if (is_our_bind(h, cur, HOME_KEY_HOME)) {
        cJSON_DeleteItemFromObjectCaseSensitive(binds, HOME_KEY_HOME);
        if (write_binds(h, binds) < 0) {
            snprintf(err, errcap, "cannot write keybinds.json: %s", strerror(errno));
            cJSON_Delete(binds);
            return -1;
        }
    }
    cJSON_Delete(binds);
    return 0;
}

static int drop_inputhook_binds(Home *h, char *err, size_t errcap)
{
    int valid = 1;
    cJSON *binds = read_binds(h, &valid);
    if (!binds) {
        snprintf(err, errcap, "keybinds.json isn't valid JSON: its binds were left alone");
        return -1;
    }
    int n = 0;
    cJSON *child = binds->child;
    while (child) {
        cJSON *next = child->next;
        if (child->string && is_our_bind(h, child, child->string)) {
            cJSON_DeleteItemFromObjectCaseSensitive(binds, child->string);
            n++;
        }
        child = next;
    }
    if (n > 0 && write_binds(h, binds) < 0) {
        snprintf(err, errcap, "cannot write keybinds.json: %s", strerror(errno));
        cJSON_Delete(binds);
        return -1;
    }
    cJSON_Delete(binds);
    return n;
}

int home_upgrade_binds(Home *h)
{
    if (!h) return 0;
    cJSON *binds = read_binds(h, NULL);
    if (!binds) return 0;

    int any_ours = 0;
    for (cJSON *c = binds->child; c; c = c->next) {
        if (c->string && is_our_bind(h, c, c->string)) { any_ours = 1; break; }
    }
    if (any_ours) (void)write_key_scripts(h);

    static const char *const CHECK_KEYS[3] = { HOME_KEY_HOME, HOME_KEY_SETTINGS, HOME_KEY_INPUT };
    int chooser_on = h->chooser && home_chooser_installed(h->chooser);
    int upgraded = 0;
    char upgraded_list[64] = "";
    for (int i = 0; i < 3; i++) {
        const char *k = CHECK_KEYS[i];
        if (strcmp(k, HOME_KEY_HOME) == 0 && chooser_on) continue;
        const cJSON *b = cJSON_GetObjectItemCaseSensitive(binds, k);
        if (b && is_old_bind(h, b, k)) {
            cJSON_DeleteItemFromObjectCaseSensitive(binds, k);
            cJSON_AddItemToObject(binds, k, make_our_bind_obj(h, k));
            if (upgraded > 0) strncat(upgraded_list, ",", sizeof upgraded_list - strlen(upgraded_list) - 1);
            strncat(upgraded_list, k, sizeof upgraded_list - strlen(upgraded_list) - 1);
            upgraded++;
        }
    }
    if (upgraded > 0) {
        if (write_binds(h, binds) == 0) {
            log_msg("LG Input Hook binds now work without Home+: [%s]", upgraded_list);
        }
    }
    cJSON_Delete(binds);
    return upgraded;
}

static int set_key_bind(Home *h, const char *key, int on, cJSON *cfg, char *err, size_t errcap)
{
    int hook = dir_exists(h->inputhook_dir);
    if (!hook && !keyfilter_usable(h)) {
        snprintf(err, errcap, "%s", tn("LG Input Hook isn't installed"));
        return -1;
    }
    if (hook) {
        cJSON *binds = read_binds(h, NULL);
        if (!binds) {
            snprintf(err, errcap, "%s", tn("LG Input Hook's keybinds.json isn't valid JSON"));
            return -1;
        }
        if (on) {
            (void)write_key_scripts(h);
            cJSON_DeleteItemFromObjectCaseSensitive(binds, key);
            cJSON_AddItemToObject(binds, key, make_our_bind_obj(h, key));
        } else if (is_our_bind(h, cJSON_GetObjectItemCaseSensitive(binds, key), key)) {
            cJSON_DeleteItemFromObjectCaseSensitive(binds, key);
        }
        if (write_binds(h, binds) < 0) {
            snprintf(err, errcap, "cannot write keybinds.json: %s", strerror(errno));
            cJSON_Delete(binds);
            return -1;
        }
        cJSON_Delete(binds);
    }
    const char *pref = key_pref_name(key);
    if (pref) {
        cJSON_DeleteItemFromObjectCaseSensitive(cfg, pref);
        cJSON_AddBoolToObject(cfg, pref, on);
    }
    (void)h_write_cfg(h, cfg);
    log_msg("%s %s", strcmp(key, HOME_KEY_INPUT) == 0 ? "input key:" : "settings key:", on ? "Home+" : "LG");
    return 0;
}

/* ------------------------------------------------------------------ Mode / Onboarding */

const char *home_mode(const Home *h, const cJSON *cfg)
{
    if (h && h->chooser && home_chooser_installed(h->chooser)) return "chooser";
    if (h && h->trial_active) return h->trial_mode;
    if (!cfg) return "off";
    if (cfg_bool_false(cfg, "homeOverride") ||
        (!cfg_bool_true(cfg, "homeAsked") && !cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(cfg, "homeMode")))) {
        return "off";
    }
    if (cfg_bool_true(cfg, "defaultHomeEnabled")) return "system";
    const char *hm = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(cfg, "homeMode"));
    return (hm && *hm) ? hm : "watch";
}

int home_onboarded(const cJSON *cfg)
{
    if (!cfg) return 0;
    const cJSON *ob = cJSON_GetObjectItemCaseSensitive(cfg, "onboarded");
    if (cJSON_IsBool(ob)) return cJSON_IsTrue(ob);
    return cfg_bool_true(cfg, "homeAsked");
}

int home_boot_script_exists(const Home *h)
{
    return h && access(h->initd_link, F_OK) == 0;
}

const char *home_last_foreground(const Home *h) { return h ? h->last_foreground : ""; }
int home_is_uninstalling(const Home *h) { return h ? h->uninstalling : 0; }
HomeChooser *home_get_chooser(Home *h) { return h ? h->chooser : NULL; }
KeyFilter *home_get_keyfilter(Home *h) { return h ? h->keyfilter : NULL; }
ReloadGuard *home_get_reload_guard(Home *h) { return h ? h->reload_guard : NULL; }
DefaultHome *home_get_default_home(Home *h) { return h ? h->default_home : NULL; }

/* ------------------------------------------------------------------ LG Home redirect probe */

static void notify_lg_waiters(Home *h)
{
    LgEntryWaiter *list = h->lg_waiters;
    h->lg_waiters = NULL;
    h->lg_home_probing = 0;
    while (list) {
        LgEntryWaiter *next = list->next;
        if (list->cb) list->cb(h->lg_home_ok, h->lg_home_main, h->lg_home_err, list->ctx);
        free(list);
        list = next;
    }
}

static void on_lg_list_apps(const cJSON *r, void *arg)
{
    Home *h = arg;
    char folder[1080];
    snprintf(folder, sizeof folder, "/usr/palm/applications/%s", HOME_LG_ID);
    const cJSON *apps = r ? cJSON_GetObjectItemCaseSensitive(r, "apps") : NULL;
    if (cJSON_IsArray(apps)) {
        int n = cJSON_GetArraySize(apps);
        for (int i = 0; i < n; i++) {
            const cJSON *a = cJSON_GetArrayItem(apps, i);
            const char *id = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(a, "id"));
            if (id && strcmp(id, HOME_LG_ID) == 0) {
                const char *fp = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(a, "folderPath"));
                if (fp && *fp) snprintf(folder, sizeof folder, "%s", fp);
                break;
            }
        }
    }

    char info_path[1120];
    snprintf(info_path, sizeof info_path, "%s/appinfo.json", folder);
    char *raw = read_file_all(info_path, 256 * 1024, NULL);
    cJSON *info = raw ? cJSON_Parse(raw) : NULL;
    free(raw);

    h->lg_home_checked = 1;
    h->lg_home_ok = 0;
    h->lg_home_main[0] = '\0';
    h->lg_home_err[0] = '\0';

    if (!cJSON_IsObject(info)) {
        snprintf(h->lg_home_err, sizeof h->lg_home_err, "no appinfo in %s", folder);
    } else {
        const char *type = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(info, "type"));
        if (type && *type && strcmp(type, "web") != 0) {
            snprintf(h->lg_home_err, sizeof h->lg_home_err, "LG home is a %s app", type);
        } else {
            const char *main_rel = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(info, "main"));
            if (!main_rel || !*main_rel) main_rel = "index.html";
            char main_full[1080];
            if (main_rel[0] == '/') snprintf(main_full, sizeof main_full, "%s", main_rel);
            else snprintf(main_full, sizeof main_full, "%s/%s", folder, main_rel);
            if (access(main_full, F_OK) != 0) {
                snprintf(h->lg_home_err, sizeof h->lg_home_err, "missing %s", main_full);
            } else {
                snprintf(h->lg_home_main, sizeof h->lg_home_main, "%s", main_full);
                h->lg_home_ok = 1;
            }
        }
    }
    cJSON_Delete(info);
    notify_lg_waiters(h);
}

static void lg_home_entry_get(Home *h, int force_fresh,
                              void (*cb)(int ok, const char *main_path, const char *err, void *ctx), void *ctx)
{
    if (!force_fresh && h->lg_home_checked) {
        cb(h->lg_home_ok, h->lg_home_main, h->lg_home_err, ctx);
        return;
    }
    LgEntryWaiter *w = malloc(sizeof *w);
    if (!w) { cb(0, "", "out of memory", ctx); return; }
    w->cb = cb;
    w->ctx = ctx;
    w->next = h->lg_waiters;
    h->lg_waiters = w;
    if (!h->lg_home_probing) {
        h->lg_home_probing = 1;
        luna_call(APPMGR "/listApps", "{}", 0, on_lg_list_apps, h);
    }
}

static int left_redirect_sync(const Home *h, int include_others)
{
    if (!h->lg_home_checked || !h->lg_home_ok) return 0;
    char *table = read_file_all(h->mountinfo_file, 2 * 1024 * 1024, NULL);
    if (!table) return 0;

    char top_root[1080] = "";
    int found = 0;

    char *p = table;
    while (*p) {
        char *nl = strchr(p, '\n');
        if (nl) *nl = '\0';
        /* Split first 5 space-separated fields */
        char *f[5] = { NULL, NULL, NULL, NULL, NULL };
        int nf = 0;
        char *q = p;
        while (*q && nf < 5) {
            f[nf++] = q;
            char *sp = strchr(q, ' ');
            if (!sp) break;
            *sp = '\0';
            q = sp + 1;
        }
        if (nf == 5) {
            char mnt[1080];
            if (home_unoctal(f[4], mnt, sizeof mnt) == 0 && strcmp(mnt, h->lg_home_main) == 0) {
                (void)home_unoctal(f[3], top_root, sizeof top_root);
                found = 1;
            }
        }
        if (!nl) break;
        p = nl + 1;
    }
    free(table);
    if (!found) return 0;
    if (include_others) return 1;
    const char *base = strrchr(top_root, '/');
    base = base ? base + 1 : top_root;
    return strcmp(base, "home-redirect.html") == 0;
}

/* ------------------------------------------------------------------ Mount / Unmount Redirect */

static void on_close_lg_home_noop(const cJSON *r, void *arg) { (void)r; (void)arg; }

static void close_lg_home(void)
{
    cJSON *p = cJSON_CreateObject();
    cJSON_AddStringToObject(p, "id", HOME_LG_ID);
    luna_call_obj(APPMGR "/closeByAppId", p, 0, on_close_lg_home_noop, NULL);
    cJSON_Delete(p);
}

static void finish_left_unmount(Home *h)
{
    h->left_unmount_running = 0;
    LeftWaiter *list = h->left_waiters;
    h->left_waiters = NULL;
    while (list) {
        LeftWaiter *next = list->next;
        if (list->cb) list->cb(list->ctx);
        free(list);
        list = next;
    }
}

static void on_left_umount_done(int ok, const char *out, void *arg)
{
    Home *h = arg;
    if (!ok) {
        log_msg("no-flash: the redirect an earlier run left stays mounted: %s", out);
    } else {
        log_msg("no-flash: unmounted the redirect an earlier run left on %s", h->lg_home_main);
        close_lg_home();
    }
    finish_left_unmount(h);
}

static void on_left_lg_entry(int ok, const char *main_path, const char *err, void *arg)
{
    (void)err;
    Home *h = arg;
    if (!ok || !left_redirect_sync(h, 0)) {
        finish_left_unmount(h);
        return;
    }
    run_cmd_async(h, h->umount_bin, main_path, NULL, NULL, on_left_umount_done, h);
}

static void unmount_left_redirect(Home *h, void (*cb)(void *ctx), void *ctx)
{
    LeftWaiter *w = malloc(sizeof *w);
    if (!w) { if (cb) cb(ctx); return; }
    w->cb = cb;
    w->ctx = ctx;
    w->next = h->left_waiters;
    h->left_waiters = w;
    if (h->left_unmount_running) return;
    h->left_unmount_running = 1;
    lg_home_entry_get(h, 0, on_left_lg_entry, h);
}

typedef struct {
    Home *h;
    char target_main[1080];
    void (*cb)(int ok, void *ctx);
    void *ctx;
} MountOp;

static void on_mount_cmd(int ok, const char *out, void *arg)
{
    MountOp *op = arg;
    Home *h = op->h;
    if (!ok) {
        log_msg("no-flash mount failed: %s", out);
        void (*cb)(int, void *) = op->cb;
        void *ctx = op->ctx;
        free(op);
        if (cb) cb(0, ctx);
        return;
    }
    snprintf(h->redirect_target, sizeof h->redirect_target, "%s", op->target_main);
    close_lg_home();
    log_msg("no-flash mode on: %s", op->target_main);
    void (*cb)(int, void *) = op->cb;
    void *ctx = op->ctx;
    free(op);
    if (cb) cb(1, ctx);
}

static void on_mount_lg_entry(int ok, const char *main_path, const char *err, void *arg)
{
    MountOp *op = arg;
    Home *h = op->h;
    if (!ok) {
        log_msg("no-flash mode unavailable: %s", err);
        void (*cb)(int, void *) = op->cb;
        void *ctx = op->ctx;
        free(op);
        if (cb) cb(0, ctx);
        return;
    }
    const char *cdir = h_cfg_dir(h);
    if (!cdir) {
        void (*cb)(int, void *) = op->cb;
        void *ctx = op->ctx;
        free(op);
        if (cb) cb(0, ctx);
        return;
    }
    char src[1120];
    snprintf(src, sizeof src, "%s/home-redirect.html", cdir);
    cJSON *cfg = h_read_cfg(h);
    char *html = home_redirect_page(home_target_for(cfg));
    cJSON_Delete(cfg);
    if (!html || write_file_atomic(src, html, strlen(html), 0644) < 0) {
        free(html);
        log_msg("no-flash mount failed: cannot write redirect page");
        void (*cb)(int, void *) = op->cb;
        void *ctx = op->ctx;
        free(op);
        if (cb) cb(0, ctx);
        return;
    }
    free(html);

    snprintf(op->target_main, sizeof op->target_main, "%s", main_path);
    char *mounts = read_file_all(h->mounts_file, 1024 * 1024, NULL);
    char needle[1100];
    snprintf(needle, sizeof needle, " %s ", main_path);
    int already = mounts && strstr(mounts, needle) != NULL;
    free(mounts);

    if (already) {
        on_mount_cmd(1, "", op);
    } else {
        run_cmd_async(h, h->mount_bin, "--bind", src, main_path, on_mount_cmd, op);
    }
}

static void mount_redirect(Home *h, void (*cb)(int ok, void *ctx), void *ctx)
{
    if (h->redirect_target[0]) {
        if (cb) cb(1, ctx);
        return;
    }
    MountOp *op = calloc(1, sizeof *op);
    if (!op) { if (cb) cb(0, ctx); return; }
    op->h = h;
    op->cb = cb;
    op->ctx = ctx;
    lg_home_entry_get(h, 0, on_mount_lg_entry, op);
}

typedef struct {
    Home *h;
    HomeDoneCb cb;
    void *ctx;
} UnmountOp;

static void on_unmount_left_wrap(void *arg)
{
    UnmountOp *op = arg;
    HomeDoneCb cb = op->cb;
    void *ctx = op->ctx;
    free(op);
    if (cb) cb(1, NULL, ctx);
}

static void on_unmount_cmd(int ok, const char *out, void *arg)
{
    UnmountOp *op = arg;
    Home *h = op->h;
    HomeDoneCb cb = op->cb;
    void *ctx = op->ctx;
    free(op);
    if (!ok) {
        LangProblem *p = problem("could not unmount LG Home redirect: %s", out ? out : "error");
        if (cb) cb(0, p, ctx);
        problem_free(p);
        return;
    }
    log_msg("no-flash mode off");
    h->redirect_target[0] = '\0';
    close_lg_home();
    if (cb) cb(1, NULL, ctx);
}

static void unmount_redirect(Home *h, HomeDoneCb cb, void *ctx)
{
    UnmountOp *op = calloc(1, sizeof *op);
    if (!op) { if (cb) cb(0, NULL, ctx); return; }
    op->h = h;
    op->cb = cb;
    op->ctx = ctx;
    if (!h->redirect_target[0]) {
        unmount_left_redirect(h, on_unmount_left_wrap, op);
        return;
    }
    run_cmd_async(h, h->umount_bin, h->redirect_target, NULL, NULL, on_unmount_cmd, op);
}

/* ------------------------------------------------------------------ Apply KeyFilter & HomeMode Queue */

typedef struct {
    Home *h;
    void (*cb)(int ok, const char *err, void *ctx);
    void *ctx;
} ApplyKfOp;

static void on_kf_set_done(int ok, const char *err, void *arg)
{
    ApplyKfOp *op = arg;
    void (*cb)(int, const char *, void *) = op->cb;
    void *ctx = op->ctx;
    free(op);
    if (cb) cb(ok, err, ctx);
}

static void on_kf_lg_entry(int redirect_avail, const char *main_path, const char *err, void *arg)
{
    (void)main_path; (void)err;
    ApplyKfOp *op = arg;
    Home *h = op->h;
    cJSON *cfg = h_read_cfg(h);
    KeyFilterWant want = {
        .home = (strcmp(home_mode(h, cfg), "redirect") == 0 && !redirect_avail),
        .settings = key_on(h, HOME_KEY_SETTINGS, cfg),
        .input = key_on(h, HOME_KEY_INPUT, cfg)
    };
    cJSON_Delete(cfg);
    keyfilter_set(h->keyfilter, &want, on_kf_set_done, op);
}

static void apply_key_filter(Home *h, void (*cb)(int ok, const char *err, void *ctx), void *ctx)
{
    if (!h->keyfilter) { if (cb) cb(1, NULL, ctx); return; }
    ApplyKfOp *op = calloc(1, sizeof *op);
    if (!op) { if (cb) cb(0, "out of memory", ctx); return; }
    op->h = h;
    op->cb = cb;
    op->ctx = ctx;
    if (h->chooser && home_chooser_owns_key_filters(h->chooser)) {
        KeyFilterWant empty = { 0, 0, 0 };
        keyfilter_set(h->keyfilter, &empty, on_kf_set_done, op);
        return;
    }
    lg_home_entry_get(h, 0, on_kf_lg_entry, op);
}

static void run_next_apply(Home *h);

static void finish_current_apply(Home *h, int ok, const LangProblem *err)
{
    ApplyReq *req = h->apply_head;
    if (req) {
        h->apply_head = req->next;
        if (!h->apply_head) h->apply_tail = NULL;
    }
    h->apply_running = 0;
    if (req) {
        HomeDoneCb cb = req->cb;
        void *ctx = req->ctx;
        free(req);
        if (cb) cb(ok, err, ctx);
    }
    run_next_apply(h);
}

static void on_apply_kf_done(int ok, const char *err, void *arg)
{
    Home *h = arg;
    if (!ok) {
        LangProblem *p = problem("the TV didn't take Home+'s key filter: %s", err ? err : "error");
        finish_current_apply(h, 0, p);
        problem_free(p);
        return;
    }
    finish_current_apply(h, 1, NULL);
}

static void on_apply_mount_done(int ok, void *arg)
{
    Home *h = arg;
    if (!ok) log_msg("no-flash unavailable; using watch mode");
    apply_key_filter(h, on_apply_kf_done, h);
}

static void on_apply_unmount_done(int ok, const LangProblem *err, void *arg)
{
    Home *h = arg;
    if (!ok) {
        finish_current_apply(h, 0, err);
        return;
    }
    apply_key_filter(h, on_apply_kf_done, h);
}

static void on_apply_lg_entry(int redirect_avail, const char *main_path, const char *err, void *arg)
{
    (void)main_path; (void)err;
    Home *h = arg;
    if (h->uninstalling) { finish_current_apply(h, 1, NULL); return; }
    cJSON *cfg = h_read_cfg(h);
    int want_redirect = (strcmp(home_mode(h, cfg), "redirect") == 0);
    cJSON_Delete(cfg);
    if (want_redirect && redirect_avail) {
        mount_redirect(h, on_apply_mount_done, h);
    } else {
        unmount_redirect(h, on_apply_unmount_done, h);
    }
}

static void run_next_apply(Home *h)
{
    if (h->apply_running || !h->apply_head) return;
    h->apply_running = 1;
    if (h->uninstalling) {
        finish_current_apply(h, 1, NULL);
        return;
    }
    cJSON *cfg = h_read_cfg(h);
    int want_redirect = (strcmp(home_mode(h, cfg), "redirect") == 0);
    cJSON_Delete(cfg);
    if (want_redirect) {
        lg_home_entry_get(h, 0, on_apply_lg_entry, h);
    } else {
        unmount_redirect(h, on_apply_unmount_done, h);
    }
}

void home_apply_mode(Home *h, HomeDoneCb cb, void *ctx)
{
    if (!h) { if (cb) cb(1, NULL, ctx); return; }
    ApplyReq *req = calloc(1, sizeof *req);
    if (!req) { if (cb) cb(0, NULL, ctx); return; }
    req->cb = cb;
    req->ctx = ctx;
    if (h->apply_tail) h->apply_tail->next = req;
    else h->apply_head = req;
    h->apply_tail = req;
    run_next_apply(h);
}

/* ------------------------------------------------------------------ Home Trial (60s monotonic) */

static void clear_trial(Home *h)
{
    if (h->trial_timer) {
        loop_timer_cancel(h->loop, h->trial_timer);
        h->trial_timer = 0;
    }
    h->trial_active = 0;
    h->trial_id[0] = '\0';
    h->trial_mode[0] = '\0';
    h->trial_welcome = 0;
    h->trial_until = 0;
}

static void restore_trial(Home *h, HomeDoneCb cb, void *ctx);

static void on_trial_retry_timer(Loop *loop, void *arg)
{
    (void)loop;
    Home *h = arg;
    h->trial_retry_timer = 0;
    if (h->uninstalling || h->trial_active) return;
    cJSON *cfg = h_read_cfg(h);
    int is_off = (strcmp(home_mode(h, cfg), "off") == 0);
    cJSON_Delete(cfg);
    if (is_off) restore_trial(h, NULL, NULL);
}

typedef struct {
    Home *h;
    HomeDoneCb cb;
    void *ctx;
} RestoreTrialOp;

static void on_restore_trial_applied(int ok, const LangProblem *err, void *arg)
{
    RestoreTrialOp *op = arg;
    Home *h = op->h;
    HomeDoneCb cb = op->cb;
    void *ctx = op->ctx;
    free(op);
    if (!ok) {
        if (err) log_msg("Home trial: %s", problem_message(err));
        if (!h->trial_retry_timer && h->loop) {
            h->trial_retry_timer = loop_timer_add(h->loop, 2000, 0, on_trial_retry_timer, h);
        }
    }
    if (cb) cb(ok, err, ctx);
}

static void restore_trial(Home *h, HomeDoneCb cb, void *ctx)
{
    clear_trial(h);
    RestoreTrialOp *op = calloc(1, sizeof *op);
    if (!op) { if (cb) cb(0, NULL, ctx); return; }
    op->h = h;
    op->cb = cb;
    op->ctx = ctx;
    home_apply_mode(h, on_restore_trial_applied, op);
}

static void on_trial_expired(Loop *loop, void *arg)
{
    (void)loop;
    Home *h = arg;
    h->trial_timer = 0;
    if (h->trial_active) restore_trial(h, NULL, NULL);
}

static void renew_trial(Home *h)
{
    if (!h->trial_active) return;
    if (h->trial_timer) loop_timer_cancel(h->loop, h->trial_timer);
    h->trial_until = monotonic_ms() + h->trial_ms;
    h->trial_timer = loop_timer_add(h->loop, h->trial_ms, 0, on_trial_expired, h);
}

/* ------------------------------------------------------------------ Takeover, Quit-Return & Standby Wake */

static void on_takeover_reply(const cJSON *r, void *arg)
{
    char *label = arg;
    int ok = !r || !cJSON_IsFalse(cJSON_GetObjectItemCaseSensitive(r, "returnValue"));
    const char *et = r ? cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(r, "errorText")) : NULL;
    log_msg("home takeover%s %s", label ? label : "", ok ? "ok" : (et ? et : "failed"));
    free(label);
}

static void do_takeover(Home *h, const char *target, const char *why)
{
    if (h->uninstalling) return;
    int64_t now = clock_now_ms();
    if (!h->takeover_landed && now - h->last_takeover < 3000) return;
    h->last_takeover = now;
    h->takeover_landed = 0;

    char label[256];
    snprintf(label, sizeof label, "%s -> %s", why ? why : "", target);
    cJSON *p = cJSON_CreateObject();
    cJSON_AddStringToObject(p, "id", target);
    luna_call_obj(APPMGR "/launch", p, 0, on_takeover_reply, strdup(label));
    cJSON_Delete(p);
}

static void stamp_set(AppStamp *arr, int *n, int cap, const char *id, int64_t now)
{
    for (int i = 0; i < *n; i++) {
        if (strcmp(arr[i].id, id) == 0) { arr[i].at = now; return; }
    }
    int idx = (*n < cap) ? (*n)++ : 0;
    if (idx == 0 && *n == cap) {
        /* Evict oldest entry */
        int oldest = 0;
        for (int i = 1; i < cap; i++) if (arr[i].at < arr[oldest].at) oldest = i;
        idx = oldest;
    }
    snprintf(arr[idx].id, sizeof arr[idx].id, "%s", id);
    arr[idx].at = now;
}

static void stamp_del(AppStamp *arr, int *n, const char *id)
{
    for (int i = 0; i < *n; i++) {
        if (strcmp(arr[i].id, id) == 0) {
            arr[i] = arr[--(*n)];
            return;
        }
    }
}

static int64_t stamp_get(const AppStamp *arr, int n, const char *id)
{
    for (int i = 0; i < n; i++) {
        if (strcmp(arr[i].id, id) == 0) return arr[i].at;
    }
    return 0;
}

void home_clear_wake(Home *h)
{
    if (!h) return;
    h->wake_generation++;
    h->wake_until = 0;
    h->wake_from_home = 0;
    h->wake_pending = 0;
    h->wake_direct = 0;
    h->wake_input[0] = '\0';
    h->wake_timer_app[0] = '\0';
    if (h->wake_timer) {
        loop_timer_cancel(h->loop, h->wake_timer);
        h->wake_timer = 0;
    }
    if (h->wake_init_timer) {
        loop_timer_cancel(h->loop, h->wake_init_timer);
        h->wake_init_timer = 0;
    }
    if (h->wake_end_timer) {
        loop_timer_cancel(h->loop, h->wake_end_timer);
        h->wake_end_timer = 0;
    }
}

static int wake_fallback(const Home *h, const char *app_id, const cJSON *cfg)
{
    if (h->wake_from_home && app_id && strcmp(app_id, "com.webos.app.livetv") == 0) return 1;
    if (cfg_bool_true(cfg, "defaultHomeEnabled") && cfg_bool_true(cfg, "startupEnabled")) {
        if (app_id && strcmp(app_id, HOME_LG_ID) == 0) return 1;
        if (h->wake_direct && is_wake_idle(app_id)) {
            if (!is_hdmi_app(app_id) || !h->wake_input[0] || strcmp(app_id, h->wake_input) == 0) return 1;
        }
    }
    return 0;
}

static void on_wake_fire(Loop *loop, void *arg)
{
    (void)loop;
    Home *h = arg;
    h->wake_timer = 0;
    if (!h->wake_until || !h->tv_on || strcmp(h->last_foreground, h->wake_timer_app) != 0) return;
    cJSON *cfg = h_read_cfg(h);
    const char *mode = home_mode(h, cfg);
    int ok = wake_fallback(h, h->wake_timer_app, cfg) &&
             strcmp(mode, "off") != 0 && strcmp(mode, "chooser") != 0;
    char target[160];
    snprintf(target, sizeof target, "%s", home_target_for(cfg));
    cJSON_Delete(cfg);
    if (!ok) {
        home_clear_wake(h);
        return;
    }
    home_clear_wake(h);
    do_takeover(h, target, " (power on)");
}

static void maybe_home_after_wake(Home *h, const char *app_id)
{
    if (h->uninstalling || !h->wake_until || !h->tv_on) return;
    if (clock_now_ms() > h->wake_until) { home_clear_wake(h); return; }
    const char *id = app_id ? app_id : "";
    cJSON *cfg = h_read_cfg(h);
    const char *target = home_target_for(cfg);
    const char *mode = home_mode(h, cfg);

    if (is_hdmi_app(id)) {
        if (h->wake_input[0] && strcmp(h->wake_input, id) != 0) {
            cJSON_Delete(cfg);
            home_clear_wake(h);
            return;
        }
        snprintf(h->wake_input, sizeof h->wake_input, "%s", id);
    }
    if (h->wake_pending && strcmp(id, target) != 0 && is_wake_idle(id)) {
        cJSON_Delete(cfg);
        return;
    }
    if (!*id && !h->wake_direct) {
        cJSON_Delete(cfg);
        return;
    }
    int cancel = (strcmp(id, target) == 0) || !wake_fallback(h, id, cfg) ||
                 strcmp(mode, "off") == 0 || strcmp(mode, "chooser") == 0;
    cJSON_Delete(cfg);
    if (cancel) {
        home_clear_wake(h);
        return;
    }
    if (h->wake_timer) {
        if (strcmp(h->last_foreground, id) == 0) return;
        loop_timer_cancel(h->loop, h->wake_timer);
        h->wake_timer = 0;
    }
    snprintf(h->wake_timer_app, sizeof h->wake_timer_app, "%s", id);
    h->wake_timer = loop_timer_add(h->loop, 650, 0, on_wake_fire, h);
}

static void home_after_quit(Home *h)
{
    char left[160];
    snprintf(left, sizeof left, "%s", h->emptied_app);
    int64_t now = clock_now_ms();
    if (!left[0] || h->last_foreground[0] || now - h->emptied_at > 900) return;
    int64_t qat = stamp_get(h->quit, h->nquit, left);
    if (!qat || !(now - qat < 3000)) return;

    cJSON *cfg = h_read_cfg(h);
    const char *target = home_target_for(cfg);
    if (strcmp(left, target) == 0 && !h->tv_on) {
        cJSON_Delete(cfg);
        return; /* standby still needs the recent Home+ foreground */
    }
    h->emptied_app[0] = '\0';

    const char *mode = home_mode(h, cfg);
    int skip = h->uninstalling || strcmp(left, target) == 0 || is_home_app(cfg, left) ||
               strcmp(mode, "off") == 0 || strcmp(mode, "chooser") == 0 ||
               h->redirect_target[0] != '\0' || !h->tv_on;
    char target_copy[160];
    snprintf(target_copy, sizeof target_copy, "%s", target);
    cJSON_Delete(cfg);
    if (skip) return;

    for (int i = 0; i < h->ncoming; i++) {
        if (strcmp(h->coming[i].id, target_copy) != 0 && now - h->coming[i].at < 10000) return;
    }
    char why[200];
    snprintf(why, sizeof why, " (%s quit)", left);
    do_takeover(h, target_copy, why);
}

static void on_quit_grace(Loop *loop, void *arg)
{
    (void)loop;
    Home *h = arg;
    h->quit_timer = 0;
    home_after_quit(h);
}

static void check_home_after_quit(Home *h)
{
    cJSON *cfg = h_read_cfg(h);
    int is_target = (strcmp(h->emptied_app, home_target_for(cfg)) == 0);
    cJSON_Delete(cfg);
    if (is_target) {
        home_after_quit(h);
    } else {
        if (h->quit_timer) loop_timer_cancel(h->loop, h->quit_timer);
        h->quit_timer = loop_timer_add(h->loop, QUIT_GRACE_MS, 0, on_quit_grace, h);
    }
}

void home_on_foreground(Home *h, const char *app_id)
{
    if (!h || h->uninstalling) return;
    maybe_home_after_wake(h, app_id);
    if (!app_id || !*app_id || strcmp(app_id, h->last_foreground) == 0) return;
    log_msg("foreground %s -> %s", h->last_foreground[0] ? h->last_foreground : "-", app_id);
    snprintf(h->last_foreground, sizeof h->last_foreground, "%s", app_id);
    if (h->on_foreground_changed) h->on_foreground_changed(app_id, h->ctx);

    cJSON *cfg = h_read_cfg(h);
    const char *target = home_target_for(cfg);
    if (strcmp(app_id, target) == 0) h->takeover_landed = 1;
    int skip = cfg_bool_true(cfg, "defaultHomeEnabled") ||
               strcmp(home_mode(h, cfg), "off") == 0 ||
               strcmp(home_mode(h, cfg), "chooser") == 0 ||
               !is_home_app(cfg, app_id) ||
               h->redirect_target[0] != '\0';
    char target_copy[160];
    snprintf(target_copy, sizeof target_copy, "%s", target);
    cJSON_Delete(cfg);
    if (skip) return;
    do_takeover(h, target_copy, "");
}

void home_on_no_foreground(Home *h)
{
    if (!h || !h->last_foreground[0]) return;
    log_msg("foreground %s -> (none)", h->last_foreground);
    snprintf(h->emptied_app, sizeof h->emptied_app, "%s", h->last_foreground);
    h->emptied_at = clock_now_ms();
    h->last_foreground[0] = '\0';
    maybe_home_after_wake(h, "");
    check_home_after_quit(h);
}

void home_on_app_life_event(Home *h, const char *app_id, const char *event)
{
    if (!h || !app_id || !*app_id) return;
    if (h->on_app_life) h->on_app_life(app_id, event ? event : "", h->ctx);
    if (event && (strcmp(event, "close") == 0 || strcmp(event, "stop") == 0)) {
        stamp_set(h->quit, &h->nquit, 64, app_id, clock_now_ms());
        if (strcmp(app_id, h->emptied_app) == 0) check_home_after_quit(h);
    }
    if (!event || (strcmp(event, "launch") != 0 && strcmp(event, "splash") != 0)) {
        stamp_del(h->coming, &h->ncoming, app_id);
        return;
    }
    stamp_set(h->coming, &h->ncoming, 64, app_id, clock_now_ms());
    if (strcmp(app_id, HOME_NATIVE_ID) == 0 && strcmp(h->last_foreground, HOME_NATIVE_ID) != 0) {
        if (h->on_emit) h->on_emit("wake", h->ctx);
    }
}

typedef struct {
    Home *h;
    int generation;
    int64_t until;
} WakeCheckCtx;

static void on_wake_power_reason(int direct, void *arg)
{
    WakeCheckCtx *wc = arg;
    Home *h = wc->h;
    int gen = wc->generation;
    free(wc);
    if (h->wake_generation != gen || !h->wake_until || !h->tv_on) return;
    h->wake_pending = 0;
    h->wake_direct = direct;
    cJSON *cfg = h_read_cfg(h);
    int fb = wake_fallback(h, h->last_foreground, cfg);
    cJSON_Delete(cfg);
    if (fb) maybe_home_after_wake(h, h->last_foreground);
}

static void on_wake_initial_check(Loop *loop, void *arg)
{
    (void)loop;
    Home *h = arg;
    h->wake_init_timer = 0;
    if (!h->wake_until) return;
    cJSON *cfg = h_read_cfg(h);
    int fb = wake_fallback(h, h->last_foreground, cfg);
    cJSON_Delete(cfg);
    if (fb) maybe_home_after_wake(h, h->last_foreground);
}

static void on_wake_window_end(Loop *loop, void *arg)
{
    (void)loop;
    Home *h = arg;
    h->wake_end_timer = 0;
    home_clear_wake(h);
}

void home_on_power_state(Home *h, const char *state, int processing)
{
    if (!h || !state || !*state) return;
    int was_on = h->tv_on;
    h->tv_on = (strcmp(state, "Active") == 0 && !processing);
    if (was_on && !h->tv_on && h->power_state[0]) h->power_generation++;
    char previous[64];
    snprintf(previous, sizeof previous, "%s", h->power_state);
    if (strcmp(state, "Active") != 0 || !processing) {
        snprintf(h->power_state, sizeof h->power_state, "%s", state);
    }

    if (is_standby_state(state) && !is_standby_state(previous)) {
        cJSON *cfg = h_read_cfg(h);
        const char *target = home_target_for(cfg);
        h->home_before_standby =
            (strcmp(h->last_foreground, target) == 0) ||
            (!h->last_foreground[0] && strcmp(h->emptied_app, target) == 0 &&
             clock_now_ms() - h->emptied_at < 2000);
        cJSON_Delete(cfg);
        home_clear_wake(h);
    }

    if (h->uninstalling || !h->tv_on || !is_standby_state(previous)) return;
    log_msg("power wake %s -> Active", previous);

    int from_home = h->home_before_standby;
    h->home_before_standby = 0;
    cJSON *cfg = h_read_cfg(h);
    int is_chooser = (strcmp(home_mode(h, cfg), "chooser") == 0);
    int sys_startup = cfg_bool_true(cfg, "defaultHomeEnabled") && cfg_bool_true(cfg, "startupEnabled");
    cJSON_Delete(cfg);
    if (is_chooser) return;
    if (!from_home && !sys_startup) return;

    h->wake_from_home = from_home;
    h->wake_until = clock_now_ms() + 5000;

    if (sys_startup) {
        h->wake_pending = 1;
        if (is_hdmi_app(h->last_foreground)) {
            snprintf(h->wake_input, sizeof h->wake_input, "%s", h->last_foreground);
        } else {
            h->wake_input[0] = '\0';
        }
        WakeCheckCtx *wc = calloc(1, sizeof *wc);
        if (wc) {
            wc->h = h;
            wc->generation = h->wake_generation;
            default_home_power_on_home(h->default_home, on_wake_power_reason, wc);
        }
    }

    if (h->wake_init_timer) loop_timer_cancel(h->loop, h->wake_init_timer);
    if (h->wake_end_timer) loop_timer_cancel(h->loop, h->wake_end_timer);
    h->wake_init_timer = loop_timer_add(h->loop, 100, 0, on_wake_initial_check, h);
    h->wake_end_timer = loop_timer_add(h->loop, 5000, 0, on_wake_window_end, h);
}

/* ------------------------------------------------------------------ Boot script & Elevation */

int home_install_boot_script(Home *h)
{
    if (!h || !h_is_root(h) || h->uninstalling) return 0;
    char script[1080];
    snprintf(script, sizeof script, "%s/init.d/50-homeplus", h->app_dir);

    char have[1080];
    ssize_t n = readlink(h->initd_link, have, sizeof have - 1);
    if (n > 0) {
        have[n] = '\0';
        if (strcmp(have, script) == 0) return 1;
    }
    if (access(script, F_OK) != 0) {
        log_msg("boot script: no %s", script);
        return 0;
    }
    if (mkdir_p(h->initd_dir, 0755) < 0) {
        log_msg("boot script failed: %s", strerror(errno));
        return 0;
    }
    (void)unlink(h->initd_link);
    if (symlink(script, h->initd_link) < 0) {
        log_msg("boot script failed: %s", strerror(errno));
        return 0;
    }
    log_msg("boot script linked: %s -> %s", h->initd_link, script);
    return 1;
}

int home_drop_elevation(const Home *h, const char *const *ids, int nids)
{
    if (!h || !ids || nids <= 0) return 0;
    DIR *root = opendir(h->elevation_dir);
    if (!root) return 0;
    int removed = 0;
    struct dirent *de;
    while ((de = readdir(root)) != NULL) {
        if (de->d_name[0] == '.' && (!de->d_name[1] || (de->d_name[1] == '.' && !de->d_name[2]))) continue;
        char sub[1200];
        snprintf(sub, sizeof sub, "%s/%s", h->elevation_dir, de->d_name);
        struct stat st;
        if (stat(sub, &st) != 0 || !S_ISDIR(st.st_mode)) continue;
        DIR *sd = opendir(sub);
        if (!sd) continue;
        struct dirent *fe;
        while ((fe = readdir(sd)) != NULL) {
            if (fe->d_name[0] == '.' && (!fe->d_name[1] || (fe->d_name[1] == '.' && !fe->d_name[2]))) continue;
            int match = 0;
            for (int i = 0; i < nids; i++) {
                if (ids[i] && strncmp(fe->d_name, ids[i], strlen(ids[i])) == 0) { match = 1; break; }
            }
            if (match) {
                char fp[1400];
                snprintf(fp, sizeof fp, "%s/%s", sub, fe->d_name);
                if (unlink(fp) == 0 || rm_rf(fp) == 0) removed++;
            }
        }
        closedir(sd);
    }
    closedir(root);
    return removed;
}

/* ------------------------------------------------------------------ System UI helpers */

void home_reload_guard_asked(Home *h, const char *app_id)
{
    if (h && h->reload_guard && app_id) reload_guard_asked(h->reload_guard, app_id);
}

void home_quick_settings(Home *h, LunaCallCb cb, void *ctx)
{
    home_reload_guard_asked(h, HOME_QUICK_SETTINGS);
    cJSON *p = cJSON_CreateObject();
    cJSON_AddStringToObject(p, "appId", HOME_QUICK_SETTINGS);
    luna_call_obj(SYSUI "/launch", p, 0, cb, ctx);
    cJSON_Delete(p);
}

void home_input_picker(Home *h, LunaCallCb cb, void *ctx)
{
    home_reload_guard_asked(h, HOME_INPUT_PICKER);
    cJSON *p = cJSON_CreateObject();
    cJSON_AddStringToObject(p, "appId", HOME_INPUT_PICKER);
    luna_call_obj(SYSUI "/launch", p, 0, cb, ctx);
    cJSON_Delete(p);
}

/* ------------------------------------------------------------------ Keybinds Watcher */

static void binds_watch_close(Home *h)
{
    if (h->binds_debounce_timer) { loop_timer_cancel(h->loop, h->binds_debounce_timer); h->binds_debounce_timer = 0; }
    if (h->binds_retry_timer) { loop_timer_cancel(h->loop, h->binds_retry_timer); h->binds_retry_timer = 0; }
    if (h->binds_watch_fd >= 0) {
        loop_fd_del(h->loop, h->binds_watch_fd);
        close(h->binds_watch_fd);
        h->binds_watch_fd = -1;
    }
#ifdef __APPLE__
    if (h->binds_dir_fd >= 0) { close(h->binds_dir_fd); h->binds_dir_fd = -1; }
    if (h->binds_file_fd >= 0) { close(h->binds_file_fd); h->binds_file_fd = -1; }
#endif
}

static void on_binds_apply_kf_noop(int ok, const char *err, void *arg)
{
    (void)arg;
    if (!ok && err) log_msg("key filter: %s", err);
}

static void run_binds_upgrade(Home *h)
{
    if (h->uninstalling) return;
    (void)home_upgrade_binds(h);
    apply_key_filter(h, on_binds_apply_kf_noop, h);
}

#ifdef __APPLE__
static void arm_kqueue_binds_file(Home *h)
{
    if (h->binds_watch_fd < 0) return;
    if (h->binds_file_fd >= 0) { close(h->binds_file_fd); h->binds_file_fd = -1; }
    int ffd = open(h->inputhook_binds, O_EVTONLY | O_CLOEXEC);
    if (ffd >= 0) {
        h->binds_file_fd = ffd;
        struct kevent ev;
        EV_SET(&ev, (uintptr_t)ffd, EVFILT_VNODE, EV_ADD | EV_CLEAR,
               NOTE_WRITE | NOTE_DELETE | NOTE_RENAME | NOTE_ATTRIB | NOTE_EXTEND, 0, NULL);
        (void)kevent(h->binds_watch_fd, &ev, 1, NULL, 0, NULL);
    }
}
#endif

static void on_binds_debounce(Loop *loop, void *arg)
{
    (void)loop;
    Home *h = arg;
    h->binds_debounce_timer = 0;
#ifdef __APPLE__
    arm_kqueue_binds_file(h);
#endif
    run_binds_upgrade(h);
}

static void on_binds_fd_event(Loop *loop, int fd, int events, void *arg)
{
    (void)loop; (void)events;
    Home *h = arg;
#ifdef __linux__
    char buf[4096] __attribute__((aligned(__alignof__(struct inotify_event))));
    while (read(fd, buf, sizeof buf) > 0) {}
#elif defined(__APPLE__)
    struct kevent evs[8];
    struct timespec ts = { 0, 0 };
    while (kevent(fd, NULL, 0, evs, 8, &ts) > 0) {}
    arm_kqueue_binds_file(h);
#else
    (void)fd;
#endif
    if (h->uninstalling) return;
    if (h->binds_debounce_timer) loop_timer_cancel(h->loop, h->binds_debounce_timer);
    h->binds_debounce_timer = loop_timer_add(h->loop, 500, 0, on_binds_debounce, h);
}

static void start_binds_watch(Home *h);

static void on_binds_retry(Loop *loop, void *arg)
{
    (void)loop;
    Home *h = arg;
    h->binds_retry_timer = 0;
    start_binds_watch(h);
}

static void start_binds_watch(Home *h)
{
    if (!h || h->uninstalling || !h_is_root(h) || !h->loop) return;
    if (!dir_exists(h->inputhook_dir)) {
        if (!h->binds_retry_timer) {
            h->binds_retry_timer = loop_timer_add(h->loop, h->binds_retry_ms, 0, on_binds_retry, h);
        }
        return;
    }
    int ok = 0;
#ifdef __linux__
    int ifd = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
    if (ifd >= 0) {
        int wd = inotify_add_watch(ifd, h->inputhook_dir,
                                   IN_CREATE | IN_MOVED_TO | IN_CLOSE_WRITE | IN_MODIFY | IN_DELETE | IN_MOVED_FROM);
        if (wd >= 0) {
            h->binds_watch_fd = ifd;
            loop_fd_add(h->loop, ifd, LOOP_READ, on_binds_fd_event, h);
            ok = 1;
        } else {
            close(ifd);
        }
    }
#elif defined(__APPLE__)
    int kq = kqueue();
    if (kq >= 0) {
        (void)fcntl(kq, F_SETFD, FD_CLOEXEC);
        int dfd = open(h->inputhook_dir, O_EVTONLY | O_CLOEXEC);
        if (dfd >= 0) {
            struct kevent ev;
            EV_SET(&ev, (uintptr_t)dfd, EVFILT_VNODE, EV_ADD | EV_CLEAR,
                   NOTE_WRITE | NOTE_RENAME | NOTE_DELETE | NOTE_EXTEND | NOTE_ATTRIB, 0, NULL);
            if (kevent(kq, &ev, 1, NULL, 0, NULL) == 0) {
                h->binds_watch_fd = kq;
                h->binds_dir_fd = dfd;
                arm_kqueue_binds_file(h);
                loop_fd_add(h->loop, kq, LOOP_READ, on_binds_fd_event, h);
                ok = 1;
            } else {
                close(dfd);
                close(kq);
            }
        } else {
            close(kq);
        }
    }
#endif
    if (!ok) {
        h->binds_retry_timer = loop_timer_add(h->loop, h->binds_retry_ms, 0, on_binds_retry, h);
        return;
    }
    run_binds_upgrade(h);
}

/* ------------------------------------------------------------------ home_state() (GET /api/home) */

typedef struct {
    Home *h;
    int redirect_avail;
    int piccap;
    HomeJsonCb cb;
    void *ctx;
} StateOp;

static void on_state_dh_status(cJSON *sys, void *arg)
{
    StateOp *op = arg;
    Home *h = op->h;
    cJSON *cfg = h_read_cfg(h);

    int chooser_on = h->chooser && home_chooser_installed(h->chooser);
    int no_flash_avail = !cfg_bool_true(cfg, "defaultHomeEnabled") && !chooser_on &&
                         (op->redirect_avail || (h->keyfilter && keyfilter_available(h->keyfilter))) &&
                         !hook_home(h);

    const char *mode = home_mode(h, cfg);
    int active = (h->redirect_target[0] != '\0') || (h->keyfilter && keyfilter_takes(h->keyfilter, "home"));
    int has_trial = strcmp(mode, "chooser") != 0 && h->trial_active && h->trial_until > 0;
    int trial_secs = 0;
    if (has_trial) {
        int64_t rem = h->trial_until - monotonic_ms();
        trial_secs = rem > 0 ? (int)((rem + 999) / 1000) : 0;
    }
    int left_other = left_redirect_sync(h, 1);
    int trial_avail = (strcmp(mode, "off") == 0 && !h->trial_active &&
                       !cfg_bool_true(cfg, "defaultHomeEnabled") && !active &&
                       !hook_home(h) && !left_other);

    cJSON *out = cJSON_CreateObject();
    cJSON_AddStringToObject(out, "mode", (strcmp(mode, "off") == 0 && active) ? "redirect" : mode);
    cJSON_AddStringToObject(out, "trialId", has_trial ? h->trial_id : "");
    cJSON_AddNumberToObject(out, "trialSeconds", trial_secs);
    cJSON_AddBoolToObject(out, "trialAvailable", trial_avail);
    cJSON_AddBoolToObject(out, "noFlashActive", active);
    cJSON_AddBoolToObject(out, "noFlashAvailable", no_flash_avail && strcmp(mode, "chooser") != 0);

    HomeKeyState sk = home_settings_key_state(h);
    cJSON *skj = cJSON_AddObjectToObject(out, "settingsKey");
    cJSON_AddBoolToObject(skj, "available", sk.available);
    cJSON_AddBoolToObject(skj, "on", sk.on);

    HomeKeyState ik = home_key_state(h, HOME_KEY_INPUT);
    cJSON *ikj = cJSON_AddObjectToObject(out, "inputKey");
    cJSON_AddBoolToObject(ikj, "available", ik.available);
    cJSON_AddBoolToObject(ikj, "on", ik.on);

    cJSON_AddBoolToObject(out, "piccap", op->piccap);

    if (cJSON_IsObject(sys)) {
        for (cJSON *c = sys->child; c; c = c->next) {
            cJSON_DeleteItemFromObjectCaseSensitive(out, c->string);
            cJSON_AddItemToObject(out, c->string, cJSON_Duplicate(c, 1));
        }
    }
    cJSON_Delete(sys);
    cJSON_Delete(cfg);

    HomeJsonCb cb = op->cb;
    void *ctx = op->ctx;
    free(op);
    if (cb) cb(1, out, NULL, ctx);
    else cJSON_Delete(out);
}

static void on_state_piccap(int avail, void *arg)
{
    StateOp *op = arg;
    op->piccap = avail;
    default_home_status(op->h->default_home, on_state_dh_status, op);
}

static void on_state_lg(int redirect_avail, const char *main_path, const char *err, void *arg)
{
    (void)main_path; (void)err;
    StateOp *op = arg;
    op->redirect_avail = redirect_avail;
    if (op->h->probe_piccap) op->h->probe_piccap(on_state_piccap, op, op->h->ctx);
    else on_state_piccap(0, op);
}

void home_state(Home *h, HomeJsonCb cb, void *ctx)
{
    if (!h || !cb) return;
    StateOp *op = calloc(1, sizeof *op);
    if (!op) { cb(0, NULL, NULL, ctx); return; }
    op->h = h;
    op->cb = cb;
    op->ctx = ctx;
    lg_home_entry_get(h, 0, on_state_lg, op);
}

/* ------------------------------------------------------------------ home_set() (POST /api/home) */

typedef struct {
    Home *h;
    cJSON *body;
    int step;
    int had_settings_key;
    int was_settings_key;
    int had_input_key;
    int was_input_key;
    char saved_err[256];
    LangProblem *saved_prob;
    HomeDoneCb cb;
    void *ctx;
} SetHomeOp;

static void sh_finish(SetHomeOp *op, int ok, const LangProblem *err)
{
    op->h->changing_home = 0;
    HomeDoneCb cb = op->cb;
    void *ctx = op->ctx;
    cJSON_Delete(op->body);
    problem_free(op->saved_prob);
    free(op);
    if (cb) cb(ok, err, ctx);
}

static void sh_fail_raw(SetHomeOp *op, const char *msg)
{
    LangProblem *p = problem_raw(msg ? msg : "Home change failed");
    sh_finish(op, 0, p);
    problem_free(p);
}

/* ---- Trial branch (checkHome) ---- */

static void on_trial_restore_then_fail(int ok, const LangProblem *err, void *arg)
{
    (void)ok; (void)err;
    SetHomeOp *op = arg;
    if (op->saved_prob) {
        LangProblem *p = op->saved_prob;
        op->saved_prob = NULL;
        sh_finish(op, 0, p);
        problem_free(p);
    } else {
        sh_fail_raw(op, op->saved_err[0] ? op->saved_err : tn("This Home button check is no longer available."));
    }
}

static void on_trial_start_applied(int ok, const LangProblem *err, void *arg)
{
    SetHomeOp *op = arg;
    if (!ok) {
        if (err) snprintf(op->saved_err, sizeof op->saved_err, "%s", problem_message(err));
        restore_trial(op->h, on_trial_restore_then_fail, op);
        return;
    }
    if (op->h->trial_active) renew_trial(op->h);
    sh_finish(op, 1, NULL);
}

static void on_trial_start_lg(int redirect_avail, const char *main_path, const char *err, void *arg)
{
    (void)redirect_avail; (void)main_path; (void)err;
    SetHomeOp *op = arg;
    Home *h = op->h;
    cJSON *cfg = h_read_cfg(h);
    const char *mode_req = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(op->body, "mode"));
    int valid_mode = mode_req && (strcmp(mode_req, "watch") == 0 || strcmp(mode_req, "redirect") == 0);
    int left_other = left_redirect_sync(h, 1);
    int blocked = h->trial_active || cfg_bool_true(cfg, "defaultHomeEnabled") ||
                  strcmp(home_mode(h, cfg), "off") != 0 || !valid_mode ||
                  h->redirect_target[0] != '\0' ||
                  (h->keyfilter && keyfilter_takes(h->keyfilter, "home")) ||
                  hook_home(h) || left_other ||
                  (h->chooser && home_chooser_installed(h->chooser)) || h->uninstalling;
    cJSON_Delete(cfg);
    if (blocked) {
        sh_fail_raw(op, tn("This Home button check is no longer available."));
        return;
    }
    char tid[33];
    if (random_hex(tid, 16) < 0) { sh_fail_raw(op, "random failed"); return; }
    h->trial_active = 1;
    snprintf(h->trial_id, sizeof h->trial_id, "%s", tid);
    snprintf(h->trial_mode, sizeof h->trial_mode, "%s", mode_req);
    h->trial_welcome = cJSON_IsFalse(cJSON_GetObjectItemCaseSensitive(op->body, "onboarded"));
    h->trial_until = 0;
    home_apply_mode(h, on_trial_start_applied, op);
}

static void on_trial_restore_ok(int ok, const LangProblem *err, void *arg)
{
    SetHomeOp *op = arg;
    sh_finish(op, ok, err);
}

static void run_check_home(SetHomeOp *op)
{
    Home *h = op->h;
    if (h->chooser && home_chooser_installed(h->chooser)) {
        snprintf(op->saved_err, sizeof op->saved_err, "%s", tn("Home Chooser sets what the Home button opens"));
        if (h->trial_active) restore_trial(h, on_trial_restore_then_fail, op);
        else sh_fail_raw(op, op->saved_err);
        return;
    }
    const char *trial = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(op->body, "trial"));
    if (trial && strcmp(trial, "start") == 0) {
        lg_home_entry_get(h, 0, on_trial_start_lg, op);
        return;
    }
    const char *tid = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(op->body, "trialId"));
    int valid_act = trial && (strcmp(trial, "extend") == 0 || strcmp(trial, "restore") == 0 || strcmp(trial, "keep") == 0);
    if (!h->trial_active || !tid || strcmp(tid, h->trial_id) != 0 || !valid_act) {
        sh_fail_raw(op, tn("This Home button check is no longer available."));
        return;
    }
    if (strcmp(trial, "restore") == 0) {
        restore_trial(h, on_trial_restore_ok, op);
        return;
    }
    if (monotonic_ms() >= h->trial_until) {
        snprintf(op->saved_err, sizeof op->saved_err, "%s", tn("This Home button check is no longer available."));
        restore_trial(h, on_trial_restore_then_fail, op);
        return;
    }
    if (strcmp(trial, "extend") == 0) {
        renew_trial(h);
        sh_finish(op, 1, NULL);
        return;
    }
    /* keep */
    cJSON *cfg = h_read_cfg(h);
    cJSON_DeleteItemFromObjectCaseSensitive(cfg, "homeMode");
    cJSON_DeleteItemFromObjectCaseSensitive(cfg, "homeOverride");
    cJSON_DeleteItemFromObjectCaseSensitive(cfg, "homeAsked");
    cJSON_AddStringToObject(cfg, "homeMode", h->trial_mode);
    cJSON_AddTrueToObject(cfg, "homeOverride");
    cJSON_AddTrueToObject(cfg, "homeAsked");
    if (h->trial_welcome) {
        cJSON_DeleteItemFromObjectCaseSensitive(cfg, "onboarded");
        cJSON_AddFalseToObject(cfg, "onboarded");
    }
    (void)h_write_cfg(h, cfg);
    cJSON_Delete(cfg);
    clear_trial(h);
    sh_finish(op, 1, NULL);
}

/* ---- Normal changeHome state machine ---- */

static void ch_advance(SetHomeOp *op);

static void on_ch_chooser_req(int ok, const char *err, void *arg)
{
    SetHomeOp *op = arg;
    if (!ok) { sh_fail_raw(op, err); return; }
    op->step = 2;
    ch_advance(op);
}

static void on_ch_apply_after_dh_off(int ok, const LangProblem *err, void *arg)
{
    SetHomeOp *op = arg;
    if (!ok) { sh_finish(op, 0, err); return; }
    op->step = 3;
    ch_advance(op);
}

static void on_ch_dh_set(int ok, const LangProblem *err, void *arg)
{
    SetHomeOp *op = arg;
    if (!ok) { sh_finish(op, 0, err); return; }
    const cJSON *dh = cJSON_GetObjectItemCaseSensitive(op->body, "defaultHome");
    if (cJSON_IsFalse(dh)) {
        char berr[256] = "";
        if (drop_home_bind(op->h, berr, sizeof berr) < 0) { sh_fail_raw(op, berr); return; }
        cJSON *cfg = h_read_cfg(op->h);
        cJSON_DeleteItemFromObjectCaseSensitive(cfg, "homeOverride");
        cJSON_AddFalseToObject(cfg, "homeOverride");
        (void)h_write_cfg(op->h, cfg);
        cJSON_Delete(cfg);
        home_apply_mode(op->h, on_ch_apply_after_dh_off, op);
        return;
    }
    op->step = 3;
    ch_advance(op);
}

static void on_ch_dh_off_for_mode(int ok, const LangProblem *err, void *arg)
{
    SetHomeOp *op = arg;
    if (!ok) { sh_finish(op, 0, err); return; }
    op->step = 5;
    ch_advance(op);
}

static void on_ch_kf_revert_done(int ok, const char *err, void *arg)
{
    (void)ok; (void)err;
    SetHomeOp *op = arg;
    LangProblem *p = op->saved_prob;
    op->saved_prob = NULL;
    sh_finish(op, 0, p);
    problem_free(p);
}

static void on_ch_kf_done(int ok, const char *err, void *arg)
{
    SetHomeOp *op = arg;
    if (!ok && !dir_exists(op->h->inputhook_dir)) {
        cJSON *cfg = h_read_cfg(op->h);
        cJSON_DeleteItemFromObjectCaseSensitive(cfg, "settingsKey");
        if (op->had_settings_key) cJSON_AddBoolToObject(cfg, "settingsKey", op->was_settings_key);
        cJSON_DeleteItemFromObjectCaseSensitive(cfg, "inputKey");
        if (op->had_input_key) cJSON_AddBoolToObject(cfg, "inputKey", op->was_input_key);
        (void)h_write_cfg(op->h, cfg);
        cJSON_Delete(cfg);
        op->saved_prob = problem("the TV didn't take Home+'s key filter: %s", err ? err : "error");
        apply_key_filter(op->h, on_ch_kf_revert_done, op);
        return;
    }
    op->step = 6;
    ch_advance(op);
}

static void on_ch_final_apply(int ok, const LangProblem *err, void *arg)
{
    SetHomeOp *op = arg;
    sh_finish(op, ok, err);
}

static void on_ch_unmount_done(int ok, const LangProblem *err, void *arg)
{
    SetHomeOp *op = arg;
    if (!ok) { sh_finish(op, 0, err); return; }
    home_apply_mode(op->h, on_ch_final_apply, op);
}

static void ch_advance(SetHomeOp *op)
{
    Home *h = op->h;
    const cJSON *b = op->body;

    if (op->step == 0) {
        cJSON *cfg = h_read_cfg(h);
        int is_chooser = (strcmp(home_mode(h, cfg), "chooser") == 0);
        cJSON_Delete(cfg);
        if (cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(b, "defaultHome")) && is_chooser) {
            sh_fail_raw(op, tn("Home Chooser sets what the Home button opens"));
            return;
        }
        op->step = 1;
        if (cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(b, "chooser")) && h->chooser) {
            home_chooser_request(h->chooser, HOME_NATIVE_ID, on_ch_chooser_req, op);
            return;
        }
    }

    if (op->step == 1) op->step = 2;

    if (op->step == 2) {
        const cJSON *dh = cJSON_GetObjectItemCaseSensitive(b, "defaultHome");
        if (cJSON_IsBool(dh)) {
            default_home_set_enabled(h->default_home, cJSON_IsTrue(dh), on_ch_dh_set, op);
            return;
        }
        op->step = 3;
    }

    if (op->step == 3) {
        const cJSON *se = cJSON_GetObjectItemCaseSensitive(b, "startupEnabled");
        if (cJSON_IsBool(se)) {
            cJSON *cfg = h_read_cfg(h);
            cJSON_DeleteItemFromObjectCaseSensitive(cfg, "startupEnabled");
            cJSON_AddBoolToObject(cfg, "startupEnabled", cJSON_IsTrue(se));
            (void)h_write_cfg(h, cfg);
            cJSON_Delete(cfg);
        }
        op->step = 4;
    }

    if (op->step == 4) {
        if (cJSON_GetObjectItemCaseSensitive(b, "mode") != NULL) {
            default_home_set_enabled(h->default_home, 0, on_ch_dh_off_for_mode, op);
            return;
        }
        op->step = 5;
    }

    if (op->step == 5) {
        const cJSON *sk = cJSON_GetObjectItemCaseSensitive(b, "settingsKey");
        const cJSON *ik = cJSON_GetObjectItemCaseSensitive(b, "inputKey");
        if (cJSON_IsBool(sk) || cJSON_IsBool(ik)) {
            cJSON *cfg = h_read_cfg(h);
            const cJSON *wsk = cJSON_GetObjectItemCaseSensitive(cfg, "settingsKey");
            const cJSON *wik = cJSON_GetObjectItemCaseSensitive(cfg, "inputKey");
            op->had_settings_key = cJSON_IsBool(wsk);
            op->was_settings_key = cJSON_IsTrue(wsk);
            op->had_input_key = cJSON_IsBool(wik);
            op->was_input_key = cJSON_IsTrue(wik);

            char kerr[256] = "";
            if (cJSON_IsBool(sk) && set_key_bind(h, HOME_KEY_SETTINGS, cJSON_IsTrue(sk), cfg, kerr, sizeof kerr) < 0) {
                cJSON_Delete(cfg);
                sh_fail_raw(op, kerr);
                return;
            }
            if (cJSON_IsBool(ik) && set_key_bind(h, HOME_KEY_INPUT, cJSON_IsTrue(ik), cfg, kerr, sizeof kerr) < 0) {
                cJSON_Delete(cfg);
                sh_fail_raw(op, kerr);
                return;
            }
            cJSON_Delete(cfg);
            apply_key_filter(h, on_ch_kf_done, op);
            return;
        }
        op->step = 6;
    }

    /* step 6: onboarded + mode / asked */
    const cJSON *ob = cJSON_GetObjectItemCaseSensitive(b, "onboarded");
    const cJSON *mode_item = cJSON_GetObjectItemCaseSensitive(b, "mode");
    const cJSON *asked_item = cJSON_GetObjectItemCaseSensitive(b, "asked");
    int has_mode = mode_item != NULL;
    int asked = cJSON_IsTrue(asked_item);

    cJSON *cfg = h_read_cfg(h);
    if (cJSON_IsBool(ob)) {
        cJSON_DeleteItemFromObjectCaseSensitive(cfg, "onboarded");
        cJSON_AddBoolToObject(cfg, "onboarded", cJSON_IsTrue(ob));
        if (!has_mode && !asked) (void)h_write_cfg(h, cfg);
    }
    if (has_mode || asked) {
        const char *m = cJSON_GetStringValue(mode_item);
        if (m && strcmp(m, "off") == 0) {
            char berr[256] = "";
            if (drop_home_bind(h, berr, sizeof berr) < 0) {
                cJSON_Delete(cfg);
                sh_fail_raw(op, berr);
                return;
            }
        }
        if (m && (strcmp(m, "redirect") == 0 || strcmp(m, "watch") == 0)) {
            cJSON_DeleteItemFromObjectCaseSensitive(cfg, "homeMode");
            cJSON_AddStringToObject(cfg, "homeMode", m);
            cJSON_DeleteItemFromObjectCaseSensitive(cfg, "homeOverride");
            cJSON_AddTrueToObject(cfg, "homeOverride");
        }
        if (m && strcmp(m, "off") == 0) {
            cJSON_DeleteItemFromObjectCaseSensitive(cfg, "homeOverride");
            cJSON_AddFalseToObject(cfg, "homeOverride");
        }
        if (asked) {
            cJSON_DeleteItemFromObjectCaseSensitive(cfg, "homeAsked");
            cJSON_AddTrueToObject(cfg, "homeAsked");
        }
        (void)h_write_cfg(h, cfg);
        cJSON_Delete(cfg);
        unmount_redirect(h, on_ch_unmount_done, op);
        return;
    }
    cJSON_Delete(cfg);
    sh_finish(op, 1, NULL);
}

void home_set(Home *h, const cJSON *body, HomeDoneCb cb, void *ctx)
{
    if (!h) { if (cb) cb(0, NULL, ctx); return; }
    if (h->changing_home || h->uninstalling) {
        LangProblem *p = problem_raw(tn("A Home change is already in progress"));
        if (cb) cb(0, p, ctx);
        problem_free(p);
        return;
    }
    h->changing_home = 1;
    SetHomeOp *op = calloc(1, sizeof *op);
    if (!op) { h->changing_home = 0; if (cb) cb(0, NULL, ctx); return; }
    op->h = h;
    op->body = body ? cJSON_Duplicate(body, 1) : cJSON_CreateObject();
    op->cb = cb;
    op->ctx = ctx;

    if (cJSON_GetObjectItemCaseSensitive(op->body, "trial") != NULL) {
        run_check_home(op);
        return;
    }
    if (h->trial_active) {
        sh_fail_raw(op, tn("A Home change is already in progress"));
        return;
    }
    ch_advance(op);
}

/* ------------------------------------------------------------------ Luna: setHomeOverride & startup */

typedef struct {
    Home *h;
    cJSON *payload;
    HomeJsonCb cb;
    void *ctx;
} OverrideOp;

static void ov_finish(OverrideOp *op, int ok, cJSON *reply, const LangProblem *err)
{
    op->h->changing_home = 0;
    HomeJsonCb cb = op->cb;
    void *ctx = op->ctx;
    cJSON_Delete(op->payload);
    free(op);
    if (cb) cb(ok, reply, err, ctx);
    else cJSON_Delete(reply);
}

static void on_ov_apply_done(int ok, const LangProblem *err, void *arg)
{
    OverrideOp *op = arg;
    if (!ok) { ov_finish(op, 0, NULL, err); return; }
    cJSON *cfg = h_read_cfg(op->h);
    cJSON *res = cJSON_CreateObject();
    cJSON_AddTrueToObject(res, "returnValue");
    cJSON_AddBoolToObject(res, "enabled", !cfg_bool_false(cfg, "homeOverride"));
    cJSON_AddStringToObject(res, "mode", home_mode(op->h, cfg));
    const cJSON *ha = cJSON_GetObjectItemCaseSensitive(cfg, "homeApps");
    if (cJSON_IsArray(ha) && cJSON_GetArraySize(ha) > 0) {
        cJSON_AddItemToObject(res, "homeApps", cJSON_Duplicate(ha, 1));
    } else {
        cJSON *def = cJSON_AddArrayToObject(res, "homeApps");
        cJSON_AddItemToArray(def, cJSON_CreateString(HOME_LG_ID));
    }
    const char *tgt = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(cfg, "homeTarget"));
    cJSON_AddStringToObject(res, "target", (tgt && *tgt) ? tgt : "auto");
    cJSON_AddStringToObject(res, "lastForeground", op->h->last_foreground);
    cJSON_Delete(cfg);
    ov_finish(op, 1, res, NULL);
}

static void on_ov_unmount_done(int ok, const LangProblem *err, void *arg)
{
    OverrideOp *op = arg;
    if (!ok) { ov_finish(op, 0, NULL, err); return; }
    home_apply_mode(op->h, on_ov_apply_done, op);
}

static void ov_after_dh_off(int ok, const LangProblem *err, void *arg)
{
    OverrideOp *op = arg;
    if (!ok) { ov_finish(op, 0, NULL, err); return; }
    const cJSON *p = op->payload;
    if (cJSON_IsFalse(cJSON_GetObjectItemCaseSensitive(p, "enabled"))) {
        char berr[256] = "";
        if (drop_home_bind(op->h, berr, sizeof berr) < 0) {
            LangProblem *pr = problem_raw(berr);
            ov_finish(op, 0, NULL, pr);
            problem_free(pr);
            return;
        }
    }
    cJSON *cfg = h_read_cfg(op->h);
    const cJSON *en = cJSON_GetObjectItemCaseSensitive(p, "enabled");
    if (cJSON_IsBool(en)) {
        cJSON_DeleteItemFromObjectCaseSensitive(cfg, "homeOverride");
        cJSON_AddBoolToObject(cfg, "homeOverride", cJSON_IsTrue(en));
    }
    const cJSON *ha = cJSON_GetObjectItemCaseSensitive(p, "homeApps");
    if (cJSON_IsArray(ha)) {
        cJSON_DeleteItemFromObjectCaseSensitive(cfg, "homeApps");
        cJSON *arr = cJSON_AddArrayToObject(cfg, "homeApps");
        int n = cJSON_GetArraySize(ha);
        for (int i = 0; i < n; i++) {
            const cJSON *it = cJSON_GetArrayItem(ha, i);
            if (cJSON_IsString(it)) cJSON_AddItemToArray(arr, cJSON_CreateString(it->valuestring));
        }
    }
    const cJSON *tgt = cJSON_GetObjectItemCaseSensitive(p, "target");
    if (cJSON_IsString(tgt)) {
        cJSON_DeleteItemFromObjectCaseSensitive(cfg, "homeTarget");
        if (tgt->valuestring[0]) cJSON_AddStringToObject(cfg, "homeTarget", tgt->valuestring);
    }
    const char *m = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(p, "mode"));
    if (m && (strcmp(m, "redirect") == 0 || strcmp(m, "watch") == 0)) {
        cJSON_DeleteItemFromObjectCaseSensitive(cfg, "homeMode");
        cJSON_AddStringToObject(cfg, "homeMode", m);
    }
    (void)h_write_cfg(op->h, cfg);
    cJSON_Delete(cfg);
    unmount_redirect(op->h, on_ov_unmount_done, op);
}

void home_set_override(Home *h, const cJSON *payload, HomeJsonCb cb, void *ctx)
{
    if (!h) { if (cb) cb(0, NULL, NULL, ctx); return; }
    if (h->changing_home || h->trial_active || h->uninstalling) {
        LangProblem *p = problem_raw(tr("A Home change is already in progress"));
        if (cb) cb(0, NULL, p, ctx);
        problem_free(p);
        return;
    }
    h->changing_home = 1;
    OverrideOp *op = calloc(1, sizeof *op);
    if (!op) { h->changing_home = 0; if (cb) cb(0, NULL, NULL, ctx); return; }
    op->h = h;
    op->payload = payload ? cJSON_Duplicate(payload, 1) : cJSON_CreateObject();
    op->cb = cb;
    op->ctx = ctx;

    const cJSON *en = cJSON_GetObjectItemCaseSensitive(op->payload, "enabled");
    const char *m = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(op->payload, "mode"));
    int disable_dh = cJSON_IsFalse(en) || (m && (strcmp(m, "redirect") == 0 || strcmp(m, "watch") == 0));
    if (disable_dh) {
        default_home_set_enabled(h->default_home, 0, ov_after_dh_off, op);
    } else {
        ov_after_dh_off(1, NULL, op);
    }
}

typedef struct {
    HomeJsonCb cb;
    void *ctx;
} StartupWrap;

static void on_dh_startup_wrap(int ok, int launched, const LangProblem *err, void *arg)
{
    StartupWrap *w = arg;
    HomeJsonCb cb = w->cb;
    void *ctx = w->ctx;
    free(w);
    if (!ok) {
        if (cb) cb(0, NULL, err, ctx);
        return;
    }
    cJSON *res = cJSON_CreateObject();
    cJSON_AddTrueToObject(res, "returnValue");
    cJSON_AddBoolToObject(res, "launched", launched);
    if (cb) cb(1, res, NULL, ctx);
    else cJSON_Delete(res);
}

void home_startup(Home *h, HomeJsonCb cb, void *ctx)
{
    if (!h || !cb) return;
    if (h->chooser && home_chooser_installed(h->chooser)) {
        cJSON *res = cJSON_CreateObject();
        cJSON_AddTrueToObject(res, "returnValue");
        cJSON_AddFalseToObject(res, "launched");
        cb(1, res, NULL, ctx);
        return;
    }
    StartupWrap *w = malloc(sizeof *w);
    if (!w) { cb(0, NULL, NULL, ctx); return; }
    w->cb = cb;
    w->ctx = ctx;
    default_home_startup(h->default_home, on_dh_startup_wrap, w);
}

/* ------------------------------------------------------------------ Uninstall Teardown */

typedef struct {
    Home *h;
    int64_t deadline;
    char manifest[1120];
} FinishUninstallOp;

static void on_ls_control_done(int ok, const char *out, void *arg)
{
    (void)ok; (void)out;
    int *count = arg;
    log_msg("uninstall: cleaned up leftover elevation files: %d", *count);
    free(count);
}

static void fu_poll_manifest(Loop *loop, void *arg)
{
    FinishUninstallOp *op = arg;
    Home *h = op->h;
    h->uninstall_poll_timer = 0;
    if (access(op->manifest, F_OK) == 0 && monotonic_ms() < op->deadline) {
        h->uninstall_poll_timer = loop_timer_add(loop, h->uninstall_poll_ms, 0, fu_poll_manifest, op);
        return;
    }
    int gone = (access(op->manifest, F_OK) != 0);
    h->uninstall_poll_op = NULL;
    free(op);
    if (gone) {
        static const char *const BOTH[2] = { HOME_NATIVE_ID, HOME_OLD_ID };
        int left = home_drop_elevation(h, BOTH, 2);
        if (left > 0) {
            int *cnt = malloc(sizeof *cnt);
            if (cnt) {
                *cnt = left;
                run_cmd_async(h, h->ls_control_bin, "scan-services", NULL, NULL, on_ls_control_done, cnt);
            }
        }
    }
}

static void on_dev_remove_reply(const cJSON *r, void *arg)
{
    Home *h = arg;
    int refused = r && cJSON_IsFalse(cJSON_GetObjectItemCaseSensitive(r, "returnValue"));
    const char *et = r ? cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(r, "errorText")) : NULL;
    log_msg("uninstall: remove package %s", refused ? (et ? et : "failed") : "requested");
    if (refused) return;

    FinishUninstallOp *op = calloc(1, sizeof *op);
    if (!op) return;
    op->h = h;
    snprintf(op->manifest, sizeof op->manifest, "%s/appinfo.json", h->app_dir);
    op->deadline = monotonic_ms() + h->uninstall_wait_ms;
    h->uninstall_poll_op = op;
    fu_poll_manifest(h->loop, op);
}

static void on_close_native_done(const cJSON *r, void *arg)
{
    (void)r;
    Home *h = arg;
    cJSON *p = cJSON_CreateObject();
    cJSON_AddStringToObject(p, "id", HOME_NATIVE_ID);
    luna_call_obj("luna://com.webos.appInstallService/dev/remove", p, 0, on_dev_remove_reply, h);
    cJSON_Delete(p);
}

static void on_launch_lg_before_remove(const cJSON *r, void *arg)
{
    (void)r;
    Home *h = arg;
    cJSON *p = cJSON_CreateObject();
    cJSON_AddStringToObject(p, "id", HOME_NATIVE_ID);
    luna_call_obj(APPMGR "/closeByAppId", p, 0, on_close_native_done, h);
    cJSON_Delete(p);
}

static void on_uninstall_delay(Loop *loop, void *arg)
{
    (void)loop;
    Home *h = arg;
    h->uninstall_timer = 0;
    if (strcmp(h->last_foreground, HOME_NATIVE_ID) == 0) {
        cJSON *p = cJSON_CreateObject();
        cJSON_AddStringToObject(p, "id", HOME_LG_ID);
        luna_call_obj(APPMGR "/launch", p, 0, on_launch_lg_before_remove, h);
        cJSON_Delete(p);
    } else {
        on_launch_lg_before_remove(NULL, h);
    }
}

typedef struct {
    Home *h;
    cJSON *steps;
    HomeJsonCb cb;
    void *ctx;
} UninstallOp;

static void stop_background_setup(Home *h)
{
    if (h->home_mode_timer) { loop_timer_cancel(h->loop, h->home_mode_timer); h->home_mode_timer = 0; }
    if (h->boot_script_timer) { loop_timer_cancel(h->loop, h->boot_script_timer); h->boot_script_timer = 0; }
    if (h->trial_retry_timer) { loop_timer_cancel(h->loop, h->trial_retry_timer); h->trial_retry_timer = 0; }
    binds_watch_close(h);
    if (h->on_stop_overlay) h->on_stop_overlay(h->ctx);
}

static void on_un_kf_removed(int ok, const char *err, void *arg)
{
    UninstallOp *op = arg;
    Home *h = op->h;
    if (ok) cJSON_AddTrueToObject(op->steps, "keyFilter");
    else cJSON_AddStringToObject(op->steps, "keyFilter", err ? err : "failed");

    /* Boot script & logs */
    char boot_log1[1100];
    snprintf(boot_log1, sizeof boot_log1, "%s.1", h->boot_log);
    (void)unlink(h->initd_link);
    (void)unlink(h->boot_log);
    (void)unlink(boot_log1);
    (void)unlink(h->boots_log);
    cJSON_AddTrueToObject(op->steps, "bootScript");

    /* Input Hook binds & wrapper scripts */
    char berr[256] = "";
    int dropped = drop_inputhook_binds(h, berr, sizeof berr);
    if (dropped < 0) {
        cJSON_AddStringToObject(op->steps, "inputhookBinds", berr);
    } else {
        cJSON_AddNumberToObject(op->steps, "inputhookBinds", dropped);
        (void)unlink(h->home_script);
        (void)unlink(h->settings_script);
        (void)unlink(h->input_script);
    }

    /* Config dir */
    const char *cdir = h_cfg_dir(h);
    if (cdir && *cdir && rm_rf(cdir) == 0) cJSON_AddTrueToObject(op->steps, "settings");
    else cJSON_AddStringToObject(op->steps, "settings", strerror(errno));

    /* Old elevation files only; own stay until dev/remove completes */
    static const char *const OLD_ONLY[1] = { HOME_OLD_ID };
    int elev = home_drop_elevation(h, OLD_ONLY, 1);
    cJSON_AddNumberToObject(op->steps, "elevationFiles", elev);

    char *sjson = cJSON_PrintUnformatted(op->steps);
    log_msg("uninstall: %s", sjson ? sjson : "{}");
    free(sjson);

    h->uninstall_timer = loop_timer_add(h->loop, h->uninstall_delay_ms, 0, on_uninstall_delay, h);

    cJSON *res = op->steps;
    HomeJsonCb cb = op->cb;
    void *ctx = op->ctx;
    free(op);
    if (cb) cb(1, res, NULL, ctx);
    else cJSON_Delete(res);
}

static void on_un_unmount_done(int ok, const LangProblem *err, void *arg)
{
    (void)ok; (void)err;
    UninstallOp *op = arg;
    if (op->h->keyfilter) keyfilter_remove(op->h->keyfilter, on_un_kf_removed, op);
    else on_un_kf_removed(1, NULL, op);
}

static void on_un_apply_drained(int ok, const LangProblem *err, void *arg)
{
    (void)ok; (void)err;
    UninstallOp *op = arg;
    home_clear_wake(op->h);
    stop_background_setup(op->h);
    unmount_redirect(op->h, on_un_unmount_done, op);
}

static void on_un_dh_removed(int ok, const LangProblem *err, void *arg)
{
    UninstallOp *op = arg;
    if (!ok) {
        HomeJsonCb cb = op->cb;
        void *ctx = op->ctx;
        cJSON_Delete(op->steps);
        free(op);
        if (cb) cb(0, NULL, err, ctx);
        return;
    }
    cJSON_AddTrueToObject(op->steps, "defaultHome");
    op->h->uninstalling = 1;
    clear_trial(op->h);
    home_apply_mode(op->h, on_un_apply_drained, op);
}

void home_uninstall(Home *h, HomeJsonCb cb, void *ctx)
{
    if (!h) { if (cb) cb(0, NULL, NULL, ctx); return; }
    UninstallOp *op = calloc(1, sizeof *op);
    if (!op) { if (cb) cb(0, NULL, NULL, ctx); return; }
    op->h = h;
    op->steps = cJSON_CreateObject();
    op->cb = cb;
    op->ctx = ctx;
    default_home_remove(h->default_home, on_un_dh_removed, op);
}

/* ------------------------------------------------------------------ Luna Subscriptions & Handlers */

static void watch_life(Home *h);
static void watch_power(Home *h);
static void watch_foreground(Home *h);

static void on_retry_life(Loop *loop, void *arg) { (void)loop; Home *h = arg; h->retry_life_timer = 0; watch_life(h); }
static void on_retry_power(Loop *loop, void *arg) { (void)loop; Home *h = arg; h->retry_power_timer = 0; watch_power(h); }
static void on_retry_fg(Loop *loop, void *arg) { (void)loop; Home *h = arg; h->retry_fg_timer = 0; watch_foreground(h); }

static void on_life_msg(const cJSON *p, void *arg)
{
    Home *h = arg;
    if (!p) return;
    const char *id = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(p, "appId"));
    const char *ev = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(p, "event"));
    if (id && *id) home_on_app_life_event(h, id, ev);
}

static void on_life_cancel(void *arg)
{
    Home *h = arg;
    h->sub_life = 0;
    if (h->uninstalling) return;
    log_msg("app life subscription cancelled; retrying");
    h->retry_life_timer = loop_timer_add(h->loop, 3000, 0, on_retry_life, h);
}

static void watch_life(Home *h)
{
    if (h->uninstalling) return;
    h->sub_life = luna_subscribe(APPMGR "/getAppLifeEvents", "{\"subscribe\":true}", on_life_msg, on_life_cancel, h);
    if (h->sub_life == 0) {
        h->retry_life_timer = loop_timer_add(h->loop, 10000, 0, on_retry_life, h);
        return;
    }
    if (h->on_life_subscribed) h->on_life_subscribed(h->ctx);
}

static void on_power_msg(const cJSON *p, void *arg)
{
    Home *h = arg;
    if (!p) return;
    const char *st = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(p, "state"));
    if (!st || !*st) return;
    const cJSON *proc = cJSON_GetObjectItemCaseSensitive(p, "processing");
    int is_proc = proc && (cJSON_IsTrue(proc) || (cJSON_IsString(proc) && proc->valuestring[0] != '\0'));
    home_on_power_state(h, st, is_proc);
}

static void on_power_cancel(void *arg)
{
    Home *h = arg;
    h->sub_power = 0;
    if (h->uninstalling) return;
    h->retry_power_timer = loop_timer_add(h->loop, 3000, 0, on_retry_power, h);
}

static void watch_power(Home *h)
{
    if (h->uninstalling) return;
    h->sub_power = luna_subscribe("luna://com.webos.service.tvpower/power/getPowerState",
                                  "{\"subscribe\":true}", on_power_msg, on_power_cancel, h);
    if (h->sub_power == 0) {
        h->retry_power_timer = loop_timer_add(h->loop, 10000, 0, on_retry_power, h);
    }
}

static void on_fg_msg(const cJSON *p, void *arg)
{
    Home *h = arg;
    if (!p) return;
    const cJSON *aid = cJSON_GetObjectItemCaseSensitive(p, "appId");
    const cJSON *info = cJSON_GetObjectItemCaseSensitive(p, "foregroundAppInfo");
    if ((cJSON_IsString(aid) && aid->valuestring[0] == '\0') ||
        (cJSON_IsArray(info) && cJSON_GetArraySize(info) == 0)) {
        home_on_no_foreground(h);
        return;
    }
    const char *id = cJSON_GetStringValue(aid);
    if ((!id || !*id) && cJSON_IsArray(info) && cJSON_GetArraySize(info) > 0) {
        id = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(cJSON_GetArrayItem(info, 0), "appId"));
    }
    if (id && *id) home_on_foreground(h, id);
}

static void on_fg_cancel(void *arg)
{
    Home *h = arg;
    h->sub_fg = 0;
    if (h->uninstalling) return;
    log_msg("foreground subscription cancelled; retrying");
    h->retry_fg_timer = loop_timer_add(h->loop, 3000, 0, on_retry_fg, h);
}

static void watch_foreground(Home *h)
{
    if (h->uninstalling) return;
    h->sub_fg = luna_subscribe(APPMGR "/getForegroundAppInfo", "{\"subscribe\":true}", on_fg_msg, on_fg_cancel, h);
    if (h->sub_fg == 0) {
        h->retry_fg_timer = loop_timer_add(h->loop, 10000, 0, on_retry_fg, h);
    }
}

/* ------------------------------------------------------------------ Sub-module callbacks */

static void on_chooser_apply_noop(int ok, const LangProblem *err, void *arg)
{
    (void)arg;
    if (!ok && err) log_msg("home mode error: %s", problem_message(err));
}

static void on_chooser_dh_off(int ok, const LangProblem *err, void *arg)
{
    Home *h = arg;
    if (!ok && err) log_msg("Home Chooser: default Home: %s", problem_message(err));
    home_apply_mode(h, on_chooser_apply_noop, h);
}

static void on_home_chooser_change(int installed, void *arg)
{
    Home *h = arg;
    if (h->uninstalling) return;
    if (installed) {
        clear_trial(h);
        char berr[256] = "";
        if (drop_home_bind(h, berr, sizeof berr) < 0) log_msg("Home Chooser: LG Input Hook binds: %s", berr);
        cJSON *cfg = h_read_cfg(h);
        int dhe = cfg_bool_true(cfg, "defaultHomeEnabled");
        cJSON_Delete(cfg);
        if (dhe) {
            default_home_set_enabled(h->default_home, 0, on_chooser_dh_off, h);
            return;
        }
    }
    home_apply_mode(h, on_chooser_apply_noop, h);
}

static void dh_power_cb(int *on, int *gen, void *arg)
{
    Home *h = arg;
    *on = h->tv_on;
    *gen = h->power_generation;
}

typedef struct {
    Home *h;
    DefaultHomeHookDone done;
    void *dctx;
} DhHookCtx;

static void on_dh_suspend_kf(int ok, const char *err, void *arg)
{
    (void)ok; (void)err;
    DhHookCtx *c = arg;
    DefaultHomeHookDone done = c->done;
    void *dctx = c->dctx;
    free(c);
    done(1, NULL, dctx);
}

static void on_dh_suspend_unmount(int ok, const LangProblem *err, void *arg)
{
    DhHookCtx *c = arg;
    if (!ok) {
        DefaultHomeHookDone done = c->done;
        void *dctx = c->dctx;
        free(c);
        done(0, err ? problem_message(err) : "unmount failed", dctx);
        return;
    }
    apply_key_filter(c->h, on_dh_suspend_kf, c);
}

static void dh_suspend_cb(DefaultHomeHookDone done, void *dctx, void *arg)
{
    Home *h = arg;
    cJSON *cfg = h_read_cfg(h);
    cJSON_DeleteItemFromObjectCaseSensitive(cfg, "homeOverride");
    cJSON_AddFalseToObject(cfg, "homeOverride");
    (void)h_write_cfg(h, cfg);
    cJSON_Delete(cfg);

    DhHookCtx *c = malloc(sizeof *c);
    if (!c) { done(0, "out of memory", dctx); return; }
    c->h = h; c->done = done; c->dctx = dctx;
    unmount_redirect(h, on_dh_suspend_unmount, c);
}

static void on_dh_resume_apply(int ok, const LangProblem *err, void *arg)
{
    DhHookCtx *c = arg;
    DefaultHomeHookDone done = c->done;
    void *dctx = c->dctx;
    free(c);
    done(ok, ok ? NULL : (err ? problem_message(err) : "apply failed"), dctx);
}

static void dh_resume_cb(DefaultHomeHookDone done, void *dctx, void *arg)
{
    Home *h = arg;
    DhHookCtx *c = malloc(sizeof *c);
    if (!c) { done(0, "out of memory", dctx); return; }
    c->h = h; c->done = done; c->dctx = dctx;
    home_apply_mode(h, on_dh_resume_apply, c);
}

static const char *kf_dir_cb(void *arg) { return h_cfg_dir((Home *)arg); }
static const char *kf_token_cb(void *arg) { return home_key_token((Home *)arg); }

static void kf_rebuilt_cb(const char *what, void *arg)
{
    Home *h = arg;
    if (h->reload_guard) reload_guard_rebuilt(h->reload_guard, what);
}

static int dh_is_root_cb(void *arg) { return h_is_root((Home *)arg); }
static cJSON *dh_read_cfg_cb(void *arg) { return h_read_cfg((Home *)arg); }
static int dh_write_cfg_cb(const cJSON *cfg, void *arg) { return h_write_cfg((Home *)arg, cfg); }
static const char *dh_cfg_path_cb(void *arg) { return h_cfg_path((Home *)arg); }

/* ------------------------------------------------------------------ Luna method registration */

static void on_luna_json_reply(int ok, cJSON *json, const LangProblem *err, void *arg)
{
    LunaReq *req = arg;
    if (!ok) {
        char *shown = lang_shown(err);
        luna_reply_fail(req, shown ? shown : "failed");
        free(shown);
        cJSON_Delete(json);
        return;
    }
    luna_reply_obj(req, json);
    cJSON_Delete(json);
}

static void luna_handle_startup(LunaReq *req, const cJSON *payload, void *arg)
{
    (void)payload;
    home_startup((Home *)arg, on_luna_json_reply, req);
}

static void luna_handle_set_home_override(LunaReq *req, const cJSON *payload, void *arg)
{
    home_set_override((Home *)arg, payload, on_luna_json_reply, req);
}

void home_register_luna(Home *h)
{
    if (!h) return;
    luna_register("startup", 1, luna_handle_startup, h);
    luna_register("setHomeOverride", 1, luna_handle_set_home_override, h);
}

/* ------------------------------------------------------------------ Startup timers & Lifecycle */

static void on_startup_home_mode(Loop *loop, void *arg)
{
    (void)loop;
    Home *h = arg;
    h->home_mode_timer = 0;
    home_apply_mode(h, on_chooser_apply_noop, h);
}

static void on_startup_boot_script(Loop *loop, void *arg)
{
    (void)loop;
    Home *h = arg;
    h->boot_script_timer = 0;
    (void)home_install_boot_script(h);
}

static void on_startup_recover_done(int ok, const LangProblem *err, void *arg)
{
    (void)arg;
    if (!ok && err) log_msg("default Home recovery: %s", problem_message(err));
}

static void on_startup_recover(Loop *loop, void *arg)
{
    (void)loop;
    Home *h = arg;
    h->recover_timer = 0;
    default_home_recover(h->default_home, on_startup_recover_done, h);
}

static void resolve_service_dir(const char *opt, char *out, size_t cap)
{
    if (opt && *opt) { snprintf(out, cap, "%s", opt); return; }
    const char *env = env_str("HOMEPLUS_SERVICE_DIR", NULL);
    if (env) { snprintf(out, cap, "%s", env); return; }
    const char *ed = exe_dir();
    char probe[1120];
    snprintf(probe, sizeof probe, "%s/settings-key.sh", ed);
    if (access(probe, F_OK) == 0) { snprintf(out, cap, "%s", ed); return; }
    char parent[1024];
    parent_dir(ed, parent, sizeof parent);
    snprintf(probe, sizeof probe, "%s/settings-key.sh", parent);
    if (access(probe, F_OK) == 0) { snprintf(out, cap, "%s", parent); return; }
    snprintf(out, cap, "%s", ed);
}

Home *home_new(const HomeOpts *opts)
{
    if (!opts || !opts->loop) return NULL;
    Home *h = calloc(1, sizeof *h);
    if (!h) return NULL;
    h->loop = opts->loop;
    h->work = opts->work;
    h->port = opts->port > 0 ? opts->port : env_int("HOMEPLUS_PORT", 47823);
    snprintf(h->version, sizeof h->version, "%s", opts->version ? opts->version : HOMEPLUS_VERSION);

    resolve_service_dir(opts->service_dir, h->service_dir, sizeof h->service_dir);
    snprintf(h->settings_key_script, sizeof h->settings_key_script, "%s/settings-key.sh", h->service_dir);
    snprintf(h->input_key_script, sizeof h->input_key_script, "%s/input-key.sh", h->service_dir);

    const char *ad = opts->app_dir ? opts->app_dir : env_str("HOMEPLUS_APP_DIR", NULL);
    if (ad) {
        snprintf(h->app_dir, sizeof h->app_dir, "%s", ad);
    } else {
        char p1[1024], p2[1024];
        parent_dir(h->service_dir, p1, sizeof p1);
        parent_dir(p1, p2, sizeof p2);
        snprintf(h->app_dir, sizeof h->app_dir, "%s/applications/%s", p2, HOME_NATIVE_ID);
    }

    snprintf(h->initd_dir, sizeof h->initd_dir, "%s",
             opts->initd_dir ? opts->initd_dir : env_str("HOMEPLUS_INITD_DIR", "/var/lib/webosbrew/init.d"));
    snprintf(h->initd_link, sizeof h->initd_link, "%s/50-homeplus", h->initd_dir);
    char webosbrew_dir[1024];
    parent_dir(h->initd_dir, webosbrew_dir, sizeof webosbrew_dir);
    snprintf(h->boot_log, sizeof h->boot_log, "%s/homeplus-boot.log", webosbrew_dir);
    snprintf(h->boots_log, sizeof h->boots_log, "%s/homeplus-boots.log", webosbrew_dir);

    snprintf(h->inputhook_binds, sizeof h->inputhook_binds, "%s",
             opts->inputhook_binds ? opts->inputhook_binds
                                   : env_str("HOMEPLUS_INPUTHOOK_BINDS", "/home/root/.config/lginputhook/keybinds.json"));
    parent_dir(h->inputhook_binds, h->inputhook_dir, sizeof h->inputhook_dir);
    snprintf(h->home_script, sizeof h->home_script, "%s/homeplus-home.sh", h->inputhook_dir);
    snprintf(h->settings_script, sizeof h->settings_script, "%s/homeplus-settings.sh", h->inputhook_dir);
    snprintf(h->input_script, sizeof h->input_script, "%s/homeplus-input.sh", h->inputhook_dir);

    snprintf(h->elevation_dir, sizeof h->elevation_dir, "%s",
             opts->elevation_dir ? opts->elevation_dir : env_str("HOMEPLUS_ELEVATION_DIR", "/var/luna-service2-dev"));
    snprintf(h->mounts_file, sizeof h->mounts_file, "%s",
             opts->mounts_file ? opts->mounts_file : env_str("HOMEPLUS_MOUNTS_FILE", "/proc/mounts"));
    snprintf(h->mountinfo_file, sizeof h->mountinfo_file, "%s",
             opts->mountinfo_file ? opts->mountinfo_file : env_str("HOMEPLUS_MOUNTINFO_FILE", "/proc/self/mountinfo"));
    snprintf(h->mount_bin, sizeof h->mount_bin, "%s",
             opts->mount_bin ? opts->mount_bin : env_str("HOMEPLUS_MOUNT_BIN", "mount"));
    snprintf(h->umount_bin, sizeof h->umount_bin, "%s",
             opts->umount_bin ? opts->umount_bin : env_str("HOMEPLUS_UMOUNT_BIN", "umount"));
    snprintf(h->ls_control_bin, sizeof h->ls_control_bin, "%s",
             opts->ls_control_bin ? opts->ls_control_bin : env_str("HOMEPLUS_LS_CONTROL_BIN", "ls-control"));
    snprintf(h->default_home_dir, sizeof h->default_home_dir, "%s",
             opts->default_home_dir ? opts->default_home_dir
                                    : env_str("HOMEPLUS_DEFAULT_HOME_DIR", "/var/lib/webosbrew/homeplus-default-home"));
    snprintf(h->runtime_dir, sizeof h->runtime_dir, "%s",
             opts->runtime_dir ? opts->runtime_dir : env_str("HOMEPLUS_RUNTIME_DIR", "/tmp"));

    h->binds_retry_ms = opts->binds_retry_ms > 0 ? opts->binds_retry_ms : env_int("HOMEPLUS_BINDS_RETRY_MS", 60000);
    h->trial_ms = opts->trial_ms > 0 ? opts->trial_ms : env_int("HOMEPLUS_HOME_TRIAL_MS", 60000);
    if (opts->uninstall_delay_ms > 0) {
        h->uninstall_delay_ms = opts->uninstall_delay_ms;
    } else if (opts->uninstall_delay_ms < 0) {
        h->uninstall_delay_ms = 0;
    } else {
        const char *ud = env_str_raw("HOMEPLUS_UNINSTALL_DELAY_MS", NULL);
        h->uninstall_delay_ms = (ud && *ud) ? atoi(ud) : 800;
        if (h->uninstall_delay_ms < 0) h->uninstall_delay_ms = 800;
    }
    h->uninstall_wait_ms = opts->uninstall_wait_ms > 0 ? opts->uninstall_wait_ms : env_int("HOMEPLUS_UNINSTALL_WAIT_MS", 15000);
    h->uninstall_poll_ms = opts->uninstall_poll_ms > 0 ? opts->uninstall_poll_ms : env_int("HOMEPLUS_UNINSTALL_POLL_MS", 250);
    h->skip_startup_timers = opts->skip_startup_timers;

    h->on_emit = opts->on_emit;
    h->on_foreground_changed = opts->on_foreground_changed;
    h->on_app_life = opts->on_app_life;
    h->on_life_subscribed = opts->on_life_subscribed;
    h->on_stop_overlay = opts->on_stop_overlay;
    h->probe_piccap = opts->probe_piccap;
    h->is_root_fn = opts->is_root_fn;
    h->read_config_fn = opts->read_config_fn;
    h->write_config_fn = opts->write_config_fn;
    h->config_dir_fn = opts->config_dir_fn;
    h->config_path_fn = opts->config_path_fn;
    h->ctx = opts->ctx;

    h->tv_on = 1;
    h->takeover_landed = 1;
    h->binds_watch_fd = -1;
#ifdef __APPLE__
    h->binds_dir_fd = -1;
    h->binds_file_fd = -1;
#endif

    /* Initialize owned sub-modules */
    char boot_script[1080];
    snprintf(boot_script, sizeof boot_script, "%s/init.d/50-homeplus", h->app_dir);
    BootHistoryOpts bh_opts = {
        .file = h->boots_log,
        .script_file = boot_script,
        .boot_id_file = opts->boot_id_file,
        .uptime_file = opts->uptime_file
    };
    h->boot_history = boot_history_new(&bh_opts);

    ReloadGuardOpts rg_opts = { .loop = h->loop };
    h->reload_guard = reload_guard_new(&rg_opts);

    char api_url[128];
    snprintf(api_url, sizeof api_url, "http://127.0.0.1:%d/api/key", h->port);
    KeyFilterOpts kf_opts = {
        .loop = h->loop,
        .api_url = api_url,
        .app_id = HOME_NATIVE_ID,
        .lg_home = HOME_LG_ID,
        .dir_fn = kf_dir_cb,
        .token_fn = kf_token_cb,
        .rebuilt_fn = kf_rebuilt_cb,
        .ctx = h
    };
    h->keyfilter = keyfilter_new(&kf_opts);

    char apps_dir[1024];
    parent_dir(h->app_dir, apps_dir, sizeof apps_dir);
    HomeChooserOpts hc_opts = {
        .loop = h->loop,
        .apps_dir = apps_dir,
        .release_file = opts->release_file,
        .check_ms = opts->home_chooser_check_ms,
        .on_change = on_home_chooser_change,
        .ctx = h
    };
    h->chooser = home_chooser_new(&hc_opts);

    DefaultHomeOpts dh_opts = {
        .loop = h->loop,
        .app_dir = h->app_dir,
        .init_dir = h->initd_dir,
        .state_dir = h->default_home_dir,
        .runtime_dir = h->runtime_dir,
        .power_fn = dh_power_cb,
        .suspend_fn = dh_suspend_cb,
        .resume_fn = dh_resume_cb,
        .read_config_fn = dh_read_cfg_cb,
        .write_config_fn = dh_write_cfg_cb,
        .config_path_fn = dh_cfg_path_cb,
        .is_root_fn = dh_is_root_cb,
        .ctx = h
    };
    h->default_home = default_home_new(&dh_opts);

    return h;
}

void home_start(Home *h)
{
    if (!h) return;
    if (h_is_root(h)) {
        if (h->boot_history) boot_history_start(h->boot_history, h->version);
        if (h->reload_guard) reload_guard_start(h->reload_guard);
        if (h->keyfilter) keyfilter_start(h->keyfilter);
        if (h->chooser) home_chooser_start(h->chooser);
        start_binds_watch(h);
    }
    if (!h->skip_startup_timers) {
        h->recover_timer = loop_timer_add(h->loop, 0, 0, on_startup_recover, h);
        h->home_mode_timer = loop_timer_add(h->loop, 1500, 0, on_startup_home_mode, h);
        h->boot_script_timer = loop_timer_add(h->loop, 2000, 0, on_startup_boot_script, h);
    }
    watch_life(h);
    watch_power(h);
    watch_foreground(h);
}

void home_stop(Home *h)
{
    if (!h) return;
    clear_trial(h);
    home_clear_wake(h);
    stop_background_setup(h);
    if (h->recover_timer) { loop_timer_cancel(h->loop, h->recover_timer); h->recover_timer = 0; }
    if (h->quit_timer) { loop_timer_cancel(h->loop, h->quit_timer); h->quit_timer = 0; }
    if (h->uninstall_timer) { loop_timer_cancel(h->loop, h->uninstall_timer); h->uninstall_timer = 0; }
    if (h->uninstall_poll_timer) { loop_timer_cancel(h->loop, h->uninstall_poll_timer); h->uninstall_poll_timer = 0; }
    if (h->uninstall_poll_op) { free(h->uninstall_poll_op); h->uninstall_poll_op = NULL; }
    if (h->retry_life_timer) { loop_timer_cancel(h->loop, h->retry_life_timer); h->retry_life_timer = 0; }
    if (h->retry_power_timer) { loop_timer_cancel(h->loop, h->retry_power_timer); h->retry_power_timer = 0; }
    if (h->retry_fg_timer) { loop_timer_cancel(h->loop, h->retry_fg_timer); h->retry_fg_timer = 0; }
    if (h->sub_life) { luna_cancel(h->sub_life); h->sub_life = 0; }
    if (h->sub_power) { luna_cancel(h->sub_power); h->sub_power = 0; }
    if (h->sub_fg) { luna_cancel(h->sub_fg); h->sub_fg = 0; }
    if (h->chooser) home_chooser_stop(h->chooser);
    if (h->keyfilter) keyfilter_stop(h->keyfilter);
    if (h->reload_guard) reload_guard_stop(h->reload_guard);
}

void home_free(Home *h)
{
    if (!h) return;
    home_stop(h);
    while (h->apply_head) { ApplyReq *n = h->apply_head->next; free(h->apply_head); h->apply_head = n; }
    while (h->left_waiters) { LeftWaiter *n = h->left_waiters->next; free(h->left_waiters); h->left_waiters = n; }
    while (h->lg_waiters) { LgEntryWaiter *n = h->lg_waiters->next; free(h->lg_waiters); h->lg_waiters = n; }
    default_home_free(h->default_home);
    home_chooser_free(h->chooser);
    keyfilter_free(h->keyfilter);
    reload_guard_free(h->reload_guard);
    boot_history_free(h->boot_history);
    free(h);
}

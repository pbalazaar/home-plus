/* Home+ native service: Control Center QML overlay over other apps. */
#include "overlay.h"

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "control.h"
#include "js.h"
#include "lang.h"
#include "luna_bus.h"
#include "luna_util.h"
#include "png.h"
#include "service.h"
#include "util.h"

#define OVERLAY_ID "com.github.pbalazaar.homeplus.cc"
#define LUNA_CAPTURE "luna://com.webos.service.capture/executeOneShot"

#define PANEL_X0 0.75
#define PANEL_Y0 0.04
#define PANEL_X1 0.98
#define PANEL_Y1 0.93
#define LUMA_MIN 24.0

#define FRAME_POLL_TIMEOUT_MS 2000
#define FRAMES_MAX_MS         (5 * 60 * 1000)
#define PRELOAD_DELAY_MS      20000
#define PRELOAD_APP_MS        (5 * 60 * 1000)
#define PANEL_INSTALL_MS      60000 /* from one try to install the panel's window to the next */
#define PANEL_FAILURES        2     /* so many in a row, and the keys are LG's until the service starts again */
#define WEB_OPENED_MS         15000 /* a page's first opening since the TV started took 7 to 8 s on a 43NU8E */
#define WEB_REOPEN_MS         400   /* (an app takes longer to go) */
#define REOPEN_MS             150   /* a window that had no panel left goes first */
#define MAX_RETRY_STEPS       16

static const char *const DEFAULT_HOME_TARGETS[] = {
    "recents", "accessibility", "settings", "general", "accounts", "about", "updates"
};
#define NDEFAULT_HOME_TARGETS ((int)(sizeof DEFAULT_HOME_TARGETS / sizeof DEFAULT_HOME_TARGETS[0]))

/* ------------------------------------------------------------------ internal types */

typedef struct FrameWaiter {
    uint64_t id;
    Overlay *ov;
    OverlayJsonCb cb;
    void *ctx;
    LoopTimerId timer;
    struct FrameWaiter *next;
} FrameWaiter;

typedef enum {
    CAP_SHOT = 0,
    CAP_DROP_DIR
} CapKind;

typedef struct CapItem CapItem;
typedef int (*CapGoFn)(void *ctx);
typedef void (*CapDoneFn)(const char *file, const cJSON *reply, int timed_out, void *ctx);

struct CapItem {
    CapKind kind;
    char path[1200]; /* capture file path for CAP_SHOT, directory path for CAP_DROP_DIR */
    char method[16]; /* "DISPLAY" or "VIDEO" */
    CapGoFn go;
    CapDoneFn done;
    void *ctx;
    Overlay *ov;
    LoopTimerId timeout_timer;
    int timed_out;
    CapItem *next;
};

typedef struct FramesSession FramesSession;

typedef struct SnapshotTrack {
    int done;
    char result[128];
    int refcount;
    FramesSession *waiting;
} SnapshotTrack;

typedef enum {
    FS_WAIT_SNAP = 0,
    FS_WAIT_PAUSE,
    FS_NAP,
    FS_WAIT_GRAB,
    FS_DONE
} FsState;

struct FramesSession {
    Overlay *ov;
    uint64_t gen;
    char dir[1024];
    SnapshotTrack *snap; /* optional DISPLAY snapshot tracker */
    int64_t until_ms;
    int video;
    int blur;
    int paused;
    int paused_at;
    int n;
    int64_t wait_ms;
    int same;            /* frames in a row the same as the one on show */
    int none;
    int slow;
    FsState state;
    LoopTimerId nap_timer;
    FramesSession *next;
};

struct Overlay {
    int refcount;
    int alive;
    OverlayOpts opts;

    char app_dir[1024];
    char overlay_qml[1100];
    char panel_app[1100], panel_ipk[1100]; /* webOS 26's window for the panel: its installed app's appinfo.json, its package in ours */
    int64_t panel_install_ms;              /* when that was last asked for */
    int64_t page_ms;                       /* when its page was asked for, in this opening */
    LoopTimerId warm_timer;                /* set while the page is read ahead (warm_up()) */
    int panel_failures;                    /* in a row: it was launched and never showed */
    char native_id[128];
    char app_mgr[128];
    char token[128];
    char frames_in[1024];

    char **settings_apps;
    int settings_apps_count;
    char **home_targets;
    int home_targets_count;

    int opened_timeout_ms, opened_timeout_set;
    int home_chooser_close_ms;
    int home_chooser_exit_delay_ms;
    int capture_timeout_ms;
    int64_t capture_ms;
    int retry_ms[MAX_RETRY_STEPS];
    int nretry_ms;

    /* Overlay lifecycle state */
    int overlay_open;
    int overlay_shown;
    int overlay_fallback_sent;
    LoopTimerId overlay_opened_timer;
    uint64_t overlay_opened_timer_gen;

    int hc_pending;
    int hc_flushed;
    LoopTimerId hc_timer;
    LoopTimerId hc_delay_timer;

    uint64_t overlay_gen;
    uint64_t overlay_launch_gen;
    uint64_t overlay_opened_gen;
    uint64_t overlay_closed_gen;
    uint64_t overlay_failed_gen;
    int overlay_busy;
    int64_t overlay_asked_ms;
    int64_t overlay_launch_ms; /* when the compositor was asked for it */

    /* The TV's own state, for a panel that opened with the last one known: the answer to its "opened" */
    uint64_t fresh_gen;        /* the opening it's on its way for; 0: none is */
    cJSON *fresh;              /* in before the panel asked */
    OverlayJsonCb fresh_cb;    /* the panel asked before it was in */
    void *fresh_ctx;

    /* A key pressed again, asked of the panel on show: opened anew should it have gone */
    int64_t again_ms;
    char again_list[32];
    LoopTimerId reopen_timer;
    char **overlay_inputs;
    int overlay_inputs_count;
    char overlay_list[32];
    char overlay_frames[1024];
    LoopTimerId preload_timer;
    int preload_delay_ms, preload_app_ms, preload_due;

    /* Frame change notifications & long-poll waiters */
    uint64_t frame_n;
    int frame_picture;
    uint64_t next_wait_id;
    FrameWaiter *waiters;

    /* Serialized capture queue */
    int cap_inflight;
    int64_t capture_at;
    uint64_t capture_n;
    CapItem *cap_head;
    CapItem *cap_tail;

    /* Last shown frame (dedupe identical consecutive captures) */
    char shown_dir[1024];
    uint8_t *shown_bytes;
    size_t shown_len;

    /* Serialized framesLoop sessions */
    int frame_blur;
    FramesSession *fs_active;
    FramesSession *fs_queue_head;
    FramesSession *fs_queue_tail;

    /* Cached QML texts for overlayWords */
    char overlay_texts_of[1300];
    char **overlay_texts;
    int overlay_texts_count;
};

/* ------------------------------------------------------------------ utilities */

static void ov_ref(Overlay *ov)
{
    if (ov) ov->refcount++;
}

static void clear_shown(Overlay *ov)
{
    ov->shown_dir[0] = '\0';
    free(ov->shown_bytes);
    ov->shown_bytes = NULL;
    ov->shown_len = 0;
}

static void free_str_array(char **arr, int n)
{
    if (!arr) return;
    for (int i = 0; i < n; i++) free(arr[i]);
    free(arr);
}

static int str_in_list(char *const *list, int n, const char *s)
{
    if (!list || !s) return 0;
    for (int i = 0; i < n; i++) {
        if (strcmp(list[i], s) == 0) return 1;
    }
    return 0;
}

static void ov_unref(Overlay *ov)
{
    if (!ov) return;
    if (--ov->refcount > 0) return;
    clear_shown(ov);
    free_str_array(ov->settings_apps, ov->settings_apps_count);
    free_str_array(ov->home_targets, ov->home_targets_count);
    free_str_array(ov->overlay_inputs, ov->overlay_inputs_count);
    lang_free_texts(ov->overlay_texts, ov->overlay_texts_count);
    free(ov);
}

static int luna_not_false(const cJSON *r)
{
    return r && cJSON_IsObject(r) && !cJSON_IsFalse(cJSON_GetObjectItemCaseSensitive(r, "returnValue"));
}

static int is_uninstalling_now(const Overlay *ov)
{
    return ov->opts.is_uninstalling ? ov->opts.is_uninstalling(ov->opts.ctx) : 0;
}

/* webOS 26's compositor runs no QML of ours, but shows an app's window of the type "overlay" over what plays. So there the
 * panel is a web page of the service's (native/panel/panel.html, served by api.c) in a small app's window: PANEL_ID, whose
 * package is in Home+'s. The state, the key pressed again and what the panel says go the same way as the QML one's. */
static int is_web(const Overlay *ov)
{
    return ov->opts.web_panel && ov->opts.web_panel(ov->opts.ctx);
}

static void close_panel(const Overlay *ov)
{
    int web = is_web(ov);
    char uri[256];
    snprintf(uri, sizeof uri, "%s/closeByAppId", web ? ov->app_mgr : LUNA_SYSUI);
    cJSON *p = cJSON_CreateObject();
    cJSON_AddStringToObject(p, web ? "id" : "appId", web ? PANEL_ID : OVERLAY_ID);
    (void)luna_call_obj(uri, p, 0, NULL, NULL);
    cJSON_Delete(p);
}

/* Launches the panel with params, which it takes (main_url: the QML one's file) */
static void launch_panel(const Overlay *ov, const char *main_url, cJSON *params, void (*cb)(const cJSON *, void *), void *ctx)
{
    int web = is_web(ov);
    char uri[256];
    snprintf(uri, sizeof uri, "%s/launch", web ? ov->app_mgr : LUNA_SYSUI);
    cJSON *launch = cJSON_CreateObject();
    cJSON_AddStringToObject(launch, web ? "id" : "appId", web ? PANEL_ID : OVERLAY_ID);
    if (!web) {
        cJSON_AddStringToObject(launch, "main", main_url);
        cJSON_AddStringToObject(launch, "windowType", "_WEBOS_SYSTEM_UI_TYPE_OVERLAY");
        cJSON_AddStringToObject(launch, "defaultWindowType", "overlay");
    }
    cJSON_AddItemToObject(launch, "params", params);
    luna_ask(uri, launch, cb, ctx);
    cJSON_Delete(launch);
}

static void on_panel_install(const cJSON *r, void *ctx)
{
    (void)ctx;
    log_msg("control center overlay: its window's app: %s", luna_not_false(r) ? "installing" : luna_error(r, "the TV didn't install it"));
}

/* Installs the window's app if it isn't there, asking once in a while at most */
static void install_panel(Overlay *ov)
{
    if (is_uninstalling_now(ov) || !is_root() || access(ov->panel_app, F_OK) == 0 || access(ov->panel_ipk, F_OK) != 0) return;
    if (ov->panel_install_ms && monotonic_ms() - ov->panel_install_ms < PANEL_INSTALL_MS) return;
    ov->panel_install_ms = monotonic_ms();
    cJSON *p = cJSON_CreateObject();
    cJSON_AddStringToObject(p, "id", "com.ares.defaultName");
    cJSON_AddStringToObject(p, "ipkUrl", ov->panel_ipk);
    luna_ask("luna://com.webos.appInstallService/dev/install", p, on_panel_install, NULL);
    cJSON_Delete(p);
}

static int default_wants_frames(const cJSON *prefs)
{
    return !(js_yes(js_get(prefs, "reduceTransparency")) || js_yes(js_get(prefs, "highContrast")));
}

static int check_wants_frames(const Overlay *ov, const cJSON *prefs)
{
    if (is_web(ov)) return 0; /* (its page shows none) */
    if (ov->opts.wants_frames) return ov->opts.wants_frames(prefs, ov->opts.ctx) ? 1 : 0;
    return default_wants_frames(prefs);
}

static cJSON *build_state_for_prefs(const Overlay *ov, const cJSON *prefs)
{
    if (ov->opts.state_for_prefs) {
        cJSON *o = ov->opts.state_for_prefs(prefs, ov->opts.ctx);
        if (o && cJSON_IsObject(o)) return o;
        cJSON_Delete(o);
    }
    cJSON *o = cJSON_CreateObject();
    cJSON_AddBoolToObject(o, "clock24", js_yes(js_get(prefs, "clock24")));
    cJSON_AddBoolToObject(o, "reduceMotion", js_yes(js_get(prefs, "reduceMotion")));
    cJSON_AddBoolToObject(o, "reduceTransparency", js_yes(js_get(prefs, "reduceTransparency")));
    cJSON_AddBoolToObject(o, "sounds", !(prefs && cJSON_IsFalse(cJSON_GetObjectItemCaseSensitive(prefs, "sounds"))));
    return o;
}

static cJSON *ov_read_config(const Overlay *ov)
{
    cJSON *cfg = ov->opts.read_config ? ov->opts.read_config(ov->opts.ctx) : config_read();
    if (!cfg || !cJSON_IsObject(cfg)) {
        cJSON_Delete(cfg);
        return cJSON_CreateObject();
    }
    return cfg;
}

static void to_base36(uint64_t v, char *buf, size_t cap)
{
    static const char digits[] = "0123456789abcdefghijklmnopqrstuvwxyz";
    char tmp[32];
    int n = 0;
    if (v == 0) {
        tmp[n++] = '0';
    } else {
        while (v > 0 && n < (int)sizeof tmp - 1) {
            tmp[n++] = digits[v % 36];
            v /= 36;
        }
    }
    size_t pos = 0;
    for (int i = n - 1; i >= 0 && pos + 1 < cap; i--) buf[pos++] = tmp[i];
    buf[pos] = '\0';
}

/* Matches JS encodeURI() for file:// paths. */
static char *encode_uri_path(const char *s)
{
    if (!s) return strdup("");
    StrBuf sb;
    sb_init(&sb);
    for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
        unsigned char c = *p;
        int keep = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9')
                   || strchr("-_.!~*'();/?:@&=+$,#", (int)c) != NULL;
        if (keep) sb_putc(&sb, (char)c);
        else sb_printf(&sb, "%%%02X", c);
    }
    return sb_take(&sb);
}

static int make_frames_dir(const Overlay *ov, char *out, size_t cap)
{
    int n = snprintf(out, cap, "%s/homeplus-cc-XXXXXX", ov->frames_in);
    if (n < 0 || (size_t)n >= cap) return -1;
    if (!mkdtemp(out)) return -1;
    return 0;
}

static void format_frame_url(const char *dir, char *out, size_t cap)
{
    if (!out || cap == 0) return;
    if (!dir || !dir[0]) {
        out[0] = '\0';
        return;
    }
    snprintf(out, cap, "file://%s/frame.png", dir);
}

static void clear_opened_timer(Overlay *ov)
{
    if (ov->overlay_opened_timer) {
        loop_timer_cancel(ov->opts.loop, ov->overlay_opened_timer);
        ov->overlay_opened_timer = 0;
    }
}

/* ------------------------------------------------------------------ QML symlink & words */

static int64_t stat_mtime_ms(const struct stat *st)
{
#if defined(__APPLE__)
    return (int64_t)st->st_mtimespec.tv_sec * 1000 + (int64_t)(st->st_mtimespec.tv_nsec / 1000000);
#else
    return (int64_t)st->st_mtim.tv_sec * 1000 + (int64_t)(st->st_mtim.tv_nsec / 1000000);
#endif
}

static int overlay_main_url(Overlay *ov, char *out, size_t cap, char *err, size_t err_cap)
{
    char qml_dir[1100];
    snprintf(qml_dir, sizeof qml_dir, "%s/qml", ov->app_dir);

    DIR *d = opendir(qml_dir);
    if (!d) {
        if (err) snprintf(err, err_cap, "can't read qml dir: %s", strerror(errno));
        return -1;
    }
    int64_t max_t = 0;
    struct dirent *ent;
    while ((ent = readdir(d)) != NULL) {
        size_t len = strlen(ent->d_name);
        if (len < 4 || strcmp(ent->d_name + len - 4, ".qml") != 0) continue;
        char full[1400];
        snprintf(full, sizeof full, "%s/%s", qml_dir, ent->d_name);
        struct stat st;
        if (stat(full, &st) == 0) {
            int64_t ms = stat_mtime_ms(&st);
            if (ms > max_t) max_t = ms;
        }
    }
    closedir(d);

    char b36[32];
    to_base36(max_t > 0 ? (uint64_t)max_t : 0, b36, sizeof b36);
    char link_name[64];
    snprintf(link_name, sizeof link_name, "qml-%s", b36);

    /* Older versions' links go (only what reads as a link: never a file or a folder of such a name). */
    DIR *ad = opendir(ov->app_dir);
    if (ad) {
        while ((ent = readdir(ad)) != NULL) {
            char to[8];
            if (strncmp(ent->d_name, "qml-", 4) != 0 || strcmp(ent->d_name, link_name) == 0) continue;
            if (readlinkat(dirfd(ad), ent->d_name, to, sizeof to) >= 0) (void)unlinkat(dirfd(ad), ent->d_name, 0);
        }
        closedir(ad);
    }

    char link_path[1200];
    snprintf(link_path, sizeof link_path, "%s/%s", ov->app_dir, link_name);
    if (symlink("qml", link_path) < 0 && errno != EEXIST) {
        if (err) snprintf(err, err_cap, "symlink failed: %s", strerror(errno));
        return -1;
    }

    snprintf(out, cap, "file://%s/%s/ControlCenter.qml", ov->app_dir, link_name);
    return 0;
}

static cJSON *overlay_words(Overlay *ov, const char *main_url)
{
    if (strcmp(lang_tag(), "en") == 0) return NULL;
    if (strcmp(ov->overlay_texts_of, main_url) != 0) {
        lang_free_texts(ov->overlay_texts, ov->overlay_texts_count);
        ov->overlay_texts = NULL;
        ov->overlay_texts_count = 0;
        char qml_dir[1100];
        snprintf(qml_dir, sizeof qml_dir, "%s/qml", ov->app_dir);
        (void)lang_qml_texts(qml_dir, &ov->overlay_texts, &ov->overlay_texts_count);
        snprintf(ov->overlay_texts_of, sizeof ov->overlay_texts_of, "%s", main_url);
    }
    return lang_words_json((const char *const *)ov->overlay_texts, ov->overlay_texts_count);
}

/* ------------------------------------------------------------------ Home Chooser deferral */

static void cancel_pending_home_chooser(Overlay *ov)
{
    if (!ov->hc_pending) return;
    if (ov->hc_timer) { loop_timer_cancel(ov->opts.loop, ov->hc_timer); ov->hc_timer = 0; }
    if (ov->hc_delay_timer) { loop_timer_cancel(ov->opts.loop, ov->hc_delay_timer); ov->hc_delay_timer = 0; }
    ov->hc_pending = 0;
    ov->hc_flushed = 0;
}

static void on_hc_request_done(const char *err, void *ctx)
{
    (void)ctx;
    if (err) log_msg("Home Chooser: %s", err);
}

static void run_pending_home_chooser(Overlay *ov)
{
    if (!ov->alive || is_uninstalling_now(ov)) return;
    if (ov->opts.hc_request) {
        ov->opts.hc_request(ov->native_id, ov->opts.ctx, on_hc_request_done, NULL);
    }
}

static void on_hc_safety_timer(Loop *loop, void *ctx)
{
    (void)loop;
    Overlay *ov = ctx;
    ov->hc_timer = 0;
    if (!ov->hc_pending) return;
    ov->hc_pending = 0;
    ov->hc_flushed = 0;
    log_msg("Home Chooser: overlay close event missed; closing overlay and asking Home Chooser");
    overlay_close(ov);
    run_pending_home_chooser(ov);
}

static void on_hc_exit_delay(Loop *loop, void *ctx)
{
    (void)loop;
    Overlay *ov = ctx;
    ov->hc_delay_timer = 0;
    if (!ov->hc_pending) return;
    ov->hc_pending = 0;
    ov->hc_flushed = 0;
    run_pending_home_chooser(ov);
}

int overlay_defer_home_chooser(Overlay *ov, char *err, size_t err_cap)
{
    if (!ov || !ov->alive) {
        if (err) snprintf(err, err_cap, "overlay closed");
        return -1;
    }
    int inst = ov->opts.hc_installed ? ov->opts.hc_installed(ov->opts.ctx) : 0;
    if (!inst) {
        if (err) snprintf(err, err_cap, "%s", tn("Home Chooser isn't installed"));
        return -1;
    }
    cancel_pending_home_chooser(ov);
    ov->hc_pending = 1;
    ov->hc_flushed = 0;
    ov->hc_timer = loop_timer_add(ov->opts.loop, ov->home_chooser_close_ms, 0, on_hc_safety_timer, ov);
    return 0;
}

static void flush_pending_home_chooser(Overlay *ov)
{
    if (!ov->hc_pending || ov->hc_flushed) return;
    ov->hc_flushed = 1;
    if (ov->hc_timer) { loop_timer_cancel(ov->opts.loop, ov->hc_timer); ov->hc_timer = 0; }
    ov->hc_delay_timer = loop_timer_add(ov->opts.loop, ov->home_chooser_exit_delay_ms, 0, on_hc_exit_delay, ov);
}

/* ------------------------------------------------------------------ frame waiters */

static cJSON *make_frame_reply(const Overlay *ov)
{
    cJSON *r = cJSON_CreateObject();
    cJSON_AddTrueToObject(r, "returnValue");
    cJSON_AddNumberToObject(r, "n", (double)ov->frame_n);
    cJSON_AddBoolToObject(r, "picture", ov->frame_picture != 0);
    return r;
}

static void waiter_answer(FrameWaiter *w)
{
    Overlay *ov = w->ov;
    /* Unlink w from ov->waiters. */
    FrameWaiter **pp = &ov->waiters;
    while (*pp) {
        if (*pp == w) { *pp = w->next; break; }
        pp = &(*pp)->next;
    }
    if (w->timer) {
        loop_timer_cancel(ov->opts.loop, w->timer);
        w->timer = 0;
    }
    OverlayJsonCb cb = w->cb;
    void *ctx = w->ctx;
    free(w);
    if (cb) cb(make_frame_reply(ov), NULL, ctx);
}

static void on_waiter_timeout(Loop *loop, void *ctx)
{
    (void)loop;
    FrameWaiter *w = ctx;
    w->timer = 0;
    waiter_answer(w);
}

static void frame_changed(Overlay *ov, int picture)
{
    ov->frame_n++;
    ov->frame_picture = picture ? 1 : 0;
    /* those waiting now, in the order they asked: one added while they're answered waits for the next */
    uint64_t last = ov->next_wait_id;
    while (ov->waiters && ov->waiters->id <= last) waiter_answer(ov->waiters);
}

static uint64_t next_frame_wait(Overlay *ov, double after, OverlayJsonCb cb, void *ctx)
{
    if ((double)ov->frame_n > after) {
        if (cb) cb(make_frame_reply(ov), NULL, ctx);
        return 0;
    }
    FrameWaiter *w = calloc(1, sizeof *w);
    if (!w) {
        if (cb) cb(NULL, "out of memory", ctx);
        return 0;
    }
    uint64_t id = ++ov->next_wait_id;
    if (id == 0) id = ++ov->next_wait_id;
    w->id = id;
    w->ov = ov;
    w->cb = cb;
    w->ctx = ctx;
    FrameWaiter **tail = &ov->waiters;
    while (*tail) tail = &(*tail)->next;
    *tail = w;
    w->timer = loop_timer_add(ov->opts.loop, FRAME_POLL_TIMEOUT_MS, 0, on_waiter_timeout, w);
    return id;
}

void overlay_cancel_wait(Overlay *ov, uint64_t wait_id)
{
    if (!ov || wait_id == 0) return;
    FrameWaiter **pp = &ov->waiters;
    while (*pp) {
        if ((*pp)->id == wait_id) {
            FrameWaiter *w = *pp;
            *pp = w->next;
            if (w->timer) loop_timer_cancel(ov->opts.loop, w->timer);
            free(w);
            return;
        }
        pp = &(*pp)->next;
    }
}

/* ------------------------------------------------------------------ serialized capture queue */

static void cap_pump(Overlay *ov);

static void on_cap_timeout(Loop *loop, void *ctx)
{
    (void)loop;
    CapItem *item = ctx;
    item->timeout_timer = 0;
    item->timed_out = 1;
    /* Notify caller that capture timed out; keep cap_inflight = 1 until Luna actually answers! */
    CapDoneFn done = item->done;
    void *cb_ctx = item->ctx;
    item->done = NULL;
    if (done) done(item->path, NULL, 1, cb_ctx);
}

static void on_cap_luna_reply(const cJSON *r, void *ctx)
{
    CapItem *item = ctx;
    Overlay *ov = item->ov;
    if (item->timeout_timer) {
        loop_timer_cancel(ov->opts.loop, item->timeout_timer);
        item->timeout_timer = 0;
    }
    ov->cap_inflight = 0;

    if (item->timed_out) {
        /* Given up on earlier: delete whatever the TV eventually wrote. */
        (void)unlink(item->path);
    } else if (item->done) {
        item->done(item->path, r, 0, item->ctx);
    }
    free(item);
    cap_pump(ov);
    ov_unref(ov);
}

static void cap_pump(Overlay *ov)
{
    while (!ov->cap_inflight && ov->cap_head) {
        CapItem *item = ov->cap_head;
        ov->cap_head = item->next;
        if (!ov->cap_head) ov->cap_tail = NULL;

        if (item->kind == CAP_DROP_DIR) {
            (void)rm_rf(item->path);
            free(item);
            continue;
        }

        /* CAP_SHOT */
        if (!ov->alive || (item->go && !item->go(item->ctx))) {
            cJSON *nt = cJSON_CreateObject();
            cJSON_AddFalseToObject(nt, "returnValue");
            cJSON_AddStringToObject(nt, "errorText", "not taken");
            if (item->done) item->done(item->path, nt, 0, item->ctx);
            cJSON_Delete(nt);
            free(item);
            continue;
        }

        ov->cap_inflight = 1;
        ov->capture_at = monotonic_ms();
        ov_ref(ov);

        item->timeout_timer = loop_timer_add(ov->opts.loop, ov->capture_timeout_ms, 0, on_cap_timeout, item);

        cJSON *p = cJSON_CreateObject();
        cJSON_AddStringToObject(p, "path", item->path);
        cJSON_AddStringToObject(p, "method", item->method);
        cJSON_AddStringToObject(p, "format", "PNG");
        cJSON_AddNumberToObject(p, "width", 96);
        cJSON_AddNumberToObject(p, "height", 54);
        luna_ask(LUNA_CAPTURE, p, on_cap_luna_reply, item);
        cJSON_Delete(p);
    }
}

static void cap_enqueue(Overlay *ov, CapItem *item)
{
    item->next = NULL;
    if (ov->cap_tail) ov->cap_tail->next = item;
    else ov->cap_head = item;
    ov->cap_tail = item;
    cap_pump(ov);
}

static void drop_frames(Overlay *ov, const char *dir)
{
    if (!ov || !dir || !dir[0]) return;
    CapItem *item = calloc(1, sizeof *item);
    if (!item) { (void)rm_rf(dir); return; }
    item->kind = CAP_DROP_DIR;
    snprintf(item->path, sizeof item->path, "%s", dir);
    item->ov = ov;
    cap_enqueue(ov, item);
}

/* ------------------------------------------------------------------ grab() */

typedef void (*GrabResultCb)(const char *status, void *ctx);

typedef struct {
    Overlay *ov;
    char dir[1024];
    CapGoFn go;
    CapGoFn live;
    GrabResultCb cb;
    void *ctx;
} GrabJob;

static int grab_go_proxy(void *ctx)
{
    GrabJob *g = ctx;
    return g->go ? g->go(g->ctx) : 1;
}

static void on_grab_cap_done(const char *file, const cJSON *r, int timed_out, void *ctx)
{
    GrabJob *g = ctx;
    Overlay *ov = g->ov;
    char status[160];
    int keep_file = 0;

    if (timed_out) {
        /* what it has written so far goes now, and whatever it writes later once it answers */
        snprintf(status, sizeof status, "no answer");
    } else if (!r || !cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(r, "returnValue"))) {
        snprintf(status, sizeof status, "%s", luna_error(r, "no answer"));
    } else if (g->live && !g->live(g->ctx)) {
        snprintf(status, sizeof status, "too late");
    } else {
        size_t len = 0;
        char *raw = read_file_all(file, 4 * 1024 * 1024, &len);
        if (!raw) {
            if (errno == ENOENT) snprintf(status, sizeof status, "ENOENT: no such file or directory, open '%s'", file);
            else snprintf(status, sizeof status, "%s", strerror(errno));
        } else if (ov->shown_bytes && strcmp(ov->shown_dir, g->dir) == 0 &&
                   ov->shown_len == len && memcmp(ov->shown_bytes, raw, len) == 0) {
            free(raw);
            snprintf(status, sizeof status, "same");
        } else {
            double luma = 0.0;
            char perr[128] = { 0 };
            if (png_brightness_roi((const uint8_t *)raw, len, PANEL_X0, PANEL_Y0, PANEL_X1, PANEL_Y1,
                                   &luma, perr, sizeof perr) < 0) {
                free(raw);
                snprintf(status, sizeof status, "%s", perr[0] ? perr : "invalid png");
            } else if (luma < LUMA_MIN) {
                free(raw);
                snprintf(status, sizeof status, "dark");
            } else {
                char dst[1200];
                snprintf(dst, sizeof dst, "%s/frame.png", g->dir);
                if (rename(file, dst) < 0) {
                    free(raw);
                    snprintf(status, sizeof status, "rename failed");
                } else {
                    keep_file = 1;
                    free(ov->shown_bytes);
                    ov->shown_bytes = (uint8_t *)raw;
                    ov->shown_len = len;
                    snprintf(ov->shown_dir, sizeof ov->shown_dir, "%s", g->dir);
                    frame_changed(ov, 1);
                    snprintf(status, sizeof status, "picture");
                }
            }
        }
    }

    if (!keep_file && file && file[0]) (void)unlink(file);

    GrabResultCb cb = g->cb;
    void *cb_ctx = g->ctx;
    ov_unref(ov);
    free(g);
    if (cb) cb(status, cb_ctx);
}

static void start_grab(Overlay *ov, const char *dir, const char *method,
                       CapGoFn go, CapGoFn live, GrabResultCb cb, void *ctx)
{
    GrabJob *g = calloc(1, sizeof *g);
    CapItem *item = calloc(1, sizeof *item);
    if (!g || !item) {
        free(g);
        free(item);
        if (cb) cb("out of memory", ctx);
        return;
    }
    ov_ref(ov);
    g->ov = ov;
    snprintf(g->dir, sizeof g->dir, "%s", dir);
    g->go = go;
    g->live = live;
    g->cb = cb;
    g->ctx = ctx;

    item->kind = CAP_SHOT;
    snprintf(item->path, sizeof item->path, "%s/capture-%llu.png", dir,
             (unsigned long long)(++ov->capture_n));
    snprintf(item->method, sizeof item->method, "%s", method);
    item->go = grab_go_proxy;
    item->done = on_grab_cap_done;
    item->ctx = g;
    item->ov = ov;
    cap_enqueue(ov, item);
}

/* ------------------------------------------------------------------ FramesSession loop */

static void snap_unref(SnapshotTrack *s)
{
    if (!s) return;
    if (--s->refcount <= 0) free(s);
}

static int session_live(const FramesSession *s)
{
    return s && s->ov->alive && s->ov->overlay_open && s->gen == s->ov->overlay_gen;
}

static void fs_advance(FramesSession *s);
static void fs_wait(FramesSession *s);
static void fs_try(FramesSession *s);
static void fs_pump_queue(Overlay *ov);

static void fs_finally(FramesSession *s)
{
    Overlay *ov = s->ov;
    s->state = FS_DONE;
    if (s->nap_timer) {
        loop_timer_cancel(ov->opts.loop, s->nap_timer);
        s->nap_timer = 0;
    }
    if (s->paused && ov->opts.pic_resume) {
        ov->opts.pic_resume(ov->opts.pic_ctx);
        s->paused = 0;
    }
    if (s->gen == ov->overlay_gen && ov->alive) {
        frame_changed(ov, 0);
    }
    if (ov->shown_dir[0] && strcmp(ov->shown_dir, s->dir) == 0) {
        clear_shown(ov);
    }
    drop_frames(ov, s->dir);
    if (s->snap) {
        if (s->snap->waiting == s) s->snap->waiting = NULL;
        snap_unref(s->snap);
        s->snap = NULL;
    }
    if (ov->fs_active == s) ov->fs_active = NULL;
    free(s);
    fs_pump_queue(ov);
    ov_unref(ov);
}

static void on_fs_nap(Loop *loop, void *ctx)
{
    (void)loop;
    FramesSession *s = ctx;
    s->nap_timer = 0;
    fs_try(s);
}

static void on_fs_paused(int ok, void *ctx)
{
    FramesSession *s = ctx;
    s->paused = ok ? 1 : 0;
    fs_wait(s);
}

static int fs_grab_live(void *ctx)
{
    FramesSession *s = ctx;
    return session_live(s);
}

/* A picture that stays as it is (a paused video, a menu) is looked at less and less often, till it changes */
static int64_t still_wait(int same)
{
    return same < 4 ? 0 : same < 8 ? 250 : same < 12 ? 500 : 1000;
}

static void on_fs_grab_done(const char *got, void *ctx)
{
    FramesSession *s = ctx;
    Overlay *ov = s->ov;
    if (!session_live(s)) {
        fs_finally(s);
        return;
    }
    if (s->n == 0) {
        log_msg("control center frames: the screen %s - the video %s%s",
                s->snap ? s->snap->result : "not taken",
                got ? got : "no answer",
                s->paused ? " (PicCap paused)" : "");
    }
    if (got && (strcmp(got, "picture") == 0 || strcmp(got, "same") == 0)) {
        s->video = 1;
        s->same = strcmp(got, "same") == 0 ? s->same + 1 : 0;
        s->wait_ms = still_wait(s->same);
        s->none = 0;
        s->slow = 0;
        s->n++;
        fs_advance(s);
        return;
    }

    if (s->video) {
        char fp[1200];
        snprintf(fp, sizeof fp, "%s/frame.png", s->dir);
        (void)unlink(fp);
        clear_shown(ov);
        frame_changed(ov, 0);
        s->video = 0;
    }
    s->same = 0;
    s->none++;
    if ((got && strcmp(got, "dark") == 0 && s->none <= 3) || (s->paused && s->n - s->paused_at < 10)) {
        s->wait_ms = 150;
    } else {
        int idx = s->slow < ov->nretry_ms ? s->slow : ov->nretry_ms - 1;
        s->slow++;
        s->wait_ms = ov->retry_ms[idx];
    }
    s->n++;
    fs_advance(s);
}

/* the wait is over (or cut short: closed, or something else to do): a frame of the video */
static void fs_try(FramesSession *s)
{
    Overlay *ov = s->ov;
    if (!session_live(s) || monotonic_ms() > s->until_ms) {
        fs_finally(s);
        return;
    }
    s->state = FS_WAIT_GRAB;
    start_grab(ov, s->dir, "VIDEO", fs_grab_live, fs_grab_live, on_fs_grab_done, s);
}

/* until the next try is due: the TV's pace, or longer after tries with no picture */
static void fs_wait(FramesSession *s)
{
    Overlay *ov = s->ov;
    int64_t rate = ov->capture_at + ov->capture_ms - monotonic_ms();
    int64_t delay = s->wait_ms > rate ? s->wait_ms : rate;
    if (delay > 0 && session_live(s) && s->blur == ov->frame_blur) {
        s->state = FS_NAP;
        s->nap_timer = loop_timer_add(ov->opts.loop, delay, 0, on_fs_nap, s);
        return;
    }
    fs_try(s);
}

/* the top of a turn: Blur Over Video as it is now (it can change in the panel's Settings), then the wait */
static void fs_advance(FramesSession *s)
{
    Overlay *ov = s->ov;
    if (s->blur != ov->frame_blur && session_live(s)) {
        s->blur = ov->frame_blur;
        s->paused_at = s->n;
        s->wait_ms = 0;
        if (s->blur && ov->opts.pic_pause) {
            s->state = FS_WAIT_PAUSE;
            ov->opts.pic_pause(ov->opts.pic_ctx, on_fs_paused, s);
            return;
        }
        if (s->paused && ov->opts.pic_resume) {
            ov->opts.pic_resume(ov->opts.pic_ctx);
            s->paused = 0;
        }
    }
    fs_wait(s);
}

static void fs_start_session(FramesSession *s)
{
    s->ov->fs_active = s;
    s->until_ms = monotonic_ms() + FRAMES_MAX_MS; /* in case it's never said to have closed */
    if (s->snap && !s->snap->done) {
        s->state = FS_WAIT_SNAP;
        s->snap->waiting = s;
        return;
    }
    s->state = FS_NAP;
    fs_advance(s);
}

static void fs_pump_queue(Overlay *ov)
{
    if (ov->fs_active || !ov->fs_queue_head) return;
    FramesSession *s = ov->fs_queue_head;
    ov->fs_queue_head = s->next;
    if (!ov->fs_queue_head) ov->fs_queue_tail = NULL;
    s->next = NULL;
    fs_start_session(s);
}

static void fs_enqueue(Overlay *ov, uint64_t gen, const char *dir, SnapshotTrack *snap)
{
    FramesSession *s = calloc(1, sizeof *s);
    if (!s) {
        snap_unref(snap);
        drop_frames(ov, dir);
        return;
    }
    ov_ref(ov);
    s->ov = ov;
    s->gen = gen;
    snprintf(s->dir, sizeof s->dir, "%s", dir);
    s->snap = snap; /* takes caller's ref */
    if (ov->fs_queue_tail) ov->fs_queue_tail->next = s;
    else ov->fs_queue_head = s;
    ov->fs_queue_tail = s;
    fs_pump_queue(ov);
}

static void fs_wakeup(Overlay *ov)
{
    FramesSession *s = ov->fs_active;
    if (!s) return;
    if (s->state == FS_NAP && s->nap_timer) {
        loop_timer_cancel(ov->opts.loop, s->nap_timer);
        s->nap_timer = 0;
        fs_try(s);
    }
}

/* ------------------------------------------------------------------ open() */

static void clear_reopen_timer(Overlay *ov)
{
    if (ov->reopen_timer) loop_timer_cancel(ov->opts.loop, ov->reopen_timer);
    ov->reopen_timer = 0;
}

typedef struct {
    Overlay *ov;
    uint64_t gen;
    int closing;
    int asked;
    int opened;
    int over;
    char frames[1024];
    cJSON *prefs;
    SnapshotTrack *snap;
    OverlayBoolCb cb;
    void *cb_ctx;
    int refcount;
} OpenJob;

static void open_job_unref(OpenJob *j)
{
    if (!j) return;
    if (--j->refcount > 0) return;
    cJSON_Delete(j->prefs);
    snap_unref(j->snap);
    ov_unref(j->ov);
    free(j);
}

static int open_live(const OpenJob *j)
{
    return j->ov->alive && j->gen == j->ov->overlay_gen && !j->over && (!j->opened || j->ov->overlay_open);
}

static int open_snap_go(void *ctx)
{
    OpenJob *j = ctx;
    return open_live(j) && !j->asked;
}

static int open_snap_live(void *ctx)
{
    OpenJob *j = ctx;
    return open_live(j);
}

static void on_open_snap_done(const char *status, void *ctx)
{
    OpenJob *j = ctx;
    if (j->snap) {
        j->snap->done = 1;
        snprintf(j->snap->result, sizeof j->snap->result, "%s", status ? status : "no answer");
        if (j->snap->waiting) {
            FramesSession *fs = j->snap->waiting;
            j->snap->waiting = NULL;
            fs->state = FS_NAP;
            fs_advance(fs);
        }
    }
    open_job_unref(j);
}

static void on_fallback_done(const char *err, void *ctx)
{
    (void)ctx;
    if (err) log_msg("control center overlay fallback failed: %s", err);
}

static void trigger_fallback(Overlay *ov)
{
    if (strcmp(ov->overlay_list, "inputs") == 0) {
        if (ov->opts.input_picker) ov->opts.input_picker(ov->opts.ctx, on_fallback_done, NULL);
    } else {
        if (ov->opts.quick_settings) ov->opts.quick_settings(ov->opts.ctx, on_fallback_done, NULL);
    }
}

/* The panel's "opened" is answered: with the TV's own state, if it's in */
static void fresh_answer(Overlay *ov)
{
    OverlayJsonCb cb = ov->fresh_cb;
    void *ctx = ov->fresh_ctx;
    cJSON *state = ov->fresh;
    ov->fresh_cb = NULL;
    ov->fresh_ctx = NULL;
    ov->fresh = NULL;
    if (!cb) {
        cJSON_Delete(state);
        return;
    }
    cJSON *r = cJSON_CreateObject();
    cJSON_AddTrueToObject(r, "returnValue");
    if (state) cJSON_AddItemToObject(r, "state", state);
    cb(r, NULL, ctx);
}

/* That panel has gone, or another is opening: a state on its way is of no use */
static void fresh_drop(Overlay *ov)
{
    ov->fresh_gen = 0;
    cJSON_Delete(ov->fresh);
    ov->fresh = NULL;
    fresh_answer(ov);
}

static void on_opened_timeout(Loop *loop, void *ctx)
{
    (void)loop;
    Overlay *ov = ctx;
    uint64_t gen = ov->overlay_opened_timer_gen;
    ov->overlay_opened_timer = 0;

    if (!ov->alive || is_uninstalling_now(ov) || !ov->overlay_open || ov->overlay_shown || gen != ov->overlay_gen) {
        return;
    }
    log_msg("control center overlay: never reported opened; falling back");
    if (is_web(ov)) ov->panel_failures++;
    ov->overlay_open = 0;
    ov->overlay_shown = 0;
    ov->overlay_asked_ms = 0;
    ov->overlay_frames[0] = '\0';
    ov->overlay_fallback_sent = 1;
    frame_changed(ov, 0);
    fresh_drop(ov);
    ov->overlay_gen++;
    fs_wakeup(ov);
    close_panel(ov);
    trigger_fallback(ov);
}

/* The inputs a panel may ask for: those of the state it opened with, and of the one it had since */
static void offer_inputs(Overlay *ov, const cJSON *state, int more)
{
    if (!more) {
        free_str_array(ov->overlay_inputs, ov->overlay_inputs_count);
        ov->overlay_inputs = NULL;
        ov->overlay_inputs_count = 0;
    }
    const cJSON *inps = cJSON_GetObjectItemCaseSensitive(state, "inputs"), *in = NULL;
    int n = cJSON_IsArray(inps) ? cJSON_GetArraySize(inps) : 0;
    if (!n) return;
    char **all = realloc(ov->overlay_inputs, (size_t)(ov->overlay_inputs_count + n) * sizeof *all);
    if (!all) return;
    ov->overlay_inputs = all;
    cJSON_ArrayForEach(in, inps) {
        const char *aid = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(in, "appId"));
        if (aid && aid[0] && !str_in_list(all, ov->overlay_inputs_count, aid)) all[ov->overlay_inputs_count++] = strdup(aid);
    }
}

typedef struct {
    Overlay *ov;
    uint64_t gen;
} FreshJob;

static void on_fresh_state(cJSON *state, const char *err, void *ctx)
{
    (void)err;
    FreshJob job = *(FreshJob *)ctx;
    Overlay *ov = job.ov;
    free(ctx);
    if (ov->fresh_gen != job.gen) {
        cJSON_Delete(state);
    } else {
        ov->fresh_gen = 0;
        if (state) offer_inputs(ov, state, 1);
        ov->fresh = state;
        if (ov->fresh_cb) fresh_answer(ov);
    }
    ov_unref(ov);
}

static void open_finish_cleanup(OpenJob *j)
{
    Overlay *ov = j->ov;
    if (ov->overlay_launch_gen == j->gen) ov->overlay_launch_gen = 0;
    ov->overlay_busy = 0;
    j->over = !j->opened;
    if (j->frames[0] && j->over) drop_frames(ov, j->frames);
}

static void on_open_launch_reply(const cJSON *r, void *ctx)
{
    OpenJob *j = ctx;
    Overlay *ov = j->ov;
    OverlayBoolCb cb = j->cb;
    void *cb_ctx = j->cb_ctx;

    if (!luna_not_false(r)) {
        const char *et = luna_error(r, "the TV didn't open it");
        open_finish_cleanup(j);
        open_job_unref(j);
        if (cb) cb(0, et, cb_ctx);
        return;
    }
    if (!ov->alive || j->gen != ov->overlay_gen) {
        close_panel(ov);
        open_finish_cleanup(j);
        open_job_unref(j);
        if (cb) cb(0, NULL, cb_ctx);
        return;
    }
    if (ov->overlay_closed_gen == j->gen || ov->overlay_failed_gen == j->gen) {
        /* Panel already reported closed or failed before systemUIManager/launch replied. */
        open_finish_cleanup(j);
        open_job_unref(j);
        if (cb) cb(1, NULL, cb_ctx);
        return;
    }

    ov->overlay_open = j->opened = 1;
    ov->overlay_shown = (ov->overlay_opened_gen == j->gen) ? 1 : 0;
    snprintf(ov->overlay_frames, sizeof ov->overlay_frames, "%s", j->frames);
    if (j->frames[0]) {
        SnapshotTrack *sref = j->snap;
        if (sref) sref->refcount++;
        fs_enqueue(ov, j->gen, j->frames, sref);
    }

    if (!j->closing && !ov->overlay_shown) {
        ov->overlay_opened_timer_gen = j->gen;
        ov->overlay_opened_timer = loop_timer_add(ov->opts.loop, is_web(ov) && !ov->opened_timeout_set ? WEB_OPENED_MS : ov->opened_timeout_ms, 0,
                                                  on_opened_timeout, ov);
    }

    open_finish_cleanup(j);
    open_job_unref(j);
    if (cb) cb(1, NULL, cb_ctx);
}

static void on_open_control_state(cJSON *state, const char *err, void *ctx)
{
    OpenJob *j = ctx;
    Overlay *ov = j->ov;
    OverlayBoolCb cb = j->cb;
    void *cb_ctx = j->cb_ctx;

    if (err || !state) {
        cJSON_Delete(state);
        open_finish_cleanup(j);
        open_job_unref(j);
        if (cb) cb(0, err ? err : "control state failed", cb_ctx);
        return;
    }
    if (!ov->alive || j->gen != ov->overlay_gen) {
        cJSON_Delete(state);
        open_finish_cleanup(j);
        open_job_unref(j);
        if (cb) cb(0, NULL, cb_ctx);
        return;
    }

    offer_inputs(ov, state, 0);

    /* Merge prefs fields into state. */
    cJSON *pf = build_state_for_prefs(ov, j->prefs);
    const cJSON *it = NULL;
    cJSON_ArrayForEach(it, pf) {
        if (!it->string) continue;
        cJSON_DeleteItemFromObjectCaseSensitive(state, it->string);
        cJSON_AddItemToObject(state, it->string, cJSON_Duplicate(it, 1));
    }
    cJSON_Delete(pf);

    if (access("/tmp/homeplus-cc-fps", F_OK) == 0) {
        cJSON_AddTrueToObject(state, "debugFps");
    }

    j->asked = 1;
    ov->overlay_launch_gen = j->gen;

    char main_url[1300] = { 0 };
    char merr[160] = { 0 };
    if (!is_web(ov) && overlay_main_url(ov, main_url, sizeof main_url, merr, sizeof merr) < 0) {
        cJSON_Delete(state);
        open_finish_cleanup(j);
        open_job_unref(j);
        if (cb) cb(0, merr[0] ? merr : "overlay main failed", cb_ctx);
        return;
    }
    cJSON *words = overlay_words(ov, main_url);

    char frame_url[1200];
    format_frame_url(j->frames, frame_url, sizeof frame_url);

    cJSON *params = cJSON_CreateObject();
    cJSON_AddItemToObject(params, "state", state);
    cJSON_AddNumberToObject(params, "port", ov->opts.port);
    cJSON_AddStringToObject(params, "token", ov->token);
    cJSON_AddStringToObject(params, "frame", frame_url);
    cJSON_AddStringToObject(params, "list", ov->overlay_list);
    if (words) cJSON_AddItemToObject(params, "words", words);

    ov->overlay_launch_ms = monotonic_ms();
    launch_panel(ov, main_url, params, on_open_launch_reply, j);
}

/* A key pressed again: the panel on show does what it means (ControlCenter.qml: open()), for which it needs no state,
 * and its frames go on. {again: "settings"} closes it, {again: "input"} turns it to its inputs or closes it. */
typedef struct {
    OverlayDoneCb done; /* either */
    OverlayBoolCb opened;
    void *ctx;
} AgainCtx;

static void again_done(AgainCtx c, const char *err)
{
    if (c.done) c.done(err, c.ctx);
    if (c.opened) c.opened(!err, err, c.ctx);
}

static void on_again_reply(const cJSON *r, void *ctx)
{
    (void)r;
    AgainCtx c = *(AgainCtx *)ctx;
    free(ctx);
    again_done(c, NULL);
}

static void ask_again(Overlay *ov, const char *key, const char *list, AgainCtx c)
{
    char main_url[1300] = { 0 };
    char merr[160] = { 0 };
    if (!ov || !ov->alive) {
        again_done(c, "overlay closed");
        return;
    }
    if (!is_web(ov) && overlay_main_url(ov, main_url, sizeof main_url, merr, sizeof merr) < 0) {
        again_done(c, merr[0] ? merr : "overlay main failed");
        return;
    }
    AgainCtx *keep = malloc(sizeof *keep);
    if (!keep) {
        again_done(c, "out of memory");
        return;
    }
    *keep = c;
    ov->again_ms = monotonic_ms();
    snprintf(ov->again_list, sizeof ov->again_list, "%s", list);
    cJSON *params = cJSON_CreateObject();
    cJSON_AddStringToObject(params, "again", key);
    cJSON_AddNumberToObject(params, "port", ov->opts.port);
    cJSON_AddStringToObject(params, "token", ov->token);
    launch_panel(ov, main_url, params, on_again_reply, keep);
}

static void warm_end(Overlay *ov);

/* Launched, and not on screen yet. Another launch meanwhile would change the parameters its page is about to read */
static int still_opening(const Overlay *ov)
{
    return ov->overlay_opened_timer != 0 || (ov->overlay_launch_gen && ov->overlay_launch_gen == ov->overlay_gen);
}

void overlay_page_asked(Overlay *ov)
{
    if (ov) ov->page_ms = monotonic_ms();
}

void overlay_open(Overlay *ov, const char *list, OverlayBoolCb cb, void *ctx)
{
    if (!ov || !ov->alive) {
        if (cb) cb(0, "overlay closed", ctx);
        return;
    }
    int web = is_web(ov);
    if (web) install_panel(ov); /* (missing: for the next time) */
    if (access(web ? ov->panel_app : ov->overlay_qml, F_OK) != 0) {
        if (cb) cb(0, web ? "its window's app isn't installed yet" : "not installed", ctx);
        return;
    }
    if (web && ov->panel_failures >= PANEL_FAILURES) {
        if (cb) cb(0, "it didn't show before: not tried again", ctx);
        return;
    }
    warm_end(ov);
    if (web && still_opening(ov)) {
        if (cb) cb(1, NULL, ctx);
        return;
    }
    ov->page_ms = 0;

    int closing = ov->overlay_open && ov->overlay_shown;
    clear_opened_timer(ov);
    clear_reopen_timer(ov);
    cancel_pending_home_chooser(ov);
    if (closing && !(list && list[0])) {
        ask_again(ov, "settings", "", (AgainCtx){ .opened = cb, .ctx = ctx });
        return;
    }
    fresh_drop(ov);

    uint64_t gen = ++ov->overlay_gen;
    fs_wakeup(ov);
    ov->overlay_busy = 1;
    ov->overlay_asked_ms = monotonic_ms();
    snprintf(ov->overlay_list, sizeof ov->overlay_list, "%s", list ? list : "");
    ov->overlay_fallback_sent = 0;

    OpenJob *j = calloc(1, sizeof *j);
    if (!j) {
        ov->overlay_busy = 0;
        if (cb) cb(0, "out of memory", ctx);
        return;
    }
    ov_ref(ov);
    j->ov = ov;
    j->gen = gen;
    j->closing = closing;
    j->cb = cb;
    j->cb_ctx = ctx;
    j->refcount = 1;

    cJSON *cfg = ov_read_config(ov);
    const cJSON *prefs = cJSON_GetObjectItemCaseSensitive(cfg, "prefs");
    j->prefs = cJSON_IsObject(prefs) ? cJSON_Duplicate(prefs, 1) : cJSON_CreateObject();
    cJSON_Delete(cfg);

    if (check_wants_frames(ov, j->prefs)) {
        if (make_frames_dir(ov, j->frames, sizeof j->frames) < 0) {
            open_finish_cleanup(j);
            open_job_unref(j);
            if (cb) cb(0, "failed to create frames dir", ctx);
            return;
        }
    }
    ov->frame_picture = 0;
    ov->frame_blur = js_yes(js_get(j->prefs, "ccBlurVideo"));

    if (j->frames[0]) {
        j->snap = calloc(1, sizeof *j->snap);
        if (j->snap) {
            j->snap->refcount = 1;
            j->refcount++; /* held by snapshot grab callback */
            start_grab(ov, j->frames, "DISPLAY", open_snap_go, open_snap_live, on_open_snap_done, j);
        }
    }

    /* At once, with the last state known: what the TV says now is the answer to the panel's "opened" */
    cJSON *known = ov->opts.control ? control_last(ov->opts.control) : NULL;
    FreshJob *fresh = known ? malloc(sizeof *fresh) : NULL;
    if (fresh) {
        ov_ref(ov);
        *fresh = (FreshJob){ ov, gen };
        ov->fresh_gen = gen;
        on_open_control_state(known, NULL, j);
        control_state(ov->opts.control, on_fresh_state, fresh);
        return;
    }
    cJSON_Delete(known);
    if (ov->opts.control) {
        control_state(ov->opts.control, on_open_control_state, j);
    } else {
        cJSON *empty = cJSON_CreateObject();
        cJSON_AddItemToObject(empty, "controls", cJSON_CreateArray());
        cJSON_AddItemToObject(empty, "inputs", cJSON_CreateArray());
        on_open_control_state(empty, NULL, j);
    }
}

/* ------------------------------------------------------------------ againInput & preload */

void overlay_again_input(Overlay *ov, OverlayDoneCb cb, void *ctx)
{
    if (ov && is_web(ov) && still_opening(ov)) {
        if (cb) cb(NULL, ctx);
        return;
    }
    ask_again(ov, "input", "inputs", (AgainCtx){ .done = cb, .ctx = ctx });
}

/* The first opening is quicker once LG's compositor has read the panel's files. That takes it 0.4 s on the C3, and nothing on
 * screen moves meanwhile, so from 20 s after the service's start on it's done as soon as nobody's at the remote. Home+ in
 * front is asked (the event "rest"), and answers once nothing has been pressed for some seconds. Another app can't be: one
 * that has been in front for five minutes is being watched, most likely. A panel opened before has them read as it opens. */

static int can_preload(const Overlay *ov)
{
    if (is_web(ov)) { /* only with Home+ in front: its window could take the remote from another app for a moment */
        const char *app = ov->opts.get_last_foreground ? ov->opts.get_last_foreground(ov->opts.ctx) : NULL;
        if (!app || strcmp(app, ov->native_id)) return 0;
    }
    return ov->preload_due && !is_uninstalling_now(ov) && is_root() && access(is_web(ov) ? ov->panel_app : ov->overlay_qml, F_OK) == 0 &&
           ov->opts.preload_keys_on && ov->opts.preload_keys_on(ov->opts.ctx);
}

static void clear_preload_timer(Overlay *ov)
{
    if (ov->preload_timer) loop_timer_cancel(ov->opts.loop, ov->preload_timer);
    ov->preload_timer = 0;
}

static void preload_done(Overlay *ov) /* they've been read (they're kept until the TV restarts), or needn't be any more */
{
    clear_preload_timer(ov);
    ov->preload_due = 0;
}

static void on_preload_reply(const cJSON *r, void *ctx)
{
    (void)ctx;
    const char *et = (r && cJSON_IsFalse(cJSON_GetObjectItemCaseSensitive(r, "returnValue")))
                     ? luna_error(r, "") : "";
    log_msg("control center overlay: preloaded%s%s", et[0] ? " " : "", et);
}

/* webOS 26: the first opening since the TV started takes a page 7 to 8 s, the next ones 2 to 4 (a 43NU8E). So its window is
 * opened once with nothing in it, which reads in what those have by then, and closes itself: nothing of it stays in memory. */
static void warm_end(Overlay *ov)
{
    if (!ov->warm_timer) return;
    loop_timer_cancel(ov->opts.loop, ov->warm_timer);
    ov->warm_timer = 0;
    close_panel(ov);
}

static void on_warm_timeout(Loop *loop, void *ctx)
{
    (void)loop;
    log_msg("control center overlay: its page wasn't read ahead");
    warm_end(ctx);
}

static void warm_up(Overlay *ov)
{
    cJSON *params = cJSON_CreateObject();
    cJSON_AddTrueToObject(params, "warm");
    cJSON_AddNumberToObject(params, "port", ov->opts.port);
    cJSON_AddStringToObject(params, "token", ov->token);
    ov->warm_timer = loop_timer_add(ov->opts.loop, WEB_OPENED_MS, 0, on_warm_timeout, ov);
    launch_panel(ov, NULL, params, on_preload_reply, NULL);
}

static void preload(Overlay *ov)
{
    char main_url[1300];
    if (!can_preload(ov) || ov->overlay_open || ov->overlay_busy) return;
    if (is_web(ov)) {
        preload_done(ov);
        warm_up(ov);
        return;
    }
    if (overlay_main_url(ov, main_url, sizeof main_url, NULL, 0) < 0) return;
    preload_done(ov);
    cJSON *params = cJSON_CreateObject();
    cJSON_AddTrueToObject(params, "preload");
    launch_panel(ov, main_url, params, on_preload_reply, NULL);
}

static void on_preload_app(Loop *loop, void *ctx) /* the app in front has been there for five minutes */
{
    (void)loop;
    Overlay *ov = ctx;
    ov->preload_timer = 0;
    preload(ov);
}

void overlay_in_front(Overlay *ov, const char *app_id)
{
    if (!ov || !ov->preload_due) return;
    clear_preload_timer(ov);
    if (!can_preload(ov)) return;
    if (strcmp(app_id, ov->native_id)) ov->preload_timer = loop_timer_add(ov->opts.loop, ov->preload_app_ms, 0, on_preload_app, ov);
    else if (ov->opts.emit) ov->opts.emit("rest", ov->opts.ctx);
}

static void on_preload_due(Loop *loop, void *ctx)
{
    (void)loop;
    Overlay *ov = ctx;
    const char *app = ov->opts.get_last_foreground ? ov->opts.get_last_foreground(ov->opts.ctx) : NULL;
    ov->preload_timer = 0;
    if (is_web(ov) && ov->opts.preload_keys_on && ov->opts.preload_keys_on(ov->opts.ctx)) install_panel(ov);
    ov->preload_due = 1;
    overlay_in_front(ov, app ? app : "");
}

void overlay_start_preload(Overlay *ov)
{
    if (!ov || !ov->alive || ov->preload_timer || ov->preload_delay_ms <= 0) return;
    ov->preload_timer = loop_timer_add(ov->opts.loop, ov->preload_delay_ms, 0, on_preload_due, ov);
}

/* ------------------------------------------------------------------ close / stop / frames sync */

void overlay_close(Overlay *ov)
{
    if (!ov) return;
    clear_opened_timer(ov);
    clear_reopen_timer(ov);
    fresh_drop(ov);
    warm_end(ov);
    ov->overlay_launch_gen = 0;
    ov->overlay_gen++;
    fs_wakeup(ov);
    if (!ov->overlay_open) return;
    ov->overlay_open = 0;
    ov->overlay_shown = 0;
    ov->overlay_frames[0] = '\0';
    close_panel(ov);
}

void overlay_stop(Overlay *ov)
{
    if (!ov) return;
    preload_done(ov);
    warm_end(ov);
    clear_opened_timer(ov);
    clear_reopen_timer(ov);
    fresh_drop(ov);
    cancel_pending_home_chooser(ov);
    ov->overlay_launch_gen = 0;
    ov->overlay_gen++;
    ov->overlay_open = 0;
    ov->overlay_shown = 0;
    ov->overlay_frames[0] = '\0';
    fs_wakeup(ov);
}

void overlay_start_frames(Overlay *ov)
{
    if (!ov || !ov->alive || !ov->overlay_open || ov->overlay_frames[0] != '\0') return;
    char dir[1024];
    if (make_frames_dir(ov, dir, sizeof dir) < 0) return;
    snprintf(ov->overlay_frames, sizeof ov->overlay_frames, "%s", dir);
    fs_enqueue(ov, ov->overlay_gen, dir, NULL);
}

void overlay_sync_frames(Overlay *ov, const cJSON *prefs)
{
    if (!ov || !ov->alive) return;
    if (check_wants_frames(ov, prefs)) overlay_start_frames(ov);
}

/* ------------------------------------------------------------------ event() handlers */

typedef struct {
    Overlay *ov;
    OverlayJsonCb cb;
    void *cb_ctx;
    cJSON *apps; /* array of {id, title, color, icon} */
    int n;
    int pending;
} RecentsJob;

typedef struct {
    RecentsJob *job;
    int idx;
} RecentsSlot;

static void recents_finish_one(RecentsJob *j)
{
    if (--j->pending > 0) return;
    cJSON *res = cJSON_CreateObject();
    cJSON_AddTrueToObject(res, "returnValue");
    cJSON_AddItemToObject(res, "apps", j->apps);
    const char *front = j->ov->opts.get_last_foreground
                        ? j->ov->opts.get_last_foreground(j->ov->opts.ctx) : "";
    cJSON_AddStringToObject(res, "front", front ? front : "");
    OverlayJsonCb cb = j->cb;
    void *ctx = j->cb_ctx;
    ov_unref(j->ov);
    free(j);
    if (cb) cb(res, NULL, ctx);
    else cJSON_Delete(res);
}

static void on_recents_icon(const char *icon_path, void *ctx)
{
    RecentsSlot *sl = ctx;
    RecentsJob *j = sl->job;
    cJSON *item = cJSON_GetArrayItem(j->apps, sl->idx);
    free(sl);
    if (item && icon_path && icon_path[0]) {
        char *enc = encode_uri_path(icon_path);
        StrBuf url;
        sb_init(&url);
        sb_printf(&url, "file://%s", enc ? enc : "");
        free(enc);
        cJSON_DeleteItemFromObjectCaseSensitive(item, "icon");
        cJSON_AddStringToObject(item, "icon", url.data ? url.data : "");
        sb_free(&url);
    }
    recents_finish_one(j);
}

static void on_recents_running(cJSON *running, const char *err, void *ctx)
{
    RecentsJob *j = ctx;
    if (err || !running) {
        cJSON_Delete(running);
        cJSON_Delete(j->apps);
        OverlayJsonCb cb = j->cb;
        void *cb_ctx = j->cb_ctx;
        ov_unref(j->ov);
        free(j);
        if (cb) cb(NULL, err ? err : "running failed", cb_ctx);
        return;
    }
    const cJSON *apps = cJSON_GetObjectItemCaseSensitive(running, "apps");
    j->pending = 1; /* guard */
    int idx = 0;
    const cJSON *a = NULL;
    cJSON_ArrayForEach(a, apps) {
        const char *id = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(a, "id"));
        const char *title = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(a, "title"));
        const char *color = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(a, "color"));
        const char *icon = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(a, "icon"));

        cJSON *out = cJSON_CreateObject();
        cJSON_AddStringToObject(out, "id", id ? id : "");
        cJSON_AddStringToObject(out, "title", title ? title : "");
        if (color) cJSON_AddStringToObject(out, "color", color);
        else cJSON_AddStringToObject(out, "color", "");
        cJSON_AddStringToObject(out, "icon", "");
        cJSON_AddItemToArray(j->apps, out);

        if (icon && icon[0] && j->ov->opts.image_file) {
            RecentsSlot *sl = calloc(1, sizeof *sl);
            if (sl) {
                sl->job = j;
                sl->idx = idx;
                j->pending++;
                j->ov->opts.image_file("icon", id ? id : "", j->ov->opts.ctx, on_recents_icon, sl);
            }
        }
        idx++;
    }
    cJSON_Delete(running);
    recents_finish_one(j);
}

typedef struct {
    Overlay *ov;
    char *app;
    OverlayJsonCb cb;
    void *cb_ctx;
} OpenAppJob;

static void reply_ok_json(OverlayJsonCb cb, void *ctx)
{
    if (!cb) return;
    cJSON *r = cJSON_CreateObject();
    cJSON_AddTrueToObject(r, "returnValue");
    cb(r, NULL, ctx);
}

typedef struct {
    OverlayJsonCb cb;
    void *ctx;
} EventLaunchCtx;

static void on_event_launch_done(const cJSON *r, void *ctx)
{
    (void)r;
    EventLaunchCtx *c = ctx;
    OverlayJsonCb cb = c->cb;
    void *cb_ctx = c->ctx;
    free(c);
    reply_ok_json(cb, cb_ctx);
}

/* launches p ({"id"...}, which it takes) */
static void launch_for_event(Overlay *ov, cJSON *p, OverlayJsonCb cb, void *ctx)
{
    char uri[256];
    snprintf(uri, sizeof uri, "%s/launch", ov->app_mgr);
    EventLaunchCtx *c = calloc(1, sizeof *c);
    if (c) { c->cb = cb; c->ctx = ctx; }
    luna_ask(uri, p, c ? on_event_launch_done : NULL, c);
    cJSON_Delete(p);
}

static void on_offers_running(cJSON *running, const char *err, void *ctx)
{
    OpenAppJob *j = ctx;
    Overlay *ov = j->ov;
    OverlayJsonCb cb = j->cb;
    void *cb_ctx = j->cb_ctx;
    char *app = j->app;
    free(j);
    int allowed = 0;
    const cJSON *a = NULL;
    cJSON_ArrayForEach(a, cJSON_GetObjectItemCaseSensitive(running, "apps")) {
        const char *id = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(a, "id"));
        if (id && strcmp(id, app) == 0) { allowed = 1; break; }
    }
    int failed = err || !running;
    cJSON_Delete(running);
    if (failed) {
        if (cb) cb(NULL, err ? err : "running failed", cb_ctx);
    } else if (!allowed) {
        StrBuf sb;
        sb_init(&sb);
        sb_printf(&sb, "not an app it offered: %s", app);
        char *emsg = sb_take(&sb);
        if (cb) cb(NULL, emsg ? emsg : "not an app it offered", cb_ctx);
        free(emsg);
    } else {
        if (ov->opts.clear_wake) ov->opts.clear_wake(ov->opts.ctx);
        launch_for_event(ov, control_input_launch(app), cb, cb_ctx);
    }
    free(app);
    ov_unref(ov);
}

static void on_reopened(int open, const char *err, void *ctx)
{
    Overlay *ov = ctx;
    if (!open && err && ov->alive) {
        log_msg("control center overlay: %s", err);
        trigger_fallback(ov);
    }
    ov_unref(ov);
}

static void on_reopen_timer(Loop *loop, void *ctx)
{
    (void)loop;
    Overlay *ov = ctx;
    ov->reopen_timer = 0;
    if (!ov->alive || ov->overlay_open || ov->overlay_busy) return;
    ov_ref(ov);
    overlay_open(ov, ov->again_list, on_reopened, ov);
}

typedef struct {
    OverlayJsonCb cb;
    void *ctx;
} FailedFallbackCtx;

static void on_failed_fallback_done(const char *err, void *ctx)
{
    FailedFallbackCtx *c = ctx;
    OverlayJsonCb cb = c->cb;
    void *cb_ctx = c->ctx;
    free(c);
    if (err) {
        if (cb) cb(NULL, err, cb_ctx);
        return;
    }
    reply_ok_json(cb, cb_ctx);
}

/* The panel's error, on one line, the first 300 characters (counted as the page counts them), none cut. */
static void clean_error(const char *s, char *out, size_t cap)
{
    size_t pos = 0;
    int units = 0, in_sp = 0;
    while (*s && units < 300 && pos + 5 < cap) {
        if (isspace((unsigned char)*s)) {
            if (!in_sp) { out[pos++] = ' '; units++; }
            in_sp = 1;
            s++;
            continue;
        }
        in_sp = 0;
        size_t n = 1;
        while (((unsigned char)s[n] & 0xC0) == 0x80) n++;
        units += (unsigned char)*s >= 0xF0 ? 2 : 1;
        if (units > 300 || pos + n >= cap) break;
        memcpy(out + pos, s, n);
        pos += n;
        s += n;
    }
    out[pos] = '\0';
}

uint64_t overlay_event(Overlay *ov, const cJSON *p, OverlayJsonCb cb, void *ctx)
{
    if (!ov || !ov->alive) {
        if (cb) cb(NULL, "overlay closed", ctx);
        return 0;
    }
    const char *ev = p ? cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(p, "event")) : NULL;
    if (!ev) ev = "";

    if (strcmp(ev, "frame") == 0) {
        const cJSON *af = cJSON_GetObjectItemCaseSensitive(p, "after");
        double after = 0;
        if (cJSON_IsNumber(af)) after = af->valuedouble;
        else if (cJSON_IsString(af) && af->valuestring) after = strtod(af->valuestring, NULL);
        else if (cJSON_IsTrue(af)) after = 1;
        if (after != after) after = 0;
        return next_frame_wait(ov, after, cb, ctx);
    }

    if (strcmp(ev, "recents") == 0) {
        RecentsJob *j = calloc(1, sizeof *j);
        if (!j) { if (cb) cb(NULL, "out of memory", ctx); return 0; }
        ov_ref(ov);
        j->ov = ov;
        j->cb = cb;
        j->cb_ctx = ctx;
        j->apps = cJSON_CreateArray();
        if (ov->opts.api_running) {
            ov->opts.api_running(ov->opts.ctx, on_recents_running, j);
        } else {
            cJSON *empty = cJSON_CreateObject();
            cJSON_AddItemToObject(empty, "apps", cJSON_CreateArray());
            on_recents_running(empty, NULL, j);
        }
        return 0;
    }

    if (strcmp(ev, "rest") == 0) { /* from Home+, which was asked: nobody's at the remote */
        preload(ov);
        reply_ok_json(cb, ctx);
        return 0;
    }

    if (ov->warm_timer && (!strcmp(ev, "closed") || !strcmp(ev, "failed"))) {
        log_msg("control center overlay: its page was read ahead%s", *ev == 'f' ? ", with an error" : "");
        warm_end(ov);
        reply_ok_json(cb, ctx);
        return 0;
    }

    if (strcmp(ev, "opened") == 0) {
        ov->panel_failures = 0;
        clear_opened_timer(ov);
        preload_done(ov);
        if (ov->overlay_launch_gen && ov->overlay_launch_gen == ov->overlay_gen) {
            ov->overlay_opened_gen = ov->overlay_gen;
        }
        if (ov->overlay_open) ov->overlay_shown = 1;
        if (ov->overlay_asked_ms) {
            log_msg("control center overlay: on screen %lld ms after the key, asked for after %lld%s",
                    (long long)(monotonic_ms() - ov->overlay_asked_ms), (long long)(ov->overlay_launch_ms - ov->overlay_asked_ms),
                    ov->fresh || ov->fresh_gen ? " with the last state known" : "");
            if (ov->page_ms) log_msg("control center overlay: its page was asked for %lld ms after the key", (long long)(ov->page_ms - ov->overlay_asked_ms));
        }
        ov->overlay_asked_ms = 0;
        if (ov->fresh_cb) fresh_answer(ov); /* (it asked before: it has its answer) */
        if (ov->fresh || ov->fresh_gen) {
            ov->fresh_cb = cb;
            ov->fresh_ctx = ctx;
            if (ov->fresh) fresh_answer(ov);
            return 0;
        }
        reply_ok_json(cb, ctx);
        return 0;
    }

    if (strcmp(ev, "closed") == 0) {
        clear_opened_timer(ov);
        if (ov->overlay_launch_gen && ov->overlay_launch_gen == ov->overlay_gen) {
            ov->overlay_closed_gen = ov->overlay_gen;
        }
        ov->overlay_open = 0;
        ov->overlay_shown = 0;
        ov->overlay_frames[0] = '\0';
        fresh_drop(ov);
        fs_wakeup(ov);
        if (is_web(ov) && !ov->overlay_busy) close_panel(ov); /* (should its page not manage to close its window) */
        flush_pending_home_chooser(ov);
        reply_ok_json(cb, ctx);
        if (cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(p, "gone")) && ov->again_ms && monotonic_ms() - ov->again_ms < 3000) {
            clear_reopen_timer(ov); /* the panel the key was for wasn't there: a new one, once this window has gone */
            ov->reopen_timer = loop_timer_add(ov->opts.loop, is_web(ov) ? WEB_REOPEN_MS : REOPEN_MS, 0, on_reopen_timer, ov);
        }
        ov->again_ms = 0;
        return 0;
    }

    if (strcmp(ev, "failed") == 0) {
        clear_opened_timer(ov);
        if (ov->overlay_launch_gen && ov->overlay_launch_gen == ov->overlay_gen) {
            ov->overlay_failed_gen = ov->overlay_gen;
        }
        ov->overlay_open = 0;
        ov->overlay_shown = 0;
        ov->overlay_frames[0] = '\0';
        fresh_drop(ov);
        fs_wakeup(ov);

        const char *raw_err = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(p, "error"));
        char clean[1024];
        clean_error(raw_err ? raw_err : "", clean, sizeof clean);
        log_msg("control center overlay failed: %s", clean);
        if (is_web(ov)) ov->panel_failures++;

        if (!ov->overlay_fallback_sent) {
            ov->overlay_fallback_sent = 1;
            int is_inp = strcmp(ov->overlay_list, "inputs") == 0;
            void (*fb)(void *, OverlayDoneCb, void *) = is_inp ? ov->opts.input_picker : ov->opts.quick_settings;
            if (fb) {
                FailedFallbackCtx *fc = calloc(1, sizeof *fc);
                if (fc) {
                    fc->cb = cb;
                    fc->ctx = ctx;
                    fb(ov->opts.ctx, on_failed_fallback_done, fc);
                    return 0;
                }
            }
        }
        reply_ok_json(cb, ctx);
        return 0;
    }

    if (strcmp(ev, "open") == 0) {
        const char *app = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(p, "app"));
        const char *target = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(p, "target"));

        if (app && app[0]) {
            if (str_in_list(ov->overlay_inputs, ov->overlay_inputs_count, app) ||
                str_in_list(ov->settings_apps, ov->settings_apps_count, app)) {
                if (ov->opts.clear_wake) ov->opts.clear_wake(ov->opts.ctx);
                launch_for_event(ov, control_input_launch(app), cb, ctx);
                return 0;
            }
            if (ov->opts.api_running) {
                OpenAppJob *j = calloc(1, sizeof *j);
                if (!j) { if (cb) cb(NULL, "out of memory", ctx); return 0; }
                j->app = strdup(app);
                if (!j->app) { free(j); if (cb) cb(NULL, "out of memory", ctx); return 0; }
                ov_ref(ov);
                j->ov = ov;
                j->cb = cb;
                j->cb_ctx = ctx;
                ov->opts.api_running(ov->opts.ctx, on_offers_running, j);
                return 0;
            }
            StrBuf sb;
            sb_init(&sb);
            sb_printf(&sb, "not an app it offered: %s", app);
            char *emsg = sb_take(&sb);
            if (cb) cb(NULL, emsg ? emsg : "not an app it offered", ctx);
            free(emsg);
            return 0;
        }
        if (target && strcmp(target, "network") == 0) {
            cJSON *p = control_input_launch("com.webos.app.firstuse-overlay");
            cJSON_AddStringToObject(cJSON_AddObjectToObject(p, "params"), "target", "network");
            launch_for_event(ov, p, cb, ctx);
            return 0;
        }
        if (target && str_in_list(ov->home_targets, ov->home_targets_count, target)) {
            if (ov->opts.emit) ov->opts.emit(target, ov->opts.ctx);
            launch_for_event(ov, control_input_launch(ov->native_id), cb, ctx);
            return 0;
        }
    }

    if (cb) cb(NULL, "not something the Control Center does", ctx);
    return 0;
}

/* ------------------------------------------------------------------ lifecycle */

static void parse_retry_ms(Overlay *ov, const char *spec)
{
    ov->nretry_ms = 0;
    if (spec && spec[0]) {
        const char *p = spec;
        while (*p && ov->nretry_ms < MAX_RETRY_STEPS) {
            char *end = NULL;
            long v = strtol(p, &end, 10);
            if (end > p && v > 0) ov->retry_ms[ov->nretry_ms++] = (int)v;
            if (!end || *end == '\0') break;
            p = (*end == ',') ? end + 1 : end + 1;
        }
    }
    if (ov->nretry_ms == 0) {
        ov->retry_ms[0] = 1500;
        ov->retry_ms[1] = 3000;
        ov->retry_ms[2] = 5000;
        ov->nretry_ms = 3;
    }
}

static void cleanup_stale_frames(const char *frames_in)
{
    DIR *d = opendir(frames_in);
    if (!d) return;
    uid_t me = getuid();
    struct dirent *ent;
    while ((ent = readdir(d)) != NULL) {
        if (strncmp(ent->d_name, "homeplus-cc-", 12) != 0) continue;
        char full[1400];
        snprintf(full, sizeof full, "%s/%s", frames_in, ent->d_name);
        struct stat st;
        if (lstat(full, &st) == 0 && S_ISDIR(st.st_mode) && st.st_uid == me) {
            (void)rm_rf(full);
        }
    }
    closedir(d);
}

Overlay *overlay_new(const OverlayOpts *opts)
{
    if (!opts || !opts->loop) return NULL;
    Overlay *ov = calloc(1, sizeof *ov);
    if (!ov) return NULL;
    ov->refcount = 1;
    ov->alive = 1;
    ov->opts = *opts;

    snprintf(ov->app_dir, sizeof ov->app_dir, "%s", opts->app_dir ? opts->app_dir : "");
    strip_slashes(ov->app_dir);
    snprintf(ov->overlay_qml, sizeof ov->overlay_qml, "%s/qml/ControlCenter.qml", ov->app_dir);
    snprintf(ov->panel_app, sizeof ov->panel_app, "%s/../" PANEL_ID "/appinfo.json", ov->app_dir);
    snprintf(ov->panel_ipk, sizeof ov->panel_ipk, "%s/panel.ipk", ov->app_dir);
    snprintf(ov->native_id, sizeof ov->native_id, "%s",
             (opts->native_id && opts->native_id[0]) ? opts->native_id : NATIVE_ID);
    snprintf(ov->app_mgr, sizeof ov->app_mgr, "%s",
             (opts->app_mgr && opts->app_mgr[0]) ? opts->app_mgr : LUNA_APPMGR);
    snprintf(ov->token, sizeof ov->token, "%s", opts->token ? opts->token : "");

    const char *fr = (opts->frames_in && opts->frames_in[0])
                     ? opts->frames_in
                     : env_str("HOMEPLUS_FRAMES_DIR", "/tmp");
    snprintf(ov->frames_in, sizeof ov->frames_in, "%s", fr);
    strip_slashes(ov->frames_in);

    ov->preload_delay_ms = opts->preload_delay_ms > 0 ? opts->preload_delay_ms /* (in the preview only when it's asked for) */
                         : env_int("HOMEPLUS_PRELOAD_MS", env_str("HOMEPLUS_PREVIEW", "")[0] ? 0 : PRELOAD_DELAY_MS);
    ov->preload_app_ms = opts->preload_app_ms > 0 ? opts->preload_app_ms : PRELOAD_APP_MS;

    int ot = opts->opened_timeout_ms > 0 ? opts->opened_timeout_ms : env_int("HOMEPLUS_OVERLAY_OPENED_TIMEOUT_MS", 3000);
    ov->opened_timeout_ms = ot > 0 ? ot : 3000;
    ov->opened_timeout_set = ov->opened_timeout_ms != 3000;

    int hc = opts->home_chooser_close_ms > 0 ? opts->home_chooser_close_ms : env_int("HOMEPLUS_HOME_CHOOSER_CLOSE_MS", 1200);
    ov->home_chooser_close_ms = hc > 0 ? hc : 1200;

    if (opts->home_chooser_exit_delay_ms > 0) {
        ov->home_chooser_exit_delay_ms = opts->home_chooser_exit_delay_ms;
    } else {
        const char *env_d = getenv("HOMEPLUS_HOME_CHOOSER_EXIT_DELAY_MS");
        if (env_d) {
            int v = atoi(env_d);
            ov->home_chooser_exit_delay_ms = v > 0 ? v : 0;
        } else {
            ov->home_chooser_exit_delay_ms = 60;
        }
    }

    int ct = opts->capture_timeout_ms > 0 ? opts->capture_timeout_ms : env_int("HOMEPLUS_CAPTURE_TIMEOUT_MS", 3000);
    ov->capture_timeout_ms = ct > 0 ? ct : 3000;

    double rate = opts->capture_rate;
    if (rate <= 0.0) {
        const char *er = getenv("HOMEPLUS_CAPTURE_RATE");
        if (er && er[0]) rate = strtod(er, NULL);
    }
    if (rate <= 0.0) rate = 10.0;
    ov->capture_ms = (int64_t)llround(1000.0 / rate);
    if (ov->capture_ms < 1) ov->capture_ms = 1;

    const char *rspec = (opts->capture_retry_ms && opts->capture_retry_ms[0])
                        ? opts->capture_retry_ms
                        : env_str("HOMEPLUS_CAPTURE_RETRY_MS", "1500,3000,5000");
    parse_retry_ms(ov, rspec);

    /* Copy settings_apps & home_targets */
    if (opts->settings_apps && opts->settings_apps_count > 0) {
        ov->settings_apps = calloc((size_t)opts->settings_apps_count, sizeof *ov->settings_apps);
        for (int i = 0; i < opts->settings_apps_count && ov->settings_apps; i++) {
            if (opts->settings_apps[i]) ov->settings_apps[ov->settings_apps_count++] = strdup(opts->settings_apps[i]);
        }
    }
    if (opts->home_targets && opts->home_targets_count > 0) {
        ov->home_targets = calloc((size_t)opts->home_targets_count, sizeof *ov->home_targets);
        for (int i = 0; i < opts->home_targets_count && ov->home_targets; i++) {
            if (opts->home_targets[i]) ov->home_targets[ov->home_targets_count++] = strdup(opts->home_targets[i]);
        }
    } else {
        ov->home_targets = calloc((size_t)NDEFAULT_HOME_TARGETS, sizeof *ov->home_targets);
        for (int i = 0; i < NDEFAULT_HOME_TARGETS && ov->home_targets; i++) {
            ov->home_targets[ov->home_targets_count++] = strdup(DEFAULT_HOME_TARGETS[i]);
        }
    }

    if (!opts->skip_stale_cleanup) cleanup_stale_frames(ov->frames_in);
    return ov;
}

void overlay_free(Overlay *ov)
{
    if (!ov) return;
    ov->alive = 0;
    overlay_stop(ov);
    /* every request is answered once: those still waiting for a frame now */
    while (ov->waiters) waiter_answer(ov->waiters);
    /* Drain any queued dir drops synchronously if no capture is in flight. */
    cap_pump(ov);
    ov_unref(ov);
}

int overlay_is_open(const Overlay *ov)
{
    return ov ? ov->overlay_open : 0;
}

void overlay_frame_file(const Overlay *ov, char *out, size_t cap)
{
    if (!out || cap == 0) return;
    if (!ov || !ov->overlay_open || !ov->overlay_frames[0]) {
        out[0] = '\0';
        return;
    }
    format_frame_url(ov->overlay_frames, out, cap);
}

void overlay_set_frame_blur(Overlay *ov, int on)
{
    if (!ov) return;
    int next = on ? 1 : 0;
    if (ov->frame_blur == next) return;
    ov->frame_blur = next;
    fs_wakeup(ov);
}

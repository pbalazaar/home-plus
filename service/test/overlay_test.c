/* Unit tests for service/src/overlay.c:
 * - 5 lifecycle cases: the panel's events before the launch resolves, and when frames are synced
 * - 7 key state-machine cases covering qml-<mtime36> symlink & QML words,
 *   opened-timeout fallback, 96x54 PNG capture + Rec.601 dark filter + frame
 *   long-poll waiters + dedupe, capture timeout serialization, Blur Over Video
 *   PicCap pause/resume, deferred Home Chooser handoff + safety timer, and
 *   event:"open"/"recents"/againInput/cancel-wait. */
#include "control.h"
#include "lang.h"
#include "loop.h"
#include "luna_bus.h"
#include "overlay.h"
#include "png.h"
#include "util.h"

#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include <zlib.h>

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

/* ------------------------------------------------------------------ minimal 8-bit RGB PNG writer */

static void put_be32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8);
    p[3] = (uint8_t)v;
}

static void append_chunk(StrBuf *sb, const char type[4], const uint8_t *data, uint32_t len)
{
    uint8_t hdr[8];
    put_be32(hdr, len);
    memcpy(hdr + 4, type, 4);
    sb_append(sb, hdr, 8);
    if (len > 0) sb_append(sb, data, len);
    uLong crc = crc32(0L, Z_NULL, 0);
    crc = crc32(crc, (const Bytef *)type, 4);
    if (len > 0) crc = crc32(crc, data, len);
    uint8_t cbuf[4];
    put_be32(cbuf, (uint32_t)crc);
    sb_append(sb, cbuf, 4);
}

static int write_solid_png(const char *path, int w, int h, uint8_t r, uint8_t g, uint8_t b)
{
    size_t stride = (size_t)(1 + w * 3);
    size_t raw_len = stride * (size_t)h;
    uint8_t *raw = malloc(raw_len);
    if (!raw) return -1;
    for (int y = 0; y < h; y++) {
        uint8_t *row = raw + (size_t)y * stride;
        row[0] = 0; /* filter None */
        for (int x = 0; x < w; x++) {
            row[1 + x * 3 + 0] = r;
            row[1 + x * 3 + 1] = g;
            row[1 + x * 3 + 2] = b;
        }
    }
    uLongf zlen = compressBound((uLong)raw_len);
    uint8_t *zbuf = malloc(zlen);
    if (!zbuf) { free(raw); return -1; }
    int rc = compress2(zbuf, &zlen, raw, (uLong)raw_len, Z_DEFAULT_COMPRESSION);
    free(raw);
    if (rc != Z_OK) { free(zbuf); return -1; }

    StrBuf png;
    sb_init(&png);
    static const uint8_t sig[8] = { 137, 80, 78, 71, 13, 10, 26, 10 };
    sb_append(&png, sig, 8);
    uint8_t ihdr[13] = { 0 };
    put_be32(ihdr, (uint32_t)w);
    put_be32(ihdr + 4, (uint32_t)h);
    ihdr[8] = 8;  /* bit depth */
    ihdr[9] = 2;  /* color type RGB */
    append_chunk(&png, "IHDR", ihdr, 13);
    append_chunk(&png, "IDAT", zbuf, (uint32_t)zlen);
    append_chunk(&png, "IEND", NULL, 0);
    free(zbuf);

    int wrc = write_file_atomic(path, png.data, png.len, 0600);
    sb_free(&png);
    return wrc;
}

/* ------------------------------------------------------------------ fixture & helpers */

typedef struct {
    char *uri;
    cJSON *params;
} RecCall;

typedef struct {
    LunaCallCb cb;
    void *ctx;
    char path[1200];
    int active;
} HeldCall;

typedef struct {
    Loop *loop;
    char dir[256];
    char app_dir[300];
    char qml_dir[320];
    char frames_in[300];

    cJSON *cfg;
    int qs_calls;
    int ip_calls;
    int hc_inst;
    int hc_requests;
    char last_hc_id[128];
    int pic_paused;
    int pic_pause_calls;
    int pic_resume_calls;
    int clear_wake_calls;
    char last_emit[64];
    cJSON *running_apps;
    const char *eim_reply; /* what eim says of the inputs, if a test gives one */

    /* Launch hold controls for lifecycle race tests */
    int hold_launch_at; /* 0=don't hold, 1=hold 1st launch, 2=hold 2nd launch */
    int launch_count;
    HeldCall held_launch;

    /* Capture behavior controls */
    int cap_mode; /* 0=bright RGB(120,120,120), 1=dark RGB(5,5,5), 2=moving (varies), 3=fail/busy, 4=hold */
    int cap_frame_seq;
    int cap_count;
    int cap_active_now;
    int cap_overlap_seen;
    HeldCall held_cap;

    const char *front; /* the app in front (NULL: Netflix) */
    int no_keys, keys_asked; /* neither key opens the panel; how often that was asked */
    int rests; /* how often Home+ was asked to say when nobody's at the remote */

    RecCall *calls;
    int ncalls;
    int cap_calls;
} OvFixture;

static void pump_ms(Loop *loop, int ms)
{
    int64_t end = monotonic_ms() + ms;
    while (monotonic_ms() < end) {
        int rem = (int)(end - monotonic_ms());
        loop_step(loop, rem > 15 ? 15 : (rem > 0 ? rem : 1));
    }
}

static void pump_until(Loop *loop, int *flag, int max_ms)
{
    int64_t end = monotonic_ms() + max_ms;
    while (!*flag && monotonic_ms() < end) loop_step(loop, 15);
}

static int count_dir_entries(const char *path)
{
    DIR *d = opendir(path);
    if (!d) return -1;
    int n = 0;
    struct dirent *e;
    while ((e = readdir(d)) != NULL) {
        if (strcmp(e->d_name, ".") == 0 || strcmp(e->d_name, "..") == 0) continue;
        n++;
    }
    closedir(d);
    return n;
}

static int count_calls(const OvFixture *f, const char *suffix)
{
    int n = 0;
    for (int i = 0; i < f->ncalls; i++) {
        if (ends_with(f->calls[i].uri, suffix)) n++;
    }
    return n;
}

static const RecCall *last_call(const OvFixture *f, const char *suffix)
{
    for (int i = f->ncalls - 1; i >= 0; i--) {
        if (ends_with(f->calls[i].uri, suffix)) return &f->calls[i];
    }
    return NULL;
}

static LunaCallId fx_luna_call(const char *uri, const char *params_json, int timeout_ms,
                               LunaCallCb cb, void *ctx, void *hook_ctx)
{
    (void)timeout_ms;
    OvFixture *f = hook_ctx;
    cJSON *params = cJSON_Parse(params_json ? params_json : "{}");
    if (!params) params = cJSON_CreateObject();

    if (f->ncalls == f->cap_calls) {
        int nc = f->cap_calls ? f->cap_calls * 2 : 32;
        f->calls = realloc(f->calls, (size_t)nc * sizeof *f->calls);
        f->cap_calls = nc;
    }
    f->calls[f->ncalls].uri = strdup(uri);
    f->calls[f->ncalls].params = cJSON_Duplicate(params, 1);
    f->ncalls++;

    if (strcmp(uri, "luna://com.webos.service.systemUIManager/launch") == 0) {
        f->launch_count++;
        if (f->hold_launch_at > 0 && f->launch_count == f->hold_launch_at) {
            f->held_launch.cb = cb;
            f->held_launch.ctx = ctx;
            f->held_launch.active = 1;
            cJSON_Delete(params);
            return (LunaCallId)f->ncalls;
        }
    }

    if (strcmp(uri, "luna://com.webos.service.capture/executeOneShot") == 0) {
        f->cap_count++;
        if (f->cap_active_now) f->cap_overlap_seen = 1;
        const char *p = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(params, "path"));
        if (f->cap_mode == 4) {
            f->cap_active_now = 1;
            f->held_cap.cb = cb;
            f->held_cap.ctx = ctx;
            f->held_cap.active = 1;
            snprintf(f->held_cap.path, sizeof f->held_cap.path, "%s", p ? p : "");
            cJSON_Delete(params);
            return (LunaCallId)f->ncalls;
        }
        cJSON *r = cJSON_CreateObject();
        if (f->cap_mode == 3) {
            cJSON_AddFalseToObject(r, "returnValue");
            cJSON_AddStringToObject(r, "errorText", "ERROR_NOT_INITIALIZED");
        } else {
            uint8_t lum = (f->cap_mode == 1) ? 5 : (f->cap_mode == 2 ? (uint8_t)(80 + (f->cap_frame_seq++ % 100)) : 120);
            if (p) write_solid_png(p, 96, 54, lum, lum, lum);
            cJSON_AddTrueToObject(r, "returnValue");
        }
        cJSON_Delete(params);
        if (cb) cb(r, ctx);
        cJSON_Delete(r);
        return (LunaCallId)f->ncalls;
    }

    cJSON_Delete(params);
    cJSON *r = NULL;
    if (f->eim_reply && ends_with(uri, "/getAllInputStatus")) r = cJSON_Parse(f->eim_reply);
    if (!r) {
        r = cJSON_CreateObject();
        cJSON_AddTrueToObject(r, "returnValue");
    }
    if (cb) cb(r, ctx);
    cJSON_Delete(r);
    return (LunaCallId)f->ncalls;
}

static void release_held_launch(OvFixture *f)
{
    CHECK(f->held_launch.active, "held launch active");
    f->held_launch.active = 0;
    cJSON *r = cJSON_CreateObject();
    cJSON_AddTrueToObject(r, "returnValue");
    if (f->held_launch.cb) f->held_launch.cb(r, f->held_launch.ctx);
    cJSON_Delete(r);
}

static void release_held_cap(OvFixture *f, int write_png)
{
    CHECK(f->held_cap.active, "held cap active");
    f->held_cap.active = 0;
    f->cap_active_now = 0;
    if (write_png && f->held_cap.path[0]) write_solid_png(f->held_cap.path, 96, 54, 150, 150, 150);
    cJSON *r = cJSON_CreateObject();
    cJSON_AddTrueToObject(r, "returnValue");
    if (f->held_cap.cb) f->held_cap.cb(r, f->held_cap.ctx);
    cJSON_Delete(r);
}

static cJSON *fx_read_cfg(void *ctx) { OvFixture *f = ctx; return cJSON_Duplicate(f->cfg, 1); }
static int fx_hc_inst(void *ctx) { OvFixture *f = ctx; return f->hc_inst; }
static void fx_hc_req(const char *app_id, void *ctx, OverlayDoneCb cb, void *cb_ctx)
{
    OvFixture *f = ctx;
    f->hc_requests++;
    snprintf(f->last_hc_id, sizeof f->last_hc_id, "%s", app_id ? app_id : "");
    if (cb) cb(NULL, cb_ctx);
}
static void fx_pic_pause(void *ctx, ControlBoolCb cb, void *cb_ctx)
{
    OvFixture *f = ctx;
    f->pic_pause_calls++;
    f->pic_paused = 1;
    if (cb) cb(1, cb_ctx);
}
static void fx_pic_resume(void *ctx)
{
    OvFixture *f = ctx;
    f->pic_resume_calls++;
    f->pic_paused = 0;
}
static int fx_preload_keys(void *ctx)
{
    OvFixture *f = ctx;
    f->keys_asked++;
    return !f->no_keys;
}
static void fx_api_running(void *ctx, OverlayJsonCb cb, void *cb_ctx)
{
    OvFixture *f = ctx;
    cJSON *r = cJSON_CreateObject();
    cJSON_AddItemToObject(r, "apps", f->running_apps ? cJSON_Duplicate(f->running_apps, 1) : cJSON_CreateArray());
    cb(r, NULL, cb_ctx);
}
static void fx_image_file(const char *kind, const char *id, void *ctx, OverlayStrCb cb, void *cb_ctx)
{
    (void)kind; (void)ctx;
    if (id && strcmp(id, "netflix") == 0) cb("/tmp/my icons/netflix.png", cb_ctx);
    else cb("", cb_ctx);
}
static void fx_emit(const char *ev, void *ctx)
{
    OvFixture *f = ctx;
    snprintf(f->last_emit, sizeof f->last_emit, "%s", ev ? ev : "");
    if (!strcmp(f->last_emit, "rest")) f->rests++;
}
static void fx_clear_wake(void *ctx) { ((OvFixture *)ctx)->clear_wake_calls++; }
static int fx_uninstalling(void *ctx) { (void)ctx; return 0; }
static const char *fx_last_fg(void *ctx) { return ((OvFixture *)ctx)->front ? ((OvFixture *)ctx)->front : "netflix"; }
static void fx_qs(void *ctx, OverlayDoneCb cb, void *cb_ctx)
{
    ((OvFixture *)ctx)->qs_calls++;
    if (cb) cb(NULL, cb_ctx);
}
static void fx_ip(void *ctx, OverlayDoneCb cb, void *cb_ctx)
{
    ((OvFixture *)ctx)->ip_calls++;
    if (cb) cb(NULL, cb_ctx);
}

#define PRELOAD_APP 150 /* ms in front, and an app is being watched */

static Control *fx_control; /* the Control Center the next overlay asks for its state, if a test sets one */

static int fx_write_cfg(const cJSON *cfg, void *ctx) { (void)cfg; (void)ctx; return 0; }

static Overlay *fx_init(OvFixture *f, Loop *loop, const char *cfg_json, int opened_ms, int cap_rate)
{
    memset(f, 0, sizeof *f);
    f->loop = loop;
    snprintf(f->dir, sizeof f->dir, "/tmp/homeplus-ov-test-XXXXXX");
    CHECK(mkdtemp(f->dir) != NULL, "mkdtemp");
    snprintf(f->app_dir, sizeof f->app_dir, "%s/app", f->dir);
    snprintf(f->qml_dir, sizeof f->qml_dir, "%s/qml", f->app_dir);
    snprintf(f->frames_in, sizeof f->frames_in, "%s/frames", f->dir);
    mkdir_p(f->qml_dir, 0755);
    mkdir_p(f->frames_in, 0755);

    char qml_path[380];
    snprintf(qml_path, sizeof qml_path, "%s/ControlCenter.qml", f->qml_dir);
    const char *qml_src = "// stub\nText { text: view.tr(\"Power Off\") }\n";
    write_file_atomic(qml_path, qml_src, strlen(qml_src), 0644);

    f->cfg = cJSON_Parse(cfg_json ? cfg_json : "{\"prefs\":{\"reduceTransparency\":true}}");
    f->running_apps = cJSON_CreateArray();

    LunaTestHooks hooks = { .call = fx_luna_call, .hook_ctx = f };
    luna_set_test_hooks(&hooks);

    static const char *const settings_apps[] = { "com.palm.app.settings" };
    OverlayOpts opts = {
        .loop = loop,
        .control = fx_control,
        .app_dir = f->app_dir,
        .native_id = "com.github.pbalazaar.homeplus",
        .port = 47823,
        .token = "tok",
        .settings_apps = settings_apps,
        .settings_apps_count = 1,
        .ctx = f,
        .read_config = fx_read_cfg,
        .hc_installed = fx_hc_inst,
        .hc_request = fx_hc_req,
        .pic_ctx = f,
        .pic_pause = fx_pic_pause,
        .pic_resume = fx_pic_resume,
        .preload_keys_on = fx_preload_keys,
        .preload_delay_ms = 30,
        .preload_app_ms = PRELOAD_APP,
        .api_running = fx_api_running,
        .image_file = fx_image_file,
        .emit = fx_emit,
        .clear_wake = fx_clear_wake,
        .is_uninstalling = fx_uninstalling,
        .get_last_foreground = fx_last_fg,
        .quick_settings = fx_qs,
        .input_picker = fx_ip,
        .opened_timeout_ms = opened_ms > 0 ? opened_ms : 120,
        .home_chooser_close_ms = 120,
        .home_chooser_exit_delay_ms = 25,
        .frames_in = f->frames_in,
        .capture_timeout_ms = 120,
        .capture_rate = cap_rate > 0 ? (double)cap_rate : 20.0,
        .capture_retry_ms = "80,160,240",
        .skip_stale_cleanup = 1
    };
    return overlay_new(&opts);
}

static void fx_cleanup(OvFixture *f, Overlay *ov)
{
    overlay_free(ov);
    for (int i = 0; i < f->ncalls; i++) {
        free(f->calls[i].uri);
        cJSON_Delete(f->calls[i].params);
    }
    free(f->calls);
    cJSON_Delete(f->cfg);
    cJSON_Delete(f->running_apps);
    rm_rf(f->dir);
}

typedef struct {
    int done;
    int ok;
    cJSON *json;
    char err[256];
    int has_err;
} EvRes;

static void on_open_res(int ok, const char *err, void *ctx)
{
    EvRes *r = ctx;
    r->done = 1;
    r->ok = ok;
    if (err) { r->has_err = 1; snprintf(r->err, sizeof r->err, "%s", err); }
}

static void on_ev_res(cJSON *json, const char *err, void *ctx)
{
    EvRes *r = ctx;
    r->done = 1;
    r->json = json;
    if (err) { r->has_err = 1; snprintf(r->err, sizeof r->err, "%s", err); }
}

static EvRes send_event_sync(Overlay *ov, const char *json_str)
{
    EvRes r = { 0 };
    cJSON *p = cJSON_Parse(json_str);
    overlay_event(ov, p, on_ev_res, &r);
    cJSON_Delete(p);
    return r;
}

/* ------------------------------------------------------------------ 5 lifecycle tests */

static void test_01_early_opened_before_launch_resolves(Loop *loop)
{
    OvFixture f;
    Overlay *ov = fx_init(&f, loop, NULL, 120, 20);
    f.hold_launch_at = 1;

    EvRes open_r = { 0 };
    overlay_open(ov, "", on_open_res, &open_r);
    CHECK(f.held_launch.active && !open_r.done, "t1 launch held");

    EvRes ev = send_event_sync(ov, "{\"event\":\"opened\"}");
    CHECK(ev.done && !ev.has_err, "t1 early opened ok");
    cJSON_Delete(ev.json);

    release_held_launch(&f);
    CHECK(open_r.done && open_r.ok == 1, "t1 open resolved true");
    CHECK(overlay_is_open(ov) == 1, "t1 overlay is open");

    pump_ms(loop, 200);
    CHECK(overlay_is_open(ov) == 1, "t1 stays open past opened-timeout");
    CHECK(f.qs_calls == 0, "t1 no Quick Settings fallback");
    CHECK(count_calls(&f, "/closeByAppId") == 0, "t1 never closed");

    fx_cleanup(&f, ov);
}

static void test_02_early_closed_before_launch_resolves(Loop *loop)
{
    OvFixture f;
    Overlay *ov = fx_init(&f, loop, NULL, 120, 20);
    f.hold_launch_at = 1;

    EvRes open_r = { 0 };
    overlay_open(ov, "", on_open_res, &open_r);
    CHECK(f.held_launch.active, "t2 launch held");

    EvRes ev = send_event_sync(ov, "{\"event\":\"closed\"}");
    CHECK(ev.done && !ev.has_err, "t2 early closed ok");
    cJSON_Delete(ev.json);

    release_held_launch(&f);
    CHECK(open_r.done && open_r.ok == 1, "t2 open resolved true");
    CHECK(overlay_is_open(ov) == 0, "t2 remains closed");

    pump_ms(loop, 200);
    CHECK(f.qs_calls == 0, "t2 no fallback");
    CHECK(count_dir_entries(f.frames_in) == 0, "t2 no leaked frames dir");

    fx_cleanup(&f, ov);
}

static void test_03_early_failed_before_launch_resolves(Loop *loop)
{
    OvFixture f;
    Overlay *ov = fx_init(&f, loop, NULL, 120, 20);
    f.hold_launch_at = 1;

    EvRes open_r = { 0 };
    overlay_open(ov, "", on_open_res, &open_r);
    CHECK(f.held_launch.active, "t3 launch held");

    EvRes ev = send_event_sync(ov, "{\"event\":\"failed\",\"error\":\"qml load error\"}");
    CHECK(ev.done && !ev.has_err, "t3 early failed ok");
    cJSON_Delete(ev.json);

    release_held_launch(&f);
    CHECK(open_r.done && open_r.ok == 1, "t3 open resolved true");
    CHECK(overlay_is_open(ov) == 0, "t3 stays closed");

    pump_ms(loop, 200);
    CHECK(f.qs_calls == 1, "t3 fallback fired exactly once (got %d)", f.qs_calls);

    fx_cleanup(&f, ov);
}

static void test_04_toggle_close_early_closed(Loop *loop)
{
    OvFixture f;
    Overlay *ov = fx_init(&f, loop, NULL, 120, 20);
    f.hold_launch_at = 2;

    EvRes r1 = { 0 };
    overlay_open(ov, "", on_open_res, &r1);
    CHECK(r1.done && r1.ok == 1, "t4 first open");
    EvRes ev = send_event_sync(ov, "{\"event\":\"opened\"}");
    cJSON_Delete(ev.json);
    CHECK(overlay_is_open(ov) == 1, "t4 open");

    EvRes r2 = { 0 };
    overlay_open(ov, "", on_open_res, &r2);
    CHECK(f.held_launch.active, "t4 second launch held");

    ev = send_event_sync(ov, "{\"event\":\"closed\"}");
    cJSON_Delete(ev.json);
    release_held_launch(&f);

    CHECK(r2.done && r2.ok == 1, "t4 second resolved");
    CHECK(overlay_is_open(ov) == 0, "t4 closed");

    pump_ms(loop, 200);
    CHECK(f.qs_calls == 0, "t4 toggle-close never falls back");
    CHECK(count_dir_entries(f.frames_in) == 0, "t4 no leaked frames dir");

    fx_cleanup(&f, ov);
}

static void test_05_sync_frames_only_when_both_solid_modes_off(Loop *loop)
{
    OvFixture f;
    Overlay *ov = fx_init(&f, loop, "{\"prefs\":{\"reduceTransparency\":true}}", 500, 20);
    EvRes r = { 0 };
    overlay_open(ov, "", on_open_res, &r);
    CHECK(r.done && r.ok == 1, "t5 opened");
    EvRes ev = send_event_sync(ov, "{\"event\":\"opened\"}");
    cJSON_Delete(ev.json);

    char fbuf[512];
    overlay_frame_file(ov, fbuf, sizeof fbuf);
    CHECK_STR(fbuf, "", "t5 starts without frames");

    cJSON *p1 = cJSON_Parse("{\"reduceTransparency\":false,\"highContrast\":true}");
    overlay_sync_frames(ov, p1);
    cJSON_Delete(p1);
    overlay_frame_file(ov, fbuf, sizeof fbuf);
    CHECK_STR(fbuf, "", "t5 highContrast keeps frames stopped");

    cJSON *p2 = cJSON_Parse("{\"reduceTransparency\":false,\"highContrast\":false}");
    overlay_sync_frames(ov, p2);
    cJSON_Delete(p2);
    overlay_frame_file(ov, fbuf, sizeof fbuf);
    CHECK(ends_with(fbuf, "/frame.png"), "t5 frames started: %s", fbuf);

    fx_cleanup(&f, ov);
}

/* ------------------------------------------------------------------ 7 state-machine & capture tests */

static void test_06_qml_symlink_and_words(Loop *loop)
{
    OvFixture f;
    Overlay *ov = fx_init(&f, loop, "{\"prefs\":{\"reduceTransparency\":true}}", 500, 20);

    /* Create stale qml-old symlink and check it gets removed. */
    char old_link[320];
    snprintf(old_link, sizeof old_link, "%s/qml-old", f.app_dir);
    CHECK(symlink("qml", old_link) == 0, "t6 old symlink");

    /* English: no words field */
    lang_clear();
    EvRes r = { 0 };
    overlay_open(ov, "", on_open_res, &r);
    CHECK(r.done && r.ok == 1, "t6 open en");
    const RecCall *lc = last_call(&f, "/launch");
    const char *main_url = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(lc->params, "main"));
    CHECK(main_url && strstr(main_url, "/qml-") && ends_with(main_url, "/ControlCenter.qml"), "t6 qml-<mtime36>: %s", main_url ? main_url : "");
    struct stat st;
    CHECK(lstat(old_link, &st) < 0, "t6 qml-old cleaned up");
    const cJSON *params = cJSON_GetObjectItemCaseSensitive(lc->params, "params");
    CHECK(cJSON_GetObjectItemCaseSensitive(params, "words") == NULL, "t6 no words in English");

    /* Non-English: words included with translated QML string */
    char ldir[320];
    snprintf(ldir, sizeof ldir, "%s/locales", f.dir);
    mkdir_p(ldir, 0755);
    char lfile[360];
    snprintf(lfile, sizeof lfile, "%s/de.json", ldir);
    const char *de = "{\"name\":\"Deutsch\",\"status\":\"draft\",\"tmdb\":\"de-DE\",\"strings\":{\"Power Off\":\"Ausschalten\"}}";
    write_file_atomic(lfile, de, strlen(de), 0600);
    CHECK(lang_use("de", ldir) == 1, "t6 lang_use de");

    EvRes ev = send_event_sync(ov, "{\"event\":\"closed\"}");
    cJSON_Delete(ev.json);
    r = (EvRes){ 0 };
    overlay_open(ov, "", on_open_res, &r);
    CHECK(r.done && r.ok == 1, "t6 open de");
    lc = last_call(&f, "/launch");
    params = cJSON_GetObjectItemCaseSensitive(lc->params, "params");
    const cJSON *words = cJSON_GetObjectItemCaseSensitive(params, "words");
    CHECK(cJSON_IsObject(words), "t6 words object present");
    CHECK_STR(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(words, "Power Off")), "Ausschalten", "t6 translated word");

    lang_clear();
    fx_cleanup(&f, ov);
}

static void test_07_opened_timeout_fallback(Loop *loop)
{
    OvFixture f;
    Overlay *ov = fx_init(&f, loop, "{\"prefs\":{\"reduceTransparency\":false}}", 100, 20);

    /* Settings key silent failure -> Quick Settings */
    EvRes r = { 0 };
    overlay_open(ov, "", on_open_res, &r);
    CHECK(r.done && r.ok == 1 && overlay_is_open(ov), "t7 open settings");
    pump_until(loop, &f.qs_calls, 1000);
    CHECK(f.qs_calls == 1, "t7 Quick Settings fallback");
    CHECK(overlay_is_open(ov) == 0, "t7 overlay reset");
    CHECK(count_calls(&f, "/closeByAppId") >= 1, "t7 closeByAppId sent");
    CHECK(count_dir_entries(f.frames_in) == 0, "t7 frames dir cleaned");

    /* Input key silent failure -> Input picker */
    r = (EvRes){ 0 };
    overlay_open(ov, "inputs", on_open_res, &r);
    CHECK(r.done && r.ok == 1, "t7 open inputs");
    pump_until(loop, &f.ip_calls, 1000);
    CHECK(f.ip_calls == 1, "t7 Input picker fallback");
    CHECK(count_dir_entries(f.frames_in) == 0, "t7 inputs frames dir cleaned");

    fx_cleanup(&f, ov);
}

static void test_08_capture_bright_same_dark_and_waiters(Loop *loop)
{
    OvFixture f;
    Overlay *ov = fx_init(&f, loop, "{\"prefs\":{\"reduceTransparency\":false}}", 2000, 25);
    f.cap_mode = 0; /* constant bright PNG -> DISPLAY creates picture, VIDEO gets 'same' */

    EvRes r = { 0 };
    overlay_open(ov, "", on_open_res, &r);
    CHECK(r.done && r.ok == 1, "t8 open");
    EvRes ev = send_event_sync(ov, "{\"event\":\"opened\"}");
    cJSON_Delete(ev.json);

    /* Immediate frame query (after=0) returns picture=true from DISPLAY snapshot */
    EvRes f1 = send_event_sync(ov, "{\"event\":\"frame\",\"after\":0}");
    CHECK(f1.done && cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(f1.json, "picture")), "t8 f1 picture true");
    int n1 = (int)cJSON_GetNumberValue(cJSON_GetObjectItemCaseSensitive(f1.json, "n"));
    cJSON_Delete(f1.json);

    /* Identical consecutive VIDEO frames do NOT increment n */
    pump_ms(loop, 120);
    EvRes f2 = send_event_sync(ov, "{\"event\":\"frame\",\"after\":0}");
    int n2 = (int)cJSON_GetNumberValue(cJSON_GetObjectItemCaseSensitive(f2.json, "n"));
    CHECK(n2 == n1, "t8 identical frames deduped (n1=%d n2=%d)", n1, n2);
    cJSON_Delete(f2.json);

    /* Long-poll waiter wakes immediately when moving frame arrives */
    EvRes wait_r = { 0 };
    char ask[64];
    snprintf(ask, sizeof ask, "{\"event\":\"frame\",\"after\":%d}", n2);
    cJSON *ask_j = cJSON_Parse(ask);
    uint64_t wid = overlay_event(ov, ask_j, on_ev_res, &wait_r);
    cJSON_Delete(ask_j);
    CHECK(wid > 0 && !wait_r.done, "t8 waiter parked");

    f.cap_mode = 2; /* moving bright frames */
    pump_until(loop, &wait_r.done, 1000);
    CHECK(wait_r.done && cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(wait_r.json, "picture")), "t8 waiter woken with moving frame");
    int n3 = (int)cJSON_GetNumberValue(cJSON_GetObjectItemCaseSensitive(wait_r.json, "n"));
    CHECK(n3 > n2, "t8 n advanced");
    cJSON_Delete(wait_r.json);

    /* Video goes dark (luma < 24): frame.png removed, waiter woken with picture=false */
    f.cap_mode = 1; /* dark PNG */
    EvRes dark_r = { 0 };
    for (int i = 0; i < 3; i++) { /* a moving frame taken just before may still come first: the panel then asks again */
        snprintf(ask, sizeof ask, "{\"event\":\"frame\",\"after\":%d}", n3);
        ask_j = cJSON_Parse(ask);
        overlay_event(ov, ask_j, on_ev_res, &dark_r);
        cJSON_Delete(ask_j);
        pump_until(loop, &dark_r.done, 1000);
        if (!dark_r.done || !cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(dark_r.json, "picture"))) break;
        n3 = (int)cJSON_GetNumberValue(cJSON_GetObjectItemCaseSensitive(dark_r.json, "n"));
        cJSON_Delete(dark_r.json);
        dark_r = (EvRes){ 0 };
    }
    CHECK(dark_r.done && cJSON_IsFalse(cJSON_GetObjectItemCaseSensitive(dark_r.json, "picture")), "t8 dark clears glass");
    cJSON_Delete(dark_r.json);

    ev = send_event_sync(ov, "{\"event\":\"closed\"}");
    cJSON_Delete(ev.json);
    pump_ms(loop, 80);
    CHECK(count_dir_entries(f.frames_in) == 0, "t8 frames dir removed on close");

    fx_cleanup(&f, ov);
}

/* A picture that stays as it is is captured less often; one that changes, at the full rate again at once */
static void test_08b_still_picture_captured_less(Loop *loop)
{
    OvFixture f;
    Overlay *ov = fx_init(&f, loop, "{\"prefs\":{\"reduceTransparency\":false}}", 2000, 25);
    f.cap_mode = 0; /* the same each time */
    EvRes r = { 0 };
    overlay_open(ov, "", on_open_res, &r);
    CHECK(r.done && r.ok == 1, "t8b open");
    EvRes ev = send_event_sync(ov, "{\"event\":\"opened\"}");
    cJSON_Delete(ev.json);

    pump_ms(loop, 1000); /* 25 of them, at the full rate */
    CHECK(f.cap_count >= 5 && f.cap_count <= 10, "t8b a still picture: %d captures in a second", f.cap_count);

    f.cap_mode = 2; /* another each time */
    int was = f.cap_count;
    for (int i = 0; i < 60 && f.cap_count < was + 2; i++) pump_ms(loop, 10);
    CHECK(f.cap_count >= was + 2, "t8b the change is seen");
    was = f.cap_count;
    /* 6 more take 0.24 s at the full rate (a busy computer needs longer), and 1.5 s at a still picture's quickest, 4 a second */
    for (int64_t end = monotonic_ms() + 1200; monotonic_ms() < end && f.cap_count < was + 6;) pump_ms(loop, 10);
    CHECK(f.cap_count >= was + 6, "t8b and followed at the full rate: %d in 1.2 s", f.cap_count - was);

    ev = send_event_sync(ov, "{\"event\":\"closed\"}");
    cJSON_Delete(ev.json);
    pump_ms(loop, 80);
    fx_cleanup(&f, ov);
}

static void test_09_capture_timeout_serialization(Loop *loop)
{
    OvFixture f;
    Overlay *ov = fx_init(&f, loop, "{\"prefs\":{\"reduceTransparency\":false}}", 2000, 25);
    f.cap_mode = 4; /* hold first capture (DISPLAY) */

    EvRes r = { 0 };
    overlay_open(ov, "", on_open_res, &r);
    CHECK(r.done && r.ok == 1, "t9 open");
    EvRes ev = send_event_sync(ov, "{\"event\":\"opened\"}");
    cJSON_Delete(ev.json);
    CHECK(f.held_cap.active == 1 && f.cap_count == 1, "t9 DISPLAY held");

    /* Wait past capture_timeout_ms (120ms): timed out, yet second capture MUST NOT overlap! */
    pump_ms(loop, 220);
    CHECK(f.cap_count == 1 && f.cap_overlap_seen == 0, "t9 next capture waits for timed-out Luna call");

    /* Late reply writes a file, which must be deleted immediately and unblock queue */
    f.cap_mode = 2;
    char late_file[1200];
    snprintf(late_file, sizeof late_file, "%s", f.held_cap.path);
    release_held_cap(&f, 1);
    struct stat st;
    CHECK(lstat(late_file, &st) < 0, "t9 late capture file deleted");
    pump_ms(loop, 100);
    CHECK(f.cap_count >= 2 && f.cap_overlap_seen == 0, "t9 next capture proceeded without overlap");

    fx_cleanup(&f, ov);
}

static void test_10_blur_over_video_piccap_pause(Loop *loop)
{
    OvFixture f;
    Overlay *ov = fx_init(&f, loop, "{\"prefs\":{\"reduceTransparency\":false,\"ccBlurVideo\":true}}", 2000, 25);
    f.cap_mode = 0;

    EvRes r = { 0 };
    overlay_open(ov, "", on_open_res, &r);
    CHECK(r.done && r.ok == 1, "t10 open");
    EvRes ev = send_event_sync(ov, "{\"event\":\"opened\"}");
    cJSON_Delete(ev.json);
    pump_until(loop, &f.pic_pause_calls, 500);
    CHECK(f.pic_pause_calls == 1 && f.pic_paused == 1, "t10 PicCap paused");

    /* Live toggle off while open -> resumes immediately */
    overlay_set_frame_blur(ov, 0);
    pump_until(loop, &f.pic_resume_calls, 500);
    CHECK(f.pic_resume_calls == 1 && f.pic_paused == 0, "t10 PicCap resumed on live toggle");

    /* Live toggle on again, then close -> resumes on close */
    overlay_set_frame_blur(ov, 1);
    pump_ms(loop, 80);
    CHECK(f.pic_pause_calls == 2 && f.pic_paused == 1, "t10 PicCap paused again");
    ev = send_event_sync(ov, "{\"event\":\"closed\"}");
    cJSON_Delete(ev.json);
    pump_ms(loop, 80);
    CHECK(f.pic_resume_calls == 2 && f.pic_paused == 0, "t10 PicCap resumed on close");

    fx_cleanup(&f, ov);
}

static void test_11_deferred_home_chooser_and_safety_timer(Loop *loop)
{
    OvFixture f;
    Overlay *ov = fx_init(&f, loop, "{\"prefs\":{\"reduceTransparency\":true}}", 2000, 20);
    f.hc_inst = 0;
    char err[128] = { 0 };
    CHECK(overlay_defer_home_chooser(ov, err, sizeof err) < 0, "t11 refuses when not installed");
    CHECK_STR(err, "Home Chooser isn't installed", "t11 err text");

    f.hc_inst = 1;
    EvRes r = { 0 };
    overlay_open(ov, "", on_open_res, &r);
    EvRes ev = send_event_sync(ov, "{\"event\":\"opened\"}");
    cJSON_Delete(ev.json);

    CHECK(overlay_defer_home_chooser(ov, err, sizeof err) == 0, "t11 defer ok");
    pump_ms(loop, 40);
    CHECK(f.hc_requests == 0, "t11 not launched before closed");

    /* Duplicate closed events still launch Home Chooser exactly once after exit delay */
    ev = send_event_sync(ov, "{\"event\":\"closed\"}"); cJSON_Delete(ev.json);
    ev = send_event_sync(ov, "{\"event\":\"closed\"}"); cJSON_Delete(ev.json);
    pump_until(loop, &f.hc_requests, 500);
    pump_ms(loop, 60);
    CHECK(f.hc_requests == 1, "t11 launched once after closed (got %d)", f.hc_requests);
    CHECK_STR(f.last_hc_id, "com.github.pbalazaar.homeplus", "t11 native id");

    /* Missed closed event -> safety timer closes overlay and launches Home Chooser */
    r = (EvRes){ 0 };
    overlay_open(ov, "", on_open_res, &r);
    ev = send_event_sync(ov, "{\"event\":\"opened\"}"); cJSON_Delete(ev.json);
    CHECK(overlay_defer_home_chooser(ov, err, sizeof err) == 0, "t11 defer 2");
    pump_ms(loop, 200);
    CHECK(f.hc_requests == 2, "t11 safety timer fired (got %d)", f.hc_requests);
    CHECK(overlay_is_open(ov) == 0, "t11 overlay closed by safety timer");

    fx_cleanup(&f, ov);
}

static void test_12_events_open_recents_again_and_cancel_wait(Loop *loop)
{
    OvFixture f;
    Overlay *ov = fx_init(&f, loop, "{\"prefs\":{\"reduceTransparency\":true}}", 2000, 20);
    cJSON_Delete(f.running_apps);
    f.running_apps = cJSON_Parse("[{\"id\":\"netflix\",\"title\":\"Netflix\",\"color\":\"#e50914\",\"icon\":\"/icon/netflix\"},{\"id\":\"youtube\",\"title\":\"YouTube\",\"color\":\"#ff0000\",\"icon\":\"\"}]");

    /* Recents with space in icon path -> encoded file:// URI */
    EvRes rec = send_event_sync(ov, "{\"event\":\"recents\"}");
    CHECK(rec.done && !rec.has_err, "t12 recents ok");
    CHECK_STR(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(rec.json, "front")), "netflix", "t12 front");
    const cJSON *apps = cJSON_GetObjectItemCaseSensitive(rec.json, "apps");
    CHECK_STR(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(cJSON_GetArrayItem(apps, 0), "icon")),
              "file:///tmp/my%20icons/netflix.png", "t12 encoded icon uri");
    CHECK_STR(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(cJSON_GetArrayItem(apps, 1), "icon")), "", "t12 empty icon");
    cJSON_Delete(rec.json);

    /* event:"open" network, homeTarget, settingsApp, runningApp, and reject evil app/target */
    EvRes ev = send_event_sync(ov, "{\"event\":\"open\",\"target\":\"network\"}");
    CHECK(ev.done && !ev.has_err, "t12 network");
    CHECK_STR(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(last_call(&f, "/launch")->params, "id")),
              "com.webos.app.firstuse-overlay", "t12 firstuse-overlay");
    cJSON_Delete(ev.json);

    ev = send_event_sync(ov, "{\"event\":\"open\",\"target\":\"settings\"}");
    CHECK(ev.done && !ev.has_err, "t12 target settings");
    CHECK_STR(f.last_emit, "settings", "t12 emitted settings");
    CHECK_STR(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(last_call(&f, "/launch")->params, "id")),
              "com.github.pbalazaar.homeplus", "t12 launched homeplus");
    cJSON_Delete(ev.json);

    ev = send_event_sync(ov, "{\"event\":\"open\",\"app\":\"com.palm.app.settings\"}");
    CHECK(ev.done && !ev.has_err && f.clear_wake_calls == 1, "t12 settings app allowed");
    cJSON_Delete(ev.json);

    ev = send_event_sync(ov, "{\"event\":\"open\",\"app\":\"youtube\"}");
    CHECK(ev.done && !ev.has_err && f.clear_wake_calls == 2, "t12 running app allowed");
    cJSON_Delete(ev.json);

    ev = send_event_sync(ov, "{\"event\":\"open\",\"app\":\"com.evil.app\"}");
    CHECK(ev.done && ev.has_err && strstr(ev.err, "not an app it offered"), "t12 evil app rejected");

    ev = send_event_sync(ov, "{\"event\":\"open\",\"target\":\"../../etc\"}");
    CHECK(ev.done && ev.has_err, "t12 traversal target rejected");

    /* againInput */
    int again_done = 0;
    overlay_again_input(ov, NULL, &again_done);
    const RecCall *ac = last_call(&f, "/launch");
    CHECK_STR(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(
        cJSON_GetObjectItemCaseSensitive(ac->params, "params"), "again")), "input", "t12 again input");

    /* cancel_wait drops long-poll cleanly without invoking callback */
    EvRes w = { 0 };
    cJSON *ask = cJSON_Parse("{\"event\":\"frame\",\"after\":999}");
    uint64_t wid = overlay_event(ov, ask, on_ev_res, &w);
    cJSON_Delete(ask);
    CHECK(wid > 0 && !w.done, "t12 waiter parked");
    overlay_cancel_wait(ov, wid);
    pump_ms(loop, 30);
    CHECK(!w.done, "t12 cancelled waiter never fires");

    fx_cleanup(&f, ov);
}

static void test_13_behind_a_receiver(Loop *loop)
{
    OvFixture f;
    ControlOpts copts = { .read_config = fx_read_cfg, .write_config = fx_write_cfg, .config_ctx = &f };
    f.cfg = NULL; /* (control_new reads it) */
    fx_control = control_new(&copts);
    Overlay *ov = fx_init(&f, loop, NULL, 120, 20);
    f.eim_reply = "{\"returnValue\":true,\"devices\":[{\"appId\":\"com.webos.app.hdmi3\",\"label\":\"AVR\",\"hdmiPlugIn\":true,"
        "\"subList\":[{\"id\":\"SIMPLINK\",\"uniqueId\":11,\"depth\":2,\"osdName\":\"Blu-ray\",\"physicalAddress\":8960}]}]}";

    EvRes open_r = { 0 };
    overlay_open(ov, "inputs", on_open_res, &open_r);
    CHECK(open_r.done && open_r.ok, "t13 open");
    const RecCall *lc = last_call(&f, "systemUIManager/launch");
    char *got = lc ? cJSON_PrintUnformatted(lc->params) : NULL;
    CHECK(got && strstr(got, "com.webos.app.hdmi3#11#2300"), "t13 the player offered: %s", got ? got : "no launch");
    free(got);

    EvRes ev = send_event_sync(ov, "{\"event\":\"open\",\"app\":\"com.webos.app.hdmi3#11#2300\"}");
    CHECK(ev.done && !ev.has_err, "t13 opens: %s", ev.err);
    cJSON_Delete(ev.json);
    lc = last_call(&f, "applicationManager/launch");
    got = lc ? cJSON_PrintUnformatted(lc->params) : NULL;
    CHECK_STR(got, "{\"id\":\"com.webos.app.hdmi3\",\"params\":{\"id\":\"uniqueId\",\"value\":\"11\",\"PhysicalAddress\":\"2300\"}}",
              "t13 on its port");
    free(got);

    ev = send_event_sync(ov, "{\"event\":\"open\",\"app\":\"com.webos.app.hdmi3#12#2400\"}");
    CHECK(ev.done && ev.has_err && strcmp(ev.err, "not an app it offered: com.webos.app.hdmi3#12#2400") == 0,
          "t13 only one it offered: %s", ev.err);
    cJSON_Delete(ev.json);

    fx_cleanup(&f, ov);
    control_free(fx_control);
    fx_control = NULL;
}

static void rest(Overlay *ov) /* Home+ says that nobody's at the remote */
{
    EvRes r = send_event_sync(ov, "{\"event\":\"rest\"}");
    CHECK(r.done && r.json && !r.has_err, "t14 the word is answered");
    cJSON_Delete(r.json);
}

/* LG's compositor reads the panel's files ahead, and nothing on screen moves while it does. So it's when nobody's at the
 * remote: Home+ in front says so, once it's asked; another app has been in front for long enough */
static void test_14_preload_when_nobody_is_at_the_remote(Loop *loop)
{
    static const char HOME[] = "com.github.pbalazaar.homeplus";
    setenv("HOMEPLUS_LUNA_MOCK", "127.0.0.1:1", 1); /* (only root preloads) */
    setenv("HOMEPLUS_MOCK_UID", "0", 1);
    OvFixture f;

    /* Home+ in front */
    Overlay *ov = fx_init(&f, loop, NULL, 0, 0);
    f.front = HOME;
    overlay_start_preload(ov);
    overlay_in_front(ov, HOME);
    rest(ov);
    CHECK(!f.rests && !f.launch_count, "t14 nothing as the service starts, whatever comes to the front");
    pump_until(loop, &f.rests, 2000);
    CHECK(f.rests == 1, "t14 Home+ is asked, %d", f.rests);
    pump_ms(loop, PRELOAD_APP + 50);
    CHECK(!f.launch_count, "t14 and waited for, however long it's in front");
    overlay_in_front(ov, "netflix");
    overlay_in_front(ov, HOME);
    CHECK(f.rests == 2, "t14 asked again as it's back");
    pump_ms(loop, PRELOAD_APP + 50);
    CHECK(!f.launch_count, "t14 the app it's back from has no time of its own left");
    rest(ov);
    const RecCall *lc = last_call(&f, "systemUIManager/launch");
    const cJSON *params = lc ? cJSON_GetObjectItemCaseSensitive(lc->params, "params") : NULL;
    CHECK(f.launch_count == 1 && cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(params, "preload")), "t14 at its word they're read");
    rest(ov);
    overlay_in_front(ov, "netflix");
    pump_ms(loop, PRELOAD_APP + 50);
    overlay_in_front(ov, HOME);
    CHECK(f.launch_count == 1 && f.rests == 2, "t14 once, and nothing's asked after");
    fx_cleanup(&f, ov);

    /* another app in front: after its time, which begins anew with the next one */
    ov = fx_init(&f, loop, NULL, 0, 0);
    int64_t since = monotonic_ms();
    overlay_start_preload(ov);
    pump_until(loop, &f.keys_asked, 2000);
    pump_ms(loop, PRELOAD_APP / 2);
    if (f.launch_count) { /* (this computer stood still meanwhile) */
        CHECK(monotonic_ms() - since >= 30 + PRELOAD_APP, "t14 not before its time, %d ms", (int)(monotonic_ms() - since));
    } else {
        since = monotonic_ms();
        overlay_in_front(ov, "youtube");
        pump_until(loop, &f.launch_count, 2000);
        CHECK(monotonic_ms() - since >= PRELOAD_APP, "t14 the next one has its own, %d ms", (int)(monotonic_ms() - since));
    }
    CHECK(f.launch_count == 1 && !f.rests, "t14 an app isn't asked");
    fx_cleanup(&f, ov);

    /* the panel opened first: its files are read by then */
    ov = fx_init(&f, loop, NULL, 0, 0);
    f.front = HOME;
    overlay_start_preload(ov);
    pump_until(loop, &f.rests, 2000);
    EvRes r = { 0 };
    overlay_open(ov, "", on_open_res, &r);
    EvRes ev = send_event_sync(ov, "{\"event\":\"opened\"}");
    cJSON_Delete(ev.json);
    ev = send_event_sync(ov, "{\"event\":\"closed\"}");
    cJSON_Delete(ev.json);
    rest(ov);
    overlay_in_front(ov, "netflix");
    overlay_in_front(ov, HOME);
    CHECK(r.ok && f.launch_count == 1 && f.rests == 1, "t14 not after it was opened: %d launches, asked %d times", f.launch_count, f.rests);
    fx_cleanup(&f, ov);

    /* ...as the service starts, too */
    ov = fx_init(&f, loop, NULL, 0, 0);
    f.front = HOME;
    overlay_start_preload(ov);
    memset(&r, 0, sizeof r);
    overlay_open(ov, "", on_open_res, &r);
    ev = send_event_sync(ov, "{\"event\":\"opened\"}");
    cJSON_Delete(ev.json);
    pump_ms(loop, 100);
    CHECK(r.ok && f.launch_count == 1 && !f.rests, "t14 nor is it asked then");
    fx_cleanup(&f, ov);

    /* no key opens the panel: nothing to read ahead, till one does */
    ov = fx_init(&f, loop, NULL, 0, 0);
    f.front = HOME;
    f.no_keys = 1;
    overlay_start_preload(ov);
    pump_until(loop, &f.keys_asked, 2000);
    CHECK(f.keys_asked && !f.rests, "t14 with neither key, Home+ isn't asked");
    f.no_keys = 0;
    overlay_in_front(ov, "netflix");
    overlay_in_front(ov, HOME);
    CHECK(f.rests == 1, "t14 with one, at the next return");
    f.no_keys = 1;
    rest(ov);
    CHECK(!f.launch_count, "t14 its word comes to nothing if the key was turned off meanwhile");
    fx_cleanup(&f, ov);
    unsetenv("HOMEPLUS_LUNA_MOCK");
    unsetenv("HOMEPLUS_MOCK_UID");
}

int main(void)
{
    char logdir[] = "/tmp/homeplus-ov-log-XXXXXX";
    if (mkdtemp(logdir)) {
        char lp[256];
        snprintf(lp, sizeof lp, "%s/test.log", logdir);
        log_init(lp);
    }

    Loop *loop = loop_new();
    luna_init(loop, NULL);
    lang_clear();

    test_01_early_opened_before_launch_resolves(loop);
    test_02_early_closed_before_launch_resolves(loop);
    test_03_early_failed_before_launch_resolves(loop);
    test_04_toggle_close_early_closed(loop);
    test_05_sync_frames_only_when_both_solid_modes_off(loop);
    test_06_qml_symlink_and_words(loop);
    test_07_opened_timeout_fallback(loop);
    test_08_capture_bright_same_dark_and_waiters(loop);
    test_08b_still_picture_captured_less(loop);
    test_09_capture_timeout_serialization(loop);
    test_10_blur_over_video_piccap_pause(loop);
    test_11_deferred_home_chooser_and_safety_timer(loop);
    test_12_events_open_recents_again_and_cancel_wait(loop);
    test_13_behind_a_receiver(loop);
    test_14_preload_when_nobody_is_at_the_remote(loop);

    luna_set_test_hooks(NULL);
    luna_shutdown();
    loop_free(loop);
    rm_rf(logdir);

    if (failures) {
        printf("overlay_test: %d failure(s)\n", failures);
        return 1;
    }
    printf("overlay_test: ok (14 cases)\n");
    return 0;
}

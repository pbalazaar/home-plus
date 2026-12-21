/* Unit tests for service/src/ambient.c: HyperHDR's LEDs, PicCap's capture, and its pause for Blur Over Video. */
#include "ambient.h"
#include "http_client.h"
#include "http_server.h"
#include "lang.h"
#include "loop.h"
#include "luna_bus.h"
#include "util.h"
#include "work.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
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

/* ------------------------------------------------------------------ fake HyperHDR HTTP server */

typedef struct {
    int leds;
    int odd; /* 1: components that aren't a list; 2: LEDs that can't be switched */
} FakeHyperhdr;

static void hyperhdr_handler(HttpReq *req, void *ctx)
{
    FakeHyperhdr *fh = ctx;
    if (strcmp(http_req_path(req), "/json-rpc") != 0) {
        http_reply_empty(req, 404);
        return;
    }
    cJSON *cmd = http_req_json(req);
    const char *name = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(cmd, "command"));
    cJSON *tan = cJSON_GetObjectItemCaseSensitive(cmd, "tan");

    cJSON *resp = cJSON_CreateObject();
    if (name && strcmp(name, "serverinfo") == 0) {
        cJSON_AddStringToObject(resp, "command", "serverinfo");
        cJSON_AddTrueToObject(resp, "success");
        if (tan) cJSON_AddItemToObject(resp, "tan", cJSON_Duplicate(tan, 1));
        cJSON *info = cJSON_CreateObject();
        cJSON *comps = cJSON_CreateArray();
        cJSON *c1 = cJSON_CreateObject();
        cJSON_AddStringToObject(c1, "name", "ALL");
        cJSON_AddTrueToObject(c1, "enabled");
        cJSON_AddItemToArray(comps, c1);
        cJSON *c2 = cJSON_CreateObject();
        cJSON_AddStringToObject(c2, "name", "LEDDEVICE");
        cJSON_AddBoolToObject(c2, "enabled", fh->leds);
        cJSON_AddItemToArray(comps, c2);
        cJSON *c3 = cJSON_CreateObject();
        cJSON_AddStringToObject(c3, "name", "VIDEOGRABBER");
        cJSON_AddTrueToObject(c3, "enabled");
        cJSON_AddItemToArray(comps, c3);
        if (fh->odd == 1) {
            cJSON_AddStringToObject(info, "components", "none");
            cJSON_Delete(comps);
        } else {
            cJSON_AddItemToObject(info, "components", comps);
        }
        cJSON_AddItemToObject(resp, "info", info);
    } else if (name && strcmp(name, "componentstate") == 0) {
        const cJSON *cs = cJSON_GetObjectItemCaseSensitive(cmd, "componentstate");
        const char *comp = cs ? cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(cs, "component")) : NULL;
        if (comp && strcmp(comp, "LEDDEVICE") == 0 && fh->odd != 2) {
            fh->leds = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(cs, "state")) ? 1 : 0;
            cJSON_AddStringToObject(resp, "command", "componentstate");
            cJSON_AddTrueToObject(resp, "success");
            if (tan) cJSON_AddItemToObject(resp, "tan", cJSON_Duplicate(tan, 1));
        } else {
            cJSON_AddFalseToObject(resp, "success");
            cJSON_AddStringToObject(resp, "error", "unknown component");
        }
    } else {
        cJSON_AddFalseToObject(resp, "success");
        cJSON_AddStringToObject(resp, "error", "unknown command");
    }

    http_reply_json(req, 200, resp);
    cJSON_Delete(resp);
    cJSON_Delete(cmd);
}

/* ------------------------------------------------------------------ fake PicCap + Loader Luna */

typedef struct {
    int running;
    int start_calls;
    int stop_calls;
    int loader_calls;
    int numbers; /* flags as 1 and 0 */
} FakePicCap;

static LunaCallId fake_luna(const char *uri, const char *params, int timeout_ms,
                            LunaCallCb cb, void *ctx, void *hook_ctx)
{
    (void)params; (void)timeout_ms;
    FakePicCap *p = hook_ctx;
    cJSON *r = cJSON_CreateObject();
    if (strcmp(uri, "luna://org.webosbrew.piccap.service/status") == 0) {
        cJSON_AddTrueToObject(r, "returnValue");
        if (p->numbers) cJSON_AddNumberToObject(r, "isRunning", p->running);
        else cJSON_AddBoolToObject(r, "isRunning", p->running);
        cJSON_AddBoolToObject(r, "videoRunning", p->running);
    } else if (strcmp(uri, "luna://org.webosbrew.piccap.service/start") == 0) {
        p->start_calls++;
        p->running = 1;
        cJSON_AddTrueToObject(r, "returnValue");
    } else if (strcmp(uri, "luna://org.webosbrew.piccap.service/stop") == 0) {
        p->stop_calls++;
        p->running = 0;
        cJSON_AddTrueToObject(r, "returnValue");
    } else if (strcmp(uri, "luna://org.webosbrew.hyperhdr.loader.service/start") == 0) {
        p->loader_calls++;
        cJSON_AddTrueToObject(r, "returnValue");
    } else {
        cJSON_AddFalseToObject(r, "returnValue");
        cJSON_AddStringToObject(r, "errorText", "no such service");
    }
    if (cb) cb(r, ctx);
    cJSON_Delete(r);
    return 1;
}

/* ------------------------------------------------------------------ async helpers */

typedef struct {
    int done;
    int bool_val;
    int avail;
    int on;
    char value[64];
    char err[256];
    int has_err;
} WaitRes;

static void on_bool_cb(int ok, void *ctx)
{
    WaitRes *w = ctx;
    w->done = 1;
    w->bool_val = ok;
}

static void on_read_cb(int avail, int on, const char *value, const char *title, const char *err, void *ctx)
{
    (void)title;
    WaitRes *w = ctx;
    w->done = 1;
    w->avail = avail;
    w->on = on;
    if (value) snprintf(w->value, sizeof w->value, "%s", value);
    if (err) { w->has_err = 1; snprintf(w->err, sizeof w->err, "%s", err); }
}

static void on_done_cb(const char *err, void *ctx)
{
    WaitRes *w = ctx;
    w->done = 1;
    if (err) { w->has_err = 1; snprintf(w->err, sizeof w->err, "%s", err); }
}

static void pump_until(Loop *loop, int *flag, int max_ms)
{
    int64_t end = monotonic_ms() + max_ms;
    while (!*flag && monotonic_ms() < end) {
        loop_step(loop, 20);
    }
}

static void pump_ms(Loop *loop, int ms)
{
    int64_t end = monotonic_ms() + ms;
    while (monotonic_ms() < end) {
        int rem = (int)(end - monotonic_ms());
        loop_step(loop, rem > 20 ? 20 : (rem > 0 ? rem : 1));
    }
}

static char g_dir[256];
static char g_paused[300];
static char g_hdr_dir[300];
static char g_pic_dir[300];

static Ambient *make_ambient(Loop *loop, WorkPool *work, FakePicCap *pic,
                             const char *url, int has_hdr, int has_pic, int capturing)
{
    memset(pic, 0, sizeof *pic);
    pic->running = capturing;
    if (has_hdr) mkdir_p(g_hdr_dir, 0755); else rm_rf(g_hdr_dir);
    if (has_pic) mkdir_p(g_pic_dir, 0755); else rm_rf(g_pic_dir);

    setenv("HOMEPLUS_HYPERHDR", url ? url : "http://127.0.0.1:9/json-rpc", 1);
    setenv("HOMEPLUS_HYPERHDR_DIR", g_hdr_dir, 1);
    setenv("HOMEPLUS_PICCAP_DIR", g_pic_dir, 1);
    setenv("HOMEPLUS_PICCAP_PAUSED", g_paused, 1);
    setenv("HOMEPLUS_PICCAP_AGAIN_MS", "50", 1);

    LunaTestHooks hooks = { .call = fake_luna, .hook_ctx = pic };
    luna_set_test_hooks(&hooks);
    return ambient_new(loop, work);
}

static int file_exists(const char *p)
{
    struct stat st;
    return lstat(p, &st) == 0;
}

/* ------------------------------------------------------------------ 10 tests */

static void test_01_installed(Loop *loop, WorkPool *work)
{
    FakePicCap pic;
    Ambient *a = make_ambient(loop, work, &pic, NULL, 1, 1, 0);
    int n = 0;
    const ControlExtra *c = ambient_controls(a, &n);
    CHECK(n == 2, "t1 2 controls");
    WaitRes w1 = { 0 }, w2 = { 0 };
    c[0].available(c[0].ctx, on_bool_cb, &w1);
    c[1].available(c[1].ctx, on_bool_cb, &w2);
    CHECK(w1.done && w1.bool_val == 1, "t1 hdr installed");
    CHECK(w2.done && w2.bool_val == 1, "t1 piccap installed");
    ambient_free(a);

    a = make_ambient(loop, work, &pic, NULL, 0, 0, 0);
    c = ambient_controls(a, &n);
    w1 = (WaitRes){ 0 }; w2 = (WaitRes){ 0 };
    c[0].available(c[0].ctx, on_bool_cb, &w1);
    c[1].available(c[1].ctx, on_bool_cb, &w2);
    CHECK(w1.done && w1.bool_val == 0, "t1 hdr missing");
    CHECK(w2.done && w2.bool_val == 0, "t1 piccap missing");
    ambient_free(a);
}

static void test_02_hyperhdr_leds_toggle(Loop *loop, WorkPool *work)
{
    FakeHyperhdr fh = { .leds = 0 };
    HttpServer *srv = http_server_start(loop, "127.0.0.1", 0, hyperhdr_handler, &fh);
    CHECK(srv != NULL, "t2 start fake hyperhdr");
    char url[128];
    snprintf(url, sizeof url, "http://127.0.0.1:%d/json-rpc", http_server_port(srv));

    FakePicCap pic;
    Ambient *a = make_ambient(loop, work, &pic, url, 1, 1, 0);
    const ControlExtra *c = ambient_controls(a, NULL);

    WaitRes w = { 0 };
    c[0].read(c[0].ctx, on_read_cb, &w);
    pump_until(loop, &w.done, 3000);
    CHECK(w.done && !w.has_err && w.on == 0, "t2 leds off");
    CHECK_STR(w.value, "Off", "t2 Off");

    w = (WaitRes){ 0 };
    c[0].run(c[0].ctx, on_done_cb, &w);
    pump_until(loop, &w.done, 3000);
    CHECK(w.done && !w.has_err && fh.leds == 1, "t2 leds turned on");

    w = (WaitRes){ 0 };
    c[0].read(c[0].ctx, on_read_cb, &w);
    pump_until(loop, &w.done, 3000);
    CHECK(w.done && !w.has_err && w.on == 1, "t2 leds on");
    CHECK_STR(w.value, "On", "t2 On");

    w = (WaitRes){ 0 };
    c[0].run(c[0].ctx, on_done_cb, &w);
    pump_until(loop, &w.done, 3000);
    CHECK(w.done && !w.has_err && fh.leds == 0, "t2 leds turned off");

    ambient_free(a);
    http_server_stop(srv);
}

static void test_03_hyperhdr_not_running_starts_loader(Loop *loop, WorkPool *work)
{
    FakePicCap pic;
    Ambient *a = make_ambient(loop, work, &pic, "http://127.0.0.1:9/json-rpc", 1, 1, 0);
    const ControlExtra *c = ambient_controls(a, NULL);

    WaitRes w = { 0 };
    c[0].read(c[0].ctx, on_read_cb, &w);
    pump_until(loop, &w.done, 3000);
    CHECK(w.done && !w.has_err && w.on == 0, "t3 off when down");
    CHECK_STR(w.value, "Off", "t3 Off");

    w = (WaitRes){ 0 };
    c[0].run(c[0].ctx, on_done_cb, &w);
    pump_until(loop, &w.done, 3000);
    CHECK(w.done && !w.has_err && pic.loader_calls == 1, "t3 loader called");

    ambient_free(a);
}

static void test_04_piccap_start_stop(Loop *loop, WorkPool *work)
{
    FakePicCap pic;
    Ambient *a = make_ambient(loop, work, &pic, NULL, 1, 1, 1);
    const ControlExtra *c = ambient_controls(a, NULL);

    WaitRes w = { 0 };
    c[1].read(c[1].ctx, on_read_cb, &w);
    CHECK(w.done && w.on == 1, "t4 on");
    CHECK_STR(w.value, "On", "t4 On");

    w = (WaitRes){ 0 };
    c[1].run(c[1].ctx, on_done_cb, &w);
    CHECK(w.done && !w.has_err && pic.running == 0, "t4 stopped");

    w = (WaitRes){ 0 };
    c[1].run(c[1].ctx, on_done_cb, &w);
    CHECK(w.done && !w.has_err && pic.running == 1, "t4 started");

    ambient_free(a);
}

static void test_05_blur_pause_and_resume(Loop *loop, WorkPool *work)
{
    unlink(g_paused);
    FakePicCap pic;
    Ambient *a = make_ambient(loop, work, &pic, NULL, 1, 1, 1);
    const ControlExtra *c = ambient_controls(a, NULL);

    WaitRes w = { 0 };
    ambient_pause_capture(a, on_bool_cb, &w);
    CHECK(w.done && w.bool_val == 1, "t5 paused");
    CHECK(pic.running == 0, "t5 stopped");
    CHECK(file_exists(g_paused), "t5 mark written");

    w = (WaitRes){ 0 };
    c[1].read(c[1].ctx, on_read_cb, &w);
    CHECK(w.done && w.on == 1, "t5 read still On while paused");
    CHECK_STR(w.value, "On", "t5 value On");

    w = (WaitRes){ 0 };
    ambient_pause_capture(a, on_bool_cb, &w);
    CHECK(w.done && w.bool_val == 0, "t5 pause once");

    ambient_resume_capture(a);
    CHECK(pic.running == 0, "t5 not started immediately");
    pump_until(loop, &pic.running, 3000);
    CHECK(pic.running == 1, "t5 started after AGAIN_MS");
    CHECK(!file_exists(g_paused), "t5 mark removed");

    ambient_free(a);
}

static void test_06_reopen_debounce(Loop *loop, WorkPool *work)
{
    unlink(g_paused);
    FakePicCap pic;
    Ambient *a = make_ambient(loop, work, &pic, NULL, 1, 1, 1);

    WaitRes w = { 0 };
    ambient_pause_capture(a, on_bool_cb, &w);
    CHECK(w.bool_val == 1, "t6 pause1");
    ambient_resume_capture(a);

    w = (WaitRes){ 0 };
    ambient_pause_capture(a, on_bool_cb, &w);
    CHECK(w.bool_val == 1, "t6 reopen keeps paused");
    pump_ms(loop, 150);
    CHECK(pic.running == 0, "t6 still paused");
    CHECK(pic.stop_calls == 1, "t6 stopped only once");

    ambient_resume_capture(a);
    pump_until(loop, &pic.running, 3000);
    CHECK(pic.running == 1, "t6 restarted after final close");

    ambient_free(a);
}

static void test_07_nothing_to_pause(Loop *loop, WorkPool *work)
{
    FakePicCap pic;
    Ambient *a = make_ambient(loop, work, &pic, NULL, 1, 1, 0);
    WaitRes w = { 0 };
    ambient_pause_capture(a, on_bool_cb, &w);
    CHECK(w.done && w.bool_val == 0 && pic.stop_calls == 0, "t7 idle not paused");
    ambient_free(a);

    a = make_ambient(loop, work, &pic, NULL, 1, 0, 1);
    w = (WaitRes){ 0 };
    ambient_pause_capture(a, on_bool_cb, &w);
    CHECK(w.done && w.bool_val == 0 && pic.stop_calls == 0, "t7 missing not paused");
    ambient_free(a);
}

static void test_08_switch_off_while_paused_stays_off(Loop *loop, WorkPool *work)
{
    unlink(g_paused);
    FakePicCap pic;
    Ambient *a = make_ambient(loop, work, &pic, NULL, 1, 1, 1);
    const ControlExtra *c = ambient_controls(a, NULL);

    WaitRes w = { 0 };
    ambient_pause_capture(a, on_bool_cb, &w);
    CHECK(w.bool_val == 1, "t8 paused");

    w = (WaitRes){ 0 };
    c[1].run(c[1].ctx, on_done_cb, &w);
    CHECK(w.done && !w.has_err, "t8 run clears pause");

    w = (WaitRes){ 0 };
    c[1].read(c[1].ctx, on_read_cb, &w);
    CHECK(w.done && w.on == 0, "t8 read Off");
    CHECK_STR(w.value, "Off", "t8 Off");

    ambient_resume_capture(a);
    pump_ms(loop, 150);
    CHECK(pic.running == 0, "t8 stays stopped");
    CHECK(!file_exists(g_paused), "t8 mark gone");

    ambient_free(a);
}

static void test_09_symlink_attack_on_paused_mark(Loop *loop, WorkPool *work)
{
    unlink(g_paused);
    char target[300];
    snprintf(target, sizeof target, "%s/roots-file", g_dir);
    write_file_atomic(target, "root's own", 10, 0600);
    CHECK(symlink(target, g_paused) == 0, "t9 symlink created");

    FakePicCap pic;
    Ambient *a = make_ambient(loop, work, &pic, NULL, 1, 1, 0);
    pump_ms(loop, 100);
    CHECK(pic.start_calls == 0, "t9 symlink ignored on startup");

    pic.running = 1;
    WaitRes w = { 0 };
    ambient_pause_capture(a, on_bool_cb, &w);
    CHECK(w.done && w.bool_val == 1, "t9 paused");

    char *content = read_file_all(target, 1024, NULL);
    CHECK_STR(content, "root's own", "t9 symlink target untouched");
    free(content);

    struct stat st;
    CHECK(lstat(g_paused, &st) == 0 && S_ISREG(st.st_mode), "t9 mark replaced with regular file");

    ambient_resume_capture(a);
    pump_until(loop, &pic.running, 3000);
    CHECK(pic.running == 1, "t9 resumed");
    CHECK(!file_exists(g_paused), "t9 mark removed");

    ambient_free(a);
}

static void test_10_stale_mark_recovery_on_startup(Loop *loop, WorkPool *work)
{
    unlink(g_paused);
    CHECK(tmp_write(g_paused, "", 0) == 0, "t10 write stale mark");

    FakePicCap pic;
    Ambient *a = make_ambient(loop, work, &pic, NULL, 1, 1, 0);
    pump_until(loop, &pic.running, 3000);
    CHECK(pic.running == 1, "t10 PicCap restarted on startup");
    CHECK(!file_exists(g_paused), "t10 mark removed");

    ambient_free(a);
}

static void test_11_other_shapes(Loop *loop, WorkPool *work)
{
    FakeHyperhdr fh = { .leds = 1, .odd = 1 };
    HttpServer *srv = http_server_start(loop, "127.0.0.1", 0, hyperhdr_handler, &fh);
    char url[128];
    snprintf(url, sizeof url, "http://127.0.0.1:%d/json-rpc", http_server_port(srv));

    FakePicCap pic;
    Ambient *a = make_ambient(loop, work, &pic, url, 1, 1, 1);
    const ControlExtra *c = ambient_controls(a, NULL);
    pic.numbers = 1;

    WaitRes w = { 0 };
    c[1].read(c[1].ctx, on_read_cb, &w);
    pump_until(loop, &w.done, 3000);
    CHECK(w.done && !w.has_err && w.on == 1, "t11 isRunning 1 is On");

    w = (WaitRes){ 0 };
    c[0].run(c[0].ctx, on_done_cb, &w);
    pump_until(loop, &w.done, 3000);
    CHECK(w.done && !w.has_err && pic.loader_calls == 1, "t11 nothing to read the LEDs from: not running");

    fh.odd = 2;
    w = (WaitRes){ 0 };
    c[0].run(c[0].ctx, on_done_cb, &w);
    pump_until(loop, &w.done, 3000);
    CHECK(w.done && w.has_err, "t11 refused");
    CHECK_STR(w.err, "HyperHDR: unknown component", "t11 HyperHDR's words");

    ambient_free(a);
    http_server_stop(srv);
}

int main(void)
{
    snprintf(g_dir, sizeof g_dir, "/tmp/homeplus-ambient-test-XXXXXX");
    CHECK(mkdtemp(g_dir) != NULL, "mkdtemp");
    char lp[300];
    snprintf(lp, sizeof lp, "%s/test.log", g_dir);
    log_init(lp);
    snprintf(g_paused, sizeof g_paused, "%s/piccap-paused", g_dir);
    snprintf(g_hdr_dir, sizeof g_hdr_dir, "%s/hyperhdr", g_dir);
    snprintf(g_pic_dir, sizeof g_pic_dir, "%s/piccap", g_dir);

    Loop *loop = loop_new();
    WorkPool *work = work_pool_new(loop, 2);
    luna_init(loop, NULL);
    lang_clear();

    test_01_installed(loop, work);
    test_02_hyperhdr_leds_toggle(loop, work);
    test_03_hyperhdr_not_running_starts_loader(loop, work);
    test_04_piccap_start_stop(loop, work);
    test_05_blur_pause_and_resume(loop, work);
    test_06_reopen_debounce(loop, work);
    test_07_nothing_to_pause(loop, work);
    test_08_switch_off_while_paused_stays_off(loop, work);
    test_09_symlink_attack_on_paused_mark(loop, work);
    test_10_stale_mark_recovery_on_startup(loop, work);
    test_11_other_shapes(loop, work);

    luna_set_test_hooks(NULL);
    luna_shutdown();
    work_pool_free(work);
    loop_free(loop);
    http_client_global_cleanup();
    rm_rf(g_dir);

    if (failures) {
        printf("ambient_test: %d failure(s)\n", failures);
        return 1;
    }
    printf("ambient_test: ok (11 cases)\n");
    return 0;
}

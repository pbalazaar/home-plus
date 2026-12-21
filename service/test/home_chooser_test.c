/* Unit tests for service/src/home_chooser.c (parity with test/home-chooser.test.js unit tests) */
#include "home_chooser.h"
#include "luna_bus.h"
#include "util.h"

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

static void install_hc(const char *apps_dir)
{
    char d[512], f[540];
    snprintf(d, sizeof d, "%s/%s", apps_dir, HOME_CHOOSER_ID);
    snprintf(f, sizeof f, "%s/appinfo.json", d);
    mkdir_p(d, 0755);
    write_file_atomic(f, "{\"id\":\"org.webosbrew.homechooser\"}", 34, 0644);
}

static void uninstall_hc(const char *apps_dir)
{
    char d[512];
    snprintf(d, sizeof d, "%s/%s", apps_dir, HOME_CHOOSER_ID);
    rm_rf(d);
}

static void test_release_major_and_owns(void)
{
    CHECK(home_chooser_release_major("Rockhopper release 11.2.0-3709 (queue-qilian)") == 11, "11");
    CHECK(home_chooser_release_major("Rockhopper release 9.2.1-2608 (a-codename)\n") == 9, "9");
    CHECK(home_chooser_release_major("webOS TV 9 release 9") == 0, "no x.y.z");
    CHECK(home_chooser_release_major("") == 0, "empty");
    CHECK(home_chooser_release_major(NULL) == 0, "null");

    char dir[] = "/tmp/homeplus-hc-test-XXXXXX";
    CHECK(mkdtemp(dir) != NULL, "mkdtemp");

    const struct { const char *text; int owns; } cases[] = {
        { "release 4.4.2-1 (x)", 1 },
        { "release 5.5.0-1 (x)", 0 },
        { "release 6.3.1-1 (x)", 1 },
        { "release 9.2.1-2608 (x)", 1 },
        { "release 10.1.0-1 (x)", 0 },
        { "release 11.2.0-3709 (x)", 0 },
        { NULL, 1 }
    };

    char rf[300];
    snprintf(rf, sizeof rf, "%s/rel-0", dir);
    write_file_atomic(rf, "Rockhopper release 9.2.1-2608 (x)", 33, 0644);
    HomeChooserOpts opts = { .apps_dir = dir, .release_file = rf };
    HomeChooser *hc = home_chooser_new(&opts);
    CHECK(home_chooser_owns_key_filters(hc) == 0, "not installed -> does not own");
    home_chooser_free(hc);

    install_hc(dir);
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        snprintf(rf, sizeof rf, "%s/rel-%zu", dir, i + 1);
        if (cases[i].text) write_file_atomic(rf, cases[i].text, strlen(cases[i].text), 0644);
        opts.release_file = rf;
        hc = home_chooser_new(&opts);
        CHECK(home_chooser_owns_key_filters(hc) == cases[i].owns, "case %zu (%s)", i, cases[i].text ? cases[i].text : "missing");
        home_chooser_free(hc);
    }

    rm_rf(dir);
}

typedef struct {
    int calls;
    char last_uri[128];
    char last_params[256];
    int ok_reply;
} MockBus;

static LunaCallId mock_call(const char *uri, const char *params, int timeout_ms,
                            LunaCallCb cb, void *ctx, void *hctx)
{
    (void)timeout_ms;
    MockBus *b = hctx;
    b->calls++;
    snprintf(b->last_uri, sizeof b->last_uri, "%s", uri);
    snprintf(b->last_params, sizeof b->last_params, "%s", params ? params : "");
    cJSON *r = cJSON_CreateObject();
    if (b->ok_reply) cJSON_AddTrueToObject(r, "returnValue");
    else {
        cJSON_AddFalseToObject(r, "returnValue");
        cJSON_AddStringToObject(r, "errorText", "refused");
    }
    if (cb) cb(r, ctx);
    cJSON_Delete(r);
    return (LunaCallId)b->calls;
}

typedef struct {
    int called;
    int ok;
    char err[256];
} ReqRes;

static void on_req(int ok, const LangProblem *err, void *ctx)
{
    ReqRes *r = ctx;
    r->called = 1;
    r->ok = ok;
    snprintf(r->err, sizeof r->err, "%s", err ? problem_message(err) : "");
}

static void test_request(void)
{
    char dir[] = "/tmp/homeplus-hc-req-XXXXXX";
    CHECK(mkdtemp(dir) != NULL, "mkdtemp");
    Loop *loop = loop_new();
    luna_init(loop, NULL);
    MockBus mb = { .ok_reply = 1 };
    LunaTestHooks hooks = { .call = mock_call, .hook_ctx = &mb };
    luna_set_test_hooks(&hooks);

    HomeChooserOpts opts = { .loop = loop, .apps_dir = dir, .release_file = "/nonexistent" };
    HomeChooser *hc = home_chooser_new(&opts);

    ReqRes r = { 0 };
    home_chooser_request(hc, "com.github.pbalazaar.homeplus", on_req, &r);
    CHECK(r.called && !r.ok && strstr(r.err, "isn't installed"), "not installed err: %s", r.err);
    CHECK(mb.calls == 0, "no luna call");

    install_hc(dir);
    memset(&r, 0, sizeof r);
    home_chooser_request(hc, "com.github.pbalazaar.homeplus", on_req, &r);
    CHECK(r.called && r.ok, "launch succeeded");
    CHECK(mb.calls == 1 && !strcmp(mb.last_uri, "luna://com.webos.applicationManager/launch"), "uri");
    CHECK(strstr(mb.last_params, "org.webosbrew.homechooser") && strstr(mb.last_params, "com.github.pbalazaar.homeplus"), "params");

    mb.ok_reply = 0;
    memset(&r, 0, sizeof r);
    home_chooser_request(hc, "com.github.pbalazaar.homeplus", on_req, &r);
    CHECK(r.called && !r.ok && strstr(r.err, "didn't open: refused"), "refused err: %s", r.err);

    home_chooser_free(hc);
    luna_shutdown();
    loop_free(loop);
    rm_rf(dir);
}

typedef struct {
    int seq[8];
    int n;
} WatchLog;

static void on_change(int installed, void *ctx)
{
    WatchLog *w = ctx;
    if (w->n < 8) w->seq[w->n++] = installed;
}

static void wait_until(Loop *loop, WatchLog *w, int want, int ms)
{
    int64_t end = monotonic_ms() + ms;
    while (w->n < want && monotonic_ms() < end) loop_step(loop, 50);
}

static void test_watch(void)
{
    char dir[] = "/tmp/homeplus-hc-watch-XXXXXX";
    CHECK(mkdtemp(dir) != NULL, "mkdtemp");
    Loop *loop = loop_new();
    WatchLog wl = { 0 };

    install_hc(dir);
    HomeChooserOpts opts = {
        .loop = loop, .apps_dir = dir, .release_file = "/nonexistent",
        .check_ms = 60000, .on_change = on_change, .ctx = &wl
    };
    HomeChooser *hc = home_chooser_new(&opts);
    home_chooser_start(hc);
    wait_until(loop, &wl, 1, 2000);
    CHECK(wl.n == 1 && wl.seq[0] == 1, "told at start (n=%d)", wl.n);

    uninstall_hc(dir);
    wait_until(loop, &wl, 2, 2500);
    CHECK(wl.n == 2 && wl.seq[1] == 0, "told removed (n=%d)", wl.n);

    /* Unpacking: dir appears first, appinfo.json arrives 700ms later */
    char sub[300], info[340];
    snprintf(sub, sizeof sub, "%s/%s", dir, HOME_CHOOSER_ID);
    snprintf(info, sizeof info, "%s/appinfo.json", sub);
    mkdir(sub, 0755);
    int64_t mid = monotonic_ms() + 700;
    while (monotonic_ms() < mid) loop_step(loop, 50);
    CHECK(wl.n == 2, "not installed yet while unpacking");
    write_file_atomic(info, "{}", 2, 0644);
    wait_until(loop, &wl, 3, 3000);
    CHECK(wl.n == 3 && wl.seq[2] == 1, "told installed after unpack (n=%d)", wl.n);

    home_chooser_free(hc);
    loop_free(loop);
    rm_rf(dir);
}

int main(void)
{
    test_release_major_and_owns();
    test_request();
    test_watch();
    if (failures) {
        printf("home_chooser_test: %d failure(s)\n", failures);
        return 1;
    }
    printf("home_chooser_test: ok\n");
    return 0;
}

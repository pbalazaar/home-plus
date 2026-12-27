/* Tests of service/src/home_chooser.c: whether Home Chooser is there, when it comes and goes, and asking it for Home+ */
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

    /* found wherever it is in the file */
    StrBuf sb;
    sb_init(&sb);
    for (int i = 0; i < 1000; i++) sb_puts(&sb, "release x\n");
    sb_puts(&sb, "release 10.1.0-1 (x)\n");
    write_file_atomic(rf, sb.data, sb.len, 0644);
    sb_free(&sb);
    hc = home_chooser_new(&opts);
    CHECK(home_chooser_release(hc) == 10 && !home_chooser_owns_key_filters(hc), "a long file");
    home_chooser_free(hc);

    rm_rf(dir);
}

typedef struct {
    int calls;
    char last_uri[128];
    char last_params[256];
    int ok_reply;
    int gone;      /* it can't even be asked */
    int hold;      /* it doesn't answer */
    int waiting;
} MockBus;

static LunaCallId mock_call(const char *uri, const char *params, int timeout_ms,
                            LunaCallCb cb, void *ctx, void *hctx)
{
    (void)timeout_ms;
    MockBus *b = hctx;
    if (b->gone) return 0;
    b->calls++;
    snprintf(b->last_uri, sizeof b->last_uri, "%s", uri);
    snprintf(b->last_params, sizeof b->last_params, "%s", params ? params : "");
    if (b->hold) {
        b->waiting = 1;
        return (LunaCallId)b->calls;
    }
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

static void mock_cancel(uint64_t id, void *hctx)
{
    MockBus *b = hctx;
    if (id == (uint64_t)b->calls) b->waiting = 0;
}

typedef struct {
    int called;
    int ok;
    char err[256];
} ReqRes;

static void on_req(int ok, const LangProblem *err, void *ctx)
{
    ReqRes *r = ctx;
    r->called++;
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
    LunaTestHooks hooks = { .call = mock_call, .cancel = mock_cancel, .hook_ctx = &mb };
    char log[64];
    snprintf(log, sizeof log, "%s/service.log", dir);
    log_init(log);
    luna_set_test_hooks(&hooks);

    HomeChooserOpts opts = { .loop = loop, .apps_dir = dir, .release_file = "/nonexistent" };
    HomeChooser *hc = home_chooser_new(&opts);

    ReqRes r = { 0 };
    home_chooser_request(hc, "com.github.pbalazaar.homeplus", on_req, &r);
    CHECK(r.called == 1 && !r.ok && !strcmp(r.err, "Home Chooser isn't installed"), "not installed err: %s", r.err);
    CHECK(mb.calls == 0, "no luna call");

    install_hc(dir);
    memset(&r, 0, sizeof r);
    home_chooser_request(hc, "com.github.pbalazaar.homeplus", on_req, &r);
    CHECK(r.called == 1 && r.ok, "launch succeeded");
    CHECK(mb.calls == 1 && !strcmp(mb.last_uri, "luna://com.webos.applicationManager/launch"), "uri");
    CHECK(!strcmp(mb.last_params, "{\"id\":\"org.webosbrew.homechooser\",\"params\":{\"request\":\"com.github.pbalazaar.homeplus\"}}"), "params: %s", mb.last_params);
    char *said = read_file_all(log, 0, NULL);
    CHECK(said && strstr(said, " Home Chooser asked to use com.github.pbalazaar.homeplus\n"), "said in the log: %s", said);
    free(said);

    mb.ok_reply = 0;
    memset(&r, 0, sizeof r);
    home_chooser_request(hc, "com.github.pbalazaar.homeplus", on_req, &r);
    CHECK(r.called == 1 && !r.ok && !strcmp(r.err, "Home Chooser didn't open: refused"), "refused err: %s", r.err);

    mb.gone = 1;
    memset(&r, 0, sizeof r);
    home_chooser_request(hc, "com.github.pbalazaar.homeplus", on_req, &r);
    CHECK(r.called == 1 && !r.ok && !strcmp(r.err, "Home Chooser didn't open: no answer"), "not even asked: %s", r.err);

    /* the service ends before the answer */
    mb.gone = 0;
    mb.hold = 1;
    memset(&r, 0, sizeof r);
    home_chooser_request(hc, "com.github.pbalazaar.homeplus", on_req, &r);
    CHECK(!r.called && mb.waiting, "waits");
    home_chooser_free(hc);
    CHECK(r.called == 1 && !r.ok && !mb.waiting, "called back %d times", r.called);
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
    char log[64];
    snprintf(log, sizeof log, "%s/service.log", dir);
    log_init(log);
    HomeChooser *hc = home_chooser_new(&opts);
    home_chooser_start(hc);
    CHECK(wl.n == 0, "later, not from inside");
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
    char *said = read_file_all(log, 0, NULL);
    CHECK(said && strstr(said, " Home Chooser is installed: it sets what the Home button opens\n") && strstr(said, " Home Chooser was removed\n"), "said in the log: %s", said);
    free(said);

    /* the service ends before it's told */
    home_chooser_free(hc);
    hc = home_chooser_new(&opts);
    home_chooser_start(hc);
    home_chooser_free(hc);
    loop_step(loop, 20);
    CHECK(wl.n == 3, "not told any more");

    /* no folder to watch yet: the timer finds it */
    char later[80];
    snprintf(later, sizeof later, "%s/later", dir);
    opts.apps_dir = later;
    opts.check_ms = 40;
    hc = home_chooser_new(&opts);
    home_chooser_start(hc);
    install_hc(later);
    wait_until(loop, &wl, 4, 3000);
    CHECK(wl.n == 4 && wl.seq[3] == 1, "found by looking (n=%d)", wl.n);
    home_chooser_free(hc);
    loop_free(loop);
    rm_rf(dir);
}

/* Whether it's about to open Home+ in LG Home's place as the TV starts: by the two files its own gate goes by */
static void test_opens_at_start(void)
{
#define HP "com.github.pbalazaar.homeplus"
    static const struct {
        const char *what, *release, *choice; /* choice NULL: no such file */
        int redirect, installed, opens;
    } CASES[] = {
        { "chosen",                             "release 9.2.1-2608 (x)",  HP,                    1, 1, 1 },
        { "with a line break",                  "release 6.3.1-1 (x)",     " " HP "\r\n",         1, 1, 1 },
        { "another launcher",                   "release 9.2.1-2608 (x)",  "org.example.launcher", 1, 1, 0 },
        { "one whose id begins like Home+'s",   "release 9.2.1-2608 (x)",  HP ".beta",            1, 1, 0 },
        { "two of them",                        "release 9.2.1-2608 (x)",  HP "\n" HP,            1, 1, 0 },
        { "LG Home",                            "release 9.2.1-2608 (x)",  "com.webos.app.home",  1, 1, 0 },
        { "an empty file",                      "release 9.2.1-2608 (x)",  "",                    1, 1, 0 },
        { "nothing chosen",                     "release 9.2.1-2608 (x)",  NULL,                  1, 1, 0 },
        { "its redirect turned off",            "release 9.2.1-2608 (x)",  HP,                    0, 1, 0 },
        { "Home Chooser was removed",           "release 9.2.1-2608 (x)",  HP,                    1, 0, 0 },
        { "webOS 4: no gate",                   "release 4.4.2-1 (x)",     HP,                    1, 1, 0 },
        { "webOS 5: nor there",                 "release 5.5.0-1 (x)",     HP,                    1, 1, 0 },
        { "webOS 10: the TV does it",           "release 10.1.0-1 (x)",    HP,                    1, 1, 0 },
        { "a release that can't be read",       "webOS",                   HP,                    1, 1, 0 },
    };
    for (size_t i = 0; i < sizeof CASES / sizeof *CASES; i++) {
        char dir[] = "/tmp/homeplus-hc-start-XXXXXX", release[64], state[64], home[80], flag[80];
        CHECK(mkdtemp(dir) != NULL, "mkdtemp");
        snprintf(release, sizeof release, "%s/release", dir);
        snprintf(state, sizeof state, "%s/homechooser", dir);
        snprintf(home, sizeof home, "%s/home", state);
        snprintf(flag, sizeof flag, "%s/homekey", state);
        mkdir_p(state, 0755);
        write_file_atomic(release, CASES[i].release, strlen(CASES[i].release), 0644);
        if (CASES[i].choice) write_file_atomic(home, CASES[i].choice, strlen(CASES[i].choice), 0644);
        if (CASES[i].redirect) write_file_atomic(flag, "", 0, 0644);
        if (CASES[i].installed) install_hc(dir);
        HomeChooser *hc = home_chooser_new(&(HomeChooserOpts){ .apps_dir = dir, .release_file = release, .state_dir = state });
        CHECK(home_chooser_opens_at_start(hc, HP) == CASES[i].opens, "%s", CASES[i].what);
        if (!i) { /* read anew each time: it may be changed as the service runs */
            write_file_atomic(home, "org.example.launcher", 20, 0644);
            CHECK(!home_chooser_opens_at_start(hc, HP) && home_chooser_opens_at_start(hc, "org.example.launcher"), "another is chosen");
            unlink(home);
            CHECK(mkdir(home, 0755) == 0 && !home_chooser_opens_at_start(hc, HP), "a folder in its place");
        }
        home_chooser_free(hc);
        rm_rf(dir);
    }
    CHECK(!home_chooser_opens_at_start(NULL, HP), "without one");
#undef HP
}

int main(void)
{
    test_release_major_and_owns();
    test_opens_at_start();
    test_request();
    test_watch();
    if (failures) {
        printf("home_chooser_test: %d failure(s)\n", failures);
        return 1;
    }
    printf("home_chooser_test: ok\n");
    return 0;
}

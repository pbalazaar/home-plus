/* Unit tests for service/src/stremio_server.c: Stremio's server stopped once Stremio closes, and a kill that fails */
#include "stremio_server.h"

#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "cJSON.h"
#include "loop.h"
#include "luna_bus.h"
#include "util.h"

static int failures;
static int tests_run;

#define CHECK(cond, ...)                                    \
    do {                                                    \
        if (!(cond)) {                                      \
            failures++;                                     \
            printf("  FAIL (line %d): ", __LINE__);         \
            printf(__VA_ARGS__);                            \
            printf("\n");                                   \
        }                                                   \
    } while (0)

#define SERVER_PADDED "io.strem.tv.server                                        "

static char g_proc_dir[256];

static void write_bytes(const char *path, const void *data, size_t len)
{
    FILE *f = fopen(path, "wb");
    if (!f) return;
    if (len > 0) fwrite(data, 1, len, f);
    fclose(f);
}

static void clear_proc(void)
{
    rm_rf(g_proc_dir);
    mkdir_p(g_proc_dir, 0755);
}

static void add_proc(const char *pid_name, const char *comm, const void *cmdline, size_t cmdlen)
{
    char dir[512], p[600];
    snprintf(dir, sizeof dir, "%s/%s", g_proc_dir, pid_name);
    mkdir_p(dir, 0755);
    snprintf(p, sizeof p, "%s/cmdline", dir);
    write_bytes(p, cmdline, cmdlen);
    snprintf(p, sizeof p, "%s/comm", dir);
    char comm_line[128];
    int n = snprintf(comm_line, sizeof comm_line, "%s\n", comm);
    write_bytes(p, comm_line, (size_t)n);
}

typedef struct {
    const char *const *running; /* NULL => returnValue: false */
    int nrunning;
    int calls;
    int bad_uri;
    int hold; /* keeps its answer until answer_held() */
    LunaCallCb held_cb;
    void *held_ctx;
    int cancelled;
} FakeSam;

static LunaCallId fake_luna_call(const char *uri, const char *params, int timeout_ms,
                                 LunaCallCb cb, void *ctx, void *hook_ctx)
{
    (void)params;
    (void)timeout_ms;
    FakeSam *sam = hook_ctx;
    sam->calls++;
    if (!uri || strcmp(uri, "luna://com.webos.applicationManager/running") != 0) {
        sam->bad_uri = 1;
    }
    if (sam->hold) {
        sam->held_cb = cb;
        sam->held_ctx = ctx;
        return 7;
    }
    cJSON *r = cJSON_CreateObject();
    if (sam->running) {
        cJSON_AddTrueToObject(r, "returnValue");
        cJSON *arr = cJSON_AddArrayToObject(r, "running");
        for (int i = 0; i < sam->nrunning; i++) {
            cJSON *o = cJSON_CreateObject();
            cJSON_AddStringToObject(o, "id", sam->running[i]);
            cJSON_AddItemToArray(arr, o);
        }
    } else {
        cJSON_AddFalseToObject(r, "returnValue");
    }
    if (cb) cb(r, ctx);
    cJSON_Delete(r);
    return 1;
}

static void fake_luna_cancel(uint64_t handle, void *hook_ctx)
{
    FakeSam *sam = hook_ctx;
    if (handle == 7) sam->cancelled = 1;
}

/* What SAM says now, as it was before anything since: like the bus, a cancelled call hears nothing. */
static void answer_held(FakeSam *sam)
{
    LunaCallCb cb = sam->held_cb;
    sam->held_cb = NULL;
    if (!cb || sam->cancelled) return;
    cJSON *r = cJSON_Parse("{\"returnValue\":true,\"running\":[]}");
    cb(r, sam->held_ctx);
    cJSON_Delete(r);
}

typedef struct {
    pid_t pids[16];
    int sigs[16];
    int count;
    int fail_errno;
} KillLog;

static int fake_kill(pid_t pid, int sig, void *ctx)
{
    KillLog *kl = ctx;
    if (kl->count < 16) {
        kl->pids[kl->count] = pid;
        kl->sigs[kl->count] = sig;
        kl->count++;
    }
    if (kl->fail_errno) {
        errno = kl->fail_errno;
        return -1;
    }
    return 0;
}

static void run_for_ms(Loop *loop, int ms)
{
    int64_t end = monotonic_ms() + ms;
    for (;;) {
        int64_t rem = end - monotonic_ms();
        if (rem <= 0) break;
        loop_step(loop, (int)(rem > 25 ? 25 : rem));
    }
}

/* 1. closed and still closed -> server stopped, nothing else */
static void test_closed_stops_server(void)
{
    tests_run++;
    clear_proc();
    add_proc("120", "io.strem.tv.ser", SERVER_PADDED, strlen(SERVER_PADDED));
    const char cmd121[] = "node\0/usr/bin/other.js\0";
    add_proc("121", "node", cmd121, sizeof cmd121 - 1);
    const char cmd122[] = "io.strem.tv.server.old\0";
    add_proc("122", "io.strem.tv.ser", cmd122, sizeof cmd122 - 1);
    add_proc("self", "x", "x", 1);

    Loop *loop = loop_new();
    const char *apps[] = { "youtube.leanback.v4" };
    FakeSam sam = { .running = apps, .nrunning = 1 };
    LunaTestHooks hooks = { .call = fake_luna_call, .hook_ctx = &sam };
    luna_set_test_hooks(&hooks);

    KillLog kl = {0};
    StremioServer *s = stremio_server_new(loop, fake_kill, &kl);
    stremio_server_on_life(s, "io.strem.tv", "close");
    CHECK(kl.count == 0, "not stopped immediately during grace period");

    run_for_ms(loop, 150);
    CHECK(!sam.bad_uri, "called applicationManager/running");
    CHECK(kl.count == 1 && kl.pids[0] == 120 && kl.sigs[0] == SIGTERM,
          "expected SIGTERM to pid 120 only (got count=%d pid=%ld sig=%d)",
          kl.count, kl.count ? (long)kl.pids[0] : 0L, kl.count ? kl.sigs[0] : 0);

    stremio_server_free(s);
    luna_set_test_hooks(NULL);
    loop_free(loop);
}

/* 2. opened again within grace -> server stays */
static void test_reopened_within_grace(void)
{
    tests_run++;
    clear_proc();
    add_proc("130", "io.strem.tv.ser", SERVER_PADDED, strlen(SERVER_PADDED));

    Loop *loop = loop_new();
    const char *empty[] = { NULL };
    FakeSam sam = { .running = empty, .nrunning = 0 };
    LunaTestHooks hooks = { .call = fake_luna_call, .hook_ctx = &sam };
    luna_set_test_hooks(&hooks);

    KillLog kl = {0};
    StremioServer *s = stremio_server_new(loop, fake_kill, &kl);
    stremio_server_on_life(s, "io.strem.tv", "stop");
    stremio_server_on_life(s, "io.strem.tv", "launch");
    run_for_ms(loop, 150);
    CHECK(kl.count == 0, "server must stay when reopened within grace (got %d)", kl.count);

    stremio_server_free(s);
    luna_set_test_hooks(NULL);
    loop_free(loop);
}

/* 3. still running (background) or SAM not saying -> server stays */
static void test_still_running_or_sam_unknown(void)
{
    tests_run++;
    clear_proc();
    add_proc("140", "io.strem.tv.ser", SERVER_PADDED, strlen(SERVER_PADDED));

    Loop *loop = loop_new();
    const char *apps[] = { "io.strem.tv" };
    FakeSam sam_running = { .running = apps, .nrunning = 1 };
    LunaTestHooks h1 = { .call = fake_luna_call, .hook_ctx = &sam_running };
    luna_set_test_hooks(&h1);

    KillLog kl1 = {0};
    StremioServer *s1 = stremio_server_new(loop, fake_kill, &kl1);
    stremio_server_on_life(s1, "io.strem.tv", "close");
    run_for_ms(loop, 150);
    CHECK(kl1.count == 0, "still running in background must not kill server");
    stremio_server_free(s1);

    FakeSam sam_unknown = { .running = NULL, .nrunning = 0 };
    LunaTestHooks h2 = { .call = fake_luna_call, .hook_ctx = &sam_unknown };
    luna_set_test_hooks(&h2);

    KillLog kl2 = {0};
    StremioServer *s2 = stremio_server_new(loop, fake_kill, &kl2);
    stremio_server_on_life(s2, "io.strem.tv", "close");
    run_for_ms(loop, 150);
    CHECK(kl2.count == 0, "SAM failure must not kill server");
    stremio_server_free(s2);

    luna_set_test_hooks(NULL);
    loop_free(loop);
}

/* 4. other apps closing or foreground event do nothing */
static void test_other_apps_do_nothing(void)
{
    tests_run++;
    clear_proc();
    add_proc("150", "io.strem.tv.ser", SERVER_PADDED, strlen(SERVER_PADDED));

    Loop *loop = loop_new();
    const char *empty[] = { NULL };
    FakeSam sam = { .running = empty, .nrunning = 0 };
    LunaTestHooks hooks = { .call = fake_luna_call, .hook_ctx = &sam };
    luna_set_test_hooks(&hooks);

    KillLog kl = {0};
    StremioServer *s = stremio_server_new(loop, fake_kill, &kl);
    stremio_server_on_life(s, "netflix", "close");
    stremio_server_on_life(s, "io.strem.tv", "foreground");
    run_for_ms(loop, 150);
    CHECK(kl.count == 0 && sam.calls == 0, "unrelated events must not schedule check");

    stremio_server_free(s);
    luna_set_test_hooks(NULL);
    loop_free(loop);
}

/* 5. check() stops leftover server on startup */
static void test_check_stops_leftover(void)
{
    tests_run++;
    clear_proc();
    add_proc("160", "io.strem.tv.ser", SERVER_PADDED, strlen(SERVER_PADDED));

    Loop *loop = loop_new();
    const char *apps[] = { "airplay" };
    FakeSam sam = { .running = apps, .nrunning = 1 };
    LunaTestHooks hooks = { .call = fake_luna_call, .hook_ctx = &sam };
    luna_set_test_hooks(&hooks);

    KillLog kl = {0};
    StremioServer *s = stremio_server_new(loop, fake_kill, &kl);
    stremio_server_check(s);
    run_for_ms(loop, 150);
    CHECK(kl.count == 1 && kl.pids[0] == 160 && kl.sigs[0] == SIGTERM,
          "check() should stop leftover pid 160");

    stremio_server_free(s);
    luna_set_test_hooks(NULL);
    loop_free(loop);
}

/* 6. comm checked first (io.strem.tv.ser or node), then cmdline */
static void test_comm_then_cmdline(void)
{
    tests_run++;
    clear_proc();
    add_proc("170", "node", SERVER_PADDED, strlen(SERVER_PADDED));
    add_proc("171", "bash", SERVER_PADDED, strlen(SERVER_PADDED));
    const char cmd172[] = "node\0/other.js\0";
    add_proc("172", "io.strem.tv.ser", cmd172, sizeof cmd172 - 1);

    Loop *loop = loop_new();
    const char *empty[] = { NULL };
    FakeSam sam = { .running = empty, .nrunning = 0 };
    LunaTestHooks hooks = { .call = fake_luna_call, .hook_ctx = &sam };
    luna_set_test_hooks(&hooks);

    KillLog kl = {0};
    StremioServer *s = stremio_server_new(loop, fake_kill, &kl);
    stremio_server_check(s);
    run_for_ms(loop, 150);
    CHECK(kl.count == 1 && kl.pids[0] == 170 && kl.sigs[0] == SIGTERM,
          "plain node with server title matches; bash or other cmdline does not (count=%d)", kl.count);

    stremio_server_free(s);
    luna_set_test_hooks(NULL);
    loop_free(loop);
}

/* 7. empty /proc or missing /proc is a safe no-op */
static void test_empty_or_missing_proc(void)
{
    tests_run++;
    clear_proc();

    Loop *loop = loop_new();
    const char *empty[] = { NULL };
    FakeSam sam = { .running = empty, .nrunning = 0 };
    LunaTestHooks hooks = { .call = fake_luna_call, .hook_ctx = &sam };
    luna_set_test_hooks(&hooks);

    KillLog kl = {0};
    StremioServer *s = stremio_server_new(loop, fake_kill, &kl);
    stremio_server_check(s);
    run_for_ms(loop, 150);
    CHECK(kl.count == 0, "empty proc kills nothing");
    stremio_server_free(s);

    rm_rf(g_proc_dir);
    KillLog kl2 = {0};
    StremioServer *s2 = stremio_server_new(loop, fake_kill, &kl2);
    stremio_server_check(s2);
    run_for_ms(loop, 150);
    CHECK(kl2.count == 0, "missing proc kills nothing");
    stremio_server_free(s2);

    mkdir_p(g_proc_dir, 0755);
    luna_set_test_hooks(NULL);
    loop_free(loop);
}

/* 8. kill error handled gracefully without crash */
static void test_kill_error_handled(void)
{
    tests_run++;
    clear_proc();
    add_proc("180", "io.strem.tv.ser", SERVER_PADDED, strlen(SERVER_PADDED));

    Loop *loop = loop_new();
    const char *empty[] = { NULL };
    FakeSam sam = { .running = empty, .nrunning = 0 };
    LunaTestHooks hooks = { .call = fake_luna_call, .hook_ctx = &sam };
    luna_set_test_hooks(&hooks);

    KillLog kl = { .fail_errno = ESRCH };
    StremioServer *s = stremio_server_new(loop, fake_kill, &kl);
    stremio_server_check(s);
    run_for_ms(loop, 150);
    CHECK(kl.count == 1 && kl.pids[0] == 180, "kill attempted and ESRCH handled safely");

    stremio_server_free(s);
    luna_set_test_hooks(NULL);
    loop_free(loop);
}

/* 9. opened again while SAM is asked what runs: that answer is from before, and the server stays */
static void test_reopened_while_sam_is_asked(void)
{
    tests_run++;
    clear_proc();
    add_proc("135", "io.strem.tv.ser", SERVER_PADDED, strlen(SERVER_PADDED));

    Loop *loop = loop_new();
    FakeSam sam = { .hold = 1 };
    LunaTestHooks hooks = { .call = fake_luna_call, .cancel = fake_luna_cancel, .hook_ctx = &sam };
    luna_set_test_hooks(&hooks);

    KillLog kl = {0};
    StremioServer *s = stremio_server_new(loop, fake_kill, &kl);
    stremio_server_on_life(s, "io.strem.tv", "close");
    int64_t end = monotonic_ms() + 2000;
    while (!sam.held_cb && monotonic_ms() < end) loop_step(loop, 10);
    CHECK(sam.held_cb != NULL, "the grace is over: SAM is being asked");

    stremio_server_on_life(s, "io.strem.tv", "launch");
    answer_held(&sam);
    run_for_ms(loop, 50);
    CHECK(kl.count == 0, "SAM's answer is from before Stremio opened (killed %d)", kl.count);

    sam.hold = 0; /* closed again: that's a new check, and this one stops it */
    const char *empty[] = { NULL };
    sam.running = empty;
    stremio_server_on_life(s, "io.strem.tv", "close");
    run_for_ms(loop, 150);
    CHECK(kl.count == 1 && kl.pids[0] == 135 && kl.sigs[0] == SIGTERM, "stopped after closing again (count=%d)", kl.count);

    stremio_server_free(s);
    luna_set_test_hooks(NULL);
    loop_free(loop);
}

int main(void)
{
    char tmpl[] = "/tmp/homeplus-proc-XXXXXX";
    char *dir = mkdtemp(tmpl);
    if (!dir) {
        perror("mkdtemp");
        return 1;
    }
    snprintf(g_proc_dir, sizeof g_proc_dir, "%s", dir);
    setenv("HOMEPLUS_PROC", g_proc_dir, 1);
    setenv("HOMEPLUS_STREMIO_GRACE_MS", "60", 1);

    test_closed_stops_server();
    test_reopened_within_grace();
    test_still_running_or_sam_unknown();
    test_other_apps_do_nothing();
    test_check_stops_leftover();
    test_comm_then_cmdline();
    test_empty_or_missing_proc();
    test_kill_error_handled();
    test_reopened_while_sam_is_asked();

    rm_rf(g_proc_dir);

    printf("stremio_server_test: %d tests, %d failures\n", tests_run, failures);
    return failures ? 1 : 0;
}

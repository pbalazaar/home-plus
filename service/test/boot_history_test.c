/* Unit tests for service/src/boot_history.c (100% parity with test/boot-history.test.js) */
#include "boot_history.h"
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

typedef struct {
    char dir[128];
    char file[256];
    char bid_file[256];
    char up_file[256];
    char script_file[256];
    StrBuf logs;
    int writes;
    int64_t fake_now;
    Loop *loop;
} TvFixture;

static int64_t fake_now_fn(void *ctx)
{
    TvFixture *t = ctx;
    return t->fake_now ? t->fake_now : clock_now_ms();
}

static void cap_log(const char *msg, void *ctx)
{
    TvFixture *t = ctx;
    sb_puts(&t->logs, msg);
    sb_putc(&t->logs, '\n');
}

static int cap_write(const char *file, const char *text, void *ctx)
{
    TvFixture *t = ctx;
    t->writes++;
    return write_file_atomic(file, text, strlen(text), 0644);
}

static void tv_init(TvFixture *t, const char *boot, const char *up, const char *before)
{
    memset(t, 0, sizeof *t);
    sb_init(&t->logs);
    snprintf(t->dir, sizeof t->dir, "/tmp/homeplus-bh-test-XXXXXX");
    CHECK(mkdtemp(t->dir) != NULL, "mkdtemp");
    snprintf(t->file, sizeof t->file, "%s/homeplus-boots.log", t->dir);
    snprintf(t->bid_file, sizeof t->bid_file, "%s/boot_id", t->dir);
    snprintf(t->up_file, sizeof t->up_file, "%s/uptime", t->dir);
    if (boot) write_file_atomic(t->bid_file, boot, strlen(boot), 0644);
    if (up) write_file_atomic(t->up_file, up, strlen(up), 0644);
    if (before) write_file_atomic(t->file, before, strlen(before), 0644);
    t->loop = loop_new();
}

static void tv_free(TvFixture *t)
{
    loop_free(t->loop);
    sb_free(&t->logs);
    rm_rf(t->dir);
}

static int count_lines(const char *s)
{
    int n = 0;
    for (; s && *s; s++) if (*s == '\n') n++;
    return n;
}

static void test_basic_and_started(void)
{
    TvFixture t;
    tv_init(&t, "3f2a9c1e-77d0-4c1b-9a51-0d6c2b8e4f10\n", "54.3 120.50\n", NULL);
    BootHistoryOpts opts = {
        .loop = t.loop, .file = t.file, .boot_id_file = t.bid_file, .uptime_file = t.up_file,
        .log_fn = cap_log, .write_fn = cap_write, .ctx = &t
    };
    BootHistory *bh = boot_history_new(&opts);
    boot_history_note(bh, "something");
    char *raw = read_file_all(t.file, 65536, NULL);
    CHECK(raw && strstr(raw, "Z boot 3f2a9c1e up 54s: something\n") != NULL, "note format: %s", raw ? raw : "null");
    free(raw);
    boot_history_free(bh);
    tv_free(&t);

    /* Service started after boot script ran */
    tv_init(&t, "3f2a9c1e-77d0-4c1b-9a51-0d6c2b8e4f10\n", "54.3 120.50\n",
            "2026-11-28T14:04:30Z boot 0badc0de up 50s: boot script started\n"
            "2026-11-28T14:04:30Z boot 3f2a9c1e up 51s: boot script started\n");
    opts.loop = t.loop; opts.file = t.file; opts.boot_id_file = t.bid_file; opts.uptime_file = t.up_file;
    bh = boot_history_new(&opts);
    boot_history_start(bh, "0.26.0");
    raw = read_file_all(t.file, 65536, NULL);
    CHECK(raw && count_lines(raw) == 3, "3 lines");
    CHECK(raw && strstr(raw, " boot 3f2a9c1e up 54s: service 0.26.0 started\n") != NULL, "started line");
    CHECK(boot_history_script_ran(bh) == 1, "script ran == 1");
    free(raw);
    boot_history_free(bh);
    tv_free(&t);
}

static void test_failsafe_immediate_and_delayed(void)
{
    /* Uptime past grace -> failsafe logged immediately */
    TvFixture t;
    tv_init(&t, "3f2a9c1e-77d0-4c1b-9a51-0d6c2b8e4f10\n", "4000.2 120.0\n",
            "2026-11-28T14:04:30Z boot 0badc0de up 51s: boot script started\n");
    BootHistoryOpts opts = {
        .loop = t.loop, .file = t.file, .boot_id_file = t.bid_file, .uptime_file = t.up_file,
        .log_fn = cap_log, .write_fn = cap_write, .ctx = &t
    };
    BootHistory *bh = boot_history_new(&opts);
    boot_history_start(bh, "0.26.0");
    char *raw = read_file_all(t.file, 65536, NULL);
    CHECK(raw && count_lines(raw) == 3, "3 lines on failsafe (%d)", raw ? count_lines(raw) : -1);
    CHECK(raw && strstr(raw, "service 0.26.0 started with no boot script in this start-up yet\n"), "no boot script yet");
    CHECK(raw && strstr(raw, "failsafe mode)\n"), "failsafe noted");
    CHECK(t.logs.data && strstr(t.logs.data, "failsafe mode"), "failsafe logged");
    free(raw);
    boot_history_free(bh);
    tv_free(&t);

    /* Early start: timer fires -> failsafe if script still absent, quiet if script ran late */
    for (int late = 0; late <= 1; late++) {
        tv_init(&t, "3f2a9c1e-77d0-4c1b-9a51-0d6c2b8e4f10\n", "1.0 1.0\n",
                "2026-11-28T14:04:30Z boot 0badc0de up 50s: boot script started\n");
        opts.loop = t.loop; opts.file = t.file; opts.boot_id_file = t.bid_file; opts.uptime_file = t.up_file;
        opts.grace_s = 2; /* 1s timer so test runs quickly! */
        /* Note: grace_s=2 with up=1 -> delay 1000ms; let's verify exact behavior */
        opts.grace_s = 1; /* wait: up=0 -> 1s? Let's use up="0.9" and grace_s=1 -> 1s timer? Better: up="0.9" -> floor=0, grace_s=1 -> 1000ms. */
        write_file_atomic(t.up_file, "0.9 1.0\n", 8, 0644);
        bh = boot_history_new(&opts);
        boot_history_start(bh, "0.26.0");
        if (late) {
            FILE *f = fopen(t.file, "a");
            fputs("2026-11-28T14:05:00Z boot 3f2a9c1e up 1s: boot script started\n", f);
            fclose(f);
        }
        /* Step loop past 1000ms */
        int64_t end = monotonic_ms() + 1200;
        while (monotonic_ms() < end) loop_step(t.loop, 50);
        raw = read_file_all(t.file, 65536, NULL);
        CHECK(raw && count_lines(raw) == 3, "delayed late=%d lines=%d", late, raw ? count_lines(raw) : -1);
        if (late) CHECK(raw && !strstr(raw, "failsafe mode"), "late script suppresses failsafe");
        else CHECK(raw && strstr(raw, "didn't run in this start-up"), "missing script logs failsafe");
        free(raw);
        boot_history_free(bh);
        tv_free(&t);
    }
}

static void test_unknown_install_and_trim(void)
{
    /* No prior boot script line -> unknown (-1), no failsafe */
    TvFixture t;
    tv_init(&t, "3f2a9c1e-77d0-4c1b-9a51-0d6c2b8e4f10\n", "4000.2 120.0\n", NULL);
    BootHistoryOpts opts = {
        .loop = t.loop, .file = t.file, .boot_id_file = t.bid_file, .uptime_file = t.up_file,
        .log_fn = cap_log, .write_fn = cap_write, .ctx = &t
    };
    BootHistory *bh = boot_history_new(&opts);
    boot_history_start(bh, "0.26.0");
    CHECK(boot_history_script_ran(bh) == -1, "unknown without prior script line");
    CHECK(t.logs.len == 0, "no log");
    boot_history_free(bh);
    tv_free(&t);

    /* Installed/updated in this start-up (scriptFile ctime > now - up*1000) */
    tv_init(&t, "3f2a9c1e-77d0-4c1b-9a51-0d6c2b8e4f10\n", "4000.2 120.0\n",
            "2026-11-28T14:04:30Z boot 0badc0de up 51s: boot script started\n");
    snprintf(t.script_file, sizeof t.script_file, "%s/50-homeplus", t.dir);
    write_file_atomic(t.script_file, "#!/bin/sh\n", 10, 0755);
    struct stat st;
    CHECK(stat(t.script_file, &st) == 0, "stat script");
#ifdef __APPLE__
    int64_t ctime_ms = (int64_t)st.st_ctimespec.tv_sec * 1000 + st.st_ctimespec.tv_nsec / 1000000;
#else
    int64_t ctime_ms = (int64_t)st.st_ctim.tv_sec * 1000 + st.st_ctim.tv_nsec / 1000000;
#endif
    t.fake_now = ctime_ms + 1000;
    opts.loop = t.loop; opts.file = t.file; opts.boot_id_file = t.bid_file; opts.uptime_file = t.up_file;
    opts.script_file = t.script_file; opts.now_ms = fake_now_fn;
    bh = boot_history_new(&opts);
    boot_history_start(bh, "0.26.0");
    CHECK(boot_history_script_ran(bh) == -1, "installed this boot -> -1");
    t.fake_now = ctime_ms + 4001 * 1000;
    CHECK(boot_history_script_ran(bh) == 0, "installed before boot -> 0");
    boot_history_free(bh);
    tv_free(&t);

    /* Away from TV (no /proc) */
    tv_init(&t, NULL, NULL, NULL);
    opts.loop = t.loop; opts.file = t.file; opts.boot_id_file = t.bid_file; opts.uptime_file = t.up_file;
    opts.script_file = NULL; opts.now_ms = NULL;
    bh = boot_history_new(&opts);
    boot_history_start(bh, "0.26.0");
    char *raw = read_file_all(t.file, 65536, NULL);
    CHECK(raw && strstr(raw, " boot ? up ?s: service 0.26.0 started\n") != NULL, "no /proc format");
    free(raw);
    boot_history_free(bh);
    tv_free(&t);

    /* Trim > keep + keep/4 */
    StrBuf old;
    sb_init(&old);
    for (int i = 0; i < 12; i++) sb_printf(&old, "2026-11-01T00:00:%02dZ boot 0badc0de up 9s: old %d\n", i, i);
    tv_init(&t, "3f2a9c1e\n", "10.0 10.0\n", old.data);
    sb_free(&old);
    opts.loop = t.loop; opts.file = t.file; opts.boot_id_file = t.bid_file; opts.uptime_file = t.up_file;
    opts.keep = 10;
    bh = boot_history_new(&opts);
    boot_history_note(bh, "new");
    CHECK(t.writes == 1, "trimmed once (writes=%d)", t.writes);
    raw = read_file_all(t.file, 65536, NULL);
    CHECK(raw && count_lines(raw) == 10 && strstr(raw, ": old 3\n") && strstr(raw, ": new\n"), "trimmed to last 10");
    free(raw);
    boot_history_note(bh, "newer");
    CHECK(t.writes == 1, "not trimmed again at 11 lines");
    boot_history_free(bh);
    tv_free(&t);

    /* Unwritable history logs and does not crash */
    tv_init(&t, "3f2a9c1e\n", "10.0 10.0\n", NULL);
    CHECK(mkdir(t.file, 0755) == 0, "mkdir blocking file");
    opts.loop = t.loop; opts.file = t.file; opts.boot_id_file = t.bid_file; opts.uptime_file = t.up_file;
    opts.keep = 0;
    bh = boot_history_new(&opts);
    boot_history_note(bh, "something");
    CHECK(t.logs.data && strncmp(t.logs.data, "start-up history: ", 18) == 0, "logged write error");
    boot_history_free(bh);
    tv_free(&t);
}

int main(void)
{
    test_basic_and_started();
    test_failsafe_immediate_and_delayed();
    test_unknown_install_and_trim();
    if (failures) {
        printf("boot_history_test: %d failure(s)\n", failures);
        return 1;
    }
    printf("boot_history_test: ok\n");
    return 0;
}

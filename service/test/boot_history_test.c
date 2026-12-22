/* Tests of service/src/boot_history.c: a line for each start-up, and one Homebrew Channel skipped init.d in told apart */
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

#define FAILSAFE "Home+'s boot script didn't run in this start-up: Homebrew Channel skips its init.d after a start-up that didn't finish (its failsafe mode)\n"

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
    int when[6], len = 0;
    CHECK(raw && sscanf(raw, "%4d-%2d-%2dT%2d:%2d:%2dZ boot 3f2a9c1e up 54s: something%n", &when[0], &when[1], &when[2], &when[3], &when[4], &when[5], &len) == 6 &&
          len == 52 && !strcmp(raw + len, "\n"), "note format: %s", raw ? raw : "null");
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
    CHECK(raw && strstr(raw, " up 4000s: service 0.26.0 started with no boot script in this start-up yet\n"), "no boot script yet");
    CHECK(raw && strstr(raw, " up 4000s: " FAILSAFE), "failsafe noted: %s", raw);
    CHECK(t.logs.data && !strcmp(t.logs.data, FAILSAFE), "failsafe logged: %s", t.logs.data);
    free(raw);
    boot_history_free(bh);
    tv_free(&t);

    /* Early start: it looks again 180 s into the start-up (here a second away) -> failsafe if the script is still absent,
     * quiet if it ran late */
    for (int late = 0; late <= 1; late++) {
        tv_init(&t, "3f2a9c1e-77d0-4c1b-9a51-0d6c2b8e4f10\n", "179.9 1.0\n",
                "2026-11-28T14:04:30Z boot 0badc0de up 50s: boot script started\n");
        opts.loop = t.loop; opts.file = t.file; opts.boot_id_file = t.bid_file; opts.uptime_file = t.up_file;
        bh = boot_history_new(&opts);
        int64_t start = monotonic_ms();
        boot_history_start(bh, "0.26.0");
        if (late) {
            FILE *f = fopen(t.file, "a");
            fputs("2026-11-28T14:05:00Z boot 3f2a9c1e up 95s: boot script started\n", f);
            fclose(f);
        }
        while (monotonic_ms() - start < (late ? 1200 : 5000) && !t.logs.len) loop_step(t.loop, 50);
        CHECK(late || monotonic_ms() - start >= 990, "after %d ms", (int)(monotonic_ms() - start));
        raw = read_file_all(t.file, 65536, NULL);
        CHECK(raw && count_lines(raw) == 3, "delayed late=%d lines=%d", late, raw ? count_lines(raw) : -1);
        if (late) CHECK(raw && !strstr(raw, "failsafe mode"), "late script suppresses failsafe");
        else CHECK(raw && strstr(raw, "didn't run in this start-up"), "missing script logs failsafe");
        free(raw);
        boot_history_free(bh);
        tv_free(&t);
    }

    /* 180 s in, it needn't wait */
    tv_init(&t, "3f2a9c1e-77d0-4c1b-9a51-0d6c2b8e4f10\n", "180.0 1.0\n",
            "2026-11-28T14:04:30Z boot 0badc0de up 50s: boot script started\n");
    opts.loop = t.loop; opts.file = t.file; opts.boot_id_file = t.bid_file; opts.uptime_file = t.up_file;
    bh = boot_history_new(&opts);
    boot_history_start(bh, "0.26.0");
    CHECK(t.logs.data && strstr(t.logs.data, "failsafe mode"), "at once");
    boot_history_free(bh);
    tv_free(&t);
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
    char *raw = read_file_all(t.file, 65536, NULL);
    CHECK(raw && count_lines(raw) == 1 && strstr(raw, " up 4000s: service 0.26.0 started\n"), "no failsafe line: %s", raw ? raw : "null");
    free(raw);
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
    raw = read_file_all(t.file, 65536, NULL);
    CHECK(raw && count_lines(raw) == 2 && strstr(raw, " service 0.26.0 started\n"), "no failsafe line: %s", raw ? raw : "null");
    free(raw);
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
    raw = read_file_all(t.file, 65536, NULL);
    CHECK(raw && count_lines(raw) == 1 && strstr(raw, " boot ? up ?s: service 0.26.0 started\n") != NULL, "no /proc format");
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
    raw = read_file_all(t.file, 65536, NULL);
    CHECK(t.writes == 1 && raw && count_lines(raw) == 11, "not trimmed again at 11 lines");
    free(raw);
    boot_history_free(bh);
    tv_free(&t);

    /* However long it has become (400 lines are kept) */
    sb_init(&old);
    for (int i = 0; i < 20000; i++) sb_printf(&old, "2026-11-01T00:00:00Z boot 0badc0de up 9s: an old start-up, one of many: %d\n", i);
    tv_init(&t, "3f2a9c1e\n", "10.0 10.0\n", old.data);
    CHECK(old.len > 1024 * 1024, "%zu", old.len);
    sb_free(&old);
    opts.loop = t.loop; opts.file = t.file; opts.boot_id_file = t.bid_file; opts.uptime_file = t.up_file;
    opts.keep = 0;
    bh = boot_history_new(&opts);
    boot_history_note(bh, "new");
    raw = read_file_all(t.file, 0, NULL);
    CHECK(raw && count_lines(raw) == 400 && strstr(raw, " many: 19601\n") && !strstr(raw, " many: 19600\n") && strstr(raw, ": new\n"), "trimmed: %d lines", raw ? count_lines(raw) : -1);
    free(raw);
    boot_history_free(bh);
    tv_free(&t);

    /* Unwritable history logs and does not crash */
    tv_init(&t, "3f2a9c1e\n", "10.0 10.0\n", NULL);
    CHECK(mkdir(t.file, 0755) == 0, "mkdir blocking file");
    opts.loop = t.loop; opts.file = t.file; opts.boot_id_file = t.bid_file; opts.uptime_file = t.up_file;
    bh = boot_history_new(&opts);
    boot_history_note(bh, "something");
    CHECK(t.logs.data && strncmp(t.logs.data, "start-up history: ", 18) == 0, "logged write error");
    boot_history_free(bh);
    tv_free(&t);
}

/* What else the service asks of it: how often something was noted in this start-up, and how long ago that began */
static void test_count_and_uptime(void)
{
    TvFixture t;
    tv_init(&t, "3f2a9c1e-77d0-4c1b-9a51-0d6c2b8e4f10\n", "61.9 120.50\n",
            "2026-11-28T14:04:30Z boot 0badc0de up 60s: the hook: started\n"
            "2026-11-28T15:04:30Z boot 3f2a9c1e up 51s: boot script started\n"
            "2026-11-28T15:04:40Z boot 3f2a9c1e up 60s: the hook: started\n"
            "2026-11-28T15:04:41Z boot 3f2a9c1e up ?s: the hook: it said \"the hook: no\"\n"
            "2026-11-28T15:04:42Z boot 3f2a9c1e up 62s: it said: the hook: started\n"
            "2026-11-28T15:04:43Z boot 3f2a9c1e");
    BootHistoryOpts opts = {
        .loop = t.loop, .file = t.file, .boot_id_file = t.bid_file, .uptime_file = t.up_file,
        .log_fn = cap_log, .write_fn = cap_write, .ctx = &t
    };
    BootHistory *bh = boot_history_new(&opts);
    CHECK(boot_history_uptime(bh) == 61, "whole seconds: %d", (int)boot_history_uptime(bh));
    CHECK(boot_history_count(bh, "the hook") == 2, "this start-up's that begin so: %d", boot_history_count(bh, "the hook"));
    CHECK(boot_history_count(bh, "another") == 0, "none: %d", boot_history_count(bh, "another"));
    boot_history_note(bh, "the hook: again");
    CHECK(boot_history_count(bh, "the hook") == 3, "and its own: %d", boot_history_count(bh, "the hook"));

    /* another start-up's are none of this one's, nor are those of no known one */
    write_file_atomic(t.bid_file, "77777777-77d0\n", 14, 0644);
    CHECK(boot_history_count(bh, "the hook") == 0, "the next start-up: %d", boot_history_count(bh, "the hook"));
    unlink(t.bid_file);
    unlink(t.up_file);
    boot_history_note(bh, "the hook: once more");
    CHECK(boot_history_count(bh, "the hook") == 0, "it isn't known which: %d", boot_history_count(bh, "the hook"));
    CHECK(boot_history_uptime(bh) == -1, "nor since when: %d", (int)boot_history_uptime(bh));
    unlink(t.file);
    CHECK(boot_history_count(bh, "the hook") == 0, "no history");
    CHECK(boot_history_count(NULL, "the hook") == 0 && boot_history_uptime(NULL) == -1, "nobody to ask");
    boot_history_free(bh);
    tv_free(&t);
}

int main(void)
{
    test_basic_and_started();
    test_failsafe_immediate_and_delayed();
    test_unknown_install_and_trim();
    test_count_and_uptime();
    if (failures) {
        printf("boot_history_test: %d failure(s)\n", failures);
        return 1;
    }
    printf("boot_history_test: ok\n");
    return 0;
}

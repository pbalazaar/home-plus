/* Home+'s service: its start-ups' history. See boot_history.h. */
#include "boot_history.h"
#include "util.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

struct BootHistory {
    Loop *loop;
    char file[1024];
    char script_file[1024];
    char script_mark[1024];
    char boot_id_file[1024];
    char uptime_file[1024];
    int keep;
    int grace_s;
    int64_t (*now_ms)(void *ctx);
    void (*log_fn)(const char *msg, void *ctx);
    int (*write_fn)(const char *file, const char *text, void *ctx);
    void *ctx;
    LoopTimerId grace_timer;
};

static int64_t bh_now_ms(const BootHistory *bh)
{
    return bh->now_ms ? bh->now_ms(bh->ctx) : clock_now_ms();
}

static void bh_log(const BootHistory *bh, const char *msg)
{
    if (bh->log_fn) bh->log_fn(msg, bh->ctx);
    else log_msg("%s", msg);
}

static int bh_write(const BootHistory *bh, const char *text)
{
    if (bh->write_fn) return bh->write_fn(bh->file, text, bh->ctx);
    return write_file_atomic(bh->file, text, strlen(text), 0644);
}

static void bh_boot_id(const BootHistory *bh, char out[16])
{
    char *raw = read_file_all(bh->boot_id_file, 256, NULL);
    if (!raw) {
        snprintf(out, 16, "?");
        return;
    }
    const char *p = raw;
    while (*p && isspace((unsigned char)*p)) p++;
    size_t len = 0;
    while (p[len] && !isspace((unsigned char)p[len]) && len < 8) len++;
    if (len == 0) {
        snprintf(out, 16, "?");
    } else {
        memcpy(out, p, len);
        out[len] = '\0';
    }
    free(raw);
}

/* Returns floored uptime in seconds, or -1 if unavailable. */
static int64_t bh_uptime(const BootHistory *bh)
{
    char *raw = read_file_all(bh->uptime_file, 256, NULL);
    if (!raw) return -1;
    char *end = NULL;
    double s = strtod(raw, &end);
    int valid = (end != raw && isfinite(s) && s >= 0.0);
    free(raw);
    return valid ? (int64_t)floor(s) : -1;
}

static int split_nonempty_lines(const char *raw, char ***out_lines, int *out_n)
{
    *out_lines = NULL;
    *out_n = 0;
    if (!raw) return 0;
    int cap = 32, n = 0;
    char **arr = malloc((size_t)cap * sizeof *arr);
    if (!arr) return -1;
    const char *p = raw;
    while (*p) {
        const char *nl = strchr(p, '\n');
        size_t len = nl ? (size_t)(nl - p) : strlen(p);
        if (len > 0) {
            if (n == cap) {
                cap *= 2;
                char **grown = realloc(arr, (size_t)cap * sizeof *arr);
                if (!grown) {
                    for (int i = 0; i < n; i++) free(arr[i]);
                    free(arr);
                    return -1;
                }
                arr = grown;
            }
            char *line = malloc(len + 1);
            if (!line) {
                for (int i = 0; i < n; i++) free(arr[i]);
                free(arr);
                return -1;
            }
            memcpy(line, p, len);
            line[len] = '\0';
            arr[n++] = line;
        }
        if (!nl) break;
        p = nl + 1;
    }
    *out_lines = arr;
    *out_n = n;
    return 0;
}

static void free_lines(char **lines, int n)
{
    if (!lines) return;
    for (int i = 0; i < n; i++) free(lines[i]);
    free(lines);
}

BootHistory *boot_history_new(const BootHistoryOpts *opts)
{
    if (!opts || !opts->file) return NULL;
    BootHistory *bh = calloc(1, sizeof *bh);
    if (!bh) return NULL;
    bh->loop = opts->loop;
    snprintf(bh->file, sizeof bh->file, "%s", opts->file);
    if (opts->script_file) snprintf(bh->script_file, sizeof bh->script_file, "%s", opts->script_file);
    const char *mark = opts->script_mark ? opts->script_mark
                                         : env_str("HOMEPLUS_BOOT_SCRIPT_MARK", "/tmp/homeplus-boot-script");
    snprintf(bh->script_mark, sizeof bh->script_mark, "%s", mark);
    const char *bid = opts->boot_id_file ? opts->boot_id_file
                                         : env_str("HOMEPLUS_BOOT_ID_FILE", "/proc/sys/kernel/random/boot_id");
    const char *up = opts->uptime_file ? opts->uptime_file
                                       : env_str("HOMEPLUS_UPTIME_FILE", "/proc/uptime");
    snprintf(bh->boot_id_file, sizeof bh->boot_id_file, "%s", bid);
    snprintf(bh->uptime_file, sizeof bh->uptime_file, "%s", up);
    bh->keep = opts->keep > 0 ? opts->keep : 400;
    bh->grace_s = opts->grace_s > 0 ? opts->grace_s : 180;
    bh->now_ms = opts->now_ms;
    bh->log_fn = opts->log_fn;
    bh->write_fn = opts->write_fn;
    bh->ctx = opts->ctx;
    return bh;
}

void boot_history_free(BootHistory *bh)
{
    if (!bh) return;
    if (bh->loop && bh->grace_timer) loop_timer_cancel(bh->loop, bh->grace_timer);
    free(bh);
}

const char *boot_history_file(const BootHistory *bh)
{
    return bh ? bh->file : "";
}

void boot_history_note(BootHistory *bh, const char *what)
{
    if (!bh || !what) return;
    int64_t up = bh_uptime(bh);
    char bid[16], ts[32];
    bh_boot_id(bh, bid);
    iso_utc_now(ts, sizeof ts, 0);

    StrBuf line;
    sb_init(&line);
    if (up < 0) sb_printf(&line, "%s boot %s up ?s: %s\n", ts, bid, what);
    else sb_printf(&line, "%s boot %s up %llds: %s\n", ts, bid, (long long)up, what);

    int fd = open(bh->file, O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0644);
    if (fd < 0) {
        char err[256];
        snprintf(err, sizeof err, "start-up history: %s", strerror(errno));
        bh_log(bh, err);
        sb_free(&line);
        return;
    }
    ssize_t wr = 0;
    for (size_t done = 0; done < line.len && wr >= 0; done += (size_t)(wr > 0 ? wr : 0)) {
        wr = write(fd, line.data + done, line.len - done);
        if (wr < 0 && errno == EINTR) wr = 0;
    }
    int saved_err = errno;
    close(fd);
    sb_free(&line);
    if (wr < 0) {
        char err[256];
        snprintf(err, sizeof err, "start-up history: %s", strerror(saved_err));
        bh_log(bh, err);
        return;
    }

    char *raw = read_file_all(bh->file, 0, NULL);
    if (!raw) return;
    char **lines = NULL;
    int n = 0;
    if (split_nonempty_lines(raw, &lines, &n) == 0 && n > bh->keep + bh->keep / 4) {
        StrBuf trimmed;
        sb_init(&trimmed);
        for (int i = n - bh->keep; i < n; i++) {
            sb_puts(&trimmed, lines[i]);
            sb_putc(&trimmed, '\n');
        }
        if (bh_write(bh, trimmed.data ? trimmed.data : "") < 0) {
            char err[256];
            snprintf(err, sizeof err, "start-up history: %s", strerror(errno));
            bh_log(bh, err);
        }
        sb_free(&trimmed);
    }
    free_lines(lines, n);
    free(raw);
}

int boot_history_script_ran(const BootHistory *bh)
{
    if (!bh) return -1;
    if (access(bh->script_mark, F_OK) == 0) return 1;

    char *raw = read_file_all(bh->file, 0, NULL);
    char **lines = NULL;
    int n = 0, ever = 0;
    if (raw) (void)split_nonempty_lines(raw, &lines, &n);
    free(raw);
    for (int i = 0; i < n && !ever; i++) ever = ends_with(lines[i], " boot script started");
    free_lines(lines, n);
    if (!ever) return -1;

    int64_t up = bh_uptime(bh);
    if (bh->script_file[0] && up >= 0) {
        struct stat st;
        if (stat(bh->script_file, &st) == 0) {
#ifdef __APPLE__
            int64_t ctime_ms = (int64_t)st.st_ctimespec.tv_sec * 1000 + st.st_ctimespec.tv_nsec / 1000000;
#else
            int64_t ctime_ms = (int64_t)st.st_ctim.tv_sec * 1000 + st.st_ctim.tv_nsec / 1000000;
#endif
            if (ctime_ms > bh_now_ms(bh) - up * 1000) return -1;
        }
    }
    return 0;
}

int64_t boot_history_uptime(const BootHistory *bh)
{
    return bh ? bh_uptime(bh) : -1;
}

static void check_failsafe(BootHistory *bh)
{
    if (boot_history_script_ran(bh) != 0) return;
    static const char WHY[] =
        "Home+'s boot script didn't run in this start-up: Homebrew Channel skips its init.d after "
        "a start-up that didn't finish (its failsafe mode)";
    bh_log(bh, WHY);
    boot_history_note(bh, WHY);
}

static void on_grace_timer(Loop *loop, void *ctx)
{
    (void)loop;
    BootHistory *bh = ctx;
    bh->grace_timer = 0;
    check_failsafe(bh);
}

void boot_history_start(BootHistory *bh, const char *version)
{
    if (!bh || !version) return;
    int64_t up = bh_uptime(bh);
    char bid[16];
    bh_boot_id(bh, bid);
    int known = (up >= 0 && strcmp(bid, "?") != 0);
    int ran = !known || boot_history_script_ran(bh) != 0;

    char msg[160];
    snprintf(msg, sizeof msg, "service %s started%s",
             version, ran ? "" : " with no boot script in this start-up yet");
    boot_history_note(bh, msg);
    if (ran) return;

    if (up >= bh->grace_s) {
        check_failsafe(bh);
        return;
    }
    if (bh->loop) {
        if (bh->grace_timer) loop_timer_cancel(bh->loop, bh->grace_timer);
        bh->grace_timer = loop_timer_add(bh->loop, (bh->grace_s - up) * 1000, 0, on_grace_timer, bh);
    }
}

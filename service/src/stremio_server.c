/* Home+ native service: stop Stremio's lingering streaming server (io.strem.tv.server).
 *
 * Stremio's streaming server is a webOS service of its own (~30 MB) that keeps running
 * after io.strem.tv closes, and webOS's memory manager closes apps, not services.
 * Once io.strem.tv has stayed closed for HOMEPLUS_STREMIO_GRACE_MS (default 10 s),
 * scan HOMEPLUS_PROC (default /proc), reading <pid>/comm first ("io.strem.tv.ser" or "node")
 * before touching <pid>/cmdline (reading cmdline can block on its process, comm cannot),
 * confirm io.strem.tv is absent via applicationManager/running, and send SIGTERM. */
#include "stremio_server.h"

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cJSON.h"
#include "luna_bus.h"
#include "util.h"

#define DEFAULT_GRACE_MS 10000
#define SERVER_COMM_15   "io.strem.tv.ser" /* first 15 chars of io.strem.tv.server */

struct StremioServer {
    Loop *loop;
    StremioServerKillFn kill_fn;
    void *kill_ctx;
    LoopTimerId timer;
    LunaCallId running_call;
    int calling_now;
    char pending_why[64];
};

static int64_t grace_ms(void)
{
    int64_t ms = env_i64("HOMEPLUS_STREMIO_GRACE_MS", DEFAULT_GRACE_MS);
    return ms > 0 ? ms : DEFAULT_GRACE_MS;
}

static int is_digits(const char *s)
{
    if (!s || !*s) return 0;
    for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
        if (*p < '0' || *p > '9') return 0;
    }
    return 1;
}

static char *trim_ascii(char *s)
{
    while (*s && (*s == ' ' || *s == '\t' || *s == '\r' || *s == '\n')) s++;
    size_t n = strlen(s);
    while (n > 0 && (s[n - 1] == ' ' || s[n - 1] == '\t' || s[n - 1] == '\r' || s[n - 1] == '\n')) {
        s[--n] = '\0';
    }
    return s;
}

static void stop_server_procs(StremioServer *s, const char *why)
{
    const char *proc = env_str("HOMEPLUS_PROC", "/proc");
    DIR *d = opendir(proc);
    if (!d) return;

    struct dirent *de;
    while ((de = readdir(d)) != NULL) {
        if (!is_digits(de->d_name)) continue;

        char path[1024];
        int n = snprintf(path, sizeof path, "%s/%s/comm", proc, de->d_name);
        if (n < 0 || (size_t)n >= sizeof path) continue;

        char *comm_buf = read_file_all(path, 256, NULL);
        if (!comm_buf) continue;
        char *comm = trim_ascii(comm_buf);
        int comm_ok = (strcmp(comm, SERVER_COMM_15) == 0 || strcmp(comm, "node") == 0);
        free(comm_buf);
        if (!comm_ok) continue;

        n = snprintf(path, sizeof path, "%s/%s/cmdline", proc, de->d_name);
        if (n < 0 || (size_t)n >= sizeof path) continue;

        char *cmd_buf = read_file_all(path, 65536, NULL);
        if (!cmd_buf) continue;
        /* cmd_buf is NUL-terminated; the first embedded NUL ends argv[0], matching split('\0')[0]. */
        char *arg0 = trim_ascii(cmd_buf);
        int match = (strcmp(arg0, STREMIO_SERVER_PROC) == 0);
        free(cmd_buf);
        if (!match) continue;

        char *end = NULL;
        long pid_l = strtol(de->d_name, &end, 10);
        if (!end || *end != '\0' || pid_l <= 0) continue;
        pid_t pid = (pid_t)pid_l;

        errno = 0;
        int rc = s->kill_fn ? s->kill_fn(pid, SIGTERM, s->kill_ctx) : kill(pid, SIGTERM);
        if (rc == 0) {
            log_msg("stremio: stopped its server, pid %ld (%s)", (long)pid, why ? why : "");
        } else {
            const char *why_not = errno == ESRCH ? "kill ESRCH" : errno == EPERM ? "kill EPERM"
                                  : errno ? strerror(errno) : "failed";
            log_msg("stremio: couldn't stop its server, pid %ld: %s", (long)pid, why_not);
        }
    }
    closedir(d);
}

static void on_running_reply(const cJSON *payload, void *ctx)
{
    StremioServer *s = ctx;
    s->calling_now = 0;
    s->running_call = 0;

    if (!payload || !cJSON_IsObject(payload)) return;
    const cJSON *rv = cJSON_GetObjectItemCaseSensitive(payload, "returnValue");
    if (cJSON_IsFalse(rv)) return;
    const cJSON *arr = cJSON_GetObjectItemCaseSensitive(payload, "running");
    if (!cJSON_IsArray(arr)) return;

    const cJSON *item = NULL;
    cJSON_ArrayForEach(item, arr) {
        const char *id = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(item, "id"));
        if (id && strcmp(id, STREMIO_LG_APP_ID) == 0) return;
    }

    stop_server_procs(s, s->pending_why);
}

static void on_grace_timer(Loop *loop, void *ctx)
{
    (void)loop;
    StremioServer *s = ctx;
    s->timer = 0;
    s->calling_now = 1;
    LunaCallId id = luna_call("luna://com.webos.applicationManager/running", "{}", 0,
                              on_running_reply, s);
    if (s->calling_now) {
        s->running_call = id;
        s->calling_now = 0;
    }
}

static void cancel_pending(StremioServer *s)
{
    if (s->timer) {
        loop_timer_cancel(s->loop, s->timer);
        s->timer = 0;
    }
    if (s->running_call) {
        luna_cancel(s->running_call);
        s->running_call = 0;
    }
}

static void schedule_later(StremioServer *s, const char *why)
{
    cancel_pending(s);
    snprintf(s->pending_why, sizeof s->pending_why, "%s", why ? why : "");
    s->timer = loop_timer_add(s->loop, grace_ms(), 0, on_grace_timer, s);
}

StremioServer *stremio_server_new(Loop *loop, StremioServerKillFn kill_fn, void *kill_ctx)
{
    if (!loop) return NULL;
    StremioServer *s = calloc(1, sizeof *s);
    if (!s) return NULL;
    s->loop = loop;
    s->kill_fn = kill_fn;
    s->kill_ctx = kill_ctx;
    return s;
}

void stremio_server_free(StremioServer *s)
{
    if (!s) return;
    cancel_pending(s);
    free(s);
}

void stremio_server_on_life(StremioServer *s, const char *app_id, const char *event)
{
    if (!s || !app_id || strcmp(app_id, STREMIO_LG_APP_ID) != 0) return;
    cancel_pending(s);
    if (event && (strcmp(event, "close") == 0 || strcmp(event, "stop") == 0)) {
        schedule_later(s, "Stremio closed");
    }
}

void stremio_server_check(StremioServer *s)
{
    if (!s) return;
    schedule_later(s, "Stremio isn't open");
}

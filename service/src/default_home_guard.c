/* Home+'s service: the independent recovery of Default Home. See default_home_guard.h. */
#include "default_home_guard.h"
#include "js.h"
#include "util.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#ifdef __APPLE__
#include <mach-o/dyld.h>
#endif

#define DHG_MANAGER  "luna://com.webos.applicationManager/"
#define DHG_SETTINGS "luna://com.webos.settingsservice/"

int dhg_valid_id(const char *s)
{
    if (!s || !*s) return 0;
    for (; *s; s++) {
        if (!(*s >= 'a' && *s <= 'z') && !(*s >= 'A' && *s <= 'Z') && !(*s >= '0' && *s <= '9') &&
            *s != '.' && *s != '_' && *s != '-') return 0;
    }
    return 1;
}

int dhg_valid_home_obj(const cJSON *apps)
{
    if (!cJSON_IsObject(apps)) return 0;
    const cJSON *h = cJSON_GetObjectItemCaseSensitive(apps, "home");
    if (!h || cJSON_IsNull(h)) return 1;
    return cJSON_IsString(h) && dhg_valid_id(h->valuestring);
}

/* (absent, null and a string are all these two ever hold) */
static int same_value(const cJSON *a, const cJSON *b, const char *key)
{
    const cJSON *x = cJSON_GetObjectItemCaseSensitive(a, key);
    const cJSON *y = cJSON_GetObjectItemCaseSensitive(b, key);
    if (!x || !y) return !x && !y;
    if (cJSON_IsNull(x) && cJSON_IsNull(y)) return 1;
    return cJSON_IsString(x) && cJSON_IsString(y) && strcmp(x->valuestring, y->valuestring) == 0;
}

int dhg_home_val_eq(const cJSON *a, const cJSON *b) { return same_value(a, b, "home"); }
int dhg_same_transaction(const cJSON *a, const cJSON *b) { return same_value(a, b, "transaction"); }

int dhg_sync_dir(const char *dir)
{
#ifdef __linux__
    int fd = open(dir, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (fd < 0) return -1;
    int rc = fsync(fd), saved = errno;
    close(fd);
    errno = saved;
    return rc;
#else
    (void)dir;
    return 0;
#endif
}

int dhg_atomic(const char *file, const cJSON *value)
{
    if (!file || !value) return -1;
    char *json = cJSON_Print(value);
    if (!json) return -1;
    int rc = write_file_durable(file, json, strlen(json), 0600);
    free(json);
    return rc;
}

cJSON *dhg_load(const char *file, int *out_errno)
{
    if (out_errno) *out_errno = 0;
    if (!file) { if (out_errno) *out_errno = EINVAL; return NULL; }
    errno = 0;
    char *raw = read_file_all(file, 0, NULL);
    if (!raw) {
        if (out_errno) *out_errno = errno ? errno : EIO; /* (not ENOENT: that says there's nothing to recover) */
        return NULL;
    }
    cJSON *s = cJSON_ParseWithOpts(raw, NULL, 1);
    free(raw);
    if (!cJSON_IsObject(s)) {
        cJSON_Delete(s);
        if (out_errno) *out_errno = EINVAL;
        return NULL;
    }
    const cJSON *ver = cJSON_GetObjectItemCaseSensitive(s, "version");
    const cJSON *active = cJSON_GetObjectItemCaseSensitive(s, "active");
    const cJSON *deadline = cJSON_GetObjectItemCaseSensitive(s, "deadline");
    const cJSON *stock = cJSON_GetObjectItemCaseSensitive(s, "stockHome");
    const cJSON *before = cJSON_GetObjectItemCaseSensitive(s, "before");
    const cJSON *app_dir = cJSON_GetObjectItemCaseSensitive(s, "applicationDir");
    const cJSON *cfg_path = cJSON_GetObjectItemCaseSensitive(s, "configPath");
    const cJSON *prev = cJSON_GetObjectItemCaseSensitive(s, "previous");

    int ok = cJSON_IsNumber(ver) && ver->valuedouble == 1.0 &&
             cJSON_IsBool(active) &&
             (cJSON_IsNull(deadline) || (cJSON_IsNumber(deadline) && isfinite(deadline->valuedouble))) &&
             cJSON_IsString(stock) && dhg_valid_id(stock->valuestring) &&
             dhg_valid_home_obj(before) &&
             cJSON_IsString(app_dir) && app_dir->valuestring[0] == '/' &&
             cJSON_IsString(cfg_path) && cfg_path->valuestring[0] == '/' &&
             cJSON_IsObject(prev);
    if (!ok) {
        cJSON_Delete(s);
        if (out_errno) *out_errno = EINVAL;
        return NULL;
    }
    return s;
}

/* The program that's running */
static char *read_self(size_t *len)
{
#ifdef __APPLE__
    char self[1024] = "";
    uint32_t sz = (uint32_t)sizeof self;
    if (_NSGetExecutablePath(self, &sz) != 0) { errno = ENAMETOOLONG; return NULL; }
#else
    /* The link itself, not where it says it leads: an update may have taken that file away since the start */
    static const char self[] = "/proc/self/exe";
#endif
    return read_file_all(self, 0, len);
}

int dhg_copy_self_durable(const char *dst_path)
{
    if (!dst_path || !*dst_path) { errno = EINVAL; return -1; }
    size_t len = 0, had_len = 0;
    char *bin = read_self(&len), *had = NULL;
    int rc = -1;
    if (bin && len) {
        had = access(dst_path, X_OK) == 0 ? read_file_all(dst_path, len, &had_len) : NULL;
        rc = had && had_len == len && memcmp(had, bin, len) == 0 ? 0 : write_file_durable(dst_path, bin, len, 0755);
    }
    int saved = errno;
    free(had);
    free(bin);
    errno = saved;
    return rc;
}

/* cfg[key] as it was: gone if there was none */
static void put_back(cJSON *cfg, const cJSON *previous, const char *key)
{
    const cJSON *was = cJSON_GetObjectItemCaseSensitive(previous, key);
    if (was) js_set(cfg, key, cJSON_Duplicate(was, 1));
    else cJSON_DeleteItemFromObjectCaseSensitive(cfg, key);
}

int dhg_restore_config(const cJSON *state, char *err, size_t errcap)
{
    const char *cfg_path = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(state, "configPath"));
    const cJSON *prev = cJSON_GetObjectItemCaseSensitive(state, "previous");
    const cJSON *deadline = cJSON_GetObjectItemCaseSensitive(state, "deadline");
    if (!cfg_path || !cJSON_IsObject(prev)) {
        snprintf(err, errcap, "Invalid default Home recovery state");
        return -1;
    }

    errno = 0;
    char *raw = read_file_all(cfg_path, 0, NULL);
    if (!raw) {
        if (errno == ENOENT) return 0;
        snprintf(err, errcap, "Cannot read Home+ config: %s", strerror(errno));
        return -1;
    }
    cJSON *cfg = cJSON_ParseWithOpts(raw, NULL, 1);
    free(raw);
    if (!cJSON_IsObject(cfg)) {
        cJSON_Delete(cfg);
        snprintf(err, errcap, "Invalid Home+ config");
        return -1;
    }

    const cJSON *dhe = cJSON_GetObjectItemCaseSensitive(cfg, "defaultHomeEnabled");
    int owned = cJSON_IsTrue(dhe) || (deadline && !cJSON_IsNull(deadline));

    put_back(cfg, prev, "defaultHomeEnabled");

    const cJSON *hm = cJSON_GetObjectItemCaseSensitive(cfg, "homeMode");
    const cJSON *ho = cJSON_GetObjectItemCaseSensitive(cfg, "homeOverride");
    int hm_watch = cJSON_IsString(hm) && strcmp(hm->valuestring, "watch") == 0;
    if (owned && (hm_watch || cJSON_IsFalse(ho))) {
        put_back(cfg, prev, "homeMode");
        put_back(cfg, prev, "homeOverride");
    }

    int rc = dhg_atomic(cfg_path, cfg);
    cJSON_Delete(cfg);
    if (rc < 0) snprintf(err, errcap, "Cannot write Home+ config: %s", strerror(errno));
    return rc;
}

/* One past the highest descriptor this process can have */
static int fd_limit(void)
{
    enum { MOST = 1024 * 1024 }; /* (Linux's own most for a process, fs.nr_open) */
    struct rlimit rl;
    if (getrlimit(RLIMIT_NOFILE, &rl) != 0 || rl.rlim_cur == RLIM_INFINITY || rl.rlim_cur > MOST) return MOST;
    return rl.rlim_cur < 256 ? 256 : (int)rl.rlim_cur;
}

pid_t dhg_spawn(const char *helper_bin, const char *mode, const char *state_file)
{
    if (!helper_bin || !mode || !state_file) return -1;
    char *log = NULL;
    StrBuf sb;
    sb_init(&sb);
    if (sb_printf(&sb, "%s.log", state_file) < 0 || !(log = sb_take(&sb))) { sb_free(&sb); return -1; }
    int file = open(log, O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0600);
    free(log);
    if (file < 0) return -1;
    int out = fcntl(file, F_DUPFD_CLOEXEC, 3); /* (above the three it's about to become) */
    int saved = errno;
    close(file);
    if (out < 0) { errno = saved; return -1; }
    int limit = fd_limit();

    pid_t pid = fork();
    saved = errno;
    if (pid == 0) {
        /* Another thread may have held malloc's lock at the fork: only plain system calls here */
        (void)setsid();
        child_signals();
        int nothing = open("/dev/null", O_RDONLY);
        if (nothing >= 0) dup2(nothing, STDIN_FILENO);
        else close(STDIN_FILENO);
        dup2(out, STDOUT_FILENO);
        dup2(out, STDERR_FILENO);
        /* The bus's sockets may lack O_CLOEXEC, and the bus would take the guard for the service while it held one */
        for (int fd = 3; fd < limit; fd++) (void)close(fd);
        execl(helper_bin, helper_bin, "--default-home-guard", mode, state_file, (char *)NULL);
        static const char failed[] = "Home recovery's program can't be run\n";
        (void)!write(STDERR_FILENO, failed, sizeof failed - 1);
        _exit(127);
    }
    close(out);
    errno = saved;
    return pid;
}

static void sb_append_sh_quote(StrBuf *sb, const char *s)
{
    sb_putc(sb, '\'');
    for (; s && *s; s++) {
        if (*s == '\'') sb_puts(sb, "'\\''");
        else sb_putc(sb, *s);
    }
    sb_putc(sb, '\'');
}

/* What luna-send printed, the last of it that's an object: it runs on a terminal of its own, which may put other
 * things around it (its echo of the end of the input, before it on the same line). */
static cJSON *last_object(char *out)
{
    cJSON *last = NULL;
    for (char *line = out, *next; line; line = next) {
        next = strchr(line, '\n');
        if (next) *next++ = '\0';
        size_t len = strlen(line);
        while (len > 0 && isspace((unsigned char)line[len - 1])) line[--len] = '\0';
        const char *json = strchr(line, '{');
        cJSON *o = json ? cJSON_ParseWithOpts(json, NULL, 1) : NULL;
        if (!cJSON_IsObject(o)) { cJSON_Delete(o); continue; }
        cJSON_Delete(last);
        last = o;
    }
    return last;
}

/* On a terminal of its own: without one, some TVs' luna-send ends with no answer printed */
cJSON *dhg_luna_exec(const char *uri, const cJSON *params, char *err, size_t errcap)
{
    const char *bin = env_str("HOMEPLUS_RECOVERY_LUNA", "luna-send");
    char *pjson = params ? cJSON_PrintUnformatted(params) : strdup("{}");
    if (!pjson) {
        snprintf(err, errcap, "out of memory");
        return NULL;
    }
    StrBuf cmd;
    sb_init(&cmd);
    sb_puts(&cmd, "exec ");
    sb_append_sh_quote(&cmd, bin);
    sb_puts(&cmd, " -n 1 -w 4000 ");
    sb_append_sh_quote(&cmd, uri);
    sb_putc(&cmd, ' ');
    sb_append_sh_quote(&cmd, pjson);
    free(pjson);

    char *out = NULL;
    int exit_code = -1;
#ifdef __linux__
    char *argv[] = { "script", "-q", "-c", cmd.data, "/dev/null", NULL };
#else
    char *argv[] = { "script", "-q", "/dev/null", "sh", "-c", cmd.data, NULL };
#endif
    int rc = run_exec_capture("script", argv, 8000, &out, &exit_code);
    sb_free(&cmd);
    if (rc < 0 || exit_code != 0) {
        snprintf(err, errcap, "Home recovery call failed: exit %d", exit_code);
        free(out);
        return NULL;
    }

    cJSON *last = out ? last_object(out) : NULL;
    free(out);
    if (!last) snprintf(err, errcap, "Home recovery returned no JSON");
    return last;
}

/* ------------------------------------------------------------------ the guard itself */

/* Whether s is still the change of Home this guard was started for (first), and under way */
static int still_ours(const cJSON *s, const cJSON *first)
{
    return cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(s, "active")) && dhg_same_transaction(s, first);
}

/* Each request of a restore looks first: while one waited for the bus, another recovery may have finished and Home+
 * been made the default again, which this one must not undo. */
static cJSON *owned_luna(const char *file, const cJSON *first, const char *uri, const cJSON *params,
                         char *err, size_t errcap)
{
    cJSON *s = dhg_load(file, NULL);
    int ours = s && still_ours(s, first);
    cJSON_Delete(s);
    if (!ours) {
        snprintf(err, errcap, "Home recovery no longer owns this transaction");
        return NULL;
    }
    return dhg_luna_exec(uri, params, err, errcap);
}

static cJSON *read_defaults(const char *file, const cJSON *first, char *err, size_t errcap)
{
    cJSON *p = cJSON_CreateObject();
    cJSON_AddStringToObject(p, "category", "general");
    cJSON *keys = cJSON_AddArrayToObject(p, "keys");
    cJSON_AddItemToArray(keys, cJSON_CreateString("defaultApps"));
    cJSON *r = owned_luna(file, first, DHG_SETTINGS "getSystemSettings", p, err, errcap);
    cJSON_Delete(p);
    if (!r) return NULL;
    const cJSON *apps = cJSON_GetObjectItemCaseSensitive(cJSON_GetObjectItemCaseSensitive(r, "settings"), "defaultApps");
    cJSON *copy = NULL;
    if (cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(r, "returnValue")) && dhg_valid_home_obj(apps))
        copy = cJSON_Duplicate(apps, 1);
    else snprintf(err, errcap, "Cannot read the default Home setting");
    cJSON_Delete(r);
    return copy;
}

/* 0 if the TV said yes (r is deleted), else -1 and why in err */
static int accepted(cJSON *r, char *err, size_t errcap)
{
    if (!r) return -1;
    int ok = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(r, "returnValue"));
    if (!ok) {
        const char *text = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(r, "errorText"));
        snprintf(err, errcap, "%s", text && *text ? text : "Home request refused");
    }
    cJSON_Delete(r);
    return ok ? 0 : -1;
}

static int set_default_app(const char *file, const cJSON *first, const char *id, char *err, size_t errcap)
{
    cJSON *p = cJSON_CreateObject();
    cJSON_AddStringToObject(p, "category", "home");
    cJSON_AddStringToObject(p, "appId", id);
    int rc = accepted(owned_luna(file, first, DHG_MANAGER "setDefaultApp", p, err, errcap), err, errcap);
    cJSON_Delete(p);
    return rc;
}

static cJSON *outcome(const char *what)
{
    cJSON *o = cJSON_CreateObject();
    cJSON_AddTrueToObject(o, what);
    return o;
}

/* Gives the TV the Home app it had. A new object: "restored", or "preserved" if the owner has chosen another since;
 * NULL if it couldn't be done, and why in err. */
static cJSON *restore_home(const char *file, const cJSON *first, const cJSON *before, const char *stock_home,
                           char *err, size_t errcap)
{
    const cJSON *was = cJSON_GetObjectItemCaseSensitive(before, "home");
    int explicit_home = cJSON_IsString(was) && dhg_valid_id(was->valuestring);

    cJSON *current = read_defaults(file, first, err, errcap);
    if (!current) return NULL;
    int same = dhg_home_val_eq(current, before);
    const char *home = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(current, "home"));
    int is_ours = home && strcmp(home, DHG_APP_ID) == 0;
    int is_stock = home && strcmp(home, stock_home) == 0;
    cJSON_Delete(current);
    if (same) return outcome("restored");
    if (!is_ours && !(is_stock && !explicit_home)) return outcome("preserved");

    if (explicit_home) {
        if (set_default_app(file, first, was->valuestring, err, errcap) < 0) return NULL;
    } else {
        if (is_ours && set_default_app(file, first, stock_home, err, errcap) < 0) return NULL;
        current = read_defaults(file, first, err, errcap);
        if (!current) return NULL;
        same = dhg_home_val_eq(current, before);
        home = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(current, "home"));
        is_stock = home && strcmp(home, stock_home) == 0;
        if (same || !is_stock) {
            cJSON_Delete(current);
            if (same) return outcome("restored");
            snprintf(err, errcap, "Home changed during recovery");
            return NULL;
        }
        put_back(current, before, "home"); /* (some TVs say null when there's none of the owner's) */
        cJSON *p = cJSON_CreateObject();
        cJSON_AddStringToObject(p, "category", "general");
        cJSON_AddItemToObject(cJSON_AddObjectToObject(p, "settings"), "defaultApps", current);
        int rc = accepted(owned_luna(file, first, DHG_SETTINGS "setSystemSettings", p, err, errcap), err, errcap);
        cJSON_Delete(p);
        if (rc < 0) return NULL;
    }

    current = read_defaults(file, first, err, errcap);
    if (!current) return NULL;
    same = dhg_home_val_eq(current, before);
    cJSON_Delete(current);
    if (same) return outcome("restored");
    snprintf(err, errcap, "Previous Home was not restored");
    return NULL;
}

/* One try at putting everything back. 1 when there's nothing more to do: it's done, or it's no longer this guard's.
 * 0: it has to be tried again. */
static int recover_home(const char *file, const cJSON *first, const char *stock_home)
{
    char err[256]; /* (nobody reads why: it's tried until it works) */
    cJSON *p = cJSON_CreateObject();
    cJSON_AddStringToObject(p, "id", stock_home);
    int rc = accepted(dhg_luna_exec(DHG_MANAGER "getAppInfo", p, err, sizeof err), err, sizeof err);
    cJSON_Delete(p);
    if (rc < 0) return 0;

    cJSON *s = dhg_load(file, NULL);
    if (!s) return 0;
    if (!still_ours(s, first)) { cJSON_Delete(s); return 1; }
    cJSON *result = restore_home(file, first, cJSON_GetObjectItemCaseSensitive(s, "before"),
                                 cJSON_GetObjectItemCaseSensitive(s, "stockHome")->valuestring, err, sizeof err);
    cJSON_Delete(s);
    if (!result) return 0;

    s = dhg_load(file, NULL);
    if (!s || !still_ours(s, first)) {
        cJSON_Delete(result);
        int gone = s != NULL;
        cJSON_Delete(s);
        return gone;
    }
    int done = 0;
    if (dhg_restore_config(s, err, sizeof err) == 0) {
        js_set(s, "active", cJSON_CreateFalse());
        js_set(s, "result", result);
        result = NULL;
        done = dhg_atomic(file, s) == 0;
    }
    cJSON_Delete(result);
    cJSON_Delete(s);
    return done;
}

/* Home+ is installed, whole, and a Home app: not during an update, nor after one to a version that isn't */
static int app_available(const char *app_dir)
{
    int has_home = 0;
    char *info_path = NULL, *bin_path = NULL, *raw = NULL;
    StrBuf sb;
    sb_init(&sb);
    if (sb_printf(&sb, "%s/appinfo.json", app_dir) == 0) info_path = sb_take(&sb);
    if (sb_printf(&sb, "%s/homeplus", app_dir) == 0) bin_path = sb_take(&sb);
    if (info_path && bin_path && access(bin_path, F_OK) == 0) raw = read_file_all(info_path, 0, NULL);
    cJSON *info = raw ? cJSON_ParseWithOpts(raw, NULL, 1) : NULL;
    const char *id = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(info, "id"));
    const cJSON *cats = cJSON_GetObjectItemCaseSensitive(info, "appCategory"), *cat;
    if (id && strcmp(id, DHG_APP_ID) == 0 && cJSON_IsArray(cats)) {
        cJSON_ArrayForEach(cat, cats) {
            if (cJSON_IsString(cat) && strcmp(cat->valuestring, "home") == 0) has_home = 1;
        }
    }
    cJSON_Delete(info);
    free(raw);
    free(bin_path);
    free(info_path);
    sb_free(&sb);
    return has_home;
}

static void pause_ms(int ms)
{
    struct timespec left = { ms / 1000, (ms % 1000) * 1000000L };
    while (nanosleep(&left, &left) < 0 && errno == EINTR) {
    }
}

static int say_unreadable(int why)
{
    fprintf(stderr, "%s\n", why && why != EINVAL ? strerror(why) : "Invalid default Home recovery state");
    return 1;
}

/* Waits (--watch) until Home+ has been gone for 5 s or the time a change of Home had is over, then puts things back;
 * --restore does at once (a start-up of the TV after a change that never finished). */
static int guard_home(const char *file, int watch)
{
    int why = 0;
    cJSON *first = dhg_load(file, &why);
    if (!first) return say_unreadable(why);
    if (!cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(first, "active"))) {
        cJSON_Delete(first);
        return 0;
    }

    if (watch) { /* the service waits for this file, with this process's id in it */
        StrBuf name;
        sb_init(&name);
        cJSON *ready = cJSON_CreateObject();
        cJSON_AddNumberToObject(ready, "pid", (double)getpid());
        const cJSON *transaction = cJSON_GetObjectItemCaseSensitive(first, "transaction");
        if (transaction) cJSON_AddItemToObject(ready, "transaction", cJSON_Duplicate(transaction, 1));
        int rc = sb_printf(&name, "%s.ready", file) < 0 ? -1 : dhg_atomic(name.data, ready);
        if (rc < 0) fprintf(stderr, "Cannot write %s.ready: %s\n", file, strerror(errno));
        cJSON_Delete(ready);
        sb_free(&name);
        if (rc < 0) {
            cJSON_Delete(first);
            return 1;
        }
    }

    int64_t missing_since = 0; /* (monotonic_ms(): the TV's clock may jump at a start-up) */
    int delay_ms = 500, code = 0;
    for (;;) {
        cJSON *s = dhg_load(file, &why);
        if (!s) { code = say_unreadable(why); break; }
        if (!still_ours(s, first)) { cJSON_Delete(s); break; }

        int available = app_available(cJSON_GetObjectItemCaseSensitive(s, "applicationDir")->valuestring);
        if (available) missing_since = 0;
        else if (!missing_since) missing_since = monotonic_ms();
        const cJSON *deadline = cJSON_GetObjectItemCaseSensitive(s, "deadline"); /* null: the change is confirmed */
        int pending = !cJSON_IsNull(deadline);
        int expired = pending && (double)clock_now_ms() >= deadline->valuedouble;
        if (watch && !expired && (available || monotonic_ms() - missing_since < 5000)) {
            cJSON_Delete(s);
            pause_ms(pending ? 250 : 2000);
            continue;
        }

        int over = recover_home(file, first, cJSON_GetObjectItemCaseSensitive(s, "stockHome")->valuestring);
        cJSON_Delete(s);
        if (over) break;
        pause_ms(delay_ms);
        delay_ms = delay_ms * 2 > 5000 ? 5000 : delay_ms * 2;
    }
    cJSON_Delete(first);
    return code;
}

/* boot.sh's: a guard that outlives the script, and the script goes on */
static int start_guard(const char *self, const char *file)
{
    int why = 0;
    cJSON *s = dhg_load(file, &why);
    if (!s) return say_unreadable(why);
    int confirmed = cJSON_IsNull(cJSON_GetObjectItemCaseSensitive(s, "deadline"));
    cJSON_Delete(s);
    pid_t pid = dhg_spawn(self, confirmed ? "--watch" : "--restore", file);
    if (pid < 0) {
        fprintf(stderr, "Cannot start Home recovery: %s\n", strerror(errno));
        return 1;
    }
    printf("{\"pid\":%ld}\n", (long)pid);
    return 0;
}

int default_home_guard_main(int argc, char **argv)
{
    const char *mode = argc > 2 ? argv[2] : "", *file = argc > 3 ? argv[3] : "";
    if (*file && strcmp(mode, "--start") == 0) return start_guard(argv[0], file);
    if (*file && strcmp(mode, "--watch") == 0) return guard_home(file, 1);
    if (*file && strcmp(mode, "--restore") == 0) return guard_home(file, 0);
    fprintf(stderr, "usage: --default-home-guard --start|--watch|--restore state.json\n");
    return 1;
}

/* Home+ native service: independent Default Home recovery guard. See default_home_guard.h. */
#include "default_home_guard.h"
#include "util.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <unistd.h>

#ifdef __APPLE__
#include <mach-o/dyld.h>
#endif

#define DHG_MANAGER  "luna://com.webos.applicationManager/"
#define DHG_SETTINGS "luna://com.webos.settingsservice/"

int dhg_valid_id(const char *s)
{
    if (!s || !*s) return 0;
    for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
        if (!isalnum(*p) && *p != '.' && *p != '_' && *p != '-') return 0;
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

int dhg_home_val_eq(const cJSON *a, const cJSON *b)
{
    const cJSON *ha = a ? cJSON_GetObjectItemCaseSensitive(a, "home") : NULL;
    const cJSON *hb = b ? cJSON_GetObjectItemCaseSensitive(b, "home") : NULL;
    if (!ha && !hb) return 1;
    if (!ha || !hb) return 0;
    if (cJSON_IsNull(ha) && cJSON_IsNull(hb)) return 1;
    if (cJSON_IsString(ha) && cJSON_IsString(hb)) return strcmp(ha->valuestring, hb->valuestring) == 0;
    return 0;
}

void dhg_sync_dir(const char *dir)
{
#ifdef __linux__
    if (!dir || !*dir) return;
    int fd = open(dir, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (fd >= 0) {
        (void)fsync(fd);
        close(fd);
    }
#else
    (void)dir;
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
    char *raw = read_file_all(file, 256 * 1024, NULL);
    if (!raw) {
        if (out_errno) *out_errno = errno ? errno : ENOENT;
        return NULL;
    }
    cJSON *s = cJSON_Parse(raw);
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

int dhg_copy_self_durable(const char *dst_path)
{
    if (!dst_path || !*dst_path) return -1;
    char self[1024] = "";
#ifdef __APPLE__
    uint32_t sz = (uint32_t)sizeof self;
    if (_NSGetExecutablePath(self, &sz) != 0) return -1;
#else
    ssize_t n = readlink("/proc/self/exe", self, sizeof self - 1);
    if (n <= 0) return -1;
    self[n] = '\0';
#endif
    size_t len = 0;
    char *bin = read_file_all(self, 32 * 1024 * 1024, &len);
    if (!bin || len == 0) {
        free(bin);
        return -1;
    }
    int rc = write_file_durable(dst_path, bin, len, 0755);
    free(bin);
    return rc;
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
    char *raw = read_file_all(cfg_path, 4 * 1024 * 1024, NULL);
    if (!raw) {
        if (errno == ENOENT) return 0;
        snprintf(err, errcap, "Cannot read Home+ config: %s", strerror(errno));
        return -1;
    }
    cJSON *cfg = cJSON_Parse(raw);
    free(raw);
    if (!cJSON_IsObject(cfg)) {
        cJSON_Delete(cfg);
        snprintf(err, errcap, "Invalid Home+ config");
        return -1;
    }

    const cJSON *dhe = cJSON_GetObjectItemCaseSensitive(cfg, "defaultHomeEnabled");
    int owned = cJSON_IsTrue(dhe) || (deadline && !cJSON_IsNull(deadline));

    const cJSON *prev_dhe = cJSON_GetObjectItemCaseSensitive(prev, "defaultHomeEnabled");
    cJSON_DeleteItemFromObjectCaseSensitive(cfg, "defaultHomeEnabled");
    if (prev_dhe) cJSON_AddItemToObject(cfg, "defaultHomeEnabled", cJSON_Duplicate(prev_dhe, 1));

    const cJSON *hm = cJSON_GetObjectItemCaseSensitive(cfg, "homeMode");
    const cJSON *ho = cJSON_GetObjectItemCaseSensitive(cfg, "homeOverride");
    int hm_watch = cJSON_IsString(hm) && strcmp(hm->valuestring, "watch") == 0;
    if (owned && (hm_watch || cJSON_IsFalse(ho))) {
        static const char *const KEYS[2] = { "homeMode", "homeOverride" };
        for (int i = 0; i < 2; i++) {
            const cJSON *pv = cJSON_GetObjectItemCaseSensitive(prev, KEYS[i]);
            cJSON_DeleteItemFromObjectCaseSensitive(cfg, KEYS[i]);
            if (pv) cJSON_AddItemToObject(cfg, KEYS[i], cJSON_Duplicate(pv, 1));
        }
    }

    int rc = dhg_atomic(cfg_path, cfg);
    cJSON_Delete(cfg);
    if (rc < 0) snprintf(err, errcap, "Cannot write Home+ config: %s", strerror(errno));
    return rc;
}

static int max_fd_limit(void)
{
    struct rlimit rl;
    long maxfd = 1024;
    if (getrlimit(RLIMIT_NOFILE, &rl) == 0 && rl.rlim_cur != RLIM_INFINITY && rl.rlim_cur > 0) {
        maxfd = (long)rl.rlim_cur;
    } else {
        long sc = sysconf(_SC_OPEN_MAX);
        if (sc > 0) maxfd = sc;
    }
    if (maxfd < 256) maxfd = 256;
    if (maxfd > 65536) maxfd = 65536;
    return (int)maxfd;
}

static void close_fds_above_stdio(int maxfd)
{
    /* Async-signal-safe FD closure in child after fork() — no malloc/opendir. */
    for (int fd = 3; fd < maxfd; fd++) (void)close(fd);
}

pid_t dhg_spawn(const char *helper_bin, const char *mode, const char *state_file)
{
    if (!helper_bin || !mode || !state_file) return -1;
    char logf[1200];
    snprintf(logf, sizeof logf, "%s.log", state_file);
    int out = open(logf, O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0600);
    if (out < 0) return -1;
    int maxfd = max_fd_limit();

    pid_t pid = fork();
    if (pid < 0) {
        close(out);
        return -1;
    }
    if (pid == 0) {
        (void)setsid();
        int nullfd = open("/dev/null", O_RDONLY);
        if (nullfd >= 0) {
            dup2(nullfd, STDIN_FILENO);
            if (nullfd > 2) close(nullfd);
        }
        dup2(out, STDOUT_FILENO);
        dup2(out, STDERR_FILENO);
        if (out > 2) close(out);
        close_fds_above_stdio(maxfd);
        execl(helper_bin, helper_bin, "--default-home-guard", mode, state_file, (char *)NULL);
        _exit(127);
    }
    close(out);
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

    cJSON *last = NULL;
    if (out) {
        char *p = out;
        while (*p) {
            char *nl = strchr(p, '\n');
            if (nl) *nl = '\0';
            while (*p && isspace((unsigned char)*p)) p++;
            size_t l = strlen(p);
            while (l > 0 && isspace((unsigned char)p[l - 1])) p[--l] = '\0';
            char *brace = (*p == '{') ? p : strchr(p, '{');
            if (brace) {
                cJSON *parsed = cJSON_Parse(brace);
                if (cJSON_IsObject(parsed)) {
                    cJSON_Delete(last);
                    last = parsed;
                } else {
                    cJSON_Delete(parsed);
                }
            }
            if (!nl) break;
            p = nl + 1;
        }
        free(out);
    }
    if (!last) snprintf(err, errcap, "Home recovery returned no JSON");
    return last;
}

/* ------------------------------------------------------------------ Guard daemon logic */

static cJSON *owned_luna(const char *file, const char *tx,
                         const char *uri, const cJSON *params,
                         char *err, size_t errcap)
{
    cJSON *cur = dhg_load(file, NULL);
    if (!cur) {
        snprintf(err, errcap, "Home recovery state disappeared");
        return NULL;
    }
    const char *cur_tx = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(cur, "transaction"));
    int active = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(cur, "active"));
    int owned = active && cur_tx && tx && strcmp(cur_tx, tx) == 0;
    cJSON_Delete(cur);
    if (!owned) {
        snprintf(err, errcap, "Home recovery no longer owns this transaction");
        return NULL;
    }
    return dhg_luna_exec(uri, params, err, errcap);
}

static cJSON *read_defaults_sync(const char *file, const char *tx, char *err, size_t errcap)
{
    cJSON *p = cJSON_CreateObject();
    cJSON_AddStringToObject(p, "category", "general");
    cJSON *keys = cJSON_AddArrayToObject(p, "keys");
    cJSON_AddItemToArray(keys, cJSON_CreateString("defaultApps"));
    cJSON *r = owned_luna(file, tx, DHG_SETTINGS "getSystemSettings", p, err, errcap);
    cJSON_Delete(p);
    if (!r) return NULL;
    const cJSON *rv = cJSON_GetObjectItemCaseSensitive(r, "returnValue");
    const cJSON *settings = cJSON_GetObjectItemCaseSensitive(r, "settings");
    const cJSON *apps = settings ? cJSON_GetObjectItemCaseSensitive(settings, "defaultApps") : NULL;
    if (!cJSON_IsTrue(rv) || !dhg_valid_home_obj(apps)) {
        cJSON_Delete(r);
        snprintf(err, errcap, "Cannot read the default Home setting");
        return NULL;
    }
    cJSON *copy = cJSON_Duplicate(apps, 1);
    cJSON_Delete(r);
    return copy;
}

static int accepted_sync(const char *file, const char *tx, const char *uri,
                         const cJSON *params, char *err, size_t errcap)
{
    cJSON *r = tx ? owned_luna(file, tx, uri, params, err, errcap)
                  : dhg_luna_exec(uri, params, err, errcap);
    if (!r) return -1;
    int ok = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(r, "returnValue"));
    if (!ok) {
        const char *et = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(r, "errorText"));
        snprintf(err, errcap, "%s", (et && *et) ? et : "Home request refused");
    }
    cJSON_Delete(r);
    return ok ? 0 : -1;
}

static cJSON *restore_sync(const char *file, const char *tx,
                           const cJSON *before, const char *stock_home,
                           char *err, size_t errcap)
{
    if (!dhg_valid_id(stock_home)) {
        snprintf(err, errcap, "Invalid original Home app");
        return NULL;
    }
    const cJSON *bh = cJSON_GetObjectItemCaseSensitive(before, "home");
    int explicit_home = cJSON_IsString(bh) && dhg_valid_id(bh->valuestring);

    cJSON *current = read_defaults_sync(file, tx, err, errcap);
    if (!current) return NULL;

    if (dhg_home_val_eq(current, before)) {
        cJSON_Delete(current);
        cJSON *res = cJSON_CreateObject();
        cJSON_AddTrueToObject(res, "restored");
        return res;
    }
    const char *cur_home = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(current, "home"));
    int cur_is_app = cur_home && strcmp(cur_home, DHG_APP_ID) == 0;
    int cur_is_stock = cur_home && strcmp(cur_home, stock_home) == 0;
    if (!cur_is_app && !(cur_is_stock && !explicit_home)) {
        cJSON_Delete(current);
        cJSON *res = cJSON_CreateObject();
        cJSON_AddTrueToObject(res, "preserved");
        return res;
    }

    if (explicit_home) {
        cJSON *p = cJSON_CreateObject();
        cJSON_AddStringToObject(p, "category", "home");
        cJSON_AddStringToObject(p, "appId", bh->valuestring);
        int rc = accepted_sync(file, tx, DHG_MANAGER "setDefaultApp", p, err, errcap);
        cJSON_Delete(p);
        cJSON_Delete(current);
        if (rc < 0) return NULL;
    } else {
        if (cur_is_app) {
            cJSON *p = cJSON_CreateObject();
            cJSON_AddStringToObject(p, "category", "home");
            cJSON_AddStringToObject(p, "appId", stock_home);
            int rc = accepted_sync(file, tx, DHG_MANAGER "setDefaultApp", p, err, errcap);
            cJSON_Delete(p);
            if (rc < 0) { cJSON_Delete(current); return NULL; }
        }
        cJSON_Delete(current);
        current = read_defaults_sync(file, tx, err, errcap);
        if (!current) return NULL;
        if (dhg_home_val_eq(current, before)) {
            cJSON_Delete(current);
            cJSON *res = cJSON_CreateObject();
            cJSON_AddTrueToObject(res, "restored");
            return res;
        }
        cur_home = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(current, "home"));
        if (!cur_home || strcmp(cur_home, stock_home) != 0) {
            cJSON_Delete(current);
            snprintf(err, errcap, "Home changed during recovery");
            return NULL;
        }
        cJSON_DeleteItemFromObjectCaseSensitive(current, "home");
        if (bh) cJSON_AddItemToObject(current, "home", cJSON_Duplicate(bh, 1));
        cJSON *p = cJSON_CreateObject();
        cJSON_AddStringToObject(p, "category", "general");
        cJSON *settings = cJSON_AddObjectToObject(p, "settings");
        cJSON_AddItemToObject(settings, "defaultApps", current); /* ownership transferred */
        int rc = accepted_sync(file, tx, DHG_SETTINGS "setSystemSettings", p, err, errcap);
        cJSON_Delete(p);
        if (rc < 0) return NULL;
    }

    cJSON *verify = read_defaults_sync(file, tx, err, errcap);
    if (!verify) return NULL;
    int match = dhg_home_val_eq(verify, before);
    cJSON_Delete(verify);
    if (!match) {
        snprintf(err, errcap, "Previous Home was not restored");
        return NULL;
    }
    cJSON *res = cJSON_CreateObject();
    cJSON_AddTrueToObject(res, "restored");
    return res;
}

static int app_available(const char *app_dir)
{
    char info_path[1100], bin_path[1100];
    snprintf(info_path, sizeof info_path, "%s/appinfo.json", app_dir);
    snprintf(bin_path, sizeof bin_path, "%s/homeplus", app_dir);
    if (access(bin_path, F_OK) != 0) return 0;
    char *raw = read_file_all(info_path, 256 * 1024, NULL);
    if (!raw) return 0;
    cJSON *info = cJSON_Parse(raw);
    free(raw);
    if (!cJSON_IsObject(info)) { cJSON_Delete(info); return 0; }
    const char *id = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(info, "id"));
    const cJSON *cats = cJSON_GetObjectItemCaseSensitive(info, "appCategory");
    int has_home = 0;
    if (id && strcmp(id, DHG_APP_ID) == 0 && cJSON_IsArray(cats)) {
        int n = cJSON_GetArraySize(cats);
        for (int i = 0; i < n; i++) {
            const char *c = cJSON_GetStringValue(cJSON_GetArrayItem(cats, i));
            if (c && strcmp(c, "home") == 0) { has_home = 1; break; }
        }
    }
    cJSON_Delete(info);
    return has_home;
}

int default_home_guard_main(int argc, char **argv)
{
    /* argv[0] = binary, argv[1] = "--default-home-guard", argv[2] = mode, argv[3] = state.json */
    if (argc < 4) {
        fprintf(stderr, "usage: %s --default-home-guard --start|--watch|--restore state.json\n", argv[0]);
        return 1;
    }
    const char *mode = argv[2];
    const char *file = argv[3];

    if (strcmp(mode, "--start") == 0) {
        cJSON *s = dhg_load(file, NULL);
        if (!s) {
            fprintf(stderr, "Invalid default Home recovery state\n");
            return 1;
        }
        const cJSON *dl = cJSON_GetObjectItemCaseSensitive(s, "deadline");
        const char *next_mode = cJSON_IsNull(dl) ? "--watch" : "--restore";
        cJSON_Delete(s);
        pid_t pid = dhg_spawn(argv[0], next_mode, file);
        if (pid < 0) {
            fprintf(stderr, "Failed to spawn guard\n");
            return 1;
        }
        printf("{\"pid\":%ld}\n", (long)pid);
        return 0;
    }

    if (strcmp(mode, "--watch") != 0 && strcmp(mode, "--restore") != 0) {
        fprintf(stderr, "usage: %s --default-home-guard --start|--watch|--restore state.json\n", argv[0]);
        return 1;
    }

    cJSON *s = dhg_load(file, NULL);
    if (!s) {
        fprintf(stderr, "Invalid default Home recovery state\n");
        return 1;
    }
    if (!cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(s, "active"))) {
        cJSON_Delete(s);
        return 0;
    }
    const char *tx_val = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(s, "transaction"));
    char tx[128];
    snprintf(tx, sizeof tx, "%s", tx_val ? tx_val : "");
    cJSON_Delete(s);

    if (strcmp(mode, "--watch") == 0) {
        char ready_path[1200];
        snprintf(ready_path, sizeof ready_path, "%s.ready", file);
        cJSON *ready = cJSON_CreateObject();
        cJSON_AddNumberToObject(ready, "pid", (double)getpid());
        cJSON_AddStringToObject(ready, "transaction", tx);
        (void)dhg_atomic(ready_path, ready);
        cJSON_Delete(ready);
    }

    int64_t missing_at = 0;
    int delay_ms = 500;

    for (;;) {
        s = dhg_load(file, NULL);
        if (!s) return 1;
        int active = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(s, "active"));
        const char *cur_tx = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(s, "transaction"));
        if (!active || !cur_tx || strcmp(cur_tx, tx) != 0) {
            cJSON_Delete(s);
            return 0;
        }
        const char *app_dir = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(s, "applicationDir"));
        const cJSON *dl = cJSON_GetObjectItemCaseSensitive(s, "deadline");
        int has_dl = cJSON_IsNumber(dl);
        int64_t now = clock_now_ms();

        int avail = app_available(app_dir);
        if (avail) missing_at = 0;
        else if (!missing_at) missing_at = now;

        int expired = has_dl && now >= (int64_t)dl->valuedouble;
        if (strcmp(mode, "--watch") == 0 && !expired && (avail || now - missing_at < 5000)) {
            int wait_ms = has_dl ? 250 : 2000;
            cJSON_Delete(s);
            usleep((useconds_t)wait_ms * 1000);
            continue;
        }

        char stock_home[160];
        snprintf(stock_home, sizeof stock_home, "%s",
                 cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(s, "stockHome")));
        cJSON *before = cJSON_Duplicate(cJSON_GetObjectItemCaseSensitive(s, "before"), 1);
        cJSON_Delete(s);

        char err[256] = "";
        cJSON *gi = cJSON_CreateObject();
        cJSON_AddStringToObject(gi, "id", stock_home);
        int rc = accepted_sync(file, NULL, DHG_MANAGER "getAppInfo", gi, err, sizeof err);
        cJSON_Delete(gi);

        if (rc == 0) {
            s = dhg_load(file, NULL);
            if (!s || !cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(s, "active")) ||
                strcmp(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(s, "transaction")), tx) != 0) {
                cJSON_Delete(s);
                cJSON_Delete(before);
                return 0;
            }
            cJSON_Delete(s);

            cJSON *result = restore_sync(file, tx, before, stock_home, err, sizeof err);
            if (result) {
                s = dhg_load(file, NULL);
                if (!s || !cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(s, "active")) ||
                    strcmp(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(s, "transaction")), tx) != 0) {
                    cJSON_Delete(s);
                    cJSON_Delete(result);
                    cJSON_Delete(before);
                    return 0;
                }
                if (dhg_restore_config(s, err, sizeof err) == 0) {
                    cJSON_ReplaceItemInObjectCaseSensitive(s, "active", cJSON_CreateFalse());
                    cJSON_DeleteItemFromObjectCaseSensitive(s, "result");
                    cJSON_AddItemToObject(s, "result", result);
                    (void)dhg_atomic(file, s);
                    cJSON_Delete(s);
                    cJSON_Delete(before);
                    return 0;
                }
                cJSON_Delete(s);
                cJSON_Delete(result);
            }
        }
        cJSON_Delete(before);
        usleep((useconds_t)delay_ms * 1000);
        delay_ms = delay_ms * 2;
        if (delay_ms > 5000) delay_ms = 5000;
    }
}

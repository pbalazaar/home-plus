/* Home+ native service: opt-in System Default Home. See default_home.h. */
#include "default_home.h"
#include "default_home_guard.h"
#include "luna_bus.h"
#include "util.h"

#include <ctype.h>
#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define DH_MANAGER  "luna://com.webos.applicationManager/"
#define DH_SETTINGS "luna://com.webos.settingsservice/"
#define DH_PROFILE  "luna://com.webos.service.systemprofile/getProfiles"
#define DH_TVPOWER  "luna://com.webos.service.tvpower/power/"

typedef struct RecoverWaiter {
    DefaultHomeCb cb;
    void *ctx;
    struct RecoverWaiter *next;
} RecoverWaiter;

struct DefaultHome {
    Loop *loop;
    char app_dir[1024];
    char init_dir[1024];
    char state_dir[1024];
    char runtime_dir[1024];
    char state_file[1080];
    char helper_bin[1080];
    char boot_sh[1080];
    char init_hook[1080];
    int timeout_ms;
    int startup_timeout_ms;

    void (*power_fn)(int *on, int *generation, void *ctx);
    DefaultHomeHookFn suspend_fn;
    DefaultHomeHookFn resume_fn;
    DefaultHomeHookFn start_guard_fn;
    cJSON *(*read_config_fn)(void *ctx);
    int (*write_config_fn)(const cJSON *cfg, void *ctx);
    const char *(*config_path_fn)(void *ctx);
    int (*is_root_fn)(void *ctx);
    void *ctx;

    int busy;
    int cap_valid;
    int cap_available;
    char cap_reason[256];
    int64_t cap_checked_at;

    int recovering;
    RecoverWaiter *rec_waiters;
};

/* ------------------------------------------------------------------ Config / env helpers */

static cJSON *dh_read_cfg(const DefaultHome *dh)
{
    return dh->read_config_fn ? dh->read_config_fn(dh->ctx) : config_read();
}

static int dh_write_cfg(const DefaultHome *dh, const cJSON *cfg)
{
    return dh->write_config_fn ? dh->write_config_fn(cfg, dh->ctx) : config_write(cfg);
}

static const char *dh_cfg_path(const DefaultHome *dh)
{
    return dh->config_path_fn ? dh->config_path_fn(dh->ctx) : config_file_path();
}

static int dh_is_root(const DefaultHome *dh)
{
    return dh->is_root_fn ? dh->is_root_fn(dh->ctx) : is_root();
}

static int cfg_bool_true(const cJSON *cfg, const char *key)
{
    return cfg && cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(cfg, key));
}

static void dh_power(const DefaultHome *dh, int *on, int *gen)
{
    *on = 1;
    *gen = 0;
    if (dh->power_fn) dh->power_fn(on, gen, dh->ctx);
}

static const char *extract_fg_app(const cJSON *r)
{
    if (!cJSON_IsObject(r)) return NULL;
    const char *id = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(r, "appId"));
    if (id && *id) return id;
    const cJSON *arr = cJSON_GetObjectItemCaseSensitive(r, "foregroundAppInfo");
    if (cJSON_IsArray(arr) && cJSON_GetArraySize(arr) > 0) {
        const cJSON *first = cJSON_GetArrayItem(arr, 0);
        id = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(first, "appId"));
        if (id && *id) return id;
    }
    return NULL;
}

static int is_idle_startup_app(const char *id)
{
    if (!id || !*id) return 0;
    if (!strcmp(id, "com.webos.app.home") || !strcmp(id, "com.webos.app.livetv")) return 1;
    if (strncmp(id, "com.webos.app.hdmi", 18) == 0 && isdigit((unsigned char)id[18])) {
        const char *p = id + 18;
        while (*p && isdigit((unsigned char)*p)) p++;
        return *p == '\0';
    }
    return 0;
}

static void sb_append_sh_q(StrBuf *sb, const char *s)
{
    sb_putc(sb, '\'');
    for (; s && *s; s++) {
        if (*s == '\'') sb_puts(sb, "'\\''");
        else sb_putc(sb, *s);
    }
    sb_putc(sb, '\'');
}

/* ------------------------------------------------------------------ inspect() (2s timeout) */

typedef void (*InspectCb)(const cJSON *reply, void *ctx);

typedef struct {
    DefaultHome *dh;
    LunaCallId cid;
    LoopTimerId timer;
    int settled;
    int *done_flag;
    InspectCb cb;
    void *ctx;
} InspectOp;

static void on_inspect_timeout(Loop *loop, void *arg)
{
    (void)loop;
    InspectOp *op = arg;
    if (op->settled) return;
    op->settled = 1;
    op->timer = 0;
    if (op->cid) luna_cancel(op->cid);
    cJSON *r = cJSON_CreateObject();
    cJSON_AddFalseToObject(r, "returnValue");
    cJSON_AddStringToObject(r, "errorText", tn("The TV did not answer its Home compatibility check"));
    InspectCb cb = op->cb;
    void *ctx = op->ctx;
    free(op);
    if (cb) cb(r, ctx);
    cJSON_Delete(r);
}

static void on_inspect_reply(const cJSON *payload, void *arg)
{
    InspectOp *op = arg;
    if (op->settled) return;
    op->settled = 1;
    if (op->done_flag) *op->done_flag = 1;
    if (op->timer) loop_timer_cancel(op->dh->loop, op->timer);
    InspectCb cb = op->cb;
    void *ctx = op->ctx;
    free(op);
    if (cb) cb(payload, ctx);
}

static void dh_inspect(DefaultHome *dh, const char *uri, const cJSON *params, InspectCb cb, void *ctx)
{
    InspectOp *op = calloc(1, sizeof *op);
    if (!op) { cb(NULL, ctx); return; }
    op->dh = dh;
    op->cb = cb;
    op->ctx = ctx;
    int done = 0;
    op->done_flag = &done;
    op->timer = loop_timer_add(dh->loop, 2000, 0, on_inspect_timeout, op);
    LunaCallId cid = luna_call_obj(uri, params, 2000, on_inspect_reply, op);
    if (done) return;
    op->done_flag = NULL;
    op->cid = cid;
    if (op->cid == 0) {
        if (op->timer) loop_timer_cancel(dh->loop, op->timer);
        free(op);
        cJSON *r = cJSON_CreateObject();
        cJSON_AddFalseToObject(r, "returnValue");
        cJSON_AddStringToObject(r, "errorText", tn("The TV did not answer its Home compatibility check"));
        cb(r, ctx);
        cJSON_Delete(r);
    }
}

static int reply_accepted(const cJSON *r, char *err, size_t errcap)
{
    if (r && cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(r, "returnValue"))) return 1;
    const char *et = r ? cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(r, "errorText")) : NULL;
    snprintf(err, errcap, "%s", (et && *et) ? et : "Home request refused");
    return 0;
}

static cJSON *extract_defaults(const cJSON *r, char *err, size_t errcap)
{
    if (!r || !cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(r, "returnValue"))) {
        snprintf(err, errcap, "Cannot read the default Home setting");
        return NULL;
    }
    const cJSON *s = cJSON_GetObjectItemCaseSensitive(r, "settings");
    const cJSON *apps = s ? cJSON_GetObjectItemCaseSensitive(s, "defaultApps") : NULL;
    if (!dhg_valid_home_obj(apps)) {
        snprintf(err, errcap, "Cannot read the default Home setting");
        return NULL;
    }
    return cJSON_Duplicate(apps, 1);
}

static cJSON *make_get_defaults_params(void)
{
    cJSON *p = cJSON_CreateObject();
    cJSON_AddStringToObject(p, "category", "general");
    cJSON *k = cJSON_AddArrayToObject(p, "keys");
    cJSON_AddItemToArray(k, cJSON_CreateString("defaultApps"));
    return p;
}

/* ------------------------------------------------------------------ PreflightOp */

typedef void (*PreflightCb)(int ok, cJSON *before, const char *stock_home, const char *err, void *ctx);

typedef struct {
    DefaultHome *dh;
    int step;
    char stock_home[160];
    PreflightCb cb;
    void *ctx;
} PreflightOp;

static void pf_fail(PreflightOp *op, const char *err)
{
    PreflightCb cb = op->cb;
    void *ctx = op->ctx;
    free(op);
    if (cb) cb(0, NULL, NULL, err, ctx);
}

static void pf_on_reply(const cJSON *r, void *arg)
{
    PreflightOp *op = arg;
    char err[256] = "";

    if (op->step == 0) {
        if (!reply_accepted(r, err, sizeof err)) { pf_fail(op, err); return; }
        const cJSON *profs = cJSON_GetObjectItemCaseSensitive(r, "profiles");
        const cJSON *sup = profs ? cJSON_GetObjectItemCaseSensitive(profs, "defaultApps") : NULL;
        const cJSON *cats = sup ? cJSON_GetObjectItemCaseSensitive(sup, "categories") : NULL;
        const cJSON *sh = cats ? cJSON_GetObjectItemCaseSensitive(cats, "home") : NULL;
        if (!sup || !cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(sup, "support")) || !sh || cJSON_IsNull(sh)) {
            pf_fail(op, tn("This TV has not reported support for a default Home app"));
            return;
        }
        if (!cJSON_IsString(sh) || !dhg_valid_id(sh->valuestring) || strcmp(sh->valuestring, DHG_APP_ID) == 0) {
            pf_fail(op, tn("The TV did not report a recoverable LG Home app"));
            return;
        }
        snprintf(op->stock_home, sizeof op->stock_home, "%s", sh->valuestring);
        op->step = 1;
        cJSON *p = cJSON_CreateObject();
        cJSON_AddStringToObject(p, "id", DHG_APP_ID);
        dh_inspect(op->dh, DH_MANAGER "getAppInfo", p, pf_on_reply, op);
        cJSON_Delete(p);
        return;
    }

    if (op->step == 1) {
        if (!reply_accepted(r, err, sizeof err)) { pf_fail(op, err); return; }
        const cJSON *info = cJSON_GetObjectItemCaseSensitive(r, "appInfo");
        const cJSON *cats = info ? cJSON_GetObjectItemCaseSensitive(info, "appCategory") : NULL;
        int has_home = 0;
        if (cJSON_IsArray(cats)) {
            int n = cJSON_GetArraySize(cats);
            for (int i = 0; i < n; i++) {
                const char *c = cJSON_GetStringValue(cJSON_GetArrayItem(cats, i));
                if (c && strcmp(c, "home") == 0) { has_home = 1; break; }
            }
        }
        if (!has_home) { pf_fail(op, tn("Home+ is not registered as a Home app")); return; }
        op->step = 2;
        cJSON *p = cJSON_CreateObject();
        cJSON_AddStringToObject(p, "id", op->stock_home);
        dh_inspect(op->dh, DH_MANAGER "getAppInfo", p, pf_on_reply, op);
        cJSON_Delete(p);
        return;
    }

    if (op->step == 2) {
        if (!reply_accepted(r, err, sizeof err)) { pf_fail(op, err); return; }
        const cJSON *info = cJSON_GetObjectItemCaseSensitive(r, "appInfo");
        const char *id = info ? cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(info, "id")) : NULL;
        if (!id || strcmp(id, op->stock_home) != 0) {
            pf_fail(op, tn("LG Home is not available for recovery"));
            return;
        }
        op->step = 3;
        cJSON *p = make_get_defaults_params();
        dh_inspect(op->dh, DH_SETTINGS "getSystemSettings", p, pf_on_reply, op);
        cJSON_Delete(p);
        return;
    }

    /* step 3: readDefaults */
    cJSON *before = extract_defaults(r, err, sizeof err);
    if (!before) { pf_fail(op, err); return; }
    const char *bh = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(before, "home"));
    cJSON *cfg = dh_read_cfg(op->dh);
    int enabled = cfg_bool_true(cfg, "defaultHomeEnabled");
    cJSON_Delete(cfg);
    if (bh && strcmp(bh, DHG_APP_ID) == 0 && !enabled) {
        cJSON_Delete(before);
        pf_fail(op, tn("Home+ is already default without a recovery snapshot"));
        return;
    }
    PreflightCb cb = op->cb;
    void *ctx = op->ctx;
    char sh[160];
    snprintf(sh, sizeof sh, "%s", op->stock_home);
    free(op);
    if (cb) cb(1, before, sh, NULL, ctx);
    else cJSON_Delete(before);
}

static void dh_preflight(DefaultHome *dh, PreflightCb cb, void *ctx)
{
    if (!dh_is_root(dh)) {
        cb(0, NULL, NULL, tn("Homebrew Channel root access is needed"), ctx);
        return;
    }
    PreflightOp *op = calloc(1, sizeof *op);
    if (!op) { cb(0, NULL, NULL, "out of memory", ctx); return; }
    op->dh = dh;
    op->cb = cb;
    op->ctx = ctx;

    cJSON *p = cJSON_CreateObject();
    cJSON *names = cJSON_AddArrayToObject(p, "names");
    cJSON_AddItemToArray(names, cJSON_CreateString("defaultApps"));
    cJSON_AddFalseToObject(p, "subscribe");
    dh_inspect(dh, DH_PROFILE, p, pf_on_reply, op);
    cJSON_Delete(p);
}

/* ------------------------------------------------------------------ Stage / Hook / StartGuard */

static void unlink_hook(const DefaultHome *dh)
{
    char target[1080];
    ssize_t n = readlink(dh->init_hook, target, sizeof target - 1);
    if (n > 0) {
        target[n] = '\0';
        if (strcmp(target, dh->boot_sh) == 0) (void)unlink(dh->init_hook);
    }
}

static int dh_stage(const DefaultHome *dh, const cJSON *s, char *err, size_t errcap)
{
    if (mkdir_p(dh->state_dir, 0700) < 0 || chmod(dh->state_dir, 0700) < 0 || mkdir_p(dh->init_dir, 0755) < 0) {
        snprintf(err, errcap, "Cannot prepare Home recovery folder: %s", strerror(errno));
        return -1;
    }
    int linked = 0;
    char target[1080];
    ssize_t n = readlink(dh->init_hook, target, sizeof target - 1);
    if (n >= 0) {
        target[n] = '\0';
        if (strcmp(target, dh->boot_sh) != 0) {
            snprintf(err, errcap, "%s", tn("Home recovery startup path is already in use"));
            return -1;
        }
        linked = 1;
    } else if (errno != ENOENT) {
        snprintf(err, errcap, "%s", tn("Home recovery startup path is already in use"));
        return -1;
    }

    if (dhg_copy_self_durable(dh->helper_bin) < 0) {
        snprintf(err, errcap, "Cannot stage independent Home recovery binary");
        return -1;
    }
    if (dhg_atomic(dh->state_file, s) < 0) {
        snprintf(err, errcap, "Cannot write Home recovery state");
        return -1;
    }
    StrBuf boot;
    sb_init(&boot);
    sb_puts(&boot, "#!/bin/sh\n");
    sb_append_sh_q(&boot, dh->helper_bin);
    sb_puts(&boot, " --default-home-guard --start ");
    sb_append_sh_q(&boot, dh->state_file);
    sb_putc(&boot, '\n');
    int brc = write_file_durable(dh->boot_sh, boot.data, boot.len, 0700);
    sb_free(&boot);
    if (brc < 0) {
        snprintf(err, errcap, "Cannot write Home recovery boot script");
        return -1;
    }
    if (!linked && symlink(dh->boot_sh, dh->init_hook) < 0) {
        snprintf(err, errcap, "Cannot link Home recovery boot script");
        return -1;
    }
    dhg_sync_dir(dh->init_dir);
    return 0;
}

typedef struct {
    DefaultHome *dh;
    char tx[128];
    pid_t child_pid;
    int64_t deadline;
    DefaultHomeHookDone done;
    void *dctx;
} GuardWaitOp;

static void on_guard_poll(Loop *loop, void *arg)
{
    GuardWaitOp *op = arg;
    char ready_file[1120];
    snprintf(ready_file, sizeof ready_file, "%s.ready", op->dh->state_file);
    char *raw = read_file_all(ready_file, 4096, NULL);
    if (raw) {
        cJSON *j = cJSON_Parse(raw);
        free(raw);
        if (cJSON_IsObject(j)) {
            pid_t rpid = (pid_t)cJSON_GetNumberValue(cJSON_GetObjectItemCaseSensitive(j, "pid"));
            const char *rtx = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(j, "transaction"));
            if (rpid == op->child_pid && rtx && strcmp(rtx, op->tx) == 0 && kill(op->child_pid, 0) == 0) {
                cJSON_Delete(j);
                DefaultHomeHookDone done = op->done;
                void *dctx = op->dctx;
                free(op);
                done(1, NULL, dctx);
                return;
            }
        }
        cJSON_Delete(j);
    }
    if (monotonic_ms() < op->deadline) {
        loop_timer_add(loop, 50, 0, on_guard_poll, op);
        return;
    }
    DefaultHomeHookDone done = op->done;
    void *dctx = op->dctx;
    free(op);
    done(0, tn("Independent Home recovery did not start"), dctx);
}

static int guard_already_running(const DefaultHome *dh, const char *tx)
{
    char ready_file[1120];
    snprintf(ready_file, sizeof ready_file, "%s.ready", dh->state_file);
    char *raw = read_file_all(ready_file, 4096, NULL);
    if (!raw) return 0;
    cJSON *j = cJSON_Parse(raw);
    free(raw);
    if (!cJSON_IsObject(j)) { cJSON_Delete(j); return 0; }
    pid_t rpid = (pid_t)cJSON_GetNumberValue(cJSON_GetObjectItemCaseSensitive(j, "pid"));
    const char *rtx = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(j, "transaction"));
    int ok = rpid > 0 && rtx && strcmp(rtx, tx) == 0 && kill(rpid, 0) == 0;
    cJSON_Delete(j);
    if (!ok) return 0;
#ifdef __linux__
    char cmdp[64];
    snprintf(cmdp, sizeof cmdp, "/proc/%ld/cmdline", (long)rpid);
    size_t len = 0;
    char *cmd = read_file_all(cmdp, 4096, &len);
    if (!cmd) return 0;
    /* argv[0]=helper_bin, argv[1]="--default-home-guard", argv[2]="--watch", argv[3]=state_file */
    const char *args[4] = { NULL, NULL, NULL, NULL };
    int idx = 0;
    for (size_t i = 0; i < len && idx < 4;) {
        args[idx++] = cmd + i;
        while (i < len && cmd[i] != '\0') i++;
        i++;
    }
    ok = idx == 4 &&
         strcmp(args[0], dh->helper_bin) == 0 &&
         strcmp(args[1], "--default-home-guard") == 0 &&
         strcmp(args[2], "--watch") == 0 &&
         strcmp(args[3], dh->state_file) == 0;
    free(cmd);
    return ok;
#else
    return 1;
#endif
}

static void dh_start_guard(DefaultHome *dh, const cJSON *s, DefaultHomeHookDone done, void *dctx)
{
    if (dh->start_guard_fn) {
        dh->start_guard_fn(done, dctx, dh->ctx);
        return;
    }
    const char *tx = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(s, "transaction"));
    if (tx && guard_already_running(dh, tx)) {
        done(1, NULL, dctx);
        return;
    }
    char ready_file[1120];
    snprintf(ready_file, sizeof ready_file, "%s.ready", dh->state_file);
    (void)unlink(ready_file);

    pid_t pid = dhg_spawn(dh->helper_bin, "--watch", dh->state_file);
    if (pid < 0) {
        done(0, tn("Independent Home recovery did not start"), dctx);
        return;
    }
    GuardWaitOp *op = calloc(1, sizeof *op);
    if (!op) { done(0, "out of memory", dctx); return; }
    op->dh = dh;
    snprintf(op->tx, sizeof op->tx, "%s", tx ? tx : "");
    op->child_pid = pid;
    op->deadline = monotonic_ms() + 4000;
    op->done = done;
    op->dctx = dctx;
    loop_timer_add(dh->loop, 50, 0, on_guard_poll, op);
}

/* ------------------------------------------------------------------ RestoreOp (async via luna_bus) */

typedef void (*RestoreCb)(int ok, const char *err, void *ctx);

typedef struct {
    DefaultHome *dh;
    cJSON *state;
    cJSON *before;
    char stock_home[160];
    int explicit_home;
    int step;
    cJSON *result;
    RestoreCb cb;
    void *ctx;
} RestoreOp;

static void ro_finish(RestoreOp *op, int ok, const char *err)
{
    RestoreCb cb = op->cb;
    void *ctx = op->ctx;
    cJSON_Delete(op->state);
    cJSON_Delete(op->before);
    cJSON_Delete(op->result);
    free(op);
    if (cb) cb(ok, err, ctx);
}

static void ro_on_resume(int ok, const char *err, void *arg)
{
    RestoreOp *op = arg;
    ro_finish(op, ok, err);
}

static void ro_finalize(RestoreOp *op, const char *result_key)
{
    char err[256] = "";
    if (dhg_restore_config(op->state, err, sizeof err) < 0) {
        ro_finish(op, 0, err);
        return;
    }
    cJSON_ReplaceItemInObjectCaseSensitive(op->state, "active", cJSON_CreateFalse());
    cJSON_DeleteItemFromObjectCaseSensitive(op->state, "result");
    cJSON *res = cJSON_CreateObject();
    cJSON_AddTrueToObject(res, result_key);
    cJSON_AddItemToObject(op->state, "result", res);
    if (dhg_atomic(op->dh->state_file, op->state) < 0) {
        ro_finish(op, 0, "Cannot save restored Home state");
        return;
    }
    unlink_hook(op->dh);
    if (op->dh->resume_fn) op->dh->resume_fn(ro_on_resume, op, op->dh->ctx);
    else ro_finish(op, 1, NULL);
}

static void ro_on_luna(const cJSON *r, void *arg)
{
    RestoreOp *op = arg;
    char err[256] = "";

    if (op->step == 0) {
        /* Initial readDefaults */
        cJSON *cur = extract_defaults(r, err, sizeof err);
        if (!cur) { ro_finish(op, 0, err); return; }
        if (dhg_home_val_eq(cur, op->before)) {
            cJSON_Delete(cur);
            ro_finalize(op, "restored");
            return;
        }
        const char *ch = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(cur, "home"));
        int cur_is_app = ch && strcmp(ch, DHG_APP_ID) == 0;
        int cur_is_stock = ch && strcmp(ch, op->stock_home) == 0;
        if (!cur_is_app && !(cur_is_stock && !op->explicit_home)) {
            cJSON_Delete(cur);
            ro_finalize(op, "preserved");
            return;
        }
        cJSON_Delete(cur);

        if (op->explicit_home) {
            op->step = 4; /* setDefaultApp(before.home) -> verify */
            const char *bh = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(op->before, "home"));
            cJSON *p = cJSON_CreateObject();
            cJSON_AddStringToObject(p, "category", "home");
            cJSON_AddStringToObject(p, "appId", bh);
            luna_call_obj(DH_MANAGER "setDefaultApp", p, 0, ro_on_luna, op);
            cJSON_Delete(p);
        } else if (cur_is_app) {
            op->step = 1; /* setDefaultApp(stockHome) -> re-read */
            cJSON *p = cJSON_CreateObject();
            cJSON_AddStringToObject(p, "category", "home");
            cJSON_AddStringToObject(p, "appId", op->stock_home);
            luna_call_obj(DH_MANAGER "setDefaultApp", p, 0, ro_on_luna, op);
            cJSON_Delete(p);
        } else {
            op->step = 2; /* already stockHome -> re-read & setSystemSettings */
            cJSON *p = make_get_defaults_params();
            luna_call_obj(DH_SETTINGS "getSystemSettings", p, 0, ro_on_luna, op);
            cJSON_Delete(p);
        }
        return;
    }

    if (op->step == 1) {
        if (!reply_accepted(r, err, sizeof err)) { ro_finish(op, 0, err); return; }
        op->step = 2;
        cJSON *p = make_get_defaults_params();
        luna_call_obj(DH_SETTINGS "getSystemSettings", p, 0, ro_on_luna, op);
        cJSON_Delete(p);
        return;
    }

    if (op->step == 2) {
        cJSON *cur = extract_defaults(r, err, sizeof err);
        if (!cur) { ro_finish(op, 0, err); return; }
        if (dhg_home_val_eq(cur, op->before)) {
            cJSON_Delete(cur);
            ro_finalize(op, "restored");
            return;
        }
        const char *ch = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(cur, "home"));
        if (!ch || strcmp(ch, op->stock_home) != 0) {
            cJSON_Delete(cur);
            ro_finish(op, 0, "Home changed during recovery");
            return;
        }
        const cJSON *bh = cJSON_GetObjectItemCaseSensitive(op->before, "home");
        cJSON_DeleteItemFromObjectCaseSensitive(cur, "home");
        if (bh) cJSON_AddItemToObject(cur, "home", cJSON_Duplicate(bh, 1));
        op->step = 4; /* setSystemSettings -> verify */
        cJSON *p = cJSON_CreateObject();
        cJSON_AddStringToObject(p, "category", "general");
        cJSON *settings = cJSON_AddObjectToObject(p, "settings");
        cJSON_AddItemToObject(settings, "defaultApps", cur);
        luna_call_obj(DH_SETTINGS "setSystemSettings", p, 0, ro_on_luna, op);
        cJSON_Delete(p);
        return;
    }

    if (op->step == 4) {
        if (!reply_accepted(r, err, sizeof err)) { ro_finish(op, 0, err); return; }
        op->step = 5;
        cJSON *p = make_get_defaults_params();
        luna_call_obj(DH_SETTINGS "getSystemSettings", p, 0, ro_on_luna, op);
        cJSON_Delete(p);
        return;
    }

    /* step 5: verify */
    cJSON *cur = extract_defaults(r, err, sizeof err);
    if (!cur) { ro_finish(op, 0, err); return; }
    int ok = dhg_home_val_eq(cur, op->before);
    cJSON_Delete(cur);
    if (!ok) { ro_finish(op, 0, "Previous Home was not restored"); return; }
    ro_finalize(op, "restored");
}

static void dh_restore(DefaultHome *dh, const cJSON *s, RestoreCb cb, void *ctx)
{
    const char *sh = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(s, "stockHome"));
    if (!dhg_valid_id(sh)) { cb(0, "Invalid original Home app", ctx); return; }
    RestoreOp *op = calloc(1, sizeof *op);
    if (!op) { cb(0, "out of memory", ctx); return; }
    op->dh = dh;
    op->state = cJSON_Duplicate(s, 1);
    op->before = cJSON_Duplicate(cJSON_GetObjectItemCaseSensitive(s, "before"), 1);
    snprintf(op->stock_home, sizeof op->stock_home, "%s", sh);
    const cJSON *bh = cJSON_GetObjectItemCaseSensitive(op->before, "home");
    op->explicit_home = cJSON_IsString(bh) && dhg_valid_id(bh->valuestring);
    op->cb = cb;
    op->ctx = ctx;

    cJSON *p = make_get_defaults_params();
    luna_call_obj(DH_SETTINGS "getSystemSettings", p, 0, ro_on_luna, op);
    cJSON_Delete(p);
}

static void dh_disable_inner(DefaultHome *dh, RestoreCb cb, void *ctx)
{
    int errn = 0;
    cJSON *s = dhg_load(dh->state_file, &errn);
    if (!s) {
        if (errn != ENOENT) { cb(0, "Invalid default Home recovery state", ctx); return; }
        cJSON *cfg = dh_read_cfg(dh);
        int en = cfg_bool_true(cfg, "defaultHomeEnabled");
        cJSON_Delete(cfg);
        if (en) { cb(0, tn("Original Home snapshot is missing; recovery is required"), ctx); return; }
        cb(1, NULL, ctx);
        return;
    }
    cJSON *cfg = dh_read_cfg(dh);
    int need = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(s, "active")) || cfg_bool_true(cfg, "defaultHomeEnabled");
    cJSON_Delete(cfg);
    if (need) {
        dh_restore(dh, s, cb, ctx);
        cJSON_Delete(s);
    } else {
        cJSON_Delete(s);
        unlink_hook(dh);
        cb(1, NULL, ctx);
    }
}

/* ------------------------------------------------------------------ Foreground poll helper */

typedef void (*FgCb)(int ok, const char *err, void *ctx);

typedef struct {
    DefaultHome *dh;
    char want[160];
    int64_t end_ms;
    FgCb cb;
    void *ctx;
} FgPollOp;

static void fg_poll_once(FgPollOp *op);

static void fg_on_timer(Loop *loop, void *arg)
{
    (void)loop;
    fg_poll_once((FgPollOp *)arg);
}

static void fg_on_reply(const cJSON *r, void *arg)
{
    FgPollOp *op = arg;
    char err[256] = "";
    if (!reply_accepted(r, err, sizeof err)) {
        FgCb cb = op->cb; void *ctx = op->ctx; free(op);
        cb(0, err, ctx);
        return;
    }
    const char *app = extract_fg_app(r);
    if (app && strcmp(app, op->want) == 0) {
        FgCb cb = op->cb; void *ctx = op->ctx; free(op);
        cb(1, NULL, ctx);
        return;
    }
    if (monotonic_ms() < op->end_ms) {
        loop_timer_add(op->dh->loop, 75, 0, fg_on_timer, op);
        return;
    }
    FgCb cb = op->cb; void *ctx = op->ctx; free(op);
    cb(0, tn("The TV did not open the requested Home app"), ctx);
}

static void fg_poll_once(FgPollOp *op)
{
    luna_call(DH_MANAGER "getForegroundAppInfo", "{}", 0, fg_on_reply, op);
}

static void dh_wait_foreground(DefaultHome *dh, const char *want_id, FgCb cb, void *ctx)
{
    FgPollOp *op = calloc(1, sizeof *op);
    if (!op) { cb(0, "out of memory", ctx); return; }
    op->dh = dh;
    snprintf(op->want, sizeof op->want, "%s", want_id);
    op->end_ms = monotonic_ms() + dh->timeout_ms;
    op->cb = cb;
    op->ctx = ctx;
    fg_poll_once(op);
}

/* ------------------------------------------------------------------ Public: status() */

typedef struct {
    DefaultHome *dh;
    DefaultHomeStatusCb cb;
    void *ctx;
} StatusOp;

static cJSON *build_status_json(const DefaultHome *dh)
{
    cJSON *cfg = dh_read_cfg(dh);
    cJSON *o = cJSON_CreateObject();
    cJSON_AddBoolToObject(o, "defaultHomeEnabled", cfg_bool_true(cfg, "defaultHomeEnabled"));
    cJSON_AddBoolToObject(o, "defaultHomeAvailable", dh->cap_available);
    cJSON_AddStringToObject(o, "defaultHomeReason", tr(dh->cap_reason));
    cJSON_AddBoolToObject(o, "startupEnabled", cfg_bool_true(cfg, "startupEnabled"));
    cJSON_Delete(cfg);
    return o;
}

static void on_status_pf(int ok, cJSON *before, const char *stock_home, const char *err, void *arg)
{
    (void)stock_home;
    cJSON_Delete(before);
    StatusOp *op = arg;
    op->dh->cap_valid = 1;
    op->dh->cap_available = ok;
    snprintf(op->dh->cap_reason, sizeof op->dh->cap_reason, "%s", ok ? "" : (err ? err : ""));
    op->dh->cap_checked_at = clock_now_ms();
    cJSON *res = build_status_json(op->dh);
    DefaultHomeStatusCb cb = op->cb;
    void *ctx = op->ctx;
    free(op);
    if (cb) cb(res, ctx);
    else cJSON_Delete(res);
}

void default_home_status(DefaultHome *dh, DefaultHomeStatusCb cb, void *ctx)
{
    if (!dh || !cb) return;
    if (dh->cap_valid && clock_now_ms() - dh->cap_checked_at <= 30000) {
        cb(build_status_json(dh), ctx);
        return;
    }
    StatusOp *op = calloc(1, sizeof *op);
    if (!op) { cb(build_status_json(dh), ctx); return; }
    op->dh = dh;
    op->cb = cb;
    op->ctx = ctx;
    dh_preflight(dh, on_status_pf, op);
}

/* ------------------------------------------------------------------ Public: set_enabled() */

typedef struct {
    DefaultHome *dh;
    int step;
    cJSON *state;
    char orig_err[320];
    DefaultHomeCb cb;
    void *ctx;
} EnableOp;

static void en_done(EnableOp *op, int ok, const char *err)
{
    op->dh->busy = 0;
    DefaultHomeCb cb = op->cb;
    void *ctx = op->ctx;
    LangProblem *p = ok ? NULL : problem_raw(err ? err : "Home change failed");
    cJSON_Delete(op->state);
    free(op);
    if (cb) cb(ok, p, ctx);
    problem_free(p);
}

static void en_on_rollback(int ok, const char *cerr, void *arg)
{
    EnableOp *op = arg;
    if (ok) {
        en_done(op, 0, op->orig_err);
    } else {
        char combined[512];
        snprintf(combined, sizeof combined, "%s; independent recovery remains active: %s",
                 op->orig_err, cerr ? cerr : "unknown");
        en_done(op, 0, combined);
    }
}

static void en_fail(EnableOp *op, const char *err)
{
    snprintf(op->orig_err, sizeof op->orig_err, "%s", err ? err : "Home change failed");
    if (op->state) {
        dh_restore(op->dh, op->state, en_on_rollback, op);
    } else {
        en_done(op, 0, op->orig_err);
    }
}

static int check_trial_window(const DefaultHome *dh, const cJSON *s, int check_tx, const char **err_out)
{
    cJSON *fresh = dhg_load(dh->state_file, NULL);
    if (!fresh) {
        *err_out = tn("The Home check exceeded its recovery window");
        return 0;
    }
    int active = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(fresh, "active"));
    const char *tx = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(fresh, "transaction"));
    const char *want_tx = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(s, "transaction"));
    const cJSON *dl = cJSON_GetObjectItemCaseSensitive(check_tx ? fresh : s, "deadline");
    int64_t deadline = cJSON_IsNumber(dl) ? (int64_t)dl->valuedouble : 0;
    int tx_ok = !check_tx || (tx && want_tx && strcmp(tx, want_tx) == 0);
    cJSON_Delete(fresh);
    if (!active || !tx_ok || clock_now_ms() + 5000 >= deadline) {
        *err_out = check_tx ? tn("The compatibility check exceeded its recovery window")
                            : tn("The Home check exceeded its recovery window");
        return 0;
    }
    return 1;
}

static void en_on_luna(const cJSON *r, void *arg);
static void en_on_fg(int ok, const char *err, void *arg);
static void en_on_resume_done(int ok, const char *err, void *arg);

static void en_on_suspend_done(int ok, const char *err, void *arg)
{
    EnableOp *op = arg;
    if (!ok) { en_fail(op, err); return; }
    op->step = 2; /* launch(stockHome) */
    const char *sh = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(op->state, "stockHome"));
    cJSON *p = cJSON_CreateObject();
    cJSON_AddStringToObject(p, "id", sh);
    luna_call_obj(DH_MANAGER "launch", p, 0, en_on_luna, op);
    cJSON_Delete(p);
}

static void en_on_guard_started(int ok, const char *err, void *arg)
{
    EnableOp *op = arg;
    if (!ok) { en_fail(op, err); return; }
    if (op->dh->suspend_fn) op->dh->suspend_fn(en_on_suspend_done, op, op->dh->ctx);
    else en_on_suspend_done(1, NULL, op);
}

static void en_on_fg(int ok, const char *err, void *arg)
{
    EnableOp *op = arg;
    if (!ok) { en_fail(op, err); return; }

    if (op->step == 3) {
        /* stockHome reached front -> check window -> setDefaultApp(APP) */
        const char *werr = NULL;
        if (!check_trial_window(op->dh, op->state, 0, &werr)) { en_fail(op, werr); return; }
        op->step = 4;
        cJSON *p = cJSON_CreateObject();
        cJSON_AddStringToObject(p, "category", "home");
        cJSON_AddStringToObject(p, "appId", DHG_APP_ID);
        luna_call_obj(DH_MANAGER "setDefaultApp", p, 0, en_on_luna, op);
        cJSON_Delete(p);
        return;
    }

    if (op->step == 7) {
        /* APP reached front after launchDefaultApp -> verify readDefaults */
        op->step = 8;
        cJSON *p = make_get_defaults_params();
        luna_call_obj(DH_SETTINGS "getSystemSettings", p, 0, en_on_luna, op);
        cJSON_Delete(p);
        return;
    }
}

static void en_on_resume_done(int ok, const char *err, void *arg)
{
    EnableOp *op = arg;
    if (!ok) { en_fail(op, err); return; }
    log_msg("system default Home enabled");
    en_done(op, 1, NULL);
}

static void en_on_luna(const cJSON *r, void *arg)
{
    EnableOp *op = arg;
    char err[256] = "";

    if (op->step == 0) {
        /* Already defaultHomeEnabled -> confirm defaults.home === APP */
        cJSON *cur = extract_defaults(r, err, sizeof err);
        if (!cur) { en_fail(op, err); return; }
        const char *h = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(cur, "home"));
        int is_app = h && strcmp(h, DHG_APP_ID) == 0;
        cJSON_Delete(cur);
        if (is_app) en_done(op, 1, NULL);
        else en_fail(op, tn("The default Home app changed outside Home+"));
        return;
    }

    if (op->step == 2) {
        /* launch(stockHome) reply */
        if (!reply_accepted(r, err, sizeof err)) { en_fail(op, err); return; }
        op->step = 3;
        const char *sh = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(op->state, "stockHome"));
        dh_wait_foreground(op->dh, sh, en_on_fg, op);
        return;
    }

    if (op->step == 4) {
        /* setDefaultApp(APP) reply -> verify readDefaults */
        if (!reply_accepted(r, err, sizeof err)) { en_fail(op, err); return; }
        op->step = 5;
        cJSON *p = make_get_defaults_params();
        luna_call_obj(DH_SETTINGS "getSystemSettings", p, 0, en_on_luna, op);
        cJSON_Delete(p);
        return;
    }

    if (op->step == 5) {
        cJSON *cur = extract_defaults(r, err, sizeof err);
        if (!cur) { en_fail(op, err); return; }
        const char *h = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(cur, "home"));
        int is_app = h && strcmp(h, DHG_APP_ID) == 0;
        cJSON_Delete(cur);
        if (!is_app) { en_fail(op, tn("The TV did not retain the default Home setting")); return; }
        const char *werr = NULL;
        if (!check_trial_window(op->dh, op->state, 0, &werr)) { en_fail(op, werr); return; }
        op->step = 6;
        cJSON *p = cJSON_CreateObject();
        cJSON_AddStringToObject(p, "category", "home");
        luna_call_obj(DH_MANAGER "launchDefaultApp", p, 0, en_on_luna, op);
        cJSON_Delete(p);
        return;
    }

    if (op->step == 6) {
        if (!reply_accepted(r, err, sizeof err)) { en_fail(op, err); return; }
        op->step = 7;
        dh_wait_foreground(op->dh, DHG_APP_ID, en_on_fg, op);
        return;
    }

    /* step 8: final readDefaults verification */
    cJSON *cur = extract_defaults(r, err, sizeof err);
    if (!cur) { en_fail(op, err); return; }
    const char *h = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(cur, "home"));
    int is_app = h && strcmp(h, DHG_APP_ID) == 0;
    cJSON_Delete(cur);
    if (!is_app) { en_fail(op, tn("The default Home app changed during the check")); return; }

    const char *werr = NULL;
    if (!check_trial_window(op->dh, op->state, 1, &werr)) { en_fail(op, werr); return; }

    cJSON *fresh = dhg_load(op->dh->state_file, NULL);
    if (!fresh) { en_fail(op, tn("The compatibility check exceeded its recovery window")); return; }

    cJSON *next = dh_read_cfg(op->dh);
    cJSON_DeleteItemFromObjectCaseSensitive(next, "defaultHomeEnabled");
    cJSON_DeleteItemFromObjectCaseSensitive(next, "homeOverride");
    cJSON_DeleteItemFromObjectCaseSensitive(next, "homeMode");
    cJSON_AddTrueToObject(next, "defaultHomeEnabled");
    cJSON_AddTrueToObject(next, "homeOverride");
    cJSON_AddStringToObject(next, "homeMode", "watch");
    int wrc = dh_write_cfg(op->dh, next);
    cJSON_Delete(next);
    if (wrc < 0) { cJSON_Delete(fresh); en_fail(op, "Cannot write Home+ config"); return; }

    cJSON_ReplaceItemInObjectCaseSensitive(fresh, "deadline", cJSON_CreateNull());
    if (dhg_atomic(op->dh->state_file, fresh) < 0) {
        cJSON_Delete(fresh);
        en_fail(op, "Cannot confirm Home recovery state");
        return;
    }
    cJSON_Delete(op->state);
    op->state = fresh;

    if (op->dh->resume_fn) op->dh->resume_fn(en_on_resume_done, op, op->dh->ctx);
    else en_on_resume_done(1, NULL, op);
}

static void en_on_preflight(int ok, cJSON *before, const char *stock_home, const char *err, void *arg)
{
    EnableOp *op = arg;
    if (!ok) { cJSON_Delete(before); en_fail(op, err); return; }

    cJSON *cfg = dh_read_cfg(op->dh);
    cJSON *previous = cJSON_CreateObject();
    static const char *const PREV_KEYS[3] = { "homeMode", "homeOverride", "defaultHomeEnabled" };
    for (int i = 0; i < 3; i++) {
        const cJSON *v = cJSON_GetObjectItemCaseSensitive(cfg, PREV_KEYS[i]);
        if (v) cJSON_AddItemToObject(previous, PREV_KEYS[i], cJSON_Duplicate(v, 1));
    }
    cJSON_Delete(cfg);

    char tx[25];
    if (random_hex(tx, 12) < 0) {
        cJSON_Delete(before);
        cJSON_Delete(previous);
        en_fail(op, "random failed");
        return;
    }

    cJSON *s = cJSON_CreateObject();
    cJSON_AddNumberToObject(s, "version", 1);
    cJSON_AddTrueToObject(s, "active");
    cJSON_AddNumberToObject(s, "deadline", (double)(clock_now_ms() + 30000));
    cJSON_AddStringToObject(s, "transaction", tx);
    cJSON_AddStringToObject(s, "applicationDir", op->dh->app_dir);
    cJSON_AddStringToObject(s, "configPath", dh_cfg_path(op->dh));
    cJSON_AddItemToObject(s, "previous", previous);
    cJSON_AddItemToObject(s, "before", before);
    cJSON_AddStringToObject(s, "stockHome", stock_home);

    char serr[256] = "";
    if (dh_stage(op->dh, s, serr, sizeof serr) < 0) {
        cJSON_Delete(s);
        en_fail(op, serr);
        return;
    }
    op->state = s;
    dh_start_guard(op->dh, s, en_on_guard_started, op);
}

static void on_disable_done(int ok, const char *err, void *arg)
{
    EnableOp *op = arg;
    en_done(op, ok, err);
}

void default_home_set_enabled(DefaultHome *dh, int enabled, DefaultHomeCb cb, void *ctx)
{
    if (!dh) { if (cb) cb(0, NULL, ctx); return; }
    if (dh->busy) {
        LangProblem *p = problem_raw(tn("A Home change is already in progress"));
        if (cb) cb(0, p, ctx);
        problem_free(p);
        return;
    }
    dh->busy = 1;
    EnableOp *op = calloc(1, sizeof *op);
    if (!op) { dh->busy = 0; if (cb) cb(0, NULL, ctx); return; }
    op->dh = dh;
    op->cb = cb;
    op->ctx = ctx;

    if (!enabled) {
        dh_disable_inner(dh, on_disable_done, op);
        return;
    }

    /* Refuse unreadable recovery metadata rather than overwriting it */
    int errn = 0;
    cJSON *existing = dhg_load(dh->state_file, &errn);
    if (!existing && errn != ENOENT) {
        en_done(op, 0, "Invalid default Home recovery state");
        return;
    }
    cJSON_Delete(existing);

    cJSON *cfg = dh_read_cfg(dh);
    int already = cfg_bool_true(cfg, "defaultHomeEnabled");
    cJSON_Delete(cfg);
    if (already) {
        op->step = 0;
        cJSON *p = make_get_defaults_params();
        luna_call_obj(DH_SETTINGS "getSystemSettings", p, 0, en_on_luna, op);
        cJSON_Delete(p);
        return;
    }

    dh_preflight(dh, en_on_preflight, op);
}

/* ------------------------------------------------------------------ Public: power_on_home() */

typedef struct {
    DefaultHome *dh;
    DefaultHomeBoolCb cb;
    void *ctx;
} PowerOnOp;

static void on_power_reason(const cJSON *r, void *arg)
{
    PowerOnOp *op = arg;
    int ok = 0;
    if (r && cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(r, "returnValue"))) {
        const char *reason = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(r, "reason"));
        if (reason && (!strcmp(reason, "remoteKey") || !strcmp(reason, "localKey") || !strcmp(reason, "lastPowerOn"))) {
            cJSON *fresh = dh_read_cfg(op->dh);
            ok = cfg_bool_true(fresh, "defaultHomeEnabled") && cfg_bool_true(fresh, "startupEnabled");
            cJSON_Delete(fresh);
        }
    }
    DefaultHomeBoolCb cb = op->cb;
    void *ctx = op->ctx;
    free(op);
    if (cb) cb(ok, ctx);
}

void default_home_power_on_home(DefaultHome *dh, DefaultHomeBoolCb cb, void *ctx)
{
    if (!dh || !cb) return;
    cJSON *cfg = dh_read_cfg(dh);
    int want = cfg_bool_true(cfg, "defaultHomeEnabled") && cfg_bool_true(cfg, "startupEnabled");
    cJSON_Delete(cfg);
    if (!want) { cb(0, ctx); return; }

    PowerOnOp *op = calloc(1, sizeof *op);
    if (!op) { cb(0, ctx); return; }
    op->dh = dh;
    op->cb = cb;
    op->ctx = ctx;
    dh_inspect(dh, DH_TVPOWER "getPowerOnReason", NULL, on_power_reason, op);
}

/* ------------------------------------------------------------------ Public: startup() */

typedef struct {
    DefaultHome *dh;
    int64_t end_ms;
    int power_gen_before;
    char cur_id[160];
    int ready_blank;
    char err_msg[256];
    DefaultHomeStartupCb cb;
    void *ctx;
} StartupOp;

static void st_finish(StartupOp *op, int ok, int launched, const char *err)
{
    op->dh->busy = 0;
    DefaultHomeStartupCb cb = op->cb;
    void *ctx = op->ctx;
    LangProblem *p = ok ? NULL : problem_raw(err ? err : "startup failed");
    free(op);
    if (cb) cb(ok, launched, p, ctx);
    problem_free(p);
}

static void st_on_disable_after_err(int ok, const char *derr, void *arg)
{
    (void)ok; (void)derr;
    StartupOp *op = arg;
    st_finish(op, 0, 0, op->err_msg);
}

static void st_fail(StartupOp *op, const char *err)
{
    snprintf(op->err_msg, sizeof op->err_msg, "%s", err ? err : "startup failed");
    cJSON *cfg = dh_read_cfg(op->dh);
    int en = cfg_bool_true(cfg, "defaultHomeEnabled");
    cJSON_Delete(cfg);
    if (en) dh_disable_inner(op->dh, st_on_disable_after_err, op);
    else st_finish(op, 0, 0, op->err_msg);
}

static void st_loop_step(StartupOp *op);

static void st_on_wait(Loop *loop, void *arg)
{
    (void)loop;
    StartupOp *op = arg;
    if (monotonic_ms() < op->end_ms) {
        st_loop_step(op);
    } else {
        log_msg("startup screen not ready; keeping the confirmed Home setting");
        st_finish(op, 1, 0, NULL);
    }
}

static void st_on_fg_after_launch(int ok, const char *err, void *arg)
{
    StartupOp *op = arg;
    if (!ok) { st_fail(op, err); return; }
    st_finish(op, 1, 1, NULL);
}

static void st_on_launch_reply(const cJSON *r, void *arg)
{
    StartupOp *op = arg;
    char err[256] = "";
    if (!reply_accepted(r, err, sizeof err)) { st_fail(op, err); return; }
    dh_wait_foreground(op->dh, DHG_APP_ID, st_on_fg_after_launch, op);
}

static void st_evaluate_fg(StartupOp *op)
{
    if (strcmp(op->cur_id, DHG_APP_ID) == 0) { st_finish(op, 1, 0, NULL); return; }
    int p_on = 1, p_gen = 0;
    dh_power(op->dh, &p_on, &p_gen);
    cJSON *cfg = dh_read_cfg(op->dh);
    int st_en = cfg_bool_true(cfg, "startupEnabled");
    cJSON_Delete(cfg);
    if (!st_en || p_gen != op->power_gen_before) { st_finish(op, 1, 0, NULL); return; }
    if (!p_on) {
        if (monotonic_ms() < op->end_ms) loop_timer_add(op->dh->loop, 250, 0, st_on_wait, op);
        else {
            log_msg("startup screen not ready; keeping the confirmed Home setting");
            st_finish(op, 1, 0, NULL);
        }
        return;
    }
    if (op->ready_blank || is_idle_startup_app(op->cur_id)) {
        cJSON *p = cJSON_CreateObject();
        cJSON_AddStringToObject(p, "id", DHG_APP_ID);
        cJSON *inner = cJSON_AddObjectToObject(p, "params");
        cJSON_AddStringToObject(inner, "source", "homeplus-boot");
        luna_call_obj(DH_MANAGER "launch", p, 0, st_on_launch_reply, op);
        cJSON_Delete(p);
        return;
    }
    if (op->cur_id[0]) { st_finish(op, 1, 0, NULL); return; } /* user opened an app */
    if (monotonic_ms() < op->end_ms) loop_timer_add(op->dh->loop, 250, 0, st_on_wait, op);
    else {
        log_msg("startup screen not ready; keeping the confirmed Home setting");
        st_finish(op, 1, 0, NULL);
    }
}

static void st_on_recheck_fg(const cJSON *r, void *arg)
{
    StartupOp *op = arg;
    if (r && cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(r, "returnValue"))) {
        const char *id = extract_fg_app(r);
        snprintf(op->cur_id, sizeof op->cur_id, "%s", id ? id : "");
        cJSON *cfg = dh_read_cfg(op->dh);
        op->ready_blank = (!op->cur_id[0]) && cfg_bool_true(cfg, "defaultHomeEnabled") && cfg_bool_true(cfg, "startupEnabled");
        cJSON_Delete(cfg);
    }
    st_evaluate_fg(op);
}

static void st_on_power_state(const cJSON *r, void *arg)
{
    StartupOp *op = arg;
    if (r && cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(r, "returnValue"))) {
        const char *state = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(r, "state"));
        const cJSON *proc = cJSON_GetObjectItemCaseSensitive(r, "processing");
        int is_proc = proc && ((cJSON_IsString(proc) && proc->valuestring[0]) || cJSON_IsTrue(proc));
        if (state && strcmp(state, "Active") == 0 && !is_proc) {
            dh_inspect(op->dh, DH_MANAGER "getForegroundAppInfo", NULL, st_on_recheck_fg, op);
            return;
        }
    }
    st_evaluate_fg(op);
}

static void st_on_power_on_home(int should_open, void *arg)
{
    StartupOp *op = arg;
    if (should_open) {
        dh_inspect(op->dh, DH_TVPOWER "getPowerState", NULL, st_on_power_state, op);
    } else {
        st_evaluate_fg(op);
    }
}

static void st_on_fg_reply(const cJSON *r, void *arg)
{
    StartupOp *op = arg;
    const char *id = extract_fg_app(r);
    snprintf(op->cur_id, sizeof op->cur_id, "%s", id ? id : "");
    op->ready_blank = 0;

    if (!op->cur_id[0]) {
        cJSON *cfg = dh_read_cfg(op->dh);
        int dhe = cfg_bool_true(cfg, "defaultHomeEnabled");
        cJSON_Delete(cfg);
        if (dhe) {
            default_home_power_on_home(op->dh, st_on_power_on_home, op);
            return;
        }
    }
    st_evaluate_fg(op);
}

static void st_loop_step(StartupOp *op)
{
    cJSON *cfg = dh_read_cfg(op->dh);
    int st_en = cfg_bool_true(cfg, "startupEnabled");
    cJSON_Delete(cfg);
    if (!st_en) { st_finish(op, 1, 0, NULL); return; }
    luna_call(DH_MANAGER "getForegroundAppInfo", "{}", 0, st_on_fg_reply, op);
}

static void st_begin(DefaultHome *dh, DefaultHomeStartupCb cb, void *ctx)
{
    cJSON *cfg = dh_read_cfg(dh);
    int st_en = cfg_bool_true(cfg, "startupEnabled");
    cJSON_Delete(cfg);
    if (!st_en || dh->busy) {
        if (cb) cb(1, 0, NULL, ctx);
        return;
    }
    dh->busy = 1;
    char marker[1100];
    snprintf(marker, sizeof marker, "%s/homeplus-startup-requested", dh->runtime_dir);
    int claimed = tmp_claim(marker);
    if (claimed == 0) {
        dh->busy = 0;
        if (cb) cb(1, 0, NULL, ctx);
        return;
    }
    StartupOp *op = calloc(1, sizeof *op);
    if (!op) { dh->busy = 0; if (cb) cb(0, 0, NULL, ctx); return; }
    op->dh = dh;
    op->end_ms = monotonic_ms() + dh->startup_timeout_ms;
    int p_on = 1;
    dh_power(dh, &p_on, &op->power_gen_before);
    op->cb = cb;
    op->ctx = ctx;
    if (claimed < 0) {
        st_fail(op, "Cannot claim startup marker");
        return;
    }
    st_loop_step(op);
}

typedef struct {
    DefaultHome *dh;
    DefaultHomeStartupCb cb;
    void *ctx;
} DelayedStartup;

static void on_recover_before_startup(int ok, const LangProblem *err, void *arg)
{
    DelayedStartup *ds = arg;
    DefaultHome *dh = ds->dh;
    DefaultHomeStartupCb cb = ds->cb;
    void *ctx = ds->ctx;
    free(ds);
    if (!ok) {
        if (cb) cb(0, 0, err, ctx);
        return;
    }
    st_begin(dh, cb, ctx);
}

void default_home_startup(DefaultHome *dh, DefaultHomeStartupCb cb, void *ctx)
{
    if (!dh) { if (cb) cb(1, 0, NULL, ctx); return; }
    if (dh->recovering) {
        DelayedStartup *ds = malloc(sizeof *ds);
        if (!ds) { if (cb) cb(0, 0, NULL, ctx); return; }
        ds->dh = dh; ds->cb = cb; ds->ctx = ctx;
        default_home_recover(dh, on_recover_before_startup, ds);
        return;
    }
    st_begin(dh, cb, ctx);
}

/* ------------------------------------------------------------------ Public: remove() */

typedef struct {
    DefaultHome *dh;
    DefaultHomeCb cb;
    void *ctx;
} RemoveOp;

static void on_remove_disabled(int ok, const char *err, void *arg)
{
    RemoveOp *op = arg;
    if (ok) {
        static const char *const FILES[] = {
            "state.json", "state.json.ready", "state.json.log", "guard", "guard.js", "boot.sh"
        };
        for (size_t i = 0; i < sizeof FILES / sizeof FILES[0]; i++) {
            char p[1120];
            snprintf(p, sizeof p, "%s/%s", op->dh->state_dir, FILES[i]);
            (void)unlink(p);
        }
        (void)rmdir(op->dh->state_dir);
    }
    op->dh->busy = 0;
    DefaultHomeCb cb = op->cb;
    void *ctx = op->ctx;
    free(op);
    if (cb) {
        LangProblem *p = ok ? NULL : problem_raw(err ? err : "remove failed");
        cb(ok, p, ctx);
        problem_free(p);
    }
}

void default_home_remove(DefaultHome *dh, DefaultHomeCb cb, void *ctx)
{
    if (!dh) { if (cb) cb(1, NULL, ctx); return; }
    if (dh->busy) {
        LangProblem *p = problem_raw(tn("A Home change is already in progress"));
        if (cb) cb(0, p, ctx);
        problem_free(p);
        return;
    }
    dh->busy = 1;
    RemoveOp *op = calloc(1, sizeof *op);
    if (!op) { dh->busy = 0; if (cb) cb(0, NULL, ctx); return; }
    op->dh = dh;
    op->cb = cb;
    op->ctx = ctx;
    dh_disable_inner(dh, on_remove_disabled, op);
}

/* ------------------------------------------------------------------ Public: recover() */

static void finish_recover(DefaultHome *dh, int ok, const char *err)
{
    dh->busy = 0;
    dh->recovering = 0;
    RecoverWaiter *list = dh->rec_waiters;
    dh->rec_waiters = NULL;
    LangProblem *p = ok ? NULL : problem_raw(err ? err : "recovery failed");
    while (list) {
        RecoverWaiter *next = list->next;
        if (list->cb) list->cb(ok, p, list->ctx);
        free(list);
        list = next;
    }
    problem_free(p);
}

static void on_recover_done(int ok, const char *err, void *arg)
{
    finish_recover((DefaultHome *)arg, ok, err);
}

void default_home_recover(DefaultHome *dh, DefaultHomeCb cb, void *ctx)
{
    if (!dh) { if (cb) cb(1, NULL, ctx); return; }
    if (dh->recovering) {
        if (cb) {
            RecoverWaiter *w = malloc(sizeof *w);
            if (w) { w->cb = cb; w->ctx = ctx; w->next = dh->rec_waiters; dh->rec_waiters = w; }
        }
        return;
    }
    if (dh->busy || !dh_is_root(dh)) {
        if (cb) cb(1, NULL, ctx);
        return;
    }
    int errn = 0;
    cJSON *s = dhg_load(dh->state_file, &errn);
    if (!s) {
        if (errn == ENOENT) { if (cb) cb(1, NULL, ctx); return; }
        LangProblem *p = problem_raw("Invalid default Home recovery state");
        if (cb) cb(0, p, ctx);
        problem_free(p);
        return;
    }
    if (!cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(s, "active"))) {
        cJSON_Delete(s);
        if (cb) cb(1, NULL, ctx);
        return;
    }
    dh->busy = 1;
    dh->recovering = 1;
    if (cb) {
        RecoverWaiter *w = malloc(sizeof *w);
        if (w) { w->cb = cb; w->ctx = ctx; w->next = dh->rec_waiters; dh->rec_waiters = w; }
    }

    const cJSON *dl = cJSON_GetObjectItemCaseSensitive(s, "deadline");
    cJSON *cfg = dh_read_cfg(dh);
    int need_restore = (dl && !cJSON_IsNull(dl)) || !cfg_bool_true(cfg, "defaultHomeEnabled");
    cJSON_Delete(cfg);

    if (need_restore) {
        dh_restore(dh, s, on_recover_done, dh);
    } else {
        dh_start_guard(dh, s, on_recover_done, dh);
    }
    cJSON_Delete(s);
}

/* ------------------------------------------------------------------ Lifecycle */

DefaultHome *default_home_new(const DefaultHomeOpts *opts)
{
    if (!opts || !opts->app_dir || !opts->init_dir) return NULL;
    DefaultHome *dh = calloc(1, sizeof *dh);
    if (!dh) return NULL;
    dh->loop = opts->loop;
    snprintf(dh->app_dir, sizeof dh->app_dir, "%s", opts->app_dir);
    snprintf(dh->init_dir, sizeof dh->init_dir, "%s", opts->init_dir);
    const char *sdir = opts->state_dir ? opts->state_dir
                                       : env_str("HOMEPLUS_DEFAULT_HOME_DIR", "/var/lib/webosbrew/homeplus-default-home");
    const char *rdir = opts->runtime_dir ? opts->runtime_dir
                                         : env_str("HOMEPLUS_RUNTIME_DIR", "/tmp");
    snprintf(dh->state_dir, sizeof dh->state_dir, "%s", sdir);
    snprintf(dh->runtime_dir, sizeof dh->runtime_dir, "%s", rdir);
    snprintf(dh->state_file, sizeof dh->state_file, "%s/state.json", dh->state_dir);
    snprintf(dh->helper_bin, sizeof dh->helper_bin, "%s/guard", dh->state_dir);
    snprintf(dh->boot_sh, sizeof dh->boot_sh, "%s/boot.sh", dh->state_dir);
    snprintf(dh->init_hook, sizeof dh->init_hook, "%s/00-homeplus-default-home", dh->init_dir);
    dh->timeout_ms = opts->timeout_ms > 0 ? opts->timeout_ms : 4000;
    dh->startup_timeout_ms = opts->startup_timeout_ms > 0 ? opts->startup_timeout_ms : 20000;
    dh->power_fn = opts->power_fn;
    dh->suspend_fn = opts->suspend_fn;
    dh->resume_fn = opts->resume_fn;
    dh->start_guard_fn = opts->start_guard_fn;
    dh->read_config_fn = opts->read_config_fn;
    dh->write_config_fn = opts->write_config_fn;
    dh->config_path_fn = opts->config_path_fn;
    dh->is_root_fn = opts->is_root_fn;
    dh->ctx = opts->ctx;
    return dh;
}

void default_home_free(DefaultHome *dh)
{
    if (!dh) return;
    while (dh->rec_waiters) {
        RecoverWaiter *n = dh->rec_waiters->next;
        free(dh->rec_waiters);
        dh->rec_waiters = n;
    }
    free(dh);
}

int default_home_is_busy(const DefaultHome *dh)
{
    return dh ? dh->busy : 0;
}

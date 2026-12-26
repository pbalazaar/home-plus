/* Home+'s service: Home+ as the TV's default Home app. See default_home.h. */
#include "default_home.h"
#include "default_home_guard.h"
#include "js.h"
#include "luna_bus.h"
#include "luna_util.h"
#include "util.h"

#include <ctype.h>
#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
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

/* The end of a step of an operation: its err is the callee's to free */
typedef DefaultHomeHookDone StepCb;

/* What an operation waits for: an answer from the bus, or just some time to pass (answer is NULL then, as it is when
 * the bus couldn't be asked). They're kept in a list, for default_home_free() to end each one, and its operation. */
typedef void (*AnswerCb)(const cJSON *answer, void *ctx);
typedef struct Wait {
    DefaultHome *dh;
    LunaCallId call;
    LoopTimerId timer;
    int asking; /* luna_call() hasn't returned yet: it may answer before it does */
    int over;
    AnswerCb cb;
    void *ctx;
    struct Wait *next;
} Wait;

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
    int cap_asking;                 /* the TV is being asked */
    struct StatusWait *cap_waiters; /* who waits for that, in the order they came */
    int cap_available;
    char *cap_reason;
    int64_t cap_checked_at;

    int recovering;
    RecoverWaiter *rec_waiters; /* in the order they came */

    Wait *waits;
    int closing;
    pid_t guard; /* the guard started here: a child, to be waited for once it ends */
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

static int default_home_on(const DefaultHome *dh)
{
    cJSON *cfg = dh_read_cfg(dh);
    int on = js_yes(cJSON_GetObjectItemCaseSensitive(cfg, "defaultHomeEnabled"));
    cJSON_Delete(cfg);
    return on;
}

/* "what: why", from errno */
static LangProblem *sys_problem(const char *what)
{
    char *text = lang_fmt_dup("%s: %s", what, strerror(errno));
    LangProblem *p = problem_raw(text ? text : what);
    free(text);
    return p;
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

/* What the TV shows by itself as it starts: LG's home (webOS 4.5 and 5 come with the second), Live TV or an input */
static int is_idle_startup_app(const char *id)
{
    if (!id || !*id) return 0;
    if (!strcmp(id, "com.webos.app.home") || !strcmp(id, "com.webos.app.fullhome") || !strcmp(id, "com.webos.app.livetv")) return 1;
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

/* ------------------------------------------------------------------ asking the bus, and waiting */

static void wait_over(Wait *w, const cJSON *answer)
{
    Wait **p = &w->dh->waits;
    while (*p && *p != w) p = &(*p)->next;
    if (*p) *p = w->next;
    loop_timer_cancel(w->dh->loop, w->timer);
    AnswerCb cb = w->cb;
    void *ctx = w->ctx;
    if (w->asking) w->over = 1; /* (dh_wait() frees it) */
    else free(w);
    cb(answer, ctx);
}

/* An inspect() without an answer */
static void wait_unanswered(Wait *w)
{
    cJSON *r = cJSON_CreateObject();
    cJSON_AddFalseToObject(r, "returnValue");
    cJSON_AddStringToObject(r, "errorText", tn("The TV did not answer its Home compatibility check"));
    wait_over(w, r);
    cJSON_Delete(r);
}

static void on_wait_answer(const cJSON *answer, void *ctx)
{
    Wait *w = ctx;
    w->call = 0;
    wait_over(w, answer);
}

static void on_wait_time(Loop *loop, void *ctx)
{
    (void)loop;
    Wait *w = ctx;
    w->timer = 0;
    if (!w->call) { wait_over(w, NULL); return; }
    luna_cancel(w->call);
    wait_unanswered(w);
}

/* Asks uri, or just waits (uri NULL). ms: how long, 0 for the bus's own limit. cb is called once, maybe right away. */
static void dh_wait(DefaultHome *dh, const char *uri, const cJSON *params, int ms, AnswerCb cb, void *ctx)
{
    Wait *w = dh->closing ? NULL : calloc(1, sizeof *w);
    if (!w) { cb(NULL, ctx); return; }
    w->dh = dh;
    w->cb = cb;
    w->ctx = ctx;
    w->next = dh->waits;
    dh->waits = w;
    if (ms > 0) w->timer = loop_timer_add(dh->loop, ms, 0, on_wait_time, w);
    if (!uri) {
        if (!w->timer) wait_over(w, NULL);
        return;
    }
    w->asking = 1;
    LunaCallId id = luna_call_obj(uri, params, 0, on_wait_answer, w);
    w->asking = 0;
    if (w->over) free(w);
    else if (id) w->call = id;
    else if (ms > 0) wait_unanswered(w); /* it couldn't be asked */
    else wait_over(w, NULL);
}

static void dh_call(DefaultHome *dh, const char *uri, const cJSON *params, AnswerCb cb, void *ctx)
{
    dh_wait(dh, uri, params, 0, cb, ctx);
}

/* For what only looks: 2 s, as a TV that lacks the service may never answer */
static void dh_inspect(DefaultHome *dh, const char *uri, const cJSON *params, AnswerCb cb, void *ctx)
{
    dh_wait(dh, uri, params, 2000, cb, ctx);
}

static void dh_pause(DefaultHome *dh, int ms, AnswerCb cb, void *ctx)
{
    dh_wait(dh, NULL, NULL, ms, cb, ctx);
}

/* 1 if the TV said yes; else 0, and *err is what it said */
static int reply_accepted(const cJSON *r, LangProblem **err)
{
    if (r && cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(r, "returnValue"))) return 1;
    const char *text = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(r, "errorText"));
    *err = problem_raw(text && *text ? text : "Home request refused");
    return 0;
}

/* The defaultApps in an answer of getSystemSettings (the caller deletes it), or NULL and why in *err */
static cJSON *extract_defaults(const cJSON *r, LangProblem **err)
{
    const cJSON *apps = cJSON_GetObjectItemCaseSensitive(cJSON_GetObjectItemCaseSensitive(r, "settings"), "defaultApps");
    if (cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(r, "returnValue")) && dhg_valid_home_obj(apps))
        return cJSON_Duplicate(apps, 1);
    *err = problem_raw("Cannot read the default Home setting");
    return NULL;
}

static int home_is(const cJSON *apps, const char *id)
{
    const char *home = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(apps, "home"));
    return home && strcmp(home, id) == 0;
}

static void ask_defaults(DefaultHome *dh, int inspect, AnswerCb cb, void *ctx)
{
    cJSON *p = cJSON_CreateObject();
    cJSON_AddStringToObject(p, "category", "general");
    cJSON *k = cJSON_AddArrayToObject(p, "keys");
    cJSON_AddItemToArray(k, cJSON_CreateString("defaultApps"));
    if (inspect) dh_inspect(dh, DH_SETTINGS "getSystemSettings", p, cb, ctx);
    else dh_call(dh, DH_SETTINGS "getSystemSettings", p, cb, ctx);
    cJSON_Delete(p);
}

static void ask_set_default(DefaultHome *dh, const char *id, AnswerCb cb, void *ctx)
{
    cJSON *p = cJSON_CreateObject();
    cJSON_AddStringToObject(p, "category", "home");
    cJSON_AddStringToObject(p, "appId", id);
    dh_call(dh, DH_MANAGER "setDefaultApp", p, cb, ctx);
    cJSON_Delete(p);
}

/* {key: id} */
static void ask_with(DefaultHome *dh, const char *uri, const char *key, const char *id, int inspect, AnswerCb cb, void *ctx)
{
    cJSON *p = cJSON_CreateObject();
    cJSON_AddStringToObject(p, key, id);
    if (inspect) dh_inspect(dh, uri, p, cb, ctx);
    else dh_call(dh, uri, p, cb, ctx);
    cJSON_Delete(p);
}

/* ------------------------------------------------------------------ PreflightOp */

/* before (the TV's defaultApps) and err are the callee's; stock_home is only lent */
typedef void (*PreflightCb)(int ok, cJSON *before, const char *stock_home, LangProblem *err, void *ctx);

typedef struct {
    DefaultHome *dh;
    int step;
    char *stock_home;
    PreflightCb cb;
    void *ctx;
} PreflightOp;

static void pf_end(PreflightOp *op, int ok, cJSON *before, LangProblem *err)
{
    PreflightOp done = *op;
    free(op);
    done.cb(ok, before, done.stock_home, err, done.ctx);
    free(done.stock_home);
}

static void pf_fail(PreflightOp *op, const char *text) { pf_end(op, 0, NULL, problem_raw(text)); }

static void pf_on_reply(const cJSON *r, void *arg)
{
    PreflightOp *op = arg;
    LangProblem *err = NULL;

    if (op->step == 0 && luna_no_method(r)) { /* (webOS 4 has no such profile) */
        pf_fail(op, tn("This TV has not reported support for a default Home app"));
        return;
    }
    if (op->step < 3 && !reply_accepted(r, &err)) { pf_end(op, 0, NULL, err); return; }

    if (op->step == 0) {
        const cJSON *sup = cJSON_GetObjectItemCaseSensitive(cJSON_GetObjectItemCaseSensitive(r, "profiles"), "defaultApps");
        const cJSON *sh = cJSON_GetObjectItemCaseSensitive(cJSON_GetObjectItemCaseSensitive(sup, "categories"), "home");
        if (!cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(sup, "support")) || !js_yes(sh)) {
            pf_fail(op, tn("This TV has not reported support for a default Home app"));
            return;
        }
        if (!cJSON_IsString(sh) || !dhg_valid_id(sh->valuestring) || strcmp(sh->valuestring, DHG_APP_ID) == 0 ||
            !(op->stock_home = strdup(sh->valuestring))) {
            pf_fail(op, tn("The TV did not report a recoverable LG Home app"));
            return;
        }
        op->step = 1;
        ask_with(op->dh, DH_MANAGER "getAppInfo", "id", DHG_APP_ID, 1, pf_on_reply, op);
        return;
    }

    if (op->step == 1) {
        const cJSON *cats = cJSON_GetObjectItemCaseSensitive(cJSON_GetObjectItemCaseSensitive(r, "appInfo"), "appCategory");
        const cJSON *cat;
        int has_home = 0;
        if (cJSON_IsArray(cats)) {
            cJSON_ArrayForEach(cat, cats) {
                if (cJSON_IsString(cat) && strcmp(cat->valuestring, "home") == 0) has_home = 1;
            }
        }
        if (!has_home) { pf_fail(op, tn("Home+ is not registered as a Home app")); return; }
        op->step = 2;
        ask_with(op->dh, DH_MANAGER "getAppInfo", "id", op->stock_home, 1, pf_on_reply, op);
        return;
    }

    if (op->step == 2) {
        const char *id = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(cJSON_GetObjectItemCaseSensitive(r, "appInfo"), "id"));
        if (!id || strcmp(id, op->stock_home) != 0) {
            pf_fail(op, tn("LG Home is not available for recovery"));
            return;
        }
        op->step = 3;
        ask_defaults(op->dh, 1, pf_on_reply, op);
        return;
    }

    /* step 3: what the TV's defaults are now */
    cJSON *before = extract_defaults(r, &err);
    if (!before) { pf_end(op, 0, NULL, err); return; }
    if (home_is(before, DHG_APP_ID) && !default_home_on(op->dh)) {
        cJSON_Delete(before);
        pf_fail(op, tn("Home+ is already default without a recovery snapshot"));
        return;
    }
    pf_end(op, 1, before, NULL);
}

static void dh_preflight(DefaultHome *dh, PreflightCb cb, void *ctx)
{
    if (!dh_is_root(dh)) {
        cb(0, NULL, NULL, problem_raw(tn("Homebrew Channel root access is needed")), ctx);
        return;
    }
    PreflightOp *op = calloc(1, sizeof *op);
    if (!op) { cb(0, NULL, NULL, problem_raw("out of memory"), ctx); return; }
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

/* The init.d link, if it's ours (0 ok, also when there's none; -1 and errno) */
static int unlink_hook(const DefaultHome *dh)
{
    char target[1080];
    ssize_t n = readlink(dh->init_hook, target, sizeof target - 1);
    if (n < 0) return errno == ENOENT ? 0 : -1;
    target[n] = '\0';
    if (strcmp(target, dh->boot_sh) != 0) return 0;
    return unlink(dh->init_hook) == 0 || errno == ENOENT ? 0 : -1;
}

/* What Homebrew Channel runs at a start-up of the TV (malloc'd) */
static char *boot_script(const DefaultHome *dh)
{
    StrBuf boot;
    sb_init(&boot);
    sb_puts(&boot, "#!/bin/sh\n");
    sb_append_sh_q(&boot, dh->helper_bin);
    sb_puts(&boot, " --default-home-guard --start ");
    sb_append_sh_q(&boot, dh->state_file);
    sb_putc(&boot, '\n');
    return sb_take(&boot);
}

static int write_boot_script(const DefaultHome *dh)
{
    char *boot = boot_script(dh);
    int rc = boot ? write_file_durable(dh->boot_sh, boot, strlen(boot), 0700) : -1;
    free(boot);
    return rc;
}

/* 0, or -1 and why in *err */
static int dh_stage(const DefaultHome *dh, const cJSON *s, LangProblem **err)
{
    if (mkdir_p(dh->state_dir, 0700) < 0 || chmod(dh->state_dir, 0700) < 0 || mkdir_p(dh->init_dir, 0755) < 0) {
        *err = sys_problem("Cannot prepare Home recovery folder");
        return -1;
    }
    int linked = 0;
    char target[1080];
    ssize_t n = readlink(dh->init_hook, target, sizeof target - 1);
    if (n >= 0) {
        target[n] = '\0';
        linked = strcmp(target, dh->boot_sh) == 0;
    }
    if (!linked && (n >= 0 || errno != ENOENT)) {
        *err = problem_raw(tn("Home recovery startup path is already in use"));
        return -1;
    }

    const char *failed = NULL;
    if (dhg_copy_self_durable(dh->helper_bin) < 0) failed = "Cannot stage independent Home recovery binary";
    else if (dhg_atomic(dh->state_file, s) < 0) failed = "Cannot write Home recovery state";
    else if (write_boot_script(dh) < 0) failed = "Cannot write Home recovery boot script";
    else if (!linked && symlink(dh->boot_sh, dh->init_hook) < 0) failed = "Cannot link Home recovery boot script";
    else if (dhg_sync_dir(dh->init_dir) < 0) failed = "Cannot save Home recovery boot script";
    if (failed) *err = sys_problem(failed);
    return failed ? -1 : 0;
}

/* boot.sh starts this program's copy, and there is one: an older Home+'s starts guard.js, on the TV's Node */
static int guard_staged(const DefaultHome *dh)
{
    char *want = boot_script(dh), *have = read_file_all(dh->boot_sh, 0, NULL);
    int staged = want && have && strcmp(want, have) == 0 && access(dh->helper_bin, X_OK) == 0;
    free(have);
    free(want);
    return staged;
}

typedef enum {
    GUARD_NONE,
    GUARD_OURS,
    GUARD_SCRIPT /* an older Home+'s: guard.js, on the TV's Node */
} GuardKind;

/* Which guard watches this state, by the process its .ready names: that may be another start-up's, so what runs there
 * now is looked at (on Linux). */
static GuardKind guard_watching(const DefaultHome *dh, const cJSON *s)
{
    char path[1120];
    snprintf(path, sizeof path, "%s.ready", dh->state_file);
    char *raw = read_file_all(path, 4096, NULL);
    cJSON *ready = raw ? cJSON_Parse(raw) : NULL;
    free(raw);
    const cJSON *id = cJSON_GetObjectItemCaseSensitive(ready, "pid");
    pid_t pid = cJSON_IsNumber(id) && id->valueint > 0 ? (pid_t)id->valueint : 0;
    int ours = pid > 0 && dhg_same_transaction(ready, s) && kill(pid, 0) == 0;
    cJSON_Delete(ready);
    if (!ours) return GUARD_NONE;
#ifdef __linux__
    snprintf(path, sizeof path, "/proc/%ld/cmdline", (long)pid);
    size_t len = 0;
    char *cmd = read_file_all(path, 8192, &len); /* (each argument ends with a NUL; none for one that has ended) */
    if (!cmd) return GUARD_NONE;
    const char *args[4] = { "", "", "", "" };
    int n = 0;
    for (size_t i = 0; i < len && n < 4; i += strlen(cmd + i) + 1) args[n++] = cmd + i;
    char script[1080];
    snprintf(script, sizeof script, "%s/guard.js", dh->state_dir);
    GuardKind kind = GUARD_NONE;
    if (strcmp(args[0], dh->helper_bin) == 0 && strcmp(args[1], "--default-home-guard") == 0 &&
        strcmp(args[2], "--watch") == 0 && strcmp(args[3], dh->state_file) == 0) kind = GUARD_OURS;
    else if (strcmp(args[1], script) == 0 && strcmp(args[2], "--watch") == 0 &&
             strcmp(args[3], dh->state_file) == 0) kind = GUARD_SCRIPT;
    free(cmd);
    return kind;
#else
    return GUARD_OURS;
#endif
}

typedef struct {
    DefaultHome *dh;
    pid_t pid;
} GuardEnd;

static void on_guard_end(const cJSON *none, void *arg)
{
    (void)none;
    GuardEnd *g = arg;
    if (!g->dh->closing && waitpid(g->pid, NULL, WNOHANG) == 0) dh_pause(g->dh, 3000, on_guard_end, g);
    else free(g);
}

/* The guard sees within 2 s that its state is over, and ends: this process, its parent, has to take note */
static void reap_guard(DefaultHome *dh)
{
    GuardEnd *g = dh->guard > 0 ? malloc(sizeof *g) : NULL;
    if (!g) return;
    g->dh = dh;
    g->pid = dh->guard;
    dh->guard = 0;
    dh_pause(dh, 3000, on_guard_end, g);
}

typedef struct {
    DefaultHome *dh;
    cJSON *state;
    int64_t until;
    int staged; /* boot.sh starts this program: else it's written once the guard has shown that it runs here */
    StepCb done;
    void *dctx;
} GuardStart;

static void on_guard_poll(const cJSON *none, void *arg)
{
    (void)none;
    GuardStart *op = arg;
    DefaultHome *dh = op->dh;
    if (dh->guard > 0 && waitpid(dh->guard, NULL, WNOHANG) != 0) dh->guard = 0; /* it has ended already */
    GuardKind kind = guard_watching(dh, op->state);
    if (kind != GUARD_OURS && !dh->closing && monotonic_ms() < op->until) {
        dh_pause(dh, 50, on_guard_poll, op);
        return;
    }
    if (kind == GUARD_OURS && !op->staged && write_boot_script(dh) < 0)
        log_msg("default Home recovery: the older Home+'s boot script stays: %s", strerror(errno));
    if (kind == GUARD_SCRIPT) log_msg("default Home recovery: the older Home+'s guard stays");
    if (kind != GUARD_OURS && !op->staged && !dh->closing) (void)unlink(dh->helper_bin);
    StepCb done = op->done;
    void *dctx = op->dctx;
    cJSON_Delete(op->state);
    free(op);
    done(kind != GUARD_NONE, kind != GUARD_NONE ? NULL : problem_raw(tn("Independent Home recovery did not start")), dctx);
}

/* An older Home+'s guard is replaced only by one that runs: until then boot.sh starts the old one, and the old one
 * goes on (two do no harm: each looks before every step whether the state is still to be recovered). */
static void dh_start_guard(DefaultHome *dh, const cJSON *s, StepCb done, void *dctx)
{
    if (dh->start_guard_fn) {
        dh->start_guard_fn(done, dctx, dh->ctx);
        return;
    }
    GuardKind kind = guard_watching(dh, s);
    int staged = guard_staged(dh);
    /* (after an update the copy is still the last Home+'s, and so is a guard that runs: the next start-up's is this one) */
    if (staged && dhg_copy_self_durable(dh->helper_bin) < 0)
        log_msg("default Home recovery: the last Home+'s copy stays: %s", strerror(errno));
    if (kind == GUARD_OURS) {
        done(1, NULL, dctx);
        return;
    }
    const char *failed = NULL;
    GuardStart *op = calloc(1, sizeof *op);
    cJSON *state = cJSON_Duplicate(s, 1);
    char ready[1120];
    snprintf(ready, sizeof ready, "%s.ready", dh->state_file);
    errno = ENOMEM;
    if (!op || !state) failed = "Cannot start Home recovery";
    else if (!staged && dhg_copy_self_durable(dh->helper_bin) < 0) failed = "Cannot stage independent Home recovery binary";
    else if (kind == GUARD_NONE && unlink(ready) < 0 && errno != ENOENT) failed = "Cannot start Home recovery";
    else {
        reap_guard(dh);
        dh->guard = dhg_spawn(dh->helper_bin, "--watch", dh->state_file);
        if (dh->guard < 0) failed = "Cannot start Home recovery";
    }
    if (failed) {
        LangProblem *err = sys_problem(failed);
        free(op);
        cJSON_Delete(state);
        if (kind == GUARD_SCRIPT) {
            log_msg("default Home recovery: the older Home+'s guard stays: %s", err ? problem_message(err) : failed);
            problem_free(err);
            err = NULL;
        }
        done(kind == GUARD_SCRIPT, err, dctx);
        return;
    }
    op->dh = dh;
    op->state = state;
    op->until = monotonic_ms() + 4000;
    op->staged = staged;
    op->done = done;
    op->dctx = dctx;
    on_guard_poll(NULL, op);
}

/* ------------------------------------------------------------------ RestoreOp */

typedef struct {
    DefaultHome *dh;
    cJSON *state;
    const cJSON *before;    /* (in state) */
    const char *stock_home; /* (in state) */
    int explicit_home;
    int step;
    StepCb cb;
    void *ctx;
} RestoreOp;

static void ro_finish(RestoreOp *op, int ok, LangProblem *err)
{
    StepCb cb = op->cb;
    void *ctx = op->ctx;
    cJSON_Delete(op->state);
    free(op);
    cb(ok, err, ctx);
}

static void ro_on_resume(int ok, LangProblem *err, void *arg)
{
    ro_finish(arg, ok, err);
}

static void ro_finalize(RestoreOp *op, const char *result_key)
{
    DefaultHome *dh = op->dh;
    char err[256] = "";
    if (dhg_restore_config(op->state, err, sizeof err) < 0) {
        ro_finish(op, 0, problem_raw(err));
        return;
    }
    js_set(op->state, "active", cJSON_CreateFalse());
    cJSON *res = cJSON_CreateObject();
    cJSON_AddTrueToObject(res, result_key);
    js_set(op->state, "result", res);
    if (dhg_atomic(dh->state_file, op->state) < 0) {
        ro_finish(op, 0, sys_problem("Cannot save restored Home state"));
        return;
    }
    reap_guard(dh);
    if (unlink_hook(dh) < 0) {
        ro_finish(op, 0, sys_problem("Cannot remove Home recovery boot script"));
        return;
    }
    if (dh->resume_fn) dh->resume_fn(ro_on_resume, op, dh->ctx);
    else ro_finish(op, 1, NULL);
}

static void ro_on_luna(const cJSON *r, void *arg)
{
    RestoreOp *op = arg;
    LangProblem *err = NULL;

    if (op->step == 0) {
        /* What the TV's defaults are now */
        cJSON *cur = extract_defaults(r, &err);
        if (!cur) { ro_finish(op, 0, err); return; }
        int same = dhg_home_val_eq(cur, op->before);
        int cur_is_app = home_is(cur, DHG_APP_ID);
        int cur_is_stock = home_is(cur, op->stock_home);
        cJSON_Delete(cur);
        if (same) { ro_finalize(op, "restored"); return; }
        if (!cur_is_app && !(cur_is_stock && !op->explicit_home)) { ro_finalize(op, "preserved"); return; }

        if (op->explicit_home) {
            op->step = 3;
            ask_set_default(op->dh, cJSON_GetObjectItemCaseSensitive(op->before, "home")->valuestring, ro_on_luna, op);
        } else if (cur_is_app) {
            op->step = 1;
            ask_set_default(op->dh, op->stock_home, ro_on_luna, op);
        } else {
            op->step = 2;
            ask_defaults(op->dh, 0, ro_on_luna, op);
        }
        return;
    }

    if (op->step == 1) {
        /* LG Home is the default: now to none of the owner's */
        if (!reply_accepted(r, &err)) { ro_finish(op, 0, err); return; }
        op->step = 2;
        ask_defaults(op->dh, 0, ro_on_luna, op);
        return;
    }

    if (op->step == 2) {
        cJSON *cur = extract_defaults(r, &err);
        if (!cur) { ro_finish(op, 0, err); return; }
        if (dhg_home_val_eq(cur, op->before)) {
            cJSON_Delete(cur);
            ro_finalize(op, "restored");
            return;
        }
        if (!home_is(cur, op->stock_home)) {
            cJSON_Delete(cur);
            ro_finish(op, 0, problem_raw("Home changed during recovery"));
            return;
        }
        const cJSON *bh = cJSON_GetObjectItemCaseSensitive(op->before, "home"); /* null, on some TVs, or none */
        if (bh) js_set(cur, "home", cJSON_Duplicate(bh, 1));
        else cJSON_DeleteItemFromObjectCaseSensitive(cur, "home");
        op->step = 3;
        cJSON *p = cJSON_CreateObject();
        cJSON_AddStringToObject(p, "category", "general");
        cJSON_AddItemToObject(cJSON_AddObjectToObject(p, "settings"), "defaultApps", cur);
        dh_call(op->dh, DH_SETTINGS "setSystemSettings", p, ro_on_luna, op);
        cJSON_Delete(p);
        return;
    }

    if (op->step == 3) {
        if (!reply_accepted(r, &err)) { ro_finish(op, 0, err); return; }
        op->step = 4;
        ask_defaults(op->dh, 0, ro_on_luna, op);
        return;
    }

    /* step 4: is it as it was? */
    cJSON *cur = extract_defaults(r, &err);
    if (!cur) { ro_finish(op, 0, err); return; }
    int ok = dhg_home_val_eq(cur, op->before);
    cJSON_Delete(cur);
    if (ok) ro_finalize(op, "restored");
    else ro_finish(op, 0, problem_raw("Previous Home was not restored"));
}

static void dh_restore(DefaultHome *dh, const cJSON *s, StepCb cb, void *ctx)
{
    RestoreOp *op = calloc(1, sizeof *op);
    if (!op || !(op->state = cJSON_Duplicate(s, 1))) { free(op); cb(0, problem_raw("out of memory"), ctx); return; }
    op->dh = dh;
    op->before = cJSON_GetObjectItemCaseSensitive(op->state, "before");
    op->stock_home = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(op->state, "stockHome"));
    op->explicit_home = dhg_valid_id(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(op->before, "home")));
    op->cb = cb;
    op->ctx = ctx;
    if (!dhg_valid_id(op->stock_home)) { ro_finish(op, 0, problem_raw("Invalid original Home app")); return; }
    ask_defaults(dh, 0, ro_on_luna, op);
}

static void dh_disable_inner(DefaultHome *dh, StepCb cb, void *ctx)
{
    int errn = 0;
    cJSON *s = dhg_load(dh->state_file, &errn);
    if (!s) {
        if (errn != ENOENT) cb(0, problem_raw("Invalid default Home recovery state"), ctx);
        else if (default_home_on(dh)) cb(0, problem_raw(tn("Original Home snapshot is missing; recovery is required")), ctx);
        else cb(1, NULL, ctx);
        return;
    }
    if (cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(s, "active")) || default_home_on(dh)) dh_restore(dh, s, cb, ctx);
    else if (unlink_hook(dh) < 0) cb(0, sys_problem("Cannot remove Home recovery boot script"), ctx);
    else cb(1, NULL, ctx);
    cJSON_Delete(s);
}

/* ------------------------------------------------------------------ Foreground poll helper */

typedef struct {
    DefaultHome *dh;
    char *want;
    int64_t end_ms;
    StepCb cb;
    void *ctx;
} FgPollOp;

static void fg_end(FgPollOp *op, int ok, LangProblem *err)
{
    StepCb cb = op->cb;
    void *ctx = op->ctx;
    free(op->want);
    free(op);
    cb(ok, err, ctx);
}

static void fg_on_reply(const cJSON *r, void *arg);

static void fg_on_pause(const cJSON *none, void *arg)
{
    (void)none;
    FgPollOp *op = arg;
    if (monotonic_ms() < op->end_ms) dh_call(op->dh, DH_MANAGER "getForegroundAppInfo", NULL, fg_on_reply, op);
    else fg_end(op, 0, problem_raw(tn("The TV did not open the requested Home app")));
}

static void fg_on_reply(const cJSON *r, void *arg)
{
    FgPollOp *op = arg;
    LangProblem *err = NULL;
    if (!reply_accepted(r, &err)) { fg_end(op, 0, err); return; }
    const char *app = extract_fg_app(r);
    if (app && strcmp(app, op->want) == 0) fg_end(op, 1, NULL);
    else dh_pause(op->dh, 75, fg_on_pause, op);
}

static void dh_wait_foreground(DefaultHome *dh, const char *want_id, StepCb cb, void *ctx)
{
    FgPollOp *op = calloc(1, sizeof *op);
    if (!op || !(op->want = strdup(want_id))) { free(op); cb(0, problem_raw("out of memory"), ctx); return; }
    op->dh = dh;
    op->end_ms = monotonic_ms() + dh->timeout_ms;
    op->cb = cb;
    op->ctx = ctx;
    dh_call(dh, DH_MANAGER "getForegroundAppInfo", NULL, fg_on_reply, op);
}

/* ------------------------------------------------------------------ Public: status() */

typedef struct StatusWait {
    struct StatusWait *next;
    DefaultHomeStatusCb cb;
    void *ctx;
} StatusWait;

static cJSON *build_status_json(const DefaultHome *dh)
{
    cJSON *cfg = dh_read_cfg(dh);
    cJSON *o = cJSON_CreateObject();
    cJSON_AddBoolToObject(o, "defaultHomeEnabled", cfg_bool_true(cfg, "defaultHomeEnabled"));
    cJSON_AddBoolToObject(o, "defaultHomeAvailable", dh->cap_available);
    cJSON_AddStringToObject(o, "defaultHomeReason", dh->cap_reason ? tr(dh->cap_reason) : "");
    cJSON_AddBoolToObject(o, "startupEnabled", cfg_bool_true(cfg, "startupEnabled"));
    cJSON_Delete(cfg);
    return o;
}

static void on_status_pf(int ok, cJSON *before, const char *stock_home, LangProblem *err, void *arg)
{
    (void)stock_home;
    cJSON_Delete(before);
    DefaultHome *dh = arg;
    dh->cap_valid = 1;
    dh->cap_asking = 0;
    dh->cap_available = ok;
    free(dh->cap_reason);
    dh->cap_reason = err ? strdup(problem_message(err)) : NULL;
    problem_free(err);
    dh->cap_checked_at = clock_now_ms();
    StatusWait *w = dh->cap_waiters;
    dh->cap_waiters = NULL;
    for (StatusWait *x = w; x; x = x->next) {
        cJSON *res = build_status_json(dh);
        x->cb(res, x->ctx);
    }
    while (w) {
        StatusWait *next = w->next;
        free(w);
        w = next;
    }
}

void default_home_status(DefaultHome *dh, DefaultHomeStatusCb cb, void *ctx)
{
    if (!dh) { if (cb) cb(NULL, ctx); return; }
    if (!cb) return;
    /* What the TV can do hardly ever changes, and finding out takes four calls, one after another: the last answer is given
     * at once, and an old one is checked behind (turning it on checks for itself). One that it can't is waited for: it may
     * have been the TV that was slow. */
    int fresh = dh->cap_valid && clock_now_ms() - dh->cap_checked_at <= 30000, known = fresh || (dh->cap_valid && dh->cap_available);
    cJSON *res = known ? build_status_json(dh) : NULL;
    if (!known) {
        StatusWait *w = calloc(1, sizeof *w), **end = &dh->cap_waiters;
        if (!w) { cb(build_status_json(dh), ctx); return; }
        w->cb = cb;
        w->ctx = ctx;
        while (*end) end = &(*end)->next;
        *end = w;
    }
    if (!fresh && !dh->cap_asking) {
        dh->cap_asking = 1;
        dh_preflight(dh, on_status_pf, dh);
    }
    if (known) cb(res, ctx);
}

/* ------------------------------------------------------------------ Public: set_enabled() */

typedef struct {
    DefaultHome *dh;
    int step;
    cJSON *state;     /* the trial's, from when it's staged: a failure undoes it from then on */
    LangProblem *why; /* the failure being undone */
    DefaultHomeCb cb;
    void *ctx;
} EnableOp;

static void en_done(EnableOp *op, int ok, LangProblem *err)
{
    op->dh->busy = 0;
    DefaultHomeCb cb = op->cb;
    void *ctx = op->ctx;
    cJSON_Delete(op->state);
    problem_free(op->why);
    free(op);
    if (cb) cb(ok, err, ctx);
    problem_free(err);
}

static void en_on_rollback(int ok, LangProblem *cerr, void *arg)
{
    EnableOp *op = arg;
    LangProblem *why = op->why;
    op->why = NULL;
    if (!ok) {
        char *both = lang_fmt_dup("%s; independent recovery remains active: %s",
                                  why ? problem_message(why) : "", cerr ? problem_message(cerr) : "");
        LangProblem *p = problem_raw(both ? both : "independent recovery remains active");
        free(both);
        problem_free(why);
        problem_free(cerr);
        why = p;
    }
    en_done(op, 0, why);
}

static void en_fail(EnableOp *op, LangProblem *err)
{
    if (!op->state) { en_done(op, 0, err); return; }
    op->why = err;
    dh_restore(op->dh, op->state, en_on_rollback, op);
}

/* The state as it is now, if it's still a trial under way (the caller deletes it); NULL and why in *err if not */
static cJSON *trial_state(const DefaultHome *dh, const char *over, LangProblem **err)
{
    int errn = 0;
    cJSON *s = dhg_load(dh->state_file, &errn);
    if (s && cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(s, "active"))) return s;
    *err = problem_raw(s || errn == ENOENT ? over : "Invalid default Home recovery state");
    cJSON_Delete(s);
    return NULL;
}

/* A step needs time: with less than 5 s left, the guard could be undoing it at the same moment */
static int in_time(const cJSON *s)
{
    const cJSON *deadline = cJSON_GetObjectItemCaseSensitive(s, "deadline");
    return cJSON_IsNumber(deadline) && (double)clock_now_ms() + 5000 < deadline->valuedouble;
}

static int trial_goes_on(EnableOp *op)
{
    static const char over[] = tn("The Home check exceeded its recovery window");
    LangProblem *err = NULL;
    cJSON *now = trial_state(op->dh, over, &err);
    int ok = now && in_time(op->state);
    if (now && !ok) err = problem_raw(over);
    cJSON_Delete(now);
    if (!ok) en_fail(op, err);
    return ok;
}

static void en_on_luna(const cJSON *r, void *arg);

static void en_on_suspend_done(int ok, LangProblem *err, void *arg)
{
    EnableOp *op = arg;
    if (!ok) { en_fail(op, err); return; }
    /* LG Home first: Home+, in front already, would pass the check without doing anything */
    op->step = 1;
    ask_with(op->dh, DH_MANAGER "launch", "id", cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(op->state, "stockHome")),
             0, en_on_luna, op);
}

static void en_on_guard_started(int ok, LangProblem *err, void *arg)
{
    EnableOp *op = arg;
    if (!ok) { en_fail(op, err); return; }
    if (op->dh->suspend_fn) op->dh->suspend_fn(en_on_suspend_done, op, op->dh->ctx);
    else en_on_suspend_done(1, NULL, op);
}

static void en_on_fg(int ok, LangProblem *err, void *arg)
{
    EnableOp *op = arg;
    if (!ok) { en_fail(op, err); return; }
    if (op->step == 1) { /* LG Home is in front: now Home+ is made the default */
        if (!trial_goes_on(op)) return;
        op->step = 2;
        ask_set_default(op->dh, DHG_APP_ID, en_on_luna, op);
    } else { /* Home+ is, opened as the default: is it still? */
        op->step = 5;
        ask_defaults(op->dh, 0, en_on_luna, op);
    }
}

static void en_on_resume_done(int ok, LangProblem *err, void *arg)
{
    EnableOp *op = arg;
    if (!ok) { en_fail(op, err); return; }
    log_msg("system default Home enabled");
    en_done(op, 1, NULL);
}

/* The check has passed: config.json says so, then the state, which has no deadline from here on */
static void en_confirm(EnableOp *op)
{
    static const char over[] = tn("The compatibility check exceeded its recovery window");
    DefaultHome *dh = op->dh;
    LangProblem *err = NULL;
    cJSON *fresh = trial_state(dh, over, &err);
    int ok = fresh && dhg_same_transaction(fresh, op->state) && in_time(fresh);
    if (fresh && !ok) err = problem_raw(over);
    if (ok) {
        cJSON *next = dh_read_cfg(dh);
        js_set(next, "defaultHomeEnabled", cJSON_CreateTrue());
        js_set(next, "homeOverride", cJSON_CreateTrue());
        js_set(next, "homeMode", cJSON_CreateString("watch"));
        ok = dh_write_cfg(dh, next) == 0;
        if (!ok) err = sys_problem("Cannot write Home+ config");
        cJSON_Delete(next);
    }
    if (ok) {
        js_set(fresh, "deadline", cJSON_CreateNull());
        ok = dhg_atomic(dh->state_file, fresh) == 0;
        if (!ok) err = sys_problem("Cannot confirm Home recovery state");
    }
    cJSON_Delete(fresh);
    if (!ok) { en_fail(op, err); return; }

    if (dh->resume_fn) dh->resume_fn(en_on_resume_done, op, dh->ctx);
    else en_on_resume_done(1, NULL, op);
}

static void en_on_luna(const cJSON *r, void *arg)
{
    EnableOp *op = arg;
    LangProblem *err = NULL;

    if (op->step == 1) { /* LG Home was launched */
        if (!reply_accepted(r, &err)) { en_fail(op, err); return; }
        dh_wait_foreground(op->dh, cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(op->state, "stockHome")), en_on_fg, op);
        return;
    }
    if (op->step == 2) { /* Home+ was made the default: did it take? */
        if (!reply_accepted(r, &err)) { en_fail(op, err); return; }
        op->step = 3;
        ask_defaults(op->dh, 0, en_on_luna, op);
        return;
    }
    if (op->step == 4) { /* the default Home was launched */
        if (!reply_accepted(r, &err)) { en_fail(op, err); return; }
        dh_wait_foreground(op->dh, DHG_APP_ID, en_on_fg, op);
        return;
    }

    /* steps 0 (it was on already), 3 and 5: the TV's defaults */
    cJSON *cur = extract_defaults(r, &err);
    if (!cur) { en_fail(op, err); return; }
    int is_app = home_is(cur, DHG_APP_ID);
    cJSON_Delete(cur);
    if (!is_app) {
        en_fail(op, problem_raw(op->step == 0 ? tn("The default Home app changed outside Home+") :
                                op->step == 3 ? tn("The TV did not retain the default Home setting") :
                                tn("The default Home app changed during the check")));
    } else if (op->step == 0) {
        en_done(op, 1, NULL);
    } else if (op->step == 3) {
        if (!trial_goes_on(op)) return;
        op->step = 4;
        ask_with(op->dh, DH_MANAGER "launchDefaultApp", "category", "home", 0, en_on_luna, op);
    } else {
        en_confirm(op);
    }
}

static void en_on_preflight(int ok, cJSON *before, const char *stock_home, LangProblem *err, void *arg)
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
        en_fail(op, problem_raw("random failed"));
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
    op->state = s;

    if (dh_stage(op->dh, s, &err) < 0) { en_fail(op, err); return; }
    dh_start_guard(op->dh, s, en_on_guard_started, op);
}

static void on_disable_done(int ok, LangProblem *err, void *arg)
{
    en_done(arg, ok, err);
}

/* A second change while one is under way is refused */
static int refuse_busy(const DefaultHome *dh, DefaultHomeCb cb, void *ctx)
{
    if (!dh->busy) return 0;
    LangProblem *p = problem_raw(tn("A Home change is already in progress"));
    if (cb) cb(0, p, ctx);
    problem_free(p);
    return 1;
}

void default_home_set_enabled(DefaultHome *dh, int enabled, DefaultHomeCb cb, void *ctx)
{
    if (!dh) { if (cb) cb(0, NULL, ctx); return; }
    if (refuse_busy(dh, cb, ctx)) return;
    EnableOp *op = calloc(1, sizeof *op);
    if (!op) { if (cb) cb(0, NULL, ctx); return; }
    dh->busy = 1;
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
        en_done(op, 0, problem_raw("Invalid default Home recovery state"));
        return;
    }
    cJSON_Delete(existing);

    if (default_home_on(dh)) {
        op->step = 0;
        ask_defaults(dh, 0, en_on_luna, op);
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

static int wants_direct_home(const DefaultHome *dh)
{
    cJSON *cfg = dh_read_cfg(dh);
    int want = cfg_bool_true(cfg, "defaultHomeEnabled") && cfg_bool_true(cfg, "startupEnabled");
    cJSON_Delete(cfg);
    return want;
}

static void on_power_reason(const cJSON *r, void *arg)
{
    PowerOnOp *op = arg;
    const char *reason = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(r, "reason"));
    /* (network and HDMI wakes belong to the app or the input that asked for them) */
    int ok = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(r, "returnValue")) && reason &&
             (!strcmp(reason, "remoteKey") || !strcmp(reason, "localKey") || !strcmp(reason, "lastPowerOn")) &&
             wants_direct_home(op->dh);
    DefaultHomeBoolCb cb = op->cb;
    void *ctx = op->ctx;
    free(op);
    cb(ok, ctx);
}

void default_home_power_on_home(DefaultHome *dh, DefaultHomeBoolCb cb, void *ctx)
{
    if (!cb) return;
    PowerOnOp *op = dh && wants_direct_home(dh) ? calloc(1, sizeof *op) : NULL;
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
    char *cur_id;     /* the app in front, NULL if none is */
    int ready_blank;  /* none, and the TV is on: Home+ may open */
    LangProblem *why;
    DefaultHomeStartupCb cb;
    void *ctx;
} StartupOp;

static void st_finish(StartupOp *op, int ok, int launched, LangProblem *err)
{
    op->dh->busy = 0;
    DefaultHomeStartupCb cb = op->cb;
    void *ctx = op->ctx;
    free(op->cur_id);
    problem_free(op->why);
    free(op);
    if (cb) cb(ok, launched, err, ctx);
    problem_free(err);
}

static void st_on_disable_after_err(int ok, LangProblem *derr, void *arg)
{
    StartupOp *op = arg;
    LangProblem *err = derr;
    if (ok) {
        err = op->why;
        op->why = NULL;
    }
    st_finish(op, 0, 0, err);
}

/* A TV whose default Home can't be opened gets the one it had */
static void st_fail(StartupOp *op, LangProblem *err)
{
    if (!default_home_on(op->dh)) { st_finish(op, 0, 0, err); return; }
    op->why = err;
    dh_disable_inner(op->dh, st_on_disable_after_err, op);
}

static void st_loop_step(StartupOp *op);

static void st_on_wait(const cJSON *none, void *arg)
{
    (void)none;
    StartupOp *op = arg;
    if (op->dh->closing) { st_finish(op, 0, 0, NULL); return; }
    if (monotonic_ms() < op->end_ms) { st_loop_step(op); return; }
    /* A panel in standby, or still starting, hasn't failed to open Home+: the next power-on can */
    log_msg("startup screen not ready; keeping the confirmed Home setting");
    st_finish(op, 1, 0, NULL);
}

static void st_on_fg_after_launch(int ok, LangProblem *err, void *arg)
{
    StartupOp *op = arg;
    if (ok) st_finish(op, 1, 1, NULL);
    else st_fail(op, err);
}

static void st_on_launch_reply(const cJSON *r, void *arg)
{
    StartupOp *op = arg;
    LangProblem *err = NULL;
    if (!reply_accepted(r, &err)) { st_fail(op, err); return; }
    dh_wait_foreground(op->dh, DHG_APP_ID, st_on_fg_after_launch, op);
}

static void st_evaluate_fg(StartupOp *op)
{
    if (op->cur_id && strcmp(op->cur_id, DHG_APP_ID) == 0) { st_finish(op, 1, 0, NULL); return; }
    int p_on = 1, p_gen = 0;
    dh_power(op->dh, &p_on, &p_gen);
    cJSON *cfg = dh_read_cfg(op->dh);
    int st_en = cfg_bool_true(cfg, "startupEnabled");
    cJSON_Delete(cfg);
    if (!st_en || p_gen != op->power_gen_before) { st_finish(op, 1, 0, NULL); return; }
    if (p_on && (op->ready_blank || is_idle_startup_app(op->cur_id))) {
        cJSON *p = cJSON_CreateObject();
        cJSON_AddStringToObject(p, "id", DHG_APP_ID);
        cJSON_AddStringToObject(cJSON_AddObjectToObject(p, "params"), "source", "homeplus-boot");
        dh_call(op->dh, DH_MANAGER "launch", p, st_on_launch_reply, op);
        cJSON_Delete(p);
        return;
    }
    if (p_on && op->cur_id) { st_finish(op, 1, 0, NULL); return; } /* somebody opened an app while the TV was starting */
    dh_pause(op->dh, 250, st_on_wait, op);
}

static void st_in_front(StartupOp *op, const cJSON *r)
{
    const char *id = extract_fg_app(r);
    free(op->cur_id);
    op->cur_id = id ? strdup(id) : NULL;
}

/* (with LG's own app launch off, there may be no app in front at all: an app opened since the first look stays) */
static void st_on_recheck_fg(const cJSON *r, void *arg)
{
    StartupOp *op = arg;
    if (cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(r, "returnValue"))) {
        st_in_front(op, r);
        op->ready_blank = !op->cur_id && wants_direct_home(op->dh);
    }
    st_evaluate_fg(op);
}

static void st_on_power_state(const cJSON *r, void *arg)
{
    StartupOp *op = arg;
    const char *state = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(r, "state"));
    if (cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(r, "returnValue")) && state && strcmp(state, "Active") == 0 &&
        !js_yes(cJSON_GetObjectItemCaseSensitive(r, "processing"))) {
        dh_inspect(op->dh, DH_MANAGER "getForegroundAppInfo", NULL, st_on_recheck_fg, op);
    } else {
        st_evaluate_fg(op);
    }
}

static void st_on_power_on_home(int should_open, void *arg)
{
    StartupOp *op = arg;
    if (should_open) dh_inspect(op->dh, DH_TVPOWER "getPowerState", NULL, st_on_power_state, op);
    else st_evaluate_fg(op);
}

static void st_on_fg_reply(const cJSON *r, void *arg)
{
    StartupOp *op = arg;
    st_in_front(op, r);
    op->ready_blank = 0;
    if (!op->cur_id) default_home_power_on_home(op->dh, st_on_power_on_home, op);
    else st_evaluate_fg(op);
}

static void st_loop_step(StartupOp *op)
{
    cJSON *cfg = dh_read_cfg(op->dh);
    int st_en = cfg_bool_true(cfg, "startupEnabled");
    cJSON_Delete(cfg);
    if (!st_en) { st_finish(op, 1, 0, NULL); return; }
    dh_call(op->dh, DH_MANAGER "getForegroundAppInfo", NULL, st_on_fg_reply, op);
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
    StartupOp *op = calloc(1, sizeof *op);
    if (!op) { if (cb) cb(0, 0, NULL, ctx); return; }
    dh->busy = 1;
    op->dh = dh;
    op->cb = cb;
    op->ctx = ctx;
    char marker[1100];
    snprintf(marker, sizeof marker, "%s/homeplus-startup-requested", dh->runtime_dir);
    int claimed = tmp_claim(marker);
    if (claimed == 0) { st_finish(op, 1, 0, NULL); return; } /* (once a start-up of the TV: /tmp goes with it) */
    if (claimed < 0) { st_fail(op, sys_problem("Cannot claim startup marker")); return; }
    op->end_ms = monotonic_ms() + dh->startup_timeout_ms;
    int p_on = 1;
    dh_power(dh, &p_on, &op->power_gen_before);
    st_loop_step(op);
}

typedef struct {
    DefaultHome *dh;
    DefaultHomeStartupCb cb;
    void *ctx;
} DelayedStartup;

static void on_recover_before_startup(int ok, const LangProblem *err, void *arg)
{
    DelayedStartup ds = *(DelayedStartup *)arg;
    free(arg);
    if (ok) st_begin(ds.dh, ds.cb, ds.ctx);
    else if (ds.cb) ds.cb(0, 0, err, ds.ctx);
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

static void on_remove_disabled(int ok, LangProblem *err, void *arg)
{
    RemoveOp *op = arg;
    if (ok) {
        static const char *const FILES[] = {
            "state.json", "state.json.ready", "state.json.log", "guard", "guard.js", "boot.sh"
        };
        for (size_t i = 0; i < sizeof FILES / sizeof FILES[0] && !err; i++) {
            char p[1120];
            snprintf(p, sizeof p, "%s/%s", op->dh->state_dir, FILES[i]);
            if (unlink(p) < 0 && errno != ENOENT) err = sys_problem("Cannot remove Home recovery");
        }
        if (!err && rmdir(op->dh->state_dir) < 0 && errno != ENOENT && errno != ENOTEMPTY && errno != EEXIST)
            err = sys_problem("Cannot remove Home recovery");
        ok = !err;
    }
    op->dh->busy = 0;
    DefaultHomeCb cb = op->cb;
    void *ctx = op->ctx;
    free(op);
    if (cb) cb(ok, err, ctx);
    problem_free(err);
}

void default_home_remove(DefaultHome *dh, DefaultHomeCb cb, void *ctx)
{
    if (!dh) { if (cb) cb(1, NULL, ctx); return; }
    if (refuse_busy(dh, cb, ctx)) return;
    RemoveOp *op = calloc(1, sizeof *op);
    if (!op) { if (cb) cb(0, NULL, ctx); return; }
    dh->busy = 1;
    op->dh = dh;
    op->cb = cb;
    op->ctx = ctx;
    dh_disable_inner(dh, on_remove_disabled, op);
}

/* ------------------------------------------------------------------ Public: recover() */

static void finish_recover(DefaultHome *dh, int ok, LangProblem *err)
{
    dh->busy = 0;
    dh->recovering = 0;
    RecoverWaiter *list = dh->rec_waiters;
    dh->rec_waiters = NULL;
    while (list) {
        RecoverWaiter *next = list->next;
        if (list->cb) list->cb(ok, err, list->ctx);
        free(list);
        list = next;
    }
    problem_free(err);
}

static void on_recover_done(int ok, LangProblem *err, void *arg)
{
    finish_recover((DefaultHome *)arg, ok, err);
}

static void wait_for_recovery(DefaultHome *dh, DefaultHomeCb cb, void *ctx)
{
    if (!cb) return;
    RecoverWaiter *w = calloc(1, sizeof *w);
    if (!w) { cb(0, NULL, ctx); return; }
    w->cb = cb;
    w->ctx = ctx;
    RecoverWaiter **p = &dh->rec_waiters;
    while (*p) p = &(*p)->next;
    *p = w;
}

void default_home_recover(DefaultHome *dh, DefaultHomeCb cb, void *ctx)
{
    if (!dh) { if (cb) cb(1, NULL, ctx); return; }
    if (dh->recovering) {
        wait_for_recovery(dh, cb, ctx);
        return;
    }
    if (dh->busy || !dh_is_root(dh)) {
        if (cb) cb(1, NULL, ctx);
        return;
    }
    int errn = 0;
    cJSON *s = dhg_load(dh->state_file, &errn);
    if (!s || !cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(s, "active"))) {
        LangProblem *p = s || errn == ENOENT ? NULL : problem_raw("Invalid default Home recovery state");
        cJSON_Delete(s);
        if (cb) cb(!p, p, ctx);
        problem_free(p);
        return;
    }
    dh->busy = 1;
    dh->recovering = 1;
    wait_for_recovery(dh, cb, ctx);
    if (!cJSON_IsNull(cJSON_GetObjectItemCaseSensitive(s, "deadline")) || !default_home_on(dh))
        dh_restore(dh, s, on_recover_done, dh);
    else
        dh_start_guard(dh, s, on_recover_done, dh);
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
    dh->closing = 1; /* (what's asked from here on is answered with nothing at once: each operation runs to its end) */
    while (dh->waits) {
        Wait *w = dh->waits;
        luna_cancel(w->call);
        wait_over(w, NULL);
    }
    finish_recover(dh, 0, NULL); /* (one whose hook never came back) */
    free(dh->cap_reason);
    free(dh);
}

int default_home_is_busy(const DefaultHome *dh)
{
    return dh ? dh->busy : 0;
}

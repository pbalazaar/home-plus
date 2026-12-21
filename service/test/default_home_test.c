/* Unit & process tests for default_home_guard.c and default_home.c
 * (parity with test/default-home.test.js + test/default-home-process.test.js). */
#include "default_home.h"
#include "default_home_guard.h"
#include "luna_bus.h"
#include "util.h"

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

static int failures;
static int checks;

#define CHECK(cond, ...)                                    \
    do {                                                    \
        checks++;                                           \
        if (!(cond)) {                                      \
            failures++;                                     \
            printf("  FAIL (line %d): ", __LINE__);         \
            printf(__VA_ARGS__);                            \
            printf("\n");                                   \
        }                                                   \
    } while (0)

#define APP DHG_APP_ID
#define LG  "com.webos.app.home"

/* ------------------------------------------------------------------ Mock Fixture */

typedef struct {
    int absent;
    int null_home;
    int unsupported;
    int old_profile;
    int no_category;
    int unreadable;
    int unrooted;
    int denied;
    int ignored;
    int refused_launch;
    int refused_startup;
    int wrong_foreground;
    int other_home;
    int no_guard;
    int bad_rollback;
    int expire_on_final_read;
    int change_account;
    int slow_recovery;
    int startup_timeout_ms;
    int use_real_guard;
} FixFlags;

typedef struct Fix Fix;

typedef void (*BeforeHook)(Fix *f);

struct Fix {
    Loop *loop;
    char dir[256];
    char app[300];
    char runtime[300];
    char init_dir[300];
    char state_dir[300];
    char state_file[340];
    char cfg_file[300];
    FixFlags flags;

    cJSON *defaults;
    cJSON *before;
    cJSON *initial;
    char foreground[160];
    char power_state[64];
    int processing;
    int power_generation;
    char power_reason[64];
    int power_reason_ok;

    int recovering;
    int reads;
    int starts;
    int luna_set_calls;
    int launch_count;
    char launches[16][64];

    BeforeHook before_reason;
    BeforeHook before_fg;

    DefaultHome *dh;
};

static cJSON *fix_read_cfg(void *ctx)
{
    Fix *f = ctx;
    char *raw = read_file_all(f->cfg_file, 1024 * 1024, NULL);
    cJSON *o = raw ? cJSON_Parse(raw) : NULL;
    free(raw);
    return o ? o : cJSON_CreateObject();
}

static int fix_write_cfg(const cJSON *cfg, void *ctx)
{
    Fix *f = ctx;
    char *s = cJSON_PrintUnformatted(cfg);
    if (!s) return -1;
    int rc = write_file_atomic(f->cfg_file, s, strlen(s), 0600);
    free(s);
    return rc;
}

static const char *fix_cfg_path(void *ctx) { return ((Fix *)ctx)->cfg_file; }
static int fix_is_root(void *ctx) { return !((Fix *)ctx)->flags.unrooted; }

static void fix_power(int *on, int *gen, void *ctx)
{
    Fix *f = ctx;
    *on = (strcmp(f->power_state, "Active") == 0 && !f->processing) ? 1 : 0;
    *gen = f->power_generation;
}

static void fix_suspend(DefaultHomeHookDone done, void *dctx, void *ctx)
{
    Fix *f = ctx;
    cJSON *c = fix_read_cfg(f);
    cJSON_DeleteItemFromObjectCaseSensitive(c, "homeOverride");
    cJSON_AddFalseToObject(c, "homeOverride");
    fix_write_cfg(c, f);
    cJSON_Delete(c);
    done(1, NULL, dctx);
}

static void fix_resume(DefaultHomeHookDone done, void *dctx, void *ctx)
{
    (void)ctx;
    done(1, NULL, dctx);
}

typedef struct {
    DefaultHomeHookDone done;
    void *dctx;
    int fail;
} DelayedGuard;

static void on_delayed_guard(Loop *loop, void *arg)
{
    (void)loop;
    DelayedGuard *dg = arg;
    DefaultHomeHookDone done = dg->done;
    void *dctx = dg->dctx;
    int fail = dg->fail;
    free(dg);
    done(!fail, fail ? "Recovery did not start" : NULL, dctx);
}

static void fix_start_guard(DefaultHomeHookDone done, void *dctx, void *ctx)
{
    Fix *f = ctx;
    f->starts++;
    if (f->flags.slow_recovery && f->starts == 2) {
        DelayedGuard *dg = calloc(1, sizeof *dg);
        dg->done = done;
        dg->dctx = dctx;
        dg->fail = f->flags.no_guard;
        loop_timer_add(f->loop, 100, 0, on_delayed_guard, dg);
        return;
    }
    if (f->flags.no_guard) {
        done(0, "Recovery did not start", dctx);
        return;
    }
    done(1, NULL, dctx);
}

typedef struct {
    Fix *f;
    char uri[256];
    char *params;
    LunaCallCb cb;
    void *ctx;
    int cancelled;
} AsyncLunaCall;

static void deliver_luna(Loop *loop, void *arg)
{
    (void)loop;
    AsyncLunaCall *ac = arg;
    Fix *f = ac->f;
    if (ac->cancelled) {
        free(ac->params);
        free(ac);
        return;
    }
    cJSON *p = cJSON_Parse(ac->params ? ac->params : "{}");
    if (!p) p = cJSON_CreateObject();
    const char *slash = strrchr(ac->uri, '/');
    const char *method = slash ? slash + 1 : ac->uri;

    cJSON *r = cJSON_CreateObject();
    if (strcmp(method, "getProfiles") == 0) {
        if (f->flags.old_profile) {
            cJSON_AddFalseToObject(r, "returnValue");
            cJSON_AddStringToObject(r, "errorText", "Service does not exist");
        } else {
            cJSON_AddTrueToObject(r, "returnValue");
            cJSON *profs = cJSON_AddObjectToObject(r, "profiles");
            cJSON *da = cJSON_AddObjectToObject(profs, "defaultApps");
            cJSON_AddBoolToObject(da, "support", !f->flags.unsupported);
            cJSON *cats = cJSON_AddObjectToObject(da, "categories");
            cJSON_AddStringToObject(cats, "home", LG);
        }
    } else if (strcmp(method, "getAppInfo") == 0) {
        const char *id = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(p, "id"));
        cJSON_AddTrueToObject(r, "returnValue");
        cJSON *info = cJSON_AddObjectToObject(r, "appInfo");
        cJSON_AddStringToObject(info, "id", id ? id : "");
        cJSON *cats = cJSON_AddArrayToObject(info, "appCategory");
        if (!(f->flags.no_category && id && strcmp(id, APP) == 0)) {
            cJSON_AddItemToArray(cats, cJSON_CreateString("home"));
        }
    } else if (strcmp(method, "getSystemSettings") == 0) {
        f->reads++;
        cJSON *snap = cJSON_Duplicate(f->defaults, 1);
        if (f->flags.expire_on_final_read && f->reads == 3) {
            cJSON *s = dhg_load(f->state_file, NULL);
            if (s) {
                cJSON_ReplaceItemInObjectCaseSensitive(s, "active", cJSON_CreateFalse());
                dhg_atomic(f->state_file, s);
                cJSON_Delete(s);
            }
            cJSON_DeleteItemFromObjectCaseSensitive(f->defaults, "home");
            cJSON_AddStringToObject(f->defaults, "home", LG);
        }
        if (f->flags.unreadable || (f->recovering && f->flags.bad_rollback)) {
            cJSON_Delete(snap);
            cJSON_AddFalseToObject(r, "returnValue");
        } else {
            cJSON_AddTrueToObject(r, "returnValue");
            cJSON *settings = cJSON_AddObjectToObject(r, "settings");
            cJSON_AddItemToObject(settings, "defaultApps", snap);
        }
    } else if (strcmp(method, "setDefaultApp") == 0) {
        f->luna_set_calls++;
        const char *aid = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(p, "appId"));
        if (f->flags.denied && aid && strcmp(aid, APP) == 0) {
            cJSON_AddFalseToObject(r, "returnValue");
            cJSON_AddStringToObject(r, "errorText", "Denied");
        } else {
            if (!f->flags.ignored && aid) {
                cJSON_DeleteItemFromObjectCaseSensitive(f->defaults, "home");
                cJSON_AddStringToObject(f->defaults, "home", aid);
            }
            cJSON_AddTrueToObject(r, "returnValue");
        }
    } else if (strcmp(method, "setSystemSettings") == 0) {
        f->luna_set_calls++;
        const cJSON *settings = cJSON_GetObjectItemCaseSensitive(p, "settings");
        const cJSON *da = settings ? cJSON_GetObjectItemCaseSensitive(settings, "defaultApps") : NULL;
        if (da) {
            cJSON_Delete(f->defaults);
            f->defaults = cJSON_Duplicate(da, 1);
        }
        cJSON_AddTrueToObject(r, "returnValue");
    } else if (strcmp(method, "launch") == 0) {
        const char *id = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(p, "id"));
        if (f->launch_count < 16) snprintf(f->launches[f->launch_count++], 64, "launch:%s", id ? id : "");
        if (f->flags.refused_startup && id && strcmp(id, APP) == 0) {
            cJSON_AddFalseToObject(r, "returnValue");
            cJSON_AddStringToObject(r, "errorText", "Startup refused");
        } else {
            snprintf(f->foreground, sizeof f->foreground, "%s", id ? id : "");
            cJSON_AddTrueToObject(r, "returnValue");
        }
    } else if (strcmp(method, "getPowerState") == 0) {
        cJSON_AddTrueToObject(r, "returnValue");
        cJSON_AddStringToObject(r, "state", f->power_state);
        cJSON_AddBoolToObject(r, "processing", f->processing);
    } else if (strcmp(method, "getPowerOnReason") == 0) {
        if (f->before_reason) {
            BeforeHook h = f->before_reason;
            f->before_reason = NULL;
            h(f);
        }
        cJSON_AddBoolToObject(r, "returnValue", f->power_reason_ok);
        cJSON_AddStringToObject(r, "reason", f->power_reason);
    } else if (strcmp(method, "getForegroundAppInfo") == 0) {
        if (f->before_fg) {
            BeforeHook h = f->before_fg;
            f->before_fg = NULL;
            h(f);
        }
        cJSON_AddTrueToObject(r, "returnValue");
        cJSON_AddStringToObject(r, "appId", f->foreground);
    } else if (strcmp(method, "launchDefaultApp") == 0) {
        const char *cat = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(p, "category"));
        if (f->launch_count < 16) snprintf(f->launches[f->launch_count++], 64, "launchDefault:%s", cat ? cat : "");
        if (f->flags.bad_rollback) {
            f->recovering = 1;
            cJSON_AddFalseToObject(r, "returnValue");
            cJSON_AddStringToObject(r, "errorText", "Launch failed");
        } else if (f->flags.refused_launch) {
            cJSON_AddFalseToObject(r, "returnValue");
            cJSON_AddStringToObject(r, "errorText", "Launch failed");
        } else {
            if (!f->flags.wrong_foreground) {
                const char *h = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(f->defaults, "home"));
                snprintf(f->foreground, sizeof f->foreground, "%s", h ? h : LG);
            }
            if (f->flags.other_home) {
                cJSON_DeleteItemFromObjectCaseSensitive(f->defaults, "home");
                cJSON_AddStringToObject(f->defaults, "home", "another.home");
            }
            if (f->flags.change_account) {
                cJSON *c = fix_read_cfg(f);
                cJSON *acct = cJSON_GetObjectItemCaseSensitive(c, "account");
                cJSON *prefs = cJSON_GetObjectItemCaseSensitive(c, "prefs");
                cJSON_ReplaceItemInObjectCaseSensitive(acct, "token", cJSON_CreateString("new"));
                cJSON_ReplaceItemInObjectCaseSensitive(prefs, "brightness", cJSON_CreateNumber(60));
                fix_write_cfg(c, f);
                cJSON_Delete(c);
            }
            cJSON_AddTrueToObject(r, "returnValue");
        }
    } else {
        cJSON_AddFalseToObject(r, "returnValue");
        cJSON_AddStringToObject(r, "errorText", "unexpected uri");
    }

    cJSON_Delete(p);
    LunaCallCb cb = ac->cb;
    void *ctx = ac->ctx;
    free(ac->params);
    free(ac);
    if (cb) cb(r, ctx);
    cJSON_Delete(r);
}

static uint64_t next_call_id = 1;

static LunaCallId fix_luna_call(const char *uri, const char *params, int timeout_ms,
                                LunaCallCb cb, void *ctx, void *hctx)
{
    (void)timeout_ms;
    Fix *f = hctx;
    AsyncLunaCall *ac = calloc(1, sizeof *ac);
    ac->f = f;
    snprintf(ac->uri, sizeof ac->uri, "%s", uri);
    ac->params = params ? strdup(params) : strdup("{}");
    ac->cb = cb;
    ac->ctx = ctx;
    loop_timer_add(f->loop, 0, 0, deliver_luna, ac);
    return next_call_id++;
}

static Fix *fix_new(const FixFlags *flags)
{
    Fix *f = calloc(1, sizeof *f);
    if (flags) f->flags = *flags;
    f->loop = loop_new();
    snprintf(f->dir, sizeof f->dir, "/tmp/homeplus-dh-test-XXXXXX");
    if (!mkdtemp(f->dir)) return NULL;
    snprintf(f->app, sizeof f->app, "%s/app", f->dir);
    snprintf(f->runtime, sizeof f->runtime, "%s/runtime", f->dir);
    snprintf(f->init_dir, sizeof f->init_dir, "%s/init.d", f->dir);
    snprintf(f->state_dir, sizeof f->state_dir, "%s/guard", f->dir);
    snprintf(f->state_file, sizeof f->state_file, "%s/guard/state.json", f->dir);
    snprintf(f->cfg_file, sizeof f->cfg_file, "%s/config.json", f->dir);

    mkdir_p(f->app, 0755);
    mkdir_p(f->runtime, 0755);
    char p[360];
    snprintf(p, sizeof p, "%s/appinfo.json", f->app);
    const char *info = "{\"id\":\"com.github.pbalazaar.homeplus\",\"appCategory\":[\"home\"]}";
    write_file_atomic(p, info, strlen(info), 0644);
    snprintf(p, sizeof p, "%s/homeplus", f->app);
    write_file_atomic(p, "native fixture", 14, 0755);

    f->initial = cJSON_Parse("{\"account\":{\"token\":\"keep\"},\"prefs\":{\"brightness\":80},\"homeMode\":\"watch\",\"homeOverride\":false}");
    fix_write_cfg(f->initial, f);

    f->defaults = cJSON_CreateObject();
    cJSON_AddStringToObject(f->defaults, "browser", "browser");
    if (f->flags.null_home) cJSON_AddNullToObject(f->defaults, "home");
    else if (!f->flags.absent) cJSON_AddStringToObject(f->defaults, "home", LG);
    f->before = cJSON_Duplicate(f->defaults, 1);

    snprintf(f->foreground, sizeof f->foreground, "%s", APP);
    snprintf(f->power_state, sizeof f->power_state, "Active");
    snprintf(f->power_reason, sizeof f->power_reason, "remoteKey");
    f->power_reason_ok = 1;

    LunaTestHooks hooks = { .call = fix_luna_call, .hook_ctx = f };
    luna_set_test_hooks(&hooks);

    DefaultHomeOpts opts = {
        .loop = f->loop,
        .app_dir = f->app,
        .init_dir = f->init_dir,
        .state_dir = f->state_dir,
        .runtime_dir = f->runtime,
        .timeout_ms = 100,
        .startup_timeout_ms = f->flags.startup_timeout_ms > 0 ? f->flags.startup_timeout_ms : 2000,
        .power_fn = fix_power,
        .suspend_fn = fix_suspend,
        .resume_fn = fix_resume,
        .start_guard_fn = f->flags.use_real_guard ? NULL : fix_start_guard,
        .read_config_fn = fix_read_cfg,
        .write_config_fn = fix_write_cfg,
        .config_path_fn = fix_cfg_path,
        .is_root_fn = fix_is_root,
        .ctx = f
    };
    f->dh = default_home_new(&opts);
    return f;
}

static void fix_free(Fix *f)
{
    if (!f) return;
    luna_set_test_hooks(NULL);
    default_home_free(f->dh);
    loop_free(f->loop);
    cJSON_Delete(f->defaults);
    cJSON_Delete(f->before);
    cJSON_Delete(f->initial);
    rm_rf(f->dir);
    free(f);
}

/* ------------------------------------------------------------------ Sync wait helpers */

typedef struct {
    Loop *loop;
    int done;
    int ok;
    int launched;
    int bool_val;
    char err[512];
    cJSON *status;
} CallResult;

static void on_dh_cb(int ok, const LangProblem *err, void *ctx)
{
    CallResult *r = ctx;
    r->done = 1;
    r->ok = ok;
    snprintf(r->err, sizeof r->err, "%s", err ? problem_message(err) : "");
}

static void on_dh_status_cb(cJSON *st, void *ctx)
{
    CallResult *r = ctx;
    r->done = 1;
    r->status = st;
}

static void on_dh_bool_cb(int val, void *ctx)
{
    CallResult *r = ctx;
    r->done = 1;
    r->bool_val = val;
}

static void on_dh_startup_cb(int ok, int launched, const LangProblem *err, void *ctx)
{
    CallResult *r = ctx;
    r->done = 1;
    r->ok = ok;
    r->launched = launched;
    snprintf(r->err, sizeof r->err, "%s", err ? problem_message(err) : "");
}

static void run_until_done(Loop *loop, const int *done, int max_ms)
{
    int64_t end = monotonic_ms() + max_ms;
    while (!*done && monotonic_ms() < end) {
        int64_t rem = end - monotonic_ms();
        loop_step(loop, rem > 50 ? 50 : (int)(rem > 0 ? rem : 1));
    }
}

static CallResult sync_set_enabled(Fix *f, int en)
{
    CallResult r = { .loop = f->loop };
    default_home_set_enabled(f->dh, en, on_dh_cb, &r);
    run_until_done(f->loop, &r.done, 5000);
    return r;
}

static CallResult sync_status(Fix *f)
{
    CallResult r = { .loop = f->loop };
    default_home_status(f->dh, on_dh_status_cb, &r);
    run_until_done(f->loop, &r.done, 5000);
    return r;
}

static CallResult sync_power_on_home(Fix *f)
{
    CallResult r = { .loop = f->loop };
    default_home_power_on_home(f->dh, on_dh_bool_cb, &r);
    run_until_done(f->loop, &r.done, 5000);
    return r;
}

static CallResult sync_startup(Fix *f)
{
    CallResult r = { .loop = f->loop };
    default_home_startup(f->dh, on_dh_startup_cb, &r);
    run_until_done(f->loop, &r.done, 5000);
    return r;
}

static CallResult sync_remove(Fix *f)
{
    CallResult r = { .loop = f->loop };
    default_home_remove(f->dh, on_dh_cb, &r);
    run_until_done(f->loop, &r.done, 5000);
    return r;
}

static CallResult sync_recover(Fix *f)
{
    CallResult r = { .loop = f->loop };
    default_home_recover(f->dh, on_dh_cb, &r);
    run_until_done(f->loop, &r.done, 5000);
    return r;
}

static void set_startup_enabled(Fix *f, int en)
{
    cJSON *c = fix_read_cfg(f);
    cJSON_DeleteItemFromObjectCaseSensitive(c, "startupEnabled");
    cJSON_AddBoolToObject(c, "startupEnabled", en);
    fix_write_cfg(c, f);
    cJSON_Delete(c);
}

static int json_equal(const cJSON *a, const cJSON *b)
{
    return cJSON_Compare(a, b, 1) != 0;
}

/* ------------------------------------------------------------------ Guard unit tests */

static void test_guard_helpers(void)
{
    CHECK(dhg_valid_id("com.webos.app.home") == 1, "valid id");
    CHECK(dhg_valid_id("a_b-c.1") == 1, "valid id chars");
    CHECK(dhg_valid_id("") == 0, "empty id invalid");
    CHECK(dhg_valid_id("bad id") == 0, "space id invalid");
    CHECK(dhg_valid_id("bad/id") == 0, "slash id invalid");

    cJSON *absent = cJSON_Parse("{\"browser\":\"b\"}");
    cJSON *nullh = cJSON_Parse("{\"home\":null,\"browser\":\"b\"}");
    cJSON *strh = cJSON_Parse("{\"home\":\"com.webos.app.home\"}");
    cJSON *badh = cJSON_Parse("{\"home\":123}");
    CHECK(dhg_valid_home_obj(absent) == 1, "absent valid");
    CHECK(dhg_valid_home_obj(nullh) == 1, "null valid");
    CHECK(dhg_valid_home_obj(strh) == 1, "string valid");
    CHECK(dhg_valid_home_obj(badh) == 0, "number home invalid");

    CHECK(dhg_home_val_eq(absent, nullh) == 0, "absent != null");
    CHECK(dhg_home_val_eq(nullh, nullh) == 1, "null == null");
    CHECK(dhg_home_val_eq(absent, absent) == 1, "absent == absent");
    CHECK(dhg_home_val_eq(strh, nullh) == 0, "str != null");
    cJSON_Delete(absent); cJSON_Delete(nullh); cJSON_Delete(strh); cJSON_Delete(badh);

    /* dhg_load & dhg_restore_config */
    char dir[] = "/tmp/homeplus-dhg-unit-XXXXXX";
    CHECK(mkdtemp(dir) != NULL, "mkdtemp");
    char cfgp[300], statep[300];
    snprintf(cfgp, sizeof cfgp, "%s/config.json", dir);
    snprintf(statep, sizeof statep, "%s/state.json", dir);

    cJSON *bad_state = cJSON_Parse("{\"version\":2}");
    CHECK(dhg_atomic(statep, bad_state) == 0, "atomic write bad state");
    int errn = 0;
    CHECK(dhg_load(statep, &errn) == NULL && errn == EINVAL, "invalid state rejected");
    cJSON_Delete(bad_state);

    cJSON *cfg = cJSON_Parse("{\"defaultHomeEnabled\":true,\"homeMode\":\"watch\",\"homeOverride\":true,\"account\":\"keep\"}");
    dhg_atomic(cfgp, cfg);
    cJSON_Delete(cfg);

    cJSON *st = cJSON_CreateObject();
    cJSON_AddNumberToObject(st, "version", 1);
    cJSON_AddTrueToObject(st, "active");
    cJSON_AddNullToObject(st, "deadline");
    cJSON_AddStringToObject(st, "transaction", "tx1");
    cJSON_AddStringToObject(st, "stockHome", LG);
    cJSON_AddStringToObject(st, "applicationDir", "/tmp/app");
    cJSON_AddStringToObject(st, "configPath", cfgp);
    cJSON *prev = cJSON_AddObjectToObject(st, "previous");
    cJSON_AddStringToObject(prev, "homeMode", "redirect");
    cJSON_AddFalseToObject(prev, "homeOverride");
    cJSON_AddObjectToObject(st, "before");
    CHECK(dhg_atomic(statep, st) == 0, "atomic write valid state");
    cJSON *loaded = dhg_load(statep, &errn);
    CHECK(loaded != NULL, "valid state loads");

    char err[128] = "";
    CHECK(dhg_restore_config(loaded, err, sizeof err) == 0, "restore config ok: %s", err);
    char *raw = read_file_all(cfgp, 4096, NULL);
    cJSON *after = cJSON_Parse(raw);
    free(raw);
    CHECK(cJSON_GetObjectItemCaseSensitive(after, "defaultHomeEnabled") == NULL, "dhe removed");
    CHECK(strcmp(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(after, "homeMode")), "redirect") == 0, "homeMode restored");
    CHECK(cJSON_IsFalse(cJSON_GetObjectItemCaseSensitive(after, "homeOverride")), "homeOverride restored");
    CHECK(strcmp(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(after, "account")), "keep") == 0, "unrelated preserved");
    cJSON_Delete(after);
    cJSON_Delete(loaded);
    cJSON_Delete(st);
    rm_rf(dir);
}

/* ------------------------------------------------------------------ DefaultHome unit tests */

static void test_unsupported_preflights(void)
{
    FixFlags cases[] = {
        { .unsupported = 1 },
        { .old_profile = 1 },
        { .no_category = 1 },
        { .unreadable = 1 },
        { .unrooted = 1 }
    };
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        Fix *f = fix_new(&cases[i]);
        CallResult st = sync_status(f);
        CHECK(st.done && st.status && cJSON_IsFalse(cJSON_GetObjectItemCaseSensitive(st.status, "defaultHomeAvailable")),
              "preflight case %zu unavailable", i);
        cJSON_Delete(st.status);

        CallResult en = sync_set_enabled(f, 1);
        CHECK(en.done && !en.ok, "preflight case %zu setEnabled rejected", i);
        CHECK(json_equal(f->defaults, f->before), "preflight case %zu defaults untouched", i);
        cJSON *cfg = fix_read_cfg(f);
        CHECK(json_equal(cfg, f->initial), "preflight case %zu config untouched", i);
        cJSON_Delete(cfg);
        CHECK(f->luna_set_calls == 0, "preflight case %zu zero writes", i);
        fix_free(f);
    }
}

static void test_failed_trials_restore_snapshot(void)
{
    FixFlags cases[] = {
        { .denied = 1 },
        { .ignored = 1 },
        { .refused_launch = 1 },
        { .wrong_foreground = 1 },
        { .no_guard = 1 },
        { .null_home = 1, .refused_launch = 1 }
    };
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        Fix *f = fix_new(&cases[i]);
        CallResult en = sync_set_enabled(f, 1);
        CHECK(en.done && !en.ok, "failed trial %zu rejected", i);
        if (cases[i].refused_launch) {
            CHECK(strstr(en.err, "Launch failed") != NULL, "refused_launch err: %s", en.err);
        }
        CHECK(json_equal(f->defaults, f->before), "failed trial %zu defaults restored", i);
        cJSON *cfg = fix_read_cfg(f);
        CHECK(json_equal(cfg, f->initial), "failed trial %zu config restored", i);
        cJSON_Delete(cfg);
        cJSON *st = dhg_load(f->state_file, NULL);
        CHECK(st != NULL && cJSON_IsFalse(cJSON_GetObjectItemCaseSensitive(st, "active")),
              "failed trial %zu state inactive", i);
        cJSON_Delete(st);
        fix_free(f);
    }
}

static void test_successful_trial_and_disable(void)
{
    FixFlags cases[] = {
        { .absent = 1, .change_account = 1 },
        { .null_home = 1, .change_account = 1 }
    };
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        Fix *f = fix_new(&cases[i]);
        CallResult st = sync_status(f);
        CHECK(st.done && cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(st.status, "defaultHomeAvailable")),
              "trial %zu available", i);
        cJSON_Delete(st.status);

        CallResult en = sync_set_enabled(f, 1);
        CHECK(en.done && en.ok, "trial %zu enable ok: %s", i, en.err);
        CHECK(strcmp(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(f->defaults, "home")), APP) == 0,
              "trial %zu defaults.home == APP", i);

        cJSON *s = dhg_load(f->state_file, NULL);
        CHECK(s && cJSON_IsNull(cJSON_GetObjectItemCaseSensitive(s, "deadline")), "deadline null");
        CHECK(s && json_equal(cJSON_GetObjectItemCaseSensitive(s, "before"), f->before), "before saved");
        cJSON_Delete(s);

        cJSON *cfg = fix_read_cfg(f);
        CHECK(strcmp(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(
                         cJSON_GetObjectItemCaseSensitive(cfg, "account"), "token")), "new") == 0, "account kept");
        CHECK(cJSON_GetNumberValue(cJSON_GetObjectItemCaseSensitive(
                  cJSON_GetObjectItemCaseSensitive(cfg, "prefs"), "brightness")) == 60, "prefs kept");
        cJSON_Delete(cfg);

        CHECK(f->launch_count >= 2 &&
              strcmp(f->launches[0], "launch:" LG) == 0 &&
              strcmp(f->launches[1], "launchDefault:home") == 0, "launch order");

        /* Change browser default while active, then disable -> browser preserved */
        cJSON_ReplaceItemInObjectCaseSensitive(f->defaults, "browser", cJSON_CreateString("new.browser"));
        CallResult dis = sync_set_enabled(f, 0);
        CHECK(dis.done && dis.ok, "trial %zu disable ok: %s", i, dis.err);

        cJSON *want = cJSON_Duplicate(f->before, 1);
        cJSON_ReplaceItemInObjectCaseSensitive(want, "browser", cJSON_CreateString("new.browser"));
        CHECK(json_equal(f->defaults, want), "trial %zu restored with new.browser", i);
        cJSON_Delete(want);

        cfg = fix_read_cfg(f);
        CHECK(cJSON_IsFalse(cJSON_GetObjectItemCaseSensitive(cfg, "homeOverride")), "homeOverride false");
        CHECK(strcmp(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(
                         cJSON_GetObjectItemCaseSensitive(cfg, "account"), "token")), "new") == 0, "account preserved");
        cJSON_Delete(cfg);
        fix_free(f);
    }
}

static void test_other_home_and_bad_rollback_and_expire(void)
{
    /* otherHome preserved */
    {
        FixFlags fl = { .other_home = 1 };
        Fix *f = fix_new(&fl);
        CallResult r = sync_set_enabled(f, 1);
        CHECK(r.done && !r.ok && strstr(r.err, "changed") != NULL, "otherHome error: %s", r.err);
        CHECK(strcmp(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(f->defaults, "home")), "another.home") == 0,
              "another.home preserved");
        cJSON *cfg = fix_read_cfg(f);
        CHECK(json_equal(cfg, f->initial), "otherHome config restored");
        cJSON_Delete(cfg);
        fix_free(f);
    }

    /* badRollback leaves active=true */
    {
        FixFlags fl = { .bad_rollback = 1 };
        Fix *f = fix_new(&fl);
        CallResult r = sync_set_enabled(f, 1);
        CHECK(r.done && !r.ok && strstr(r.err, "independent recovery remains active") != NULL,
              "badRollback error: %s", r.err);
        cJSON *s = dhg_load(f->state_file, NULL);
        CHECK(s && cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(s, "active")), "still active");
        cJSON_Delete(s);
        CHECK(strcmp(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(f->defaults, "home")), APP) == 0,
              "defaults still APP");
        fix_free(f);
    }

    /* expireOnFinalRead cannot promote stale trial */
    {
        FixFlags fl = { .expire_on_final_read = 1 };
        Fix *f = fix_new(&fl);
        CallResult r = sync_set_enabled(f, 1);
        CHECK(r.done && !r.ok && strstr(r.err, "recovery window") != NULL, "expire error: %s", r.err);
        cJSON *s = dhg_load(f->state_file, NULL);
        CHECK(s && cJSON_IsFalse(cJSON_GetObjectItemCaseSensitive(s, "active")), "expired inactive");
        cJSON_Delete(s);
        CHECK(json_equal(f->defaults, f->before), "expired defaults restored");
        cJSON *cfg = fix_read_cfg(f);
        CHECK(json_equal(cfg, f->initial), "expired config restored");
        cJSON_Delete(cfg);
        fix_free(f);
    }
}

static void test_recover_and_remove_busy(void)
{
    /* recover retains confirmed default, rolls back interrupted trial */
    {
        Fix *f = fix_new(NULL);
        CallResult en = sync_set_enabled(f, 1);
        CHECK(en.done && en.ok, "enable ok");
        cJSON *orig = dhg_load(f->state_file, NULL);
        char orig_tx[64];
        snprintf(orig_tx, sizeof orig_tx, "%s", cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(orig, "transaction")));
        cJSON_Delete(orig);

        CallResult rec = sync_recover(f);
        CHECK(rec.done && rec.ok, "recover confirmed ok");
        CHECK(f->starts == 2, "guard restarted on confirmed default");
        cJSON *cur = dhg_load(f->state_file, NULL);
        CHECK(cJSON_IsNull(cJSON_GetObjectItemCaseSensitive(cur, "deadline")), "still confirmed");
        CHECK(strcmp(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(cur, "transaction")), orig_tx) == 0, "same tx");
        cJSON_ReplaceItemInObjectCaseSensitive(cur, "deadline", cJSON_CreateNumber((double)(clock_now_ms() + 30000)));
        dhg_atomic(f->state_file, cur);
        cJSON_Delete(cur);

        rec = sync_recover(f);
        CHECK(rec.done && rec.ok, "recover pending ok");
        cur = dhg_load(f->state_file, NULL);
        CHECK(cJSON_IsFalse(cJSON_GetObjectItemCaseSensitive(cur, "active")), "interrupted rolled back");
        cJSON_Delete(cur);
        CHECK(json_equal(f->defaults, f->before), "defaults restored");
        cJSON *cfg = fix_read_cfg(f);
        CHECK(json_equal(cfg, f->initial), "config restored");
        cJSON_Delete(cfg);
        fix_free(f);
    }

    /* removal rejected while setEnabled in flight, succeeds after */
    {
        Fix *f = fix_new(NULL);
        CallResult en = { .loop = f->loop };
        CallResult rm_busy = { .loop = f->loop };
        default_home_set_enabled(f->dh, 1, on_dh_cb, &en);
        CHECK(default_home_is_busy(f->dh) == 1, "busy while enabling");
        default_home_remove(f->dh, on_dh_cb, &rm_busy);
        CHECK(rm_busy.done && !rm_busy.ok && strstr(rm_busy.err, "already in progress") != NULL,
              "remove busy rejected: %s", rm_busy.err);
        run_until_done(f->loop, &en.done, 5000);
        CHECK(en.done && en.ok, "enabling completed");

        CallResult rm = sync_remove(f);
        CHECK(rm.done && rm.ok, "remove ok");
        CHECK(json_equal(f->defaults, f->before), "remove restored defaults");
        CHECK(access(f->state_file, F_OK) != 0, "state.json deleted");
        fix_free(f);
    }
}

typedef struct {
    int count;
    int target;
    Loop *loop;
    int rec_ok;
    int st_ok;
    int st_launched;
} DualWait;

static void on_dual_rec(int ok, const LangProblem *err, void *ctx)
{
    (void)err;
    DualWait *dw = ctx;
    dw->rec_ok = ok;
    dw->count++;
}

static void on_dual_st(int ok, int launched, const LangProblem *err, void *ctx)
{
    (void)err;
    DualWait *dw = ctx;
    dw->st_ok = ok;
    dw->st_launched = launched;
    dw->count++;
}

static void bh_disable_startup(Fix *f) { set_startup_enabled(f, 0); }
static void bh_open_netflix(Fix *f) { snprintf(f->foreground, sizeof f->foreground, "netflix"); }

static void bh_fg_cancel_idle(Fix *f)
{
    set_startup_enabled(f, 0);
    snprintf(f->foreground, sizeof f->foreground, "com.webos.app.livetv");
}

static void bh_reason_arm_fg_cancel(Fix *f)
{
    f->before_fg = bh_fg_cancel_idle;
}

static void bh_fg_power_down_blank(Fix *f)
{
    snprintf(f->power_state, sizeof f->power_state, "Active Standby");
    f->power_generation = 1;
    f->foreground[0] = '\0';
}

static void bh_fg_power_down_livetv(Fix *f)
{
    snprintf(f->power_state, sizeof f->power_state, "Active Standby");
    f->power_generation = 1;
    snprintf(f->foreground, sizeof f->foreground, "com.webos.app.livetv");
}

static void bh_fg_rewoke_blank(Fix *f)
{
    snprintf(f->power_state, sizeof f->power_state, "Active");
    f->power_generation = 1;
    f->foreground[0] = '\0';
}

static void bh_arm_pd_blank(Fix *f) { f->before_fg = bh_fg_power_down_blank; }
static void bh_arm_pd_livetv(Fix *f) { f->before_fg = bh_fg_power_down_livetv; }
static void bh_arm_rewoke(Fix *f) { f->before_fg = bh_fg_rewoke_blank; }

static void on_wake_panel(Loop *loop, void *arg)
{
    (void)loop;
    Fix *f = arg;
    snprintf(f->power_state, sizeof f->power_state, "Active");
}

static void test_startup_and_power_reasons(void)
{
    /* 1. startup waits for delayed recovery */
    {
        FixFlags fl = { .slow_recovery = 1 };
        Fix *f = fix_new(&fl);
        CallResult en = sync_set_enabled(f, 1);
        CHECK(en.done && en.ok, "enable ok");
        set_startup_enabled(f, 1);
        snprintf(f->foreground, sizeof f->foreground, "com.webos.app.livetv");
        DualWait dw = { .target = 2, .loop = f->loop };
        default_home_recover(f->dh, on_dual_rec, &dw);
        default_home_startup(f->dh, on_dual_st, &dw);
        int64_t end = monotonic_ms() + 5000;
        while (dw.count < dw.target && monotonic_ms() < end) {
            loop_step(f->loop, 50);
        }
        CHECK(dw.rec_ok == 1 && dw.st_ok == 1 && dw.st_launched == 1, "delayed startup launched");
        CHECK(strcmp(f->foreground, APP) == 0, "APP in front after delayed startup");
        fix_free(f);
    }

    /* 2. startup failure restores active default */
    {
        FixFlags fl = { .refused_startup = 1 };
        Fix *f = fix_new(&fl);
        sync_set_enabled(f, 1);
        set_startup_enabled(f, 1);
        snprintf(f->foreground, sizeof f->foreground, "com.webos.app.livetv");
        CallResult st = sync_startup(f);
        CHECK(st.done && !st.ok && strstr(st.err, "Startup refused") != NULL, "startup refused: %s", st.err);
        CHECK(json_equal(f->defaults, f->before), "startup failure restored defaults");
        cJSON *s = dhg_load(f->state_file, NULL);
        CHECK(s && cJSON_IsFalse(cJSON_GetObjectItemCaseSensitive(s, "active")), "state inactive");
        cJSON_Delete(s);
        cJSON *cfg = fix_read_cfg(f);
        CHECK(cJSON_GetObjectItemCaseSensitive(cfg, "defaultHomeEnabled") == NULL, "dhe cleared");
        CHECK(cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(cfg, "startupEnabled")), "startupEnabled kept");
        cJSON_Delete(cfg);
        fix_free(f);
    }

    /* 3. startup screen timeout preserves confirmed default */
    {
        FixFlags fl = { .startup_timeout_ms = 200 };
        Fix *f = fix_new(&fl);
        sync_set_enabled(f, 1);
        set_startup_enabled(f, 1);
        f->foreground[0] = '\0';
        snprintf(f->power_state, sizeof f->power_state, "Standby");
        CallResult st = sync_startup(f);
        CHECK(st.done && st.ok && st.launched == 0, "timeout keeps default");
        cJSON *s = dhg_load(f->state_file, NULL);
        CHECK(s && cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(s, "active")) &&
              cJSON_IsNull(cJSON_GetObjectItemCaseSensitive(s, "deadline")), "confirmed state preserved");
        cJSON_Delete(s);
        snprintf(f->power_state, sizeof f->power_state, "Active");
        CallResult ph = sync_power_on_home(f);
        CHECK(ph.done && ph.bool_val == 1, "powerOnHome true after wake");
        fix_free(f);
    }

    /* 4. startup independent of takeover, skips netflix, launches on hdmi2 once */
    {
        Fix *f = fix_new(NULL);
        CallResult st = sync_startup(f);
        CHECK(st.done && st.ok && st.launched == 0, "disabled startup noop");
        set_startup_enabled(f, 1);
        snprintf(f->foreground, sizeof f->foreground, "netflix");
        st = sync_startup(f);
        CHECK(st.done && st.ok && st.launched == 0 && strcmp(f->foreground, "netflix") == 0, "does not steal netflix");

        char marker[360];
        snprintf(marker, sizeof marker, "%s/homeplus-startup-requested", f->runtime);
        unlink(marker);
        snprintf(f->foreground, sizeof f->foreground, "com.webos.app.hdmi2");
        st = sync_startup(f);
        CHECK(st.done && st.ok && st.launched == 1 && strcmp(f->foreground, APP) == 0, "launches on hdmi2");
        st = sync_startup(f);
        CHECK(st.done && st.ok && st.launched == 0, "second startup skipped once claimed");
        fix_free(f);
    }

    /* 5. blank screen opens Home+ directly when defaultHomeEnabled + remoteKey */
    {
        Fix *f = fix_new(NULL);
        sync_set_enabled(f, 1);
        set_startup_enabled(f, 1);
        f->foreground[0] = '\0';
        CallResult st = sync_startup(f);
        CHECK(st.done && st.ok && st.launched == 1 && strcmp(f->foreground, APP) == 0, "blank startup launches");
        fix_free(f);
    }

    /* 6. all 6 power-on reasons + mid-lookup toggle off */
    {
        static const char *const REASONS[] = {
            "remoteKey", "localKey", "lastPowerOn", "wakeOnWiFi", "hdmiCec", "unknown"
        };
        for (int i = 0; i < 6; i++) {
            Fix *f = fix_new(NULL);
            cJSON *cfg = fix_read_cfg(f);
            cJSON_AddTrueToObject(cfg, "defaultHomeEnabled");
            cJSON_AddTrueToObject(cfg, "startupEnabled");
            fix_write_cfg(cfg, f);
            cJSON_Delete(cfg);
            snprintf(f->power_reason, sizeof f->power_reason, "%s", REASONS[i]);
            CallResult ph = sync_power_on_home(f);
            int want = (i < 3);
            CHECK(ph.done && ph.bool_val == want, "reason %s -> %d (want %d)", REASONS[i], ph.bool_val, want);
            fix_free(f);
        }

        Fix *f = fix_new(NULL);
        cJSON *cfg = fix_read_cfg(f);
        cJSON_AddTrueToObject(cfg, "defaultHomeEnabled");
        cJSON_AddTrueToObject(cfg, "startupEnabled");
        fix_write_cfg(cfg, f);
        cJSON_Delete(cfg);
        f->before_reason = bh_disable_startup;
        CallResult ph = sync_power_on_home(f);
        CHECK(ph.done && ph.bool_val == 0, "toggle off mid-reason cancels direct Home");
        fix_free(f);
    }

    /* 7. app opened mid-blank-check, Startup Off mid-fg, power-down / generation change */
    {
        Fix *f = fix_new(NULL);
        sync_set_enabled(f, 1);
        set_startup_enabled(f, 1);
        f->foreground[0] = '\0';
        f->before_reason = bh_open_netflix;
        CallResult st = sync_startup(f);
        CHECK(st.done && st.ok && st.launched == 0 && strcmp(f->foreground, "netflix") == 0, "netflix stays in front");
        fix_free(f);
    }
    {
        Fix *f = fix_new(NULL);
        sync_set_enabled(f, 1);
        set_startup_enabled(f, 1);
        f->foreground[0] = '\0';
        f->before_reason = bh_reason_arm_fg_cancel;
        CallResult st = sync_startup(f);
        CHECK(st.done && st.ok && st.launched == 0 && strcmp(f->foreground, "com.webos.app.livetv") == 0,
              "startup off mid-fg cancels idle");
        fix_free(f);
    }
    {
        BeforeHook hooks[3] = { bh_arm_pd_blank, bh_arm_pd_livetv, bh_arm_rewoke };
        for (int i = 0; i < 3; i++) {
            Fix *f = fix_new(NULL);
            sync_set_enabled(f, 1);
            set_startup_enabled(f, 1);
            f->foreground[0] = '\0';
            f->before_reason = hooks[i];
            CallResult st = sync_startup(f);
            CHECK(st.done && st.ok && st.launched == 0, "power-down/rewoke case %d cancels", i);
            fix_free(f);
        }
    }

    /* 8. blank boot waits for Active */
    {
        Fix *f = fix_new(NULL);
        sync_set_enabled(f, 1);
        set_startup_enabled(f, 1);
        f->foreground[0] = '\0';
        snprintf(f->power_state, sizeof f->power_state, "Active Standby");
        loop_timer_add(f->loop, 200, 0, on_wake_panel, f);
        CallResult st = sync_startup(f);
        CHECK(st.done && st.ok && st.launched == 1 && strcmp(f->foreground, APP) == 0, "waited for Active");
        fix_free(f);
    }

    /* 9. symlink marker replacement */
    {
        Fix *f = fix_new(NULL);
        set_startup_enabled(f, 1);
        snprintf(f->foreground, sizeof f->foreground, "com.webos.app.hdmi2");
        char marker[360], dangling[360];
        snprintf(marker, sizeof marker, "%s/homeplus-startup-requested", f->runtime);
        snprintf(dangling, sizeof dangling, "%s/does-not-exist", f->dir);
        CHECK(symlink(dangling, marker) == 0, "create dangling symlink");
        CallResult st = sync_startup(f);
        CHECK(st.done && st.ok && st.launched == 1 && strcmp(f->foreground, APP) == 0, "replaced symlink marker");
        struct stat stbuf;
        CHECK(lstat(marker, &stbuf) == 0 && S_ISREG(stbuf.st_mode), "marker is now regular file");
        st = sync_startup(f);
        CHECK(st.done && st.ok && st.launched == 0, "second startup skipped");
        fix_free(f);
    }
}

/* ------------------------------------------------------------------ Real Guard Process & FD Isolation Test */

static void test_real_guard_process_and_fd_isolation(void)
{
    char dir[] = "/tmp/homeplus-dhg-proc-XXXXXX";
    CHECK(mkdtemp(dir) != NULL, "mkdtemp proc");
    char app[300], cfgp[300], statep[300], readyp[320], helper[300], fake_luna[300], model_file[300];
    snprintf(app, sizeof app, "%s/app", dir);
    snprintf(cfgp, sizeof cfgp, "%s/config.json", dir);
    snprintf(statep, sizeof statep, "%s/state.json", dir);
    snprintf(readyp, sizeof readyp, "%s/state.json.ready", dir);
    snprintf(helper, sizeof helper, "%s/guard", dir);
    snprintf(fake_luna, sizeof fake_luna, "%s/fake-luna.sh", dir);
    snprintf(model_file, sizeof model_file, "%s/home.val", dir);

    mkdir_p(app, 0755);
    char p[360];
    snprintf(p, sizeof p, "%s/appinfo.json", app);
    const char *info = "{\"id\":\"com.github.pbalazaar.homeplus\",\"appCategory\":[\"home\"]}";
    write_file_atomic(p, info, strlen(info), 0644);
    snprintf(p, sizeof p, "%s/homeplus", app);
    write_file_atomic(p, "native", 6, 0755);

    CHECK(dhg_copy_self_durable(helper) == 0, "dhg_copy_self_durable ok");

    /* Pure /bin/sh fake luna-send using model_file ("APP", "LG", or "NULL") */
    write_file_atomic(model_file, "APP", 3, 0600);
    char script_body[2048];
    snprintf(script_body, sizeof script_body,
             "#!/bin/sh\n"
             "MF='%s'\n"
             "uri=\"$5\"\n"
             "params=\"$6\"\n"
             "case \"$uri\" in\n"
             "  *getAppInfo) echo '{\"returnValue\":true,\"appInfo\":{\"id\":\"com.webos.app.home\"}}' ;;\n"
             "  *getSystemSettings)\n"
             "    v=$(cat \"$MF\" 2>/dev/null)\n"
             "    if [ \"$v\" = 'APP' ]; then echo '{\"returnValue\":true,\"settings\":{\"defaultApps\":{\"home\":\"com.github.pbalazaar.homeplus\",\"browser\":\"kept\"}}}'\n"
             "    elif [ \"$v\" = 'LG' ]; then echo '{\"returnValue\":true,\"settings\":{\"defaultApps\":{\"home\":\"com.webos.app.home\",\"browser\":\"kept\"}}}'\n"
             "    elif [ \"$v\" = 'NULL' ]; then echo '{\"returnValue\":true,\"settings\":{\"defaultApps\":{\"home\":null,\"browser\":\"kept\"}}}'\n"
             "    else echo '{\"returnValue\":true,\"settings\":{\"defaultApps\":{\"browser\":\"kept\"}}}'\n"
             "    fi ;;\n"
             "  *setDefaultApp)\n"
             "    case \"$params\" in\n"
             "      *com.webos.app.home*) printf 'LG' > \"$MF\" ;;\n"
             "      *) printf 'APP' > \"$MF\" ;;\n"
             "    esac\n"
             "    echo '{\"returnValue\":true}' ;;\n"
             "  *setSystemSettings)\n"
             "    case \"$params\" in\n"
             "      *'\"home\":null'*) printf 'NULL' > \"$MF\" ;;\n"
             "      *) printf 'ABSENT' > \"$MF\" ;;\n"
             "    esac\n"
             "    echo '{\"returnValue\":true}' ;;\n"
             "  *) echo '{\"returnValue\":false}' ;;\n"
             "esac\n", model_file);
    CHECK(write_file_atomic(fake_luna, script_body, strlen(script_body), 0755) == 0, "write fake luna");
    setenv("HOMEPLUS_RECOVERY_LUNA", fake_luna, 1);

    /* Config + expired trial state -> --restore via dhg_spawn with non-CLOEXEC socketpair FD! */
    cJSON *cfg = cJSON_Parse("{\"defaultHomeEnabled\":true,\"homeOverride\":true,\"homeMode\":\"watch\",\"account\":\"keep\"}");
    dhg_atomic(cfgp, cfg);
    cJSON_Delete(cfg);

    cJSON *st = cJSON_CreateObject();
    cJSON_AddNumberToObject(st, "version", 1);
    cJSON_AddTrueToObject(st, "active");
    cJSON_AddNumberToObject(st, "deadline", (double)(clock_now_ms() - 1000));
    cJSON_AddStringToObject(st, "transaction", "tx-proc-1");
    cJSON_AddStringToObject(st, "stockHome", LG);
    cJSON_AddStringToObject(st, "applicationDir", app);
    cJSON_AddStringToObject(st, "configPath", cfgp);
    cJSON *prev = cJSON_AddObjectToObject(st, "previous");
    cJSON_AddStringToObject(prev, "homeMode", "watch");
    cJSON_AddFalseToObject(prev, "homeOverride");
    cJSON *before = cJSON_AddObjectToObject(st, "before");
    cJSON_AddNullToObject(before, "home");
    dhg_atomic(statep, st);
    cJSON_Delete(st);

    /* Open a non-CLOEXEC pipe & dup it to high FD (64) to prove dhg_spawn closes it! */
    int sv[2];
    CHECK(pipe(sv) == 0, "pipe for FD isolation");
    int high_fd = dup2(sv[1], 64);
    close(sv[1]);
    CHECK(high_fd == 64, "dup2 to fd 64");

    /* Spawn --watch on an already-expired state so it writes .ready, then restores! */
    pid_t pid = dhg_spawn(helper, "--watch", statep);
    CHECK(pid > 0, "dhg_spawn returned pid %ld", (long)pid);

    /* Close our write end (fd 64): if child closed fd 64 properly, read(sv[0]) hits EOF immediately! */
    close(high_fd);
    int flags = fcntl(sv[0], F_GETFL, 0);
    fcntl(sv[0], F_SETFL, flags | O_NONBLOCK);
    int eof_seen = 0;
    for (int i = 0; i < 60; i++) {
        char buf[16];
        ssize_t n = read(sv[0], buf, sizeof buf);
        if (n == 0) { eof_seen = 1; break; }
        usleep(50 * 1000);
    }
    close(sv[0]);
    CHECK(eof_seen == 1, "guard closed inherited non-CLOEXEC high FD 64");

    /* Wait for guard to finish restoring and exit */
    int status = 0;
    int restored = 0;
    for (int i = 0; i < 160; i++) {
        pid_t w = waitpid(pid, &status, WNOHANG);
        if (w == pid) { restored = 1; break; }
        usleep(50 * 1000);
    }
    if (!restored) {
        kill(pid, SIGTERM);
        waitpid(pid, &status, 0);
    }
    CHECK(restored == 1 && WIFEXITED(status) && WEXITSTATUS(status) == 0,
          "guard exited 0 after restore (restored=%d status=%d)", restored, status);

    cJSON *after_st = dhg_load(statep, NULL);
    CHECK(after_st && cJSON_IsFalse(cJSON_GetObjectItemCaseSensitive(after_st, "active")), "state marked inactive");
    cJSON_Delete(after_st);

    char *mv = read_file_all(model_file, 64, NULL);
    CHECK(mv && strcmp(mv, "NULL") == 0, "mock luna restored home=null (got %s)", mv ? mv : "NULL");
    free(mv);

    char *craw = read_file_all(cfgp, 4096, NULL);
    cJSON *acfg = cJSON_Parse(craw);
    free(craw);
    CHECK(acfg && cJSON_GetObjectItemCaseSensitive(acfg, "defaultHomeEnabled") == NULL, "dhe removed from config");
    CHECK(acfg && cJSON_IsFalse(cJSON_GetObjectItemCaseSensitive(acfg, "homeOverride")), "homeOverride restored");
    CHECK(acfg && strcmp(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(acfg, "account")), "keep") == 0,
          "unrelated account kept");
    cJSON_Delete(acfg);

    unsetenv("HOMEPLUS_RECOVERY_LUNA");
    rm_rf(dir);
}

int main(int argc, char **argv)
{
    if (argc >= 2 && strcmp(argv[1], "--default-home-guard") == 0) {
        return default_home_guard_main(argc, argv);
    }

    test_guard_helpers();
    test_unsupported_preflights();
    test_failed_trials_restore_snapshot();
    test_successful_trial_and_disable();
    test_other_home_and_bad_rollback_and_expire();
    test_recover_and_remove_busy();
    test_startup_and_power_reasons();
    test_real_guard_process_and_fd_isolation();

    if (failures) {
        printf("default_home_test: %d FAILED (%d checks)\n", failures, checks);
        return 1;
    }
    printf("default_home_test: ok (%d checks)\n", checks);
    return 0;
}

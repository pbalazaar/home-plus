/* default_home.c, against a TV made up here, and default_home_guard.c as the process it is on the TV. This program
 * is that guard's too, and the luna-send it asks: see main(). */
#include "default_home.h"
#include "default_home_guard.h"
#include "js.h"
#include "luna_bus.h"
#include "util.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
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
#define OLD_GUARD "/usr/bin/node" /* what this program is called as an older version's guard */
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
    int refuse_call; /* the call that can't be made: the first is 1 */
    int at_once;     /* the bus answers before the call returns */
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
    int calls;
    struct AsyncLunaCall *under_way;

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
    done(!fail, fail ? problem_raw("Recovery did not start") : NULL, dctx);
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
        done(0, problem_raw("Recovery did not start"), dctx);
        return;
    }
    done(1, NULL, dctx);
}

typedef struct AsyncLunaCall {
    Fix *f;
    char uri[256];
    char *params;
    LunaCallCb cb;
    void *ctx;
    LunaCallId id;
    LoopTimerId timer;
    struct AsyncLunaCall *next;
} AsyncLunaCall;

static void take_out(AsyncLunaCall *ac)
{
    AsyncLunaCall **p = &ac->f->under_way;
    while (*p && *p != ac) p = &(*p)->next;
    if (*p) *p = ac->next;
}

static void deliver_luna(Loop *loop, void *arg)
{
    (void)loop;
    AsyncLunaCall *ac = arg;
    Fix *f = ac->f;
    take_out(ac);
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
    if (++f->calls == f->flags.refuse_call) return 0;
    AsyncLunaCall *ac = calloc(1, sizeof *ac);
    ac->f = f;
    snprintf(ac->uri, sizeof ac->uri, "%s", uri);
    ac->params = params ? strdup(params) : strdup("{}");
    ac->cb = cb;
    ac->ctx = ctx;
    LunaCallId id = ac->id = next_call_id++;
    if (f->flags.at_once) {
        deliver_luna(f->loop, ac);
        return id;
    }
    ac->next = f->under_way;
    f->under_way = ac;
    ac->timer = loop_timer_add(f->loop, 0, 0, deliver_luna, ac);
    return id;
}

static void fix_luna_cancel(uint64_t id, void *hctx)
{
    Fix *f = hctx;
    AsyncLunaCall *ac = f->under_way;
    while (ac && ac->id != id) ac = ac->next;
    if (!ac) return;
    take_out(ac);
    loop_timer_cancel(f->loop, ac->timer);
    free(ac->params);
    free(ac);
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

    LunaTestHooks hooks = { .call = fix_luna_call, .cancel = fix_luna_cancel, .hook_ctx = f };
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
        .start_guard_fn = fix_start_guard,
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
    default_home_free(f->dh);
    luna_set_test_hooks(NULL);
    CHECK(!f->under_way, "no call is left waiting");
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
    int done; /* how often it was called back */
    int ok;
    int launched;
    int bool_val;
    char err[512];
    cJSON *status;
} CallResult;

static void on_dh_cb(int ok, const LangProblem *err, void *ctx)
{
    CallResult *r = ctx;
    r->done++;
    r->ok = ok;
    snprintf(r->err, sizeof r->err, "%s", err ? problem_message(err) : "");
}

static void on_dh_status_cb(cJSON *st, void *ctx)
{
    CallResult *r = ctx;
    r->done++;
    r->status = st;
}

static void on_dh_bool_cb(int val, void *ctx)
{
    CallResult *r = ctx;
    r->done++;
    r->bool_val = val;
}

static void on_dh_startup_cb(int ok, int launched, const LangProblem *err, void *ctx)
{
    CallResult *r = ctx;
    r->done++;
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

static int home_is_ours(const Fix *f)
{
    const char *home = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(f->defaults, "home"));
    return home && strcmp(home, APP) == 0;
}

/* config.json says Home+ is the default Home app, and still has what isn't Home's */
static int config_is_ours(Fix *f)
{
    cJSON *cfg = fix_read_cfg(f);
    int ours = cJSON_IsTrue(js_get(cfg, "defaultHomeEnabled")) && strcmp(js_str(js_get(cfg, "account"), "token"), "keep") == 0;
    cJSON_Delete(cfg);
    return ours;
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
        const char *why = js_str(st.status, "defaultHomeReason"); /* (said in Settings: Home+'s words, not luna's) */
        if (cases[i].unsupported || cases[i].old_profile)
            CHECK(!strcmp(why, "This TV has not reported support for a default Home app"), "preflight case %zu says: %s", i, why);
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

static int64_t later_ms;
static int64_t later_clock(void) { return 1766700000000LL + later_ms; }

/* What the TV can do is given at once from the last answer, and checked behind; who asks at the same time waits for one check */
static void test_status_known(void)
{
    Fix *f = fix_new(NULL);
    later_ms = 0;
    util_set_clock_fn(later_clock);
    CallResult a = { .loop = f->loop }, b = { .loop = f->loop };
    default_home_status(f->dh, on_dh_status_cb, &a);
    default_home_status(f->dh, on_dh_status_cb, &b);
    run_until_done(f->loop, &b.done, 5000);
    int once = f->calls;
    CHECK(a.done == 1 && b.done == 1 && once == 4, "the first two wait, for one check: %d calls", once);
    cJSON_Delete(a.status), cJSON_Delete(b.status);
    later_ms = 40000;
    f->flags.no_category = 1; /* (it can't any more) */
    a = b = (CallResult){ .loop = f->loop };
    default_home_status(f->dh, on_dh_status_cb, &a);
    default_home_status(f->dh, on_dh_status_cb, &b);
    CHECK(a.done == 1 && b.done == 1 && cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(a.status, "defaultHomeAvailable")), "later: the last answer, at once");
    cJSON_Delete(a.status), cJSON_Delete(b.status);
    for (int i = 0; i < 40; i++) loop_step(f->loop, 5);
    CHECK(f->calls == once + 2, "checked once behind it: %d calls", f->calls - once);
    a = sync_status(f);
    CHECK(cJSON_IsFalse(cJSON_GetObjectItemCaseSensitive(a.status, "defaultHomeAvailable")), "and the next one has that");
    cJSON_Delete(a.status);
    later_ms = 80000;
    f->flags.no_category = 0;
    a = (CallResult){ .loop = f->loop };
    default_home_status(f->dh, on_dh_status_cb, &a);
    CHECK(!a.done, "that it can't isn't given again: it's asked");
    run_until_done(f->loop, &a.done, 5000);
    CHECK(cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(a.status, "defaultHomeAvailable")), "and it can");
    cJSON_Delete(a.status);
    util_set_clock_fn(NULL);
    fix_free(f);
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
        CHECK(config_is_ours(f), "config kept");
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
        cJSON *on = dhg_load(f->state_file, NULL);
        CHECK(cJSON_IsTrue(js_get(on, "active")), "its state is there");
        cJSON_Delete(on);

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
static void bh_standby(Fix *f) { snprintf(f->power_state, sizeof f->power_state, "Active Standby"); }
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
        CHECK(cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(cfg, "startupEnabled")) &&
              strcmp(js_str(js_get(cfg, "account"), "token"), "keep") == 0, "startupEnabled and the rest kept");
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
        CHECK(home_is_ours(f) && config_is_ours(f), "Home+ is still the default");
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
        /* (LG's own home screens: webOS 4.5 and 5 start with the second) */
        static const char *const HOMES[] = { LG, "com.webos.app.fullhome" };
        for (int i = 0; i < 2; i++) {
            unlink(marker);
            snprintf(f->foreground, sizeof f->foreground, "%s", HOMES[i]);
            st = sync_startup(f);
            CHECK(st.done && st.ok && st.launched == 1 && strcmp(f->foreground, APP) == 0, "launches on %s", HOMES[i]);
        }
        cJSON *cfg = fix_read_cfg(f);
        CHECK(cJSON_IsFalse(js_get(cfg, "homeOverride")), "the Home button's as it was");
        cJSON_Delete(cfg);
        fix_free(f);
    }

    /* 5. blank screen opens Home+ directly when defaultHomeEnabled + remoteKey */
    {
        Fix *f = fix_new(NULL);
        sync_set_enabled(f, 1);
        set_startup_enabled(f, 1);
        f->foreground[0] = '\0';
        CallResult st = sync_startup(f);
        CHECK(st.done && st.ok && st.launched == 1 && strcmp(f->foreground, APP) == 0 && config_is_ours(f), "blank startup launches");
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
            set_startup_enabled(f, 0);
            ph = sync_power_on_home(f);
            CHECK(ph.done && ph.bool_val == 0, "%s: not with Open Home+ at Startup off", REASONS[i]);
            set_startup_enabled(f, 1);
            cfg = fix_read_cfg(f);
            js_set(cfg, "defaultHomeEnabled", cJSON_CreateFalse());
            fix_write_cfg(cfg, f);
            cJSON_Delete(cfg);
            ph = sync_power_on_home(f);
            CHECK(ph.done && ph.bool_val == 0, "%s: nor with another default Home", REASONS[i]);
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
        const char *front[3] = { "", "com.webos.app.livetv", "" };
        for (int i = 0; i < 3; i++) {
            Fix *f = fix_new(NULL);
            sync_set_enabled(f, 1);
            set_startup_enabled(f, 1);
            f->foreground[0] = '\0';
            f->before_reason = hooks[i];
            CallResult st = sync_startup(f);
            CHECK(st.done && st.ok && st.launched == 0 && strcmp(f->foreground, front[i]) == 0, "power-down/rewoke case %d cancels", i);
            fix_free(f);
        }
    }

    /* the TV goes off while it's asked why it came on: not a blank screen to open Home+ on */
    {
        Fix *f = fix_new(NULL);
        sync_set_enabled(f, 1);
        set_startup_enabled(f, 1);
        f->foreground[0] = '\0';
        f->before_reason = bh_standby;
        CallResult st = { .loop = f->loop };
        default_home_startup(f->dh, on_dh_startup_cb, &st);
        int64_t end = monotonic_ms() + 100;
        while (monotonic_ms() < end) loop_step(f->loop, 10);
        CHECK(!f->before_reason && !st.done && f->foreground[0] == '\0', "nothing opens on a TV in standby");
        set_startup_enabled(f, 0);
        run_until_done(f->loop, &st.done, 5000);
        CHECK(st.done == 1 && st.ok && st.launched == 0, "and it gives up once startup is off");
        fix_free(f);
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

/* ------------------------------------------------------------------ a bus that fails, a service that ends */

static int home_untouched(Fix *f)
{
    cJSON *cfg = fix_read_cfg(f);
    int same = json_equal(f->defaults, f->before) && json_equal(cfg, f->initial);
    cJSON_Delete(cfg);
    return same;
}

/* Whichever call can't be made, or is answered at once: one callback, nothing left changed, and the next try works */
static void test_each_call_refused(void)
{
    int n = 1;
    for (;; n++) {
        FixFlags fl = { .null_home = 1, .refuse_call = n };
        Fix *f = fix_new(&fl);
        CallResult r = sync_set_enabled(f, 1);
        int reached = f->calls >= n;
        CHECK(r.done == 1 && !default_home_is_busy(f->dh), "enabling without call %d: called back %d times", n, r.done);
        if (reached) {
            CHECK(!r.ok && r.err[0], "enabling without call %d fails", n);
            CHECK(home_untouched(f), "enabling without call %d puts things back", n);
            f->flags.refuse_call = 0;
            r = sync_set_enabled(f, 1);
        }
        CHECK(r.ok && home_is_ours(f), "the try after call %d: %s", n, r.err);

        f->calls = 0;
        f->flags.refuse_call = n;
        CallResult off = sync_set_enabled(f, 0);
        int off_reached = f->calls >= n;
        CHECK(off.done == 1 && !default_home_is_busy(f->dh), "disabling without call %d: called back %d times", n, off.done);
        if (off_reached) {
            CHECK(!off.ok && off.err[0], "disabling without call %d fails", n);
            f->flags.refuse_call = 0;
            off = sync_set_enabled(f, 0);
        }
        CHECK(off.ok && home_untouched(f), "disabling after call %d: %s", n, off.err);
        fix_free(f);
        if (!reached && !off_reached) break;
    }
    CHECK(n > 10, "every call was refused once (%d)", n);

    for (n = 1; n < 6; n++) {
        FixFlags fl = { .refuse_call = n };
        Fix *f = fix_new(&fl);
        CallResult st = sync_status(f);
        CHECK(st.done == 1 && st.status, "the status without call %d", n);
        CHECK(cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(st.status, "defaultHomeAvailable")) == (n > 4), "is it available without call %d", n);
        if (n == 1) CHECK(strcmp(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(st.status, "defaultHomeReason")),
                                 "The TV did not answer its Home compatibility check") == 0, "and why not");
        cJSON_Delete(st.status);
        fix_free(f);
    }

    FixFlags at_once = { .absent = 1, .at_once = 1 };
    Fix *f = fix_new(&at_once);
    CallResult on = sync_set_enabled(f, 1);
    CHECK(on.done == 1 && on.ok && home_is_ours(f), "answers that come at once: %s", on.err);
    CallResult off = sync_set_enabled(f, 0);
    CHECK(off.done == 1 && off.ok && home_untouched(f), "and off again: %s", off.err);
    fix_free(f);
}

/* The service ends with something under way: whoever waits is called back, once */
static void test_freed_under_way(void)
{
    for (int what = 0; what < 7; what++) {
        for (int steps = 0, ended = 0; !ended && steps < 60; steps++) {
            Fix *f = fix_new(NULL);
            CallResult r = { .loop = f->loop }, second = { .loop = f->loop };
            if (what >= 2) {
                sync_set_enabled(f, 1);
                set_startup_enabled(f, 1);
            }
            if (what == 0) default_home_status(f->dh, on_dh_status_cb, &r);
            else if (what == 1) default_home_set_enabled(f->dh, 1, on_dh_cb, &r);
            else if (what == 2) default_home_set_enabled(f->dh, 0, on_dh_cb, &r);
            else if (what == 3) default_home_power_on_home(f->dh, on_dh_bool_cb, &r);
            else if (what == 4) {
                snprintf(f->foreground, sizeof f->foreground, "%s", steps % 2 ? LG : "");
                default_home_startup(f->dh, on_dh_startup_cb, &r);
            } else if (what == 5) default_home_remove(f->dh, on_dh_cb, &r);
            else {
                cJSON *s = dhg_load(f->state_file, NULL);
                cJSON_ReplaceItemInObjectCaseSensitive(s, "deadline", cJSON_CreateNumber((double)clock_now_ms()));
                dhg_atomic(f->state_file, s);
                cJSON_Delete(s);
                default_home_recover(f->dh, on_dh_cb, &r);
                default_home_startup(f->dh, on_dh_startup_cb, &second);
            }
            for (int i = 0; i < steps && !r.done; i++) loop_step(f->loop, 100);
            ended = r.done && steps > 0;
            default_home_free(f->dh);
            f->dh = NULL;
            CHECK(r.done == 1, "request %d, freed after %d steps: called back %d times", what, steps, r.done);
            CHECK(what != 6 || second.done == 1, "startup, freed %d steps into the recovery it waits for: called back %d times", steps, second.done);
            cJSON_Delete(r.status);
            fix_free(f);
        }
    }
}

/* Files that aren't Home+'s, or can't be changed */
static void test_files_in_the_way(void)
{
    {
        Fix *f = fix_new(NULL);
        char hook[360], other[360], target[400];
        snprintf(hook, sizeof hook, "%s/00-homeplus-default-home", f->init_dir);
        snprintf(other, sizeof other, "%s/somebody-elses", f->dir);
        mkdir_p(f->init_dir, 0755);
        CHECK(symlink(other, hook) == 0, "another's start-up script");
        CallResult r = sync_set_enabled(f, 1);
        CHECK(!r.ok && strcmp(r.err, "Home recovery startup path is already in use") == 0, "a start-up script that's another's: %s", r.err);
        ssize_t n = readlink(hook, target, sizeof target - 1);
        target[n > 0 ? n : 0] = '\0';
        CHECK(strcmp(target, other) == 0, "it's left alone");
        CHECK(home_untouched(f) && f->starts == 0, "nothing is tried");
        cJSON *s = dhg_load(f->state_file, NULL);
        CHECK(s && cJSON_IsFalse(cJSON_GetObjectItemCaseSensitive(s, "active")), "and nothing is left to undo");
        cJSON_Delete(s);
        fix_free(f);
    }
    {
        Fix *f = fix_new(NULL);
        mkdir_p(f->state_dir, 0700);
        write_file_atomic(f->state_file, "{", 1, 0600);
        CallResult r = sync_set_enabled(f, 1);
        CHECK(!r.ok && strcmp(r.err, "Invalid default Home recovery state") == 0, "a state that can't be read: %s", r.err);
        r = sync_recover(f);
        CHECK(!r.ok && strcmp(r.err, "Invalid default Home recovery state") == 0, "isn't recovered: %s", r.err);
        char *raw = read_file_all(f->state_file, 0, NULL);
        CHECK(raw && strcmp(raw, "{") == 0 && home_untouched(f), "nor written over");
        free(raw);
        fix_free(f);
    }
    {
        Fix *f = fix_new(NULL);
        sync_set_enabled(f, 1);
        char log[360];
        snprintf(log, sizeof log, "%s.log", f->state_file);
        mkdir_p(log, 0700); /* (a folder isn't unlinked) */
        CallResult r = sync_remove(f);
        CHECK(r.done == 1 && !r.ok && strncmp(r.err, "Cannot remove Home recovery: ", 29) == 0, "a file that stays: %s", r.err);
        CHECK(home_untouched(f) && !default_home_is_busy(f->dh), "but Home is as it was");
        rmdir(log);
        r = sync_remove(f);
        CHECK(r.done == 1 && r.ok && access(f->state_dir, F_OK) != 0, "and removed the next time: %s", r.err);
        fix_free(f);
    }
    { /* startup can't open Home+, and what was there before can't be put back either: that's the one to report */
        FixFlags fl = { .refused_startup = 1 };
        Fix *f = fix_new(&fl);
        sync_set_enabled(f, 1);
        set_startup_enabled(f, 1);
        unlink(f->state_file);
        snprintf(f->foreground, sizeof f->foreground, "%s", LG);
        CallResult r = sync_startup(f);
        CHECK(r.done == 1 && !r.ok && strcmp(r.err, "Original Home snapshot is missing; recovery is required") == 0, "startup's own failure to undo: %s", r.err);
        CHECK(!default_home_is_busy(f->dh), "over");
        fix_free(f);
    }
}

/* ------------------------------------------------------------------ the guard, as a process */

#define LONG_MS 60000 /* longer than anything here takes, on a computer with a lot else to do too */
#define UNTIL(cond, ms) do { int64_t end_ = monotonic_ms() + (ms); while (!(cond) && monotonic_ms() < end_) usleep(20 * 1000); } while (0)

/* What the service leaves on the TV for the guard. Its webOS is a file (model): the TV's defaults, and each call made. */
typedef struct {
    char dir[128], app[160], init_dir[160], helper[160], luna[160];
    char state[160], ready[200], log[200], boot[160], config[160], model[160];
    pid_t children[8];
    int nchildren;
} Kept;

static cJSON *read_json(const char *path)
{
    char *raw = read_file_all(path, 0, NULL);
    cJSON *o = raw ? cJSON_Parse(raw) : NULL;
    free(raw);
    return o;
}

static void write_json(const char *path, cJSON *o)
{
    CHECK(dhg_atomic(path, o) == 0, "write %s", path);
    cJSON_Delete(o);
}

static void write_text(const char *path, const char *text, mode_t mode)
{
    CHECK(write_file_atomic(path, text, strlen(text), mode) == 0, "write %s", path);
}

static cJSON *item(cJSON *o, const char *key) { return cJSON_GetObjectItemCaseSensitive(o, key); }
static int number(cJSON *o, const char *key) { return cJSON_IsNumber(item(o, key)) ? item(o, key)->valueint : 0; }

/* The TV's answer, once the call is in the model */
static cJSON *model_answer(const char *file, const char *uri, const cJSON *p, int *pause, int *delay)
{
    cJSON *m = read_json(file), *call = cJSON_CreateObject(), *r = cJSON_CreateObject(), *each;
    const char *method = strrchr(uri, '/') + 1, *id = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(p, "id"));
    cJSON_AddStringToObject(call, "uri", uri);
    cJSON_AddItemToObject(call, "p", cJSON_Duplicate(p, 1));
    cJSON_AddItemToArray(item(m, "calls"), call);
    cJSON_AddTrueToObject(r, "returnValue");
    if (!strcmp(method, "getProfiles")) {
        cJSON *apps = cJSON_AddObjectToObject(cJSON_AddObjectToObject(r, "profiles"), "defaultApps");
        cJSON_AddTrueToObject(apps, "support");
        cJSON_AddStringToObject(cJSON_AddObjectToObject(apps, "categories"), "home", LG);
    } else if (!strcmp(method, "getAppInfo")) {
        cJSON *info = cJSON_AddObjectToObject(r, "appInfo");
        cJSON_AddStringToObject(info, "id", id);
        cJSON_AddItemToArray(cJSON_AddArrayToObject(info, "appCategory"), cJSON_CreateString("home"));
        if (delay) *delay = number(m, "healthDelay");
    } else if (!strcmp(method, "getSystemSettings")) {
        cJSON_AddItemToObject(cJSON_AddObjectToObject(r, "settings"), "defaultApps", cJSON_Duplicate(item(m, "defaults"), 1));
        int reads = 0;
        cJSON_ArrayForEach(each, item(m, "calls")) reads += strstr(cJSON_GetStringValue(item(each, "uri")), "/getSystemSettings") != NULL;
        if (pause) *pause = reads == number(m, "pauseRead");
    } else if (!strcmp(method, "setDefaultApp")) {
        js_set(item(m, "defaults"), "home", cJSON_CreateString(js_str(p, "appId")));
    } else if (!strcmp(method, "setSystemSettings")) {
        js_set(m, "defaults", cJSON_Duplicate(js_get(js_get(p, "settings"), "defaultApps"), 1));
    } else if (!strcmp(method, "launch")) {
        js_set(m, "foreground", cJSON_CreateString(id));
    } else if (!strcmp(method, "launchDefaultApp")) {
        js_set(m, "foreground", cJSON_Duplicate(item(item(m, "defaults"), "home"), 1));
    } else if (!strcmp(method, "getForegroundAppInfo")) {
        cJSON_AddItemToObject(r, "appId", cJSON_Duplicate(item(m, "foreground"), 1));
    } else {
        js_set(r, "returnValue", cJSON_CreateFalse());
    }
    write_json(file, m);
    return r;
}

/* "luna-send -n 1 -w 4000 <uri> <params>" */
static int stand_in_luna_send(int argc, char **argv)
{
    const char *file = getenv("HOMEPLUS_MOCK_LUNA_STATE");
    cJSON *p = argc == 7 && !strcmp(argv[2], "1") && !strcmp(argv[3], "-w") && !strcmp(argv[4], "4000") ? cJSON_Parse(argv[6]) : NULL;
    if (!p || !file) return 1;
    int pause = 0, delay = 0;
    cJSON *r = model_answer(file, argv[5], p, &pause, &delay);
    if (pause) {
        char paused[200], resume[200];
        snprintf(paused, sizeof paused, "%s.paused", file);
        snprintf(resume, sizeof resume, "%s.resume", file);
        write_file_atomic(paused, "", 0, 0600);
        UNTIL(access(resume, F_OK) == 0, LONG_MS);
    }
    usleep((useconds_t)delay * 1000);
    char *text = cJSON_PrintUnformatted(r);
    puts(text);
    free(text);
    cJSON_Delete(r);
    cJSON_Delete(p);
    return failures ? 1 : 0;
}

#define HOMEPLUS_DEFAULT "{\"home\":\"" APP "\",\"browser\":\"changed.browser\"}"

/* deadline 0: a confirmed change (null) */
static Kept *kept_new(int64_t deadline)
{
    Kept *k = calloc(1, sizeof *k);
    snprintf(k->dir, sizeof k->dir, "/tmp/homeplus guard's XXXXXX"); /* (every path has to be quoted) */
    CHECK(mkdtemp(k->dir) != NULL, "a folder");
    snprintf(k->app, sizeof k->app, "%s/app", k->dir);
    snprintf(k->init_dir, sizeof k->init_dir, "%s/init.d", k->dir);
    snprintf(k->helper, sizeof k->helper, "%s/guard", k->dir);
    snprintf(k->luna, sizeof k->luna, "%s/luna's stand-in", k->dir);
    snprintf(k->state, sizeof k->state, "%s/state.json", k->dir);
    snprintf(k->ready, sizeof k->ready, "%s.ready", k->state);
    snprintf(k->log, sizeof k->log, "%s.log", k->state);
    snprintf(k->boot, sizeof k->boot, "%s/boot.sh", k->dir);
    snprintf(k->config, sizeof k->config, "%s/config.json", k->dir);
    snprintf(k->model, sizeof k->model, "%s/model.json", k->dir);

    char file[200];
    mkdir_p(k->app, 0755);
    snprintf(file, sizeof file, "%s/appinfo.json", k->app);
    write_text(file, "{\"id\":\"" APP "\",\"appCategory\":[\"home\"]}", 0644);
    snprintf(file, sizeof file, "%s/homeplus", k->app);
    write_text(file, "native", 0755);
    CHECK(dhg_copy_self_durable(k->helper) == 0, "the guard is a copy of the program");
    CHECK(symlink(k->helper, k->luna) == 0, "and so is the stand-in for luna-send");
    write_json(k->config, cJSON_Parse("{\"defaultHomeEnabled\":true,\"homeOverride\":true,\"homeMode\":\"watch\",\"account\":\"keep\"}"));
    write_json(k->model, cJSON_Parse("{\"defaults\":" HOMEPLUS_DEFAULT ",\"calls\":[]}"));

    cJSON *s = cJSON_Parse("{\"version\":1,\"active\":true,\"deadline\":null,\"transaction\":\"owned\",\"stockHome\":\"" LG "\","
                           "\"before\":{\"browser\":\"old.browser\"},\"previous\":{\"homeMode\":\"watch\",\"homeOverride\":false}}");
    if (deadline) js_set(s, "deadline", cJSON_CreateNumber((double)deadline));
    cJSON_AddStringToObject(s, "applicationDir", k->app);
    cJSON_AddStringToObject(s, "configPath", k->config);
    write_json(k->state, s);

    setenv("HOMEPLUS_RECOVERY_LUNA", k->luna, 1);
    setenv("HOMEPLUS_MOCK_LUNA_STATE", k->model, 1);
    return k;
}

static void kept_free(Kept *k)
{
    for (int i = 0; i < k->nchildren; i++) {
        kill(k->children[i], SIGKILL);
        waitpid(k->children[i], NULL, 0);
    }
    unsetenv("HOMEPLUS_RECOVERY_LUNA");
    unsetenv("HOMEPLUS_MOCK_LUNA_STATE");
    rm_rf(k->dir);
    free(k);
}

static void remove_app(Kept *k)
{
    char file[200];
    snprintf(file, sizeof file, "%s/homeplus", k->app);
    CHECK(unlink(file) == 0, "Home+ is removed");
}

static pid_t guard_start(Kept *k, const char *mode)
{
    pid_t pid = dhg_spawn(k->helper, mode, k->state);
    CHECK(pid > 0, "the guard starts");
    if (pid > 0) k->children[k->nchildren++] = pid;
    return pid;
}

/* Its exit code once it has ended (or -1): it's no child of the test's from then on */
static int guard_ended(Kept *k, pid_t pid, int ms)
{
    int status = 0;
    pid_t got = 0;
    UNTIL((got = waitpid(pid, &status, WNOHANG)) != 0, ms);
    if (got != pid) return -1;
    for (int i = 0; i < k->nchildren; i++) if (k->children[i] == pid) k->children[i] = k->children[--k->nchildren];
    return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
}

/* What boot.sh does at a start-up of the TV: the guard it starts goes on without it (its id) */
static pid_t boot_start(Kept *k)
{
    int out[2];
    CHECK(pipe(out) == 0, "a pipe");
    fcntl(out[0], F_SETFD, FD_CLOEXEC);
    fflush(NULL);
    pid_t pid = fork();
    if (pid == 0) {
        dup2(out[1], 1);
        close(out[1]);
        if (access(k->boot, F_OK) == 0) execl("/bin/sh", "sh", k->boot, (char *)NULL);
        else execl(k->helper, k->helper, "--default-home-guard", "--start", k->state, (char *)NULL);
        _exit(127);
    }
    close(out[1]);
    char said[128];
    size_t len = 0;
    ssize_t n;
    while (len < sizeof said - 1 && (n = read(out[0], said + len, sizeof said - 1 - len)) > 0) len += (size_t)n;
    said[len] = '\0';
    close(out[0]);
    int status = 0;
    waitpid(pid, &status, 0);
    CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 0, "--start ends by itself (%d): %s", status, said);
    cJSON *o = cJSON_Parse(said);
    pid_t guard = number(o, "pid");
    CHECK(guard > 0, "and says which guard it started: %s", said);
    cJSON_Delete(o);
    return guard;
}

static int is_active(const Kept *k)
{
    cJSON *s = dhg_load(k->state, NULL);
    int active = cJSON_IsTrue(item(s, "active"));
    cJSON_Delete(s);
    return active;
}

static int calls_made(const Kept *k)
{
    cJSON *m = read_json(k->model);
    int n = cJSON_GetArraySize(item(m, "calls"));
    cJSON_Delete(m);
    return n;
}

static int file_is(const char *file, const char *key, const char *json)
{
    cJSON *o = read_json(file), *want = cJSON_Parse(json);
    const cJSON *got = key ? item(o, key) : o;
    int same = got && json_equal(got, want);
    if (!same) {
        char *text = got ? cJSON_PrintUnformatted(got) : NULL;
        printf("  %s has %s, not %s\n", file, text ? text : "none", json);
        free(text);
    }
    cJSON_Delete(o);
    cJSON_Delete(want);
    return same;
}

static void replace_transaction(Kept *k)
{
    cJSON *s = dhg_load(k->state, NULL);
    js_set(s, "transaction", cJSON_CreateString("replacement"));
    write_json(k->state, s);
}

static void test_guard_restores(void)
{
    /* a start-up of the TV after a trial that never finished: at once, whatever time it had left */
    Kept *k = kept_new(clock_now_ms() + 120000);
    cJSON *s = dhg_load(k->state, NULL);
    cJSON_AddNullToObject(item(s, "before"), "home");
    write_json(k->state, s);
    boot_start(k);
    UNTIL(!is_active(k), LONG_MS);
    CHECK(file_is(k->model, "defaults", "{\"home\":null,\"browser\":\"changed.browser\"}"), "the unset Home is back");
    CHECK(file_is(k->config, NULL, "{\"homeMode\":\"watch\",\"homeOverride\":false,\"account\":\"keep\"}"), "and Home+'s settings");
    CHECK(file_is(k->state, "result", "{\"restored\":true}") && access(k->ready, F_OK) != 0, "the state says so");
    kept_free(k);

    /* config.json can't be read for a while: it's tried again until it can */
    k = kept_new(clock_now_ms() - 1);
    s = dhg_load(k->state, NULL);
    cJSON_DeleteItemFromObjectCaseSensitive(s, "transaction"); /* (none: as good as any) */
    write_json(k->state, s);
    write_text(k->config, "{", 0600);
    pid_t pid = guard_start(k, "--watch");
    UNTIL(calls_made(k) > 5, LONG_MS);
    CHECK(is_active(k), "not over while Home+'s settings can't be put back");
    write_json(k->config, cJSON_Parse("{\"defaultHomeEnabled\":true,\"homeOverride\":true,\"homeMode\":\"watch\"}"));
    CHECK(guard_ended(k, pid, LONG_MS) == 0 && !is_active(k), "over once they are");
    CHECK(file_is(k->config, NULL, "{\"homeMode\":\"watch\",\"homeOverride\":false}"), "as they were");
    kept_free(k);

    /* nobody could tell that it's there */
    k = kept_new(0);
    char inside[220];
    snprintf(inside, sizeof inside, "%s/x", k->ready);
    mkdir_p(inside, 0700);
    CHECK(guard_ended(k, guard_start(k, "--watch"), LONG_MS) == 1 && is_active(k), "a guard that can't say it's ready ends");
    char *said = read_file_all(k->log, 0, NULL);
    CHECK(said && strstr(said, "Cannot write"), "and says why: %s", said ? said : "");
    free(said);
    unlink(k->state);
    CHECK(guard_ended(k, guard_start(k, "--start"), LONG_MS) == 1, "with no state there's nothing to guard");
    kept_free(k);
}

/* The two that take their time, at once: Home+ is removed under the first, updated and then downgraded under the other */
static void test_guard_watches_the_app(void)
{
    Kept *gone = kept_new(0);
    pid_t guard = boot_start(gone);
    UNTIL(access(gone->ready, F_OK) == 0, LONG_MS);
    cJSON *ready = read_json(gone->ready);
    CHECK(number(ready, "pid") == guard && !strcmp(js_str(ready, "transaction"), "owned"), "the one it started is ready");
    cJSON_Delete(ready);

    Kept *updated = kept_new(0); /* (each guard has the TV it was started with) */
    pid_t watcher = guard_start(updated, "--watch");
    UNTIL(access(updated->ready, F_OK) == 0, LONG_MS);
    usleep(300 * 1000);
    CHECK(is_active(gone) && kill(guard, 0) == 0, "it outlives what started it");
    remove_app(gone);
    remove_app(updated);
    usleep(300 * 1000);
    char file[200];
    snprintf(file, sizeof file, "%s/homeplus", updated->app);
    write_text(file, "updated native", 0755);
    usleep(2200 * 1000);
    CHECK(is_active(updated), "an update leaves the app without its program for a moment");
    CHECK(is_active(gone), "so does a removal, until it has lasted 5 s");
    snprintf(file, sizeof file, "%s/appinfo.json", updated->app);
    write_text(file, "{\"id\":\"" APP "\"}", 0644);

    UNTIL(!is_active(gone), LONG_MS);
    CHECK(file_is(gone->model, "defaults", "{\"browser\":\"changed.browser\"}"), "Home+ is gone: the TV has the Home it had");
    CHECK(file_is(gone->config, NULL, "{\"homeMode\":\"watch\",\"homeOverride\":false,\"account\":\"keep\"}"), "and Home+'s settings are as they were");
    CHECK(guard_ended(updated, watcher, LONG_MS) == 0 && !is_active(updated), "a Home+ that's no Home app is no better");
    CHECK(file_is(updated->model, "defaults", "{\"browser\":\"changed.browser\"}"), "the same for it");
    kept_free(gone);
    kept_free(updated);
}

/* Another change of Home since: this guard has no more say */
static void test_guard_replaced(void)
{
    Kept *k = kept_new(0);
    pid_t pid = guard_start(k, "--watch");
    UNTIL(access(k->ready, F_OK) == 0, LONG_MS);
    replace_transaction(k);
    CHECK(guard_ended(k, pid, LONG_MS) == 0, "a guard whose change was replaced ends");
    CHECK(is_active(k) && calls_made(k) == 0 && file_is(k->model, "defaults", HOMEPLUS_DEFAULT), "without a word to the TV");
    kept_free(k);

    k = kept_new(clock_now_ms() - 1);
    cJSON *m = read_json(k->model);
    cJSON_AddNumberToObject(m, "healthDelay", 750);
    write_json(k->model, m);
    pid = guard_start(k, "--watch");
    UNTIL(calls_made(k) > 0, LONG_MS);
    replace_transaction(k);
    CHECK(guard_ended(k, pid, LONG_MS) == 0, "the same while it waits for the TV's first answer");
    CHECK(is_active(k) && calls_made(k) == 1 && file_is(k->config, "defaultHomeEnabled", "true") &&
          file_is(k->model, "defaults", HOMEPLUS_DEFAULT), "which changes nothing");
    kept_free(k);
}

/* ------------------------------------------------------------------ the service and the guard */

typedef struct {
    Kept *k;
    Loop *loop;
    DefaultHome *dh;
} Service;

static LunaCallId kept_call(const char *uri, const char *params, int timeout_ms, LunaCallCb cb, void *ctx, void *hctx)
{
    cJSON *p = cJSON_Parse(params), *r = model_answer(((Service *)hctx)->k->model, uri, p, NULL, NULL);
    cb(r, ctx);
    cJSON_Delete(r);
    cJSON_Delete(p);
    return 1;
}

static cJSON *kept_read_cfg(void *ctx) { return read_json(((Service *)ctx)->k->config); }
static int kept_write_cfg(const cJSON *cfg, void *ctx) { return dhg_atomic(((Service *)ctx)->k->config, cfg); }
static const char *kept_cfg_path(void *ctx) { return ((Service *)ctx)->k->config; }
static int kept_is_root(void *ctx) { return 1; }

static Service *service_new(Kept *k, int real_guard)
{
    Service *sv = calloc(1, sizeof *sv);
    sv->k = k;
    sv->loop = loop_new();
    LunaTestHooks hooks = { .call = kept_call, .hook_ctx = sv };
    luna_set_test_hooks(&hooks);
    DefaultHomeOpts opts = {
        .loop = sv->loop, .app_dir = k->app, .init_dir = k->init_dir, .state_dir = k->dir, .runtime_dir = k->dir,
        .start_guard_fn = real_guard ? NULL : fix_resume, .read_config_fn = kept_read_cfg, .write_config_fn = kept_write_cfg,
        .config_path_fn = kept_cfg_path, .is_root_fn = kept_is_root, .ctx = sv
    };
    sv->dh = default_home_new(&opts);
    return sv;
}

static void service_free(Service *sv)
{
    default_home_free(sv->dh);
    luna_set_test_hooks(NULL);
    loop_free(sv->loop);
    free(sv);
}

static CallResult service_enable(Service *sv, int on)
{
    CallResult r = { .loop = sv->loop };
    default_home_set_enabled(sv->dh, on, on_dh_cb, &r);
    run_until_done(sv->loop, &r.done, LONG_MS);
    return r;
}

static CallResult service_recover(Service *sv)
{
    CallResult r = { .loop = sv->loop };
    default_home_recover(sv->dh, on_dh_cb, &r);
    run_until_done(sv->loop, &r.done, LONG_MS);
    return r;
}

static pid_t ready_pid(const Kept *k)
{
    cJSON *ready = read_json(k->ready);
    pid_t pid = number(ready, "pid");
    cJSON_Delete(ready);
    return pid;
}

/* A restore that waited on the TV while the service undid the same trial and made Home+ the default again: it must
 * leave that alone */
static void test_paused_restore(void)
{
    for (int read = 1; read <= 2; read++) {
        Kept *k = kept_new(clock_now_ms() - 1);
        cJSON *m = read_json(k->model);
        cJSON_AddNumberToObject(m, "pauseRead", read);
        write_json(k->model, m);
        if (read == 1) {
            cJSON *s = dhg_load(k->state, NULL);
            cJSON_AddStringToObject(item(s, "before"), "home", LG);
            write_json(k->state, s);
        }
        char paused[200], resume[200];
        snprintf(paused, sizeof paused, "%s.paused", k->model);
        snprintf(resume, sizeof resume, "%s.resume", k->model);
        pid_t pid = guard_start(k, "--restore");
        UNTIL(access(paused, F_OK) == 0, LONG_MS);
        Service *sv = service_new(k, 0);
        CallResult r = service_recover(sv);
        CHECK(r.done == 1 && r.ok && !is_active(k), "the service undoes the trial itself: %s", r.err);
        r = service_enable(sv, 1);
        CHECK(r.done == 1 && r.ok && is_active(k), "and the next one works: %s", r.err);
        service_free(sv);
        char *state = read_file_all(k->state, 0, NULL), *config = read_file_all(k->config, 0, NULL), *model = read_file_all(k->model, 0, NULL);
        write_text(resume, "", 0600);
        CHECK(guard_ended(k, pid, LONG_MS) == 0, "the old restore ends");
        char *now[3] = { read_file_all(k->state, 0, NULL), read_file_all(k->config, 0, NULL), read_file_all(k->model, 0, NULL) };
        CHECK(!strcmp(state, now[0]) && !strcmp(config, now[1]) && !strcmp(model, now[2]), "paused at read %d of the defaults, it changes nothing", read);
        CHECK(strstr(state, "owned") == NULL, "(another change of Home)");
        for (int i = 0; i < 3; i++) free(now[i]);
        free(state);
        free(config);
        free(model);
        kept_free(k);
    }
}

/* A guard that kept the service's sockets would keep its port taken, and its peers waiting: started by the service, or
 * by a script that inherited them, it has none of them */
static void test_guard_lets_go_of_sockets(void)
{
    static const int held[] = { 20, 64, 142 };
    for (int by_script = 0; by_script < 2; by_script++) {
        Kept *k = kept_new(0);
        int pair[2];
        CHECK(socketpair(AF_UNIX, SOCK_STREAM, 0, pair) == 0, "a socket");
        fcntl(pair[0], F_SETFD, FD_CLOEXEC);
        fcntl(pair[0], F_SETFL, O_NONBLOCK);
        for (int i = 0; i < 3; i++) CHECK(dup2(pair[1], held[i]) == held[i] && fcntl(held[i], F_GETFD) == 0, "the service's, as %d", held[i]);
        close(pair[1]);

        Service *sv = NULL;
        pid_t guard;
        if (by_script) {
            guard = boot_start(k);
        } else {
            write_json(k->config, cJSON_Parse("{\"homeMode\":\"watch\",\"account\":\"keep\"}"));
            write_json(k->model, cJSON_Parse("{\"defaults\":{\"browser\":\"changed.browser\"},\"calls\":[]}"));
            unlink(k->state);
            sv = service_new(k, 1);
            CallResult r = service_enable(sv, 1);
            CHECK(r.done == 1 && r.ok, "Home+ is the default, with a real guard: %s", r.err);
            guard = ready_pid(k);
        }
        UNTIL(ready_pid(k) == guard, LONG_MS);
        CHECK(guard > 0 && ready_pid(k) == guard && kill(guard, 0) == 0, "the guard is ready");
#ifdef __linux__
        char path[64], target[PATH_MAX], cmd[1024] = "", want[1024];
        snprintf(path, sizeof path, "/proc/%ld/cmdline", (long)guard);
        size_t len = 0;
        char *raw = read_file_all(path, 0, &len);
        for (size_t i = 0; raw && i + 1 < len; i++) if (!raw[i]) raw[i] = '|';
        snprintf(cmd, sizeof cmd, "%s", raw ? raw : "");
        free(raw);
        snprintf(want, sizeof want, "%s|--default-home-guard|--watch|%s", k->helper, k->state);
        CHECK(!strcmp(cmd, want), "its command line: %s", cmd);
        for (int fd = 0; fd < 200; fd++) {
            snprintf(path, sizeof path, "/proc/%ld/fd/%d", (long)guard, fd);
            ssize_t n = readlink(path, target, sizeof target - 1);
            if (n < 0) continue;
            target[n] = '\0';
            CHECK(strcmp(target, fd == 0 ? "/dev/null" : k->log) == 0 || (fd > 2 && strncmp(target, k->dir, strlen(k->dir)) == 0), "its descriptor %d is %s", fd, target);
        }
#endif
        CHECK(write(held[1], "still ours", 10) == 10, "the service's go on");
        char got[32] = "";
        ssize_t n = 0;
        UNTIL((n = read(pair[0], got, sizeof got)) > 0, 2000);
        CHECK(n == 10 && !memcmp(got, "still ours", 10), "to its peer");
        for (int i = 0; i < 3; i++) close(held[i]);
        UNTIL((n = read(pair[0], got, sizeof got)) == 0, 2000);
        CHECK(n == 0 && kill(guard, 0) == 0 && is_active(k), "which sees them close with the guard still there");
        close(pair[0]);

        if (sv) {
            CallResult r = service_enable(sv, 0);
            CHECK(r.done == 1 && r.ok && file_is(k->model, "defaults", "{\"browser\":\"changed.browser\"}"), "off again: %s", r.err);
            int64_t end = monotonic_ms() + LONG_MS;
            while (kill(guard, 0) == 0 && monotonic_ms() < end) loop_step(sv->loop, 100);
            CHECK(kill(guard, 0) < 0, "and the guard has ended, with nothing left of it");
            service_free(sv);
        } else {
            kill(guard, SIGKILL);
        }
        kept_free(k);
    }
}

/* webOS stops the service whenever it likes: its guard goes on, and puts the TV's Home back once Home+ is gone */
static void test_guard_outlives_the_service(void)
{
    Kept *k = kept_new(0);
    write_json(k->config, cJSON_Parse("{\"homeMode\":\"watch\",\"account\":\"keep\"}"));
    write_json(k->model, cJSON_Parse("{\"defaults\":{\"browser\":\"changed.browser\"},\"calls\":[]}"));
    unlink(k->state);
    fflush(NULL);
    pid_t pid = fork();
    if (pid == 0) {
        Service *sv = service_new(k, 1);
        CallResult r = service_enable(sv, 1);
        if (r.done != 1 || !r.ok) _exit(1);
        raise(SIGTERM);
        _exit(2);
    }
    int status = 0;
    waitpid(pid, &status, 0);
    CHECK(WIFSIGNALED(status), "a service stopped with Home+ the default (%d)", status);
    pid_t guard = ready_pid(k);
    usleep(300 * 1000);
    CHECK(guard > 0 && kill(guard, 0) == 0 && is_active(k), "its guard goes on");
    remove_app(k);
    UNTIL(!is_active(k), LONG_MS);
    CHECK(file_is(k->model, "defaults", "{\"browser\":\"changed.browser\"}"), "Home+ is gone: the TV has the Home it had");
    CHECK(file_is(k->config, NULL, "{\"homeMode\":\"watch\",\"account\":\"keep\"}"), "and Home+'s settings are as they were");
    if (guard > 0 && is_active(k)) kill(guard, SIGKILL);
    kept_free(k);
}

/* A guard that ends before it's ready, as where a program can't run: without one Home+ isn't made the default */
static void test_guard_that_ends_at_once(void)
{
    Kept *k = kept_new(0);
    write_json(k->config, cJSON_Parse("{\"homeMode\":\"watch\",\"defaultHomeEnabled\":false,\"account\":\"keep\"}"));
    write_json(k->model, cJSON_Parse("{\"defaults\":{\"browser\":\"changed.browser\"},\"calls\":[]}"));
    unlink(k->state);
    setenv("HOMEPLUS_TEST_GUARD_ENDS", "1", 1);
    Service *sv = service_new(k, 1);
    CallResult r = service_enable(sv, 1);
    unsetenv("HOMEPLUS_TEST_GUARD_ENDS");
    CHECK(r.done == 1 && !r.ok && !strcmp(r.err, "Independent Home recovery did not start"), "no guard: %s", r.err);
    CHECK(access(k->ready, F_OK) != 0 && !is_active(k), "nothing's left to undo");
    CHECK(file_is(k->model, "defaults", "{\"browser\":\"changed.browser\"}"), "the TV has the Home it had");
    CHECK(file_is(k->config, NULL, "{\"homeMode\":\"watch\",\"defaultHomeEnabled\":false,\"account\":\"keep\"}"), "and Home+'s settings are as they were");
    service_free(sv);
    kept_free(k);
}

/* What boot.sh has to say: how it starts the guard, and the guard's file and state, whose folder's name has a ' in it */
static const char *boot_script_of(const Kept *k, const char *start, const char *guard, char *out, size_t cap)
{
    const char *quote = strchr(k->dir, '\'');
    snprintf(out, cap, "#!/bin/sh\n%s'%.*s'\\''%s/%s'%s '%.*s'\\''%s/state.json'\n", start, (int)(quote - k->dir), k->dir, quote + 1, guard,
             *start ? " --start" : " --default-home-guard --start", (int)(quote - k->dir), k->dir, quote + 1);
    return out;
}

/* An older Home+'s guard was guard.js, on the TV's Node */
static const char *old_boot_script(const Kept *k, char *out, size_t cap)
{
    return boot_script_of(k, "/usr/bin/node ", "guard.js", out, cap);
}

static void test_guard_of_an_older_version(void)
{
    char old_boot[512], file[200], want[512];

    /* it isn't running, as after an update that came with a start-up of the TV: this version's takes its place */
    Kept *k = kept_new(0);
    write_text(k->boot, old_boot_script(k, old_boot, sizeof old_boot), 0700);
    unlink(k->luna);
    unlink(k->helper);
    snprintf(file, sizeof file, "%s/guard.js", k->dir);
    write_text(file, "", 0600);
    write_text(k->ready, "{\"pid\":999999,\"transaction\":\"owned\"}", 0600);
    Service *sv = service_new(k, 1);
    CallResult r = service_recover(sv);
    pid_t guard = ready_pid(k);
    CHECK(r.done == 1 && r.ok && guard > 0 && guard != 999999 && kill(guard, 0) == 0, "a guard that runs: %s", r.err);
    char *boot = read_file_all(k->boot, 0, NULL);
    CHECK(boot && !strcmp(boot, boot_script_of(k, "", "guard", want, sizeof want)), "and one for the next start-up: %s", boot ? boot : "none");
    free(boot);
    CHECK(is_active(k) && calls_made(k) == 0, "nothing else changes");
    r = service_recover(sv);
    CHECK(r.done == 1 && r.ok && ready_pid(k) == guard, "the next time, it's found running");
    /* Remove Home+ leaves neither */
    CallResult gone = { .loop = sv->loop };
    default_home_remove(sv->dh, on_dh_cb, &gone);
    run_until_done(sv->loop, &gone.done, LONG_MS);
    CHECK(gone.done == 1 && gone.ok && access(file, F_OK) != 0 && access(k->helper, F_OK) != 0 && access(k->boot, F_OK) != 0, "removed: %s", gone.err);
    service_free(sv);
    kept_free(k);

    /* nothing can take its place: its own script stays for the next start-up, and it's an error now */
    k = kept_new(0);
    write_text(k->boot, old_boot_script(k, old_boot, sizeof old_boot), 0700);
    unlink(k->helper);
    snprintf(file, sizeof file, "%s/x", k->helper);
    mkdir_p(file, 0700);
    sv = service_new(k, 1);
    r = service_recover(sv);
    CHECK(r.done == 1 && !r.ok && strncmp(r.err, "Cannot stage independent Home recovery binary: ", 47) == 0, "no room for a guard: %s", r.err);
    boot = read_file_all(k->boot, 0, NULL);
    CHECK(boot && !strcmp(boot, old_boot), "the older one's script stays");
    free(boot);
    service_free(sv);
    kept_free(k);

#ifdef __linux__
    /* it's running: it goes on until this version's does, and is left to itself (it sees when its state is over) */
    for (int room = 0; room < 2; room++) {
        k = kept_new(0);
        write_text(k->boot, old_boot_script(k, old_boot, sizeof old_boot), 0700);
        unlink(k->helper);
        if (!room) mkdir_p(k->helper, 0700);
        snprintf(file, sizeof file, "%s/guard.js", k->dir);
        write_text(file, "", 0600);
        fflush(NULL);
        pid_t old = fork();
        if (old == 0) {
            execl("/proc/self/exe", OLD_GUARD, file, "--watch", k->state, (char *)NULL);
            _exit(127);
        }
        k->children[k->nchildren++] = old;
        cJSON *ready = cJSON_CreateObject();
        cJSON_AddNumberToObject(ready, "pid", (double)old);
        cJSON_AddStringToObject(ready, "transaction", "owned");
        write_json(k->ready, ready);
        usleep(300 * 1000);
        sv = service_new(k, 1);
        r = service_recover(sv);
        CHECK(r.done == 1 && r.ok, "a TV with an older guard running (%d): %s", room, r.err);
        CHECK(kill(old, 0) == 0 && waitpid(old, NULL, WNOHANG) == 0, "which goes on");
        CHECK((ready_pid(k) != old) == room, "beside this version's, if there's room for it");
        boot = read_file_all(k->boot, 0, NULL);
        CHECK(boot && (strcmp(boot, old_boot) != 0) == room, "and boot.sh starts the one that runs");
        free(boot);
        service_free(sv);
        kept_free(k);
    }
#endif
}

/* The guard is a copy of the program, and Home+ has been updated since it was made. One that runs goes on, and the next
 * start-up has this version's; one that can't run is this version's at once. */
static void test_guard_after_an_update(void)
{
    char boot[512], self[200];
    for (int runs = 1; runs >= 0; runs--) {
        Kept *k = kept_new(0);
        write_text(k->boot, boot_script_of(k, "", "guard", boot, sizeof boot), 0700);
        snprintf(self, sizeof self, "%s/this version's", k->dir);
        CHECK(dhg_copy_self_durable(self) == 0, "this program");
        size_t len = 0, now_len = 0;
        char *bin = read_file_all(self, 0, &len);
        CHECK(bin && write_file_atomic(k->helper, runs ? bin : "no program", runs ? len + 1 : 10, 0755) == 0, "another program's copy");
        pid_t old = runs ? guard_start(k, "--watch") : 0;
        if (runs) UNTIL(ready_pid(k) == old, LONG_MS);
        Service *sv = service_new(k, 1);
        CallResult r = service_recover(sv);
        CHECK(r.done == 1 && r.ok && ready_pid(k) > 0 && (!runs || ready_pid(k) == old), "a guard that runs (%d): %s", runs, r.err);
        char *now = read_file_all(k->helper, 0, &now_len);
        CHECK(now && now_len == len && !memcmp(now, bin, len) && access(k->helper, X_OK) == 0, "and this version's for the next start-up (%d)", runs);
        free(now);
        free(bin);
        service_free(sv);
        kept_free(k);
    }
}

/* These wait for 5 s without Home+, or 4 s for a guard that never comes: beside the rest, in a process of their own */
static void test_slow_ones(void)
{
    test_guard_watches_the_app();
    test_guard_outlives_the_service();
    test_guard_that_ends_at_once();
}

int main(int argc, char **argv)
{
    if (strcmp(argv[0], OLD_GUARD) == 0) { /* until its state is gone */
        while (access(argv[3], F_OK) == 0) usleep(100 * 1000);
        return 0;
    }
    if (argc >= 2 && strcmp(argv[1], "--default-home-guard") == 0) return getenv("HOMEPLUS_TEST_GUARD_ENDS") ? 1 : default_home_guard_main(argc, argv);
    if (argc >= 2 && strcmp(argv[1], "-n") == 0) return stand_in_luna_send(argc, argv);

    setvbuf(stdout, NULL, _IOLBF, 0); /* (what's said is there even if it's stopped) */
    pid_t slow = fork();
    if (slow == 0) {
        test_slow_ones();
        exit(failures ? 1 : 0);
    }
    CHECK(slow > 0, "a process for the slow ones");

    test_guard_helpers();
    test_unsupported_preflights();
    test_status_known();
    test_failed_trials_restore_snapshot();
    test_successful_trial_and_disable();
    test_other_home_and_bad_rollback_and_expire();
    test_recover_and_remove_busy();
    test_startup_and_power_reasons();
    test_each_call_refused();
    test_freed_under_way();
    test_files_in_the_way();
    test_guard_restores();
    test_guard_replaced();
    test_paused_restore();
    test_guard_lets_go_of_sockets();
    test_guard_of_an_older_version();
    test_guard_after_an_update();

    int status = 0;
    CHECK(waitpid(slow, &status, 0) == slow && WIFEXITED(status) && WEXITSTATUS(status) == 0, "the slow ones");

    if (failures) {
        printf("default_home_test: %d FAILED (%d checks)\n", failures, checks);
        return 1;
    }
    printf("default_home_test: ok (%d checks)\n", checks);
    return 0;
}

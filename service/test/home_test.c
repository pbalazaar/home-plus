/* Tests of service/src/home.c: what the Home button does and a minute's trial of it, LG Input Hook's binds and what they
 * run, Home+ back as an app quits or the TV wakes, and Remove Home+. ../../test/ has more of it, asked of the whole service
 * (home-*.test.js, setup.test.js, default-home-api.test.js). */
#include "home.h"
#include "js.h"
#include "luna_bus.h"
#include "util.h"

#include <dirent.h>
#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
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

/* The TV goes on until cond, for ms at most */
#define UNTIL(f, cond, ms)                                                                   \
    do {                                                                                     \
        for (int64_t end_ = monotonic_ms() + (ms); !(cond) && monotonic_ms() < end_; ) loop_step((f)->loop, 10); \
    } while (0)

/* ------------------------------------------------------------------ A stand-in TV */

typedef struct HomeFix HomeFix;

/* A call to the bus that's still to be answered */
typedef struct AsyncCall {
    struct AsyncCall *next;
    HomeFix *f;
    LunaCallId id;
    LoopTimerId timer; /* 0: held (let_go() has it answered) */
    char *uri, *params;
    LunaCallCb cb;
    void *ctx;
} AsyncCall;

typedef struct {
    LunaSubId id; /* 0 once it has ended */
    char uri[96];
    LunaSubMsgCb on_msg;
    LunaSubCancelCb on_cancel;
    void *ctx;
} Sub;

struct HomeFix {
    Loop *loop;
    WorkPool *work;
    char dir[256];
    char cfg_dir[300];
    char cfg_file[340];
    char app_dir[300];
    char lg_dir[300];
    char lg_main[340];
    char svc_dir[300];
    char initd_dir[300];
    char boots_log[340]; /* the start-ups' history */
    char binds_file[340];
    char hook_service[340]; /* LG Input Hook's service: only there once put_stopped_hook() has put it there, */
    char hook_mark[300];    /* and what it leaves in /tmp once it's loaded: there, till that takes it away */
    char elev_dir[300];
    char mounts_file[300];
    char mountinfo_file[300];
    char mount_bin[300];
    char umount_bin[300];
    char ls_ctrl_bin[300];
    char events[300]; /* what was asked of the bus and run, a line each */
    char fail_umount[300];
    char log[300];
    char dh_dir[300];
    char runtime_dir[300];
    char release_file[300];
    char chooser_dir[300]; /* what Home Chooser keeps: only there once with_choice() has made it */
    char script_mark[300]; /* the boot script's: only there once a test has made it */
    char hook_tries[300];
    char boot_id_file[300];
    char uptime_file[300];

    int root;
    int kf_refuse;
    int kf_enable;
    int no_lg_home; /* webOS 4.0: LG's home is no app */
    int remove_refused; /* appInstallService won't remove Home+ */
    int launch_refused; /* SAM won't open an app */
    int hook_fails; /* LG Input Hook's start is refused (1), or says it has started and loads nothing (2) */
    int fail_write; /* config.json can't be written */
    int power_reason_ok;
    char power_reason[64];

    AsyncCall *under_way;
    Sub subs[32];
    int nsubs;
    uint64_t last_id;
    int calls;              /* made so far, */
    int refuse_call;        /* and which of them can't be started (the first is 1) */
    int at_once;            /* each is answered before luna_call() returns */
    const char *hold;       /* those with this in their address wait for let_go() */
    const char *refuse_sub; /* subscriptions with this in their address can't start */

    int launches;
    char last_launch[128];
    int closes;
    char last_close[128];
    int dev_removes;
    int wakes_emitted;
    int fg_changed;
    int life_subscribed;
    int overlay_stopped;

    HomeOpts opts;
    Home *h;
};

/* mount, umount and ls-control: they say they were run, wait while there's a hold-<name>, and fail with a fail-<name>.
 * Made once: a Mac looks at a new program for ~200 ms the first time it's run. */
static char commands[64];

static void make_commands(void)
{
    static const char SCRIPT[] =
        "#!/bin/sh\n"
        "[ -n \"$HOMEPLUS_TEST_TV\" ] || exit 0\n"
        "name=${0##*/}\n"
        "echo \"$name $*\" >>\"$HOMEPLUS_TEST_TV/events\"\n"
        "while [ -e \"$HOMEPLUS_TEST_TV/hold-$name\" ]; do sleep 0.02; done\n"
        "[ ! -e \"$HOMEPLUS_TEST_TV/fail-$name\" ] || { echo \"simulated $name failure\" >&2; exit 1; }\n";
    char file[100], link[100];
    snprintf(commands, sizeof commands, "/tmp/homeplus-home-commands-XXXXXX");
    CHECK(mkdtemp(commands) != NULL, "a folder for the commands");
    snprintf(file, sizeof file, "%s/mount", commands);
    write_file_atomic(file, SCRIPT, strlen(SCRIPT), 0755);
    snprintf(link, sizeof link, "%s/umount", commands);
    CHECK(symlink("mount", link) == 0, "umount");
    snprintf(link, sizeof link, "%s/ls-control", commands);
    CHECK(symlink("mount", link) == 0, "ls-control");
    unsetenv("HOMEPLUS_TEST_TV");
    CHECK(system(file) == 0, "the commands run here");
}

static void put(const char *file, const char *text)
{
    CHECK(write_file_atomic(file, text, strlen(text), 0644) == 0, "%s: %s", file, strerror(errno));
}

/* A file's text, "" without one: the caller's to free */
static char *text_of(const char *file)
{
    char *s = read_file_all(file, 0, NULL);
    return s ? s : strdup("");
}

static int has(const char *file, const char *part)
{
    char *s = text_of(file);
    int found = strstr(s, part) != NULL;
    free(s);
    return found;
}

static int is_text(const char *file, const char *want)
{
    char *s = text_of(file);
    int same = !strcmp(s, want);
    free(s);
    return same;
}

static int count_of(const char *file, const char *part)
{
    char *s = text_of(file);
    int n = 0;
    for (const char *p = s; (p = strstr(p, part)); p += strlen(part)) n++;
    free(s);
    return n;
}

static void note_event(HomeFix *f, const char *fmt, ...)
{
    FILE *out = fopen(f->events, "a");
    if (!out) return;
    va_list ap;
    va_start(ap, fmt);
    vfprintf(out, fmt, ap);
    va_end(ap);
    fputc('\n', out);
    fclose(out);
}

static int hf_is_root(void *ctx) { return ((HomeFix *)ctx)->root; }
static const char *hf_cfg_dir(void *ctx) { return ((HomeFix *)ctx)->cfg_dir; }
static const char *hf_cfg_path(void *ctx) { return ((HomeFix *)ctx)->cfg_file; }

static cJSON *hf_read_cfg(void *ctx)
{
    HomeFix *f = ctx;
    char *raw = read_file_all(f->cfg_file, 1024 * 1024, NULL);
    cJSON *o = raw ? cJSON_Parse(raw) : NULL;
    free(raw);
    return o ? o : cJSON_CreateObject();
}

static int hf_write_cfg(const cJSON *cfg, void *ctx)
{
    HomeFix *f = ctx;
    if (f->fail_write) {
        errno = ENOSPC;
        return -1;
    }
    char *s = cJSON_PrintUnformatted(cfg);
    if (!s) return -1;
    mkdir_p(f->cfg_dir, 0755);
    int rc = write_file_atomic(f->cfg_file, s, strlen(s), 0600);
    free(s);
    return rc;
}

static void hf_on_emit(const char *ev, void *ctx)
{
    HomeFix *f = ctx;
    if (ev && strcmp(ev, "wake") == 0) f->wakes_emitted++;
}

static void hf_on_fg(const char *app_id, void *ctx)
{
    (void)app_id;
    ((HomeFix *)ctx)->fg_changed++;
}

static void hf_on_life_subscribed(void *ctx) { ((HomeFix *)ctx)->life_subscribed++; }
static void hf_on_stop_overlay(void *ctx) { ((HomeFix *)ctx)->overlay_stopped++; }

/* The subscription with this in its address that's still on, or NULL */
static Sub *sub_of(HomeFix *f, const char *part)
{
    for (int i = 0; i < f->nsubs; i++) {
        if (f->subs[i].id && strstr(f->subs[i].uri, part)) return &f->subs[i];
    }
    return NULL;
}

/* configd's word of the compositor's list: list, or LG's own (NULL) */
static void say_filters(HomeFix *f, const cJSON *list)
{
    const Sub *s = sub_of(f, "/getConfigs");
    if (!s) return;
    cJSON *msg = cJSON_CreateObject();
    cJSON_AddTrueToObject(msg, "returnValue");
    cJSON_AddTrueToObject(msg, "subscribed");
    cJSON *cfgs = cJSON_AddObjectToObject(msg, "configs");
    if (cJSON_IsArray(list)) {
        cJSON_AddItemToObject(cfgs, KEYFILTER_CONFIG, cJSON_Duplicate(list, 1));
    } else {
        cJSON *arr = cJSON_AddArrayToObject(cfgs, KEYFILTER_CONFIG);
        cJSON *lg = cJSON_CreateObject();
        cJSON_AddStringToObject(lg, "file", "/lg/system.js");
        cJSON_AddStringToObject(lg, "handler", "handleSystemKeys");
        cJSON_AddItemToArray(arr, lg);
    }
    s->on_msg(msg, s->ctx);
    cJSON_Delete(msg);
}

static void deliver_call(Loop *loop, void *arg)
{
    (void)loop;
    AsyncCall *ac = arg, **p = &ac->f->under_way;
    while (*p != ac) p = &(*p)->next;
    *p = ac->next;
    HomeFix *f = ac->f;
    cJSON *asked = cJSON_Parse(ac->params);
    cJSON *r = cJSON_CreateObject();
    const char *id = js_str(asked, "id");

    if (strstr(ac->uri, "/listApps")) {
        cJSON_AddTrueToObject(r, "returnValue");
        cJSON *apps = cJSON_AddArrayToObject(r, "apps");
        cJSON *app = cJSON_CreateObject();
        cJSON_AddStringToObject(app, "id", f->no_lg_home ? "com.webos.app.livetv" : HOME_LG_ID);
        cJSON_AddStringToObject(app, "folderPath", f->lg_dir);
        cJSON_AddItemToArray(apps, app);
    } else if (strstr(ac->uri, "/launch")) {
        if (*id) {
            f->launches++;
            snprintf(f->last_launch, sizeof f->last_launch, "%s", id);
        }
        cJSON_AddBoolToObject(r, "returnValue", !f->launch_refused);
        if (f->launch_refused) cJSON_AddStringToObject(r, "errorText", "not now");
    } else if (strstr(ac->uri, "/closeByAppId")) {
        if (*id) {
            f->closes++;
            snprintf(f->last_close, sizeof f->last_close, "%s", id);
        }
        cJSON_AddTrueToObject(r, "returnValue");
    } else if (strstr(ac->uri, "/dev/remove")) {
        f->dev_removes++;
        cJSON_AddBoolToObject(r, "returnValue", !f->remove_refused);
        if (f->remove_refused) cJSON_AddStringToObject(r, "errorText", "not now");
    } else if (strstr(ac->uri, "/setConfigs")) {
        cJSON_AddBoolToObject(r, "returnValue", !f->kf_refuse);
        if (f->kf_refuse) cJSON_AddStringToObject(r, "errorText", "refused");
        else say_filters(f, js_get(js_get(asked, "configs"), KEYFILTER_CONFIG));
    } else if (strstr(ac->uri, "/getProfiles")) {
        cJSON_AddTrueToObject(r, "returnValue");
        cJSON *profs = cJSON_AddObjectToObject(r, "profiles");
        cJSON *da = cJSON_AddObjectToObject(profs, "defaultApps");
        cJSON_AddFalseToObject(da, "support");
    } else if (strstr(ac->uri, "://org.webosbrew.inputhook.service/start")) {
        cJSON_AddBoolToObject(r, "returnValue", f->hook_fails != 1);
        if (f->hook_fails == 1) cJSON_AddStringToObject(r, "errorText", "Message status unknown.");
        else cJSON_AddStringToObject(r, "response", "Started.");
        if (!f->hook_fails) put(f->hook_mark, "");
    } else if (strstr(ac->uri, "/getPowerOnReason")) {
        cJSON_AddBoolToObject(r, "returnValue", f->power_reason_ok);
        cJSON_AddStringToObject(r, "reason", f->power_reason);
    } else {
        cJSON_AddTrueToObject(r, "returnValue");
    }

    cJSON_Delete(asked);
    LunaCallCb cb = ac->cb;
    void *ctx = ac->ctx;
    free(ac->uri);
    free(ac->params);
    free(ac);
    if (cb) cb(r, ctx);
    cJSON_Delete(r);
}

static LunaCallId hf_luna_call(const char *uri, const char *params, int timeout_ms,
                               LunaCallCb cb, void *ctx, void *hctx)
{
    HomeFix *f = hctx;
    if (++f->calls == f->refuse_call) return 0;
    AsyncCall *ac = calloc(1, sizeof *ac);
    *ac = (AsyncCall){ .next = f->under_way, .f = f, .id = ++f->last_id, .uri = strdup(uri),
                       .params = strdup(params ? params : "{}"), .cb = cb, .ctx = ctx };
    f->under_way = ac;
    note_event(f, "%s %s", strrchr(uri, '/') + 1, ac->params);
    LunaCallId id = ac->id;
    if (f->hold && strstr(uri, f->hold)) return id;
    if (f->at_once) deliver_call(f->loop, ac);
    else ac->timer = loop_timer_add(f->loop, 0, 0, deliver_call, ac);
    return id;
}

static void let_go(HomeFix *f)
{
    f->hold = NULL;
    for (AsyncCall *ac = f->under_way; ac; ac = ac->next) {
        if (!ac->timer) ac->timer = loop_timer_add(f->loop, 0, 0, deliver_call, ac);
    }
}

static LunaSubId hf_luna_sub(const char *uri, const char *params,
                             LunaSubMsgCb on_msg, LunaSubCancelCb on_cancel,
                             void *ctx, void *hctx)
{
    HomeFix *f = hctx;
    note_event(f, "subscribe %s", uri);
    if (f->refuse_sub && strstr(uri, f->refuse_sub)) return 0;
    Sub *s = f->subs; /* the first that's over, or one more */
    while (s < f->subs + f->nsubs && s->id) s++;
    if (s == f->subs + f->nsubs) f->nsubs++;
    *s = (Sub){ .id = ++f->last_id, .on_msg = on_msg, .on_cancel = on_cancel, .ctx = ctx };
    snprintf(s->uri, sizeof s->uri, "%s", uri);
    LunaSubId id = s->id;
    if (f->kf_enable && strstr(uri, "/getConfigs")) say_filters(f, NULL);
    return id;
}

static void hf_luna_cancel(uint64_t id, void *hctx)
{
    HomeFix *f = hctx;
    for (int i = 0; id && i < f->nsubs; i++) {
        if (f->subs[i].id == id) f->subs[i].id = 0;
    }
    for (AsyncCall **p = &f->under_way; *p; p = &(*p)->next) {
        AsyncCall *ac = *p;
        if (ac->id != id) continue;
        *p = ac->next;
        loop_timer_cancel(f->loop, ac->timer);
        free(ac->uri);
        free(ac->params);
        free(ac);
        return;
    }
}

/* The bus, or the service at its other end, has ended it */
static void end_sub(HomeFix *f, const char *part)
{
    Sub *s = sub_of(f, part);
    CHECK(s != NULL, "subscribed to %s", part);
    if (!s) return;
    s->id = 0;
    s->on_cancel(s->ctx);
}

static HomeFix *hf_new(int lg_web, int trial_ms, int kf_enable)
{
    HomeFix *f = calloc(1, sizeof *f);
    f->loop = loop_new();
    f->work = work_pool_new(f->loop, 2);
    f->root = 1;
    f->kf_enable = kf_enable;
    f->power_reason_ok = 1;
    snprintf(f->power_reason, sizeof f->power_reason, "remoteKey");

    snprintf(f->dir, sizeof f->dir, "/tmp/homeplus-home-test-XXXXXX");
    if (!mkdtemp(f->dir)) return NULL;
    setenv("HOMEPLUS_TEST_TV", f->dir, 1);

    snprintf(f->cfg_dir, sizeof f->cfg_dir, "%s/config", f->dir);
    snprintf(f->cfg_file, sizeof f->cfg_file, "%s/config/config.json", f->dir);
    snprintf(f->app_dir, sizeof f->app_dir, "%s/applications/%s", f->dir, HOME_NATIVE_ID);
    snprintf(f->lg_dir, sizeof f->lg_dir, "%s/lg home", f->dir); /* space tests octal unescaping! */
    snprintf(f->lg_main, sizeof f->lg_main, "%s/index.html", f->lg_dir);
    snprintf(f->svc_dir, sizeof f->svc_dir, "%s/service", f->dir);
    snprintf(f->initd_dir, sizeof f->initd_dir, "%s/webosbrew/init.d", f->dir);
    snprintf(f->boots_log, sizeof f->boots_log, "%s/webosbrew/homeplus-boots.log", f->dir);
    snprintf(f->binds_file, sizeof f->binds_file, "%s/lginputhook/keybinds.json", f->dir);
    snprintf(f->hook_service, sizeof f->hook_service, "%s/org.webosbrew.inputhook.service", f->dir); /* (beside Home+'s, svc_dir) */
    snprintf(f->hook_mark, sizeof f->hook_mark, "%s/inputhook", f->dir);
    snprintf(f->elev_dir, sizeof f->elev_dir, "%s/luna-service2-dev", f->dir);
    snprintf(f->mounts_file, sizeof f->mounts_file, "%s/mounts", f->dir);
    snprintf(f->mountinfo_file, sizeof f->mountinfo_file, "%s/mountinfo", f->dir);
    snprintf(f->mount_bin, sizeof f->mount_bin, "%s/mount", commands);
    snprintf(f->umount_bin, sizeof f->umount_bin, "%s/umount", commands);
    snprintf(f->ls_ctrl_bin, sizeof f->ls_ctrl_bin, "%s/ls-control", commands);
    snprintf(f->events, sizeof f->events, "%s/events", f->dir);
    snprintf(f->fail_umount, sizeof f->fail_umount, "%s/fail-umount", f->dir);
    snprintf(f->log, sizeof f->log, "%s/service.log", f->dir);
    snprintf(f->dh_dir, sizeof f->dh_dir, "%s/default-home", f->dir);
    snprintf(f->runtime_dir, sizeof f->runtime_dir, "%s/runtime", f->dir);
    snprintf(f->release_file, sizeof f->release_file, "%s/starfish-release", f->dir);
    snprintf(f->chooser_dir, sizeof f->chooser_dir, "%s/homechooser", f->dir);
    snprintf(f->script_mark, sizeof f->script_mark, "%s/homeplus-boot-script", f->dir);
    snprintf(f->hook_tries, sizeof f->hook_tries, "%s/homeplus-inputhook-tries", f->dir);
    snprintf(f->boot_id_file, sizeof f->boot_id_file, "%s/boot_id", f->dir);
    snprintf(f->uptime_file, sizeof f->uptime_file, "%s/uptime", f->dir);
    log_init(f->log);

    mkdir_p(f->cfg_dir, 0755);
    mkdir_p(f->app_dir, 0755);
    mkdir_p(f->lg_dir, 0755);
    mkdir_p(f->svc_dir, 0755);
    mkdir_p(f->initd_dir, 0755);
    mkdir_p(f->runtime_dir, 0755);

    put(f->mounts_file, "");
    put(f->mountinfo_file, "");
    put(f->boot_id_file, "3f2a9c1e-77d0-4c1b-9a51-0d6c2b8e4f10\n");
    put(f->uptime_file, "54.12 100.00\n");
    put(f->hook_mark, "");

    /* App dir manifest + boot script */
    char p[360];
    snprintf(p, sizeof p, "%s/appinfo.json", f->app_dir);
    put(p, "{\"id\":\"com.github.pbalazaar.homeplus\"}");
    snprintf(p, sizeof p, "%s/init.d", f->app_dir);
    mkdir_p(p, 0755);
    snprintf(p, sizeof p, "%s/init.d/50-homeplus", f->app_dir);
    write_file_atomic(p, "#!/bin/sh\necho boot\n", 20, 0755);

    /* LG Home manifest + index.html */
    snprintf(p, sizeof p, "%s/appinfo.json", f->lg_dir);
    put(p, lg_web ? "{\"id\":\"com.webos.app.home\",\"type\":\"web\",\"main\":\"index.html\"}"
                  : "{\"id\":\"com.webos.app.home\",\"type\":\"qml\"}");
    if (lg_web) put(f->lg_main, "<html>LG</html>");

    LunaTestHooks hooks = { .call = hf_luna_call, .subscribe = hf_luna_sub, .cancel = hf_luna_cancel, .hook_ctx = f };
    luna_set_test_hooks(&hooks);

    f->opts = (HomeOpts){
        .loop = f->loop,
        .work = f->work,
        .port = 47823,
        .version = "0.30.0",
        .app_dir = f->app_dir,
        .service_dir = f->svc_dir,
        .initd_dir = f->initd_dir,
        .inputhook_binds = f->binds_file,
        .inputhook_mark = f->hook_mark,
        .inputhook_tries = f->hook_tries,
        .elevation_dir = f->elev_dir,
        .mounts_file = f->mounts_file,
        .mountinfo_file = f->mountinfo_file,
        .mount_bin = f->mount_bin,
        .umount_bin = f->umount_bin,
        .ls_control_bin = f->ls_ctrl_bin,
        .default_home_dir = f->dh_dir,
        .runtime_dir = f->runtime_dir,
        .boot_script_mark = f->script_mark,
        .boot_id_file = f->boot_id_file,
        .uptime_file = f->uptime_file,
        .release_file = f->release_file,
        .home_chooser_dir = f->chooser_dir,
        .home_chooser_check_ms = 50,
        .binds_retry_ms = 150,
        .trial_ms = trial_ms > 0 ? trial_ms : 60000,
        .uninstall_delay_ms = 40,
        .uninstall_wait_ms = 2000,
        .uninstall_poll_ms = 25,
        .skip_startup_timers = 1,
        .on_emit = hf_on_emit,
        .on_foreground_changed = hf_on_fg,
        .on_life_subscribed = hf_on_life_subscribed,
        .on_stop_overlay = hf_on_stop_overlay,
        .is_root_fn = hf_is_root,
        .read_config_fn = hf_read_cfg,
        .write_config_fn = hf_write_cfg,
        .config_dir_fn = hf_cfg_dir,
        .config_path_fn = hf_cfg_path,
        .ctx = f
    };
    f->h = home_new(&f->opts);
    return f;
}

/* The service ends: nothing it asked of the bus is left behind */
static void hf_stop(HomeFix *f)
{
    home_free(f->h);
    f->h = NULL;
    CHECK(!f->under_way, "no call is left waiting (%s)", f->under_way ? f->under_way->uri : "");
    CHECK(!sub_of(f, "luna:"), "no subscription is left (%s)", sub_of(f, "luna:") ? sub_of(f, "luna:")->uri : "");
}

/* and starts again on the same TV */
static void hf_restart(HomeFix *f)
{
    hf_stop(f);
    f->h = home_new(&f->opts);
}

static void hf_free(HomeFix *f)
{
    if (!f) return;
    hf_stop(f);
    luna_set_test_hooks(NULL);
    rm_rf(f->dir); /* (a command that's held goes on without it) */
    work_pool_free(f->work);
    rm_rf(f->dir); /* (and may have written there meanwhile) */
    loop_free(f->loop);
    free(f);
}

typedef struct {
    int done; /* how often it was called back */
    int ok;
    cJSON *json;
    char err[256];
} OpRes;

static void on_done_cb(int ok, const LangProblem *err, void *ctx)
{
    OpRes *r = ctx;
    r->done++;
    r->ok = ok;
    snprintf(r->err, sizeof r->err, "%s", err ? problem_message(err) : "");
}

static void on_step_cb(int ok, LangProblem *err, void *ctx)
{
    on_done_cb(ok, err, ctx);
    problem_free(err);
}

static void on_json_cb(int ok, cJSON *json, const LangProblem *err, void *ctx)
{
    OpRes *r = ctx;
    on_done_cb(ok, err, ctx);
    cJSON_Delete(r->json);
    r->json = json;
}

static void on_answer_cb(const cJSON *answer, void *ctx)
{
    on_done_cb(answer != NULL, NULL, ctx);
}

static void pump_until(Loop *loop, const int *done, int max_ms)
{
    int64_t end = monotonic_ms() + max_ms;
    while (!*done && monotonic_ms() < end) {
        loop_step(loop, 25);
    }
}

static void pump_ms(Loop *loop, int ms)
{
    int64_t end = monotonic_ms() + ms;
    while (monotonic_ms() < end) {
        int64_t rem = end - monotonic_ms();
        loop_step(loop, rem > 25 ? 25 : (int)(rem > 0 ? rem : 1));
    }
}

static OpRes sync_home_state(HomeFix *f)
{
    OpRes r = { 0 };
    home_state(f->h, on_json_cb, &r);
    pump_until(f->loop, &r.done, 3000);
    return r;
}

static void ask_set(HomeFix *f, const char *json, OpRes *r)
{
    cJSON *b = cJSON_Parse(json);
    CHECK(b != NULL, "JSON: %s", json);
    home_set(f->h, b, on_done_cb, r);
    cJSON_Delete(b);
}

static OpRes sync_home_set(HomeFix *f, const char *json)
{
    OpRes r = { 0 };
    ask_set(f, json, &r);
    pump_until(f->loop, &r.done, 3000);
    return r;
}

static OpRes sync_set_override(HomeFix *f, const char *json)
{
    cJSON *p = cJSON_Parse(json);
    OpRes r = { 0 };
    home_set_override(f->h, p, on_json_cb, &r);
    cJSON_Delete(p);
    pump_until(f->loop, &r.done, 3000);
    return r;
}

/* A field of GET /api/home as text ("true", "false", a string, a number): good until the next */
static const char *state_of(HomeFix *f, const char *field)
{
    static char value[256];
    OpRes st = sync_home_state(f);
    const cJSON *v = js_get(st.json, field);
    char *plain = v && !cJSON_IsString(v) ? cJSON_PrintUnformatted(v) : NULL;
    snprintf(value, sizeof value, "%s", plain ? plain : js_str(st.json, field));
    free(plain);
    cJSON_Delete(st.json);
    return value;
}

/* A line of the mount table with root's page over LG Home's */
static void put_mount(HomeFix *f, const char *root, const char *more)
{
    StrBuf sb;
    sb_init(&sb);
    sb_printf(&sb, "36 25 179:12 %s ", root);
    for (const char *p = f->lg_main; *p; p++) {
        if (*p == ' ') sb_puts(&sb, "\\040");
        else sb_putc(&sb, *p);
    }
    sb_printf(&sb, " rw,relatime - ext4 /dev/a rw\n%s", more);
    put(f->mountinfo_file, sb.data);
    sb_free(&sb);
}

static void with_left_redirect(HomeFix *f) { put_mount(f, "/lib/homeplus/home-redirect.html", ""); }

/* ------------------------------------------------------------------ Tests */

static void test_pure_utils_and_key_token(void)
{
    char out[128];
    CHECK(home_unoctal("/usr/lg\\040home/index.html", out, sizeof out) == 0 &&
          strcmp(out, "/usr/lg home/index.html") == 0, "unoctal space: %s", out);
    CHECK(home_unoctal("a\\011b\\134c\\999", out, sizeof out) == 0 &&
          strcmp(out, "a\tb\\c\\999") == 0, "unoctal tab/backslash/non-octal");

    char *html = home_redirect_page("evil</script><img");
    CHECK(html != NULL && strstr(html, "\\u003c/script>") != NULL &&
          strstr(html, "</script><img") == NULL, "redirect page escapes <");
    free(html);

    HomeFix *f = hf_new(1, 60000, 0);
    const char *tok1 = home_key_token(f->h);
    CHECK(strlen(tok1) == 48, "key_token is 48 hex chars");
    char tok_path[340];
    snprintf(tok_path, sizeof tok_path, "%s/key-token", f->cfg_dir);
    struct stat st;
    CHECK(stat(tok_path, &st) == 0 && (st.st_mode & 0777) == 0600, "key-token mode 0600");
    char saved[64];
    snprintf(saved, sizeof saved, "%s", tok1);

    /* Kept across a restart (white space around it doesn't count), and made again where it isn't one */
    char kept[80];
    snprintf(kept, sizeof kept, "%s\n", saved);
    put(tok_path, kept);
    hf_restart(f);
    CHECK(strcmp(home_key_token(f->h), saved) == 0, "key-token persisted across restart");
    saved[0] = 'G';
    put(tok_path, saved);
    hf_restart(f);
    CHECK(strlen(home_key_token(f->h)) == 48 && !strchr(home_key_token(f->h), 'G') && has(tok_path, home_key_token(f->h)), "one that isn't hex");
    hf_free(f);
}

static void test_redirect_mount_unmount_and_mountinfo(void)
{
    HomeFix *f = hf_new(1, 60000, 0);

    /* Enable redirect */
    OpRes r = sync_home_set(f, "{\"mode\":\"redirect\",\"asked\":true}");
    CHECK(r.done && r.ok, "set redirect ok: %s", r.err);

    OpRes st = sync_home_state(f);
    CHECK(st.done && st.ok &&
          cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(st.json, "noFlashActive")) &&
          strcmp(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(st.json, "mode")), "redirect") == 0,
          "noFlashActive=true, mode=redirect");
    cJSON_Delete(st.json);

    /* Simulate unmount failure */
    write_file_atomic(f->fail_umount, "fail", 4, 0644);
    r = sync_home_set(f, "{\"mode\":\"off\"}");
    CHECK(r.done && !r.ok && strstr(r.err, "could not unmount") != NULL &&
          strstr(r.err, "simulated umount failure") != NULL, "failed umount error: %s", r.err);

    /* State still shows redirect & noFlashActive=true so launcher can retry */
    st = sync_home_state(f);
    CHECK(st.done && st.ok &&
          strcmp(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(st.json, "mode")), "redirect") == 0 &&
          cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(st.json, "noFlashActive")),
          "failed umount stays visible as redirect");
    cJSON_Delete(st.json);

    /* Luna setHomeOverride also fails and retries same target */
    OpRes ov = sync_set_override(f, "{\"enabled\":false}");
    CHECK(ov.done && !ov.ok && strstr(ov.err, "could not unmount") != NULL, "override fails umount");
    cJSON_Delete(ov.json);

    /* Remove failure sentinel -> Luna retry succeeds */
    unlink(f->fail_umount);
    ov = sync_set_override(f, "{\"enabled\":false}");
    CHECK(ov.done && ov.ok &&
          strcmp(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(ov.json, "mode")), "off") == 0,
          "override succeeds after clearing fail-umount");
    cJSON_Delete(ov.json);

    st = sync_home_state(f);
    CHECK(st.done && st.ok &&
          strcmp(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(st.json, "mode")), "off") == 0 &&
          cJSON_IsFalse(cJSON_GetObjectItemCaseSensitive(st.json, "noFlashActive")),
          "mode now off, noFlashActive=false");
    cJSON_Delete(st.json);

    /* Third-party bind on LG Home (with octal-encoded space in path!) blocks trialAvailable and is NOT unmounted */
    put_mount(f, "/other/index.html", "");
    st = sync_home_state(f);
    CHECK(st.done && st.ok && cJSON_IsFalse(cJSON_GetObjectItemCaseSensitive(st.json, "trialAvailable")),
          "third-party bind blocks trialAvailable");
    cJSON_Delete(st.json);

    /* Leftover Home+ redirect IS unmounted on apply_home_mode */
    unlink(f->events);
    with_left_redirect(f);
    OpRes ar = { 0 };
    home_apply_mode(f->h, on_step_cb, &ar);
    pump_until(f->loop, &ar.done, 3000);
    CHECK(ar.done && ar.ok, "apply unmounted leftover redirect");
    CHECK(has(f->events, "umount "), "umount invoked on leftover redirect");

    hf_free(f);
}

static void test_home_trial_lifecycle(void)
{
    HomeFix *f = hf_new(1, 1500, 0);
    static const char BEFORE[] = "{\"prefs\":{\"largeText\":1}}"; /* until something's kept */
    put(f->cfg_file, BEFORE);

    /* Initial state: off, trialAvailable=true */
    OpRes st = sync_home_state(f);
    CHECK(st.done && st.ok &&
          strcmp(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(st.json, "mode")), "off") == 0 &&
          cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(st.json, "trialAvailable")),
          "fresh install trialAvailable");
    cJSON_Delete(st.json);

    /* Start watch trial with onboarded:false */
    OpRes r = sync_home_set(f, "{\"trial\":\"start\",\"mode\":\"watch\",\"onboarded\":false}");
    CHECK(r.done && r.ok, "start watch trial ok: %s", r.err);
    st = sync_home_state(f);
    const char *tid_s = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(st.json, "trialId"));
    char tid1[64];
    snprintf(tid1, sizeof tid1, "%s", tid_s ? tid_s : "");
    CHECK(strlen(tid1) == 32 &&
          strcmp(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(st.json, "mode")), "watch") == 0 &&
          cJSON_GetNumberValue(cJSON_GetObjectItemCaseSensitive(st.json, "trialSeconds")) >= 1,
          "trial active: id=%s", tid1);
    cJSON_Delete(st.json);
    CHECK(is_text(f->cfg_file, BEFORE), "nothing's written yet");

    /* Concurrent changes rejected during trial */
    r = sync_home_set(f, "{\"mode\":\"off\"}");
    CHECK(r.done && !r.ok && strstr(r.err, "already in progress") != NULL, "concurrent rejected");
    r = sync_home_set(f, "{\"defaultHome\":true}");
    CHECK(r.done && !r.ok && strstr(r.err, "already in progress") != NULL, "the default Home app too");

    /* Missing/wrong trialId rejected */
    r = sync_home_set(f, "{\"trial\":\"keep\"}");
    CHECK(r.done && !r.ok && strstr(r.err, "no longer available") != NULL, "missing trialId rejected");
    r = sync_home_set(f, "{\"trial\":\"keep\",\"trialId\":\"wrong\"}");
    CHECK(r.done && !r.ok && strstr(r.err, "no longer available") != NULL, "wrong trialId rejected");

    /* Restore restores off and leaves config untouched */
    char body[160];
    snprintf(body, sizeof body, "{\"trial\":\"restore\",\"trialId\":\"%s\"}", tid1);
    r = sync_home_set(f, body);
    CHECK(r.done && r.ok, "restore ok");
    st = sync_home_state(f);
    CHECK(strcmp(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(st.json, "mode")), "off") == 0, "restored to off");
    cJSON_Delete(st.json);
    CHECK(is_text(f->cfg_file, BEFORE), "nothing's kept");

    /* Start second trial -> extend -> let expire automatically */
    r = sync_home_set(f, "{\"trial\":\"start\",\"mode\":\"redirect\"}");
    CHECK(r.done && r.ok, "start redirect trial ok");
    st = sync_home_state(f);
    char tid2[64];
    snprintf(tid2, sizeof tid2, "%s", cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(st.json, "trialId")));
    CHECK(strcmp(tid2, tid1) != 0 && cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(st.json, "noFlashActive")),
          "new trialId & noFlashActive");
    cJSON_Delete(st.json);
    snprintf(body, sizeof body, "{\"trial\":\"keep\",\"trialId\":\"%s\"}", tid1);
    r = sync_home_set(f, body);
    CHECK(r.done && !r.ok && strstr(r.err, "no longer available") != NULL, "a late reply to the first trial");

    pump_ms(f->loop, 800);
    snprintf(body, sizeof body, "{\"trial\":\"extend\",\"trialId\":\"%s\"}", tid2);
    int64_t extended = monotonic_ms();
    r = sync_home_set(f, body);
    CHECK(r.done && r.ok, "extend ok");
    int left = atoi(state_of(f, "trialSeconds"));
    CHECK(left == 2 || monotonic_ms() - extended > 400, "1.5 s again, said as 2: %d", left);
    pump_ms(f->loop, 900);
    st = sync_home_state(f);
    CHECK(strcmp(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(st.json, "trialId")), tid2) == 0,
          "still active beyond original deadline after extend");
    cJSON_Delete(st.json);

    /* Nobody keeps it: LG's page is back once the extended deadline is over */
    int restored = 0;
    for (int64_t end = monotonic_ms() + 5000; !restored && monotonic_ms() < end; pump_ms(f->loop, 20)) {
        st = sync_home_state(f);
        restored = !strcmp(js_str(st.json, "mode"), "off") && cJSON_IsFalse(js_get(st.json, "noFlashActive"));
        cJSON_Delete(st.json);
    }
    CHECK(restored, "auto-restored on expiry");
    CHECK(count_of(f->events, "mount --bind ") == 1 && count_of(f->events, "umount ") == 1, "mounted once, unmounted once");
    CHECK(is_text(f->cfg_file, BEFORE), "nothing's kept");
    snprintf(body, sizeof body, "{\"trial\":\"keep\",\"trialId\":\"%s\"}", tid2);
    r = sync_home_set(f, body);
    CHECK(r.done && !r.ok && strstr(r.err, "no longer available") != NULL, "nor can it be any more");

    /* Start third trial -> save prefs -> keep -> persists mode + onboarded:false + prefs */
    r = sync_home_set(f, "{\"trial\":\"start\",\"mode\":\"watch\",\"onboarded\":false}");
    CHECK(r.done && r.ok, "start third trial ok");
    st = sync_home_state(f);
    char tid3[64];
    snprintf(tid3, sizeof tid3, "%s", cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(st.json, "trialId")));
    cJSON_Delete(st.json);

    cJSON *cfg = hf_read_cfg(f);
    cJSON_AddNumberToObject(cfg, "keptPref", 42);
    hf_write_cfg(cfg, f);
    cJSON_Delete(cfg);

    snprintf(body, sizeof body, "{\"trial\":\"keep\",\"trialId\":\"%s\"}", tid3);
    r = sync_home_set(f, body);
    CHECK(r.done && r.ok, "keep ok");

    cfg = hf_read_cfg(f);
    CHECK(strcmp(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(cfg, "homeMode")), "watch") == 0 &&
          cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(cfg, "homeOverride")) &&
          cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(cfg, "homeAsked")) &&
          cJSON_IsFalse(cJSON_GetObjectItemCaseSensitive(cfg, "onboarded")) &&
          cJSON_GetNumberValue(cJSON_GetObjectItemCaseSensitive(cfg, "keptPref")) == 42,
          "keep wrote exact fields & preserved keptPref");
    cJSON_Delete(cfg);
    CHECK(!*state_of(f, "trialId") && !strcmp(state_of(f, "trialSeconds"), "0"), "the trial's over");

    /* It's kept across a restart, and with the button Home+'s there's nothing to try */
    hf_restart(f);
    CHECK(!strcmp(state_of(f, "mode"), "watch"), "after a restart: %s", state_of(f, "mode"));
    r = sync_home_set(f, "{\"trial\":\"start\",\"mode\":\"watch\"}");
    CHECK(r.done && !r.ok && strstr(r.err, "no longer available") != NULL, "already Home+'s: %s", r.err);

    hf_free(f);
}

static void test_binds_boot_script_keyfilter_and_uninstall(void)
{
    /* 1. Without LG Input Hook, keyfilter handles settingsKey/inputKey and reverts on configd refusal */
    {
        HomeFix *f = hf_new(0, 60000, 1);
        home_start(f->h);
        pump_ms(f->loop, 40);

        HomeKeyState sk = home_settings_key_state(f->h);
        CHECK(sk.available == 1 && sk.on == 0, "keyfilter available without inputhook");

        OpRes r = sync_home_set(f, "{\"settingsKey\":true}");
        CHECK(r.done && r.ok, "enable settingsKey via keyfilter: %s", r.err);
        sk = home_settings_key_state(f->h);
        CHECK(sk.on == 1, "settingsKey now on via keyfilter");

        f->kf_refuse = 1;
        r = sync_home_set(f, "{\"inputKey\":true}");
        CHECK(r.done && !r.ok && strstr(r.err, "key filter") != NULL, "configd refusal fails & reverts: %s", r.err);
        cJSON *cfg = hf_read_cfg(f);
        CHECK(cJSON_GetObjectItemCaseSensitive(cfg, "inputKey") == NULL, "inputKey reverted in config");
        cJSON_Delete(cfg);
        hf_free(f);
    }

    /* 2. Boot script symlink, keybinds upgrade, corrupt JSON tolerance, and uninstall teardown */
    {
        HomeFix *f = hf_new(1, 60000, 0);
        /* Old 0.11 copy in init.d + logs */
        char init_copy[340], boot_log[340], boot_log1[340], boots_log[340], other_init[340];
        snprintf(init_copy, sizeof init_copy, "%s/50-homeplus", f->initd_dir);
        snprintf(other_init, sizeof other_init, "%s/90-other", f->initd_dir);
        snprintf(boot_log, sizeof boot_log, "%s/webosbrew/homeplus-boot.log", f->dir);
        snprintf(boot_log1, sizeof boot_log1, "%s/webosbrew/homeplus-boot.log.1", f->dir);
        snprintf(boots_log, sizeof boots_log, "%s/webosbrew/homeplus-boots.log", f->dir);
        write_file_atomic(init_copy, "#!/bin/sh\n# old\n", 16, 0755);
        write_file_atomic(other_init, "#!/bin/sh\n", 10, 0755);
        write_file_atomic(boot_log, "log\n", 4, 0644);
        write_file_atomic(boot_log1, "log1\n", 5, 0644);
        write_file_atomic(boots_log, "boots\n", 6, 0644);

        CHECK(home_install_boot_script(f->h) == 1, "install_boot_script ok");
        char link_target[400];
        ssize_t ln = readlink(init_copy, link_target, sizeof link_target - 1);
        link_target[ln > 0 ? ln : 0] = '\0';
        CHECK(ln > 0 && strstr(link_target, "/init.d/50-homeplus") != NULL, "replaced copy with symlink");
        CHECK(home_boot_script_exists(f->h) == 1, "boot_script_exists true");

        /* Keybinds with old 773, old 139, and unrelated binds */
        char binds_dir[340];
        snprintf(binds_dir, sizeof binds_dir, "%s/lginputhook", f->dir);
        mkdir_p(binds_dir, 0755);
        char bjson[1024];
        snprintf(bjson, sizeof bjson,
                 "{\"773\":{\"action\":\"launch\",\"id\":\"com.github.pmiraka.homeplus\"},"
                 "\"139\":{\"action\":\"exec\",\"command\":\"sh %s/settings-key.sh\"},"
                 "\"1\":{\"action\":\"launch\",\"id\":\"netflix\"}}", f->svc_dir);
        write_file_atomic(f->binds_file, bjson, strlen(bjson), 0644);

        CHECK(home_upgrade_binds(f->h) == 2, "upgraded 2 old binds");
        char *raw = read_file_all(f->binds_file, 8192, NULL);
        cJSON *b = cJSON_Parse(raw);
        free(raw);
        CHECK(b && strcmp(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(
                              cJSON_GetObjectItemCaseSensitive(b, "773"), "action")), "exec") == 0, "773 upgraded to exec");
        CHECK(b && strcmp(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(
                              cJSON_GetObjectItemCaseSensitive(b, "1"), "id")), "netflix") == 0, "unrelated bind kept");
        cJSON_Delete(b);

        /* Corrupt keybinds.json left untouched */
        char *good_binds = read_file_all(f->binds_file, 8192, NULL);
        write_file_atomic(f->binds_file, "{ \"773\": ", 9, 0644);
        OpRes br = sync_home_set(f, "{\"settingsKey\":true}");
        CHECK(br.done && !br.ok && strstr(br.err, "valid JSON") != NULL, "corrupt keybinds rejected: %s", br.err);
        char *still_bad = read_file_all(f->binds_file, 64, NULL);
        CHECK(still_bad && strcmp(still_bad, "{ \"773\": ") == 0, "corrupt file untouched byte-for-byte");
        free(still_bad);
        write_file_atomic(f->binds_file, good_binds, strlen(good_binds), 0644);
        free(good_binds);

        /* Elevation files: own, old, other */
        char roles[340], own_role[400], old_role[400], other_role[400];
        snprintf(roles, sizeof roles, "%s/roles.d", f->elev_dir);
        mkdir_p(roles, 0755);
        snprintf(own_role, sizeof own_role, "%s/%s.service.json", roles, HOME_NATIVE_ID);
        snprintf(old_role, sizeof old_role, "%s/%s.service.json", roles, HOME_OLD_ID);
        snprintf(other_role, sizeof other_role, "%s/org.webosbrew.hbchannel.service.json", roles);
        write_file_atomic(own_role, "{}", 2, 0644);
        write_file_atomic(old_role, "{}", 2, 0644);
        write_file_atomic(other_role, "{}", 2, 0644);

        /* Uninstall! */
        OpRes ur = { 0 };
        home_uninstall(f->h, on_json_cb, &ur);
        pump_until(f->loop, &ur.done, 3000);
        CHECK(ur.done && ur.ok, "uninstall ok: %s", ur.err);
        CHECK(cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(ur.json, "bootScript")), "bootScript removed");
        CHECK(cJSON_GetNumberValue(cJSON_GetObjectItemCaseSensitive(ur.json, "inputhookBinds")) == 2, "2 binds dropped");
        CHECK(cJSON_GetNumberValue(cJSON_GetObjectItemCaseSensitive(ur.json, "elevationFiles")) == 1, "1 old elevation dropped");
        cJSON_Delete(ur.json);

        CHECK(access(init_copy, F_OK) != 0, "50-homeplus removed");
        CHECK(access(other_init, F_OK) == 0, "90-other kept");
        CHECK(access(boot_log, F_OK) != 0 && access(boots_log, F_OK) != 0, "boot logs removed");
        CHECK(access(f->cfg_dir, F_OK) != 0, "config dir removed");
        CHECK(access(old_role, F_OK) != 0, "old role dropped immediately");
        CHECK(access(own_role, F_OK) == 0, "own role kept until dev/remove");
        CHECK(access(other_role, F_OK) == 0, "other role kept");

        /* Wait for uninstall_delay (40ms) -> dev/remove called, own_role still kept while appinfo.json exists */
        UNTIL(f, f->dev_removes, 5000);
        pump_ms(f->loop, 60);
        CHECK(f->dev_removes == 1, "dev/remove requested");
        CHECK(access(own_role, F_OK) == 0, "own role still present while manifest exists");

        /* Remove manifest -> poller cleans own_role and calls ls-control scan-services */
        char manifest[360];
        snprintf(manifest, sizeof manifest, "%s/appinfo.json", f->app_dir);
        unlink(manifest);
        UNTIL(f, has(f->events, "ls-control scan-services"), 5000);
        CHECK(access(own_role, F_OK) != 0, "own role cleaned after manifest gone");
        CHECK(access(other_role, F_OK) == 0, "other role still kept");
        CHECK(has(f->events, "ls-control scan-services"), "ls-control scan-services ran");

        /* After uninstalling, LG Home foreground must NOT trigger takeover */
        int before_l = f->launches;
        home_on_foreground(f->h, HOME_LG_ID);
        pump_ms(f->loop, 30);
        CHECK(f->launches == before_l, "no takeover after uninstall");

        hf_free(f);
    }
}

static void test_foreground_quit_return_and_standby_wake(void)
{
    HomeFix *f = hf_new(0, 60000, 0);
    cJSON *cfg = cJSON_Parse("{\"homeAsked\":true,\"homeMode\":\"watch\",\"homeOverride\":true}");
    hf_write_cfg(cfg, f);
    cJSON_Delete(cfg);

    /* 1. Watch takeover when LG Home appears */
    home_on_foreground(f->h, HOME_LG_ID);
    pump_ms(f->loop, 30);
    CHECK(f->launches == 1 && strcmp(f->last_launch, HOME_NATIVE_ID) == 0, "LG Home triggers takeover");
    home_on_foreground(f->h, HOME_NATIVE_ID);

    /* 2. Wake event emitted when Home+ launches behind another app, NOT when already in front */
    home_on_app_life_event(f->h, HOME_NATIVE_ID, "launch");
    CHECK(f->wakes_emitted == 0, "no wake emitted when already in front");
    home_on_foreground(f->h, "netflix");
    home_on_app_life_event(f->h, HOME_NATIVE_ID, "launch");
    CHECK(f->wakes_emitted == 1, "wake emitted when behind netflix");
    home_on_app_life_event(f->h, HOME_NATIVE_ID, "foreground"); /* clear coming */

    /* 3. App quit triggers Home+ after 50ms grace */
    int before_l = f->launches;
    home_on_app_life_event(f->h, "netflix", "close");
    home_on_app_life_event(f->h, "netflix", "stop");
    int64_t left = monotonic_ms();
    home_on_no_foreground(f->h);
    pump_ms(f->loop, 20);
    CHECK(f->launches == before_l || monotonic_ms() - left >= 50, "waits 50ms grace");
    UNTIL(f, f->launches > before_l, 2000);
    CHECK(f->launches == before_l + 1 && strcmp(f->last_launch, HOME_NATIVE_ID) == 0,
          "launches Home+ after 50ms quit grace");
    home_on_foreground(f->h, HOME_NATIVE_ID);

    /* 4. Another app coming during 50ms grace cancels quit-return */
    home_on_foreground(f->h, "netflix");
    before_l = f->launches;
    home_on_app_life_event(f->h, "netflix", "stop");
    home_on_no_foreground(f->h);
    home_on_app_life_event(f->h, "youtube", "launch");
    pump_ms(f->loop, 90);
    CHECK(f->launches == before_l, "coming youtube cancels quit-return");
    home_on_app_life_event(f->h, "youtube", "stop");

    /* 5. Standby wake: Home+ before standby -> Active Standby -> Active -> Live TV -> Home+ after 650ms */
    home_on_power_state(f->h, "Active", 0);
    home_on_foreground(f->h, HOME_NATIVE_ID);
    home_on_power_state(f->h, "Active Standby", 0);
    home_on_power_state(f->h, "Active", 0);
    before_l = f->launches;
    home_on_foreground(f->h, "com.webos.app.livetv");
    UNTIL(f, f->launches > before_l, 3000);
    CHECK(f->launches == before_l + 1 && strcmp(f->last_launch, HOME_NATIVE_ID) == 0,
          "standby wake into Live TV restores Home+");
    home_on_foreground(f->h, HOME_NATIVE_ID);

    /* 6. Manual Home+ close (tvOn=true) is NOT remembered at standby */
    home_on_power_state(f->h, "Active", 0);
    home_on_foreground(f->h, HOME_NATIVE_ID);
    home_on_app_life_event(f->h, HOME_NATIVE_ID, "close");
    home_on_no_foreground(f->h);
    home_on_power_state(f->h, "Active Standby", 0);
    home_on_power_state(f->h, "Active", 0);
    before_l = f->launches;
    home_on_foreground(f->h, "com.webos.app.livetv");
    pump_ms(f->loop, 750);
    CHECK(f->launches == before_l, "manual Home+ close not remembered at standby");

    /* 7. Power-off close (tvOn=false) IS remembered at standby */
    home_on_foreground(f->h, HOME_NATIVE_ID);
    home_on_power_state(f->h, "Active", 1); /* processing: Request Power Off -> tvOn=0 */
    home_on_app_life_event(f->h, HOME_NATIVE_ID, "close");
    home_on_no_foreground(f->h);
    home_on_power_state(f->h, "Active Standby", 0);
    home_on_power_state(f->h, "Active", 0);
    before_l = f->launches;
    home_on_foreground(f->h, "com.webos.app.livetv");
    UNTIL(f, f->launches > before_l, 3000);
    CHECK(f->launches == before_l + 1, "power-off close remembered at standby");

    /* 8. With Home+ the TV's own default Home app, LG Home in front was asked for */
    put(f->cfg_file, "{\"homeAsked\":true,\"defaultHomeEnabled\":true}");
    before_l = f->launches;
    home_on_foreground(f->h, HOME_LG_ID);
    pump_ms(f->loop, 60);
    CHECK(f->launches == before_l, "LG Home stays where it's opened on purpose");

    hf_free(f);
}

/* ------------------------------------------------------------------ Each request is answered, once */

static char trial_id[64];

static void with_redirect(HomeFix *f)
{
    OpRes r = sync_home_set(f, "{\"mode\":\"redirect\",\"asked\":true}");
    CHECK(r.ok, "No Flash on: %s", r.err);
}

static void with_trial(HomeFix *f)
{
    OpRes r = sync_home_set(f, "{\"trial\":\"start\",\"mode\":\"redirect\"}");
    CHECK(r.ok, "a trial: %s", r.err);
    snprintf(trial_id, sizeof trial_id, "%s", state_of(f, "trialId"));
}

static void with_started(HomeFix *f)
{
    home_start(f->h);
    pump_ms(f->loop, 5);
}

/* LG Input Hook is installed, with Home+'s bind for the Settings key, and isn't running: its start-up script failed once,
 * and deleted itself. The TV has been on for a while. */
static void put_stopped_hook(HomeFix *f)
{
    char binds[500];
    snprintf(binds, sizeof binds, "%s/lginputhook", f->dir);
    mkdir_p(binds, 0755);
    snprintf(binds, sizeof binds, "{\"139\":{\"action\":\"exec\",\"command\":\"sh %s/lginputhook/homeplus-settings.sh\"}}", f->dir);
    put(f->binds_file, binds);
    mkdir_p(f->hook_service, 0755);
    unlink(f->hook_mark);
    put(f->uptime_file, "100.00 100.00\n");
}

static void put_chooser(HomeFix *f, int there)
{
    char dir[400], file[440];
    snprintf(dir, sizeof dir, "%s/applications/" HOME_CHOOSER_ID, f->dir);
    snprintf(file, sizeof file, "%s/appinfo.json", dir);
    if (!there) {
        rm_rf(dir);
        return;
    }
    mkdir_p(dir, 0755);
    put(file, "{\"id\":\"" HOME_CHOOSER_ID "\"}");
}

static void with_chooser(HomeFix *f)
{
    put_chooser(f, 1);
    with_started(f);
}

static void go_state(HomeFix *f, OpRes *r) { home_state(f->h, on_json_cb, r); }
static void go_apply(HomeFix *f, OpRes *r) { home_apply_mode(f->h, on_step_cb, r); }
static void go_startup(HomeFix *f, OpRes *r) { home_startup(f->h, on_json_cb, r); }
static void go_uninstall(HomeFix *f, OpRes *r) { home_uninstall(f->h, on_json_cb, r); }
static void go_quick_settings(HomeFix *f, OpRes *r) { home_quick_settings(f->h, on_answer_cb, r); }
static void go_input_picker(HomeFix *f, OpRes *r) { home_input_picker(f->h, on_answer_cb, r); }

static void go_restore(HomeFix *f, OpRes *r)
{
    char body[160];
    snprintf(body, sizeof body, "{\"trial\":\"restore\",\"trialId\":\"%s\"}", trial_id);
    ask_set(f, body, r);
}

static void go_override(HomeFix *f, const char *json, OpRes *r)
{
    cJSON *p = cJSON_Parse(json);
    home_set_override(f->h, p, on_json_cb, r);
    cJSON_Delete(p);
}

static void go_override_on(HomeFix *f, OpRes *r) { go_override(f, "{\"mode\":\"redirect\"}", r); }
static void go_override_off(HomeFix *f, OpRes *r) { go_override(f, "{\"enabled\":false}", r); }

typedef struct {
    const char *name;
    int native, filter;        /* LG's home is a native app, and configd has the compositor's list (the C3) */
    void (*before)(HomeFix *f);
    const char *body;          /* POST /api/home's, or */
    void (*go)(HomeFix *f, OpRes *r);
    int fails;                 /* (this TV has no default Home app) */
    int after;                 /* it goes on once it has answered: for so many steps of the loop */
} Op;

static const Op OPS[] = {
    { "the state", .go = go_state },
    { "No Flash on", .body = "{\"mode\":\"redirect\",\"asked\":true}" },
    { "No Flash off", .before = with_redirect, .body = "{\"mode\":\"off\"}" },
    { "watch, over a redirect left there", .before = with_left_redirect, .body = "{\"mode\":\"watch\"}" },
    { "No Flash on a C3", .native = 1, .filter = 1, .before = with_started, .body = "{\"mode\":\"redirect\"}" },
    { "the Settings and Input keys", .native = 1, .filter = 1, .before = with_started, .body = "{\"settingsKey\":true,\"inputKey\":true}" },
    { "a key, and LG Input Hook started for it", .before = put_stopped_hook, .body = "{\"settingsKey\":true}" },
    { "the default Home app on", .body = "{\"defaultHome\":true}", .fails = 1 },
    { "the default Home app off", .before = with_redirect, .body = "{\"defaultHome\":false}" },
    { "Home Chooser asked", .before = with_chooser, .body = "{\"chooser\":true}" },
    { "a trial", .body = "{\"trial\":\"start\",\"mode\":\"redirect\"}" },
    { "a trial ended", .before = with_trial, .go = go_restore },
    { "setHomeOverride on", .before = with_redirect, .go = go_override_on },
    { "setHomeOverride off", .before = with_redirect, .go = go_override_off },
    { "startup", .go = go_startup },
    { "the mode applied", .before = with_left_redirect, .go = go_apply },
    { "Quick Settings", .go = go_quick_settings },
    { "the Input picker", .go = go_input_picker },
    { "Remove Home+", .before = with_redirect, .go = go_uninstall, .after = 12 },
};
enum { NOPS = sizeof OPS / sizeof *OPS };

static HomeFix *tv_for(const Op *op)
{
    HomeFix *f = hf_new(!op->native, 0, op->filter);
    if (op->before) op->before(f);
    f->calls = 0;
    return f;
}

static void start_op(const Op *op, HomeFix *f, OpRes *r)
{
    if (op->body) ask_set(f, op->body, r);
    else op->go(f, r);
}

/* A call that can't even be started (the bus is gone, or there's no memory), each of them in turn */
static void test_calls_that_cannot_start(void)
{
    for (const Op *op = OPS; op < OPS + NOPS; op++) {
        for (int n = 1, made = n; made >= n; n++) {
            HomeFix *f = tv_for(op);
            f->refuse_call = n;
            OpRes r = { 0 };
            start_op(op, f, &r);
            UNTIL(f, r.done, 5000);
            for (int i = 0; i <= op->after; i++) loop_step(f->loop, 10);
            CHECK(r.done == 1, "%s, its call %d not made: called back %d times", op->name, n, r.done);
            made = f->calls;
            if (made < n) CHECK(r.ok == !op->fails, "%s: %s", op->name, r.err);
            hf_free(f);
            CHECK(r.done == 1, "%s, its call %d not made: called back %d times in all", op->name, n, r.done);
            cJSON_Delete(r.json);
        }
    }
}

static void test_answers_at_once(void)
{
    for (const Op *op = OPS; op < OPS + NOPS; op++) {
        HomeFix *f = tv_for(op);
        f->at_once = 1;
        OpRes r = { 0 };
        start_op(op, f, &r);
        UNTIL(f, r.done, 5000);
        for (int i = 0; i <= op->after; i++) loop_step(f->loop, 10);
        CHECK(r.done == 1 && r.ok == !op->fails, "%s: called back %d times, %s", op->name, r.done, r.err);
        hf_free(f);
        cJSON_Delete(r.json);
    }
}

/* The service ends after each step of a request in turn */
static void test_freed_under_way(void)
{
    for (const Op *op = OPS; op < OPS + NOPS; op++) {
        for (int steps = 0, over = 0; !over; steps++) {
            HomeFix *f = tv_for(op);
            OpRes r = { 0 };
            start_op(op, f, &r);
            int left = op->after;
            for (int i = 0; i < steps && !over; i++) {
                if (r.done && !left--) over = 1;
                else loop_step(f->loop, 25);
            }
            hf_free(f);
            CHECK(r.done == 1, "%s, freed after %d steps: called back %d times", op->name, steps, r.done);
            cJSON_Delete(r.json);
        }
    }
}

/* Another request comes while the first is under way */
static void test_two_at_a_time(void)
{
    for (const Op *a = OPS; a < OPS + NOPS; a++) {
        for (const Op *b = OPS; b < OPS + NOPS; b++) {
            HomeFix *f = tv_for(a);
            OpRes first = { 0 }, second = { 0 };
            start_op(a, f, &first);
            loop_step(f->loop, 5);
            start_op(b, f, &second);
            UNTIL(f, first.done && second.done, 8000);
            pump_ms(f->loop, 2);
            CHECK(first.done == 1 && second.done == 1, "%s, then %s: called back %d and %d times", a->name, b->name, first.done, second.done);
            CHECK(first.ok == !a->fails, "%s, with %s after it: %s", a->name, b->name, first.err);
            hf_free(f);
            CHECK(first.done == 1 && second.done == 1, "%s, then %s: called back %d and %d times in all", a->name, b->name, first.done, second.done);
            cJSON_Delete(first.json);
            cJSON_Delete(second.json);
        }
    }
}

static void others_refused(HomeFix *f)
{
    const char *const BODIES[] = { "{\"mode\":\"off\"}", "{\"mode\":\"watch\"}", "{\"settingsKey\":true}", "{\"onboarded\":true}",
                                   "{\"trial\":\"start\",\"mode\":\"watch\"}", "{\"defaultHome\":true}" };
    for (size_t i = 0; i < sizeof BODIES / sizeof *BODIES; i++) {
        OpRes r = sync_home_set(f, BODIES[i]);
        CHECK(!r.ok && !strcmp(r.err, "A Home change is already in progress"), "%s: %s", BODIES[i], r.err);
    }
    const char *const OVERRIDES[] = { "{\"enabled\":false}", "{\"mode\":\"watch\"}" };
    for (size_t i = 0; i < sizeof OVERRIDES / sizeof *OVERRIDES; i++) {
        OpRes r = sync_set_override(f, OVERRIDES[i]);
        CHECK(!r.ok && !r.json && !strcmp(r.err, "A Home change is already in progress"), "setHomeOverride %s: %s", OVERRIDES[i], r.err);
    }
}

/* A change to Home is refused while another is under way; what applies the mode waits its turn */
static void test_changes_do_not_overlap(void)
{
    HomeFix *f = hf_new(1, 0, 0);
    char hold[300];
    snprintf(hold, sizeof hold, "%s/hold-mount", f->dir);
    put(hold, "");
    OpRes r = { 0 }, applied = { 0 }, again = { 0 };
    ask_set(f, "{\"mode\":\"redirect\",\"asked\":true}", &r);
    UNTIL(f, has(f->events, "mount --bind"), 5000);
    CHECK(!r.done, "the change waits for its mount");

    others_refused(f);
    CHECK(!r.done, "still at it");

    home_apply_mode(f->h, on_step_cb, &applied);
    home_apply_mode(f->h, on_step_cb, &again);
    pump_ms(f->loop, 30);
    CHECK(!applied.done && !again.done, "one at a time");
    unlink(hold);
    UNTIL(f, r.done && applied.done && again.done, 5000);
    CHECK(r.ok && applied.ok && again.ok, "all done: %s%s%s", r.err, applied.err, again.err);
    CHECK(count_of(f->events, "mount --bind") == 1, "mounted once");
    CHECK(!strcmp(state_of(f, "mode"), "redirect"), "on: %s", state_of(f, "mode"));
    r = sync_home_set(f, "{\"mode\":\"watch\"}");
    CHECK(r.ok, "and the next change goes: %s", r.err);
    hf_free(f);

    /* the same while the TV's asked whether it has a default Home app (this one hasn't) */
    f = hf_new(1, 0, 0);
    f->hold = "/getProfiles";
    r = (OpRes){ 0 };
    ask_set(f, "{\"defaultHome\":true}", &r);
    others_refused(f);
    let_go(f);
    UNTIL(f, r.done, 5000);
    CHECK(r.done == 1 && !r.ok && !strcmp(state_of(f, "defaultHomeEnabled"), "false"), "it stays off: %s", r.err);
    CHECK(!strcmp(state_of(f, "mode"), "off"), "with the Home button as it was: %s", state_of(f, "mode"));
    r = sync_home_set(f, "{\"mode\":\"watch\"}");
    CHECK(r.ok && !strcmp(state_of(f, "mode"), "watch"), "and the next change goes: %s", r.err);
    hf_free(f);
}

/* ------------------------------------------------------------------ What Home+ writes on the TV */

/* The page may be mounted already, from the run before: it's written in place, and not mounted over again */
static void test_redirect_page_in_place(void)
{
    HomeFix *f = hf_new(1, 0, 0);
    char page[340], line[600];
    struct stat before, after;
    snprintf(page, sizeof page, "%s/home-redirect.html", f->cfg_dir);
    StrBuf old;
    sb_init(&old);
    for (int i = 0; i < 400; i++) sb_puts(&old, "a longer page than Home+'s\n");
    put(page, old.data);
    sb_free(&old);
    CHECK(stat(page, &before) == 0, "the page of the run before");
    snprintf(line, sizeof line, "/dev/a %s ext4 rw,relatime 0 0\n", f->lg_main); /* (a space in it is only this stand-in's) */
    put(f->mounts_file, line);
    put(f->cfg_file, "{\"homeTarget\":\"com.example.tv\"}");

    f->hold = "/closeByAppId";
    OpRes r = { 0 };
    ask_set(f, "{\"mode\":\"redirect\",\"asked\":true}", &r);
    UNTIL(f, has(f->events, "closeByAppId"), 5000);
    CHECK(!r.done && !has(f->log, "no-flash mode on"), "LG's home is closed first");
    let_go(f);
    UNTIL(f, r.done, 5000);
    CHECK(r.ok && has(f->log, "no-flash mode on: "), "then it's on: %s", r.err);
    CHECK(!has(f->events, "mount "), "not mounted again");
    CHECK(stat(page, &after) == 0 && after.st_ino == before.st_ino, "the same file");
    char *have = text_of(page), *want = home_redirect_page("com.example.tv");
    CHECK(!strcmp(have, want) && strstr(want, "var ids = [\"com.example.tv\"], bridges = [];\n"), "the page for homeTarget: %s", have);
    free(have);
    free(want);
    hf_free(f);
}

/* LG Input Hook's file as JSON.stringify(binds, null, 2) writes it: that's how it was, and its app reads it. Only what's
 * Home+'s changes: a bind that merely mentions Home+ is its owner's. */
static void test_binds_and_scripts_to_the_byte(void)
{
    static const char GIVEN[] =
        "{\"773\":{\"action\":\"launch\",\"id\":\"com.github.pmiraka.homeplus\"},\"note\":\"é \\\\ \\\" \\u0007 \\t / <\",\"500\":{\"action\":\"exec\","
        "\"command\":\"luna-send -n 1 luna://com.webos.applicationManager/launch '{\\\"id\\\":\\\"com.github.pbalazaar.homeplus\\\"}'\"},\"01\":{},"
        "\"1\":{\"action\":\"launch\",\"id\":\"netflix\",\"more\":[1,2.5,[],{},{\"10\":true,\"b\":null,\"9\":false}]},"
        "\"139\":{\"action\":\"exec\",\"command\":\"sh %s/settings-key.sh\"}}";
    static const char WANT[] =
        "{\n"
        "  \"1\": {\n"
        "    \"action\": \"launch\",\n"
        "    \"id\": \"netflix\",\n"
        "    \"more\": [\n"
        "      1,\n"
        "      2.5,\n"
        "      [],\n"
        "      {},\n"
        "      {\n"
        "        \"9\": false,\n"
        "        \"10\": true,\n"
        "        \"b\": null\n"
        "      }\n"
        "    ]\n"
        "  },\n"
        "  \"139\": {\n"
        "    \"action\": \"exec\",\n"
        "    \"command\": \"sh %s/homeplus-settings.sh\"\n"
        "  },\n"
        "  \"500\": {\n"
        "    \"action\": \"exec\",\n"
        "    \"command\": \"luna-send -n 1 luna://com.webos.applicationManager/launch '{\\\"id\\\":\\\"com.github.pbalazaar.homeplus\\\"}'\"\n"
        "  },\n"
        "  \"773\": {\n"
        "    \"action\": \"exec\",\n"
        "    \"command\": \"sh %s/homeplus-home.sh\"\n"
        "  },\n"
        "  \"note\": \"é \\\\ \\\" \\u0007 \\t / <\",\n"
        "  \"01\": {}\n"
        "}";
    HomeFix *f = hf_new(1, 0, 0);
    char hook[300], file[340], text[4096], want[4096];
    struct stat st, again;
    snprintf(hook, sizeof hook, "%s/lginputhook", f->dir);
    mkdir_p(hook, 0755);
    snprintf(text, sizeof text, GIVEN, f->svc_dir);
    write_file_atomic(f->binds_file, text, strlen(text), 0600);

    /* (a Home bind made for Home+ in Home Chooser's time stays as it was made) */
    put_chooser(f, 1);
    CHECK(home_upgrade_binds(f->h) == 1 && has(f->binds_file, "com.github.pmiraka.homeplus"), "only the Settings key's");
    put_chooser(f, 0);
    write_file_atomic(f->binds_file, text, strlen(text), 0600);
    log_init(f->log);
    CHECK(home_upgrade_binds(f->h) == 2, "Home+'s two older binds");
    snprintf(want, sizeof want, WANT, hook, hook);
    char *have = text_of(f->binds_file);
    CHECK(!strcmp(have, want), "keybinds.json:\n%s", have);
    free(have);
    CHECK(stat(f->binds_file, &st) == 0 && (st.st_mode & 0777) == 0600, "its mode kept: %o", st.st_mode & 0777);
    CHECK(has(f->log, " LG Input Hook binds now work without Home+: [\"139\",\"773\"]\n"), "said in the log");
    CHECK(home_upgrade_binds(f->h) == 0 && stat(f->binds_file, &again) == 0 && again.st_ino == st.st_ino, "and then left alone");

    const struct { const char *name, *line; char then[600]; } scripts[] = {
        { "homeplus-home.sh", "Home button, run by LG Input Hook: Home+, or LG's home screen once Home+ is gone.", "" },
        { "homeplus-settings.sh", "Settings button, run by LG Input Hook: Home+'s Control Center, or LG's Quick Settings once Home+ is gone.", "" },
        { "homeplus-input.sh", "Input button, run by LG Input Hook: Home+'s inputs, or LG's Input picker once Home+ is gone.", "" },
    };
    char then[3][900];
    snprintf(then[0], sizeof then[0],
             "%s/homeplus-key home 2>/dev/null && exit\n"
             "[ -f %s/appinfo.json ] && exec luna-send -n 1 luna://com.webos.applicationManager/launch '{\"id\":\"com.github.pbalazaar.homeplus\"}'\n"
             "exec luna-send -n 1 luna://com.webos.applicationManager/launch '{\"id\":\"com.webos.app.home\"}'\n", f->svc_dir, f->app_dir);
    snprintf(then[1], sizeof then[1],
             "%s/homeplus-key settings 2>/dev/null && exit\n"
             "exec luna-send -n 1 luna://com.webos.service.systemUIManager/launch '{\"appId\":\"com.webos.app.quicksettings\"}'\n", f->svc_dir);
    snprintf(then[2], sizeof then[2],
             "%s/homeplus-key input 2>/dev/null && exit\n"
             "exec luna-send -n 1 luna://com.webos.service.systemUIManager/launch '{\"appId\":\"com.webos.app.quickinputpicker\"}'\n", f->svc_dir);
    for (int i = 0; i < 3; i++) {
        snprintf(file, sizeof file, "%s/%s", hook, scripts[i].name);
        snprintf(want, sizeof want, "#!/bin/sh\n# Home+'s %s\n%s", scripts[i].line, then[i]);
        have = text_of(file);
        CHECK(!strcmp(have, want), "%s:\n%s", scripts[i].name, have);
        CHECK(stat(file, &st) == 0 && (st.st_mode & 0777) == 0755, "%s can be run: %o", scripts[i].name, st.st_mode & 0777);
        free(have);
    }

    /* an update of Home+ brings its scripts up to date */
    put(file, "#!/bin/sh\n# another version's\n");
    CHECK(home_upgrade_binds(f->h) == 0 && !has(file, "another version's"), "%s made again", file);
    hf_free(f);
}

/* A key's button turned on and off: someone else's bind is only replaced when it's turned on, and never taken away */
static void test_key_buttons(void)
{
    HomeFix *f = hf_new(0, 0, 0);
    OpRes r = sync_home_set(f, "{\"settingsKey\":true}");
    CHECK(!r.ok && !strcmp(r.err, "LG Input Hook isn't installed"), "nothing to take the key: %s", r.err);
    char hook[300], want[600];
    snprintf(hook, sizeof hook, "%s/lginputhook", f->dir);
    mkdir_p(hook, 0755);

    r = sync_home_set(f, "{\"inputKey\":true}");
    CHECK(r.ok, "LG Input Hook with no binds yet: %s", r.err);
    snprintf(want, sizeof want, "{\n  \"241\": {\n    \"action\": \"exec\",\n    \"command\": \"sh %s/homeplus-input.sh\"\n  }\n}", hook);
    char *have = text_of(f->binds_file);
    CHECK(!strcmp(have, want), "keybinds.json:\n%s", have);
    free(have);
    CHECK(!strcmp(state_of(f, "inputKey"), "{\"available\":true,\"on\":true}"), "on: %s", state_of(f, "inputKey"));
    CHECK(has(f->log, " input key: Home+\n"), "said in the log");

    put(f->binds_file, "{\"241\":{\"action\":\"exec\",\"command\":\"echo mine\"}}");
    r = sync_home_set(f, "{\"inputKey\":false}");
    CHECK(r.ok && has(f->binds_file, "echo mine"), "another's bind stays: %s", r.err);
    CHECK(has(f->cfg_file, "\"inputKey\":false") && has(f->log, " input key: LG\n"), "off");
    r = sync_home_set(f, "{\"inputKey\":true}");
    CHECK(r.ok && !has(f->binds_file, "echo mine") && has(f->binds_file, "homeplus-input.sh"), "turned on, the key is Home+'s");
    r = sync_home_set(f, "{\"inputKey\":false}");
    have = text_of(f->binds_file);
    CHECK(r.ok && !strcmp(have, "{}"), "off, its bind goes: %s", have);
    free(have);
    hf_free(f);
}

/* ------------------------------------------------------------------ LG Input Hook, when it isn't running */

#define ON "{\"available\":true,\"on\":true}"
#define OFF "{\"available\":true,\"on\":false}"
#define NO_KEY "{\"available\":false,\"on\":false}"

/* How often Home+ has asked it to start */
static int hook_starts(const HomeFix *f)
{
    return count_of(f->events, "start {}\n");
}

/* Home+'s bind is there and nothing takes the key: Home+ starts it, once, and says what it answered, also in the history,
 * which a restart of the TV doesn't empty */
static void test_stopped_hook_is_started(void)
{
    static const char SAID[] = "LG Input Hook wasn't running. Its start said {\"returnValue\":true,\"response\":\"Started.\"}, and it's loaded now\n";
    HomeFix *f = hf_new(0, 0, 0);
    char want[300];
    put_stopped_hook(f);
    char *binds = text_of(f->binds_file);
    home_start(f->h);
    UNTIL(f, access(f->hook_mark, F_OK) == 0, 3000);
    CHECK(hook_starts(f) == 1 && !strcmp(state_of(f, "settingsKey"), ON), "started: %d times, %s", hook_starts(f), state_of(f, "settingsKey"));
    CHECK(has(f->log, SAID), "said in the log");
    snprintf(want, sizeof want, " boot 3f2a9c1e up 100s: %s", SAID);
    CHECK(has(f->boots_log, want), "and in the history");
    pump_ms(f->loop, 700);
    hf_restart(f);
    home_start(f->h);
    pump_ms(f->loop, 200);
    CHECK(hook_starts(f) == 1, "once it's loaded, no more: %d", hook_starts(f));
    CHECK(is_text(f->binds_file, binds), "the binds are as they were");
    free(binds);
    hf_free(f);
}

static void test_hook_left_alone(void)
{
    static const char *const CASES[] = { "it's loaded", "none of its binds is Home+'s", "it has no binds", "it isn't installed", "Home+ isn't root" };
    for (int i = 0; i < 5; i++) {
        HomeFix *f = hf_new(0, 0, 0);
        put_stopped_hook(f);
        if (i == 0) put(f->hook_mark, "");
        if (i == 1) put(f->binds_file, "{\"139\":{\"action\":\"exec\",\"command\":\"echo mine\"},\"500\":{\"action\":\"launch\",\"id\":\"com.github.pbalazaar.homeplus\"}}");
        if (i == 2) unlink(f->binds_file);
        if (i == 3) rm_rf(f->hook_service);
        f->root = i != 4;
        char *binds = text_of(f->binds_file);
        home_start(f->h);
        pump_ms(f->loop, 250);
        CHECK(!hook_starts(f) && !has(f->log, "LG Input Hook"), "%s: nothing's asked of it", CASES[i]);
        CHECK(is_text(f->binds_file, binds), "%s: the binds are as they were", CASES[i]);
        free(binds);
        hf_free(f);
    }

    /* How long the TV has been on can't be told: it has its whole minute */
    HomeFix *f = hf_new(0, 0, 0);
    put_stopped_hook(f);
    unlink(f->uptime_file);
    home_start(f->h);
    pump_ms(f->loop, 250);
    CHECK(!hook_starts(f), "not yet");
    hf_free(f);
}

/* A bind of Home+'s made while the service runs (LG Input Hook's app makes this one) */
static void test_hook_started_for_a_new_bind(void)
{
    HomeFix *f = hf_new(0, 0, 0);
    put_stopped_hook(f);
    unlink(f->binds_file);
    home_start(f->h);
    pump_ms(f->loop, 100);
    CHECK(!hook_starts(f), "there's none yet");
    put(f->binds_file, "{\"773\":{\"action\":\"launch\",\"id\":\"com.github.pbalazaar.homeplus\"}}");
    UNTIL(f, access(f->hook_mark, F_OK) == 0, 5000);
    CHECK(hook_starts(f) == 1 && has(f->binds_file, "homeplus-home.sh"), "then it's started: %d", hook_starts(f));
    hf_free(f);
}

/* It's asked three times in a start-up of the TV, not for ever, and then its keys aren't said to be Home+'s */
static void test_hook_that_does_not_start(void)
{
    static const char *const SAID[] = { "{\"returnValue\":false,\"errorText\":\"Message status unknown.\"}", "{\"returnValue\":true,\"response\":\"Started.\"}" };
    for (int fails = 1; fails <= 2; fails++) {
        HomeFix *f = hf_new(0, 0, 0);
        char want[300];
        put_stopped_hook(f);
        f->hook_fails = fails;
        home_start(f->h);
        UNTIL(f, hook_starts(f) == 3, 5000);
        pump_ms(f->loop, 500);
        CHECK(hook_starts(f) == 3, "three times: %d", hook_starts(f));
        CHECK(!strcmp(state_of(f, "settingsKey"), OFF), "not on: %s", state_of(f, "settingsKey"));
        snprintf(want, sizeof want, "LG Input Hook wasn't running. Its start said %s, and it still isn't loaded\n", SAID[fails - 1]);
        CHECK(count_of(f->log, want) == 3 && count_of(f->boots_log, want) == 3, "said each time: %d", count_of(f->boots_log, want));

        /* nor again when the service is, in the same start-up of the TV */
        hf_restart(f);
        home_start(f->h);
        pump_ms(f->loop, 400);
        CHECK(hook_starts(f) == 3 && !strcmp(state_of(f, "settingsKey"), OFF), "no more: %d, %s", hook_starts(f), state_of(f, "settingsKey"));

        /* its owner's own press is another matter: it's tried, and why it didn't work is said. The bind stays. */
        OpRes r = sync_home_set(f, "{\"settingsKey\":true}");
        CHECK(!r.ok && !strcmp(r.err, "LG Input Hook didn\xE2\x80\x99t start. Open its app once."), "why: %s", r.err);
        CHECK(hook_starts(f) == 4 && has(f->binds_file, "homeplus-settings.sh"), "asked for, tried: %d", hook_starts(f));
        pump_ms(f->loop, 700);
        CHECK(hook_starts(f) == 4, "once: %d", hook_starts(f));

        /* loaded by something else (its app), the key is Home+'s */
        put(f->hook_mark, "");
        CHECK(!strcmp(state_of(f, "settingsKey"), ON), "on: %s", state_of(f, "settingsKey"));
        unlink(f->hook_mark);

        /* and the next start-up of the TV, with nothing left in /tmp, begins anew (its boot id is the same: the C3's is) */
        CHECK(is_text(f->hook_tries, "..."), "three were counted");
        unlink(f->hook_tries);
        f->hook_fails = 0;
        hf_restart(f);
        home_start(f->h);
        UNTIL(f, access(f->hook_mark, F_OK) == 0, 3000);
        CHECK(hook_starts(f) == 5 && !strcmp(state_of(f, "settingsKey"), ON), "started: %d, %s", hook_starts(f), state_of(f, "settingsKey"));
        hf_free(f);
    }
}

/* Its owner's presses count as tries: a look that was still to come doesn't make one more after them */
static void test_presses_use_up_the_tries(void)
{
    HomeFix *f = hf_new(0, 0, 0);
    put_stopped_hook(f);
    f->hook_fails = 1;
    f->opts.binds_retry_ms = 600;
    hf_restart(f);
    home_start(f->h);
    UNTIL(f, has(f->log, "still isn't loaded"), 3000);
    CHECK(!sync_home_set(f, "{\"settingsKey\":true}").ok && !sync_home_set(f, "{\"settingsKey\":true}").ok, "two presses");
    CHECK(hook_starts(f) == 3, "three tries: %d", hook_starts(f));
    pump_ms(f->loop, 1000);
    CHECK(hook_starts(f) == 3, "and no more by itself: %d", hook_starts(f));
    hf_free(f);
}

/* A key turned on that nothing takes yet: the answer waits until LG Input Hook has started */
static void test_key_button_starts_the_hook(void)
{
    HomeFix *f = hf_new(0, 0, 0);
    put_stopped_hook(f);
    unlink(f->binds_file);
    with_started(f);
    f->hold = "inputhook.service/start";
    OpRes r = { 0 };
    ask_set(f, "{\"inputKey\":true}", &r);
    UNTIL(f, hook_starts(f), 3000);
    pump_ms(f->loop, 700); /* (its new bind is looked at meanwhile) */
    CHECK(!r.done && hook_starts(f) == 1, "it waits: %d", hook_starts(f));
    let_go(f);
    UNTIL(f, r.done, 3000);
    CHECK(r.ok && !strcmp(state_of(f, "inputKey"), ON), "then it's on: %s%s", r.err, state_of(f, "inputKey"));
    unlink(f->hook_mark);
    r = sync_home_set(f, "{\"inputKey\":false}");
    pump_ms(f->loop, 700);
    CHECK(r.ok && hook_starts(f) == 1, "turned off, nothing needs it: %d", hook_starts(f));
    hf_free(f);

    /* one that's being started already isn't asked twice */
    f = hf_new(0, 0, 0);
    put_stopped_hook(f);
    f->hold = "inputhook.service/start";
    home_start(f->h);
    UNTIL(f, hook_starts(f), 3000);
    r = (OpRes){ 0 };
    ask_set(f, "{\"inputKey\":true}", &r);
    pump_ms(f->loop, 100);
    CHECK(!r.done, "it waits for that");
    let_go(f);
    UNTIL(f, r.done, 3000);
    CHECK(r.ok && hook_starts(f) == 1, "started once: %d, %s", hook_starts(f), r.err);
    hf_free(f);

    /* where Home+'s key filter takes the key, nothing waits */
    f = hf_new(0, 0, 1);
    put_stopped_hook(f);
    unlink(f->binds_file);
    with_started(f);
    f->hold = "inputhook.service/start";
    r = sync_home_set(f, "{\"settingsKey\":true}");
    CHECK(r.ok && !strcmp(state_of(f, "settingsKey"), ON), "it's on: %s%s", r.err, state_of(f, "settingsKey"));
    hf_free(f);
}

/* Homebrew Channel ran no start-up scripts (its failsafe mode): one of them may be why the start-up before didn't finish,
 * so Home+ doesn't load LG Input Hook by itself then */
static void test_hook_in_failsafe_mode(void)
{
    for (int late = 0; late <= 1; late++) { /* they only came late: it's looked at again */
        HomeFix *f = hf_new(0, 0, 0);
        char script[380];
        put_stopped_hook(f);
        snprintf(script, sizeof script, "%s/init.d/50-homeplus", f->app_dir);
        unlink(script); /* (one just made would say that Home+ was installed in this start-up) */
        put(f->boots_log, "2026-11-28T14:04:30Z boot 3f2a9c1e up 50s: boot script started\n"); /* (in the start-up before) */
        home_upgrade_binds(f->h); /* (what its bind runs is there: made now, it would have the binds looked at again) */
        home_start(f->h);
        pump_ms(f->loop, 60);
        CHECK(!hook_starts(f) && !strcmp(state_of(f, "settingsKey"), OFF), "left alone: %s", state_of(f, "settingsKey"));
        if (late) {
            mkdir_p(f->script_mark, 0755);
            UNTIL(f, access(f->hook_mark, F_OK) == 0, 3000);
        } else {
            pump_ms(f->loop, 700);
            CHECK(!hook_starts(f) && count_of(f->log, "LG Input Hook") == 1 && has(f->log, "left alone\n"), "said once");
            OpRes r = sync_home_set(f, "{\"settingsKey\":true}");
            CHECK(r.ok, "unless its owner wants it: %s", r.err);
        }
        CHECK(hook_starts(f) == 1 && !strcmp(state_of(f, "settingsKey"), ON), "then it's started: %d, %s", hook_starts(f), state_of(f, "settingsKey"));
        hf_free(f);
    }
}

/* Uninstalled, it leaves its folder, with Home+'s bind in it: that's no LG Input Hook */
static void test_uninstalled_hook(void)
{
    HomeFix *f = hf_new(0, 0, 0);
    char folder[340];
    put_stopped_hook(f);
    char *binds = text_of(f->binds_file);
    rm_rf(f->hook_service);
    CHECK(!strcmp(state_of(f, "settingsKey"), "{\"available\":false,\"on\":false}"), "nothing takes the key: %s", state_of(f, "settingsKey"));
    OpRes r = sync_home_set(f, "{\"settingsKey\":true}");
    CHECK(!r.ok && !strcmp(r.err, "LG Input Hook isn't installed"), "said so: %s", r.err);
    put(f->hook_mark, "");
    CHECK(!strcmp(state_of(f, "settingsKey"), ON), "loaded, it goes on till the TV restarts: %s", state_of(f, "settingsKey"));
    unlink(f->hook_mark);
    r = sync_home_set(f, "{\"settingsKey\":false,\"inputKey\":false}");
    CHECK(r.ok && is_text(f->binds_file, "{}"), "Home+'s bind can always go: %s", r.err);
    snprintf(folder, sizeof folder, "%s/lginputhook", f->dir);
    rm_rf(folder);
    r = sync_home_set(f, "{\"mode\":\"off\",\"startupEnabled\":false,\"settingsKey\":false,\"inputKey\":false}");
    CHECK(r.ok && access(folder, F_OK) != 0, "LG's defaults, with nothing there: %s", r.err);
    hf_free(f);

    /* Home+'s key filter in its place, which makes no binds for it */
    f = hf_new(0, 0, 1);
    put_stopped_hook(f);
    rm_rf(f->hook_service);
    unlink(f->binds_file);
    with_started(f);
    r = sync_home_set(f, "{\"settingsKey\":true}");
    CHECK(r.ok && !strcmp(state_of(f, "settingsKey"), ON) && access(f->binds_file, F_OK) != 0, "the filter takes it: %s", r.err);
    f->kf_refuse = 1;
    r = sync_home_set(f, "{\"inputKey\":true}");
    CHECK(!r.ok && strstr(r.err, "key filter") && !has(f->cfg_file, "inputKey"), "or doesn't: %s", r.err);
    f->kf_refuse = 0;
    put(f->binds_file, binds);
    r = sync_home_set(f, "{\"settingsKey\":false}");
    CHECK(r.ok && !strcmp(state_of(f, "settingsKey"), OFF), "a bind left there doesn't keep it on: %s", state_of(f, "settingsKey"));
    free(binds);
    hf_free(f);
}

/* What can't be written is said, and nothing's left half done */
static void test_files_that_cannot_be_written(void)
{
    HomeFix *f = hf_new(1, 0, 0);
    char hook[300], script[340], inside[380], temp[400];
    static const char BINDS[] = "{\"1\":{\"action\":\"launch\",\"id\":\"netflix\"}}";
    snprintf(hook, sizeof hook, "%s/lginputhook", f->dir);
    snprintf(script, sizeof script, "%s/homeplus-settings.sh", hook);
    snprintf(inside, sizeof inside, "%s/in the way", script);
    mkdir_p(inside, 0755);
    put(f->binds_file, BINDS);

    /* the script its bind would run: no bind, then */
    OpRes r = sync_home_set(f, "{\"settingsKey\":true}");
    CHECK(!r.ok && strstr(r.err, "homeplus-settings.sh"), "no script: %s", r.err);
    char *have = text_of(f->binds_file);
    CHECK(!strcmp(have, BINDS), "the binds are as they were: %s", have);
    free(have);
    CHECK(!has(f->cfg_file, "settingsKey"), "and so is config.json");
    CHECK(home_upgrade_binds(f->h) == 0, "nothing of Home+'s to upgrade");

    /* a Home bind of Home+'s: it isn't turned into one that runs a script that's not there */
    put(f->binds_file, "{\"773\":{\"action\":\"launch\",\"id\":\"com.github.pbalazaar.homeplus\"}}");
    CHECK(home_upgrade_binds(f->h) == 0 && has(f->binds_file, "\"launch\""), "left as it is");
    CHECK(has(f->log, " LG Input Hook binds: cannot write "), "said in the log");
    rm_rf(script);

    /* the binds */
    snprintf(temp, sizeof temp, "%s.%ld.tmp", f->binds_file, (long)getpid());
    mkdir_p(temp, 0755);
    r = sync_home_set(f, "{\"settingsKey\":true}");
    CHECK(!r.ok && strstr(r.err, "keybinds.json"), "no binds: %s", r.err);
    CHECK(!has(f->cfg_file, "settingsKey") && !has(f->binds_file, "homeplus-"), "nothing written");
    rm_rf(temp);

    /* config.json */
    f->fail_write = 1;
    r = sync_home_set(f, "{\"mode\":\"watch\",\"asked\":true}");
    CHECK(!r.ok && !strcmp(r.err, "cannot write config.json: No space left on device"), "no config: %s", r.err);
    OpRes o = sync_set_override(f, "{\"target\":\"x\"}");
    CHECK(!o.ok && !o.json && strstr(o.err, "config.json"), "nor for setHomeOverride: %s", o.err);
    f->fail_write = 0;
    CHECK(!strcmp(state_of(f, "mode"), "off"), "the Home button is as it was: %s", state_of(f, "mode"));

    /* A trial that can't be kept goes on, and can be kept later */
    put(f->binds_file, BINDS);
    with_trial(f);
    char keep[160];
    snprintf(keep, sizeof keep, "{\"trial\":\"keep\",\"trialId\":\"%s\"}", trial_id);
    f->fail_write = 1;
    r = sync_home_set(f, keep);
    CHECK(!r.ok && strstr(r.err, "config.json") && !strcmp(state_of(f, "trialId"), trial_id), "not kept: %s", r.err);
    f->fail_write = 0;
    r = sync_home_set(f, keep);
    CHECK(r.ok && has(f->cfg_file, "\"homeMode\":\"redirect\"") && !*state_of(f, "trialId"), "kept: %s", r.err);
    hf_free(f);
}

/* ------------------------------------------------------------------ Modes, and what's on LG Home's page */

static void test_mode_of_a_config(void)
{
    static const struct { const char *cfg, *mode; } CASES[] = {
        { "{}", "off" }, /* a fresh install: not until it has asked */
        { "{\"homeAsked\":true}", "watch" },
        { "{\"homeMode\":\"\"}", "off" },
        { "{\"homeAsked\":1,\"homeMode\":\"\"}", "watch" },
        { "{\"homeMode\":\"redirect\"}", "redirect" },
        { "{\"homeMode\":\"redirect\",\"homeOverride\":false}", "off" },
        { "{\"homeAsked\":true,\"homeOverride\":null}", "watch" },
        { "{\"homeAsked\":true,\"homeMode\":\"redirect\",\"defaultHomeEnabled\":true}", "system" },
        { "{\"homeAsked\":true,\"homeOverride\":false,\"defaultHomeEnabled\":true}", "off" },
        { "{\"defaultHomeEnabled\":true}", "off" },
    };
    HomeFix *f = hf_new(1, 0, 0);
    for (size_t i = 0; i < sizeof CASES / sizeof *CASES; i++) {
        cJSON *cfg = cJSON_Parse(CASES[i].cfg);
        CHECK(!strcmp(home_mode(f->h, cfg), CASES[i].mode), "%s: %s", CASES[i].cfg, home_mode(f->h, cfg));
        cJSON_Delete(cfg);
    }
    static const struct { const char *cfg; int done; } WELCOMED[] = {
        { "{}", 0 }, { "{\"homeAsked\":true}", 1 }, { "{\"homeAsked\":true,\"onboarded\":false}", 0 }, { "{\"onboarded\":true}", 1 },
    };
    for (size_t i = 0; i < sizeof WELCOMED / sizeof *WELCOMED; i++) {
        cJSON *cfg = cJSON_Parse(WELCOMED[i].cfg);
        CHECK(home_onboarded(cfg) == WELCOMED[i].done, "%s: %d", WELCOMED[i].cfg, home_onboarded(cfg));
        cJSON_Delete(cfg);
    }
    hf_free(f);
}

/* What LG's home app has to be for No Flash to redirect its page */
static void test_lg_home_page(void)
{
    static const struct { const char *info, *mounted_over; } CASES[] = {
        { "{\"type\":\"web\",\"main\":\"index.html\"}", "index.html" },
        { "{}", "index.html" },
        { "{\"type\":\"\",\"main\":\"\"}", "index.html" },
        { "{\"main\":\"./no/../dist//start.html\"}", "dist/start.html" },
        { "{\"main\":\"gone.html\"}", NULL },
        { "{\"type\":\"qml\"}", NULL },
        { "{\"type\":\"web\"", NULL },
        { "\xEF\xBB\xBF{\"type\":\"web\"}", NULL }, /* (no byte order mark in JSON) */
        { NULL, NULL },
    };
    for (size_t i = 0; i < sizeof CASES / sizeof *CASES; i++) {
        HomeFix *f = hf_new(1, 0, 0);
        char info[340], page[340], want[800];
        snprintf(info, sizeof info, "%s/appinfo.json", f->lg_dir);
        snprintf(page, sizeof page, "%s/dist", f->lg_dir);
        mkdir_p(page, 0755);
        snprintf(page, sizeof page, "%s/dist/start.html", f->lg_dir);
        put(page, "<html>LG</html>");
        if (CASES[i].info) put(info, CASES[i].info);
        else unlink(info);
        OpRes r = sync_home_set(f, "{\"mode\":\"redirect\",\"asked\":true}");
        CHECK(r.ok, "case %zu: %s", i, r.err);
        CHECK(!strcmp(state_of(f, "noFlashAvailable"), CASES[i].mounted_over ? "true" : "false"), "case %zu: available %s", i, state_of(f, "noFlashAvailable"));
        snprintf(want, sizeof want, "mount --bind %s/home-redirect.html %s/%s\n", f->cfg_dir, f->lg_dir, CASES[i].mounted_over ? CASES[i].mounted_over : "");
        CHECK(CASES[i].mounted_over ? has(f->events, want) : !has(f->events, "mount "), "case %zu: not %s", i, want);
        hf_free(f);
    }
}

/* What the filter Home+ has in the compositor's list takes, as its text says it ("" without one). Good until the next. */
static const char *filter_keys(HomeFix *f, const char *also)
{
    static char keys[80];
    keys[0] = '\0';
    DIR *d = opendir(f->cfg_dir);
    for (struct dirent *e; d && (e = readdir(d));) {
        if (strncmp(e->d_name, "keyfilter-", 10)) continue;
        char file[620];
        snprintf(file, sizeof file, "%s/%s", f->cfg_dir, e->d_name);
        char *js = text_of(file), *at = strstr(js, "var homeplusKeys = ");
        CHECK(!*keys && at && strstr(js, also), "one filter, with %s in it:\n%s", also, js);
        if (at) snprintf(keys, sizeof keys, "%.*s", (int)strcspn(at + 19, ";"), at + 19);
        free(js);
    }
    if (d) closedir(d);
    return keys;
}

#define TAKES_HOME "{\"home\":true,\"settings\":false,\"input\":false}"
#define TAKES_KEYS "{\"home\":false,\"settings\":true,\"input\":true}"

/* webOS 4.0's home is a part of the compositor: nothing says that it has come up, so the key filter takes the Home key
 * with No Flash off too, and has the compositor open LG's home should Home+ be gone */
static void test_lg_home_is_no_app(void)
{
    for (int none = 0; none <= 1; none++) {
        HomeFix *f = hf_new(0, 0, 0);
        f->kf_enable = 1;
        f->no_lg_home = none;
        with_started(f);
        const char *fallback = none ? "global.goHome();" : "com.webos.app.home";
        OpRes r = sync_home_set(f, "{\"mode\":\"redirect\",\"asked\":true}");
        CHECK(r.ok && !strcmp(filter_keys(f, fallback), TAKES_HOME), "No Flash: %s %s", r.err, filter_keys(f, fallback));
        r = sync_home_set(f, "{\"mode\":\"watch\"}");
        CHECK(r.ok && !strcmp(filter_keys(f, fallback), none ? TAKES_HOME : ""), "without No Flash: %s %s", r.err, filter_keys(f, fallback));
        CHECK(!strcmp(state_of(f, "noFlashActive"), none ? "true" : "false"), "and it says so");
        CHECK(!strcmp(state_of(f, "lgHomeApp"), none ? "false" : "true"), "and that No Flash is no choice there");
        r = sync_home_set(f, "{\"mode\":\"off\"}");
        CHECK(r.ok && !*filter_keys(f, fallback), "LG's again: %s", r.err);
        hf_free(f);
    }
}

static void say_system_ui(const Sub *s, const char *json)
{
    cJSON *msg = cJSON_Parse(json);
    s->on_msg(msg, s->ctx);
    cJSON_Delete(msg);
}

#define NO_SYSTEM_UI "{\"returnValue\":false,\"errorCode\":-1,\"errorText\":\"Service does not exist: com.webos.service.systemUIManager.\"}"

/* webOS 4 has no system UI manager, so nothing goes over another app, LG's own Quick Settings by that way neither: Home+
 * leaves the Settings and Input keys alone, whatever it was set to, and says why */
static void test_keys_without_system_ui(void)
{
    HomeFix *f = hf_new(0, 0, 0);
    f->kf_enable = 1;
    put(f->cfg_file, "{\"homeMode\":\"off\",\"settingsKey\":true}");
    hf_restart(f);
    with_started(f);
    Sub manager = *sub_of(f, "systemUIManager/getForegroundAppInfo"); /* (it ends once refused) */
    OpRes r = sync_home_set(f, "{\"inputKey\":true}");
    CHECK(r.ok && !strcmp(filter_keys(f, ""), TAKES_KEYS), "both, till the TV has said: %s", r.err);
    CHECK(!strcmp(state_of(f, "overlayAvailable"), "true"), "as on any TV");

    say_system_ui(&manager, NO_SYSTEM_UI);
    UNTIL(f, !*filter_keys(f, ""), 3000);
    CHECK(!*filter_keys(f, ""), "the keys are LG's");
    CHECK(!strcmp(state_of(f, "settingsKey"), NO_KEY), "Settings: %s", state_of(f, "settingsKey"));
    CHECK(!strcmp(state_of(f, "inputKey"), NO_KEY), "Input: %s", state_of(f, "inputKey"));
    CHECK(!strcmp(state_of(f, "overlayAvailable"), "false"), "and the launcher hears why");
    CHECK(has(f->log, " settings and input keys: LG's, as this TV can't show the Control Center over other apps\n"), "said in the log");
    r = sync_home_set(f, "{\"settingsKey\":true}");
    CHECK(!r.ok && !strncmp(r.err, "This TV can’t show the Control Center over other apps", 53), "not to be turned on: %s", r.err);
    r = sync_home_set(f, "{\"inputKey\":false}");
    CHECK(r.ok && has(f->cfg_file, "\"inputKey\":false") && has(f->cfg_file, "\"settingsKey\":true"), "off it can be: %s", r.err);

    say_system_ui(&manager, "{\"returnValue\":true,\"foregroundAppInfo\":[]}");
    UNTIL(f, !strcmp(state_of(f, "settingsKey"), ON), 3000);
    CHECK(!strcmp(state_of(f, "settingsKey"), ON), "there after all: %s", state_of(f, "settingsKey"));
    CHECK(!strcmp(filter_keys(f, ""), "{\"home\":false,\"settings\":true,\"input\":false}"), "Settings only: %s", filter_keys(f, ""));
    hf_free(f);

    /* LG Input Hook could take them, and couldn't open anything for them either */
    f = hf_new(0, 0, 0);
    char hook[300];
    snprintf(hook, sizeof hook, "%s/lginputhook", f->dir);
    mkdir_p(hook, 0755);
    with_started(f);
    CHECK(!strcmp(state_of(f, "settingsKey"), OFF), "the hook takes it: %s", state_of(f, "settingsKey"));
    manager = *sub_of(f, "systemUIManager/getForegroundAppInfo");
    say_system_ui(&manager, NO_SYSTEM_UI);
    CHECK(!strcmp(state_of(f, "settingsKey"), NO_KEY), "for nothing: %s", state_of(f, "settingsKey"));
    hf_free(f);
}

/* Home+'s binds of the two keys in LG Input Hook, from a Home+ before this one: it takes a key before the compositor does, so
 * they'd be dead. They go, and no others do. */
static void test_hook_binds_without_system_ui(void)
{
    static const char OURS[] = "\"%d\":{\"action\":\"exec\",\"command\":\"sh %s/lginputhook/homeplus-%s.sh\"}";
    static const char NETFLIX[] = "\"398\":{\"action\":\"launch\",\"id\":\"netflix\"}", MINE[] = "\"241\":{\"action\":\"exec\",\"command\":\"echo mine\"}";
    HomeFix *f = hf_new(0, 0, 0);
    char home[400], settings[400], input[400], binds[1400];
    snprintf(home, sizeof home, OURS, 773, f->dir, "home");
    snprintf(settings, sizeof settings, OURS, 139, f->dir, "settings");
    snprintf(input, sizeof input, OURS, 241, f->dir, "input");
    put_stopped_hook(f);
    put(f->hook_mark, "");
    snprintf(binds, sizeof binds, "{%s,%s,%s,%s}", settings, input, NETFLIX, home);
    put(f->binds_file, binds);
    put(f->cfg_file, "{\"homeMode\":\"off\",\"settingsKey\":true,\"inputKey\":true}");
    hf_restart(f);
    with_started(f);
    Sub manager = *sub_of(f, "systemUIManager/getForegroundAppInfo"); /* (it ends once refused) */
    CHECK(!strcmp(state_of(f, "settingsKey"), ON) && has(f->binds_file, "homeplus-input.sh"), "Home+'s, till the TV has said");

    say_system_ui(&manager, NO_SYSTEM_UI);
    CHECK(!has(f->binds_file, "homeplus-settings.sh") && !has(f->binds_file, "homeplus-input.sh"), "both are LG's");
    CHECK(has(f->binds_file, "homeplus-home.sh") && has(f->binds_file, "netflix"), "the Home key and the owner's bind stay");
    CHECK(has(f->log, " LG Input Hook binds of the settings and input keys: taken out, as they could open nothing\n"), "said in the log");
    CHECK(has(f->cfg_file, "\"settingsKey\":true"), "what they were set to is kept");

    snprintf(binds, sizeof binds, "{%s,%s,%s}", settings, MINE, home); /* (LG Input Hook's app writes all it had) */
    put(f->binds_file, binds);
    UNTIL(f, !has(f->binds_file, "homeplus-settings.sh"), 3000);
    CHECK(!has(f->binds_file, "homeplus-settings.sh") && has(f->binds_file, "echo mine"), "gone again, and the owner's own stays");

    say_system_ui(&manager, "{\"returnValue\":true,\"foregroundAppInfo\":[]}");
    CHECK(has(f->binds_file, "homeplus-settings.sh") && has(f->binds_file, "echo mine"), "there after all: Home+'s is back, beside the owner's");
    CHECK(!strcmp(state_of(f, "settingsKey"), ON), "and Settings says so: %s", state_of(f, "settingsKey"));

    say_system_ui(&manager, NO_SYSTEM_UI);
    OpRes r = sync_home_set(f, "{\"settingsKey\":false}");
    say_system_ui(&manager, "{\"returnValue\":true,\"foregroundAppInfo\":[]}");
    CHECK(r.ok && !has(f->binds_file, "homeplus-settings.sh"), "turned off meanwhile, it stays off: %s", r.err);
    hf_free(f);
}

/* webOS 26 runs no JavaScript key filter, and LG's Quick Settings and Input picker are apps there: LG Input Hook alone can
 * take the keys, and its scripts open LG's panels with SAM */
static void test_lg_panels_are_apps(void)
{
    static const struct { const char *release; int apps; } CASES[] = {
        { "Rockhopper release 10.3.1-3005 (x)\n", 0 }, { "Rockhopper release 11.2.0-3713 (x)\n", 1 }, { "", 0 },
    };
    for (size_t i = 0; i < sizeof CASES / sizeof *CASES; i++) {
        int apps = CASES[i].apps;
        HomeFix *f = hf_new(0, 0, 0);
        put(f->release_file, CASES[i].release);
        f->kf_enable = 1;
        hf_restart(f);
        with_started(f);
        CHECK(home_lg_panels_are_apps(f->h) == apps, "case %zu", i);
        CHECK(!strcmp(state_of(f, "noFlashAvailable"), apps ? "false" : "true"), "case %zu: No Flash %s", i, state_of(f, "noFlashAvailable"));
        OpRes r = sync_home_set(f, "{\"settingsKey\":true}");
        if (apps) CHECK(!r.ok && !strcmp(r.err, "LG Input Hook isn't installed"), "nothing takes the key: %s", r.err);
        else CHECK(r.ok, "case %zu: %s", i, r.err);

        char hook[300], file[340];
        snprintf(hook, sizeof hook, "%s/lginputhook", f->dir);
        mkdir_p(hook, 0755);
        r = sync_home_set(f, "{\"settingsKey\":true,\"inputKey\":true}");
        CHECK(r.ok && !strcmp(state_of(f, "settingsKey"), ON) && !strcmp(state_of(f, "inputKey"), ON), "case %zu: the hook takes them: %s", i, r.err);
        CHECK(!strcmp(filter_keys(f, ""), apps ? "" : TAKES_KEYS), "case %zu: the filter: %s", i, filter_keys(f, ""));
        snprintf(file, sizeof file, "%s/homeplus-settings.sh", hook);
        CHECK(has(file, apps ? "luna://com.webos.applicationManager/launch '{\"id\":\"com.webos.app.quicksettings\"}'"
                             : "luna://com.webos.service.systemUIManager/launch '{\"appId\":\"com.webos.app.quicksettings\"}'"), "case %zu: %s", i, file);
        snprintf(file, sizeof file, "%s/homeplus-input.sh", hook);
        CHECK(has(file, apps ? "luna://com.webos.applicationManager/launch '{\"id\":\"com.webos.app.quickinputpicker\"}'"
                             : "luna://com.webos.service.systemUIManager/launch '{\"appId\":\"com.webos.app.quickinputpicker\"}'"), "case %zu: %s", i, file);
        hf_free(f);
    }
}

/* Both of LG's home screens count, unless homeApps names others: webOS 4.5 and 5 come with the second */
static void test_lg_new_home(void)
{
    static const struct { const char *app, *more; int taken; } CASES[] = {
        { HOME_LG_ID, "", 1 }, { "com.webos.app.fullhome", "", 1 }, { "netflix", "", 0 },
        { "com.webos.app.fullhome", ",\"homeApps\":[\"com.webos.app.home\"]", 0 },
    };
    for (size_t i = 0; i < sizeof CASES / sizeof *CASES; i++) {
        HomeFix *f = hf_new(0, 0, 0);
        char cfg[200];
        snprintf(cfg, sizeof cfg, "{\"homeAsked\":true,\"homeMode\":\"watch\"%s}", CASES[i].more);
        put(f->cfg_file, cfg);
        home_on_foreground(f->h, CASES[i].app);
        pump_ms(f->loop, 60);
        CHECK(f->launches == CASES[i].taken, "%s in front%s: %d", CASES[i].app, CASES[i].more, f->launches);
        hf_free(f);
    }
}

/* Only a redirect of Home+'s that's on top is unmounted, and none at all keeps a trial from starting */
static void test_whose_redirect(void)
{
#define OURS "/lib/homeplus/home-redirect.html"
    static const struct { const char *root, *over; int ours, anyones; } CASES[] = {
        { NULL, NULL, 0, 0 },
        { OURS, NULL, 1, 1 },
        { "/a\\040folder/home-redirect.html", NULL, 1, 1 },
        { "/other/index.html", NULL, 0, 1 },
        { "/lib/homeplus/home-redirect.html.bak", NULL, 0, 1 },
        { "/lib/homeplus/not-home-redirect.html", NULL, 0, 1 },
        { "/other/index.html", OURS, 1, 1 },
        { OURS, "/other/index.html", 0, 1 },
    };
    for (size_t i = 0; i < sizeof CASES / sizeof *CASES; i++) {
        HomeFix *f = hf_new(1, 0, 0);
        put(f->cfg_file, "{\"homeMode\":\"watch\"}");
        if (CASES[i].over) {
            put_mount(f, CASES[i].over, "");
            char *top = text_of(f->mountinfo_file);
            put_mount(f, CASES[i].root, top);
            free(top);
        } else if (CASES[i].root) {
            put_mount(f, CASES[i].root, "37 25 179:12 " OURS " /somewhere/else.html rw - ext4 /dev/a rw\n38 25\n\n");
        }
        OpRes r = { 0 };
        home_apply_mode(f->h, on_step_cb, &r);
        UNTIL(f, r.done, 5000);
        CHECK(r.ok, "case %zu: %s", i, r.err);
        char want[400];
        snprintf(want, sizeof want, "umount %s\ncloseByAppId {\"id\":\"com.webos.app.home\"}\n", f->lg_main);
        CHECK(CASES[i].ours ? has(f->events, want) : !has(f->events, "mount "), "case %zu: %s", i, CASES[i].ours ? "Home+'s goes" : "stays");
        CHECK(has(f->log, "no-flash: unmounted the redirect an earlier run left on ") == CASES[i].ours, "case %zu: in the log", i);
        put(f->cfg_file, "{}");
        CHECK(!strcmp(state_of(f, "trialAvailable"), CASES[i].anyones ? "false" : "true"), "case %zu: a trial %s", i, state_of(f, "trialAvailable"));
        hf_free(f);
    }
#undef OURS

    /* One that won't go for now is said, and nothing fails for it */
    HomeFix *f = hf_new(1, 0, 0);
    with_left_redirect(f);
    put(f->fail_umount, "");
    OpRes r = { 0 };
    home_apply_mode(f->h, on_step_cb, &r);
    UNTIL(f, r.done, 5000);
    CHECK(r.ok && has(f->log, " no-flash: the redirect an earlier run left stays mounted: simulated umount failure\n"), "it stays: %s", r.err);
    CHECK(!has(f->events, "closeByAppId"), "LG's home isn't closed for it");
    hf_free(f);
}

static void test_override_answer(void)
{
    static const struct { const char *asked, *answer, *cfg; } CASES[] = {
        { "{}", "{\"returnValue\":true,\"enabled\":true,\"mode\":\"off\",\"homeApps\":[\"com.webos.app.home\",\"com.webos.app.fullhome\"],\"target\":\"auto\",\"lastForeground\":\"netflix\"}", "{}" },
        { "{\"enabled\":true,\"mode\":\"watch\",\"homeApps\":[\"a\",1,null],\"target\":\"x\"}",
          "{\"returnValue\":true,\"enabled\":true,\"mode\":\"watch\",\"homeApps\":[\"a\",\"1\",\"null\"],\"target\":\"x\",\"lastForeground\":\"netflix\"}",
          "{\"homeOverride\":true,\"homeApps\":[\"a\",\"1\",\"null\"],\"homeTarget\":\"x\",\"homeMode\":\"watch\"}" },
        { "{\"enabled\":false,\"homeApps\":[],\"target\":\"\",\"mode\":\"other\"}",
          "{\"returnValue\":true,\"enabled\":false,\"mode\":\"off\",\"homeApps\":[],\"target\":\"auto\",\"lastForeground\":\"netflix\"}",
          "{\"homeOverride\":false,\"homeApps\":[],\"homeMode\":\"watch\"}" },
        { "{\"enabled\":\"yes\",\"homeApps\":\"b\",\"target\":7}",
          "{\"returnValue\":true,\"enabled\":false,\"mode\":\"off\",\"homeApps\":[],\"target\":\"auto\",\"lastForeground\":\"netflix\"}",
          "{\"homeOverride\":false,\"homeApps\":[],\"homeMode\":\"watch\"}" },
    };
    HomeFix *f = hf_new(1, 0, 0);
    home_on_foreground(f->h, "netflix");
    for (size_t i = 0; i < sizeof CASES / sizeof *CASES; i++) {
        OpRes r = sync_set_override(f, CASES[i].asked);
        char *answer = cJSON_PrintUnformatted(r.json), *cfg = text_of(f->cfg_file);
        CHECK(r.ok && answer && !strcmp(answer, CASES[i].answer), "%s: %s%s", CASES[i].asked, answer ? answer : "", r.err);
        CHECK(!strcmp(cfg, CASES[i].cfg), "%s, kept: %s", CASES[i].asked, cfg);
        free(answer);
        free(cfg);
        cJSON_Delete(r.json);
    }
    with_trial(f);
    OpRes r = sync_set_override(f, "{\"enabled\":true}");
    CHECK(!r.ok && !strcmp(r.err, "A Home change is already in progress"), "not during a trial: %s", r.err);
    hf_free(f);
}

/* ------------------------------------------------------------------ A trial's end */

/* Too late to keep, though its timer hasn't come yet (the service was busy, say) */
static void test_late_keep(void)
{
    HomeFix *f = hf_new(1, 120, 0);
    with_trial(f);
    char keep[160];
    snprintf(keep, sizeof keep, "{\"trial\":\"keep\",\"trialId\":\"%s\"}", trial_id);
    usleep(150 * 1000);
    OpRes r = { 0 };
    ask_set(f, keep, &r);
    UNTIL(f, r.done, 5000);
    CHECK(!r.ok && !strcmp(r.err, "This Home button check is no longer available."), "too late: %s", r.err);
    char *cfg = text_of(f->cfg_file);
    CHECK(!*cfg, "nothing kept: %s", cfg);
    free(cfg);
    CHECK(has(f->events, "umount ") && !strcmp(state_of(f, "mode"), "off"), "LG's home is back: %s", state_of(f, "mode"));
    hf_free(f);
}

/* Where Home+'s key filter takes the Home key, it keeps the other two when a trial ends */
static void test_trial_of_the_key_filter(void)
{
    HomeFix *f = hf_new(0, 0, 1);
    with_started(f);
    CHECK(sync_home_set(f, "{\"settingsKey\":true,\"inputKey\":true}").ok, "the Settings and Input keys are Home+'s");
    char *before = text_of(f->cfg_file);
    with_trial(f);
    CHECK(!strcmp(state_of(f, "noFlashActive"), "true"), "and Home, for now");
    int left = atoi(state_of(f, "trialSeconds"));
    CHECK(left > 50 && left <= 60, "for a minute: %d s", left);
    OpRes r = { 0 };
    go_restore(f, &r);
    UNTIL(f, r.done, 5000);
    CHECK(r.ok && !strcmp(state_of(f, "noFlashActive"), "false") && !strcmp(state_of(f, "mode"), "off"), "Home is LG's again: %s", r.err);
    CHECK(home_settings_key_state(f->h).on && !strcmp(state_of(f, "inputKey"), "{\"available\":true,\"on\":true}"), "the other two stay");
    CHECK(is_text(f->cfg_file, before), "nothing's kept");
    free(before);
    hf_free(f);
}

/* The service stops with a trial on: it isn't kept, and the next start takes its redirect away */
static void test_trial_and_a_restart(void)
{
    HomeFix *f = hf_new(1, 0, 0);
    with_trial(f);
    with_left_redirect(f);
    hf_restart(f);
    CHECK(!has(f->events, "umount ") && !strcmp(state_of(f, "mode"), "off") && !*state_of(f, "trialId"), "no trial: %s", state_of(f, "mode"));
    char keep[160];
    snprintf(keep, sizeof keep, "{\"trial\":\"keep\",\"trialId\":\"%s\"}", trial_id);
    OpRes r = sync_home_set(f, keep);
    CHECK(!r.ok && !strcmp(r.err, "This Home button check is no longer available."), "nor can it be kept: %s", r.err);
    CHECK(is_text(f->cfg_file, ""), "nothing is");
    r = (OpRes){ 0 };
    home_apply_mode(f->h, on_step_cb, &r); /* (1.5 s after its start) */
    UNTIL(f, r.done, 5000);
    CHECK(r.ok && has(f->events, "umount "), "its redirect goes: %s", r.err);
    hf_free(f);
}

/* No trial takes the Home button from what has it already */
static void test_no_trial_over_anothers(void)
{
    static const char GONE[] = "This Home button check is no longer available.";
    HomeFix *f = hf_new(1, 0, 0);
    put_mount(f, "/another/index.html", "");
    OpRes r = sync_home_set(f, "{\"trial\":\"start\",\"mode\":\"redirect\"}");
    CHECK(!r.ok && !strcmp(r.err, GONE) && !has(f->events, "mount "), "another app's redirect: %s", r.err);
    hf_free(f);

    f = hf_new(0, 0, 0);
    char hook[300];
    snprintf(hook, sizeof hook, "%s/lginputhook", f->dir);
    mkdir_p(hook, 0755);
    put(f->binds_file, "{\"773\":{\"action\":\"launch\",\"id\":\"com.github.pbalazaar.homeplus\"}}");
    CHECK(!strcmp(state_of(f, "mode"), "off") && !strcmp(state_of(f, "trialAvailable"), "false"), "LG Input Hook opens Home+ already");
    r = sync_home_set(f, "{\"trial\":\"start\",\"mode\":\"watch\",\"asked\":true}");
    CHECK(!r.ok && !strcmp(r.err, GONE), "so there's nothing to try: %s", r.err);
    r = sync_home_set(f, "{\"mode\":\"watch\",\"asked\":true}");
    CHECK(r.ok && !strcmp(state_of(f, "mode"), "watch"), "but it can be chosen: %s", r.err);
    hf_free(f);
}

/* Home Chooser goes before a trial that's on */
static void test_chooser_comes_during_a_trial(void)
{
    HomeFix *f = hf_new(1, 0, 0);
    home_start(f->h);
    with_trial(f);
    char keep[160];
    snprintf(keep, sizeof keep, "{\"trial\":\"keep\",\"trialId\":\"%s\"}", trial_id);
    put_chooser(f, 1);
    OpRes soon = sync_home_set(f, keep);
    CHECK(!soon.ok && !strcmp(soon.err, "Home Chooser sets what the Home button opens"), "at once: %s", soon.err);
    UNTIL(f, has(f->events, "umount "), 5000);
    pump_ms(f->loop, 20);
    CHECK(!strcmp(state_of(f, "mode"), "chooser"), "the Home button is its: %s", state_of(f, "mode"));
    CHECK(!*state_of(f, "trialId") && !strcmp(state_of(f, "trialSeconds"), "0"), "the trial is over");
    CHECK(!strcmp(state_of(f, "noFlashActive"), "false") && !strcmp(state_of(f, "noFlashAvailable"), "false") &&
          !strcmp(state_of(f, "trialAvailable"), "false"), "and so is No Flash");
    const char *const REFUSED[] = { keep, "{\"trial\":\"start\",\"mode\":\"watch\"}", "{\"defaultHome\":true}" };
    for (size_t i = 0; i < sizeof REFUSED / sizeof *REFUSED; i++) {
        OpRes r = sync_home_set(f, REFUSED[i]);
        CHECK(!r.ok && !strcmp(r.err, "Home Chooser sets what the Home button opens"), "%s: %s", REFUSED[i], r.err);
    }
    OpRes r = { 0 };
    home_startup(f->h, on_json_cb, &r);
    UNTIL(f, r.done, 5000);
    char *answer = cJSON_PrintUnformatted(r.json);
    CHECK(r.ok && !strcmp(answer, "{\"returnValue\":true,\"launched\":false}"), "nor does Home+ open as the TV starts: %s", answer);
    free(answer);
    cJSON_Delete(r.json);

    put_chooser(f, 0);
    UNTIL(f, !strcmp(state_of(f, "mode"), "off"), 5000);
    CHECK(!strcmp(state_of(f, "trialAvailable"), "true"), "once it's gone, Home+ is as it was");
    char *cfg = text_of(f->cfg_file);
    CHECK(!*cfg, "with nothing kept: %s", cfg);
    free(cfg);
    hf_free(f);
}

/* ------------------------------------------------------------------ The TV starts, with Home Chooser */

#define WEBOS_9  "Rockhopper release 9.2.1-2608 (x)"
#define IN_FRONT " boot 3f2a9c1e up 54s: Home+ in front\n"

/* Home Chooser is there, and opens choice in LG Home's place (NULL: nothing is chosen), while its redirect is on */
static HomeFix *with_choice(const char *release, const char *choice, int redirect)
{
    HomeFix *f = hf_new(0, 0, 0);
    char file[340];
    put(f->release_file, release);
    put_chooser(f, 1);
    mkdir_p(f->chooser_dir, 0755);
    snprintf(file, sizeof file, "%s/home", f->chooser_dir);
    if (choice) put(file, choice);
    snprintf(file, sizeof file, "%s/homekey", f->chooser_dir);
    if (redirect) put(file, "");
    return f;
}

/* The boot script says that the TV is starting. 1: Home+ is being opened at once */
static int starts(HomeFix *f)
{
    OpRes r = { 0 };
    home_startup(f->h, on_json_cb, &r);
    UNTIL(f, r.done, 5000);
    CHECK(r.ok && cJSON_IsTrue(js_get(r.json, "returnValue")), "startup: %s", r.err);
    int launched = cJSON_IsTrue(js_get(r.json, "launched"));
    cJSON_Delete(r.json);
    pump_ms(f->loop, 5);
    return launched;
}

static void in_front(HomeFix *f, const char *app)
{
    home_on_foreground(f->h, app);
    pump_ms(f->loop, 5);
}

/* Home+ is the one chosen: it opens over LG Home the first time that's in front, and doesn't wait for Home Chooser to */
static void test_start_over_lg_home(void)
{
    for (int late = 0; late <= 1; late++) { /* LG Home is there before the boot script has its say, or after */
        HomeFix *f = with_choice(WEBOS_9, HOME_NATIVE_ID "\n", 1);
        if (!late) in_front(f, HOME_LG_ID);
        CHECK(!f->launches, "not before the TV is said to be starting");
        CHECK(starts(f) == !late, "LG Home is %s", late ? "still to come" : "there");
        if (late) {
            CHECK(!f->launches, "so it's waited for");
            in_front(f, HOME_LG_ID);
        }
        CHECK(f->launches == 1 && !strcmp(f->last_launch, HOME_NATIVE_ID), "%d opened, %s", f->launches, f->last_launch);
        CHECK(has(f->log, " home takeover (start-up) -> " HOME_NATIVE_ID " ok\n"), "said in the log");
        CHECK(!has(f->boots_log, "in front"), "it isn't on screen yet");
        in_front(f, HOME_NATIVE_ID);
        CHECK(has(f->boots_log, IN_FRONT), "once it is, the history says when");
        for (int i = 0; i < 2; i++) { /* the Home button, before Home Chooser has it */
            in_front(f, HOME_LG_ID);
            in_front(f, HOME_NATIVE_ID);
        }
        CHECK(f->launches == 1 && count_of(f->boots_log, "in front") == 1, "once only: %d", f->launches);
        hf_free(f);
    }

    /* an input the TV started on stays; LG Home after it is the Home button, which is to open Home+ */
    HomeFix *f = with_choice(WEBOS_9, HOME_NATIVE_ID, 1);
    in_front(f, "com.webos.app.hdmi2");
    CHECK(!starts(f) && !f->launches, "an input stays");
    in_front(f, HOME_LG_ID);
    CHECK(f->launches == 1, "LG Home doesn't: %d", f->launches);
    hf_free(f);

    /* a while later the TV isn't starting any more */
    f = with_choice(WEBOS_9, HOME_NATIVE_ID, 1);
    f->opts.start_ms = 30;
    hf_restart(f);
    starts(f);
    pump_ms(f->loop, 40);
    in_front(f, HOME_LG_ID);
    in_front(f, HOME_NATIVE_ID);
    CHECK(!f->launches && !has(f->boots_log, "in front"), "neither opened (%d) nor noted", f->launches);
    hf_free(f);
}

/* A TV's clock till its network has told it the time: 2023 */
static int64_t clock_not_set(void) { return INT64_C(1672531200000) + monotonic_ms(); }

/* An app is on its way to the front (picked in LG Home before Home+ could open): Home+ doesn't go over it */
static void test_start_not_over_an_app(void)
{
    static const char WAITS[] = " start-up: netflix is on its way to the front, so Home+ isn't opened now\n";
    for (int late = 0; late <= 1; late++) { /* said before the boot script has its say, or after */
        HomeFix *f = with_choice(WEBOS_9, HOME_NATIVE_ID, 1);
        in_front(f, late ? "" : HOME_LG_ID);
        if (late) starts(f);
        util_set_clock_fn(clock_not_set);
        home_on_app_life_event(f->h, "netflix", late ? "splash" : "launch");
        util_set_clock_fn(NULL); /* (it's set meanwhile, three years on) */
        if (late) in_front(f, HOME_LG_ID);
        else CHECK(!starts(f), "not opened at once");
        CHECK(!f->launches && has(f->log, WAITS), "it's waited for: %d opened", f->launches);
        in_front(f, "netflix");
        CHECK(!f->launches, "and stays");
        home_on_app_life_event(f->h, "netflix", "foreground");
        in_front(f, HOME_LG_ID);
        CHECK(f->launches == 1 && count_of(f->log, WAITS) == 1, "LG Home after it is the Home button: %d", f->launches);
        hf_free(f);
    }

    /* one that never comes doesn't keep Home+ away, and nor does LG Home's own start */
    HomeFix *f = with_choice(WEBOS_9, HOME_NATIVE_ID, 1);
    f->opts.coming_ms = 80;
    hf_restart(f);
    starts(f);
    home_on_app_life_event(f->h, "netflix", "launch");
    in_front(f, HOME_LG_ID);
    CHECK(!f->launches, "waited for");
    UNTIL(f, f->launches, 3000);
    pump_ms(f->loop, 100);
    CHECK(f->launches == 1, "for a while: %d", f->launches);
    hf_free(f);

    f = with_choice(WEBOS_9, HOME_NATIVE_ID, 1);
    starts(f);
    home_on_app_life_event(f->h, HOME_LG_ID, "launch");
    in_front(f, HOME_LG_ID);
    CHECK(f->launches == 1, "LG Home is what's there: %d", f->launches);
    hf_free(f);

    /* Home+ is on its way already, opened by someone else: not once more */
    f = with_choice(WEBOS_9, HOME_NATIVE_ID, 1);
    starts(f);
    home_on_app_life_event(f->h, HOME_NATIVE_ID, "launch");
    in_front(f, HOME_LG_ID);
    in_front(f, HOME_NATIVE_ID);
    CHECK(!f->launches && has(f->boots_log, IN_FRONT), "%d opened", f->launches);
    hf_free(f);
}

/* Nothing is opened while the TV isn't on. Turned off again, it isn't starting any more: on again, it's left to Home Chooser */
static void test_start_not_while_off(void)
{
    HomeFix *f = with_choice(WEBOS_9, HOME_NATIVE_ID, 1);
    f->opts.coming_ms = 80;
    hf_restart(f);
    home_on_power_state(f->h, "Active", 0);
    starts(f);
    home_on_app_life_event(f->h, "netflix", "launch");
    in_front(f, HOME_LG_ID);
    CHECK(!f->launches, "netflix is waited for");
    home_on_power_state(f->h, "Active", 1); /* (its power button) */
    home_on_power_state(f->h, "Active Standby", 0);
    pump_ms(f->loop, 160);
    CHECK(!f->launches, "in standby: %d opened", f->launches);
    home_on_power_state(f->h, "Active", 0);
    in_front(f, "netflix");
    in_front(f, HOME_LG_ID);
    CHECK(!f->launches, "on again: %d opened", f->launches);
    in_front(f, HOME_NATIVE_ID);
    CHECK(!has(f->boots_log, "in front"), "nor is that how long the start took");
    hf_free(f);

    /* it may not be on yet as the service first hears of it (before the boot script has its say, or after), or be busy for a moment */
    static const struct {
        const char *what, *state;
        int processing, first;
    } CASES[] = { { "in standby", "Active Standby", 0, 1 }, { "coming on", "Active", 1, 1 }, { "busy", "Active", 1, 0 }, { "its picture off", "Screen Off", 0, 0 } };
    for (size_t i = 0; i < 2 * sizeof CASES / sizeof *CASES; i++) {
        const char *what = CASES[i / 2].what;
        int late = i % 2;
        f = with_choice(WEBOS_9, HOME_NATIVE_ID, 1);
        if (!CASES[i / 2].first) home_on_power_state(f->h, "Active", 0);
        if (late) starts(f);
        home_on_power_state(f->h, CASES[i / 2].state, CASES[i / 2].processing);
        in_front(f, HOME_LG_ID);
        if (!late) CHECK(!starts(f), "%s: not at once", what);
        CHECK(!f->launches, "%s (%d): %d opened", what, late, f->launches);
        home_on_power_state(f->h, "Active", 0);
        pump_ms(f->loop, 5);
        CHECK(f->launches == 1, "%s (%d), then on: %d opened", what, late, f->launches);
        hf_free(f);
    }
}

/* Home+ can't be opened: that isn't tried again, as Home Chooser will */
static void test_start_tried_once(void)
{
    HomeFix *f = with_choice(WEBOS_9, HOME_NATIVE_ID, 1);
    f->launch_refused = 1;
    starts(f);
    in_front(f, HOME_LG_ID);
    CHECK(f->launches == 1 && has(f->log, " home takeover (start-up) -> " HOME_NATIVE_ID " not now\n"), "refused, and said so");
    f->launch_refused = 0;
    pump_ms(f->loop, 3100); /* (any takeover waits 3 s after one that didn't work) */
    in_front(f, "netflix");
    in_front(f, HOME_LG_ID);
    CHECK(f->launches == 1, "left at that: %d", f->launches);
    in_front(f, HOME_NATIVE_ID);
    CHECK(has(f->boots_log, IN_FRONT), "Home Chooser has opened it");
    hf_free(f);
}

/* Whoever has chosen otherwise notices nothing */
static void test_start_left_to_chooser(void)
{
    static const struct {
        const char *what, *release, *choice;
        int redirect;
    } CASES[] = {
        { "another launcher",       WEBOS_9, "org.example.launcher", 1 },
        { "LG Home",                WEBOS_9, HOME_LG_ID, 1 },
        { "nothing",                WEBOS_9, NULL, 1 },
        { "Home+, its redirect off", WEBOS_9, HOME_NATIVE_ID, 0 },
        { "Home+, on webOS 10",     "Rockhopper release 10.1.0-1 (x)", HOME_NATIVE_ID, 1 },
    };
    for (size_t i = 0; i < sizeof CASES / sizeof *CASES; i++) {
        HomeFix *f = with_choice(CASES[i].release, CASES[i].choice, CASES[i].redirect);
        in_front(f, HOME_LG_ID);
        CHECK(!starts(f), "%s", CASES[i].what);
        in_front(f, "netflix");
        in_front(f, HOME_LG_ID);
        CHECK(!f->launches, "%s: LG Home stays (%d opened)", CASES[i].what, f->launches);
        in_front(f, HOME_NATIVE_ID);
        CHECK(has(f->boots_log, IN_FRONT), "%s: someone opened Home+, and the history says when", CASES[i].what);
        hf_free(f);
    }

    /* and without Home Chooser Home+ opens itself, as ever: here before the boot script has its say */
    HomeFix *f = hf_new(0, 0, 0);
    put(f->cfg_file, "{\"homeMode\":\"watch\",\"homeAsked\":true}");
    in_front(f, HOME_LG_ID);
    in_front(f, HOME_NATIVE_ID);
    CHECK(f->launches == 1 && !has(f->boots_log, "in front"), "%d opened", f->launches);
    CHECK(!starts(f) && f->launches == 1 && has(f->boots_log, IN_FRONT), "it's there already: noted");
    hf_free(f);
}

/* ------------------------------------------------------------------ An app that quits */

/* 50 ms from the first word of it, however many come after that (SAM says "close", then "stop") */
static void test_quit_waits_once(void)
{
    HomeFix *f = hf_new(0, 0, 0);
    put(f->cfg_file, "{\"homeAsked\":true}");
    for (int i = 0; i < 5 && !f->launches; i++) { /* (on a computer so busy that 0.9 s go by, it's LG's home that comes) */
        home_on_foreground(f->h, "netflix");
        home_on_app_life_event(f->h, "netflix", "close");
        int64_t start = monotonic_ms();
        home_on_no_foreground(f->h);
        while (!f->launches && monotonic_ms() - start < 1000) {
            home_on_app_life_event(f->h, "netflix", "stop");
            loop_step(f->loop, 5);
        }
        CHECK(monotonic_ms() - start >= 49, "%d ms are too few for another app to say it's coming", (int)(monotonic_ms() - start));
    }
    pump_ms(f->loop, 80);
    CHECK(f->launches == 1 && !strcmp(f->last_launch, HOME_NATIVE_ID), "launched once: %d", f->launches);
    CHECK(has(f->log, " home takeover (netflix quit) -> com.github.pbalazaar.homeplus ok\n"), "said in the log");
    hf_free(f);
}

/* ------------------------------------------------------------------ Remove Home+ */

static cJSON *removed(HomeFix *f)
{
    OpRes r = { 0 };
    home_uninstall(f->h, on_json_cb, &r);
    UNTIL(f, r.done, 5000);
    CHECK(r.done == 1 && r.ok, "removed: %s", r.err);
    return r.json;
}

static void test_uninstall_in_order(void)
{
    HomeFix *f = hf_new(1, 0, 0);
    char hook[300], role[400], unit[400], other[400], want[1200];
    snprintf(hook, sizeof hook, "%s/lginputhook", f->dir);
    mkdir_p(hook, 0755);
    snprintf(role, sizeof role, "%s/roles.d", f->elev_dir);
    mkdir_p(role, 0755);
    snprintf(role, sizeof role, "%s/roles.d/%s.service.json", f->elev_dir, HOME_NATIVE_ID);
    put(role, "{}");
    snprintf(unit, sizeof unit, "%s/a file of someone's", f->elev_dir);
    put(unit, "");
    home_start(f->h);
    with_redirect(f);
    home_install_boot_script(f->h);
    CHECK(sync_home_set(f, "{\"settingsKey\":true,\"inputKey\":true}").ok, "the keys are Home+'s");
    home_on_foreground(f->h, HOME_NATIVE_ID);
    unlink(f->events);

    cJSON *steps = removed(f);
    char *said = cJSON_PrintUnformatted(steps);
    CHECK(!strcmp(said, "{\"defaultHome\":true,\"keyFilter\":true,\"bootScript\":true,\"inputhookBinds\":2,\"settings\":true,\"elevationFiles\":0}"), "%s", said);
    snprintf(want, sizeof want, " uninstall: %s\n", said);
    CHECK(has(f->log, want), "said in the log");
    free(said);
    cJSON_Delete(steps);
    CHECK(f->overlay_stopped == 1, "the Control Center's captures stop");
    snprintf(other, sizeof other, "%s/homeplus-settings.sh", hook);
    CHECK(access(other, F_OK) != 0 && access(hook, F_OK) == 0, "the scripts go, LG Input Hook's folder stays");

    OpRes r = sync_home_set(f, "{\"mode\":\"watch\"}");
    CHECK(!r.ok && !strcmp(r.err, "A Home change is already in progress"), "nothing changes any more: %s", r.err);
    CHECK(!home_install_boot_script(f->h) && home_is_uninstalling(f->h), "nor is anything made again");

    UNTIL(f, f->dev_removes, 5000);
    pump_ms(f->loop, 60);
    CHECK(access(role, F_OK) == 0, "its elevation stays till the package has gone");
    snprintf(want, sizeof want, "%s/appinfo.json", f->app_dir);
    unlink(want);
    UNTIL(f, has(f->log, "leftover elevation files"), 5000);
    CHECK(access(role, F_OK) != 0 && access(unit, F_OK) == 0, "then it goes, and nothing else");
    CHECK(has(f->log, " uninstall: cleaned up leftover elevation files: 1\n"), "said in the log");
    snprintf(want, sizeof want,
             "umount %s\n"
             "closeByAppId {\"id\":\"com.webos.app.home\"}\n"
             "launch {\"id\":\"com.webos.app.home\"}\n"
             "closeByAppId {\"id\":\"com.github.pbalazaar.homeplus\"}\n"
             "remove {\"id\":\"com.github.pbalazaar.homeplus\"}\n"
             "ls-control scan-services\n", f->lg_main);
    char *have = text_of(f->events);
    CHECK(!strcmp(have, want), "in this order:\n%s", have);
    free(have);
    hf_free(f);
}

/* What doesn't work is said, and the rest goes on */
static void test_uninstall_with_things_in_the_way(void)
{
    HomeFix *f = hf_new(1, 0, 0);
    char hook[300], script[340], in_the_way[340], role[400];
    snprintf(hook, sizeof hook, "%s/lginputhook", f->dir);
    snprintf(script, sizeof script, "%s/homeplus-home.sh", hook);
    snprintf(in_the_way, sizeof in_the_way, "%s/webosbrew/homeplus-boot.log/a folder", f->dir);
    snprintf(role, sizeof role, "%s/roles.d", f->elev_dir);
    mkdir_p(hook, 0755);
    mkdir_p(in_the_way, 0755);
    mkdir_p(role, 0755);
    snprintf(role, sizeof role, "%s/roles.d/%s.service.json", f->elev_dir, HOME_NATIVE_ID);
    put(role, "{}");
    put(f->binds_file, "{ \"773\": ");
    put(script, "#!/bin/sh\n");
    f->remove_refused = 1;
    f->opts.uninstall_delay_ms = -1; /* (right after the answer) */
    hf_restart(f);

    cJSON *steps = removed(f);
    CHECK(strstr(js_str(steps, "bootScript"), "homeplus-boot.log"), "the boot script's log: %s", js_str(steps, "bootScript"));
    CHECK(!strcmp(js_str(steps, "inputhookBinds"), "keybinds.json isn't valid JSON: its binds were left alone"), "the binds: %s", js_str(steps, "inputhookBinds"));
    CHECK(access(script, F_OK) == 0 && has(f->binds_file, "{ \"773\": "), "and their scripts with them");
    CHECK(cJSON_IsTrue(js_get(steps, "settings")) && access(f->cfg_dir, F_OK) != 0, "the settings go");
    cJSON_Delete(steps);
    UNTIL(f, has(f->log, "remove package"), 5000);
    CHECK(has(f->log, " uninstall: remove package not now\n"), "webOS keeps the package");
    snprintf(in_the_way, sizeof in_the_way, "%s/appinfo.json", f->app_dir);
    unlink(in_the_way);
    pump_ms(f->loop, 80);
    CHECK(access(role, F_OK) == 0, "then its elevation stays too");
    CHECK(!has(f->events, "launch "), "LG's home isn't opened: Home+ wasn't in front");
    hf_free(f);
}

/* LG Input Hook isn't tried again, and what was noted of it stays deleted */
static void test_uninstall_and_a_stopped_hook(void)
{
    HomeFix *f = hf_new(0, 0, 0);
    put_stopped_hook(f);
    f->hook_fails = 1;
    home_start(f->h);
    UNTIL(f, has(f->log, "still isn't loaded"), 3000);
    CHECK(has(f->boots_log, "LG Input Hook"), "it's noted");
    cJSON_Delete(removed(f));
    int before = hook_starts(f);
    pump_ms(f->loop, 500);
    CHECK(before && hook_starts(f) == before, "not tried again: %d, then %d", before, hook_starts(f));
    CHECK(access(f->boots_log, F_OK) != 0, "the history stays deleted");
    hf_free(f);

    /* removed while a key turned on still waits for it */
    f = hf_new(0, 0, 0);
    put_stopped_hook(f);
    f->hold = "inputhook.service/start";
    OpRes r = { 0 };
    ask_set(f, "{\"settingsKey\":true,\"onboarded\":true}", &r);
    UNTIL(f, hook_starts(f), 3000);
    cJSON_Delete(removed(f));
    let_go(f);
    UNTIL(f, r.done, 3000);
    CHECK(r.done == 1 && !r.ok, "the key's too late");
    CHECK(access(f->cfg_dir, F_OK) != 0 && access(f->boots_log, F_OK) != 0, "and nothing's written any more");
    hf_free(f);
}

/* ------------------------------------------------------------------ What takes seconds, beside the rest (in a process of its own) */

/* LG Input Hook's own start-up script goes first: Homebrew Channel runs it in the TV's first minute */
static void test_hook_has_its_time(void)
{
    for (int own = 0; own <= 1; own++) {
        HomeFix *f = hf_new(0, 0, 0);
        put_stopped_hook(f);
        put(f->uptime_file, "57.60 100.00\n"); /* (three seconds to go) */
        int64_t start = monotonic_ms();
        home_start(f->h);
        pump_ms(f->loop, 1000);
        CHECK(!hook_starts(f) && !strcmp(state_of(f, "settingsKey"), ON), "it's still to come: %s", state_of(f, "settingsKey"));
        if (own) put(f->hook_mark, ""); /* it has */
        UNTIL(f, hook_starts(f), own ? 3500 : 9000);
        CHECK(hook_starts(f) == !own, "%s: %d", own ? "loaded by its script" : "started by Home+", hook_starts(f));
        CHECK(own || monotonic_ms() - start >= 2990, "a minute into the start-up, and not before: %d ms", (int)(monotonic_ms() - start));
        hf_free(f);
    }
}

/* At its start: what's watched, in order, then the mode after 1.5 s and the boot script after 2 */
static void test_start(void)
{
    HomeFix *f = hf_new(1, 0, 1);
    char boots[340], script[340];
    snprintf(boots, sizeof boots, "%s/webosbrew/homeplus-boots.log", f->dir);
    snprintf(script, sizeof script, "%s/50-homeplus", f->initd_dir);
    put(boots, "2026-11-28T14:04:30Z boot 0badc0de up 50s: boot script started\n");
    put(f->uptime_file, "0.00 0.00\n"); /* (so Home+, just made, was installed before the TV started) */
    put(f->cfg_file, "{\"homeMode\":\"redirect\"}");
    f->opts.skip_startup_timers = 0;
    hf_restart(f);
    int64_t start = monotonic_ms();
    home_start(f->h);
    CHECK(has(boots, " boot 3f2a9c1e up 0s: service 0.30.0 started with no boot script in this start-up yet\n"), "its start is in the history");
    char *have = text_of(f->events);
    CHECK(!strcmp(have, "subscribe luna://com.webos.service.systemUIManager/getForegroundAppInfo\n"
                        "subscribe luna://com.webos.service.config/getConfigs\n"
                        "subscribe luna://com.webos.applicationManager/getAppLifeEvents\n"
                        "subscribe luna://com.webos.service.tvpower/power/getPowerState\n"
                        "subscribe luna://com.webos.applicationManager/getForegroundAppInfo\n"), "in this order:\n%s", have);
    free(have);
    UNTIL(f, has(f->events, "mount "), 6000);
    CHECK(has(f->events, "mount --bind ") && monotonic_ms() - start >= 1490, "No Flash after %d ms", (int)(monotonic_ms() - start));
    UNTIL(f, home_boot_script_exists(f->h), 6000);
    CHECK(readlink(script, boots, sizeof boots) > 0 && monotonic_ms() - start >= 1990, "the boot script after %d ms", (int)(monotonic_ms() - start));
    hf_free(f);

    /* Not once Home+ is being removed, and not without root */
    for (int root = 0; root <= 1; root++) {
        f = hf_new(1, 0, 1);
        put(f->cfg_file, "{\"homeMode\":\"watch\"}");
        with_left_redirect(f);
        f->root = root;
        f->opts.skip_startup_timers = 0;
        hf_restart(f);
        home_start(f->h);
        CHECK((sub_of(f, "/getConfigs") != NULL) == root, "the key filter's list %s", root ? "is watched" : "isn't its to change");
        if (root) cJSON_Delete(removed(f));
        unlink(f->events);
        pump_ms(f->loop, 2300);
        CHECK(!home_boot_script_exists(f->h), "no boot script");
        CHECK(has(f->events, "umount ") == !root, "%s", root ? "no mode" : "the mode is tried all the same");
        hf_free(f);
    }
}

/* A redirect that won't go for now mustn't strand the Home button: neither once its time is over, nor when asked */
static void test_restore_is_tried_again(int asked)
{
    HomeFix *f = hf_new(1, asked ? 0 : 200, 0);
    with_trial(f);
    put(f->fail_umount, "");
    if (asked) {
        OpRes a = { 0 };
        go_restore(f, &a);
        UNTIL(f, a.done, 5000);
        CHECK(!a.ok && !strcmp(a.err, "could not unmount LG Home redirect: simulated umount failure"), "it says why: %s", a.err);
    } else {
        UNTIL(f, has(f->log, "Home trial: "), 5000);
        CHECK(has(f->log, " Home trial: could not unmount LG Home redirect: simulated umount failure\n"), "said in the log");
    }
    int64_t failed = monotonic_ms();
    CHECK(!strcmp(state_of(f, "mode"), "redirect") && !strcmp(state_of(f, "noFlashActive"), "true") && !*state_of(f, "trialId"), "it's still there: %s", state_of(f, "mode"));
    CHECK(!strcmp(state_of(f, "trialAvailable"), "false"), "so no other trial");
    OpRes r = sync_home_set(f, "{\"trial\":\"start\",\"mode\":\"watch\"}");
    CHECK(!r.ok && !strcmp(r.err, "This Home button check is no longer available."), "nor when asked: %s", r.err);
    unlink(f->fail_umount);
    UNTIL(f, count_of(f->events, "umount ") == 2, 6000);
    CHECK(monotonic_ms() - failed >= 1900, "tried again after %d ms", (int)(monotonic_ms() - failed));
    UNTIL(f, !strcmp(state_of(f, "mode"), "off"), 3000);
    CHECK(!strcmp(state_of(f, "trialAvailable"), "true"), "then it's gone");
    CHECK(is_text(f->cfg_file, ""), "nothing's kept");
    hf_free(f);
}

/* A watch that ends is started again after 3 s, one that can't start after 10 */
static void test_watches_start_again(void)
{
    static const char *const WATCHES[] = { "/getAppLifeEvents", "/getPowerState", "Manager/getForegroundAppInfo" };
    HomeFix *f = hf_new(0, 0, 0);
    f->root = 0; /* (only its own: not the reload guard's) */
    home_start(f->h);
    CHECK(f->life_subscribed == 1, "the rest of the service catches up");
    home_on_foreground(f->h, "netflix");
    int64_t ended = monotonic_ms();
    for (int i = 0; i < 3; i++) end_sub(f, WATCHES[i]);
    CHECK(has(f->log, " app life subscription cancelled; retrying\n") && has(f->log, " foreground subscription cancelled; retrying\n") &&
          !has(f->log, "power"), "said in the log, but the power's");
    CHECK(!strcmp(home_last_foreground(f->h), "netflix"), "the app in front is still known");
    f->refuse_sub = "/getAppLifeEvents";
    UNTIL(f, sub_of(f, WATCHES[1]) && sub_of(f, WATCHES[2]), 8000);
    int took = (int)(monotonic_ms() - ended);
    CHECK(took >= 2990 && took < 8000, "again after %d ms", took);
    UNTIL(f, has(f->log, "watch failed"), 2000);
    int64_t failed = monotonic_ms();
    CHECK(has(f->log, " app life watch failed\n") && f->life_subscribed == 1, "one that can't start");
    f->refuse_sub = NULL;
    UNTIL(f, sub_of(f, WATCHES[0]), 16000);
    took = (int)(monotonic_ms() - failed);
    CHECK(took >= 9900 && took < 16000 && f->life_subscribed == 2, "again after %d ms", took);

    /* and it hears */
    const Sub *s = sub_of(f, WATCHES[2]);
    cJSON *m = cJSON_Parse("{\"returnValue\":true,\"foregroundAppInfo\":[{\"appId\":\"youtube\"}]}");
    s->on_msg(m, s->ctx);
    cJSON_Delete(m);
    CHECK(!strcmp(home_last_foreground(f->h), "youtube"), "youtube is in front: %s", home_last_foreground(f->h));
    m = cJSON_Parse("{\"returnValue\":true,\"foregroundAppInfo\":[]}");
    s->on_msg(m, s->ctx);
    cJSON_Delete(m);
    CHECK(!*home_last_foreground(f->h), "then nothing: %s", home_last_foreground(f->h));
    hf_free(f);
}

static void test_hook_ones(void)
{
    test_stopped_hook_is_started();
    test_hook_left_alone();
    test_hook_started_for_a_new_bind();
    test_hook_that_does_not_start();
    test_presses_use_up_the_tries();
    test_key_button_starts_the_hook();
    test_hook_in_failsafe_mode();
    test_uninstalled_hook();
    test_uninstall_and_a_stopped_hook();
    test_hook_has_its_time();
}

static void test_slow_ones(void)
{
    test_watches_start_again();
    test_start();
    test_start_tried_once();
    test_start_not_over_an_app();
    test_start_not_while_off();
    test_restore_is_tried_again(0);
    test_restore_is_tried_again(1);
}

/* What takes seconds runs beside the rest, in a process of its own */
static pid_t beside(void (*tests)(void))
{
    pid_t pid = fork(); /* (before there's a thread) */
    if (pid == 0) {
        tests();
        exit(failures ? 1 : 0);
    }
    CHECK(pid > 0, "a process of its own");
    return pid;
}

static void beside_over(pid_t pid, const char *what)
{
    int status = 0;
    CHECK(waitpid(pid, &status, 0) == pid && WIFEXITED(status) && WEXITSTATUS(status) == 0, "%s", what);
}

int main(void)
{
    setvbuf(stdout, NULL, _IOLBF, 0); /* (what's said is there even if it's stopped) */
    make_commands();
    pid_t slow = beside(test_slow_ones), hook = beside(test_hook_ones);

    test_pure_utils_and_key_token();
    test_redirect_mount_unmount_and_mountinfo();
    test_home_trial_lifecycle();
    test_binds_boot_script_keyfilter_and_uninstall();
    test_foreground_quit_return_and_standby_wake();
    test_calls_that_cannot_start();
    test_answers_at_once();
    test_freed_under_way();
    test_two_at_a_time();
    test_changes_do_not_overlap();
    test_redirect_page_in_place();
    test_binds_and_scripts_to_the_byte();
    test_key_buttons();
    test_files_that_cannot_be_written();
    test_mode_of_a_config();
    test_lg_home_page();
    test_lg_home_is_no_app();
    test_keys_without_system_ui();
    test_hook_binds_without_system_ui();
    test_lg_panels_are_apps();
    test_lg_new_home();
    test_whose_redirect();
    test_override_answer();
    test_late_keep();
    test_trial_of_the_key_filter();
    test_trial_and_a_restart();
    test_no_trial_over_anothers();
    test_chooser_comes_during_a_trial();
    test_start_over_lg_home();
    test_start_left_to_chooser();
    test_quit_waits_once();
    test_uninstall_in_order();
    test_uninstall_with_things_in_the_way();

    beside_over(slow, "the slow ones");
    beside_over(hook, "LG Input Hook, when it isn't running");
    rm_rf(commands);
    if (failures) {
        printf("home_test: %d FAILED (%d checks)\n", failures, checks);
        return 1;
    }
    printf("home_test: ok (%d checks)\n", checks);
    return 0;
}

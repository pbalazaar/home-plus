/* Unit tests for service/src/home.c (parity with home-exit, home-trial-api,
 * home-return, and setup tests). */
#include "home.h"
#include "luna_bus.h"
#include "util.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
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

/* ------------------------------------------------------------------ Shared Test Fixture */

typedef struct {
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
    char binds_file[340];
    char elev_dir[300];
    char mounts_file[300];
    char mountinfo_file[300];
    char mount_bin[300];
    char umount_bin[300];
    char ls_ctrl_bin[300];
    char mount_log[300];
    char fail_umount[300];
    char ls_ctrl_log[300];
    char dh_dir[300];
    char runtime_dir[300];

    int root;
    int lg_is_web;
    int kf_refuse;
    int kf_enable;
    int power_reason_ok;
    char power_reason[64];

    LunaSubMsgCb kf_sub_msg;
    void *kf_sub_ctx;

    int launches;
    char last_launch[128];
    int closes;
    char last_close[128];
    int dev_removes;
    int wakes_emitted;
    int fg_changed;

    Home *h;
} HomeFix;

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

typedef struct {
    HomeFix *f;
    char uri[256];
    char *params;
    LunaCallCb cb;
    void *ctx;
} AsyncCall;

static void deliver_call(Loop *loop, void *arg)
{
    (void)loop;
    AsyncCall *ac = arg;
    HomeFix *f = ac->f;
    cJSON *p = cJSON_Parse(ac->params ? ac->params : "{}");
    if (!p) p = cJSON_CreateObject();
    cJSON *r = cJSON_CreateObject();

    if (strstr(ac->uri, "/listApps")) {
        cJSON_AddTrueToObject(r, "returnValue");
        cJSON *apps = cJSON_AddArrayToObject(r, "apps");
        cJSON *lg = cJSON_CreateObject();
        cJSON_AddStringToObject(lg, "id", HOME_LG_ID);
        cJSON_AddStringToObject(lg, "folderPath", f->lg_dir);
        cJSON_AddItemToArray(apps, lg);
    } else if (strstr(ac->uri, "/launch")) {
        const char *id = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(p, "id"));
        if (id) {
            f->launches++;
            snprintf(f->last_launch, sizeof f->last_launch, "%s", id);
        }
        cJSON_AddTrueToObject(r, "returnValue");
    } else if (strstr(ac->uri, "/closeByAppId")) {
        const char *id = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(p, "id"));
        if (id) {
            f->closes++;
            snprintf(f->last_close, sizeof f->last_close, "%s", id);
        }
        cJSON_AddTrueToObject(r, "returnValue");
    } else if (strstr(ac->uri, "/dev/remove")) {
        f->dev_removes++;
        cJSON_AddTrueToObject(r, "returnValue");
    } else if (strstr(ac->uri, "/setConfigs")) {
        if (f->kf_refuse) {
            cJSON_AddFalseToObject(r, "returnValue");
            cJSON_AddStringToObject(r, "errorText", "refused");
        } else {
            cJSON_AddTrueToObject(r, "returnValue");
            /* Echo updated configs to keyfilter subscription */
            if (f->kf_sub_msg) {
                cJSON *cfgs = cJSON_GetObjectItemCaseSensitive(p, "configs");
                cJSON *val = cfgs ? cJSON_GetObjectItemCaseSensitive(cfgs, KEYFILTER_CONFIG) : NULL;
                cJSON *msg = cJSON_CreateObject();
                cJSON_AddTrueToObject(msg, "returnValue");
                cJSON_AddTrueToObject(msg, "subscribed");
                cJSON *outc = cJSON_AddObjectToObject(msg, "configs");
                if (val && cJSON_IsArray(val)) {
                    cJSON_AddItemToObject(outc, KEYFILTER_CONFIG, cJSON_Duplicate(val, 1));
                } else {
                    cJSON *arr = cJSON_AddArrayToObject(outc, KEYFILTER_CONFIG);
                    cJSON *lg = cJSON_CreateObject();
                    cJSON_AddStringToObject(lg, "file", "/lg/system.js");
                    cJSON_AddStringToObject(lg, "handler", "handleSystemKeys");
                    cJSON_AddItemToArray(arr, lg);
                }
                f->kf_sub_msg(msg, f->kf_sub_ctx);
                cJSON_Delete(msg);
            }
        }
    } else if (strstr(ac->uri, "/getProfiles")) {
        cJSON_AddTrueToObject(r, "returnValue");
        cJSON *profs = cJSON_AddObjectToObject(r, "profiles");
        cJSON *da = cJSON_AddObjectToObject(profs, "defaultApps");
        cJSON_AddFalseToObject(da, "support");
    } else if (strstr(ac->uri, "/getPowerOnReason")) {
        cJSON_AddBoolToObject(r, "returnValue", f->power_reason_ok);
        cJSON_AddStringToObject(r, "reason", f->power_reason);
    } else {
        cJSON_AddTrueToObject(r, "returnValue");
    }

    cJSON_Delete(p);
    LunaCallCb cb = ac->cb;
    void *ctx = ac->ctx;
    free(ac->params);
    free(ac);
    if (cb) cb(r, ctx);
    cJSON_Delete(r);
}

static uint64_t hf_next_id = 1;

static LunaCallId hf_luna_call(const char *uri, const char *params, int timeout_ms,
                               LunaCallCb cb, void *ctx, void *hctx)
{
    (void)timeout_ms;
    HomeFix *f = hctx;
    AsyncCall *ac = calloc(1, sizeof *ac);
    ac->f = f;
    snprintf(ac->uri, sizeof ac->uri, "%s", uri);
    ac->params = params ? strdup(params) : strdup("{}");
    ac->cb = cb;
    ac->ctx = ctx;
    loop_timer_add(f->loop, 0, 0, deliver_call, ac);
    return hf_next_id++;
}

static LunaSubId hf_luna_sub(const char *uri, const char *params,
                             LunaSubMsgCb on_msg, LunaSubCancelCb on_cancel,
                             void *ctx, void *hctx)
{
    (void)params; (void)on_cancel;
    HomeFix *f = hctx;
    if (strstr(uri, "/getConfigs")) {
        f->kf_sub_msg = on_msg;
        f->kf_sub_ctx = ctx;
        if (f->kf_enable && on_msg) {
            cJSON *msg = cJSON_CreateObject();
            cJSON_AddTrueToObject(msg, "returnValue");
            cJSON_AddTrueToObject(msg, "subscribed");
            cJSON *cfgs = cJSON_AddObjectToObject(msg, "configs");
            cJSON *arr = cJSON_AddArrayToObject(cfgs, KEYFILTER_CONFIG);
            cJSON *lg = cJSON_CreateObject();
            cJSON_AddStringToObject(lg, "file", "/lg/system.js");
            cJSON_AddStringToObject(lg, "handler", "handleSystemKeys");
            cJSON_AddItemToArray(arr, lg);
            on_msg(msg, ctx);
            cJSON_Delete(msg);
        }
    }
    return hf_next_id++;
}

static void write_mock_scripts(HomeFix *f)
{
    char buf[1024];
    snprintf(buf, sizeof buf,
             "#!/bin/sh\n"
             "echo \"mount $*\" >> '%s'\n"
             "exit 0\n", f->mount_log);
    write_file_atomic(f->mount_bin, buf, strlen(buf), 0755);

    snprintf(buf, sizeof buf,
             "#!/bin/sh\n"
             "echo \"umount $*\" >> '%s'\n"
             "if [ -f '%s' ]; then\n"
             "  echo 'simulated unmount failure' >&2\n"
             "  exit 1\n"
             "fi\n"
             "exit 0\n", f->mount_log, f->fail_umount);
    write_file_atomic(f->umount_bin, buf, strlen(buf), 0755);

    snprintf(buf, sizeof buf,
             "#!/bin/sh\n"
             "echo \"ls-control $*\" >> '%s'\n"
             "exit 0\n", f->ls_ctrl_log);
    write_file_atomic(f->ls_ctrl_bin, buf, strlen(buf), 0755);
}

static HomeFix *hf_new(int lg_web, int trial_ms, int kf_enable)
{
    HomeFix *f = calloc(1, sizeof *f);
    f->loop = loop_new();
    f->work = work_pool_new(f->loop, 2);
    f->root = 1;
    f->lg_is_web = lg_web;
    f->kf_enable = kf_enable;
    f->power_reason_ok = 1;
    snprintf(f->power_reason, sizeof f->power_reason, "remoteKey");

    snprintf(f->dir, sizeof f->dir, "/tmp/homeplus-home-test-XXXXXX");
    if (!mkdtemp(f->dir)) return NULL;

    snprintf(f->cfg_dir, sizeof f->cfg_dir, "%s/config", f->dir);
    snprintf(f->cfg_file, sizeof f->cfg_file, "%s/config/config.json", f->dir);
    snprintf(f->app_dir, sizeof f->app_dir, "%s/applications/%s", f->dir, HOME_NATIVE_ID);
    snprintf(f->lg_dir, sizeof f->lg_dir, "%s/lg home", f->dir); /* space tests octal unescaping! */
    snprintf(f->lg_main, sizeof f->lg_main, "%s/index.html", f->lg_dir);
    snprintf(f->svc_dir, sizeof f->svc_dir, "%s/service", f->dir);
    snprintf(f->initd_dir, sizeof f->initd_dir, "%s/webosbrew/init.d", f->dir);
    snprintf(f->binds_file, sizeof f->binds_file, "%s/lginputhook/keybinds.json", f->dir);
    snprintf(f->elev_dir, sizeof f->elev_dir, "%s/luna-service2-dev", f->dir);
    snprintf(f->mounts_file, sizeof f->mounts_file, "%s/mounts", f->dir);
    snprintf(f->mountinfo_file, sizeof f->mountinfo_file, "%s/mountinfo", f->dir);
    snprintf(f->mount_bin, sizeof f->mount_bin, "%s/mount.sh", f->dir);
    snprintf(f->umount_bin, sizeof f->umount_bin, "%s/umount.sh", f->dir);
    snprintf(f->ls_ctrl_bin, sizeof f->ls_ctrl_bin, "%s/ls-control.sh", f->dir);
    snprintf(f->mount_log, sizeof f->mount_log, "%s/mount-calls.log", f->dir);
    snprintf(f->fail_umount, sizeof f->fail_umount, "%s/fail-umount", f->dir);
    snprintf(f->ls_ctrl_log, sizeof f->ls_ctrl_log, "%s/ls-control.log", f->dir);
    snprintf(f->dh_dir, sizeof f->dh_dir, "%s/default-home", f->dir);
    snprintf(f->runtime_dir, sizeof f->runtime_dir, "%s/runtime", f->dir);

    mkdir_p(f->cfg_dir, 0755);
    mkdir_p(f->app_dir, 0755);
    mkdir_p(f->lg_dir, 0755);
    mkdir_p(f->svc_dir, 0755);
    mkdir_p(f->initd_dir, 0755);
    mkdir_p(f->runtime_dir, 0755);

    write_file_atomic(f->mounts_file, "", 0, 0644);
    write_file_atomic(f->mountinfo_file, "", 0, 0644);
    write_mock_scripts(f);

    /* App dir manifest + boot script */
    char p[360];
    snprintf(p, sizeof p, "%s/appinfo.json", f->app_dir);
    write_file_atomic(p, "{\"id\":\"com.github.pbalazaar.homeplus\"}", 38, 0644);
    snprintf(p, sizeof p, "%s/init.d", f->app_dir);
    mkdir_p(p, 0755);
    snprintf(p, sizeof p, "%s/init.d/50-homeplus", f->app_dir);
    write_file_atomic(p, "#!/bin/sh\necho boot\n", 20, 0755);

    /* LG Home manifest + index.html */
    snprintf(p, sizeof p, "%s/appinfo.json", f->lg_dir);
    const char *lg_info = lg_web ? "{\"id\":\"com.webos.app.home\",\"type\":\"web\",\"main\":\"index.html\"}"
                                 : "{\"id\":\"com.webos.app.home\",\"type\":\"qml\"}";
    write_file_atomic(p, lg_info, strlen(lg_info), 0644);
    if (lg_web) write_file_atomic(f->lg_main, "<html>LG</html>", 15, 0644);

    LunaTestHooks hooks = { .call = hf_luna_call, .subscribe = hf_luna_sub, .hook_ctx = f };
    luna_set_test_hooks(&hooks);

    HomeOpts opts = {
        .loop = f->loop,
        .work = f->work,
        .port = 47823,
        .version = "0.30.0",
        .app_dir = f->app_dir,
        .service_dir = f->svc_dir,
        .initd_dir = f->initd_dir,
        .inputhook_binds = f->binds_file,
        .elevation_dir = f->elev_dir,
        .mounts_file = f->mounts_file,
        .mountinfo_file = f->mountinfo_file,
        .mount_bin = f->mount_bin,
        .umount_bin = f->umount_bin,
        .ls_control_bin = f->ls_ctrl_bin,
        .default_home_dir = f->dh_dir,
        .runtime_dir = f->runtime_dir,
        .binds_retry_ms = 150,
        .trial_ms = trial_ms > 0 ? trial_ms : 60000,
        .uninstall_delay_ms = 40,
        .uninstall_wait_ms = 2000,
        .uninstall_poll_ms = 25,
        .skip_startup_timers = 1,
        .on_emit = hf_on_emit,
        .on_foreground_changed = hf_on_fg,
        .is_root_fn = hf_is_root,
        .read_config_fn = hf_read_cfg,
        .write_config_fn = hf_write_cfg,
        .config_dir_fn = hf_cfg_dir,
        .config_path_fn = hf_cfg_path,
        .ctx = f
    };
    f->h = home_new(&opts);
    return f;
}

static void hf_free(HomeFix *f)
{
    if (!f) return;
    luna_set_test_hooks(NULL);
    home_free(f->h);
    work_pool_free(f->work);
    loop_free(f->loop);
    rm_rf(f->dir);
    free(f);
}

typedef struct {
    int done;
    int ok;
    cJSON *json;
    char err[256];
} OpRes;

static void on_done_cb(int ok, const LangProblem *err, void *ctx)
{
    OpRes *r = ctx;
    r->done = 1;
    r->ok = ok;
    snprintf(r->err, sizeof r->err, "%s", err ? problem_message(err) : "");
}

static void on_json_cb(int ok, cJSON *json, const LangProblem *err, void *ctx)
{
    OpRes *r = ctx;
    r->done = 1;
    r->ok = ok;
    r->json = json;
    snprintf(r->err, sizeof r->err, "%s", err ? problem_message(err) : "");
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

static OpRes sync_home_set(HomeFix *f, const char *json)
{
    cJSON *b = cJSON_Parse(json);
    OpRes r = { 0 };
    home_set(f->h, b, on_done_cb, &r);
    cJSON_Delete(b);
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

    /* Second Home instance reads the persisted token */
    HomeOpts opts = {
        .loop = f->loop, .config_dir_fn = hf_cfg_dir, .config_path_fn = hf_cfg_path,
        .read_config_fn = hf_read_cfg, .write_config_fn = hf_write_cfg, .ctx = f
    };
    Home *h2 = home_new(&opts);
    CHECK(strcmp(home_key_token(h2), saved) == 0, "key-token persisted across restart");
    home_free(h2);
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
          strstr(r.err, "simulated unmount failure") != NULL, "failed umount error: %s", r.err);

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
    char esc_main[400];
    size_t j = 0;
    for (size_t i = 0; f->lg_main[i] && j + 5 < sizeof esc_main; i++) {
        if (f->lg_main[i] == ' ') { memcpy(esc_main + j, "\\040", 4); j += 4; }
        else esc_main[j++] = f->lg_main[i];
    }
    esc_main[j] = '\0';

    char mi[600];
    snprintf(mi, sizeof mi, "36 25 179:12 /other/index.html %s rw - ext4 /dev/a rw\n", esc_main);
    write_file_atomic(f->mountinfo_file, mi, strlen(mi), 0644);
    st = sync_home_state(f);
    CHECK(st.done && st.ok && cJSON_IsFalse(cJSON_GetObjectItemCaseSensitive(st.json, "trialAvailable")),
          "third-party bind blocks trialAvailable");
    cJSON_Delete(st.json);

    /* Leftover Home+ redirect IS unmounted on apply_home_mode */
    unlink(f->mount_log);
    snprintf(mi, sizeof mi, "36 25 179:12 /lib/homeplus/home-redirect.html %s rw - ext4 /dev/a rw\n", esc_main);
    write_file_atomic(f->mountinfo_file, mi, strlen(mi), 0644);
    OpRes ar = { 0 };
    home_apply_mode(f->h, on_done_cb, &ar);
    pump_until(f->loop, &ar.done, 3000);
    CHECK(ar.done && ar.ok, "apply unmounted leftover redirect");
    char *mlog = read_file_all(f->mount_log, 4096, NULL);
    CHECK(mlog && strstr(mlog, "umount ") != NULL, "umount invoked on leftover redirect");
    free(mlog);

    hf_free(f);
}

static void test_home_trial_lifecycle(void)
{
    HomeFix *f = hf_new(1, 250, 0);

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

    /* Concurrent change rejected during trial */
    r = sync_home_set(f, "{\"mode\":\"off\"}");
    CHECK(r.done && !r.ok && strstr(r.err, "already in progress") != NULL, "concurrent rejected");

    /* Missing/wrong trialId rejected */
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

    /* Start second trial -> extend -> let expire automatically */
    r = sync_home_set(f, "{\"trial\":\"start\",\"mode\":\"redirect\"}");
    CHECK(r.done && r.ok, "start redirect trial ok");
    st = sync_home_state(f);
    char tid2[64];
    snprintf(tid2, sizeof tid2, "%s", cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(st.json, "trialId")));
    CHECK(strcmp(tid2, tid1) != 0 && cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(st.json, "noFlashActive")),
          "new trialId & noFlashActive");
    cJSON_Delete(st.json);

    pump_ms(f->loop, 120);
    snprintf(body, sizeof body, "{\"trial\":\"extend\",\"trialId\":\"%s\"}", tid2);
    r = sync_home_set(f, body);
    CHECK(r.done && r.ok, "extend ok");
    pump_ms(f->loop, 160);
    st = sync_home_state(f);
    CHECK(strcmp(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(st.json, "trialId")), tid2) == 0,
          "still active beyond original 250ms after extend");
    cJSON_Delete(st.json);

    /* Wait for extended deadline to expire */
    pump_ms(f->loop, 200);
    st = sync_home_state(f);
    CHECK(strcmp(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(st.json, "mode")), "off") == 0 &&
          cJSON_IsFalse(cJSON_GetObjectItemCaseSensitive(st.json, "noFlashActive")),
          "auto-restored on expiry");
    cJSON_Delete(st.json);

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
        char roles[340], own_role[380], old_role[380], other_role[380];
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
        pump_ms(f->loop, 120);
        CHECK(f->dev_removes == 1, "dev/remove requested");
        CHECK(access(own_role, F_OK) == 0, "own role still present while manifest exists");

        /* Remove manifest -> poller cleans own_role and calls ls-control scan-services */
        char manifest[360];
        snprintf(manifest, sizeof manifest, "%s/appinfo.json", f->app_dir);
        unlink(manifest);
        pump_ms(f->loop, 150);
        CHECK(access(own_role, F_OK) != 0, "own role cleaned after manifest gone");
        CHECK(access(other_role, F_OK) == 0, "other role still kept");
        char *lsc = read_file_all(f->ls_ctrl_log, 256, NULL);
        CHECK(lsc && strstr(lsc, "ls-control scan-services") != NULL, "ls-control scan-services ran");
        free(lsc);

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
    home_on_no_foreground(f->h);
    pump_ms(f->loop, 20);
    CHECK(f->launches == before_l, "waits 50ms grace");
    pump_ms(f->loop, 80);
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
    pump_ms(f->loop, 750);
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
    pump_ms(f->loop, 750);
    CHECK(f->launches == before_l + 1, "power-off close remembered at standby");

    hf_free(f);
}

int main(void)
{
    test_pure_utils_and_key_token();
    test_redirect_mount_unmount_and_mountinfo();
    test_home_trial_lifecycle();
    test_binds_boot_script_keyfilter_and_uninstall();
    test_foreground_quit_return_and_standby_wake();

    if (failures) {
        printf("home_test: %d FAILED (%d checks)\n", failures, checks);
        return 1;
    }
    printf("home_test: ok (%d checks)\n", checks);
    return 0;
}

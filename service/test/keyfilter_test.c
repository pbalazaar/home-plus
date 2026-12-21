/* Unit tests for service/src/keyfilter.c (parity with test/keyfilter.test.js unit tests) */
#include "keyfilter.h"
#include "luna_bus.h"
#include "util.h"

#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static int failures;

#define CHECK(cond, ...)                                    \
    do {                                                    \
        if (!(cond)) {                                      \
            failures++;                                     \
            printf("  FAIL (line %d): ", __LINE__);         \
            printf(__VA_ARGS__);                            \
            printf("\n");                                   \
        }                                                   \
    } while (0)

static cJSON *make_lg_list(int include_system_keys)
{
    static const char *const ITEMS[][2] = {
        { "preProcess", "handleKeyBlockByApp" },
        { "systemUi", "handleGamepadKeys" },
        { "systemUi", "handleSystemKeys" },
        { "appLaunch", "handleHotkeys" }
    };
    cJSON *arr = cJSON_CreateArray();
    for (size_t i = 0; i < sizeof ITEMS / sizeof ITEMS[0]; i++) {
        if (!include_system_keys && !strcmp(ITEMS[i][1], "handleSystemKeys")) continue;
        cJSON *o = cJSON_CreateObject();
        char f[128];
        snprintf(f, sizeof f, "/usr/lib/qt5/qml/KeyFilters/%s.js", ITEMS[i][0]);
        cJSON_AddStringToObject(o, "file", f);
        cJSON_AddStringToObject(o, "handler", ITEMS[i][1]);
        cJSON_AddItemToArray(arr, o);
    }
    return arr;
}

typedef struct {
    cJSON *base;
    cJSON *held;
    int has_held;
    int refuse;
    int set_count;
    int last_was_null;
    int last_volatile;
    LunaSubMsgCb sub_msg;
    void *sub_ctx;
    char dir[256];
    char token[64];
    int rebuilds;
    char last_rebuild[64];
    StrBuf logs;
} FakeConfigd;

static const cJSON *cd_now(const FakeConfigd *c) { return c->has_held ? c->held : c->base; }

static void cd_say(FakeConfigd *c)
{
    if (!c->sub_msg) return;
    cJSON *p = cJSON_CreateObject();
    cJSON_AddTrueToObject(p, "returnValue");
    cJSON_AddTrueToObject(p, "subscribed");
    cJSON *cfgs = cJSON_AddObjectToObject(p, "configs");
    cJSON_AddItemToObject(cfgs, KEYFILTER_CONFIG, cJSON_Duplicate(cd_now(c), 1));
    c->sub_msg(p, c->sub_ctx);
    cJSON_Delete(p);
}

static LunaCallId cd_call(const char *uri, const char *params, int timeout_ms,
                          LunaCallCb cb, void *ctx, void *hctx)
{
    (void)timeout_ms;
    FakeConfigd *c = hctx;
    cJSON *p = cJSON_Parse(params ? params : "{}");
    cJSON *r = cJSON_CreateObject();
    if (strstr(uri, "/setConfigs")) {
        c->set_count++;
        c->last_volatile = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(p, "volatile"));
        if (c->refuse) {
            cJSON_AddFalseToObject(r, "returnValue");
            cJSON_AddStringToObject(r, "errorText", "Denied method call \"setConfigs\"");
        } else {
            cJSON *cfgs = cJSON_GetObjectItemCaseSensitive(p, "configs");
            cJSON *val = cfgs ? cJSON_GetObjectItemCaseSensitive(cfgs, KEYFILTER_CONFIG) : NULL;
            cJSON_Delete(c->held);
            if (!val || cJSON_IsNull(val)) {
                c->held = NULL;
                c->has_held = 0;
                c->last_was_null = 1;
            } else {
                c->held = cJSON_Duplicate(val, 1);
                c->has_held = 1;
                c->last_was_null = 0;
            }
            cJSON_AddTrueToObject(r, "returnValue");
        }
    } else {
        cJSON_AddTrueToObject(r, "returnValue");
    }
    cJSON_Delete(p);
    if (cb) cb(r, ctx);
    cJSON_Delete(r);
    if (!c->refuse && strstr(uri, "/setConfigs")) cd_say(c);
    return (LunaCallId)c->set_count;
}

static LunaSubId cd_sub(const char *uri, const char *params,
                        LunaSubMsgCb on_msg, LunaSubCancelCb on_cancel,
                        void *ctx, void *hctx)
{
    (void)uri; (void)params; (void)on_cancel;
    FakeConfigd *c = hctx;
    c->sub_msg = on_msg;
    c->sub_ctx = ctx;
    return 1;
}

static const char *get_dir(void *ctx) { return ((FakeConfigd *)ctx)->dir; }
static const char *get_tok(void *ctx) { return ((FakeConfigd *)ctx)->token; }
static void on_rebuilt(const char *what, void *ctx)
{
    FakeConfigd *c = ctx;
    c->rebuilds++;
    snprintf(c->last_rebuild, sizeof c->last_rebuild, "%s", what);
}
static void on_log(const char *msg, void *ctx)
{
    FakeConfigd *c = ctx;
    sb_puts(&c->logs, msg);
    sb_putc(&c->logs, '\n');
}

static int count_kf_files(const char *dir)
{
    DIR *d = opendir(dir);
    if (!d) return 0;
    int n = 0;
    struct dirent *de;
    while ((de = readdir(d)) != NULL) {
        if (!strncmp(de->d_name, "keyfilter-", 10)) n++;
    }
    closedir(d);
    return n;
}

typedef struct { int called, ok; char err[256]; } SetRes;
static void on_set(int ok, const char *err, void *ctx)
{
    SetRes *r = ctx;
    r->called++;
    r->ok = ok;
    snprintf(r->err, sizeof r->err, "%s", err ? err : "");
}

static void test_with_filter_and_source(void)
{
    cJSON *lg = make_lg_list(1);
    cJSON *ours = keyfilter_with_filter(lg, "/var/lib/homeplus/keyfilter-a.js");
    CHECK(ours && cJSON_GetArraySize(ours) == 5, "spliced length 5");
    CHECK(!strcmp(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(cJSON_GetArrayItem(ours, 2), "handler")),
                  KEYFILTER_HANDLER), "inserted before handleSystemKeys");
    cJSON *again = keyfilter_with_filter(ours, "/var/lib/homeplus/keyfilter-b.js");
    CHECK(again && cJSON_GetArraySize(again) == 5, "replaced previous");
    cJSON *back = keyfilter_with_filter(again, NULL);
    CHECK(back && cJSON_GetArraySize(back) == 4, "removed back to 4");
    cJSON_Delete(ours); cJSON_Delete(again); cJSON_Delete(back); cJSON_Delete(lg);

    cJSON *no_sys = make_lg_list(0);
    CHECK(keyfilter_with_filter(no_sys, "/x.js") == NULL, "unknown list returns NULL");
    cJSON_Delete(no_sys);

    char *src = keyfilter_source(1, 1, 0, "http://127.0.0.1:47823/api/key", "secret48",
                                 "com.github.pbalazaar.homeplus", "com.webos.app.home");
    CHECK(src && strstr(src, "var homeplusKeys = {\"home\":true,\"settings\":true,\"input\":false};") != NULL, "keys json");
    CHECK(src && strstr(src, "\"X-Homeplus-Token\", \"secret48\"") != NULL, "token embedded");
    CHECK(src && strstr(src, "function handleHomePlusKeys(key, pressed, autoRepeat)") != NULL, "handler fn");
    free(src);
}

static void test_lifecycle(void)
{
    Loop *loop = loop_new();
    luna_init(loop, NULL);

    FakeConfigd cd = { .base = make_lg_list(1) };
    snprintf(cd.dir, sizeof cd.dir, "/tmp/homeplus-kf-test-XXXXXX");
    CHECK(mkdtemp(cd.dir) != NULL, "mkdtemp");
    snprintf(cd.token, sizeof cd.token, "t1");
    sb_init(&cd.logs);

    LunaTestHooks hooks = { .call = cd_call, .subscribe = cd_sub, .hook_ctx = &cd };
    luna_set_test_hooks(&hooks);

    KeyFilterOpts opts = {
        .loop = loop, .dir_fn = get_dir, .token_fn = get_tok,
        .api = "http://127.0.0.1:47823/api/key",
        .app_id = "com.github.pbalazaar.homeplus", .lg_home = "com.webos.app.home",
        .rebuilt_fn = on_rebuilt, .log_fn = on_log, .ctx = &cd
    };
    KeyFilter *kf = keyfilter_new(&opts);
    keyfilter_start(kf);

    /* Before configd answers: unavailable, no setConfigs */
    SetRes r = { 0 };
    keyfilter_set(kf, 0, 1, 0, on_set, &r);
    CHECK(r.called == 1 && r.ok == 1, "set before list");
    CHECK(keyfilter_available(kf) == 0 && cd.set_count == 0 && count_kf_files(cd.dir) == 0, "no files yet");

    /* configd answers -> filter goes in immediately */
    cd_say(&cd);
    CHECK(keyfilter_available(kf) == 1, "available now");
    CHECK(cd.set_count == 1 && cd.last_volatile == 1, "setConfigs volatile");
    CHECK(keyfilter_takes(kf, "settings") == 1 && keyfilter_takes(kf, "home") == 0, "takes settings only");
    CHECK(count_kf_files(cd.dir) == 1, "1 filter file");
    CHECK(cd.rebuilds == 1 && !strcmp(cd.last_rebuild, "Home+ changed the list"), "rebuild noted once (no echo)");

    /* Same keys again -> no-op */
    memset(&r, 0, sizeof r);
    keyfilter_set(kf, 0, 1, 0, on_set, &r);
    CHECK(r.ok && cd.set_count == 1, "idempotent set");

    /* Restart with same token leaves configd alone */
    keyfilter_free(kf);
    cd.sub_msg = NULL;
    cd.rebuilds = 0;
    kf = keyfilter_new(&opts);
    keyfilter_start(kf);
    cd_say(&cd);
    memset(&r, 0, sizeof r);
    keyfilter_set(kf, 0, 1, 0, on_set, &r);
    CHECK(r.ok && cd.set_count == 1 && cd.rebuilds == 0 && keyfilter_takes(kf, "settings"), "restart same token no-op");

    /* configd reconfigure drops volatile -> put back automatically */
    cJSON_Delete(cd.held); cd.held = NULL; cd.has_held = 0;
    cd_say(&cd);
    CHECK(cd.set_count == 2 && keyfilter_takes(kf, "settings") == 1, "re-applied after reconfigure");
    CHECK(cd.rebuilds == 2, "external change + homeplus re-apply");

    /* Changing keys writes new file and tidies old */
    memset(&r, 0, sizeof r);
    keyfilter_set(kf, 1, 1, 0, on_set, &r);
    CHECK(r.ok && cd.set_count == 3 && count_kf_files(cd.dir) == 1 && keyfilter_takes(kf, "home") == 1, "new file tidies old");

    /* Remove restores LG list (null) and deletes files */
    memset(&r, 0, sizeof r);
    keyfilter_remove(kf, on_set, &r);
    CHECK(r.ok && cd.last_was_null == 1 && count_kf_files(cd.dir) == 0 && !keyfilter_takes(kf, "home"), "removed cleanly");

    /* Refusal reports error */
    cd.refuse = 1;
    memset(&r, 0, sizeof r);
    keyfilter_set(kf, 0, 1, 0, on_set, &r);
    CHECK(r.called == 1 && !r.ok && strstr(r.err, "Denied"), "refusal reported: %s", r.err);
    CHECK(!keyfilter_takes(kf, "settings"), "takes stays 0 on refusal");

    keyfilter_free(kf);
    cJSON_Delete(cd.base);
    cJSON_Delete(cd.held);
    sb_free(&cd.logs);
    rm_rf(cd.dir);
    luna_shutdown();
    loop_free(loop);
}

int main(void)
{
    test_with_filter_and_source();
    test_lifecycle();
    if (failures) {
        printf("keyfilter_test: %d failure(s)\n", failures);
        return 1;
    }
    printf("keyfilter_test: ok\n");
    return 0;
}

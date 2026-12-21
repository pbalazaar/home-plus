/* Unit tests for service/src/reload_guard.c (parity with test/reload-guard.test.js unit tests) */
#include "luna_bus.h"
#include "reload_guard.h"
#include "util.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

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

typedef struct {
    int64_t t;
    StrBuf logs;
    int refuse;
    LunaSubMsgCb sub_msg;
    LunaSubCancelCb sub_cancel;
    void *sub_ctx;
    int sub_active;
    char closed[16][64];
    int nclosed;
} FakeSysui;

static int64_t fake_now(void *ctx) { return ((FakeSysui *)ctx)->t; }

static void fake_log(const char *msg, void *ctx)
{
    FakeSysui *s = ctx;
    sb_puts(&s->logs, msg);
    sb_putc(&s->logs, '\n');
}

static LunaCallId sysui_call(const char *uri, const char *params, int timeout_ms,
                             LunaCallCb cb, void *ctx, void *hctx)
{
    (void)timeout_ms;
    FakeSysui *s = hctx;
    CHECK(!strcmp(uri, "luna://com.webos.service.systemUIManager/closeByAppId"), "close uri: %s", uri);
    cJSON *p = cJSON_Parse(params ? params : "{}");
    const char *id = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(p, "appId"));
    if (id && s->nclosed < 16) snprintf(s->closed[s->nclosed++], 64, "%s", id);
    cJSON_Delete(p);
    cJSON *r = cJSON_CreateObject();
    cJSON_AddTrueToObject(r, "returnValue");
    if (cb) cb(r, ctx);
    cJSON_Delete(r);
    return 1;
}

static LunaSubId sysui_sub(const char *uri, const char *params,
                           LunaSubMsgCb on_msg, LunaSubCancelCb on_cancel,
                           void *ctx, void *hctx)
{
    FakeSysui *s = hctx;
    CHECK(!strcmp(uri, "luna://com.webos.service.systemUIManager/getForegroundAppInfo"), "sub uri");
    CHECK(strstr(params, "\"subscribe\":true") != NULL, "sub params");
    s->sub_msg = on_msg;
    s->sub_cancel = on_cancel;
    s->sub_ctx = ctx;
    s->sub_active = 1;
    if (s->refuse) {
        cJSON *r = cJSON_CreateObject();
        cJSON_AddFalseToObject(r, "returnValue");
        cJSON_AddStringToObject(r, "errorText", "Unknown method \"getForegroundAppInfo\"");
        on_msg(r, ctx);
        cJSON_Delete(r);
    }
    return 1;
}

static void sysui_cancel(uint64_t handle, void *hctx)
{
    (void)handle;
    FakeSysui *s = hctx;
    s->sub_active = 0;
}

static void show_apps(FakeSysui *s, const char *const *ids, int n)
{
    if (!s->sub_active || !s->sub_msg) return;
    cJSON *p = cJSON_CreateObject();
    cJSON_AddTrueToObject(p, "returnValue");
    cJSON *arr = cJSON_AddArrayToObject(p, "foregroundAppInfo");
    for (int i = 0; i < n; i++) {
        cJSON *o = cJSON_CreateObject();
        cJSON_AddStringToObject(o, "appId", ids[i]);
        cJSON_AddItemToArray(arr, o);
    }
    s->sub_msg(p, s->sub_ctx);
    cJSON_Delete(p);
}

int main(void)
{
    Loop *loop = loop_new();
    luna_init(loop, NULL);

    /* Case 1: QS and IP closed once per rebuild */
    FakeSysui s = { .t = 1000 };
    sb_init(&s.logs);
    LunaTestHooks hooks = { .call = sysui_call, .subscribe = sysui_sub, .cancel = sysui_cancel, .hook_ctx = &s };
    luna_set_test_hooks(&hooks);

    ReloadGuardOpts opts = { .loop = loop, .now_ms = fake_now, .log_fn = fake_log, .ctx = &s };
    ReloadGuard *g = reload_guard_new(&opts);
    reload_guard_start(g);

    show_apps(&s, NULL, 0);
    reload_guard_rebuilt(g, "Home+ changed the list");
    s.t = 1412;
    const char *qs[] = { RELOAD_GUARD_QUICK_SETTINGS };
    show_apps(&s, qs, 1);
    CHECK(s.nclosed == 1 && !strcmp(s.closed[0], RELOAD_GUARD_QUICK_SETTINGS), "closed QS");
    CHECK(strstr(s.logs.data, "LG's Quick Settings came on screen by itself 412 ms after Home+ changed the list; closing it") != NULL, "log line");

    show_apps(&s, NULL, 0);
    s.t = 3000;
    show_apps(&s, qs, 1);
    CHECK(s.nclosed == 1, "once per rebuild: 2nd QS stays");

    show_apps(&s, NULL, 0);
    const char *ip[] = { RELOAD_GUARD_INPUT_PICKER };
    show_apps(&s, ip, 1);
    CHECK(s.nclosed == 2 && !strcmp(s.closed[1], RELOAD_GUARD_INPUT_PICKER), "IP closed once");

    reload_guard_rebuilt(g, "the list changed");
    show_apps(&s, NULL, 0);
    s.t += 300;
    show_apps(&s, qs, 1);
    CHECK(s.nclosed == 3 && !strcmp(s.closed[2], RELOAD_GUARD_QUICK_SETTINGS), "new rebuild arms again");

    reload_guard_free(g);
    sb_free(&s.logs);

    /* Case 2: already shown, overlay, asked(), and past WATCH_MS stay open */
    memset(&s, 0, sizeof s);
    s.t = 5000;
    sb_init(&s.logs);
    g = reload_guard_new(&opts);
    reload_guard_start(g);
    reload_guard_rebuilt(g, "Home+ changed the list");
    show_apps(&s, ip, 1); /* baseline snapshot */
    s.t += 200;
    const char *ip_ov[] = { RELOAD_GUARD_INPUT_PICKER, "com.github.pbalazaar.homeplus.cc" };
    show_apps(&s, ip_ov, 2);
    reload_guard_asked(g, RELOAD_GUARD_QUICK_SETTINGS);
    s.t += 2500;
    const char *all3[] = { RELOAD_GUARD_INPUT_PICKER, "com.github.pbalazaar.homeplus.cc", RELOAD_GUARD_QUICK_SETTINGS };
    show_apps(&s, all3, 3);
    CHECK(s.nclosed == 0, "asked/baseline/overlay not closed");

    reload_guard_rebuilt(g, "the list changed");
    show_apps(&s, NULL, 0);
    s.t += RELOAD_GUARD_WATCH_MS;
    const char *both[] = { RELOAD_GUARD_QUICK_SETTINGS, RELOAD_GUARD_INPUT_PICKER };
    show_apps(&s, both, 2);
    CHECK(s.nclosed == 0 && s.logs.len == 0, "past WATCH_MS not closed");
    reload_guard_free(g);
    sb_free(&s.logs);

    /* Case 3: TV refuses getForegroundAppInfo -> logged once */
    memset(&s, 0, sizeof s);
    s.refuse = 1;
    sb_init(&s.logs);
    g = reload_guard_new(&opts);
    reload_guard_start(g);
    reload_guard_rebuilt(g, "Home+ changed the list");
    CHECK(s.nclosed == 0, "no close when refused");
    CHECK(s.logs.data && strstr(s.logs.data, "can't watch them: Unknown method \"getForegroundAppInfo\""), "refusal logged");
    reload_guard_free(g);
    sb_free(&s.logs);

    luna_shutdown();
    loop_free(loop);

    if (failures) {
        printf("reload_guard_test: %d failure(s)\n", failures);
        return 1;
    }
    printf("reload_guard_test: ok\n");
    return 0;
}

/* Tests of service/src/reload_guard.c: LG's Quick Settings and Input picker, up by themselves after the compositor rebuilt
 * its key filters, against a stand-in for LG's systemUIManager. */
#include "js.h"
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

#define QS RELOAD_GUARD_QUICK_SETTINGS
#define IP RELOAD_GUARD_INPUT_PICKER
#define OVERLAY "com.github.pbalazaar.homeplus.cc"

typedef struct {
    Loop *loop;
    ReloadGuard *g;
    int64_t t;
    const char *cannot_say;  /* getForegroundAppInfo is refused, so */
    const char *wont_close;  /* and so is closeByAppId */
    int no_watch, gone;      /* they can't even be asked */
    int hold;                /* closeByAppId isn't answered */
    LunaCallCb cb;           /* the one that waits */
    LunaSubMsgCb on_msg;     /* who's subscribed (NULL: nobody) */
    LunaSubCancelCb on_cancel;
    void *sub_ctx;
    int subscribed;          /* so often */
    int told;                /* so often: whether LG's system UI manager is there has changed */
    StrBuf closed, log;      /* a line each */
} Tv;

static LunaCallId tv_call(const char *uri, const char *params, int timeout_ms, LunaCallCb cb, void *ctx, void *hook)
{
    Tv *tv = hook;
    CHECK(!strcmp(uri, "luna://com.webos.service.systemUIManager/closeByAppId"), "%s", uri);
    if (tv->gone) return 0;
    sb_printf(&tv->closed, "%s\n", params);
    if (tv->hold) {
        tv->cb = cb;
        return 1000;
    }
    cJSON *r = cJSON_CreateObject();
    cJSON_AddBoolToObject(r, "returnValue", !tv->wont_close);
    if (tv->wont_close) cJSON_AddStringToObject(r, "errorText", tv->wont_close);
    cb(r, ctx);
    cJSON_Delete(r);
    return 1000;
}

static LunaSubId tv_subscribe(const char *uri, const char *params, LunaSubMsgCb on_msg, LunaSubCancelCb on_cancel, void *ctx, void *hook)
{
    Tv *tv = hook;
    CHECK(!strcmp(uri, "luna://com.webos.service.systemUIManager/getForegroundAppInfo") && !strcmp(params, "{\"subscribe\":true}"), "%s %s", uri, params);
    if (tv->no_watch) return 0;
    tv->on_msg = on_msg;
    tv->on_cancel = on_cancel;
    tv->sub_ctx = ctx;
    tv->subscribed++;
    if (tv->cannot_say) {
        cJSON *r = cJSON_CreateObject();
        cJSON_AddFalseToObject(r, "returnValue");
        cJSON_AddStringToObject(r, "errorText", tv->cannot_say);
        on_msg(r, ctx);
        cJSON_Delete(r);
    }
    return (LunaSubId)tv->subscribed;
}

static void tv_cancel(uint64_t id, void *hook)
{
    Tv *tv = hook;
    if (id == 1000) tv->cb = NULL;
    else if (id && id == (uint64_t)tv->subscribed) tv->on_msg = NULL;
}

static int64_t tv_now(void *ctx) { return ((Tv *)ctx)->t; }
static void tv_log(const char *msg, void *ctx) { sb_printf(&((Tv *)ctx)->log, "%s\n", msg); }
static void tv_told(void *ctx) { ((Tv *)ctx)->told++; }
static const char *text(const StrBuf *sb) { return sb->data ? sb->data : ""; }

static void tv_start(Tv *tv, int64_t t)
{
    tv->loop = loop_new();
    tv->t = t;
    sb_init(&tv->closed);
    sb_init(&tv->log);
    LunaTestHooks hooks = { .call = tv_call, .subscribe = tv_subscribe, .cancel = tv_cancel, .hook_ctx = tv };
    luna_set_test_hooks(&hooks);
    ReloadGuardOpts opts = { .loop = tv->loop, .missing_fn = tv_told, .now_ms = tv_now, .log_fn = tv_log, .ctx = tv };
    tv->g = reload_guard_new(&opts);
    reload_guard_start(tv->g);
}

static void tv_end(Tv *tv)
{
    reload_guard_free(tv->g);
    CHECK(!tv->on_msg && !tv->cb, "nothing's left on the bus");
    luna_set_test_hooks(NULL);
    loop_free(tv->loop);
    sb_free(&tv->closed);
    sb_free(&tv->log);
}

/* LG says which system UIs are on screen (up to three), as it does each time that changes */
static void show(Tv *tv, const char *a, const char *b, const char *c)
{
    const char *const ids[] = { a, b, c };
    cJSON *m = cJSON_CreateObject();
    cJSON_AddTrueToObject(m, "returnValue");
    cJSON *list = cJSON_AddArrayToObject(m, "foregroundAppInfo");
    for (int i = 0; i < 3 && ids[i]; i++) {
        cJSON *app = cJSON_CreateObject();
        cJSON_AddStringToObject(app, "appId", ids[i]);
        cJSON_AddItemToArray(list, app);
    }
    CHECK(tv->on_msg != NULL, "someone's subscribed");
    if (tv->on_msg) tv->on_msg(m, tv->sub_ctx);
    cJSON_Delete(m);
}

#define CLOSED_QS "{\"appId\":\"" QS "\"}\n"
#define CLOSED_IP "{\"appId\":\"" IP "\"}\n"

/* One that comes on screen after a rebuild is closed, once a rebuild */
static void test_closed(void)
{
    Tv tv = { 0 };
    tv_start(&tv, 1000);
    show(&tv, NULL, NULL, NULL);
    reload_guard_rebuilt(tv.g, "Home+ changed the list");
    tv.t = 1412;
    show(&tv, QS, NULL, NULL);
    CHECK(!strcmp(text(&tv.closed), CLOSED_QS), "%s", text(&tv.closed));
    CHECK(!strcmp(text(&tv.log), "key filters rebuilt: LG's Quick Settings came on screen by itself 412 ms after Home+ changed the list; closing it\n"),
          "%s", text(&tv.log));
    show(&tv, NULL, NULL, NULL);
    tv.t = 3000;
    show(&tv, QS, NULL, NULL);
    CHECK(!strcmp(text(&tv.closed), CLOSED_QS), "once: the next is the owner's");
    show(&tv, NULL, NULL, NULL);
    show(&tv, IP, NULL, NULL);
    CHECK(!strcmp(text(&tv.closed), CLOSED_QS CLOSED_IP), "the Input picker has its own: %s", text(&tv.closed));
    reload_guard_rebuilt(tv.g, "the list changed");
    show(&tv, NULL, NULL, NULL);
    tv.t += 300;
    show(&tv, QS, NULL, NULL);
    CHECK(!strcmp(text(&tv.closed), CLOSED_QS CLOSED_IP CLOSED_QS), "a new rebuild, again: %s", text(&tv.closed));
    tv_end(&tv);
}

/* One asked for, one there already, Home+'s own and one long after a rebuild stay */
static void test_left_open(void)
{
    Tv tv = { 0 };
    tv_start(&tv, 5000);
    reload_guard_rebuilt(tv.g, "Home+ changed the list");
    show(&tv, IP, NULL, NULL); /* (the first answer: there before Home+ watched) */
    tv.t += 200;
    show(&tv, IP, OVERLAY, NULL);
    reload_guard_asked(tv.g, QS); /* (its key, through Home+) */
    reload_guard_asked(tv.g, "com.example.other");
    tv.t += 2500;
    show(&tv, IP, OVERLAY, QS);
    CHECK(!*text(&tv.closed), "%s", text(&tv.closed));

    reload_guard_rebuilt(tv.g, "the list changed");
    show(&tv, NULL, NULL, NULL);
    tv.t += RELOAD_GUARD_WATCH_MS;
    show(&tv, QS, IP, NULL);
    CHECK(!*text(&tv.closed) && !*text(&tv.log), "long after it: %s", text(&tv.closed));

    /* asked for too long ago */
    show(&tv, NULL, NULL, NULL);
    reload_guard_asked(tv.g, QS);
    reload_guard_rebuilt(tv.g, "the list changed");
    tv.t += RELOAD_GUARD_ASKED_MS;
    show(&tv, QS, NULL, NULL);
    CHECK(!strcmp(text(&tv.closed), CLOSED_QS), "by itself, then: %s", text(&tv.closed));
    tv_end(&tv);
}

/* What LG refuses is said in the log, whole: what's on screen (once), or closing a panel */
static void test_refused(void)
{
    char why[700], want[900];
    memset(why, 'x', sizeof why - 1);
    why[sizeof why - 1] = '\0';

    Tv tv = { .cannot_say = why };
    tv_start(&tv, 0);
    reload_guard_rebuilt(tv.g, "Home+ changed the list");
    snprintf(want, sizeof want, "LG's system UIs on screen: can't watch them: %s\n", why);
    CHECK(!strcmp(text(&tv.log), want), "%s", text(&tv.log));
    CHECK(!tv.on_msg && tv.subscribed == 1 && !*text(&tv.closed), "and isn't asked again just now");
    tv_end(&tv);

    tv = (Tv){ .no_watch = 1 };
    tv_start(&tv, 0);
    CHECK(!strcmp(text(&tv.log), "LG's system UIs on screen: watch failed\n"), "%s", text(&tv.log));
    tv_end(&tv);

    tv = (Tv){ .wont_close = why };
    tv_start(&tv, 1000);
    show(&tv, NULL, NULL, NULL);
    reload_guard_rebuilt(tv.g, "the list changed");
    show(&tv, QS, NULL, NULL);
    snprintf(want, sizeof want, "key filters rebuilt: LG's Quick Settings didn't close: %s\n", why);
    CHECK(strstr(text(&tv.log), want), "%s", text(&tv.log));
    tv.gone = 1;
    show(&tv, IP, NULL, NULL);
    CHECK(strstr(text(&tv.log), "key filters rebuilt: LG's Input picker didn't close: no answer\n"), "%s", text(&tv.log));
    tv_end(&tv);
}

/* webOS 4 has no system UI manager: luna doesn't know the service. One that isn't up yet, or without the method, is there. */
static void test_missing(void)
{
    static const char *const THERE[] = { "com.webos.service.systemUIManager is not running.",
                                         "Unknown method \"getForegroundAppInfo\" for category \"/\"" };
    for (size_t i = 0; i < sizeof THERE / sizeof *THERE; i++) {
        Tv tv = { .cannot_say = THERE[i] };
        tv_start(&tv, 0);
        CHECK(!reload_guard_missing(tv.g) && !tv.told, "there: %s", THERE[i]);
        tv_end(&tv);
    }

    Tv tv = { 0 };
    tv_start(&tv, 0);
    CHECK(!reload_guard_missing(tv.g), "not known yet");
    LunaSubMsgCb said = tv.on_msg;
    cJSON *no = cJSON_Parse("{\"returnValue\":false,\"errorCode\":-1,\"errorText\":\"Service does not exist: com.webos.service.systemUIManager.\"}");
    said(no, tv.sub_ctx);
    CHECK(reload_guard_missing(tv.g) && tv.told == 1, "missing, and said so (%d)", tv.told);
    CHECK(!tv.on_msg, "no longer subscribed");
    said(no, tv.sub_ctx); /* (asked again a minute later) */
    CHECK(reload_guard_missing(tv.g) && tv.told == 1, "said once (%d)", tv.told);
    cJSON_Delete(no);
    cJSON *yes = cJSON_Parse("{\"returnValue\":true,\"foregroundAppInfo\":[]}");
    said(yes, tv.sub_ctx);
    CHECK(!reload_guard_missing(tv.g) && tv.told == 2, "there after all, and said so (%d)", tv.told);
    cJSON_Delete(yes);
    tv_end(&tv);
}

/* The service ends while LG closes one */
static void test_freed_under_way(void)
{
    Tv tv = { .hold = 1 };
    tv_start(&tv, 1000);
    show(&tv, NULL, NULL, NULL);
    reload_guard_rebuilt(tv.g, "the list changed");
    show(&tv, QS, IP, NULL);
    CHECK(!strcmp(text(&tv.closed), CLOSED_QS CLOSED_IP) && tv.cb, "both are being closed: %s", text(&tv.closed));
    tv_end(&tv);
}

/* LG's service started again: Home+ subscribes again after 3 s, and what's there then was there before */
static void test_watched_again(void)
{
    Tv tv = { 0 };
    tv_start(&tv, 1000);
    show(&tv, NULL, NULL, NULL);
    reload_guard_rebuilt(tv.g, "the list changed");
    int64_t gone = monotonic_ms();
    tv.on_msg = NULL;
    tv.on_cancel(tv.sub_ctx);
    while (tv.subscribed < 2 && monotonic_ms() - gone < 8000) loop_step(tv.loop, 50);
    CHECK(tv.subscribed == 2 && monotonic_ms() - gone >= 2990, "again after %d ms", (int)(monotonic_ms() - gone));
    show(&tv, QS, NULL, NULL);
    CHECK(!*text(&tv.closed) && !*text(&tv.log), "there before: %s", text(&tv.closed));
    show(&tv, QS, IP, NULL);
    CHECK(!strcmp(text(&tv.closed), CLOSED_IP), "this one came by itself: %s", text(&tv.closed));
    tv_end(&tv);
}

int main(void)
{
    test_closed();
    test_left_open();
    test_refused();
    test_missing();
    test_freed_under_way();
    test_watched_again();
    if (failures) {
        printf("reload_guard_test: %d failure(s)\n", failures);
        return 1;
    }
    printf("reload_guard_test: ok\n");
    return 0;
}

/* Unit tests for service/src/inputs.c: the inputs' row waits for eim, but not for long, and follows it. */
#include "inputs.h"

#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "cJSON.h"
#include "loop.h"
#include "luna_bus.h"
#include "util.h"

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

#define CHECK_STR(got, want, ...)                                              \
    do {                                                                       \
        const char *got_ = (got), *want_ = (want);                             \
        CHECK(got_ && !strcmp(got_, want_), "got %s, want %s", got_ ? got_ : "NULL", want_); \
    } while (0)

#define EIM "luna://com.webos.service.eim/getAllInputStatus"
#define WAIT 40 /* ms, in place of 2 s */

/* ------------------------------------------------------------------ the TV */

/* eim keeps its answer until says(), unless it has one ready */
static struct {
    int calls, cancelled;
    const char *ready;
    int no_calls; /* the bus takes none */
    LunaCallId asked; /* the call under way, 0: none */
    LunaCallCb cb;
    void *ctx;

    int subs, no_subs;
    LunaSubId sub;
    LunaSubMsgCb on_msg;
    LunaSubCancelCb on_cancel;
    void *sub_ctx;
} eim;

static uint64_t last_id;

static LunaCallId fake_call(const char *uri, const char *params, int timeout_ms, LunaCallCb cb, void *ctx, void *hook_ctx)
{
    CHECK_STR(uri, EIM);
    CHECK_STR(params, "{}");
    eim.calls++;
    if (eim.no_calls) return 0;
    CHECK(!eim.asked, "one call at a time");
    if (eim.ready) {
        cJSON *r = cJSON_Parse(eim.ready);
        cb(r, ctx);
        cJSON_Delete(r);
        return ++last_id;
    }
    eim.cb = cb;
    eim.ctx = ctx;
    return eim.asked = ++last_id;
}

static LunaSubId fake_subscribe(const char *uri, const char *params, LunaSubMsgCb on_msg, LunaSubCancelCb on_cancel,
                                void *ctx, void *hook_ctx)
{
    CHECK_STR(uri, EIM);
    CHECK_STR(params, "{\"subscribe\":true}");
    eim.subs++;
    if (eim.no_subs) return 0;
    eim.on_msg = on_msg;
    eim.on_cancel = on_cancel;
    eim.sub_ctx = ctx;
    return eim.sub = ++last_id;
}

static void fake_cancel(uint64_t id, void *hook_ctx)
{
    if (!id) return;
    if (id == eim.asked) {
        eim.asked = 0;
        eim.cancelled++;
    }
    if (id == eim.sub) eim.sub = 0;
}

/* eim's answer to the call under way */
static void says(const char *json)
{
    CHECK(eim.asked, "eim was asked");
    if (!eim.asked) return;
    eim.asked = 0;
    cJSON *r = cJSON_Parse(json);
    eim.cb(r, eim.ctx);
    cJSON_Delete(r);
}

/* what it tells those who follow it */
static void tells(const char *json)
{
    cJSON *r = cJSON_Parse(json);
    CHECK(r && eim.sub, "followed: %s", json);
    if (eim.sub) eim.on_msg(r, eim.sub_ctx);
    cJSON_Delete(r);
}

#define ONE   "{\"returnValue\":true,\"devices\":[" HDMI1 "]}"
#define TWO   "{\"returnValue\":true,\"devices\":[" HDMI1 "," HDMI2 "]}"
#define HDMI1 "{\"id\":\"HDMI_1\",\"appId\":\"com.webos.app.hdmi1\",\"label\":\"HDMI 1\",\"hdmiPlugIn\":true}"
#define HDMI2 "{\"id\":\"HDMI_2\",\"appId\":\"com.webos.app.hdmi2\",\"label\":\"HDMI 2\",\"hdmiPlugIn\":true}"
#define NO    "{\"returnValue\":false,\"errorText\":\"no answer from " EIM "\"}"

/* ------------------------------------------------------------------ Home+ */

static Loop *loop;
static char heard[256]; /* the events the launcher is sent */

static void on_event(const char *event, void *ctx)
{
    size_t n = strlen(heard);
    snprintf(heard + n, sizeof heard - n, "%s%s", n ? " " : "", event);
}

static void row(int on)
{
    cJSON *cfg = cJSON_CreateObject(), *prefs = cJSON_AddObjectToObject(cfg, "prefs");
    cJSON_AddBoolToObject(prefs, "inputsRow", on);
    CHECK(config_write(cfg) == 0, "config.json written");
    cJSON_Delete(cfg);
}

static Inputs *start(int on)
{
    memset(&eim, 0, sizeof eim);
    heard[0] = '\0';
    row(on);
    return inputs_new(&(InputsOpts){ .loop = loop, .emit = on_event, .wait_ms = WAIT, .retry_ms = WAIT });
}

typedef struct {
    int times;
    char said[1024]; /* what eim said, or "none" */
} Asked;

static void on_asked(const cJSON *answer, void *ctx)
{
    Asked *a = ctx;
    char *s = answer ? cJSON_PrintUnformatted(answer) : NULL;
    a->times++;
    snprintf(a->said, sizeof a->said, "%s", s ? s : "none");
    free(s);
}

static void pass(int ms)
{
    for (int64_t end = monotonic_ms() + ms, now; (now = monotonic_ms()) < end;) loop_step(loop, (int)(end - now));
}

static int64_t now_ms = 1000000;
static int64_t fake_now(void) { return now_ms; }

/* ------------------------------------------------------------------ */

static void test_asked(void)
{
    puts("inputs: asked along with the apps, once for all who wait, and only for the row");
    Inputs *in = start(0);
    Asked a = { 0 }, b = { 0 };
    inputs_ask(in, on_asked, &a);
    CHECK(a.times == 1 && !strcmp(a.said, "none") && !eim.calls, "the row off: told at once, eim not asked");
    inputs_ask(NULL, on_asked, &b);
    CHECK(b.times == 1 && !strcmp(b.said, "none"), "no inputs to ask for");
    inputs_free(in);

    in = start(1);
    a = b = (Asked){ 0 };
    inputs_ask(in, on_asked, &a);
    inputs_ask(in, on_asked, &b);
    CHECK(eim.calls == 1 && !a.times && !b.times, "one call for the two of them (%d)", eim.calls);
    says(ONE);
    CHECK_STR(a.said, ONE);
    CHECK_STR(b.said, ONE);
    pass(WAIT * 2);
    CHECK(a.times == 1 && b.times == 1, "each told once (%d, %d)", a.times, b.times);
    CHECK_STR(heard, "");
    inputs_ask(in, on_asked, &a);
    CHECK(eim.calls == 2, "an answer in time isn't kept: things change");
    says(NO);
    CHECK_STR(a.said, NO); /* (Live TV isn't eim's to list) */
    inputs_free(in);

    in = start(1);
    a = b = (Asked){ 0 };
    eim.ready = TWO;
    inputs_ask(in, on_asked, &a);
    CHECK_STR(a.said, TWO);
    eim.ready = NULL;
    inputs_ask(in, on_asked, &b);
    CHECK(eim.calls == 2 && !b.times, "the one after waits for its own");
    says(ONE);
    CHECK_STR(b.said, ONE);
    eim.no_calls = 1;
    inputs_ask(in, on_asked, &a);
    CHECK(a.times == 2 && !strcmp(a.said, "none"), "a bus that takes no call: none (%s)", a.said);
    inputs_free(in);
}

static void test_late(void)
{
    puts("inputs: an answer that comes late is kept for the next who asks, and said once");
    Inputs *in = start(1);
    Asked a = { 0 }, b = { 0 }, c = { 0 };
    inputs_ask(in, on_asked, &a);
    inputs_ask(in, on_asked, &b);
    pass(WAIT * 2);
    CHECK(a.times == 1 && b.times == 1 && !strcmp(a.said, "none") && !strcmp(b.said, "none"), "the apps don't wait longer");
    CHECK_STR(heard, "");
    inputs_ask(in, on_asked, &c);
    CHECK(eim.calls == 1 && !c.times, "a third waits for the same call");
    says(TWO);
    CHECK_STR(heard, "apps"); /* (once, though two went without) */
    CHECK_STR(c.said, TWO);
    CHECK(a.times == 1 && b.times == 1, "the two aren't told again");
    inputs_ask(in, on_asked, &a);
    CHECK_STR(a.said, TWO);
    CHECK(a.times == 2 && eim.calls == 1, "the next has it at once, and eim isn't asked: it could be slow again, and so on");
    inputs_ask(in, on_asked, &b);
    CHECK(eim.calls == 2 && b.times == 1, "it's good for one");
    says(ONE);
    CHECK_STR(heard, "apps");
    inputs_free(in);

    in = start(1);
    a = b = (Asked){ 0 };
    inputs_ask(in, on_asked, &a);
    pass(WAIT * 2);
    says(NO);
    CHECK_STR(heard, ""); /* the bus's own words once eim never answered: the launcher would ask on and on */
    inputs_ask(in, on_asked, &b);
    CHECK(eim.calls == 2 && !b.times, "nor is that kept");
    inputs_free(in);

    util_set_clock_fn(fake_now);
    in = start(1);
    a = b = (Asked){ 0 };
    inputs_ask(in, on_asked, &a);
    pass(WAIT * 2);
    says(ONE);
    now_ms += 10000;
    inputs_ask(in, on_asked, &b);
    CHECK(eim.calls == 2 && !b.times, "kept for 10 s, no longer");
    says(TWO);
    CHECK_STR(b.said, TWO);
    inputs_free(in);
    util_set_clock_fn(NULL);
}

#define BEHIND(more) \
    "{\"devices\":[{\"id\":\"HDMI_2\",\"appId\":\"com.webos.app.hdmi2\",\"label\":\"SR6010\",\"hdmiPlugIn\":true,\"subList\":[" \
    "{\"id\":\"SIMPLINK\",\"uniqueId\":11,\"depth\":2,\"osdName\":\"Z9X 8K\"" more "}]}]}"

static void test_followed(void)
{
    puts("inputs: a device turned on or off, or named otherwise, has the launcher ask again");
    Inputs *in = start(1);
    inputs_start(in);
    CHECK(eim.subs == 1 && !eim.calls, "followed, not asked");
    tells(ONE);
    CHECK_STR(heard, ""); /* how things are */
    tells(ONE);
    CHECK_STR(heard, "");
    tells("{\"returnValue\":true}");
    CHECK_STR(heard, "");
    tells("{\"devices\":[" HDMI1 ",{\"id\":\"HDMI_2\",\"appId\":\"com.webos.app.hdmi2\",\"label\":\"HDMI 2\",\"hdmiPlugIn\":false}]}");
    CHECK_STR(heard, ""); /* nothing's plugged into it */
    tells(TWO);
    CHECK_STR(heard, "apps");
    tells("{\"devices\":[" HDMI1 ",{\"appId\":\"com.webos.app.hdmi2\",\"label\":\"HDMI 2\",\"spdProductDescription\":\"PS5\",\"hdmiPlugIn\":true}]}");
    CHECK_STR(heard, "apps apps"); /* CEC names it */
    tells(ONE);
    CHECK_STR(heard, "apps apps apps");
    inputs_free(in);
    CHECK(!eim.sub, "no longer followed");

    in = start(1);
    inputs_start(in);
    tells(BEHIND(",\"cecPower\":\"Off\""));
    tells(BEHIND(",\"cecPower\":\"On\""));
    CHECK_STR(heard, "apps"); /* a player behind an AV receiver: nothing changes in the receiver's port */
    inputs_free(in);

    in = start(0);
    inputs_start(in);
    tells(ONE);
    tells(TWO);
    CHECK_STR(heard, ""); /* the row off */
    row(1);
    tells(TWO);
    CHECK_STR(heard, "");
    tells(ONE);
    CHECK_STR(heard, "apps");
    inputs_free(in);
}

static void test_changed_meanwhile(void)
{
    puts("inputs: what eim was asked before a change isn't its word after it");
    Inputs *in = start(1);
    Asked a = { 0 }, b = { 0 }, c = { 0 };
    inputs_start(in);
    tells(ONE);
    inputs_ask(in, on_asked, &a);
    tells(TWO);
    CHECK(eim.cancelled == 1 && eim.calls == 2 && !a.times, "asked anew, for the one who waits (%d, %d)", eim.cancelled, eim.calls);
    CHECK_STR(heard, "apps");
    inputs_ask(in, on_asked, &b);
    CHECK(eim.calls == 2, "the launcher's next request waits for the same");
    says(TWO);
    CHECK_STR(a.said, TWO);
    CHECK_STR(b.said, TWO);
    CHECK_STR(heard, "apps");

    /* one that went without: the change is said, and no late answer after it */
    inputs_ask(in, on_asked, &a);
    pass(WAIT * 2);
    tells(ONE);
    CHECK(eim.cancelled == 2 && eim.calls == 3 && !eim.asked, "no one waits: not asked (%d, %d)", eim.cancelled, eim.calls);
    CHECK_STR(heard, "apps apps");
    inputs_ask(in, on_asked, &c);
    says(ONE);
    CHECK_STR(c.said, ONE);
    CHECK_STR(heard, "apps apps"); /* (it wasn't late) */

    /* nor is an answer kept from before it */
    inputs_ask(in, on_asked, &a);
    pass(WAIT * 2);
    says(ONE);
    CHECK_STR(heard, "apps apps apps");
    tells(TWO);
    int calls = eim.calls, times = b.times;
    inputs_ask(in, on_asked, &b);
    CHECK(eim.calls == calls + 1 && b.times == times, "asked anew");
    inputs_free(in);
    CHECK(b.times == times + 1 && !strcmp(b.said, "none"), "whoever waits as it ends is told: %s", b.said);
    CHECK(!eim.asked && !eim.sub, "and nothing's left under way");
    pass(WAIT * 2);
    CHECK(b.times == times + 1, "once");
}

static void test_followed_again(void)
{
    puts("inputs: followed again once eim has ended it, or couldn't be");
    Inputs *in = start(1);
    inputs_start(in);
    tells(ONE);
    eim.sub = 0;
    eim.on_cancel(eim.sub_ctx);
    CHECK(eim.subs == 1, "not at once");
    pass(WAIT * 2);
    CHECK(eim.subs == 2, "again (%d)", eim.subs);
    tells(TWO);
    CHECK_STR(heard, "apps"); /* (what changed meanwhile too) */
    inputs_free(in);

    in = start(1);
    eim.no_subs = 1;
    inputs_start(in);
    eim.no_subs = 0;
    pass(WAIT * 2);
    CHECK(eim.subs == 2 && eim.sub, "again (%d)", eim.subs);
    eim.sub = 0;
    eim.on_cancel(eim.sub_ctx);
    inputs_free(in);
    pass(WAIT * 2);
    CHECK(eim.subs == 2, "not once it's gone (%d)", eim.subs);
}

int main(void)
{
    signal(SIGPIPE, SIG_IGN);
    char dir[] = "/tmp/homeplus-inputs-XXXXXX";
    if (!mkdtemp(dir)) return 1;
    setenv("HOMEPLUS_CONFIG_DIR", dir, 1);
    config_reset_cache();
    loop = loop_new();
    luna_set_test_hooks(&(LunaTestHooks){ .call = fake_call, .subscribe = fake_subscribe, .cancel = fake_cancel });

    test_asked();
    test_late();
    test_followed();
    test_changed_meanwhile();
    test_followed_again();

    luna_set_test_hooks(NULL);
    loop_free(loop);
    rm_rf(dir);
    printf(failures ? "inputs_test: %d failed\n" : "inputs_test: all passed\n", failures);
    return failures ? 1 : 0;
}

/* Tests of service/src/keyfilter.c: the filter it writes, to the byte (../../test/keyfilter.test.js presses keys in one),
 * and the compositor's list it keeps it in, against a stand-in configd. */
#include "js.h"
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

#define APP_ID "com.github.pbalazaar.homeplus"
#define LG_HOME "com.webos.app.home"
#define API "http://127.0.0.1:47823/api/key"

/* The C3's list (webOS 23, configd's base layer), as getConfigs gave it on 2026-10-29 */
static cJSON *lg_list(void)
{
    static const char *const C3[][2] = {
        { "preProcess", "handleKeyBlockByApp" }, { "systemUi", "handleScreenSaver" }, { "appLaunch", "handleHotelmode" },
        { "appLaunch", "handleAccessibility" }, { "appLaunch", "handleAvReset" }, { "appLaunch", "handleFreeSyncInfo" },
        { "appLaunch", "handleFactoryReset" }, { "appLaunch", "handlePanelUTTUsbDownload" }, { "appLaunch", "handleExternalVendorOverlays" },
        { "appLaunch", "handleLowSpeedDataBroadcast" }, { "systemUi", "handleGamepadKeys" }, { "systemUi", "handleSystemKeys" },
        { "appLaunch", "handleHotkeys" }, { "appLaunch", "handleCPHotkeys" }, { "appLaunch", "handleFactoryKeys" },
        { "appLaunch", "handleTvhotkeyAppLaunch" }, { "appLaunch", "handleLocalKeys" }, { "systemUi", "handleMagicNumber" },
    };
    cJSON *list = cJSON_CreateArray();
    for (size_t i = 0; i < sizeof C3 / sizeof *C3; i++) {
        cJSON *f = cJSON_CreateObject();
        char file[80];
        snprintf(file, sizeof file, "/usr/lib/qt5/qml/KeyFilters/%s.js", C3[i][0]);
        cJSON_AddStringToObject(f, "handler", C3[i][1]);
        cJSON_AddStringToObject(f, "file", file);
        cJSON_AddItemToArray(list, f);
    }
    return list;
}

static const char *handler_at(const cJSON *list, int i) { return js_str(cJSON_GetArrayItem(list, i), "handler"); }

static int same_json(const cJSON *a, const cJSON *b)
{
    char *x = a ? cJSON_PrintUnformatted(a) : NULL, *y = b ? cJSON_PrintUnformatted(b) : NULL;
    int same = x && y && !strcmp(x, y);
    free(x);
    free(y);
    return same;
}

/* ------------------------------------------------------------------ A stand-in configd */

/* As webOS OSE's: a volatile value goes over the layers' own, a null takes it away, and each change goes to who
 * subscribed. A reconfigure (its layers read again) drops volatile values. */
typedef struct {
    cJSON *base, *held;   /* the layers' list, and the volatile value (NULL: none) */
    const char *refuse;   /* it takes no change, and says why */
    int gone;             /* it can't even be asked, */
    int no_watch;         /* or subscribed to */
    int hold;             /* its answers wait for answer() */
    int sets;
    cJSON *asked;         /* the last setConfigs' parameters */
    LunaCallCb cb;        /* a call that waits */
    void *cb_ctx;
    LunaSubMsgCb on_msg;  /* who's subscribed (NULL: nobody) */
    LunaSubCancelCb on_cancel;
    void *sub_ctx;
    int subscribed;       /* so often */
    char dir[64], token[16];
    StrBuf rebuilds, log; /* a line each, a rebuild's with the changes asked of configd by then */
    Loop *loop;
    KeyFilter *kf;
} Configd;

static const cJSON *list_now(const Configd *c) { return c->held ? c->held : c->base; }

static void say_json(Configd *c, const char *json)
{
    cJSON *m = cJSON_Parse(json);
    CHECK(m && c->on_msg, "said to nobody: %s", json);
    if (c->on_msg) c->on_msg(m, c->sub_ctx);
    cJSON_Delete(m);
}

static void say(Configd *c)
{
    if (!c->on_msg) return;
    cJSON *m = cJSON_CreateObject();
    cJSON_AddTrueToObject(m, "returnValue");
    cJSON_AddTrueToObject(m, "subscribed");
    cJSON_AddItemToObject(cJSON_AddObjectToObject(m, "configs"), KEYFILTER_CONFIG, cJSON_Duplicate(list_now(c), 1));
    c->on_msg(m, c->sub_ctx);
    cJSON_Delete(m);
}

static void reconfigure(Configd *c)
{
    cJSON_Delete(c->held);
    c->held = NULL;
    say(c);
}

/* configd answers the call that waits, then says the list to who subscribed */
static void answer(Configd *c)
{
    LunaCallCb cb = c->cb;
    c->cb = NULL;
    CHECK(cb != NULL, "a call that waits");
    if (!cb) return;
    cJSON *r = cJSON_CreateObject();
    cJSON_AddBoolToObject(r, "returnValue", !c->refuse);
    if (c->refuse) {
        cJSON_AddStringToObject(r, "errorText", c->refuse);
    } else {
        const cJSON *list = js_get(js_get(c->asked, "configs"), KEYFILTER_CONFIG);
        cJSON_Delete(c->held);
        c->held = cJSON_IsArray(list) ? cJSON_Duplicate(list, 1) : NULL;
    }
    cb(r, c->cb_ctx);
    cJSON_Delete(r);
    if (!c->refuse) say(c);
}

static LunaCallId cd_call(const char *uri, const char *params, int timeout_ms, LunaCallCb cb, void *ctx, void *hook)
{
    Configd *c = hook;
    CHECK(!strcmp(uri, "luna://com.webos.service.config/setConfigs"), "%s", uri);
    CHECK(!c->cb, "one change at a time");
    if (c->gone) return 0;
    c->sets++;
    cJSON_Delete(c->asked);
    c->asked = cJSON_Parse(params);
    c->cb = cb;
    c->cb_ctx = ctx;
    if (!c->hold) answer(c);
    return 1000;
}

static LunaSubId cd_subscribe(const char *uri, const char *params, LunaSubMsgCb on_msg, LunaSubCancelCb on_cancel, void *ctx, void *hook)
{
    Configd *c = hook;
    CHECK(!strcmp(uri, "luna://com.webos.service.config/getConfigs"), "%s", uri);
    CHECK(!strcmp(params, "{\"configNames\":[\"com.webos.surfacemanager.keyFilters\"],\"subscribe\":true}"), "%s", params);
    if (c->no_watch) return 0;
    c->on_msg = on_msg;
    c->on_cancel = on_cancel;
    c->sub_ctx = ctx;
    return (LunaSubId)++c->subscribed;
}

static void cd_cancel(uint64_t id, void *hook)
{
    Configd *c = hook;
    if (id == 1000) c->cb = NULL;
    else if (id && id == (uint64_t)c->subscribed) c->on_msg = NULL;
}

static const char *cd_dir(void *ctx) { return ((Configd *)ctx)->dir; }
static const char *cd_token(void *ctx) { return ((Configd *)ctx)->token; }
static const char *cd_lg_home(void *ctx) { return LG_HOME; }

static void cd_rebuilt(const char *what, void *ctx)
{
    Configd *c = ctx;
    sb_printf(&c->rebuilds, "%s %d\n", what, c->sets);
}

static void cd_log(const char *msg, void *ctx)
{
    sb_printf(&((Configd *)ctx)->log, "%s\n", msg);
}

static const char *text(const StrBuf *sb) { return sb->data ? sb->data : ""; }

/* The service starts (again: configd keeps what the one before put there) */
static void start(Configd *c, const char *token)
{
    keyfilter_free(c->kf);
    CHECK(!c->on_msg && !c->cb, "nothing's left of the service before");
    snprintf(c->token, sizeof c->token, "%s", token);
    sb_free(&c->rebuilds);
    sb_free(&c->log);
    KeyFilterOpts opts = { .loop = c->loop, .dir_fn = cd_dir, .token_fn = cd_token, .api = API, .app_id = APP_ID, .lg_home_fn = cd_lg_home,
                           .rebuilt_fn = cd_rebuilt, .log_fn = cd_log, .ctx = c };
    c->kf = keyfilter_new(&opts);
    keyfilter_start(c->kf);
}

static Configd *tv(cJSON *list)
{
    Configd *c = calloc(1, sizeof *c);
    c->loop = loop_new();
    c->base = list;
    sb_init(&c->rebuilds);
    sb_init(&c->log);
    snprintf(c->dir, sizeof c->dir, "/tmp/homeplus-keyfilter-test-XXXXXX");
    CHECK(mkdtemp(c->dir) != NULL, "a folder");
    LunaTestHooks hooks = { .call = cd_call, .subscribe = cd_subscribe, .cancel = cd_cancel, .hook_ctx = c };
    luna_set_test_hooks(&hooks);
    start(c, "t1");
    return c;
}

static void tv_free(Configd *c)
{
    keyfilter_free(c->kf);
    CHECK(!c->on_msg && !c->cb, "nothing's left on the bus");
    luna_set_test_hooks(NULL);
    rm_rf(c->dir);
    loop_free(c->loop);
    cJSON_Delete(c->base);
    cJSON_Delete(c->held);
    cJSON_Delete(c->asked);
    sb_free(&c->rebuilds);
    sb_free(&c->log);
    free(c);
}

/* Home+'s filters in its folder: how many, and the name of one */
static int files(const Configd *c, char name[64])
{
    DIR *d = opendir(c->dir);
    struct dirent *e;
    int n = 0;
    snprintf(name, 64, "%s", "");
    while (d && (e = readdir(d)) != NULL) {
        if (strncmp(e->d_name, "keyfilter-", 10) != 0) continue;
        snprintf(name, 64, "%.60s", e->d_name);
        n++;
    }
    if (d) closedir(d);
    return n;
}

typedef struct {
    int called, ok, nth; /* nth: which of them all was called back */
    char *err;
} Res;

static int nth;

static void on_change(int ok, const char *err, void *ctx)
{
    Res *r = ctx;
    r->called++;
    r->ok = ok;
    r->nth = ++nth;
    free(r->err);
    r->err = strdup(err ? err : "");
}

/* A change that's over by the time this returns: "" when it went well, else why it didn't (good until the next) */
static const char *set(Configd *c, int home, int settings, int input)
{
    static char err[1024];
    Res r = { 0 };
    keyfilter_set(c->kf, home, settings, input, on_change, &r);
    CHECK(r.called == 1, "called back %d times", r.called);
    snprintf(err, sizeof err, "%s", r.ok ? "" : r.err ? r.err : "never called back");
    free(r.err);
    return err;
}

/* ------------------------------------------------------------------ The list, and the filter */

static void test_list(void)
{
    cJSON *lg = lg_list();
    cJSON *ours = keyfilter_with_filter(lg, "/var/lib/homeplus/keyfilter-a.js");
    CHECK(cJSON_GetArraySize(ours) == 19 && !strcmp(handler_at(ours, 10), "handleGamepadKeys") &&
          !strcmp(handler_at(ours, 11), KEYFILTER_HANDLER) && !strcmp(handler_at(ours, 12), "handleSystemKeys"), "before LG's Home key's");
    cJSON *again = keyfilter_with_filter(ours, "/var/lib/homeplus/keyfilter-b.js");
    CHECK(cJSON_GetArraySize(again) == 19 && !strcmp(handler_at(again, 11), KEYFILTER_HANDLER) &&
          !strcmp(js_str(cJSON_GetArrayItem(again, 11), "file"), "/var/lib/homeplus/keyfilter-b.js"), "in place of an older one");
    cJSON *out = keyfilter_with_filter(again, NULL);
    CHECK(same_json(out, lg), "and out again: LG's own, in its order");
    cJSON_Delete(ours);
    cJSON_Delete(again);
    cJSON_Delete(out);

    cJSON_DeleteItemFromArray(lg, 11);
    CHECK(keyfilter_with_filter(lg, "/x.js") == NULL, "a list Home+ doesn't know");
    CHECK(keyfilter_with_filter(NULL, "/x.js") == NULL, "no list");
    cJSON_Delete(lg);
    cJSON *odd = cJSON_Parse("[null, \"x\", {\"handler\": 5}, {\"handler\": \"handleSystemKeys\"}]");
    ours = keyfilter_with_filter(odd, "/x.js");
    CHECK(cJSON_GetArraySize(ours) == 5 && !strcmp(handler_at(ours, 3), KEYFILTER_HANDLER), "what isn't a filter stays");
    cJSON_Delete(ours);
    cJSON_Delete(odd);
}

/* The filters 0.31.1 wrote, to the byte. Their names are made from what's in them, so an update from it finds its own in
 * the list, and leaves the list alone. */
static void test_source(void)
{
    static const char *const SHA1[8] = {
        "1a59cd1e32c90755464d22aab8b60a83066cbb16", "4a258ded672d796ae0b23bb2a2cf2c238a8273ad", "969f592bbd6c7a07a424d9799b246f6ddc27ac12",
        "36f88a2c684655cc1332dcac0426a2ef9ed483a1", "8025d410c84b88c0571d3b1d0e5d9c5bc07dd81a", "df52f4b1cf6f29c37b3c5b0bcaa4dd2cd515d956",
        "c4c49f0811b3210d913ba65e4b4596d1fc683b67", "d58804d19b64c2efef19858325bc0e315915ddd7",
    };
    char sha[41];
    for (int i = 0; i < 8; i++) {
        char *js = keyfilter_source(i & 4, i & 2, i & 1, API, "t1", APP_ID, LG_HOME);
        sha1_hex(js, strlen(js), sha);
        CHECK(!strcmp(sha, SHA1[i]), "keys %d: %s\n%s", i, sha, js);
        free(js);
    }
    char *js = keyfilter_source(1, 0, 1, "http://x/\"\\\n\x01é", "\"</t>\x7f", "a\"b\\c", "d/e");
    sha1_hex(js, strlen(js), sha);
    CHECK(!strcmp(sha, "670690c1497a0d2a925594df6c7c0acb682714c3"), "quoted: %s\n%s", sha, js);
    free(js);
}

/* webOS 4.0's home is no app: its filter has the compositor open it, and is any other TV's but for that */
static void test_source_without_lg_home(void)
{
    static const char APP[] = "lunaCall.send(\"com.webos.applicationManager\", \"/launch\", \"{\\\"id\\\":\\\"" LG_HOME "\\\"}\");\n";
    static const char OWN[] = "{ global.prepareToGoHome(); global.goHome(); }\n";
    char *app = keyfilter_source(1, 0, 0, API, "t1", APP_ID, LG_HOME), *own = keyfilter_source(1, 0, 0, API, "t1", APP_ID, NULL);
    const char *at = strstr(app, APP);
    CHECK(at != NULL, "LG Home, the app:\n%s", app);
    size_t to = at ? (size_t)(at - app) : 0;
    CHECK(at && !strncmp(own, app, to) && !strncmp(own + to, OWN, strlen(OWN)) && !strcmp(own + to + strlen(OWN), at + strlen(APP)), "%s", own);
    free(app);
    free(own);
}

/* ------------------------------------------------------------------ In configd's list */

static void test_in_and_out(void)
{
    Configd *c = tv(lg_list());
    char name[64], other[64], path[160];
    struct stat st;

    /* nothing until configd says what the list is */
    CHECK(!*set(c, 0, 1, 0), "asked before it has");
    CHECK(!keyfilter_available(c->kf) && !c->sets && !files(c, name), "nothing yet");
    say(c);
    CHECK(keyfilter_available(c->kf) && c->sets == 1, "then Home+'s goes in: %d", c->sets);
    CHECK(cJSON_IsTrue(js_get(c->asked, "volatile")), "in configd's memory only: a reboot clears it");
    CHECK(files(c, name) == 1 && !strcmp(name, "keyfilter-969f592bbd6c.js"), "its file: %s", name);
    snprintf(path, sizeof path, "%s/%s", c->dir, name);
    cJSON *want = lg_list(), *entry = cJSON_CreateObject();
    cJSON_AddStringToObject(entry, "file", path);
    cJSON_AddStringToObject(entry, "handler", KEYFILTER_HANDLER);
    cJSON_InsertItemInArray(want, 11, entry);
    CHECK(same_json(list_now(c), want), "before LG's Home key's, and nothing else changed");
    cJSON_Delete(want);
    CHECK(stat(path, &st) == 0 && (st.st_mode & 0777) == 0600, "the token's in it: root's alone");
    char *js = keyfilter_source(0, 1, 0, API, "t1", APP_ID, LG_HOME), *have = read_file_all(path, 0, NULL);
    CHECK(have && !strcmp(have, js), "the filter for these keys");
    free(js);
    free(have);
    CHECK(keyfilter_takes(c->kf, "settings") && !keyfilter_takes(c->kf, "home") && !keyfilter_takes(c->kf, "input") &&
          !keyfilter_takes(c->kf, "up") && !keyfilter_takes(c->kf, NULL), "it takes Settings");

    /* the same keys change nothing; others are a new file in place of the old */
    CHECK(!*set(c, 0, 1, 0) && c->sets == 1, "the same");
    CHECK(!*set(c, 1, 1, 1) && c->sets == 2, "others");
    CHECK(files(c, other) == 1 && strcmp(name, other) != 0 && cJSON_GetArraySize(list_now(c)) == 19, "the old file is gone: %s", other);
    CHECK(keyfilter_takes(c->kf, "home") && keyfilter_takes(c->kf, "settings") && keyfilter_takes(c->kf, "input"), "it takes all three");

    /* put back when configd reads its layers again */
    cJSON *placed = cJSON_Duplicate(list_now(c), 1);
    reconfigure(c);
    CHECK(c->sets == 3 && same_json(list_now(c), placed), "put back");
    cJSON_Delete(placed);

    /* each change is a rebuild: Home+'s said before it's made, another's as configd says it, and not the list as it was */
    CHECK(!strcmp(text(&c->rebuilds), "Home+ changed the list 0\nHome+ changed the list 1\nthe list changed 2\nHome+ changed the list 2\n"),
          "%s", text(&c->rebuilds));

    /* no keys, and Remove Home+: out of the list, LG's own back, its files gone */
    CHECK(!*set(c, 0, 0, 0) && c->sets == 4 && cJSON_IsNull(js_get(js_get(c->asked, "configs"), KEYFILTER_CONFIG)), "the volatile value taken away");
    CHECK(same_json(list_now(c), c->base) && !files(c, name) && !keyfilter_takes(c->kf, "home"), "LG's list");
    CHECK(!*set(c, 0, 1, 0) && files(c, name) == 1, "in again");
    snprintf(path, sizeof path, "%s/keyfilter-.js", c->dir); /* (any of that name are its) */
    write_file_atomic(path, "", 0, 0600);
    snprintf(path, sizeof path, "%s/keyfilter-notes.txt", c->dir);
    write_file_atomic(path, "", 0, 0600);
    Res r = { 0 };
    keyfilter_remove(c->kf, on_change, &r);
    CHECK(r.called == 1 && r.ok && same_json(list_now(c), c->base), "removed: %s", r.err);
    CHECK(files(c, name) == 1 && !strcmp(name, "keyfilter-notes.txt"), "its files are gone, and only they");
    free(r.err);
    CHECK(!strcmp(text(&c->log), "key filter: settings\nkey filter: home, settings, input\nkey filter: home, settings, input\n"
                                 "key filter: off\nkey filter: settings\nkey filter: off\n"), "%s", text(&c->log));
    tv_free(c);
}

/* A restart leaves the list alone, a new token puts a new filter in place of the last one's */
static void test_started_again(void)
{
    Configd *c = tv(lg_list());
    char name[64], other[64];
    say(c);
    CHECK(!*set(c, 0, 1, 0) && c->sets == 1 && files(c, name) == 1, "in the list");
    start(c, "t1");
    say(c);
    CHECK(!*set(c, 0, 1, 0) && c->sets == 1 && !*text(&c->rebuilds) && !*text(&c->log), "no change: the compositor doesn't rebuild its filters");
    CHECK(keyfilter_takes(c->kf, "settings") && files(c, other) == 1 && !strcmp(name, other), "it still takes the key");
    start(c, "t2");
    say(c);
    CHECK(!*set(c, 0, 1, 0) && c->sets == 2 && files(c, name) == 1 && !strcmp(name, "keyfilter-9f3ee7a5d349.js"), "its own now: %s", name);
    CHECK(cJSON_GetArraySize(list_now(c)) == 19 && strstr(js_str(cJSON_GetArrayItem(list_now(c), 11), "file"), name), "in the last one's place");
    tv_free(c);
}

static void test_not_taken(void)
{
    /* a list without LG's Home key's */
    cJSON *unknown = lg_list();
    cJSON_DeleteItemFromArray(unknown, 11);
    Configd *c = tv(unknown);
    char name[64];
    say(c);
    CHECK(!*set(c, 1, 1, 0) && !keyfilter_available(c->kf) && !c->sets && !files(c, name), "left as it is");
    tv_free(c);

    /* configd refuses: it says why, whole */
    char why[700];
    memset(why, 'x', sizeof why - 1);
    why[sizeof why - 1] = '\0';
    memcpy(why, "Denied method call", 18);
    c = tv(lg_list());
    c->refuse = why;
    say(c);
    CHECK(!strcmp(set(c, 0, 1, 0), why), "why not");
    CHECK(!keyfilter_takes(c->kf, "settings") && same_json(list_now(c), c->base), "it takes nothing");
    CHECK(!strncmp(text(&c->log), "key filter: configd refused it: Denied method call", 50) && strstr(text(&c->log), why), "said in the log");
    CHECK(!strcmp(text(&c->rebuilds), "Home+ changed the list 0\n"), "said as it was asked: configd may take it");
    c->refuse = NULL;
    CHECK(!*set(c, 0, 1, 0) && keyfilter_takes(c->kf, "settings"), "and once it's taken");
    tv_free(c);

    /* configd can't be asked */
    c = tv(lg_list());
    c->gone = 1;
    say(c);
    CHECK(!strcmp(set(c, 0, 1, 0), "no answer") && !strcmp(text(&c->log), "key filter: configd refused it: no answer\n"), "%s", text(&c->log));
    tv_free(c);

    /* its file can't be written: nothing's asked of configd */
    c = tv(lg_list());
    say(c);
    snprintf(c->dir + strlen(c->dir), sizeof c->dir - strlen(c->dir), "/none");
    char want[200];
    snprintf(want, sizeof want, "could not write %s/keyfilter-969f592bbd6c.js: No such file or directory", c->dir);
    const char *err = set(c, 0, 1, 0);
    CHECK(!strcmp(err, want) && !c->sets && !*text(&c->rebuilds) && strstr(text(&c->log), want), "%s", err);
    c->dir[strlen(c->dir) - 5] = '\0';
    tv_free(c);
}

/* One change at a time, in turn, each with what's wanted by then */
static void test_in_turn(void)
{
    Configd *c = tv(lg_list());
    Res r[4] = { { 0 } };
    char name[64];
    say(c);
    c->hold = 1;
    nth = 0;
    keyfilter_set(c->kf, 0, 1, 0, on_change, &r[0]);
    keyfilter_set(c->kf, 1, 1, 0, on_change, &r[1]);
    keyfilter_set(c->kf, 0, 0, 1, on_change, &r[2]);
    CHECK(c->sets == 1 && !r[0].called && !keyfilter_takes(c->kf, "settings"), "the first is asked");

    /* the list changes meanwhile: another's filter is in it */
    cJSON *theirs = cJSON_CreateObject();
    cJSON_AddStringToObject(theirs, "file", "/theirs.js");
    cJSON_AddStringToObject(theirs, "handler", "handleTheirs");
    cJSON_InsertItemInArray(c->base, 0, theirs);
    say(c);
    CHECK(c->sets == 1 && !r[0].called, "still the first");

    LunaCallCb cb = c->cb;
    c->cb = NULL;
    cJSON *ok = cJSON_Parse("{\"returnValue\":true}");
    cb(ok, c->cb_ctx); /* (its answer, before configd says the list) */
    cJSON_Delete(ok);
    CHECK(r[0].called == 1 && r[0].ok && r[0].nth == 1 && !r[1].called, "the first is done");
    CHECK(c->sets == 2 && cJSON_GetArraySize(js_get(js_get(c->asked, "configs"), KEYFILTER_CONFIG)) == 20, "the next is made from the list as it is now");
    CHECK(files(c, name) == 2, "its file is there beside the one in use");
    answer(c);
    CHECK(r[1].called == 1 && r[1].ok && r[1].nth == 2, "the second is done");
    CHECK(r[2].called == 1 && r[2].ok && r[2].nth == 3 && c->sets == 2, "and with it the third: Input alone was wanted by then");
    CHECK(keyfilter_takes(c->kf, "input") && !keyfilter_takes(c->kf, "home") && files(c, name) == 1, "one filter");
    CHECK(!c->cb && cJSON_GetArraySize(list_now(c)) == 20, "nothing more is asked");

    /* a refusal is that change's own */
    c->refuse = "not now";
    r[0].called = r[3].called = 0;
    keyfilter_set(c->kf, 0, 1, 0, on_change, &r[0]);
    keyfilter_remove(c->kf, on_change, &r[3]);
    answer(c);
    c->refuse = NULL;
    CHECK(r[0].called == 1 && !r[0].ok && !strcmp(r[0].err, "not now") && !r[3].called, "refused: %s", r[0].err);
    answer(c);
    CHECK(r[3].called == 1 && r[3].ok && same_json(list_now(c), c->base) && !files(c, name), "removed: %s", r[3].err);
    for (int i = 0; i < 4; i++) free(r[i].err);
    tv_free(c);
}

/* The service ends with changes to make: each is called back, and nothing's left */
static void test_freed_under_way(void)
{
    Configd *c = tv(lg_list());
    Res r[3] = { { 0 } };
    say(c);
    c->hold = 1;
    keyfilter_set(c->kf, 0, 1, 0, on_change, &r[0]);
    keyfilter_set(c->kf, 1, 1, 0, on_change, &r[1]);
    say(c);
    keyfilter_remove(c->kf, on_change, &r[2]);
    tv_free(c);
    for (int i = 0; i < 3; i++) {
        CHECK(r[i].called == 1 && !r[i].ok && !strcmp(r[i].err, "the service is ending"), "%d: called back %d times, %s", i, r[i].called, r[i].err);
        free(r[i].err);
    }
}

/* ------------------------------------------------------------------ configd's word */

static void test_what_configd_says(void)
{
    Configd *c = tv(lg_list());
    say(c);
    CHECK(!*set(c, 0, 1, 0), "in the list");
    say_json(c, "{\"returnValue\":false,\"errorText\":\"busy\"}");
    say_json(c, "{\"returnValue\":true,\"configs\":null}");
    CHECK(keyfilter_available(c->kf) && keyfilter_takes(c->kf, "settings") && c->sets == 1, "nothing about the list: it's as it was");

    say_json(c, "{\"returnValue\":true,\"missingConfigs\":[\"com.webos.surfacemanager.keyFilters\"]}");
    CHECK(!keyfilter_available(c->kf) && !keyfilter_takes(c->kf, "settings"), "it has none");
    say(c);
    CHECK(keyfilter_available(c->kf) && keyfilter_takes(c->kf, "settings") && c->sets == 1, "then the same again");
    say_json(c, "{\"returnValue\":true,\"configs\":{\"com.webos.surfacemanager.keyFilters\":\"x\"}}");
    CHECK(!keyfilter_available(c->kf) && c->sets == 1, "one that isn't a list");
    CHECK(!strcmp(text(&c->rebuilds), "Home+ changed the list 0\nthe list changed 1\nthe list changed 1\nthe list changed 1\n"), "%s", text(&c->rebuilds));
    tv_free(c);

    c = tv(lg_list());
    c->no_watch = 1;
    start(c, "t1");
    CHECK(!strcmp(text(&c->log), "key filter: configd watch failed\n"), "%s", text(&c->log));
    tv_free(c);
}

/* configd started again: Home+ subscribes again after 3 s, and the list as it is then isn't a change */
static void test_watched_again(void)
{
    Configd *c = tv(lg_list());
    say(c);
    CHECK(!*set(c, 0, 1, 0), "in the list");
    sb_free(&c->rebuilds);
    int64_t gone = monotonic_ms();
    c->on_msg = NULL;
    c->on_cancel(c->sub_ctx);
    CHECK(keyfilter_available(c->kf) && keyfilter_takes(c->kf, "settings"), "till then as it was");
    while (c->subscribed < 2 && monotonic_ms() - gone < 8000) loop_step(c->loop, 50);
    CHECK(c->subscribed == 2 && monotonic_ms() - gone >= 2990, "again after %d ms", (int)(monotonic_ms() - gone));
    cJSON_Delete(c->held); /* (its volatile values went with it) */
    c->held = NULL;
    say(c);
    CHECK(c->sets == 2 && !strcmp(text(&c->rebuilds), "Home+ changed the list 1\n"), "put back: %s", text(&c->rebuilds));
    tv_free(c);
}

int main(void)
{
    test_list();
    test_source();
    test_source_without_lg_home();
    test_in_and_out();
    test_started_again();
    test_not_taken();
    test_in_turn();
    test_freed_under_way();
    test_what_configd_says();
    test_watched_again();
    if (failures) {
        printf("keyfilter_test: %d failure(s)\n", failures);
        return 1;
    }
    printf("keyfilter_test: ok\n");
    return 0;
}

/* Home+ native service: unit tests for updates.{c,h}
 * (the release check, its notice, and HOMEPLUS_PREVIEW_UPDATE_LOG). */
#include "updates.h"

#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "http_client.h"
#include "http_server.h"
#include "lang.h"
#include "loop.h"
#include "service.h"
#include "util.h"
#include "work.h"

static int checks = 0;
static int fails = 0;

#define CHECK(cond, msg)                                                 \
    do {                                                                 \
        checks++;                                                        \
        if (!(cond)) {                                                   \
            fails++;                                                     \
            fprintf(stderr, "FAIL [%s:%d]: %s\n", __FILE__, __LINE__, msg); \
        }                                                                \
    } while (0)

/* ------------------------------------------------------------------ mock release HTTP server */

#define LATEST_PATH "/api/apps/com.github.pbalazaar.homeplus/releases/latest.json"

typedef struct {
    const char *mode; /* "ready", "invalid", "other", "http403", "oversize" */
    int hits;
    int bad_path_hits;
    int bad_host_hits;
    char last_accept[64];
    char last_ua[64];
} ReleaseServerCtx;

static void on_release_req(HttpReq *req, void *ctx)
{
    ReleaseServerCtx *rc = ctx;
    rc->hits++;
    const char *path = http_req_path(req);
    if (strcmp(path, LATEST_PATH) != 0) rc->bad_path_hits++;
    const char *host = http_req_header(req, "Host");
    if (host && strcmp(host, "repo.webosbrew.org") != 0 &&
        strcmp(host, "127.0.0.1") != 0 && strncmp(host, "127.0.0.1:", 10) != 0) {
        rc->bad_host_hits++;
    }
    const char *acc = http_req_header(req, "Accept");
    const char *ua = http_req_header(req, "User-Agent");
    snprintf(rc->last_accept, sizeof rc->last_accept, "%s", acc ? acc : "");
    snprintf(rc->last_ua, sizeof rc->last_ua, "%s", ua ? ua : "");

    if (strcmp(rc->mode, "redirect") == 0 && strcmp(path, "/elsewhere") != 0) {
        http_reply(req, 302, "application/json", "Location: /elsewhere\r\n", "{}", 2);
        return;
    }
    if (strcmp(rc->mode, "garbage") == 0) {
        static const char text[] = "{\"id\":\"com.github.pbalazaar.homeplus\",\"manifest\":"
                                   "{\"id\":\"com.github.pbalazaar.homeplus\",\"version\":\"1.2.3\"}} and more";
        http_reply(req, 200, "application/json", NULL, text, sizeof text - 1);
        return;
    }
    if (strcmp(rc->mode, "http403") == 0) {
        http_reply_json_str(req, 403, "{}");
        return;
    }
    if (strcmp(rc->mode, "oversize") == 0) {
        size_t big_len = 1024 * 1024 + 64;
        char *big = malloc(big_len);
        memset(big, 'x', big_len);
        http_reply(req, 200, "application/json", NULL, big, big_len);
        free(big);
        return;
    }
    if (strcmp(path, LATEST_PATH) != 0) {
        http_reply_empty(req, 404);
        return;
    }
    const char *id = strcmp(rc->mode, "other") == 0 ? "org.example.other" : NATIVE_ID;
    const char *ver = strcmp(rc->mode, "invalid") == 0 ? "1.2.3-beta" : "1.2.3";
    char json[512];
    snprintf(json, sizeof json,
             "{\"id\":\"%s\",\"title\":\"Home+\",\"pool\":\"main\",\"category\":\"launcher\","
             "\"manifest\":{\"id\":\"%s\",\"version\":\"%s\",\"type\":\"native\","
             "\"ipkUrl\":\"https://github.com/pbalazaar/home-plus/releases/download/v%s/%s_%s_all.ipk\"}}",
             id, id, ver, ver, id, ver);
    http_reply_json_str(req, 200, json);
}

static void *srv_thread(void *arg)
{
    loop_run((Loop *)arg);
    return NULL;
}

static void test_versions_and_plain(void)
{
    int cmp = 0;
    CHECK(updates_compare_versions("0.9.0", "0.10.0", &cmp) == 0 && cmp < 0, "0.9.0 < 0.10.0");
    CHECK(updates_compare_versions("1.0.0", "1.0.0", &cmp) == 0 && cmp == 0, "1.0.0 == 1.0.0");
    CHECK(updates_compare_versions("2.0.0", "1.999999.999999", &cmp) == 0 && cmp > 0, "2.0.0 > 1.999999.999999");

    const char *bad[] = { "1.0", "1.0.0-beta", "01.0.0", "1.0.1000000", "", "1.2.3.4", "1.-2.3", NULL };
    for (int i = 0; bad[i]; i++) {
        CHECK(updates_parse_version(bad[i], NULL) == -1, "invalid semver rejected");
    }

    char out[64];
    updates_plain("a\x01\x07\tb\nc\x1f\x7f" "d", out, sizeof out, 0);
    CHECK(strcmp(out, "a\tb\ncd") == 0, "updates_plain strips control chars keeping tab/newline");
    updates_plain("abcdefghij", out, sizeof out, 4);
    CHECK(strcmp(out, "abcd") == 0, "updates_plain enforces limit");
    /* the limit is in UTF-16 units, and no character is cut */
    updates_plain("\xc3\xa9\xc3\xa9\xc3\xa9", out, sizeof out, 2);
    CHECK(strcmp(out, "\xc3\xa9\xc3\xa9") == 0, "two units of two-byte characters");
    updates_plain("a\xf0\x9d\x95\x8f" "b", out, sizeof out, 2);
    CHECK(strcmp(out, "a") == 0, "half a surrogate pair isn't kept");
    char tiny[4];
    updates_plain("a\xc3\xa9\xc3\xa9", tiny, sizeof tiny, 0);
    CHECK(strcmp(tiny, "a\xc3\xa9") == 0, "a small buffer takes whole characters");
}

static void test_fetch_release_sync(void)
{
    Loop *sloop = loop_new();
    ReleaseServerCtx rc;
    memset(&rc, 0, sizeof rc);
    rc.mode = "ready";
    HttpServer *srv = http_server_start(sloop, "127.0.0.1", 0, on_release_req, &rc);
    CHECK(srv != NULL, "mock release server started");
    int port = http_server_port(srv);

    pthread_t tid;
    pthread_create(&tid, NULL, srv_thread, sloop);

    CHECK(strcmp(UPDATES_DEFAULT_URL, "https://repo.webosbrew.org" LATEST_PATH) == 0,
          "asks the Homebrew Channel's list, not GitHub");

    /* Test via HOMEPLUS_PREVIEW_HTTPS (exact production URL rewritten to local mock server!) */
    char preview_base[64];
    snprintf(preview_base, sizeof preview_base, "http://127.0.0.1:%d", port);
    setenv("HOMEPLUS_PREVIEW_HTTPS", preview_base, 1);

    char id[128], ver[64];
    LangProblem *err = NULL;
    CHECK(updates_fetch_release_sync(NULL, NULL, id, sizeof id, ver, sizeof ver, &err) == 0,
          "fetch via HOMEPLUS_PREVIEW_HTTPS succeeds");
    CHECK(err == NULL && strcmp(id, NATIVE_ID) == 0 && strcmp(ver, "1.2.3") == 0,
          "returns exact {id, version}");
    CHECK(rc.hits == 1 && rc.bad_path_hits == 0 && rc.bad_host_hits == 0,
          "single request to exact latest.json path");
    CHECK(strcmp(rc.last_accept, "application/json") == 0 &&
          strcmp(rc.last_ua, "HomePlus-Updater") == 0, "sends Accept & User-Agent headers");

    /* Invalid version */
    rc.mode = "invalid";
    CHECK(updates_fetch_release_sync(NULL, NULL, id, sizeof id, ver, sizeof ver, &err) == -1,
          "1.2.3-beta rejected");
    CHECK(err && strstr(problem_message(err), "version") != NULL, "invalid version error text");
    problem_free(err);

    /* Wrong app id */
    rc.mode = "other";
    CHECK(updates_fetch_release_sync(NULL, NULL, id, sizeof id, ver, sizeof ver, &err) == -1,
          "wrong app id rejected");
    CHECK(err && strstr(problem_message(err), "No Home+ release") != NULL, "wrong id error text");
    problem_free(err);

    /* HTTP 403 */
    rc.mode = "http403";
    CHECK(updates_fetch_release_sync(NULL, NULL, id, sizeof id, ver, sizeof ver, &err) == -1,
          "HTTP 403 rejected");
    CHECK(err && strstr(problem_message(err), "HTTP 403") != NULL, "HTTP 403 error text");
    problem_free(err);

    /* A redirect isn't followed */
    rc.mode = "redirect";
    int before = rc.hits;
    CHECK(updates_fetch_release_sync(NULL, NULL, id, sizeof id, ver, sizeof ver, &err) == -1,
          "302 rejected");
    CHECK(err && strstr(problem_message(err), "HTTP 302") != NULL, "HTTP 302 error text");
    CHECK(rc.hits == before + 1, "one request");
    problem_free(err);

    /* Something after the JSON isn't a release */
    rc.mode = "garbage";
    CHECK(updates_fetch_release_sync(NULL, NULL, id, sizeof id, ver, sizeof ver, &err) == -1,
          "trailing text rejected");
    CHECK(err && strstr(problem_message(err), "No Home+ release") != NULL, "trailing text error");
    problem_free(err);

    /* Oversized (> 1 MiB) */
    rc.mode = "oversize";
    CHECK(updates_fetch_release_sync(NULL, NULL, id, sizeof id, ver, sizeof ver, &err) == -1,
          ">1 MiB response rejected");
    CHECK(err && strstr(problem_message(err), "size limit") != NULL, "size limit error text");
    problem_free(err);

    CHECK(rc.bad_path_hits == 0 && rc.bad_host_hits == 0, "never requested any other path or host");
    unsetenv("HOMEPLUS_PREVIEW_HTTPS");

    /* Also test explicit HOMEPLUS_UPDATES_URL override */
    rc.mode = "ready";
    char direct_url[160];
    snprintf(direct_url, sizeof direct_url, "http://127.0.0.1:%d%s", port, LATEST_PATH);
    setenv("HOMEPLUS_UPDATES_URL", direct_url, 1);
    CHECK(updates_fetch_release_sync(NULL, NULL, id, sizeof id, ver, sizeof ver, &err) == 0 &&
          strcmp(ver, "1.2.3") == 0, "HOMEPLUS_UPDATES_URL override works");
    unsetenv("HOMEPLUS_UPDATES_URL");

    loop_stop(sloop);
    pthread_join(tid, NULL);
    http_server_stop(srv);
    loop_free(sloop);
}

/* ------------------------------------------------------------------ Updates controller fixtures */

typedef struct {
    Loop *loop;
    cJSON *cfg;
    int64_t clock_val;
    int clock_auto_inc;
    int fail_write;
    int fail_fetch;
    int fail_http_status;
    char fetch_id[128];
    char fetch_ver[64];
    int requests;
} UpdFixture;

static cJSON *f_read_cfg(void *ctx)
{
    UpdFixture *f = ctx;
    return f->cfg ? cJSON_Duplicate(f->cfg, 1) : cJSON_CreateObject();
}

static int f_write_cfg(const cJSON *cfg, void *ctx)
{
    UpdFixture *f = ctx;
    if (f->fail_write) return -1;
    cJSON_Delete(f->cfg);
    f->cfg = cJSON_Duplicate(cfg, 1);
    return 0;
}

static int64_t f_now(void *ctx)
{
    UpdFixture *f = ctx;
    int64_t v = f->clock_val;
    if (f->clock_auto_inc) f->clock_val++;
    return v;
}

typedef struct {
    UpdFixture *f;
    UpdatesFetchDoneCb cb;
    void *cb_ctx;
} AsyncFetchCtx;

static void on_async_fetch_timer(Loop *loop, void *ctx)
{
    (void)loop;
    AsyncFetchCtx *a = ctx;
    UpdFixture *f = a->f;
    UpdatesFetchDoneCb cb = a->cb;
    void *cb_ctx = a->cb_ctx;
    free(a);

    if (f->fail_http_status) {
        cb(0, NULL, NULL, problem("Release check returned HTTP %d", f->fail_http_status), cb_ctx);
    } else if (f->fail_fetch) {
        cb(0, NULL, NULL, problem_raw("offline"), cb_ctx);
    } else {
        cb(1, f->fetch_id, f->fetch_ver, NULL, cb_ctx);
    }
}

static void f_fetch(UpdatesFetchDoneCb done, void *done_ctx, void *ctx)
{
    UpdFixture *f = ctx;
    f->requests++;
    AsyncFetchCtx *a = calloc(1, sizeof *a);
    a->f = f;
    a->cb = done;
    a->cb_ctx = done_ctx;
    loop_timer_add(f->loop, 1, 0, on_async_fetch_timer, a);
}

static void fixture_init(UpdFixture *f, Loop *loop)
{
    memset(f, 0, sizeof *f);
    f->loop = loop;
    f->cfg = cJSON_CreateObject();
    f->clock_val = 1000000;
    snprintf(f->fetch_id, sizeof f->fetch_id, "%s", NATIVE_ID);
    snprintf(f->fetch_ver, sizeof f->fetch_ver, "0.27.0");
}

static void fixture_free(UpdFixture *f)
{
    cJSON_Delete(f->cfg);
    f->cfg = NULL;
}

static int checks_ended; /* (as the launcher hears of them) */
static void f_checked(void *ctx) { checks_ended++; }

static UpdatesOpts make_upd_opts(UpdFixture *f)
{
    UpdatesOpts o;
    memset(&o, 0, sizeof o);
    o.loop = f->loop;
    o.version = "0.26.0";
    o.startup_delay_ms = 1;
    o.read_config = f_read_cfg;
    o.write_config = f_write_cfg;
    o.now_ms = f_now;
    o.fetch_release = f_fetch;
    o.on_checked = f_checked;
    o.ctx = f;
    return o;
}

static void step_ms(Loop *loop, int ms)
{
    int64_t end = monotonic_ms() + ms;
    while (monotonic_ms() < end) {
        int64_t rem = end - monotonic_ms();
        loop_step(loop, rem > 5 ? 5 : (int)(rem > 0 ? rem : 1));
    }
}

static cJSON *do_check(Updates *u, Loop *loop)
{
    int before = checks_ended;
    cJSON *body = cJSON_CreateObject();
    cJSON_AddStringToObject(body, "action", "check");
    LangProblem *err = NULL;
    cJSON *st = updates_act(u, body, &err);
    cJSON_Delete(body);
    CHECK(st != NULL && err == NULL, "check action accepted");
    cJSON_Delete(st);

    int64_t end = monotonic_ms() + 2000;
    while (monotonic_ms() < end) {
        loop_step(loop, 5);
        st = updates_state_json(u);
        int checking = strcmp(cJSON_GetObjectItem(st, "phase")->valuestring, "checking") == 0;
        CHECK(checks_ended == before + !checking, "its end is said, once");
        if (!checking) return st;
        cJSON_Delete(st);
    }
    return updates_state_json(u);
}

static void test_fresh_and_disabled_auto(Loop *loop)
{
    for (int mode = 0; mode < 2; mode++) {
        UpdFixture f;
        fixture_init(&f, loop);
        if (mode == 1) {
            cJSON *uobj = cJSON_AddObjectToObject(f.cfg, "updates");
            cJSON_AddBoolToObject(uobj, "automatic", 0);
        }
        UpdatesOpts o = make_upd_opts(&f);
        Updates *u = updates_new(&o);
        updates_start(u);
        step_ms(loop, 30);
        for (int i = 0; i < 20; i++) cJSON_Delete(updates_state_json(u));
        cJSON *st = updates_state_json(u);
        CHECK(cJSON_IsFalse(cJSON_GetObjectItem(st, "automatic")), "automatic is false");
        CHECK(f.requests == 0, "0 requests while automatic is false");
        cJSON_Delete(st);

        st = do_check(u, loop);
        CHECK(f.requests == 1, "manual check makes 1 request");
        CHECK(strcmp(cJSON_GetObjectItem(st, "phase")->valuestring, "ready") == 0, "phase ready");
        CHECK(strcmp(cJSON_GetObjectItem(st, "upstreamVersion")->valuestring, "0.27.0") == 0, "0.27.0");
        CHECK(cJSON_IsFalse(cJSON_GetObjectItem(st, "prompt")), "prompt false when automatic off");
        cJSON_Delete(st);

        updates_free(u);
        fixture_free(&f);
    }
}

static void test_auto_keep_and_newer(Loop *loop)
{
    UpdFixture f;
    fixture_init(&f, loop);
    cJSON *uobj = cJSON_AddObjectToObject(f.cfg, "updates");
    cJSON_AddBoolToObject(uobj, "automatic", 1);

    UpdatesOpts o = make_upd_opts(&f);
    Updates *u = updates_new(&o);
    updates_start(u);
    int64_t end = monotonic_ms() + 2000;
    while (f.requests < 1 && monotonic_ms() < end) loop_step(loop, 5);
    CHECK(f.requests == 1, "automatic=true triggers scheduled check");

    end = monotonic_ms() + 2000;
    cJSON *st = NULL;
    while (monotonic_ms() < end) {
        loop_step(loop, 5);
        st = updates_state_json(u);
        if (strcmp(cJSON_GetObjectItem(st, "phase")->valuestring, "checking") != 0) break;
        cJSON_Delete(st);
        st = NULL;
    }
    CHECK(st != NULL && cJSON_IsTrue(cJSON_GetObjectItem(st, "prompt")), "prompt is true");
    cJSON_Delete(st);

    cJSON *keep = cJSON_CreateObject();
    cJSON_AddStringToObject(keep, "action", "keep");
    cJSON_AddStringToObject(keep, "version", "0.27.0");
    LangProblem *err = NULL;
    st = updates_act(u, keep, &err);
    cJSON_Delete(keep);
    CHECK(st != NULL && err == NULL && cJSON_IsFalse(cJSON_GetObjectItem(st, "prompt")),
          "keep suppresses prompt");
    cJSON_Delete(st);

    const cJSON *saved = cJSON_GetObjectItem(f.cfg, "updates");
    double diff = cJSON_GetObjectItem(saved, "nextCheck")->valuedouble -
                  cJSON_GetObjectItem(saved, "lastCheck")->valuedouble;
    CHECK(diff == 86400000.0, "nextCheck - lastCheck == 24h");
    updates_free(u);

    /* Reload from config keeps prompt false, newer 0.28.0 prompts again */
    u = updates_new(&o);
    st = updates_state_json(u);
    CHECK(strcmp(cJSON_GetObjectItem(st, "phase")->valuestring, "ready") == 0, "cached release loaded");
    CHECK(cJSON_IsFalse(cJSON_GetObjectItem(st, "prompt")), "ignoredVersion still suppresses prompt");
    cJSON_Delete(st);

    snprintf(f.fetch_ver, sizeof f.fetch_ver, "0.28.0");
    st = do_check(u, loop);
    CHECK(cJSON_IsTrue(cJSON_GetObjectItem(st, "prompt")), "newer 0.28.0 prompts again");
    CHECK(strcmp(cJSON_GetObjectItem(st, "upstreamVersion")->valuestring, "0.28.0") == 0, "0.28.0");
    cJSON_Delete(st);

    updates_free(u);
    fixture_free(&f);
}

static void test_moving_clock_errors_legacy_actions_and_disk_full(Loop *loop)
{
    /* Moving clock: nextCheck - lastCheck == 24h to the millisecond */
    UpdFixture f;
    fixture_init(&f, loop);
    f.clock_val = 1000;
    f.clock_auto_inc = 1;
    UpdatesOpts o = make_upd_opts(&f);
    Updates *u = updates_new(&o);
    cJSON *st = do_check(u, loop);
    CHECK(strcmp(cJSON_GetObjectItem(st, "summary")->valuestring,
                 "Home+ 0.27.0 is in the Homebrew Channel.") == 0, "exact summary");
    CHECK(strcmp(cJSON_GetObjectItem(st, "message")->valuestring,
                 "To update, choose Home+ there and press Update.") == 0, "exact message");
    CHECK(cJSON_GetObjectItem(st, "notes") == NULL, "no notes field");
    cJSON_Delete(st);
    const cJSON *saved = cJSON_GetObjectItem(f.cfg, "updates");
    double diff = cJSON_GetObjectItem(saved, "nextCheck")->valuedouble -
                  cJSON_GetObjectItem(saved, "lastCheck")->valuedouble;
    CHECK(diff == 86400000.0, "moving clock still gives exact 24h delta");
    const cJSON *cached = cJSON_GetObjectItem(saved, "cached");
    CHECK(cached && strcmp(cJSON_GetObjectItem(cached, "id")->valuestring, NATIVE_ID) == 0 &&
          strcmp(cJSON_GetObjectItem(cached, "version")->valuestring, "0.27.0") == 0 &&
          cJSON_GetArraySize(cached) == 2, "cached {id, version} persisted");

    /* Action validation */
    LangProblem *err = NULL;
    cJSON *bad_keep = cJSON_Parse("{\"action\":\"keep\",\"version\":\"0.26.0\"}");
    CHECK(updates_act(u, bad_keep, &err) == NULL && err &&
          strstr(problem_message(err), "changed") != NULL, "keep wrong version rejected");
    problem_free(err);
    cJSON_Delete(bad_keep);

    cJSON *inst = cJSON_Parse("{\"action\":\"install\",\"version\":\"0.27.0\"}");
    CHECK(updates_act(u, inst, &err) == NULL && err &&
          strstr(problem_message(err), "Unknown") != NULL, "install action rejected");
    problem_free(err);
    cJSON_Delete(inst);

    cJSON *bad_auto = cJSON_Parse("{\"action\":\"automatic\",\"enabled\":\"yes\"}");
    CHECK(updates_act(u, bad_auto, &err) == NULL && err, "non-bool automatic rejected");
    problem_free(err);
    cJSON_Delete(bad_auto);
    updates_free(u);
    fixture_free(&f);

    /* Failed check retries after 1h; invalid id and stale release never prompt */
    fixture_init(&f, loop);
    f.clock_val = 1000;
    f.fail_fetch = 1;
    o = make_upd_opts(&f);
    u = updates_new(&o);
    st = do_check(u, loop);
    CHECK(strcmp(cJSON_GetObjectItem(st, "phase")->valuestring, "error") == 0, "offline -> error");
    CHECK(cJSON_GetObjectItem(cJSON_GetObjectItem(f.cfg, "updates"), "nextCheck")->valuedouble ==
          (double)(1000 + 3600000), "failed check retries after 1 hour");
    cJSON_Delete(st);
    updates_free(u);
    fixture_free(&f);

    /* Wrong id & stale 0.25.0 */
    const char *bad_ids[2] = { "org.example.other", NATIVE_ID };
    const char *bad_vers[2] = { "9.0.0", "0.25.0" };
    for (int i = 0; i < 2; i++) {
        fixture_init(&f, loop);
        snprintf(f.fetch_id, sizeof f.fetch_id, "%s", bad_ids[i]);
        snprintf(f.fetch_ver, sizeof f.fetch_ver, "%s", bad_vers[i]);
        o = make_upd_opts(&f);
        u = updates_new(&o);
        st = do_check(u, loop);
        CHECK(cJSON_IsFalse(cJSON_GetObjectItem(st, "prompt")) &&
              strcmp(cJSON_GetObjectItem(st, "phase")->valuestring, "ready") != 0,
              "invalid id / stale version never prompts");
        cJSON_Delete(st);
        updates_free(u);
        fixture_free(&f);
    }

    /* Legacy GitHub cache discarded until check replaces it */
    fixture_init(&f, loop);
    cJSON_Delete(f.cfg);
    f.cfg = cJSON_Parse("{\"updates\":{\"automatic\":true,\"nextCheck\":9999999999999,"
                        "\"cached\":{\"repository\":\"pbalazaar/home-plus\",\"version\":\"0.27.0\",\"notes\":\"old\"}}}");
    o = make_upd_opts(&f);
    u = updates_new(&o);
    st = updates_state_json(u);
    CHECK(strcmp(cJSON_GetObjectItem(st, "phase")->valuestring, "idle") == 0 &&
          cJSON_IsFalse(cJSON_GetObjectItem(st, "prompt")) && f.requests == 0,
          "legacy GitHub cache ignored");
    cJSON_Delete(st);
    st = do_check(u, loop);
    CHECK(cJSON_IsTrue(cJSON_GetObjectItem(st, "prompt")), "check replaces legacy cache");
    cJSON_Delete(st);
    cJSON *listed = cJSON_Parse("{\"id\":\"com.github.pbalazaar.homeplus\",\"version\":\"0.27.0\"}");
    CHECK(cJSON_Compare(cJSON_GetObjectItem(cJSON_GetObjectItem(f.cfg, "updates"), "cached"), listed, 1),
          "the old cache is gone, whole");
    cJSON_Delete(listed);
    updates_free(u);
    fixture_free(&f);

    /* A release that can't be written down is a failed check; so is an action that can't be saved */
    fixture_init(&f, loop);
    f.fail_write = 1;
    o = make_upd_opts(&f);
    u = updates_new(&o);
    st = do_check(u, loop);
    CHECK(strcmp(cJSON_GetObjectItem(st, "phase")->valuestring, "error") == 0 &&
          cJSON_GetObjectItem(st, "message")->valuestring[0] != '\0' &&
          cJSON_IsFalse(cJSON_GetObjectItem(st, "prompt")), "save failure after a fetch -> error");
    cJSON_Delete(st);
    cJSON *on = cJSON_Parse("{\"action\":\"automatic\",\"enabled\":true}");
    CHECK(updates_act(u, on, &err) == NULL && err, "automatic that can't be saved fails");
    problem_free(err);
    cJSON_Delete(on);

    /* An array is an object in JavaScript: its action is just unknown */
    cJSON *arr = cJSON_Parse("[]");
    CHECK(updates_act(u, arr, &err) == NULL && err &&
          strcmp(problem_message(err), "Unknown update action") == 0, "array body");
    problem_free(err);
    cJSON_Delete(arr);
    cJSON *num = cJSON_Parse("5");
    CHECK(updates_act(u, num, &err) == NULL && err &&
          strcmp(problem_message(err), "Invalid update action") == 0, "number body");
    problem_free(err);
    cJSON_Delete(num);
    updates_free(u);
    fixture_free(&f);

    /* writeConfig disk-full failure during error handling does not wedge checking */
    fixture_init(&f, loop);
    f.fail_write = 1;
    f.fail_fetch = 1;
    o = make_upd_opts(&f);
    u = updates_new(&o);
    st = do_check(u, loop);
    CHECK(strcmp(cJSON_GetObjectItem(st, "phase")->valuestring, "error") == 0, "disk-full error phase");
    cJSON_Delete(st);
    f.fail_write = 0;
    f.fail_fetch = 0;
    st = do_check(u, loop);
    CHECK(strcmp(cJSON_GetObjectItem(st, "phase")->valuestring, "ready") == 0 &&
          strcmp(cJSON_GetObjectItem(st, "upstreamVersion")->valuestring, "0.27.0") == 0,
          "subsequent check succeeds after disk-full recovery");
    cJSON_Delete(st);
    updates_free(u);
    fixture_free(&f);
}

static void test_dynamic_translation_and_preview_log(Loop *loop)
{
    char dir[] = "/tmp/homeplus-upd-lang-XXXXXX";
    CHECK(mkdtemp(dir) != NULL, "mkdtemp for updates locale");
    char lpath[256], logpath[256];
    snprintf(lpath, sizeof lpath, "%s/zz.json", dir);
    snprintf(logpath, sizeof logpath, "%s/actions.jsonl", dir);

    const char *json =
        "{\"name\":\"Test\",\"strings\":{"
        "\"Home+ Update Available\":\"[AVAIL]\","
        "\"Home+ %s is in the Homebrew Channel.\":\"[VER %s]\","
        "\"To update, choose Home+ there and press Update.\":\"[INST]\","
        "\"Home+ Update Status\":\"[STATUS]\","
        "\"Release check returned HTTP %d\":\"[HTTP %d]\""
        "}}";
    CHECK(write_file_atomic(lpath, json, strlen(json), 0600) == 0, "wrote zz.json");

    UpdFixture f;
    fixture_init(&f, loop);
    UpdatesOpts o = make_upd_opts(&f);
    Updates *u = updates_new(&o);

    /* Ready state re-translates dynamically */
    cJSON *st = do_check(u, loop);
    cJSON_Delete(st);
    CHECK(lang_use("zz", dir) == 1, "lang_use('zz')");
    st = updates_state_json(u);
    CHECK(strcmp(cJSON_GetObjectItem(st, "title")->valuestring, "[AVAIL]") == 0, "translated title");
    CHECK(strcmp(cJSON_GetObjectItem(st, "summary")->valuestring, "[VER 0.27.0]") == 0, "translated summary");
    CHECK(strcmp(cJSON_GetObjectItem(st, "message")->valuestring, "[INST]") == 0, "translated message");
    cJSON_Delete(st);

    /* Error state problem("Release check returned HTTP %d", 503) re-translates dynamically */
    f.fail_http_status = 503;
    st = do_check(u, loop);
    CHECK(strcmp(cJSON_GetObjectItem(st, "title")->valuestring, "[STATUS]") == 0, "translated error title");
    CHECK(strcmp(cJSON_GetObjectItem(st, "message")->valuestring, "[HTTP 503]") == 0, "translated HTTP 503");
    cJSON_Delete(st);

    lang_clear();
    st = updates_state_json(u);
    CHECK(strcmp(cJSON_GetObjectItem(st, "message")->valuestring, "Release check returned HTTP 503") == 0,
          "reverts to English on lang_clear()");
    CHECK(strcmp(cJSON_GetObjectItem(st, "title")->valuestring, "Home+ Update Status") == 0 &&
          strcmp(cJSON_GetObjectItem(st, "summary")->valuestring, "") == 0, "no word kept from the other language");
    cJSON_Delete(st);

    /* Preview action log when HOMEPLUS_LUNA_MOCK is set */
    setenv("HOMEPLUS_LUNA_MOCK", "127.0.0.1:1", 1);
    setenv("HOMEPLUS_PREVIEW_UPDATE_LOG", logpath, 1);
    f.fail_http_status = 0;

    LangProblem *err = NULL;
    cJSON *a1 = cJSON_Parse("{\"action\":\"install\"}");
    CHECK(updates_act(u, a1, &err) == NULL, "install rejected but logged");
    problem_free(err);
    cJSON_Delete(a1);

    st = do_check(u, loop);
    cJSON_Delete(st);

    cJSON *a3 = cJSON_Parse("{\"action\":\"keep\",\"version\":\"0.27.0\"}");
    st = updates_act(u, a3, &err);
    CHECK(st != NULL && err == NULL, "keep accepted and logged");
    cJSON_Delete(st);
    cJSON_Delete(a3);

    unsetenv("HOMEPLUS_PREVIEW_UPDATE_LOG");
    unsetenv("HOMEPLUS_LUNA_MOCK");

    size_t llen = 0;
    char *logged = read_file_all(logpath, 65536, &llen);
    CHECK(logged != NULL, "preview update log written");
    if (logged) {
        CHECK(strstr(logged, "\"install\"") != NULL &&
              strstr(logged, "\"check\"") != NULL &&
              strstr(logged, "\"keep\"") != NULL, "log contains install, check, keep");
        free(logged);
    }

    updates_free(u);
    fixture_free(&f);
    unlink(lpath);
    unlink(logpath);
    rmdir(dir);
}

int main(void)
{
    signal(SIGPIPE, SIG_IGN);
    test_versions_and_plain();
    test_fetch_release_sync();

    Loop *loop = loop_new();
    CHECK(loop != NULL, "loop created");
    test_fresh_and_disabled_auto(loop);
    test_auto_keep_and_newer(loop);
    test_moving_clock_errors_legacy_actions_and_disk_full(loop);
    test_dynamic_translation_and_preview_log(loop);
    loop_free(loop);
    http_client_global_cleanup();

    printf("updates_test: %d checks, %d failed\n", checks, fails);
    return fails ? 1 : 0;
}

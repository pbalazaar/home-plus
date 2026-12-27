/* Unit tests for service/src/stremio.c
 * Covers videoId parsing, toItem normalization, datastoreGet library filtering/caching,
 * TV link-code auth + localized errors, login/logout, Stremio+Trakt Continue Watching merge,
 * and known() lookup for Stremio Origin playback. */
#include "stremio.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "cJSON.h"
#include "http_client.h"
#include "http_server.h"
#include "lang.h"
#include "loop.h"
#include "trakt.h"
#include "util.h"
#include "work.h"

static int failures;
static int tests_run;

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
    int datastore_hits;
    int login_hits;
    int logout_hits;
    int link_create_hits;
    int link_read_hits;
    int trakt_hits;

    int link_create_fail;
    int link_read_pending;
    int datastore_err;
    int datastore_cut;
    int login_fail;
    int logout_fail;
    int trakt_cut;

    const char *datastore_json;
    const char *trakt_json;
    char last_logout_body[512];
    char last_read_query[256];

    /* A request to hold_path is kept unanswered until release() */
    const char *hold_path;
    HttpReq *held;
} MockApi;

static void held_gone(HttpReq *req, void *ctx)
{
    MockApi *m = ctx;
    if (m->held == req) m->held = NULL;
}

static void mock_handler(HttpReq *req, void *ctx)
{
    MockApi *m = ctx;
    const char *path = http_req_path(req);
    const char *query = http_req_query(req);
    const char *body = http_req_body(req, NULL);

    if (m->hold_path && !m->held && strcmp(path, m->hold_path) == 0) {
        if (strcmp(path, "/api/logout") == 0) m->logout_hits++;
        if (strcmp(path, "/api/v2/read") == 0) m->link_read_hits++;
        if (strcmp(path, "/api/datastoreGet") == 0) m->datastore_hits++;
        m->held = req;
        http_req_hold(req, held_gone, m);
        return;
    }

    if (strcmp(path, "/api/datastoreGet") == 0) {
        m->datastore_hits++;
        if (m->datastore_cut) {
            http_reply_begin(req, 200, "application/json", NULL, 200);
            http_reply_write(req, "{\"result\":[", 11);
            http_reply_abort(req);
            return;
        }
        if (m->datastore_err) {
            http_reply_json_str(req, 200, "{\"error\":{\"message\":\"auth expired\"}}");
            return;
        }
        http_reply_json_str(req, 200, m->datastore_json ? m->datastore_json : "{\"result\":[]}");
        return;
    }

    if (strcmp(path, "/api/login") == 0) {
        m->login_hits++;
        if (m->login_fail) {
            http_reply_json_str(req, 200, "{\"error\":{\"message\":\"Wrong password\"}}");
            return;
        }
        http_reply_json_str(req, 200, "{\"result\":{\"authKey\":\"login-key-123\"}}");
        return;
    }

    if (strcmp(path, "/api/logout") == 0) {
        m->logout_hits++;
        snprintf(m->last_logout_body, sizeof m->last_logout_body, "%s", body ? body : "");
        if (m->logout_fail) {
            http_reply_empty(req, 500);
            return;
        }
        http_reply_json_str(req, 200, "{\"result\":true}");
        return;
    }

    if (strcmp(path, "/api/v2/create") == 0) {
        m->link_create_hits++;
        if (m->link_create_fail) {
            http_reply_empty(req, 503);
            return;
        }
        http_reply_json_str(req, 200,
                            "{\"result\":{\"success\":true,\"code\":\"VTIW\","
                            "\"link\":\"https://link.stremio.com/VTIW\","
                            "\"qrcode\":\"http://127.0.0.1/qr.png\"}}");
        return;
    }

    if (strcmp(path, "/api/v2/read") == 0) {
        m->link_read_hits++;
        snprintf(m->last_read_query, sizeof m->last_read_query, "%s", query ? query : "");
        if (m->link_read_pending > 0) {
            m->link_read_pending--;
            http_reply_json_str(req, 200, "{\"error\":{\"code\":101,\"message\":\"pending\"}}");
            return;
        }
        http_reply_json_str(req, 200, "{\"result\":{\"authKey\":\"linked-key-999\"}}");
        return;
    }

    if (strcmp(path, "/sync/playback") == 0) {
        m->trakt_hits++;
        if (m->trakt_cut) {
            http_reply_begin(req, 200, "application/json", NULL, 100);
            http_reply_write(req, "[{\"type\":", 9);
            http_reply_abort(req);
            return;
        }
        http_reply_json_str(req, 200, m->trakt_json ? m->trakt_json : "[]");
        return;
    }

    http_reply_empty(req, 404);
}

static char g_cfg_dir[256];
static int64_t g_fake_now;

static int64_t fake_clock(void)
{
    return g_fake_now;
}

static void reset_cfg(void)
{
    rm_rf(g_cfg_dir);
    mkdir_p(g_cfg_dir, 0755);
    setenv("HOMEPLUS_CONFIG_DIR", g_cfg_dir, 1);
    config_reset_cache();
}

/* Until a request waits at m->hold_path */
static int reached(Loop *loop, MockApi *m)
{
    int64_t end = monotonic_ms() + 3000;
    while (!m->held && monotonic_ms() < end) loop_step(loop, 10);
    return m->held != NULL;
}

static void release(MockApi *m, const char *json)
{
    HttpReq *req = m->held;
    m->held = NULL;
    m->hold_path = NULL;
    if (req) http_reply_json_str(req, 200, json);
}

static void run_for(Loop *loop, int ms)
{
    int64_t end = monotonic_ms() + ms;
    while (monotonic_ms() < end) loop_step(loop, 10);
}

static void spin_until(Loop *loop, int *flag, int max_ms)
{
    int64_t end = monotonic_ms() + max_ms;
    while (!*flag && monotonic_ms() < end) {
        loop_step(loop, 20);
    }
}

typedef struct {
    int done;
    cJSON *status;
    char error[256];
} StatusRes;

static void on_status_cb(const cJSON *st, const char *err, void *ctx)
{
    StatusRes *r = ctx;
    r->done = 1;
    if (st) r->status = cJSON_Duplicate(st, 1);
    snprintf(r->error, sizeof r->error, "%s", err ? err : "");
}

typedef struct {
    int done;
    int ok;
    char error[256];
} LoginRes;

static void on_login_cb(int ok, const char *err, void *ctx)
{
    LoginRes *r = ctx;
    r->done = 1;
    r->ok = ok;
    snprintf(r->error, sizeof r->error, "%s", err ? err : "");
}

typedef struct {
    int done;
    cJSON *items;
    char error[256];
} ItemsRes;

static void on_items_cb(const cJSON *items, const char *err, void *ctx)
{
    ItemsRes *r = ctx;
    r->done = 1;
    if (items) r->items = cJSON_Duplicate(items, 1);
    snprintf(r->error, sizeof r->error, "%s", err ? err : "");
}

typedef struct {
    int done;
    cJSON *item;
} KnownRes;

static void on_known_cb(const cJSON *item, void *ctx)
{
    KnownRes *r = ctx;
    r->done = 1;
    if (item) r->item = cJSON_Duplicate(item, 1);
}

/* 1. parseVideoId */
static void test_01_parse_video_id(void)
{
    tests_run++;
    int s = -1, e = -1;
    stremio_parse_video_id("tt0903747:2:5", &s, &e);
    CHECK(s == 2 && e == 5, "series S2E5");

    stremio_parse_video_id("kitsu:42189:1", &s, &e);
    CHECK(s == 0 && e == 1, "kitsu has no season");

    stremio_parse_video_id("mal:99:12", &s, &e);
    CHECK(s == 0 && e == 12, "mal has no season");

    stremio_parse_video_id("anilist:5:3", &s, &e);
    CHECK(s == 0 && e == 3, "anilist");

    stremio_parse_video_id("anidb:7:9", &s, &e);
    CHECK(s == 0 && e == 9, "anidb");

    stremio_parse_video_id("prefix:sub:4:11", &s, &e);
    CHECK(s == 4 && e == 11, "multi-colon prefix");

    stremio_parse_video_id("tt0133093", &s, &e);
    CHECK(s == 0 && e == 0, "movie no colons");

    stremio_parse_video_id(":1:2", &s, &e);
    CHECK(s == 0 && e == 0, "empty prefix rejected");

    stremio_parse_video_id("tt1:a:2", &s, &e);
    CHECK(s == 0 && e == 0, "non-digit season rejected");
}

/* 2. toItem normalization */
static void test_02_to_item(void)
{
    tests_run++;
    cJSON *raw = cJSON_Parse(
        "{\"_id\":\"tt0903747\",\"type\":\"series\",\"name\":\"Breaking Bad\","
        "\"background\":\"https://images.metahub.space/background/medium/tt0903747/img\","
        "\"poster\":\"https://images.metahub.space/poster/small/tt0903747/img\","
        "\"state\":{\"video_id\":\"tt0903747:2:5\",\"duration\":3000000,\"timeOffset\":1200500,"
        "\"lastWatched\":\"2026-10-20T10:00:00Z\"}}");
    cJSON *it = stremio_to_item(raw);
    cJSON_Delete(raw);
    CHECK(it != NULL, "toItem returned object");
    if (it) {
        CHECK(strcmp(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(it, "source")), "stremio") == 0, "source=stremio");
        CHECK(strcmp(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(it, "background")), "https://images.metahub.space/background/large/tt0903747/img") == 0, "bg upgraded to large");
        CHECK(strcmp(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(it, "thumbnail")), "https://images.metahub.space/background/medium/tt0903747/img") == 0, "imdb thumb");
        CHECK(strcmp(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(it, "logo")), "https://images.metahub.space/logo/medium/tt0903747/img") == 0, "imdb logo");
        CHECK((int)cJSON_GetNumberValue(cJSON_GetObjectItemCaseSensitive(it, "season")) == 2, "season=2");
        CHECK((int)cJSON_GetNumberValue(cJSON_GetObjectItemCaseSensitive(it, "episode")) == 5, "episode=5");
        CHECK((int)cJSON_GetNumberValue(cJSON_GetObjectItemCaseSensitive(it, "position")) == 1200, "position floored");
        CHECK((int)cJSON_GetNumberValue(cJSON_GetObjectItemCaseSensitive(it, "remainingMin")) == 30, "remainingMin=30");
        CHECK(strcmp(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(it, "videoId")), "tt0903747:2:5") == 0, "videoId");
        CHECK(strcmp(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(it, "deepLink")), "stremio:///detail/series/tt0903747/tt0903747:2:5") == 0, "deepLink keeps colons");
        cJSON_Delete(it);
    }

    /* Series with empty video_id: deepLink omits /videoId, but videoId field falls back to id */
    cJSON *raw2 = cJSON_Parse(
        "{\"_id\":\"kitsu:100\",\"type\":\"series\",\"name\":\"Anime\",\"_mtime\":\"2026-10-18T00:00:00Z\","
        "\"poster\":\"https://images.metahub.space/poster/medium/kitsu/img\","
        "\"state\":{\"timeOffset\":60000,\"duration\":120000}}");
    cJSON *it2 = stremio_to_item(raw2);
    cJSON_Delete(raw2);
    CHECK(it2 != NULL, "non-imdb series converted");
    if (it2) {
        CHECK(strcmp(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(it2, "videoId")), "kitsu:100") == 0, "videoId fallback");
        CHECK(strcmp(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(it2, "deepLink")), "stremio:///detail/series/kitsu:100") == 0, "deepLink omits empty videoId");
        CHECK(strcmp(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(it2, "thumbnail")), "https://images.metahub.space/poster/large/kitsu/img") == 0, "non-imdb thumb falls back to large poster");
        CHECK(strcmp(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(it2, "lastWatched")), "2026-10-18T00:00:00Z") == 0, "_mtime fallback");
        cJSON_Delete(it2);
    }
}

/* 2a. the place and the length as texts, as another app may have written them: JavaScript counted with those too */
static void test_02a_numbers_as_texts(void)
{
    tests_run++;
    cJSON *lib = cJSON_Parse("[{\"_id\":\"tt0000001\",\"type\":\"movie\",\"name\":\"Film\","
                             "\"state\":{\"timeOffset\":\"600000\",\"duration\":\"6000000\"}},"
                             "{\"_id\":\"tt0000002\",\"type\":\"movie\",\"name\":\"Seen\",\"state\":{\"timeOffset\":\"0\"}}]");
    cJSON *items = stremio_continue_from_lib(lib);
    const cJSON *it = cJSON_GetArrayItem(items, 0);
    CHECK(cJSON_GetArraySize(items) == 1, "the one that was begun");
    CHECK(cJSON_GetNumberValue(cJSON_GetObjectItemCaseSensitive(it, "progress")) == 0.1, "progress");
    CHECK(cJSON_GetNumberValue(cJSON_GetObjectItemCaseSensitive(it, "remainingMin")) == 90, "remainingMin");
    CHECK(cJSON_GetNumberValue(cJSON_GetObjectItemCaseSensitive(it, "position")) == 600, "position");
    cJSON_Delete(items);
    cJSON_Delete(lib);
}

/* 2b. an add-on's ids, encoded in the deep link as encodeURIComponent does, colons kept */
static void test_02b_deep_link_encoding(void)
{
    tests_run++;
    cJSON *raw = cJSON_Parse("{\"_id\":\"yt:a b!(x)*'~\",\"type\":\"series\",\"name\":\"Odd\","
                             "\"state\":{\"video_id\":\"yt:a b:1:2\",\"timeOffset\":1}}");
    cJSON *it = stremio_to_item(raw);
    cJSON_Delete(raw);
    const char *link = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(it, "deepLink"));
    CHECK(link && strcmp(link, "stremio:///detail/series/yt:a%20b!(x)*'~/yt:a%20b:1:2") == 0, "got %s", link ? link : "");
    cJSON_Delete(it);
}

/* 3. continue_from_lib filtering, stable sort, cap 15 */
static void test_03_continue_from_lib(void)
{
    tests_run++;
    cJSON *lib = cJSON_CreateArray();
    /* 18 valid items + 1 removed (excluded) + 1 removed+temp (included) + 1 timeOffset=0 (excluded) */
    for (int i = 0; i < 18; i++) {
        cJSON *li = cJSON_CreateObject();
        char id[32], lw[32];
        snprintf(id, sizeof id, "tt%07d", i);
        snprintf(lw, sizeof lw, "2026-10-%02dT10:00:00Z", i + 1);
        cJSON_AddStringToObject(li, "_id", id);
        cJSON_AddStringToObject(li, "type", "movie");
        cJSON_AddStringToObject(li, "name", id);
        cJSON_AddFalseToObject(li, "removed");
        cJSON *st = cJSON_AddObjectToObject(li, "state");
        cJSON_AddNumberToObject(st, "timeOffset", 10000);
        cJSON_AddNumberToObject(st, "duration", 60000);
        cJSON_AddStringToObject(st, "lastWatched", lw);
        cJSON_AddItemToArray(lib, li);
    }
    /* Removed without temp -> excluded */
    cJSON *rem = cJSON_Parse("{\"_id\":\"tt9999991\",\"type\":\"movie\",\"name\":\"Gone\",\"removed\":true,\"state\":{\"timeOffset\":1000,\"lastWatched\":\"2026-12-01T00:00:00Z\"}}");
    cJSON_AddItemToArray(lib, rem);
    /* Removed with temp=true -> included (newest!) */
    cJSON *tmp = cJSON_Parse("{\"_id\":\"tt9999992\",\"type\":\"movie\",\"name\":\"Temp\",\"removed\":true,\"temp\":true,\"state\":{\"timeOffset\":1000,\"lastWatched\":\"2026-12-02T00:00:00Z\"}}");
    cJSON_AddItemToArray(lib, tmp);
    /* Zero timeOffset -> excluded */
    cJSON *zero = cJSON_Parse("{\"_id\":\"tt9999993\",\"type\":\"movie\",\"name\":\"Zero\",\"removed\":false,\"state\":{\"timeOffset\":0,\"lastWatched\":\"2026-12-03T00:00:00Z\"}}");
    cJSON_AddItemToArray(lib, zero);

    cJSON *out = stremio_continue_from_lib(lib);
    cJSON_Delete(lib);
    CHECK(cJSON_GetArraySize(out) == 15, "capped at 15 (got %d)", cJSON_GetArraySize(out));
    const cJSON *first = cJSON_GetArrayItem(out, 0);
    const cJSON *second = cJSON_GetArrayItem(out, 1);
    CHECK(strcmp(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(first, "id")), "tt9999992") == 0, "removed+temp included newest");
    CHECK(strcmp(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(second, "id")), "tt0000017") == 0, "second newest tt0000017");
    cJSON_Delete(out);
}

/* 4. merge_continue dedupe newest-wins & cap 16 */
static void test_04_merge_continue(void)
{
    tests_run++;
    cJSON *s_arr = cJSON_CreateArray();
    cJSON *t_arr = cJSON_CreateArray();

    /* Duplicate id tt0000001: Trakt is newer -> Trakt wins */
    cJSON_AddItemToArray(s_arr, cJSON_Parse("{\"id\":\"tt0000001\",\"source\":\"stremio\",\"lastWatched\":\"2026-10-10T00:00:00Z\"}"));
    cJSON_AddItemToArray(t_arr, cJSON_Parse("{\"id\":\"tt0000001\",\"source\":\"trakt\",\"lastWatched\":\"2026-10-15T00:00:00Z\"}"));

    /* Duplicate id tt0000002: Stremio is newer -> Stremio wins */
    cJSON_AddItemToArray(s_arr, cJSON_Parse("{\"id\":\"tt0000002\",\"source\":\"stremio\",\"lastWatched\":\"2026-10-20T00:00:00Z\"}"));
    cJSON_AddItemToArray(t_arr, cJSON_Parse("{\"id\":\"tt0000002\",\"source\":\"trakt\",\"lastWatched\":\"2026-10-12T00:00:00Z\"}"));

    /* Add 18 more distinct Trakt items to verify cap at 16 */
    for (int i = 10; i < 28; i++) {
        char buf[128];
        snprintf(buf, sizeof buf, "{\"id\":\"tt%07d\",\"source\":\"trakt\",\"lastWatched\":\"2026-09-%02dT00:00:00Z\"}", i, i - 9);
        cJSON_AddItemToArray(t_arr, cJSON_Parse(buf));
    }

    cJSON *merged = stremio_merge_continue(s_arr, t_arr);
    cJSON_Delete(s_arr);
    cJSON_Delete(t_arr);

    CHECK(cJSON_GetArraySize(merged) == 16, "merged capped at 16 (got %d)", cJSON_GetArraySize(merged));
    const cJSON *i0 = cJSON_GetArrayItem(merged, 0);
    const cJSON *i1 = cJSON_GetArrayItem(merged, 1);
    CHECK(strcmp(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(i0, "id")), "tt0000002") == 0 &&
          strcmp(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(i0, "source")), "stremio") == 0,
          "newest is tt0000002 from stremio");
    CHECK(strcmp(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(i1, "id")), "tt0000001") == 0 &&
          strcmp(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(i1, "source")), "trakt") == 0,
          "second is tt0000001 from trakt");
    cJSON_Delete(merged);
}

/* 5. TV link-code sign-in + localized error */
static void test_05_link_code_and_i18n(Loop *loop, WorkPool *work, MockApi *m)
{
    tests_run++;
    reset_cfg();
    memset(m, 0, sizeof *m);

    Stremio *st = stremio_new(loop, work);
    stremio_set_link_poll_ms(st, 20);

    /* First test error path with German locale active */
    CHECK(lang_use("de", "../native/assets/locales") == 1, "loaded German locale");
    m->link_create_fail = 1;
    StatusRes sr_err = {0};
    stremio_start_link(st, on_status_cb, &sr_err);
    spin_until(loop, &sr_err.done, 3000);
    CHECK(sr_err.done && sr_err.error[0] == '\0' && sr_err.status != NULL, "HTTP 503 returns status with error field");
    const char *de_err = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(sr_err.status, "error"));
    CHECK(de_err && strstr(de_err, "Anmeldecode") != NULL,
          "localized German link error (got '%s')", de_err ? de_err : "");
    cJSON_Delete(sr_err.status);
    lang_clear();

    /* What was said stays said in that language; the next try says it anew */
    cJSON *kept = stremio_status_json(st);
    const char *kept_err = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(kept, "error"));
    CHECK(kept_err && strstr(kept_err, "Anmeldecode") != NULL, "the error as it was said (got '%s')", kept_err ? kept_err : "");
    cJSON_Delete(kept);

    StatusRes en = {0};
    stremio_start_link(st, on_status_cb, &en);
    spin_until(loop, &en.done, 3000);
    const char *en_err = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(en.status, "error"));
    CHECK(en_err && strcmp(en_err, "Stremio didn\xE2\x80\x99t give a sign-in code. Try again.") == 0,
          "English link error exact match (got '%s')", en_err ? en_err : "");
    cJSON_Delete(en.status);

    /* Successful link creation + 1 pending poll + authKey saved */
    m->link_create_fail = 0;
    m->link_read_pending = 1;
    StatusRes sr = {0};
    stremio_start_link(st, on_status_cb, &sr);
    spin_until(loop, &sr.done, 3000);
    CHECK(sr.done && sr.error[0] == '\0', "link created");
    const cJSON *pend = cJSON_GetObjectItemCaseSensitive(sr.status, "pending");
    CHECK(pend && strcmp(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(pend, "code")), "VTIW") == 0, "code VTIW");
    CHECK(pend && strcmp(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(pend, "url")), "link.stremio.com") == 0, "url link.stremio.com");
    CHECK(strcmp(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(sr.status, "error")), "") == 0, "error cleared");
    cJSON_Delete(sr.status);

    int64_t end = monotonic_ms() + 2000;
    while (!stremio_is_connected(st) && monotonic_ms() < end) loop_step(loop, 20);
    CHECK(stremio_is_connected(st), "signed in via link code");
    CHECK(m->link_read_hits == 2, "polled twice (got %d)", m->link_read_hits);
    CHECK(strcmp(m->last_read_query, "type=Read&code=VTIW") == 0, "read query '%s'", m->last_read_query);

    cJSON *cfg = config_read();
    CHECK(strcmp(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(cfg, "stremioAuthKey")), "linked-key-999") == 0,
          "saved authKey from link");
    cJSON_Delete(cfg);

    stremio_free(st);
}

/* 6. Login + Luna status + SignOut */
static void test_06_login_and_signout(Loop *loop, WorkPool *work, MockApi *m)
{
    tests_run++;
    reset_cfg();
    memset(m, 0, sizeof *m);

    Stremio *st = stremio_new(loop, work);

    /* Missing email/password */
    LoginRes lr0 = {0};
    stremio_login(st, "", "pw", on_login_cb, &lr0);
    CHECK(lr0.done && !lr0.ok && strcmp(lr0.error, "email and password are required") == 0, "missing email rejected");

    /* API error */
    m->login_fail = 1;
    LoginRes lr1 = {0};
    stremio_login(st, "a@b.c", "bad", on_login_cb, &lr1);
    spin_until(loop, &lr1.done, 3000);
    CHECK(lr1.done && !lr1.ok && strcmp(lr1.error, "Wrong password") == 0, "API error propagated");

    /* Success */
    m->login_fail = 0;
    LoginRes lr2 = {0};
    stremio_login(st, "user@example.com", "secret", on_login_cb, &lr2);
    spin_until(loop, &lr2.done, 3000);
    CHECK(lr2.done && lr2.ok && lr2.error[0] == '\0', "login succeeded");

    cJSON *lst = stremio_luna_status_json(st);
    CHECK(cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(lst, "connected")), "luna connected");
    CHECK(strcmp(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(lst, "email")), "user@example.com") == 0, "luna email");
    cJSON_Delete(lst);

    /* SignOut even if server logout fails (best effort) */
    m->logout_fail = 1;
    StatusRes sr = {0};
    stremio_sign_out(st, on_status_cb, &sr);
    spin_until(loop, &sr.done, 3000);
    CHECK(sr.done && sr.error[0] == '\0', "signOut ok despite 500");
    CHECK(m->logout_hits == 1 && strstr(m->last_logout_body, "login-key-123") != NULL, "logout sent authKey");
    CHECK(cJSON_IsFalse(cJSON_GetObjectItemCaseSensitive(sr.status, "connected")), "disconnected");
    cJSON_Delete(sr.status);

    cJSON *cfg = config_read();
    CHECK(cJSON_GetObjectItemCaseSensitive(cfg, "stremioAuthKey") == NULL &&
          cJSON_GetObjectItemCaseSensitive(cfg, "stremioEmail") == NULL, "keys removed from config");
    cJSON_Delete(cfg);

    stremio_free(st);
}

/* 7. End-to-end Continue Watching merge + caching + stale fallback + cut resilience + known() */
static void test_07_continue_merge_cache_and_known(Loop *loop, WorkPool *work, MockApi *m, int port)
{
    tests_run++;
    reset_cfg();
    memset(m, 0, sizeof *m);

    /* Test trailing /api/ variant (as harness.js sets HOMEPLUS_STREMIO_API) */
    char api_with_slash[128];
    snprintf(api_with_slash, sizeof api_with_slash, "http://127.0.0.1:%d/api/", port);
    setenv("HOMEPLUS_STREMIO_API", api_with_slash, 1);

    g_fake_now = 1700000000000LL;
    util_set_clock_fn(fake_clock);

    cJSON *cfg = cJSON_CreateObject();
    cJSON_AddStringToObject(cfg, "stremioAuthKey", "auth-1");
    cJSON_AddStringToObject(cfg, "traktClientId", "tid");
    cJSON_AddStringToObject(cfg, "traktAccess", "tacc");
    cJSON_AddNumberToObject(cfg, "traktExpires", (double)(g_fake_now + 86400000LL));
    config_write(cfg);
    cJSON_Delete(cfg);

    m->datastore_json =
        "{\"result\":["
        "{\"_id\":\"tt0000001\",\"type\":\"series\",\"name\":\"Stremio Show\",\"removed\":false,"
        "\"state\":{\"video_id\":\"tt0000001:1:3\",\"duration\":3600000,\"timeOffset\":1200000,\"lastWatched\":\"2026-10-20T10:00:00Z\"}},"
        "{\"_id\":\"tt0000002\",\"type\":\"movie\",\"name\":\"Shared Film\",\"removed\":false,"
        "\"state\":{\"duration\":7200000,\"timeOffset\":600000,\"lastWatched\":\"2026-10-18T10:00:00Z\"}}"
        "]}";
    m->trakt_json =
        "["
        "{\"type\":\"movie\",\"progress\":50,\"paused_at\":\"2026-10-21T10:00:00Z\","
        "\"movie\":{\"title\":\"Shared Film Trakt\",\"runtime\":120,\"ids\":{\"imdb\":\"tt0000002\",\"trakt\":2}}},"
        "{\"type\":\"movie\",\"progress\":25,\"paused_at\":\"2026-10-19T10:00:00Z\","
        "\"movie\":{\"title\":\"Trakt Only\",\"runtime\":100,\"ids\":{\"trakt\":999}}}"
        "]";

    Stremio *st = stremio_new(loop, work);
    Trakt *trakt = trakt_new(loop, work);

    /* known() when uncached triggers continue_watching and finds tt0000001 */
    KnownRes kr1 = {0};
    stremio_known(st, trakt, "tt0000001", on_known_cb, &kr1);
    spin_until(loop, &kr1.done, 3000);
    CHECK(kr1.done && kr1.item != NULL, "known() fetched and found tt0000001");
    if (kr1.item) {
        CHECK(strcmp(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(kr1.item, "name")), "Stremio Show") == 0, "name");
        cJSON_Delete(kr1.item);
    }
    CHECK(m->datastore_hits == 1 && m->trakt_hits == 1, "fetched both sources once");

    /* trakt-* id is rejected by known_get() even though it's in the merged list */
    CHECK(stremio_known_get(st, "trakt-999") == NULL, "trakt-999 rejected by known_get");
    CHECK(stremio_known_get(st, "tt0000002") != NULL, "tt0000002 (from trakt with IMDb id) accepted");

    /* Within 60s cache -> no extra HTTP hits */
    g_fake_now += 20000;
    ItemsRes ir1 = {0};
    stremio_continue_watching(st, trakt, on_items_cb, &ir1);
    CHECK(ir1.done && cJSON_GetArraySize(ir1.items) == 3, "3 merged items from cache");
    CHECK(m->datastore_hits == 1 && m->trakt_hits == 1, "cache hit for both sources");
    CHECK(strcmp(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(cJSON_GetArrayItem(ir1.items, 0), "id")), "tt0000002") == 0,
          "newest is tt0000002 (2026-10-21)");
    cJSON_Delete(ir1.items);

    /* A listed trakt-* id isn't known, and isn't asked about again even once the list is old */
    g_fake_now += 65000;
    KnownRes kr2 = {0};
    stremio_known(st, trakt, "trakt-999", on_known_cb, &kr2);
    CHECK(kr2.done && kr2.item == NULL && m->datastore_hits == 1 && m->trakt_hits == 1, "no refresh for a listed id");
    g_fake_now -= 65000;

    /* After 60s + Stremio API error -> Stremio keeps stale cache! */
    g_fake_now += 65000;
    m->datastore_err = 1;
    int failed = stremio_failures(st);
    ItemsRes ir2 = {0};
    stremio_continue_watching(st, trakt, on_items_cb, &ir2);
    spin_until(loop, &ir2.done, 3000);
    CHECK(ir2.done && cJSON_GetArraySize(ir2.items) == 3, "stale Stremio cache kept on error");
    CHECK(m->datastore_hits == 2, "attempted Stremio refresh");
    CHECK(ir2.error[0] && stremio_failures(st) == failed, "nothing's missing, and it's said that it isn't all of now");
    cJSON_Delete(ir2.items);

    /* That list is still old: the next question goes to Stremio */
    m->datastore_err = 0;
    ItemsRes ir2b = {0};
    stremio_continue_watching(st, trakt, on_items_cb, &ir2b);
    spin_until(loop, &ir2b.done, 3000);
    CHECK(ir2b.done && !ir2b.error[0] && m->datastore_hits == 3, "asked again at once");
    cJSON_Delete(ir2b.items);

    /* Trakt's the same; what's new on Stremio meanwhile is in the list beside it */
    m->trakt_cut = 1;
    m->datastore_json =
        "{\"result\":[{\"_id\":\"tt0000003\",\"type\":\"movie\",\"name\":\"New On Stremio\",\"removed\":false,"
        "\"state\":{\"duration\":7200000,\"timeOffset\":600000,\"lastWatched\":\"2026-10-22T10:00:00Z\"}}]}";
    g_fake_now += 65000;
    int trakt_hits = m->trakt_hits;
    for (int i = 1; i <= 2; i++) {
        ItemsRes ir2c = {0};
        stremio_continue_watching(st, trakt, on_items_cb, &ir2c);
        spin_until(loop, &ir2c.done, 3000);
        CHECK(ir2c.done && ir2c.error[0] && cJSON_GetArraySize(ir2c.items) == 3 && m->trakt_hits == trakt_hits + i,
              "Trakt's last titles stay, and it's asked each time (%d)", i);
        CHECK(!strcmp(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(cJSON_GetArrayItem(ir2c.items, 0), "id")), "tt0000003"),
              "Stremio's new one is first");
        cJSON_Delete(ir2c.items);
    }
    CHECK(stremio_failures(st) == failed, "still nothing missing");

    /* Fresh instances with both servers hanging up mid-reply -> returns [] without hanging */
    Stremio *st2 = stremio_new(loop, work);
    Trakt *trakt2 = trakt_new(loop, work);
    m->datastore_err = 0;
    m->datastore_cut = 1;
    m->trakt_cut = 1;
    ItemsRes ir3 = {0};
    stremio_continue_watching(st2, trakt2, on_items_cb, &ir3);
    spin_until(loop, &ir3.done, 3000);
    CHECK(ir3.done && ir3.error[0] == '\0' && cJSON_IsArray(ir3.items) && cJSON_GetArraySize(ir3.items) == 0,
          "cut responses return empty merged list cleanly");
    CHECK(stremio_failures(st2) == 2, "both missing, and counted");
    cJSON_Delete(ir3.items);

    util_set_clock_fn(NULL);
    stremio_free(st2);
    trakt_free(trakt2);
    stremio_free(st);
    trakt_free(trakt);
}

static const char *cfg_string(cJSON *cfg, const char *key)
{
    return cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(cfg, key));
}

static void write_signed_in(const char *key)
{
    cJSON *cfg = config_read();
    cJSON_DeleteItemFromObjectCaseSensitive(cfg, "stremioAuthKey");
    cJSON_AddStringToObject(cfg, "stremioAuthKey", key);
    config_write(cfg);
    cJSON_Delete(cfg);
}

/* 8. signing out is at once, and a setting saved while Stremio is told stays */
static void test_08_signed_out_at_once(Loop *loop, WorkPool *work, MockApi *m)
{
    tests_run++;
    reset_cfg();
    memset(m, 0, sizeof *m);
    write_signed_in("preview");

    Stremio *st = stremio_new(loop, work);
    m->hold_path = "/api/logout";
    StatusRes sr = {0};
    stremio_sign_out(st, on_status_cb, &sr);
    CHECK(reached(loop, m), "Stremio is being told");

    cJSON *cfg = config_read();
    CHECK(cfg_string(cfg, "stremioAuthKey") == NULL, "signed out here already");
    cJSON_Delete(cfg);
    cJSON *now = stremio_status_json(st);
    CHECK(cJSON_IsFalse(cJSON_GetObjectItemCaseSensitive(now, "connected")), "status says so");
    cJSON_Delete(now);

    cfg = config_read(); /* a setting, changed meanwhile */
    cJSON_AddBoolToObject(cJSON_AddObjectToObject(cfg, "prefs"), "sounds", 0);
    config_write(cfg);
    cJSON_Delete(cfg);
    CHECK(!sr.done, "answers once Stremio has");

    release(m, "{\"result\":{}}");
    spin_until(loop, &sr.done, 3000);
    CHECK(sr.done && cJSON_IsFalse(cJSON_GetObjectItemCaseSensitive(sr.status, "connected")), "signed out");
    cJSON_Delete(sr.status);

    cfg = config_read();
    CHECK(cJSON_IsFalse(cJSON_GetObjectItemCaseSensitive(cJSON_GetObjectItemCaseSensitive(cfg, "prefs"), "sounds")),
          "the setting is still as it was set");
    CHECK(cfg_string(cfg, "stremioAuthKey") == NULL, "and no key");
    cJSON_Delete(cfg);
    stremio_free(st);
}

/* 9. signed out while its code is asked about, it stays signed out */
static void test_09_signed_out_while_code_asked(Loop *loop, WorkPool *work, MockApi *m)
{
    tests_run++;
    reset_cfg();
    memset(m, 0, sizeof *m);

    Stremio *st = stremio_new(loop, work);
    stremio_set_link_poll_ms(st, 20);
    m->hold_path = "/api/v2/read";
    StatusRes sr = {0};
    stremio_start_link(st, on_status_cb, &sr);
    spin_until(loop, &sr.done, 3000);
    cJSON_Delete(sr.status);
    CHECK(reached(loop, m), "the code is being asked about");

    StatusRes out = {0};
    stremio_sign_out(st, on_status_cb, &out);
    CHECK(out.done && cJSON_IsNull(cJSON_GetObjectItemCaseSensitive(out.status, "pending")), "the code is gone");
    cJSON_Delete(out.status);

    release(m, "{\"result\":{\"authKey\":\"approved-late\"}}"); /* approved on a phone */
    run_for(loop, 100);
    CHECK(!stremio_is_connected(st), "nothing of it was kept");
    int asked = m->link_read_hits;
    run_for(loop, 150);
    CHECK(m->link_read_hits == asked, "and the code isn't asked about again (%d then %d)", asked, m->link_read_hits);
    stremio_free(st);
}

/* 10. a list that arrives for the account before isn't kept, nor shown */
static void test_10_list_for_the_account_before(Loop *loop, WorkPool *work, MockApi *m)
{
    tests_run++;
    reset_cfg();
    memset(m, 0, sizeof *m);
    write_signed_in("old-key");
    m->datastore_json =
        "{\"result\":[{\"_id\":\"tt0000009\",\"type\":\"movie\",\"name\":\"Old\",\"removed\":false,"
        "\"state\":{\"timeOffset\":1000,\"duration\":2000,\"lastWatched\":\"2026-10-01T00:00:00Z\"}}]}";

    Stremio *st = stremio_new(loop, work);
    m->hold_path = "/api/datastoreGet";
    ItemsRes ir = {0};
    stremio_library_continue(st, on_items_cb, &ir);
    CHECK(reached(loop, m), "the list is being asked for");
    write_signed_in("new-key");
    release(m, m->datastore_json);
    spin_until(loop, &ir.done, 3000);
    CHECK(ir.done && !ir.error[0] && cJSON_IsArray(ir.items) && cJSON_GetArraySize(ir.items) == 0,
          "the account before's list isn't shown");
    cJSON_Delete(ir.items);

    int hits = m->datastore_hits;
    ItemsRes again = {0};
    stremio_library_continue(st, on_items_cb, &again);
    spin_until(loop, &again.done, 3000);
    CHECK(m->datastore_hits == hits + 1, "nor kept: asked again");
    CHECK(cJSON_GetArraySize(again.items) == 1, "and this account's is shown");
    cJSON_Delete(again.items);
    stremio_free(st);
}

/* 11. an answer that isn't a list is a refresh that failed: the last one stays */
static void test_11_not_a_list(Loop *loop, WorkPool *work, MockApi *m)
{
    tests_run++;
    reset_cfg();
    memset(m, 0, sizeof *m);
    write_signed_in("key");
    m->datastore_json =
        "{\"result\":[{\"_id\":\"tt0000009\",\"type\":\"movie\",\"name\":\"Kept\",\"removed\":false,"
        "\"state\":{\"timeOffset\":1000,\"duration\":2000,\"lastWatched\":\"2026-10-01T00:00:00Z\"}}]}";
    g_fake_now = 1700000000000LL;
    util_set_clock_fn(fake_clock);

    Stremio *st = stremio_new(loop, work);
    ItemsRes a = {0};
    stremio_library_continue(st, on_items_cb, &a);
    spin_until(loop, &a.done, 3000);
    CHECK(cJSON_GetArraySize(a.items) == 1, "a list to keep");
    cJSON_Delete(a.items);

    g_fake_now += 61000;
    m->datastore_json = "{\"result\":{\"odd\":true}}";
    ItemsRes b = {0};
    stremio_library_continue(st, on_items_cb, &b);
    spin_until(loop, &b.done, 3000);
    CHECK(b.done && b.error[0] && cJSON_GetArraySize(b.items) == 1, "the last list stays, and it's said why ('%s')", b.error);
    cJSON_Delete(b.items);

    util_set_clock_fn(NULL);
    stremio_free(st);
}

/* 12. what waits on an answer when Stremio is freed hears back once, as cancelled */
static void test_12_free_calls_back(Loop *loop, WorkPool *work, MockApi *m)
{
    tests_run++;
    reset_cfg();
    memset(m, 0, sizeof *m);
    write_signed_in("key");

    Stremio *st = stremio_new(loop, work);
    m->hold_path = "/api/datastoreGet";
    ItemsRes ir = {0};
    stremio_continue_watching(st, NULL, on_items_cb, &ir);
    CHECK(reached(loop, m), "asked");
    KnownRes kr = {0};
    stremio_known(st, NULL, "tt1", on_known_cb, &kr); /* (a second request, on its way) */
    stremio_free(st);
    int64_t end = monotonic_ms() + 3000;
    while ((!ir.done || !kr.done) && monotonic_ms() < end) loop_step(loop, 10);
    CHECK(ir.done && strcmp(ir.error, "cancelled") == 0 && ir.items == NULL, "cancelled (got '%s')", ir.error);
    CHECK(kr.done && kr.item == NULL, "known too");
    release(m, "{\"result\":[]}"); /* (nobody's waiting) */
    run_for(loop, 30);
}

/* 13. config.json can't be written: a login says so, and an approved code is asked about again until it can be kept */
static void test_13_not_saved(Loop *loop, WorkPool *work, MockApi *m)
{
    tests_run++;
    reset_cfg();
    memset(m, 0, sizeof *m);
    char in_the_way[400]; /* a folder with its temporary file's name */
    snprintf(in_the_way, sizeof in_the_way, "%s/config.json.%ld.tmp", g_cfg_dir, (long)getpid());
    mkdir_p(in_the_way, 0755);

    Stremio *st = stremio_new(loop, work);
    LoginRes lr = {0};
    stremio_login(st, "user@example.com", "secret", on_login_cb, &lr);
    spin_until(loop, &lr.done, 3000);
    CHECK(lr.done && !lr.ok && !strcmp(lr.error, CONFIG_NOT_WRITTEN), "why it isn't signed in: %s", lr.error);

    stremio_set_link_poll_ms(st, 20);
    StatusRes sr = {0};
    stremio_start_link(st, on_status_cb, &sr);
    spin_until(loop, &sr.done, 3000);
    cJSON_Delete(sr.status);
    int64_t end = monotonic_ms() + 3000;
    while (m->link_read_hits < 2 && monotonic_ms() < end) loop_step(loop, 10);
    cJSON *now = stremio_status_json(st);
    CHECK(m->link_read_hits >= 2 && cJSON_IsFalse(cJSON_GetObjectItemCaseSensitive(now, "connected")) &&
          cJSON_IsObject(cJSON_GetObjectItemCaseSensitive(now, "pending")), "not signed in, its code still on show");
    cJSON_Delete(now);

    rm_rf(in_the_way);
    end = monotonic_ms() + 3000;
    while (!stremio_is_connected(st) && monotonic_ms() < end) loop_step(loop, 10);
    CHECK(stremio_is_connected(st), "signed in once it can be written");
    stremio_free(st);
}

int main(void)
{
    char tmpl[] = "/tmp/homeplus-stremio-cfg-XXXXXX";
    char *dir = mkdtemp(tmpl);
    if (!dir) {
        perror("mkdtemp");
        return 1;
    }
    snprintf(g_cfg_dir, sizeof g_cfg_dir, "%s", dir);

    Loop *loop = loop_new();
    WorkPool *work = work_pool_new(loop, 2);
    MockApi mock = {0};
    HttpServer *srv = http_server_start(loop, "127.0.0.1", 0, mock_handler, &mock);
    CHECK(srv != NULL, "mock http server started");

    int port = http_server_port(srv);
    char base[64];
    snprintf(base, sizeof base, "http://127.0.0.1:%d", port);
    setenv("HOMEPLUS_STREMIO_API", base, 1);
    setenv("HOMEPLUS_STREMIO_LINK", base, 1);
    setenv("HOMEPLUS_TRAKT_API", base, 1);

    test_01_parse_video_id();
    test_02_to_item();
    test_02a_numbers_as_texts();
    test_02b_deep_link_encoding();
    test_03_continue_from_lib();
    test_04_merge_continue();
    test_05_link_code_and_i18n(loop, work, &mock);
    test_06_login_and_signout(loop, work, &mock);
    test_07_continue_merge_cache_and_known(loop, work, &mock, port);
    setenv("HOMEPLUS_STREMIO_API", base, 1);
    test_08_signed_out_at_once(loop, work, &mock);
    test_09_signed_out_while_code_asked(loop, work, &mock);
    test_10_list_for_the_account_before(loop, work, &mock);
    test_11_not_a_list(loop, work, &mock);
    test_12_free_calls_back(loop, work, &mock);
    test_13_not_saved(loop, work, &mock);

    http_server_stop(srv);
    work_pool_free(work);
    loop_free(loop);
    http_client_global_cleanup();
    rm_rf(g_cfg_dir);

    printf("stremio_test: %d tests, %d failures\n", tests_run, failures);
    return failures ? 1 : 0;
}

/* Unit tests for service/src/trakt.c
 * Sign-in and sign-out, refresh, the cache, 401 and errors, and toItem. */
#include "trakt.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "cJSON.h"
#include "http_client.h"
#include "http_server.h"
#include "js.h"
#include "loop.h"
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
    char path[256];
    char query[256];
    char body[2048];
    char auth[256];
    char api_key[256];
    char api_ver[32];
} Hit;

typedef struct {
    Hit hits[64];
    int nhits;

    int device_code_status;
    int device_poll_pending_count; /* return 400 this many times before 200 */
    int device_poll_terminal_status; /* if non-zero (e.g. 410), return this immediately */
    int token_refresh_status;      /* 0 -> 200 */
    int playback_status;           /* 0 -> 200 */
    int playback_cut;              /* 1 -> cut connection halfway */
    int strict;                    /* 1 -> a refresh token works once, and ends the token it came with */
    int renewed;                   /* how often a strict one has been asked for new tokens */
    const char *playback_json;

    /* A request to hold_path is kept unanswered until release() */
    const char *hold_path;
    HttpReq *held;
} MockTrakt;

static void held_gone(HttpReq *req, void *ctx)
{
    MockTrakt *m = ctx;
    if (m->held == req) m->held = NULL;
}

static void mock_trakt_handler(HttpReq *req, void *ctx)
{
    MockTrakt *m = ctx;
    const char *path = http_req_path(req);
    const char *query = http_req_query(req);
    const char *body = http_req_body(req, NULL);
    const char *auth = http_req_header(req, "Authorization");
    const char *key = http_req_header(req, "trakt-api-key");
    const char *ver = http_req_header(req, "trakt-api-version");

    if (m->nhits < 64) {
        Hit *h = &m->hits[m->nhits++];
        snprintf(h->path, sizeof h->path, "%s", path ? path : "");
        snprintf(h->query, sizeof h->query, "%s", query ? query : "");
        snprintf(h->body, sizeof h->body, "%s", body ? body : "");
        snprintf(h->auth, sizeof h->auth, "%s", auth ? auth : "");
        snprintf(h->api_key, sizeof h->api_key, "%s", key ? key : "");
        snprintf(h->api_ver, sizeof h->api_ver, "%s", ver ? ver : "");
    }

    if (m->hold_path && !m->held && strcmp(path, m->hold_path) == 0) {
        m->held = req;
        http_req_hold(req, held_gone, m);
        return;
    }

    if (strcmp(path, "/oauth/device/code") == 0) {
        if (m->device_code_status && m->device_code_status != 200) {
            http_reply_json_str(req, m->device_code_status, "{\"error\":\"bad\"}");
            return;
        }
        http_reply_json_str(req, 200,
                            "{\"device_code\":\"device-code\",\"user_code\":\"ABCD1234\","
                            "\"verification_url\":\"https://trakt.tv/activate\","
                            "\"expires_in\":600,\"interval\":0.01}");
        return;
    }

    if (strcmp(path, "/oauth/device/token") == 0) {
        if (m->device_poll_terminal_status) {
            http_reply_empty(req, m->device_poll_terminal_status);
            return;
        }
        if (m->device_poll_pending_count > 0) {
            m->device_poll_pending_count--;
            http_reply_empty(req, 400);
            return;
        }
        http_reply_json_str(req, 200,
                            "{\"access_token\":\"access\",\"refresh_token\":\"refresh\",\"expires_in\":86400}");
        return;
    }

    if (strcmp(path, "/oauth/token") == 0) {
        if (m->token_refresh_status && m->token_refresh_status != 200) {
            http_reply_empty(req, m->token_refresh_status);
            return;
        }
        if (m->strict && m->renewed++) {
            http_reply_empty(req, 400);
            return;
        }
        http_reply_json_str(req, 200,
                            "{\"access_token\":\"access-next\",\"refresh_token\":\"refresh-next\",\"expires_in\":86400}");
        return;
    }

    if (strcmp(path, "/sync/playback") == 0) {
        if (m->playback_cut) {
            http_reply_begin(req, 200, "application/json", NULL, 100);
            http_reply_write(req, "[{\"type\":", 9);
            http_reply_abort(req);
            return;
        }
        if (m->playback_status && m->playback_status != 200) {
            http_reply_empty(req, m->playback_status);
            return;
        }
        if (m->strict && m->renewed && strcmp(auth ? auth : "", "Bearer access-next") != 0) {
            http_reply_empty(req, 401);
            return;
        }
        http_reply_json_str(req, 200, m->playback_json ? m->playback_json : "[]");
        return;
    }

    http_reply_empty(req, 404);
}

static int count_hits(const MockTrakt *m, const char *path)
{
    int n = 0;
    for (int i = 0; i < m->nhits; i++) n += strcmp(m->hits[i].path, path) == 0;
    return n;
}

static const Hit *find_hit(const MockTrakt *m, int from, const char *path)
{
    for (int i = from; i < m->nhits; i++) {
        if (strcmp(m->hits[i].path, path) == 0) return &m->hits[i];
    }
    return NULL;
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

static cJSON *set_up(Trakt *t, const char *id, const char *secret)
{
    LangProblem *err = NULL;
    cJSON *status = trakt_setup(t, id, secret, &err);
    CHECK(status && !err, "set up");
    problem_free(err);
    return status;
}

static cJSON *signed_out(Trakt *t)
{
    LangProblem *err = NULL;
    cJSON *status = trakt_disconnect(t, &err);
    CHECK(status && !err, "signed out");
    problem_free(err);
    return status;
}

/* From now on (or no longer) config.json can't be written: a folder has its temporary file's name */
static void lock_cfg(int on)
{
    char in_the_way[400];
    snprintf(in_the_way, sizeof in_the_way, "%s/config.json.%ld.tmp", g_cfg_dir, (long)getpid());
    if (on) mkdir_p(in_the_way, 0755);
    else rm_rf(in_the_way);
}

/* config.json is written anew each time: another file, then, by the same name */
static ino_t cfg_inode(void)
{
    char file[400];
    struct stat st;
    snprintf(file, sizeof file, "%s/config.json", g_cfg_dir);
    return stat(file, &st) == 0 ? st.st_ino : 0;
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
    cJSON *items;
    char error[256];
} PlayRes;

static void on_playback_cb(const cJSON *items, const char *err, void *ctx)
{
    PlayRes *r = ctx;
    r->done = 1;
    if (items) r->items = cJSON_Duplicate(items, 1);
    snprintf(r->error, sizeof r->error, "%s", err ? err : "");
}

static void spin_until(Loop *loop, int *flag, int max_ms)
{
    int64_t end = monotonic_ms() + max_ms;
    while (!*flag && monotonic_ms() < end) {
        loop_step(loop, 20);
    }
}

/* 1. Client ID alone signs in (with 400 pending poll) and refreshes without Client Secret */
static void test_01_public_client_signin_and_refresh(Loop *loop, WorkPool *work, MockTrakt *m)
{
    tests_run++;
    reset_cfg();
    m->nhits = 0;
    m->device_code_status = 0;
    m->device_poll_pending_count = 1;
    m->device_poll_terminal_status = 0;
    m->token_refresh_status = 0;
    m->playback_status = 0;
    m->playback_cut = 0;
    m->playback_json = "[]";

    Trakt *t = trakt_new(loop, work);
    cJSON *s0 = set_up(t, "  public-id  ", "");
    CHECK(cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(s0, "configured")), "configured=true");
    CHECK(cJSON_IsFalse(cJSON_GetObjectItemCaseSensitive(s0, "connected")), "connected=false");
    cJSON_Delete(s0);

    StatusRes sr = {0};
    trakt_start_device(t, on_status_cb, &sr);
    spin_until(loop, &sr.done, 3000);
    CHECK(sr.done && sr.error[0] == '\0' && sr.status != NULL, "startDevice ok (err='%s')", sr.error);
    const cJSON *pend = cJSON_GetObjectItemCaseSensitive(sr.status, "pending");
    CHECK(pend && strcmp(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(pend, "code")), "ABCD1234") == 0,
          "pending user code ABCD1234");
    cJSON_Delete(sr.status);

    /* Wait for background poll to finish */
    int64_t end = monotonic_ms() + 2000;
    while (!trakt_is_connected(t) && monotonic_ms() < end) loop_step(loop, 20);
    CHECK(trakt_is_connected(t), "device sign-in completed");

    const Hit *dt = find_hit(m, 0, "/oauth/device/token");
    CHECK(dt != NULL, "hit /oauth/device/token");
    if (dt) {
        cJSON *b = cJSON_Parse(dt->body);
        CHECK(strcmp(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(b, "code")), "device-code") == 0, "code");
        CHECK(strcmp(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(b, "client_id")), "public-id") == 0, "client_id");
        CHECK(cJSON_GetObjectItemCaseSensitive(b, "client_secret") == NULL, "no client_secret for public app");
        CHECK(cJSON_GetArraySize(b) == 2, "and nothing else in device/token");
        cJSON_Delete(b);
    }

    /* Expire token to trigger refresh */
    cJSON *cfg = config_read();
    cJSON_DeleteItemFromObjectCaseSensitive(cfg, "traktExpires");
    cJSON_AddNumberToObject(cfg, "traktExpires", 0);
    config_write(cfg);
    cJSON_Delete(cfg);

    PlayRes pr = {0};
    trakt_playback(t, on_playback_cb, &pr);
    spin_until(loop, &pr.done, 3000);
    CHECK(pr.done && pr.error[0] == '\0' && cJSON_IsArray(pr.items) && cJSON_GetArraySize(pr.items) == 0,
          "playback ok (err='%s')", pr.error);
    cJSON_Delete(pr.items);

    const Hit *rt = find_hit(m, 0, "/oauth/token");
    CHECK(rt != NULL, "hit /oauth/token");
    if (rt) {
        cJSON *b = cJSON_Parse(rt->body);
        CHECK(strcmp(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(b, "refresh_token")), "refresh") == 0, "refresh_token");
        CHECK(strcmp(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(b, "client_id")), "public-id") == 0, "client_id");
        CHECK(strcmp(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(b, "redirect_uri")), "http://localhost") == 0, "localhost redirect");
        CHECK(strcmp(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(b, "grant_type")), "refresh_token") == 0, "grant_type");
        CHECK(cJSON_GetObjectItemCaseSensitive(b, "client_secret") == NULL, "no client_secret on refresh");
        CHECK(cJSON_GetArraySize(b) == 4, "and nothing else on refresh");
        cJSON_Delete(b);
    }

    const Hit *pb = find_hit(m, 0, "/sync/playback");
    CHECK(pb != NULL && strcmp(pb->query, "extended=full&limit=20") == 0, "playback query");
    CHECK(pb != NULL && strcmp(pb->auth, "Bearer access-next") == 0, "uses refreshed bearer token");
    CHECK(pb != NULL && strcmp(pb->api_key, "public-id") == 0 && strcmp(pb->api_ver, "2") == 0, "trakt headers");

    cfg = config_read();
    CHECK(strcmp(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(cfg, "traktRefresh")), "refresh-next") == 0,
          "saved traktRefresh=refresh-next");
    cJSON_Delete(cfg);

    trakt_free(t);
}

/* 2. Older app keeps Client Secret and OOB redirect_uri */
static void test_02_legacy_secret_and_oob(Loop *loop, WorkPool *work, MockTrakt *m)
{
    tests_run++;
    reset_cfg();
    m->nhits = 0;
    m->device_poll_pending_count = 0;
    m->device_poll_terminal_status = 0;
    m->token_refresh_status = 0;
    m->playback_status = 0;
    m->playback_cut = 0;
    m->playback_json = "[]";

    char id[301], secret[301]; /* (as long as whoever pasted them made them: sent whole) */
    memset(id, 'i', 300);
    memset(secret, 's', 300);
    id[300] = secret[300] = '\0';
    Trakt *t = trakt_new(loop, work);
    cJSON_Delete(set_up(t, id, secret));

    StatusRes sr = {0};
    trakt_start_device(t, on_status_cb, &sr);
    spin_until(loop, &sr.done, 3000);
    CHECK(sr.done && sr.error[0] == '\0', "startDevice ok");
    const cJSON *pend = cJSON_GetObjectItemCaseSensitive(sr.status, "pending");
    const char *user_code = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(pend, "code"));
    CHECK(user_code && strcmp(user_code, "ABCD1234") == 0, "pending user code ABCD1234");
    cJSON_Delete(sr.status);

    int64_t end = monotonic_ms() + 2000;
    while (!trakt_is_connected(t) && monotonic_ms() < end) loop_step(loop, 20);
    CHECK(trakt_is_connected(t), "legacy app signed in");

    const Hit *dt = find_hit(m, 0, "/oauth/device/token");
    CHECK(dt != NULL, "hit /oauth/device/token");
    if (dt) {
        cJSON *b = cJSON_Parse(dt->body);
        cJSON *want = cJSON_Parse("{\"code\":\"device-code\"}");
        cJSON_AddStringToObject(want, "client_id", id);
        cJSON_AddStringToObject(want, "client_secret", secret);
        CHECK(cJSON_Compare(b, want, 1), "the client_secret too in device/token, and nothing else: %s", dt->body);
        cJSON_Delete(want);
        cJSON_Delete(b);
    }

    cJSON *cfg = config_read();
    cJSON_DeleteItemFromObjectCaseSensitive(cfg, "traktExpires");
    cJSON_AddNumberToObject(cfg, "traktExpires", 0);
    config_write(cfg);
    cJSON_Delete(cfg);

    PlayRes pr = {0};
    trakt_playback(t, on_playback_cb, &pr);
    spin_until(loop, &pr.done, 3000);
    CHECK(pr.done && pr.error[0] == '\0', "playback ok");
    cJSON_Delete(pr.items);

    const Hit *rt = find_hit(m, 0, "/oauth/token");
    CHECK(rt != NULL, "hit /oauth/token");
    if (rt) {
        cJSON *b = cJSON_Parse(rt->body);
        cJSON *want = cJSON_Parse("{\"refresh_token\":\"refresh\",\"grant_type\":\"refresh_token\","
                                  "\"redirect_uri\":\"urn:ietf:wg:oauth:2.0:oob\"}");
        cJSON_AddStringToObject(want, "client_id", id);
        cJSON_AddStringToObject(want, "client_secret", secret);
        CHECK(cJSON_Compare(b, want, 1), "client_secret and the OOB redirect_uri on refresh: %s", rt->body);
        cJSON_Delete(want);
        cJSON_Delete(b);
    }

    trakt_free(t);
}

/* 3. trakt_to_item conversion + HOMEPLUS_METAHUB override */
static void test_03_to_item_and_metahub(void)
{
    tests_run++;
    setenv("HOMEPLUS_METAHUB", "https://meta.example.test/", 1);

    cJSON *ep_raw = cJSON_Parse(
        "{\"type\":\"episode\",\"progress\":40.5,\"paused_at\":\"2026-10-20T12:00:00Z\","
        "\"show\":{\"title\":\"Breaking Bad\",\"ids\":{\"imdb\":\"tt0903747\",\"trakt\":1388}},"
        "\"episode\":{\"season\":2,\"number\":5,\"runtime\":50}}");
    cJSON *ep = trakt_to_item(ep_raw);
    cJSON_Delete(ep_raw);
    CHECK(ep != NULL, "episode converted");
    if (ep) {
        CHECK(strcmp(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(ep, "id")), "tt0903747") == 0, "ep id");
        CHECK(strcmp(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(ep, "source")), "trakt") == 0, "source");
        CHECK(strcmp(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(ep, "type")), "series") == 0, "type=series");
        CHECK(strcmp(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(ep, "name")), "Breaking Bad") == 0, "name");
        CHECK(strcmp(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(ep, "background")), "https://meta.example.test/background/large/tt0903747/img") == 0, "bg");
        CHECK(strcmp(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(ep, "thumbnail")), "https://meta.example.test/background/medium/tt0903747/img") == 0, "thumb");
        CHECK(strcmp(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(ep, "logo")), "https://meta.example.test/logo/medium/tt0903747/img") == 0, "logo");
        CHECK((int)cJSON_GetNumberValue(cJSON_GetObjectItemCaseSensitive(ep, "season")) == 2, "season=2");
        CHECK((int)cJSON_GetNumberValue(cJSON_GetObjectItemCaseSensitive(ep, "episode")) == 5, "episode=5");
        CHECK(fabs(cJSON_GetNumberValue(cJSON_GetObjectItemCaseSensitive(ep, "progress")) - 0.405) < 1e-6, "progress");
        CHECK((int)cJSON_GetNumberValue(cJSON_GetObjectItemCaseSensitive(ep, "remainingMin")) == 30, "remainingMin=30");
        CHECK((int)cJSON_GetNumberValue(cJSON_GetObjectItemCaseSensitive(ep, "position")) == 1215, "position=1215");
        CHECK(strcmp(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(ep, "videoId")), "tt0903747:2:5") == 0, "videoId");
        CHECK(strcmp(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(ep, "deepLink")), "stremio:///detail/series/tt0903747/tt0903747:2:5") == 0, "deepLink");
        cJSON_Delete(ep);
    }

    /* Movie without IMDb id -> trakt-<id>, empty artwork & deepLink */
    cJSON *mv_raw = cJSON_Parse(
        "{\"type\":\"movie\",\"progress\":99.5,\"paused_at\":\"2026-10-19T10:00:00Z\","
        "\"movie\":{\"title\":\"Indie Film\",\"runtime\":100,\"ids\":{\"trakt\":4242}}}");
    cJSON *mv = trakt_to_item(mv_raw);
    cJSON_Delete(mv_raw);
    CHECK(mv != NULL, "movie converted");
    if (mv) {
        CHECK(strcmp(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(mv, "id")), "trakt-4242") == 0, "trakt-4242 id");
        CHECK(strcmp(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(mv, "type")), "movie") == 0, "type=movie");
        CHECK(strcmp(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(mv, "background")), "") == 0, "empty bg");
        CHECK(strcmp(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(mv, "deepLink")), "") == 0, "empty deepLink");
        CHECK((int)cJSON_GetNumberValue(cJSON_GetObjectItemCaseSensitive(mv, "remainingMin")) == 1, "remainingMin clamped >= 1");
        cJSON_Delete(mv);
    }

    /* Numbers as texts, which JavaScript counted with too */
    cJSON *tx_raw = cJSON_Parse(
        "{\"type\":\"episode\",\"progress\":\"50\",\"show\":{\"title\":\"Show\",\"ids\":{\"imdb\":\"tt0000001\"}},"
        "\"episode\":{\"season\":\"2\",\"number\":\"5\",\"runtime\":\"40\"}}");
    cJSON *tx = trakt_to_item(tx_raw);
    cJSON_Delete(tx_raw);
    CHECK(!strcmp(js_str(tx, "videoId"), "tt0000001:2:5") && js_int(tx, "remainingMin") == 20 && js_int(tx, "position") == 1200,
          "%s, %d min left from %d s", js_str(tx, "videoId"), (int)js_int(tx, "remainingMin"), (int)js_int(tx, "position"));
    cJSON_Delete(tx);

    cJSON *bad = cJSON_Parse("{\"type\":\"movie\"}");
    CHECK(trakt_to_item(bad) == NULL, "invalid entry returns NULL");
    cJSON_Delete(bad);

    unsetenv("HOMEPLUS_METAHUB");
}

/* 4. Playback 60s cache, stale fallback on 500, 401 auto-disconnect, truncated reply */
static void test_04_cache_stale_401_and_cut(Loop *loop, WorkPool *work, MockTrakt *m)
{
    tests_run++;
    reset_cfg();
    g_fake_now = 1700000000000LL;
    util_set_clock_fn(fake_clock);

    cJSON *cfg = cJSON_CreateObject();
    cJSON_AddStringToObject(cfg, "traktClientId", "cid");
    cJSON_AddStringToObject(cfg, "traktAccess", "tok");
    cJSON_AddStringToObject(cfg, "traktRefresh", "ref");
    cJSON_AddNumberToObject(cfg, "traktExpires", (double)(g_fake_now + 86400000LL));
    config_write(cfg);
    cJSON_Delete(cfg);

    m->nhits = 0;
    m->playback_status = 200;
    m->playback_cut = 0;
    m->playback_json =
        "[{\"type\":\"movie\",\"progress\":50,\"paused_at\":\"2026-10-20T09:00:00Z\","
        "\"movie\":{\"title\":\"Dune\",\"runtime\":150,\"ids\":{\"imdb\":\"tt1160419\",\"trakt\":1}}}]";

    Trakt *t = trakt_new(loop, work);

    /* First fetch populates cache */
    PlayRes r1 = {0};
    trakt_playback(t, on_playback_cb, &r1);
    spin_until(loop, &r1.done, 3000);
    CHECK(r1.done && r1.error[0] == '\0' && cJSON_GetArraySize(r1.items) == 1, "fetched 1 item");
    CHECK(m->nhits == 1, "1 HTTP request");
    cJSON_Delete(r1.items);

    /* Within 60s -> served from cache without HTTP hit */
    g_fake_now += 30000;
    PlayRes r2 = {0};
    trakt_playback(t, on_playback_cb, &r2);
    CHECK(r2.done && cJSON_GetArraySize(r2.items) == 1 && m->nhits == 1, "served from 60s cache");
    cJSON_Delete(r2.items);

    /* After 60s + server 500 -> the last list, and why it isn't a new one */
    g_fake_now += 40000;
    m->playback_status = 500;
    PlayRes r3 = {0};
    trakt_playback(t, on_playback_cb, &r3);
    spin_until(loop, &r3.done, 3000);
    CHECK(r3.done && strstr(r3.error, "500") && cJSON_GetArraySize(r3.items) == 1, "the last list on 500, and why ('%s')", r3.error);
    CHECK(m->nhits == 2, "attempted refresh");
    cJSON_Delete(r3.items);

    /* Which is still old: the next question goes to Trakt */
    m->playback_status = 200;
    PlayRes r3b = {0};
    trakt_playback(t, on_playback_cb, &r3b);
    spin_until(loop, &r3b.done, 3000);
    CHECK(r3b.done && r3b.error[0] == '\0' && cJSON_GetArraySize(r3b.items) == 1 && m->nhits == 3, "asked again at once");
    cJSON_Delete(r3b.items);

    /* After 60s + 401 -> auto-disconnects & returns [] */
    g_fake_now += 65000;
    m->playback_status = 401;
    PlayRes r4 = {0};
    trakt_playback(t, on_playback_cb, &r4);
    spin_until(loop, &r4.done, 3000);
    CHECK(r4.done && r4.error[0] == '\0' && cJSON_GetArraySize(r4.items) == 0, "401 returns empty list");
    CHECK(!trakt_is_connected(t), "401 cleared saved token");
    cJSON_Delete(r4.items);

    /* Truncated connection without cache -> returns error promptly */
    cfg = config_read();
    cJSON_AddStringToObject(cfg, "traktAccess", "tok2");
    cJSON_AddNumberToObject(cfg, "traktExpires", (double)(g_fake_now + 86400000LL));
    config_write(cfg);
    cJSON_Delete(cfg);

    m->playback_status = 0;
    m->playback_cut = 1;
    PlayRes r5 = {0};
    trakt_playback(t, on_playback_cb, &r5);
    spin_until(loop, &r5.done, 3000);
    CHECK(r5.done && r5.error[0] != '\0' && r5.items == NULL, "cut reply fails cleanly (err='%s')", r5.error);

    util_set_clock_fn(NULL);
    trakt_free(t);
}

/* 5. Device flow error cases: unconfigured, non-200 code, terminal 410 poll, refresh 500 fallback */
static void test_05_errors_and_terminal_poll(Loop *loop, WorkPool *work, MockTrakt *m)
{
    tests_run++;
    reset_cfg();
    m->nhits = 0;
    m->device_code_status = 0;
    m->device_poll_pending_count = 0;
    m->device_poll_terminal_status = 0;
    m->token_refresh_status = 0;
    m->playback_status = 0;
    m->playback_cut = 0;

    Trakt *t = trakt_new(loop, work);

    /* Unconfigured startDevice */
    StatusRes sr0 = {0};
    trakt_start_device(t, on_status_cb, &sr0);
    CHECK(sr0.done && strstr(sr0.error, "not set up") != NULL, "unconfigured error");

    /* Non-200 /oauth/device/code */
    cJSON_Delete(set_up(t, "cid", ""));
    m->device_code_status = 503;
    StatusRes sr1 = {0};
    trakt_start_device(t, on_status_cb, &sr1);
    spin_until(loop, &sr1.done, 3000);
    CHECK(sr1.done && strstr(sr1.error, "503") != NULL, "503 device code error (got '%s')", sr1.error);

    /* Terminal 410 poll clears pending */
    m->device_code_status = 200;
    m->device_poll_terminal_status = 410;
    StatusRes sr2 = {0};
    trakt_start_device(t, on_status_cb, &sr2);
    spin_until(loop, &sr2.done, 3000);
    CHECK(sr2.done && sr2.error[0] == '\0', "device code issued");
    cJSON_Delete(sr2.status);

    int64_t end = monotonic_ms() + 1500;
    int cleared = 0;
    while (monotonic_ms() < end) {
        loop_step(loop, 20);
        cJSON *st = trakt_status_json(t);
        int is_null = cJSON_IsNull(cJSON_GetObjectItemCaseSensitive(st, "pending"));
        cJSON_Delete(st);
        if (is_null) { cleared = 1; break; }
    }
    CHECK(cleared, "410 expired clears pending");

    /* Refresh 500 falls back to old access token */
    cJSON *cfg = config_read();
    cJSON_AddStringToObject(cfg, "traktAccess", "old-access");
    cJSON_AddStringToObject(cfg, "traktRefresh", "old-ref");
    cJSON_AddNumberToObject(cfg, "traktExpires", 0);
    config_write(cfg);
    cJSON_Delete(cfg);

    m->nhits = 0;
    m->token_refresh_status = 500;
    m->playback_status = 200;
    m->playback_json = "[]";
    PlayRes pr = {0};
    trakt_playback(t, on_playback_cb, &pr);
    spin_until(loop, &pr.done, 3000);
    CHECK(pr.done && pr.error[0] == '\0', "falls back to old access token on refresh 500");
    cJSON_Delete(pr.items);
    const Hit *pb = find_hit(m, 0, "/sync/playback");
    CHECK(pb != NULL && strcmp(pb->auth, "Bearer old-access") == 0, "used old access token");

    trakt_free(t);
}

/* Until a request waits at m->hold_path */
static int reached(Loop *loop, MockTrakt *m)
{
    int64_t end = monotonic_ms() + 5000;
    while (!m->held && monotonic_ms() < end) loop_step(loop, 10);
    return m->held != NULL;
}

/* What the held request would have been answered */
static void release(MockTrakt *m)
{
    HttpReq *req = m->held;
    m->held = NULL;
    m->hold_path = NULL;
    if (req) mock_trakt_handler(req, m);
}

static void run_for(Loop *loop, int ms)
{
    int64_t end = monotonic_ms() + ms;
    while (monotonic_ms() < end) loop_step(loop, 10);
}

/* Signed in, its token good for a day */
static void write_signed_in(void)
{
    cJSON *cfg = cJSON_CreateObject();
    cJSON_AddStringToObject(cfg, "traktClientId", "id");
    cJSON_AddStringToObject(cfg, "traktAccess", "tok");
    cJSON_AddStringToObject(cfg, "traktRefresh", "ref");
    cJSON_AddNumberToObject(cfg, "traktExpires", (double)(clock_now_ms() + 86400000LL));
    config_write(cfg);
    cJSON_Delete(cfg);
}

/* ...or due for a new one */
static void write_signed_in_due(void)
{
    write_signed_in();
    cJSON *cfg = config_read();
    cJSON_ReplaceItemInObjectCaseSensitive(cfg, "traktExpires", cJSON_CreateNumber(0));
    config_write(cfg);
    cJSON_Delete(cfg);
}

static int cfg_has(const char *key)
{
    cJSON *cfg = config_read();
    int has = cJSON_GetObjectItemCaseSensitive(cfg, key) != NULL;
    cJSON_Delete(cfg);
    return has;
}

/* 6. signed out while Trakt is asked whether the code was approved, it stays signed out */
static void test_06_signed_out_while_approval_asked(Loop *loop, WorkPool *work, MockTrakt *m)
{
    tests_run++;
    reset_cfg();
    memset(m, 0, sizeof *m);

    Trakt *t = trakt_new(loop, work);
    cJSON_Delete(set_up(t, "id", ""));
    m->hold_path = "/oauth/device/token";
    StatusRes sr = {0};
    trakt_start_device(t, on_status_cb, &sr);
    spin_until(loop, &sr.done, 3000);
    cJSON_Delete(sr.status);
    CHECK(reached(loop, m), "asked whether it was approved");

    cJSON *out = signed_out(t);
    CHECK(cJSON_IsNull(cJSON_GetObjectItemCaseSensitive(out, "pending")), "the code is gone");
    cJSON_Delete(out);
    release(m);
    run_for(loop, 100);
    CHECK(!trakt_is_connected(t), "stays signed out");
    CHECK(!cfg_has("traktAccess"), "nothing of it was kept");
    int hits = m->nhits;
    run_for(loop, 100);
    CHECK(m->nhits == hits, "and the code isn't asked about again");
    trakt_free(t);
}

/* 7. signed out while its sign-in is renewed, the new one isn't kept */
static void test_07_signed_out_while_renewed(Loop *loop, WorkPool *work, MockTrakt *m)
{
    tests_run++;
    reset_cfg();
    memset(m, 0, sizeof *m);
    write_signed_in_due();

    Trakt *t = trakt_new(loop, work);
    m->hold_path = "/oauth/token";
    PlayRes pr = {0};
    trakt_playback(t, on_playback_cb, &pr);
    CHECK(reached(loop, m), "renewing");
    cJSON_Delete(signed_out(t));
    release(m);
    spin_until(loop, &pr.done, 3000);
    CHECK(pr.done && !pr.error[0] && cJSON_GetArraySize(pr.items) == 0, "[]");
    cJSON_Delete(pr.items);
    CHECK(!trakt_is_connected(t), "stays signed out");
    CHECK(!cfg_has("traktAccess") && !cfg_has("traktRefresh"), "the new tokens aren't kept");
    trakt_free(t);
}

/* 8. a list that arrives after signing out isn't kept, nor shown */
static void test_08_list_after_sign_out(Loop *loop, WorkPool *work, MockTrakt *m)
{
    tests_run++;
    reset_cfg();
    memset(m, 0, sizeof *m);
    write_signed_in();
    m->playback_json =
        "[{\"type\":\"movie\",\"progress\":40,\"paused_at\":\"2026-10-20T10:00:00Z\","
        "\"movie\":{\"title\":\"Film\",\"runtime\":100,\"ids\":{\"imdb\":\"tt0000001\",\"trakt\":1}}}]";

    Trakt *t = trakt_new(loop, work);
    m->hold_path = "/sync/playback";
    PlayRes pr = {0};
    trakt_playback(t, on_playback_cb, &pr);
    CHECK(reached(loop, m), "Trakt is still answering");
    cJSON_Delete(signed_out(t));
    release(m);
    spin_until(loop, &pr.done, 3000);
    CHECK(pr.done && !pr.error[0] && cJSON_GetArraySize(pr.items) == 0, "nothing shown");
    cJSON_Delete(pr.items);

    PlayRes again = {0};
    trakt_playback(t, on_playback_cb, &again);
    spin_until(loop, &again.done, 3000);
    CHECK(again.done && cJSON_GetArraySize(again.items) == 0, "signed out: nothing of that account's");
    cJSON_Delete(again.items);
    trakt_free(t);
}

static const char ONE_FILM[] =
    "[{\"type\":\"movie\",\"progress\":40,\"paused_at\":\"2026-10-20T10:00:00Z\","
    "\"movie\":{\"title\":\"Film\",\"runtime\":100,\"ids\":{\"imdb\":\"tt0000001\",\"trakt\":1}}}]";

/* 9. asked for again while the sign-in is renewed: one renewal, whose list everyone gets. (Two would each use the same
 * refresh token, which works once: the second would be turned down, and would sign out of the first's.) */
static void test_09_asked_again_while_renewed(Loop *loop, WorkPool *work, MockTrakt *m)
{
    tests_run++;
    reset_cfg();
    memset(m, 0, sizeof *m);
    write_signed_in_due();
    m->strict = 1;
    m->playback_json = ONE_FILM;

    Trakt *t = trakt_new(loop, work);
    m->hold_path = "/oauth/token";
    PlayRes r[3] = {{0}};
    trakt_playback(t, on_playback_cb, &r[0]);
    CHECK(reached(loop, m), "renewing");
    trakt_playback(t, on_playback_cb, &r[1]);
    run_for(loop, 50);
    release(m);
    trakt_playback(t, on_playback_cb, &r[2]);
    for (int i = 0; i < 3; i++) {
        spin_until(loop, &r[i].done, 3000);
        CHECK(r[i].done && !r[i].error[0] && cJSON_GetArraySize(r[i].items) == 1, "asker %d has the list: %s", i, r[i].error);
        cJSON_Delete(r[i].items);
    }
    CHECK(m->renewed == 1, "one renewal, not %d", m->renewed);
    cJSON *cfg = config_read();
    const char *access = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(cfg, "traktAccess"));
    CHECK(access && !strcmp(access, "access-next"), "still signed in: %s", access ? access : "no");
    cJSON_Delete(cfg);
    trakt_free(t);
}

/* ...but another sign-in's request isn't the first's to answer, and nobody waits for ever for one that's called off */
static void test_10_askers_of_two_sign_ins(Loop *loop, WorkPool *work, MockTrakt *m)
{
    tests_run++;
    reset_cfg();
    memset(m, 0, sizeof *m);
    write_signed_in();
    m->playback_json = ONE_FILM;

    Trakt *t = trakt_new(loop, work);
    m->hold_path = "/sync/playback";
    PlayRes before = {0}, after = {0};
    trakt_playback(t, on_playback_cb, &before);
    CHECK(reached(loop, m), "Trakt is still answering");
    cJSON_Delete(signed_out(t));
    write_signed_in(); /* (in again, as another) */
    trakt_playback(t, on_playback_cb, &after);
    spin_until(loop, &after.done, 3000);
    CHECK(after.done && cJSON_GetArraySize(after.items) == 1, "its own list");
    cJSON_Delete(after.items);
    CHECK(!before.done, "while the one before still waits");
    release(m);
    spin_until(loop, &before.done, 3000);
    CHECK(before.done && cJSON_GetArraySize(before.items) == 0, "for nothing: that sign-in is over");
    cJSON_Delete(before.items);

    cJSON_Delete(signed_out(t));
    write_signed_in();
    m->hold_path = "/sync/playback";
    PlayRes r[2] = {{0}};
    for (int i = 0; i < 2; i++) trakt_playback(t, on_playback_cb, &r[i]);
    CHECK(reached(loop, m), "asked again");
    trakt_free(t);
    for (int i = 0; i < 2; i++) {
        spin_until(loop, &r[i].done, 3000);
        CHECK(r[i].done && !strcmp(r[i].error, "cancelled"), "asker %d hears it's off: %s", i, r[i].error);
    }
    release(m);
}

/* 11. config.json can't be written: that's what is said, and what was there stays */
static void test_11_not_saved(Loop *loop, WorkPool *work, MockTrakt *m)
{
    tests_run++;
    reset_cfg();
    memset(m, 0, sizeof *m);
    m->playback_json = ONE_FILM;
    write_signed_in();
    Trakt *t = trakt_new(loop, work);

    lock_cfg(1);
    LangProblem *err = NULL;
    CHECK(!trakt_setup(t, "another", "", &err) && err && !strcmp(problem_message(err), CONFIG_NOT_WRITTEN), "its keys");
    problem_free(err);
    err = NULL;
    CHECK(!trakt_disconnect(t, &err) && err && !strcmp(problem_message(err), CONFIG_NOT_WRITTEN), "a sign-out");
    problem_free(err);
    CHECK(trakt_is_connected(t), "still signed in");

    /* turned down by Trakt, but it can't be signed out of */
    m->playback_status = 401;
    PlayRes pr = {0};
    trakt_playback(t, on_playback_cb, &pr);
    spin_until(loop, &pr.done, 3000);
    CHECK(pr.done && !pr.items && !strcmp(pr.error, CONFIG_NOT_WRITTEN), "a refused token: %s", pr.error);

    /* A renewal: Trakt takes a refresh token once, so it isn't asked while its answer couldn't be kept, or the sign-in
     * would be lost with it */
    lock_cfg(0);
    write_signed_in_due();
    lock_cfg(1);
    m->playback_status = 0;
    m->strict = 1;
    pr = (PlayRes){0};
    trakt_playback(t, on_playback_cb, &pr);
    spin_until(loop, &pr.done, 3000);
    CHECK(pr.done && !pr.items && !strcmp(pr.error, CONFIG_NOT_WRITTEN), "new tokens: %s", pr.error);
    CHECK(m->renewed == 0, "which it wasn't asked for");
    lock_cfg(0);
    pr = (PlayRes){0};
    trakt_playback(t, on_playback_cb, &pr);
    spin_until(loop, &pr.done, 3000);
    CHECK(pr.done && cJSON_GetArraySize(pr.items) == 1 && m->renewed == 1, "renewed once it can be written: %s", pr.error);
    CHECK(trakt_is_connected(t), "and still signed in");
    cJSON_Delete(pr.items);

    /* ...and when it can't be written only as Trakt answers */
    write_signed_in_due();
    m->renewed = 0;
    m->hold_path = "/oauth/token";
    trakt_free(t);
    t = trakt_new(loop, work);
    pr = (PlayRes){0};
    trakt_playback(t, on_playback_cb, &pr);
    CHECK(reached(loop, m), "renewing");
    lock_cfg(1);
    release(m);
    spin_until(loop, &pr.done, 3000);
    CHECK(pr.done && !pr.items && !strcmp(pr.error, CONFIG_NOT_WRITTEN), "its answer: %s", pr.error);

    /* A sign-in: a code's tokens are given once too, so they wait until they can be saved */
    lock_cfg(0);
    cJSON_Delete(signed_out(t));
    StatusRes sr = {0};
    m->device_poll_pending_count = 3;
    trakt_start_device(t, on_status_cb, &sr);
    spin_until(loop, &sr.done, 3000);
    cJSON_Delete(sr.status);
    ino_t was = cfg_inode();
    while (m->device_poll_pending_count) loop_step(loop, 10);
    CHECK(cfg_inode() == was, "nothing is written while Trakt is asked");
    lock_cfg(1);
    run_for(loop, 100);
    cJSON *now = trakt_status_json(t);
    CHECK(count_hits(m, "/oauth/device/token") == 4 && cJSON_IsObject(cJSON_GetObjectItemCaseSensitive(now, "pending")),
          "approved the fourth time, it isn't asked again, and the code is still on show");
    cJSON_Delete(now);
    lock_cfg(0);
    int64_t end = monotonic_ms() + 3000;
    while (!trakt_is_connected(t) && monotonic_ms() < end) loop_step(loop, 10);
    CHECK(trakt_is_connected(t) && count_hits(m, "/oauth/device/token") == 4, "signed in once it can be written");
    trakt_free(t);
}

int main(void)
{
    char tmpl[] = "/tmp/homeplus-trakt-cfg-XXXXXX";
    char *dir = mkdtemp(tmpl);
    if (!dir) {
        perror("mkdtemp");
        return 1;
    }
    snprintf(g_cfg_dir, sizeof g_cfg_dir, "%s", dir);

    Loop *loop = loop_new();
    WorkPool *work = work_pool_new(loop, 2);
    MockTrakt mock = {0};
    HttpServer *srv = http_server_start(loop, "127.0.0.1", 0, mock_trakt_handler, &mock);
    CHECK(srv != NULL, "mock trakt http server started");

    char base[64];
    snprintf(base, sizeof base, "http://127.0.0.1:%d", http_server_port(srv));
    setenv("HOMEPLUS_TRAKT_API", base, 1);

    test_01_public_client_signin_and_refresh(loop, work, &mock);
    test_02_legacy_secret_and_oob(loop, work, &mock);
    test_03_to_item_and_metahub();
    test_04_cache_stale_401_and_cut(loop, work, &mock);
    test_05_errors_and_terminal_poll(loop, work, &mock);
    test_06_signed_out_while_approval_asked(loop, work, &mock);
    test_07_signed_out_while_renewed(loop, work, &mock);
    test_08_list_after_sign_out(loop, work, &mock);
    test_09_asked_again_while_renewed(loop, work, &mock);
    test_10_askers_of_two_sign_ins(loop, work, &mock);
    test_11_not_saved(loop, work, &mock);

    http_server_stop(srv);
    work_pool_free(work);
    loop_free(loop);
    http_client_global_cleanup();
    rm_rf(g_cfg_dir);

    printf("trakt_test: %d tests, %d failures\n", tests_run, failures);
    return failures ? 1 : 0;
}

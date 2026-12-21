/* Unit tests for service/src/plex.c — ports ALL 7 cases from test/plex.test.js
 * plus owned/local/remote/relay ranking, PIN 404 expiry, clearLogo '?', and teardown. */
#include "http_server.h"
#include "loop.h"
#include "plex.h"
#include "util.h"
#include "work.h"

#include <math.h>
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

static const char *jstr(const cJSON *obj, const char *key)
{
    const cJSON *it = obj ? cJSON_GetObjectItemCaseSensitive(obj, key) : NULL;
    return (cJSON_IsString(it) && it->valuestring) ? it->valuestring : "";
}

static int jbool(const cJSON *obj, const char *key)
{
    const cJSON *it = obj ? cJSON_GetObjectItemCaseSensitive(obj, key) : NULL;
    return cJSON_IsTrue(it) ? 1 : 0;
}

static double jnum(const cJSON *obj, const char *key)
{
    const cJSON *it = obj ? cJSON_GetObjectItemCaseSensitive(obj, key) : NULL;
    return cJSON_IsNumber(it) ? it->valuedouble : 0.0;
}

/* ------------------------------------------------------------------ stand-in Plex server */

static const char EPISODE_JSON[] =
    "{\"ratingKey\":\"101\",\"type\":\"episode\",\"title\":\"North Wind\",\"grandparentTitle\":\"Glass City\","
    "\"parentIndex\":3,\"index\":2,\"viewOffset\":900000,\"duration\":2700000,"
    "\"thumb\":\"/library/metadata/101/thumb\",\"grandparentArt\":\"/library/metadata/100/art\","
    "\"lastViewedAt\":1760990000,\"Image\":[{\"type\":\"clearLogo\",\"url\":\"/library/metadata/100/clearLogo/1\"}]}";

static const char MOVIE_JSON[] =
    "{\"ratingKey\":\"202\",\"type\":\"movie\",\"title\":\"Paper Planes\","
    "\"viewOffset\":1800000,\"duration\":7200000,"
    "\"thumb\":\"/library/metadata/202/thumb\",\"art\":\"/library/metadata/202/art\"}";

static const char NO_ART_JSON[] =
    "{\"ratingKey\":\"303\",\"type\":\"episode\",\"title\":\"Calm\",\"grandparentTitle\":\"Still Water\","
    "\"parentIndex\":1,\"index\":1,\"viewOffset\":300000,\"duration\":1800000,"
    "\"thumb\":\"/library/metadata/303/thumb\"}";

typedef struct {
    char base[64];
    char dead_url[64];
    int approved;
    int pin_404;
    int down;
    int expired;
    int old_server;
    int no_art;
    int rank_test;

    int identity_hits;
    char identity_order[16][64];
    int identity_order_n;
} PlexMode;

static void plex_mock_handler(HttpReq *req, void *ctx)
{
    PlexMode *m = ctx;
    const char *p = http_req_path(req);
    const char *method = http_req_method(req);

    if (strcmp(p, "/api/v2/pins") == 0 && strcmp(method, "POST") == 0) {
        char buf[256];
        snprintf(buf, sizeof buf, "{\"id\":42,\"code\":\"ABCD\",\"qr\":\"%s/qr.png\",\"expiresIn\":900}", m->base);
        http_reply_json_str(req, 201, buf);
        return;
    }
    if (strcmp(p, "/api/v2/pins/42") == 0) {
        if (m->pin_404) {
            http_reply_json_str(req, 404, "{}");
            return;
        }
        http_reply_json_str(req, 200, m->approved ? "{\"authToken\":\"acct\"}" : "{\"authToken\":null}");
        return;
    }
    if (strcmp(p, "/api/v2/resources") == 0) {
        char buf[4096];
        if (m->rank_test) {
            snprintf(buf, sizeof buf,
                     "[{\"name\":\"PlayerOnly\",\"provides\":\"player\",\"owned\":true,\"accessToken\":\"p\","
                     "\"connections\":[{\"uri\":\"%s/player\",\"local\":true}]},"
                     "{\"name\":\"Friend\",\"provides\":\"server\",\"owned\":false,\"accessToken\":\"f\","
                     "\"connections\":[{\"uri\":\"%s/friend\",\"local\":true}]},"
                     "{\"name\":\"Mine\",\"provides\":\"server,player\",\"owned\":true,\"accessToken\":\"srv\","
                     "\"connections\":[{\"uri\":\"%s/relay\",\"local\":false,\"relay\":true},"
                     "{\"uri\":\"%s/remote\",\"local\":false,\"relay\":false},"
                     "{\"uri\":\"%s/local\",\"local\":true,\"relay\":false}]}]",
                     m->base, m->base, m->base, m->base, m->base);
        } else {
            snprintf(buf, sizeof buf,
                     "[{\"name\":\"Friend\",\"provides\":\"server\",\"owned\":false,\"accessToken\":\"f\","
                     "\"connections\":[{\"uri\":\"%s/friend\",\"local\":true}]},"
                     "{\"name\":\"Mine\",\"provides\":\"server,player\",\"owned\":true,\"accessToken\":\"srv\","
                     "\"connections\":[{\"uri\":\"%s\",\"local\":true},{\"uri\":\"%s/mine\",\"local\":false}]}]",
                     m->base, m->dead_url, m->base);
        }
        http_reply_json_str(req, 200, buf);
        return;
    }
    if (strcmp(p, "/api/v2/user") == 0) {
        http_reply_json_str(req, 200, "{\"username\":\"ann\"}");
        return;
    }
    if (strlen(p) >= 9 && strcmp(p + strlen(p) - 9, "/identity") == 0) {
        m->identity_hits++;
        if (m->identity_order_n < 16) {
            snprintf(m->identity_order[m->identity_order_n++], 64, "%s", p);
        }
        if (m->rank_test) {
            /* Fail local & remote so relay is tried third in exact local->remote->relay order */
            if (strcmp(p, "/relay/identity") == 0) http_reply_json_str(req, 200, "{\"MediaContainer\":{}}");
            else http_reply_json_str(req, 503, "{}");
            return;
        }
        if (strcmp(p, "/mine/identity") == 0 || strcmp(p, "/friend/identity") == 0) {
            http_reply_json_str(req, 200, "{\"MediaContainer\":{}}");
            return;
        }
        http_reply_empty(req, 404);
        return;
    }

    if (m->down) {
        http_reply_json_str(req, 500, "{}");
        return;
    }
    const char *tok = http_req_header(req, "X-Plex-Token");
    if (m->expired || !tok || strcmp(tok, "srv") != 0) {
        http_reply_json_str(req, 401, "{}");
        return;
    }
    if (strcmp(p, "/mine/hubs/continueWatching") == 0) {
        if (m->old_server) {
            http_reply_json_str(req, 404, "{}");
            return;
        }
        char buf[4096];
        if (m->no_art) {
            snprintf(buf, sizeof buf, "{\"MediaContainer\":{\"Hub\":[{\"Metadata\":[%s]}]}}", NO_ART_JSON);
        } else {
            snprintf(buf, sizeof buf, "{\"MediaContainer\":{\"Hub\":[{\"Metadata\":[%s,%s]}]}}", EPISODE_JSON, MOVIE_JSON);
        }
        http_reply_json_str(req, 200, buf);
        return;
    }
    if (strcmp(p, "/mine/library/onDeck") == 0) {
        char buf[2048];
        snprintf(buf, sizeof buf, "{\"MediaContainer\":{\"Metadata\":[%s]}}", EPISODE_JSON);
        http_reply_json_str(req, 200, buf);
        return;
    }
    http_reply_empty(req, 404);
}

/* ------------------------------------------------------------------ store & helpers */

typedef struct {
    cJSON *cfg;
    char logs[64][512];
    int nlogs;
} Store;

static cJSON *st_read(void *ctx)
{
    Store *s = ctx;
    return s->cfg ? cJSON_Duplicate(s->cfg, 1) : cJSON_CreateObject();
}

static int st_write(const cJSON *cfg, void *ctx)
{
    Store *s = ctx;
    cJSON_Delete(s->cfg);
    s->cfg = cJSON_Duplicate(cfg, 1);
    return 0;
}

static void st_log(const char *line, void *ctx)
{
    Store *s = ctx;
    if (s->nlogs < 64) snprintf(s->logs[s->nlogs++], sizeof s->logs[0], "%s", line);
}

static MediaHooks st_hooks(Store *s)
{
    MediaHooks h = { .read_config = st_read, .write_config = st_write, .log_fn = st_log, .version = "test", .ctx = s };
    return h;
}

static cJSON *signed_in_cfg(const char *base)
{
    cJSON *cfg = cJSON_CreateObject();
    cJSON_AddStringToObject(cfg, "plexClient", "client1");
    cJSON *px = cJSON_CreateObject();
    char url[128];
    snprintf(url, sizeof url, "%s/mine", base);
    cJSON_AddStringToObject(px, "token", "acct");
    cJSON_AddStringToObject(px, "user", "ann");
    cJSON_AddStringToObject(px, "url", url);
    cJSON_AddStringToObject(px, "server", "Mine");
    cJSON_AddStringToObject(px, "serverToken", "srv");
    cJSON_AddItemToObject(cfg, "plex", px);
    return cfg;
}

static int64_t g_fake_now;
static int64_t fake_clock(void) { return g_fake_now; }

typedef struct {
    int done;
    cJSON *items;
    char err[256];
} ItemsRes;

static void on_items(Loop *loop, cJSON *items, const char *err, void *ctx)
{
    (void)loop;
    ItemsRes *r = ctx;
    r->done = 1;
    r->items = items;
    snprintf(r->err, sizeof r->err, "%s", err ? err : "");
}

static ItemsRes sync_items(Loop *loop, Plex *p)
{
    ItemsRes r = { 0 };
    CHECK(plex_items(p, on_items, &r) == 0, "plex_items");
    int64_t dl = monotonic_ms() + 5000;
    while (!r.done && monotonic_ms() < dl) loop_step(loop, 20);
    CHECK(r.done == 1, "plex_items done");
    return r;
}

typedef struct {
    int done;
    cJSON *status;
    char err[256];
} StatusRes;

static void on_status(Loop *loop, cJSON *status, const char *err, void *ctx)
{
    (void)loop;
    StatusRes *r = ctx;
    r->done = 1;
    r->status = status;
    snprintf(r->err, sizeof r->err, "%s", err ? err : "");
}

static StatusRes sync_start_link(Loop *loop, Plex *p)
{
    StatusRes r = { 0 };
    CHECK(plex_start_link(p, on_status, &r) == 0, "plex_start_link");
    int64_t dl = monotonic_ms() + 5000;
    while (!r.done && monotonic_ms() < dl) loop_step(loop, 20);
    CHECK(r.done == 1, "plex_start_link done");
    return r;
}

static void reset_mode(PlexMode *m, const char *base, const char *dead_url)
{
    memset(m, 0, sizeof *m);
    snprintf(m->base, sizeof m->base, "%s", base);
    snprintf(m->dead_url, sizeof m->dead_url, "%s", dead_url);
}

int main(void)
{
    Loop *loop = loop_new();
    WorkPool *work = work_pool_new(loop, 4);

    /* Create and immediately close a dead server to obtain an unused loopback port */
    HttpServer *dead = http_server_start(loop, "127.0.0.1", 0, plex_mock_handler, NULL);
    CHECK(dead != NULL, "dead server");
    char dead_url[64];
    snprintf(dead_url, sizeof dead_url, "http://127.0.0.1:%d", http_server_port(dead));
    http_server_stop(dead);

    PlexMode mode;
    memset(&mode, 0, sizeof mode);
    HttpServer *srv = http_server_start(loop, "127.0.0.1", 0, plex_mock_handler, &mode);
    CHECK(srv != NULL, "mock plex server");
    char base[64];
    snprintf(base, sizeof base, "http://127.0.0.1:%d", http_server_port(srv));

    setenv("HOMEPLUS_PLEX_TV", base, 1);
    setenv("HOMEPLUS_PLEX_CLIENTS", base, 1);
    unsetenv("HOMEPLUS_PLEX_STRICT");

    /* 1. the server's Continue Watching, pictures through its transcoder, and the clear logo */
    {
        reset_mode(&mode, base, dead_url);
        Store st = { .cfg = signed_in_cfg(base) };
        MediaHooks h = st_hooks(&st);
        Plex *px = plex_new(loop, work, &h);
        ItemsRes r = sync_items(loop, px);
        CHECK(!r.err[0] && cJSON_GetArraySize(r.items) == 2, "1: 2 items");
        const cJSON *ep = cJSON_GetArrayItem(r.items, 0);
        const cJSON *mv = cJSON_GetArrayItem(r.items, 1);
        CHECK(strcmp(jstr(ep, "type"), "series") == 0 && strcmp(jstr(ep, "name"), "Glass City") == 0, "1: ep meta");
        CHECK((int)jnum(ep, "season") == 3 && (int)jnum(ep, "episode") == 2, "1: s3e2");
        CHECK(fabs(jnum(ep, "progress") - (1.0 / 3.0)) < 1e-9, "1: progress");
        CHECK((int)jnum(ep, "remainingMin") == 30, "1: remainingMin");
        char want[512];
        snprintf(want, sizeof want,
                 "%s/mine/photo/:/transcode?width=1920&height=1080&minSize=1&upscale=1&url=%%2Flibrary%%2Fmetadata%%2F100%%2Fart&X-Plex-Token=srv",
                 base);
        CHECK(strcmp(jstr(ep, "background"), want) == 0, "1: ep bg '%s'", jstr(ep, "background"));
        snprintf(want, sizeof want, "%s/mine/library/metadata/100/clearLogo/1?X-Plex-Token=srv", base);
        CHECK(strcmp(jstr(ep, "logo"), want) == 0, "1: ep clearLogo '%s'", jstr(ep, "logo"));
        CHECK(strcmp(jstr(ep, "lastWatched"), "2025-10-20T19:53:20.000Z") == 0,
              "1: lastWatched '%s'", jstr(ep, "lastWatched"));
        CHECK(strcmp(jstr(mv, "type"), "movie") == 0 && (int)jnum(mv, "remainingMin") == 90 &&
              jstr(mv, "logo")[0] == '\0', "1: movie");
        cJSON_Delete(r.items);
        plex_free(px);
        cJSON_Delete(st.cfg);
    }

    /* 2. items without backdrop art still request a 1080p hero image from their thumb */
    {
        reset_mode(&mode, base, dead_url);
        mode.no_art = 1;
        Store st = { .cfg = signed_in_cfg(base) };
        MediaHooks h = st_hooks(&st);
        Plex *px = plex_new(loop, work, &h);
        ItemsRes r = sync_items(loop, px);
        CHECK(!r.err[0] && cJSON_GetArraySize(r.items) == 1, "2: 1 item");
        const cJSON *ep = cJSON_GetArrayItem(r.items, 0);
        char want[512];
        snprintf(want, sizeof want,
                 "%s/mine/photo/:/transcode?width=1920&height=1080&minSize=1&upscale=1&url=%%2Flibrary%%2Fmetadata%%2F303%%2Fthumb&X-Plex-Token=srv",
                 base);
        CHECK(strcmp(jstr(ep, "background"), want) == 0, "2: thumb 1080p fallback '%s'", jstr(ep, "background"));
        cJSON_Delete(r.items);
        plex_free(px);
        cJSON_Delete(st.cfg);
    }

    /* 3. older servers use On Deck */
    {
        reset_mode(&mode, base, dead_url);
        mode.old_server = 1;
        Store st = { .cfg = signed_in_cfg(base) };
        MediaHooks h = st_hooks(&st);
        Plex *px = plex_new(loop, work, &h);
        ItemsRes r = sync_items(loop, px);
        CHECK(!r.err[0] && cJSON_GetArraySize(r.items) == 1 &&
              strcmp(jstr(cJSON_GetArrayItem(r.items, 0), "id"), "101") == 0, "3: onDeck");
        cJSON_Delete(r.items);
        plex_free(px);
        cJSON_Delete(st.cfg);
    }

    /* 4. a rejected token signs out */
    {
        reset_mode(&mode, base, dead_url);
        mode.expired = 1;
        Store st = { .cfg = signed_in_cfg(base) };
        MediaHooks h = st_hooks(&st);
        Plex *px = plex_new(loop, work, &h);
        ItemsRes r = sync_items(loop, px);
        CHECK(!r.err[0] && cJSON_GetArraySize(r.items) == 0, "4: []");
        CHECK(cJSON_GetObjectItemCaseSensitive(st.cfg, "plex") == NULL, "4: cfg.plex removed");
        cJSON_Delete(r.items);
        plex_free(px);
        cJSON_Delete(st.cfg);
    }

    /* 5. a failed refresh keeps the last list */
    {
        reset_mode(&mode, base, dead_url);
        Store st = { .cfg = signed_in_cfg(base) };
        MediaHooks h = st_hooks(&st);
        Plex *px = plex_new(loop, work, &h);
        g_fake_now = 7000000LL;
        util_set_clock_fn(fake_clock);
        ItemsRes first = sync_items(loop, px);
        g_fake_now += 61 * 1000LL;
        mode.down = 1;
        ItemsRes second = sync_items(loop, px);
        CHECK(!second.err[0] && cJSON_Compare(first.items, second.items, 1), "5: stale kept");
        cJSON_Delete(first.items);
        cJSON_Delete(second.items);
        util_set_clock_fn(NULL);
        plex_free(px);
        cJSON_Delete(st.cfg);
    }

    /* 6. sign-in with a PIN picks your own server, at the first address that answers */
    {
        reset_mode(&mode, base, dead_url);
        Store st = { .cfg = cJSON_CreateObject() };
        cJSON_AddStringToObject(st.cfg, "plexClient", "client1");
        MediaHooks h = st_hooks(&st);
        Plex *px = plex_new(loop, work, &h);
        plex_set_link_poll_ms(px, 30);

        StatusRes r = sync_start_link(loop, px);
        CHECK(!r.err[0] && r.status != NULL, "6: startLink ok");
        const cJSON *pend = cJSON_GetObjectItemCaseSensitive(r.status, "pending");
        char want_qr[128];
        snprintf(want_qr, sizeof want_qr, "%s/qr.png", base);
        CHECK(strcmp(jstr(pend, "code"), "ABCD") == 0 &&
              strcmp(jstr(pend, "url"), "plex.tv/link") == 0 &&
              strcmp(jstr(pend, "qr"), want_qr) == 0, "6: pending fields");
        cJSON_Delete(r.status);

        mode.approved = 1;
        int64_t dl = monotonic_ms() + 4000;
        int connected = 0;
        while (monotonic_ms() < dl) {
            loop_step(loop, 15);
            cJSON *s = plex_status(px);
            connected = jbool(s, "connected");
            cJSON_Delete(s);
            if (connected) break;
        }
        CHECK(connected == 1, "6: connected");
        const cJSON *saved = cJSON_GetObjectItemCaseSensitive(st.cfg, "plex");
        char want_url[128];
        snprintf(want_url, sizeof want_url, "%s/mine", base);
        CHECK(strcmp(jstr(saved, "token"), "acct") == 0 &&
              strcmp(jstr(saved, "user"), "ann") == 0 &&
              strcmp(jstr(saved, "url"), want_url) == 0 &&
              strcmp(jstr(saved, "server"), "Mine") == 0 &&
              strcmp(jstr(saved, "serverToken"), "srv") == 0, "6: saved plex account");
        plex_free(px);
        cJSON_Delete(st.cfg);
    }

    /* 7. server discovery rejects loopback URIs to prevent SSRF and token leaks */
    {
        reset_mode(&mode, base, dead_url);
        setenv("HOMEPLUS_PLEX_STRICT", "1", 1);
        int before_hits = mode.identity_hits;
        Store st = { .cfg = cJSON_CreateObject() };
        cJSON_AddStringToObject(st.cfg, "plexClient", "client1");
        MediaHooks h = st_hooks(&st);
        Plex *px = plex_new(loop, work, &h);
        plex_set_link_poll_ms(px, 30);

        CHECK(plex_valid_server_uri(px, "http://127.0.0.1:32400") == 0, "7: loopback rejected");
        CHECK(plex_valid_server_uri(px, "http://192.168.1.5:32400") == 1, "7: lan accepted");

        StatusRes r = sync_start_link(loop, px);
        cJSON_Delete(r.status);
        mode.approved = 1;
        int64_t dl = monotonic_ms() + 4000;
        int done_err = 0;
        while (monotonic_ms() < dl) {
            loop_step(loop, 15);
            cJSON *s = plex_status(px);
            done_err = cJSON_IsNull(cJSON_GetObjectItemCaseSensitive(s, "pending")) &&
                       jstr(s, "error")[0] != '\0';
            cJSON_Delete(s);
            if (done_err) break;
        }
        CHECK(done_err == 1, "7: discovery finished with error");
        CHECK(cJSON_GetObjectItemCaseSensitive(st.cfg, "plex") == NULL, "7: loopback not connected");
        CHECK(mode.identity_hits == before_hits, "7: loopback /identity never probed (%d vs %d)",
              mode.identity_hits, before_hits);
        plex_free(px);
        cJSON_Delete(st.cfg);
        unsetenv("HOMEPLUS_PLEX_STRICT");
    }

    /* 8 (extra): local -> remote -> relay ranking order & provides="player" skipped */
    {
        reset_mode(&mode, base, dead_url);
        mode.rank_test = 1;
        Store st = { .cfg = cJSON_CreateObject() };
        cJSON_AddStringToObject(st.cfg, "plexClient", "client1");
        MediaHooks h = st_hooks(&st);
        Plex *px = plex_new(loop, work, &h);
        plex_set_link_poll_ms(px, 20);
        StatusRes r = sync_start_link(loop, px);
        cJSON_Delete(r.status);
        mode.approved = 1;
        int64_t dl = monotonic_ms() + 4000;
        int connected = 0;
        while (monotonic_ms() < dl) {
            loop_step(loop, 15);
            cJSON *s = plex_status(px);
            connected = jbool(s, "connected");
            cJSON_Delete(s);
            if (connected) break;
        }
        CHECK(connected == 1, "8: connected via relay fallback");
        CHECK(mode.identity_order_n == 3 &&
              strcmp(mode.identity_order[0], "/local/identity") == 0 &&
              strcmp(mode.identity_order[1], "/remote/identity") == 0 &&
              strcmp(mode.identity_order[2], "/relay/identity") == 0,
              "8: exact probe order local->remote->relay (got %d: %s, %s, %s)",
              mode.identity_order_n, mode.identity_order[0], mode.identity_order[1], mode.identity_order[2]);
        plex_free(px);
        cJSON_Delete(st.cfg);
    }

    /* 9 (extra): PIN 404 expiry sets error & stops polling */
    {
        reset_mode(&mode, base, dead_url);
        mode.pin_404 = 1;
        Store st = { .cfg = cJSON_CreateObject() };
        MediaHooks h = st_hooks(&st);
        Plex *px = plex_new(loop, work, &h);
        plex_set_link_poll_ms(px, 20);
        StatusRes r = sync_start_link(loop, px);
        cJSON_Delete(r.status);
        int64_t dl = monotonic_ms() + 2000;
        int expired = 0;
        while (monotonic_ms() < dl) {
            loop_step(loop, 15);
            cJSON *s = plex_status(px);
            expired = cJSON_IsNull(cJSON_GetObjectItemCaseSensitive(s, "pending")) &&
                      strstr(jstr(s, "error"), "expired") != NULL;
            cJSON_Delete(s);
            if (expired) break;
        }
        CHECK(expired == 1, "9: PIN 404 sets expired error");
        plex_free(px);
        cJSON_Delete(st.cfg);
    }

    unsetenv("HOMEPLUS_PLEX_TV");
    unsetenv("HOMEPLUS_PLEX_CLIENTS");
    http_server_stop(srv);
    work_pool_free(work);
    loop_free(loop);
    http_client_global_cleanup();

    if (failures) {
        printf("plex_test: %d failure(s)\n", failures);
        return 1;
    }
    printf("plex_test: ok\n");
    return 0;
}

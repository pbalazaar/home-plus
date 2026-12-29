/* Unit tests for service/src/media_server.c (UDP discovery, URL validation,
 * MediaBrowser headers, Resume+NextUp merge & 16-item cap, 60s cache, 401 forget,
 * toItem fallbacks, known(), signOut(), and mid-flight teardown safety). */
#include "http_server.h"
#include "lang.h"
#include "loop.h"
#include "media_server.h"
#include "util.h"
#include "work.h"

#include <arpa/inet.h>
#include <math.h>
#include <netinet/in.h>
#include <poll.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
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

/* ------------------------------------------------------------------ in-memory store & clock */

typedef struct {
    cJSON *cfg;
    char logs[64][512];
    int nlogs;
} MemStore;

static cJSON *store_read(void *ctx)
{
    MemStore *s = ctx;
    return s->cfg ? cJSON_Duplicate(s->cfg, 1) : cJSON_CreateObject();
}

static int store_write(const cJSON *cfg, void *ctx)
{
    MemStore *s = ctx;
    cJSON_Delete(s->cfg);
    s->cfg = cJSON_Duplicate(cfg, 1);
    return 0;
}

static void store_log(const char *line, void *ctx)
{
    MemStore *s = ctx;
    if (s->nlogs < 64) {
        snprintf(s->logs[s->nlogs++], sizeof s->logs[0], "%s", line);
    }
}

static MediaHooks make_hooks(MemStore *s)
{
    MediaHooks h;
    memset(&h, 0, sizeof h);
    h.read_config = store_read;
    h.write_config = store_write;
    h.log_fn = store_log;
    h.version = "test";
    h.ctx = s;
    return h;
}

static int64_t g_fake_now;
static int64_t fake_clock(void) { return g_fake_now; }

/* ------------------------------------------------------------------ real UDP responder */

typedef struct {
    int fd;
    int port;
    char got_payload[128];
    int got_packet;
    int many; /* answers as this many servers instead */
} UdpResponder;

static void *udp_responder_thread(void *arg)
{
    UdpResponder *u = arg;
    struct pollfd pfd = { .fd = u->fd, .events = POLLIN };
    if (poll(&pfd, 1, 2000) > 0 && (pfd.revents & POLLIN)) {
        struct sockaddr_in peer;
        socklen_t plen = sizeof peer;
        ssize_t n = recvfrom(u->fd, u->got_payload, sizeof u->got_payload - 1, 0,
                             (struct sockaddr *)&peer, &plen);
        if (n > 0) {
            u->got_payload[n] = '\0';
            u->got_packet = 1;
            const char *replies[] = {
                "not json at all",
                "{\"Id\":\"tv\",\"Address\":\"http://127.0.0.1:8096\",\"Name\":\"This TV\"}",
                "{\"Id\":\"tv6\",\"Address\":\"http://[::ffff:127.0.0.1]:8096\",\"Name\":\"Mapped\"}",
                "{\"Id\":\"ftp\",\"Address\":\"ftp://192.168.1.21\",\"Name\":\"FTP\"}",
                "{\"Id\":\"a\",\"Address\":\"http://192.168.1.20:8096///\",\"Name\":\"Den\"}",
                "{\"Id\":\"a\",\"Address\":\"http://192.168.1.20:8096/\",\"Name\":\"Den Updated\"}",
                "{\"Address\":\"https://192.168.1.30:8920/\"}"
            };
            for (size_t i = 0; !u->many && i < sizeof replies / sizeof replies[0]; i++) {
                (void)sendto(u->fd, replies[i], strlen(replies[i]), 0,
                             (struct sockaddr *)&peer, plen);
            }
            for (int i = 0; i < u->many; i++) {
                char reply[128];
                int len = snprintf(reply, sizeof reply, "{\"Id\":\"s%d\",\"Address\":\"http://192.168.1.40:%d\"}", i, 8000 + i);
                (void)sendto(u->fd, reply, (size_t)len, 0, (struct sockaddr *)&peer, plen);
            }
        }
    }
    return NULL;
}

typedef struct {
    int done;
    int count;
    MediaDiscovered items[8];
} DiscoverRes;

static void on_discover(Loop *loop, const MediaDiscovered *servers, int count, void *ctx)
{
    (void)loop;
    DiscoverRes *r = ctx;
    r->done = 1;
    r->count = count;
    for (int i = 0; i < count && i < 8; i++) r->items[i] = servers[i];
}

static void test_udp_discovery_loopback(int many)
{
    Loop *loop = loop_new();
    WorkPool *work = work_pool_new(loop, 2);
    MemStore st = { .cfg = cJSON_CreateObject() };
    static const char *const routes[] = { "/UserItems/Resume?userId=%s&" };

    int ufd = socket(AF_INET, SOCK_DGRAM, 0);
    CHECK(ufd >= 0, "udp socket");
    struct sockaddr_in sa;
    memset(&sa, 0, sizeof sa);
    sa.sin_family = AF_INET;
    sa.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    sa.sin_port = 0;
    CHECK(bind(ufd, (struct sockaddr *)&sa, sizeof sa) == 0, "udp bind");
    socklen_t slen = sizeof sa;
    CHECK(getsockname(ufd, (struct sockaddr *)&sa, &slen) == 0, "getsockname");

    UdpResponder resp;
    memset(&resp, 0, sizeof resp);
    resp.fd = ufd;
    resp.many = many;
    resp.port = ntohs(sa.sin_port);
    pthread_t th;
    CHECK(pthread_create(&th, NULL, udp_responder_thread, &resp) == 0, "udp thread");

    MediaServerOpts opts = {
        .loop = loop, .work = work,
        .id = "jellyfin", .name = "Jellyfin", .api = "",
        .resume_route_fmts = routes, .resume_route_count = 1,
        .hooks = make_hooks(&st)
    };
    MediaServer *ms = media_server_new(&opts);
    media_server_set_discover_target(ms, "127.0.0.1", resp.port, 150);

    DiscoverRes dr = { 0 };
    CHECK(media_server_discover(ms, 0, on_discover, &dr) == 0, "discover start");
    int64_t deadline = monotonic_ms() + 3000;
    while (!dr.done && monotonic_ms() < deadline) loop_step(loop, 20);

    pthread_join(th, NULL);
    close(ufd);

    CHECK(resp.got_packet == 1, "responder received packet");
    CHECK(strcmp(resp.got_payload, "who is JellyfinServer?") == 0,
          "payload='%s'", resp.got_payload);
    CHECK(dr.done == 1, "discover callback ran");
    CHECK(dr.count == (many ? 32 : 2), "the valid servers, and no more than 32 (got %d)", dr.count);
    if (many) {
        CHECK(!strcmp(dr.items[0].id, "s0") && !strcmp(dr.items[7].id, "s7"), "the first ones");
    } else if (dr.count >= 2) {
        CHECK(strcmp(dr.items[0].id, "a") == 0, "first id");
        CHECK(strcmp(dr.items[0].url, "http://192.168.1.20:8096") == 0, "first url '%s'", dr.items[0].url);
        CHECK(strcmp(dr.items[0].name, "Den Updated") == 0, "dedup updated name '%s'", dr.items[0].name);
        CHECK(strcmp(dr.items[1].url, "https://192.168.1.30:8920") == 0, "second url '%s'", dr.items[1].url);
        CHECK(strcmp(dr.items[1].name, "Jellyfin") == 0, "default name fallback '%s'", dr.items[1].name);
    }

    media_server_free(ms);
    cJSON_Delete(st.cfg);
    work_pool_free(work);
    loop_free(loop);
}

/* ------------------------------------------------------------------ pure helpers */

static void test_url_and_auth_helpers(void)
{
    CHECK(media_server_on_network("http://192.168.1.10:8096") == 1, "lan http ok");
    CHECK(media_server_on_network("https://media.example.com") == 1, "https ok");
    CHECK(media_server_on_network("http://127.0.0.1:8096") == 0, "127 rejected");
    CHECK(media_server_on_network("http://localhost:8096") == 0, "localhost rejected");
    CHECK(media_server_on_network("http://[::1]:8096") == 0, "::1 rejected");
    CHECK(media_server_on_network("http://[::ffff:127.0.0.1]:8096") == 0, "mapped 127 rejected");
    CHECK(media_server_on_network("http://0.0.0.0:8096") == 0, "0.0.0.0 rejected");
    CHECK(media_server_on_network("ftp://192.168.1.10") == 0, "ftp rejected");
    CHECK(media_server_on_network("not a url") == 0, "garbage rejected");

    char out[256];
    LangProblem *err = NULL;
    CHECK(media_server_address("  HTTP://Host:8096///  ", out, sizeof out, &err) == 0 && !err, "valid http");
    CHECK(strcmp(out, "http://Host:8096") == 0, "normalized '%s'", out);

    CHECK(media_server_address("HTTPS://jf.example.com/sub/", out, sizeof out, &err) == 0 && !err, "valid https");
    CHECK(strcmp(out, "https://jf.example.com/sub") == 0, "normalized https '%s'", out);

    CHECK(media_server_address("ftp://host", out, sizeof out, &err) != 0 && err != NULL, "ftp error");
    CHECK(strstr(problem_message(err), "http:// or https://") != NULL, "ftp msg '%s'", problem_message(err));
    problem_free(err);

    CHECK(media_server_address("http://", out, sizeof out, &err) != 0 && err != NULL, "empty host");
    CHECK(strstr(problem_message(err), "valid server URL") != NULL, "empty host msg '%s'", problem_message(err));
    problem_free(err);

    CHECK(media_server_address("", out, sizeof out, &err) != 0 && err != NULL, "empty str");
    CHECK(strstr(problem_message(err), "valid server URL") != NULL, "empty str msg '%s'", problem_message(err));
    problem_free(err);

    /* DeviceId persistence & MediaBrowser auth formatting */
    Loop *loop = loop_new();
    WorkPool *work = work_pool_new(loop, 1);
    MemStore st = { .cfg = cJSON_CreateObject() };
    static const char *const routes[] = { "/Users/%s/Items/Resume?" };
    MediaServerOpts opts = {
        .loop = loop, .work = work,
        .id = "jellyfin", .name = "Jellyfin", .api = "",
        .resume_route_fmts = routes, .resume_route_count = 1,
        .hooks = make_hooks(&st)
    };
    MediaServer *ms = media_server_new(&opts);
    char d1[64], d2[64];
    media_server_device_id(ms, d1, sizeof d1);
    media_server_device_id(ms, d2, sizeof d2);
    CHECK(strlen(d1) == 16, "16-hex deviceId '%s'", d1);
    CHECK(strcmp(d1, d2) == 0, "deviceId stable across calls");
    CHECK(strcmp(jstr(st.cfg, "jellyfinDevice"), d1) == 0, "saved in config");

    char ah[512], expected[512];
    CHECK(media_server_auth_header(ms, NULL, ah, sizeof ah) == 0, "auth no token");
    snprintf(expected, sizeof expected,
             "MediaBrowser Client=\"Home+\", Device=\"LG TV\", DeviceId=\"%s\", Version=\"test\"", d1);
    CHECK(strcmp(ah, expected) == 0, "auth='%s'", ah);

    CHECK(media_server_auth_header(ms, "tok123", ah, sizeof ah) == 0, "auth with token");
    snprintf(expected, sizeof expected,
             "MediaBrowser Client=\"Home+\", Device=\"LG TV\", DeviceId=\"%s\", Version=\"test\", Token=\"tok123\"", d1);
    CHECK(strcmp(ah, expected) == 0, "auth tok='%s'", ah);

    media_server_free(ms);
    cJSON_Delete(st.cfg);
    work_pool_free(work);
    loop_free(loop);
}

static void test_to_item_fallbacks(void)
{
    Loop *loop = loop_new();
    WorkPool *work = work_pool_new(loop, 1);
    MemStore st = { .cfg = cJSON_CreateObject() };
    static const char *const routes[] = { "/Users/%s/Items/Resume?" };
    MediaServerOpts opts = {
        .loop = loop, .work = work,
        .id = "emby", .name = "Emby", .api = "/emby",
        .resume_route_fmts = routes, .resume_route_count = 1,
        .hooks = make_hooks(&st)
    };
    MediaServer *ms = media_server_new(&opts);
    MediaAccount a = { .valid = 1, .url = "http://srv:8096", .name = "Emby", .user_id = "u1", .user = "Ann", .token = "t" };

    /* 1. Movie with only Backdrop -> thumbnail derives from backdrop with maxWidth=480; PlayedPercentage fallback when RunTimeTicks==0 */
    cJSON *raw1 = cJSON_Parse(
        "{\"Id\":\"m1\",\"Type\":\"Movie\",\"Name\":\"Solo\",\"BackdropImageTags\":[\"b1\"],"
        "\"UserData\":{\"PlayedPercentage\":35}}");
    cJSON *it1 = media_server_to_item(ms, &a, raw1);
    CHECK(strcmp(jstr(it1, "background"), "http://srv:8096/emby/Items/m1/Images/Backdrop?maxWidth=1920&quality=85&tag=b1&api_key=t") == 0,
          "bg='%s'", jstr(it1, "background"));
    CHECK(strcmp(jstr(it1, "thumbnail"), "http://srv:8096/emby/Items/m1/Images/Backdrop?maxWidth=480&quality=85&tag=b1&api_key=t") == 0,
          "thumb='%s'", jstr(it1, "thumbnail"));
    CHECK(fabs(jnum(it1, "progress") - 0.35) < 1e-9, "progress=%f", jnum(it1, "progress"));
    CHECK((int)jnum(it1, "remainingMin") == 0, "remainingMin=%f", jnum(it1, "remainingMin"));
    cJSON_Delete(raw1);
    cJSON_Delete(it1);

    /* 2. Movie with ParentThumbItemId and >32-bit ticks (100 min = 60,000,000,000 ticks) near end -> remainingMin clamps to 1 */
    cJSON *raw2 = cJSON_Parse(
        "{\"Id\":\"m2\",\"Type\":\"Movie\",\"Name\":\"Long\",\"RunTimeTicks\":60000000000,"
        "\"ParentThumbItemId\":\"p9\",\"ParentThumbImageTag\":\"pt1\","
        "\"UserData\":{\"PlaybackPositionTicks\":59900000000}}");
    cJSON *it2 = media_server_to_item(ms, &a, raw2);
    CHECK(strcmp(jstr(it2, "background"), "http://srv:8096/emby/Items/p9/Images/Thumb?maxWidth=1920&quality=85&tag=pt1&api_key=t") == 0,
          "pthumb bg='%s'", jstr(it2, "background"));
    CHECK(strcmp(jstr(it2, "thumbnail"), "http://srv:8096/emby/Items/p9/Images/Thumb?maxWidth=480&quality=85&tag=pt1&api_key=t") == 0,
          "pthumb th='%s'", jstr(it2, "thumbnail"));
    CHECK((int64_t)jnum(it2, "positionTicks") == 59900000000LL, "64-bit ticks preserved");
    CHECK((int)jnum(it2, "remainingMin") == 1, "remainingMin min=1 (got %d)", (int)jnum(it2, "remainingMin"));
    cJSON_Delete(raw2);
    cJSON_Delete(it2);

    /* 3. Numbers as texts, which JavaScript counted with too, and a token as long as a sign-in may bring */
    memset(a.token, 't', sizeof a.token - 1);
    cJSON *raw3 = cJSON_Parse(
        "{\"Id\":\"e3\",\"Type\":\"Episode\",\"SeriesName\":\"Show\",\"ParentIndexNumber\":\"2\",\"IndexNumber\":\"7\","
        "\"RunTimeTicks\":\"36000000000\",\"BackdropImageTags\":[\"b\"],\"ImageTags\":{\"Primary\":\"p\",\"Logo\":\"l\"},"
        "\"UserData\":{\"PlaybackPositionTicks\":\"9000000000\"}}");
    cJSON *it3 = media_server_to_item(ms, &a, raw3);
    CHECK(jnum(it3, "season") == 2 && jnum(it3, "episode") == 7, "season and episode");
    CHECK(jnum(it3, "progress") == 0.25 && jnum(it3, "remainingMin") == 45 && jnum(it3, "positionTicks") == 9000000000.0, "its place");
    CHECK(strlen(jstr(it3, "background")) > sizeof a.token && strlen(jstr(it3, "thumbnail")) > sizeof a.token &&
          strlen(jstr(it3, "logo")) > sizeof a.token, "its pictures, with the whole token");
    cJSON_Delete(raw3);
    cJSON_Delete(it3);

    media_server_free(ms);
    cJSON_Delete(st.cfg);
    work_pool_free(work);
    loop_free(loop);
}

/* ------------------------------------------------------------------ cache, 16-item cap, 401, free mid-flight */

typedef struct {
    int hits;
    int status_override;
    int hang;
} MockSrv;

static void mock_handler(HttpReq *req, void *ctx)
{
    MockSrv *m = ctx;
    m->hits++;
    if (m->hang) {
        http_req_hold(req, NULL, NULL);
        return;
    }
    if (m->status_override) {
        http_reply_json_str(req, m->status_override, "{}");
        return;
    }
    const char *p = http_req_path(req);
    if (strcmp(p, "/UserItems/Resume") == 0) {
        cJSON *root = cJSON_CreateObject();
        cJSON *arr = cJSON_AddArrayToObject(root, "Items");
        for (int i = 1; i <= 12; i++) {
            cJSON *it = cJSON_CreateObject();
            char id[16];
            snprintf(id, sizeof id, "r%d", i);
            cJSON_AddStringToObject(it, "Id", id);
            cJSON_AddStringToObject(it, "Type", "Movie");
            cJSON_AddStringToObject(it, "Name", id);
            cJSON_AddItemToArray(arr, it);
        }
        http_reply_json(req, 200, root);
        cJSON_Delete(root);
        return;
    }
    if (strcmp(p, "/Shows/NextUp") == 0) {
        cJSON *root = cJSON_CreateObject();
        cJSON *arr = cJSON_AddArrayToObject(root, "Items");
        for (int i = 1; i <= 10; i++) {
            cJSON *it = cJSON_CreateObject();
            char id[16];
            snprintf(id, sizeof id, i <= 2 ? "r%d" : "n%d", i);
            cJSON_AddStringToObject(it, "Id", id);
            cJSON_AddStringToObject(it, "Type", "Episode");
            cJSON_AddStringToObject(it, "Name", id);
            cJSON_AddStringToObject(it, "SeriesName", id);
            cJSON_AddItemToArray(arr, it);
        }
        http_reply_json(req, 200, root);
        cJSON_Delete(root);
        return;
    }
    http_reply_empty(req, 404);
}

typedef struct {
    int done;
    cJSON *items;
    char err[256];
} ItemsRes;

static void on_items_cb(Loop *loop, cJSON *items, const char *err, void *ctx)
{
    (void)loop;
    ItemsRes *r = ctx;
    r->done = 1;
    r->items = items;
    snprintf(r->err, sizeof r->err, "%s", err ? err : "");
}

static void on_forgotten_bump(void *ctx)
{
    int *n = ctx;
    (*n)++;
}

static void test_cap_cache_and_cancel_on_free(void)
{
    Loop *loop = loop_new();
    WorkPool *work = work_pool_new(loop, 2);
    MockSrv msrv = { 0 };
    HttpServer *srv = http_server_start(loop, "127.0.0.1", 0, mock_handler, &msrv);
    CHECK(srv != NULL, "mock http server");
    int port = http_server_port(srv);

    char base[64];
    snprintf(base, sizeof base, "http://127.0.0.1:%d", port);

    MemStore st = { .cfg = cJSON_CreateObject() };
    cJSON *acct = cJSON_CreateObject();
    cJSON_AddStringToObject(acct, "url", base);
    cJSON_AddStringToObject(acct, "name", "Home");
    cJSON_AddStringToObject(acct, "userId", "u1");
    cJSON_AddStringToObject(acct, "user", "Ann");
    cJSON_AddStringToObject(acct, "token", "tok");
    cJSON_AddItemToObject(st.cfg, "jellyfin", acct);

    int forgotten_calls = 0;
    static const char *const routes[] = { "/UserItems/Resume?userId=%s&" };
    MediaServerOpts opts = {
        .loop = loop, .work = work,
        .id = "jellyfin", .name = "Jellyfin", .api = "",
        .resume_route_fmts = routes, .resume_route_count = 1,
        .on_forgotten = on_forgotten_bump, .forgotten_ctx = &forgotten_calls,
        .hooks = make_hooks(&st)
    };
    MediaServer *ms = media_server_new(&opts);

    g_fake_now = 1000000LL;
    util_set_clock_fn(fake_clock);

    /* First fetch: 12 resume + 8 unique nextup -> capped at 16 items */
    ItemsRes r1 = { 0 };
    CHECK(media_server_items(ms, 0, on_items_cb, &r1) == 0, "items 1");
    while (!r1.done) loop_step(loop, 20);
    CHECK(!r1.err[0] && r1.items != NULL, "items 1 ok (%s)", r1.err);
    CHECK(cJSON_GetArraySize(r1.items) == 16, "capped at 16 (got %d)", cJSON_GetArraySize(r1.items));
    CHECK(strcmp(jstr(cJSON_GetArrayItem(r1.items, 12), "id"), "n3") == 0, "dups skipped");
    int hits_after_1 = msrv.hits;
    cJSON_Delete(r1.items);

    /* Within 60s: cached, 0 extra HTTP hits */
    g_fake_now += 30000;
    ItemsRes r2 = { 0 };
    CHECK(media_server_items(ms, 0, on_items_cb, &r2) == 0, "items 2 cached");
    while (!r2.done) loop_step(loop, 20);
    CHECK(msrv.hits == hits_after_1, "cache avoided network (%d vs %d)", msrv.hits, hits_after_1);
    CHECK(cJSON_GetArraySize(r2.items) == 16, "cached 16");
    cJSON_Delete(r2.items);

    /* Past 60s + 500 error: the last list, and why it isn't a new one */
    g_fake_now += 40000;
    msrv.status_override = 500;
    ItemsRes r3 = { 0 };
    CHECK(media_server_items(ms, 0, on_items_cb, &r3) == 0, "items 3 outage");
    while (!r3.done) loop_step(loop, 20);
    CHECK(strstr(r3.err, "500") && cJSON_GetArraySize(r3.items) == 16, "the last list on 500, and why ('%s')", r3.err);
    cJSON_Delete(r3.items);

    /* Which is still old: the next question goes to the server */
    msrv.status_override = 0;
    int hits_after_3 = msrv.hits;
    ItemsRes r3b = { 0 };
    CHECK(media_server_items(ms, 0, on_items_cb, &r3b) == 0, "items 3b");
    while (!r3b.done) loop_step(loop, 20);
    CHECK(!r3b.err[0] && cJSON_GetArraySize(r3b.items) == 16 && msrv.hits > hits_after_3, "asked again at once ('%s')", r3b.err);
    cJSON_Delete(r3b.items);

    /* Past 60s + 401: signs out, calls on_forgotten, returns empty */
    g_fake_now += 61000;
    msrv.status_override = 401;
    ItemsRes r4 = { 0 };
    CHECK(media_server_items(ms, 0, on_items_cb, &r4) == 0, "items 4 401");
    while (!r4.done) loop_step(loop, 20);
    CHECK(!r4.err[0] && cJSON_GetArraySize(r4.items) == 0, "401 returns []");
    CHECK(forgotten_calls == 1, "on_forgotten called (%d)", forgotten_calls);
    cJSON *status = media_server_status(ms);
    CHECK(jbool(status, "connected") == 0, "disconnected after 401");
    cJSON_Delete(status);
    cJSON_Delete(r4.items);

    /* Mid-flight cancellation via media_server_free() must deliver cancelled & not leak */
    MediaAccount re = { .valid = 1, .name = "Home", .user_id = "u1", .user = "Ann", .token = "tok" };
    snprintf(re.url, sizeof re.url, "%s", base);
    media_server_remember(ms, &re);
    msrv.status_override = 0;
    msrv.hang = 1;
    ItemsRes r5 = { 0 };
    CHECK(media_server_items(ms, 1, on_items_cb, &r5) == 0, "items 5 hang");
    media_server_free(ms);
    int64_t t0 = monotonic_ms();
    while (!r5.done && monotonic_ms() - t0 < 2000) loop_step(loop, 20);
    CHECK(r5.done == 1 && strcmp(r5.err, "cancelled") == 0, "cancelled on free (done=%d err='%s')", r5.done, r5.err);
    cJSON_Delete(r5.items);

    util_set_clock_fn(NULL);
    http_server_stop(srv);
    work_pool_free(work);
    loop_free(loop);
    cJSON_Delete(st.cfg);
}

int main(void)
{
    test_udp_discovery_loopback(0);
    test_udp_discovery_loopback(40);
    test_url_and_auth_helpers();
    test_to_item_fallbacks();
    test_cap_cache_and_cancel_on_free();
    http_client_global_cleanup();

    if (failures) {
        printf("media_server_test: %d failure(s)\n", failures);
        return 1;
    }
    printf("media_server_test: ok\n");
    return 0;
}

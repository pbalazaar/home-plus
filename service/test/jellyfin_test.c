/* Unit tests for service/src/jellyfin.c: discovery, Quick Connect, Continue Watching and playing on the TV,
 * with jellyfin_play_cancel() and Quick Connect expiry. */
#include "http_server.h"
#include "jellyfin.h"
#include "lang.h"
#include "loop.h"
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

#define MIN_TICKS 600000000LL
#define AT_IP     "192.168.1.50"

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

/* ------------------------------------------------------------------ fixtures & stand-in server */

static const char EPISODE_JSON[] =
    "{\"Id\":\"e1\",\"Type\":\"Episode\",\"Name\":\"Pilot\",\"SeriesName\":\"Show\","
    "\"ParentIndexNumber\":1,\"IndexNumber\":2,\"RunTimeTicks\":30000000000,"
    "\"UserData\":{\"PlaybackPositionTicks\":12000000000,\"LastPlayedDate\":\"2026-10-20T10:00:00Z\"},"
    "\"ImageTags\":{\"Primary\":\"p1\"},\"ParentBackdropItemId\":\"show1\","
    "\"ParentBackdropImageTags\":[\"bk1\"],\"ParentLogoItemId\":\"show1\",\"ParentLogoImageTag\":\"lg1\"}";

static const char MOVIE_JSON[] =
    "{\"Id\":\"m1\",\"Type\":\"Movie\",\"Name\":\"Film\",\"RunTimeTicks\":60000000000,"
    "\"UserData\":{\"PlaybackPositionTicks\":15000000000},"
    "\"ImageTags\":{\"Logo\":\"lg2\",\"Thumb\":\"th2\"},\"BackdropImageTags\":[\"bk2\"]}";

static const char NEXT_JSON[] =
    "{\"Id\":\"e2\",\"Type\":\"Episode\",\"Name\":\"Next\",\"SeriesName\":\"Show\","
    "\"ParentIndexNumber\":1,\"IndexNumber\":3,\"RunTimeTicks\":30000000000,"
    "\"UserData\":{\"PlaybackPositionTicks\":0},\"ImageTags\":{\"Primary\":\"p2\"}}";

typedef struct {
    char method[16];
    char path[256];
    char query[512];
    char auth[512];
} Hit;

typedef struct JfMode JfMode;
typedef char *(*SessionsFn)(JfMode *m);

struct JfMode {
    int quick_connect_off;
    int approved;
    int qc_expired_404;
    int down;
    int resume_down;
    int expired_all;
    char expired_path[128];
    int old_server;
    int silent;
    int play_refused;
    char resume_override[2048]; /* raw JSON array if non-empty */

    SessionsFn sessions_fn;
    char sessions_before[4096];
    char sessions_after[4096];
    int session_reads;

    /* A request to hold_path is kept unanswered until release() */
    const char *hold_path;
    HttpReq *held;
    int rotate_codes;             /* each Quick Connect gives another code and secret */
    int initiated;
    const char *approved_secret; /* only the code with this secret is approved */

    Hit hits[256];
    int nhits;
};

static void held_gone(HttpReq *req, void *ctx)
{
    JfMode *m = ctx;
    if (m->held == req) m->held = NULL;
}

/* Until a request waits at m->hold_path */
static int reached(Loop *loop, JfMode *m)
{
    int64_t end = monotonic_ms() + 5000;
    while (!m->held && monotonic_ms() < end) loop_step(loop, 10);
    return m->held != NULL;
}

static void release(JfMode *m, int status, const char *json)
{
    HttpReq *req = m->held;
    m->held = NULL;
    m->hold_path = NULL;
    if (req) http_reply_json_str(req, status, json);
}

static void run_for(Loop *loop, int ms)
{
    int64_t end = monotonic_ms() + ms;
    while (monotonic_ms() < end) loop_step(loop, 10);
}

static int count_playing_hits(const JfMode *m)
{
    int n = 0;
    for (int i = 0; i < m->nhits; i++) {
        size_t len = strlen(m->hits[i].path);
        if (len >= 8 && strcmp(m->hits[i].path + len - 8, "/Playing") == 0) n++;
    }
    return n;
}

static const Hit *first_playing_hit(const JfMode *m)
{
    for (int i = 0; i < m->nhits; i++) {
        size_t len = strlen(m->hits[i].path);
        if (len >= 8 && strcmp(m->hits[i].path + len - 8, "/Playing") == 0) return &m->hits[i];
    }
    return NULL;
}

static int count_path_hits(const JfMode *m, const char *path)
{
    int n = 0;
    for (int i = 0; i < m->nhits; i++) {
        if (strcmp(m->hits[i].path, path) == 0) n++;
    }
    return n;
}

static int first_path_idx(const JfMode *m, const char *path)
{
    for (int i = 0; i < m->nhits; i++) {
        if (strcmp(m->hits[i].path, path) == 0) return i;
    }
    return -1;
}

static char *default_listing_sessions(JfMode *m)
{
    m->session_reads++;
    const char *src = count_playing_hits(m) ? m->sessions_after : m->sessions_before;
    return strdup(src[0] ? src : "[]");
}

static void set_listing(JfMode *m, const char *before, const char *after)
{
    m->sessions_fn = default_listing_sessions;
    snprintf(m->sessions_before, sizeof m->sessions_before, "%s", before ? before : "[]");
    snprintf(m->sessions_after, sizeof m->sessions_after, "%s", after ? after : "[]");
}

static void jf_mock_handler(HttpReq *req, void *ctx)
{
    JfMode *m = ctx;
    if (m->nhits < 256) {
        Hit *h = &m->hits[m->nhits++];
        memset(h, 0, sizeof *h);
        snprintf(h->method, sizeof h->method, "%s", http_req_method(req));
        snprintf(h->path, sizeof h->path, "%s", http_req_path(req));
        snprintf(h->query, sizeof h->query, "%s", http_req_query(req));
        const char *au = http_req_header(req, "Authorization");
        snprintf(h->auth, sizeof h->auth, "%s", au ? au : "");
    }

    const char *p = http_req_path(req);
    const char *au = http_req_header(req, "Authorization");
    int signed_in = (au && strstr(au, "Token=\"tok\"") != NULL);

    if (m->hold_path && !m->held && strcmp(p, m->hold_path) == 0) {
        m->held = req;
        http_req_hold(req, held_gone, m);
        return;
    }
    if (strcmp(p, "/QuickConnect/Initiate") == 0) {
        if (m->quick_connect_off) http_reply_json_str(req, 401, "{}");
        else if (m->rotate_codes && m->initiated++ == 0) http_reply_json_str(req, 200, "{\"Code\":\"111111\",\"Secret\":\"first\"}");
        else if (m->rotate_codes) http_reply_json_str(req, 200, "{\"Code\":\"222222\",\"Secret\":\"second\"}");
        else http_reply_json_str(req, 200, "{\"Code\":\"123456\",\"Secret\":\"s1\"}");
        return;
    }
    if (strcmp(p, "/QuickConnect/Connect") == 0) {
        char *secret = http_req_query_param(req, "secret");
        int approved = m->approved_secret ? secret && strcmp(secret, m->approved_secret) == 0 : m->approved;
        free(secret);
        if (m->qc_expired_404) http_reply_json_str(req, 404, "{}");
        else http_reply_json_str(req, 200, approved ? "{\"Authenticated\":true}" : "{\"Authenticated\":false}");
        return;
    }
    if (strcmp(p, "/Users/AuthenticateWithQuickConnect") == 0) {
        http_reply_json_str(req, 200, "{\"AccessToken\":\"tok\",\"User\":{\"Id\":\"u1\",\"Name\":\"Ann\"}}");
        return;
    }
    if (strcmp(p, "/Sessions/Logout") == 0) {
        http_reply_empty(req, 204);
        return;
    }

    if (m->down || (m->resume_down && strcmp(p, "/UserItems/Resume") == 0)) {
        http_reply_json_str(req, 500, "{}");
        return;
    }
    if (m->expired_all || (m->expired_path[0] && strcmp(m->expired_path, p) == 0) || !signed_in) {
        http_reply_json_str(req, 401, "{}");
        return;
    }
    if (strcmp(p, "/UserItems/Resume") == 0) {
        if (m->old_server) {
            http_reply_json_str(req, 404, "{}");
            return;
        }
        char buf[4096];
        if (m->resume_override[0]) {
            snprintf(buf, sizeof buf, "{\"Items\":%s}", m->resume_override);
        } else {
            snprintf(buf, sizeof buf, "{\"Items\":[%s,%s]}", EPISODE_JSON, MOVIE_JSON);
        }
        http_reply_json_str(req, 200, buf);
        return;
    }
    if (strcmp(p, "/Users/u1/Items/Resume") == 0) {
        char buf[4096];
        snprintf(buf, sizeof buf, "{\"Items\":[%s,%s]}", EPISODE_JSON, MOVIE_JSON);
        http_reply_json_str(req, 200, buf);
        return;
    }
    if (strcmp(p, "/Shows/NextUp") == 0) {
        char buf[4096];
        snprintf(buf, sizeof buf, "{\"Items\":[%s,%s]}", EPISODE_JSON, NEXT_JSON);
        http_reply_json_str(req, 200, buf);
        return;
    }
    if (m->silent) {
        http_req_hold(req, NULL, NULL);
        return;
    }
    if (strcmp(p, "/Sessions/Capabilities") == 0) {
        http_reply_empty(req, 204);
        return;
    }
    if (strcmp(p, "/Sessions") == 0) {
        char *body = m->sessions_fn ? m->sessions_fn(m) : strdup("[]");
        http_reply_json_str(req, 200, body);
        free(body);
        return;
    }
    if (strncmp(p, "/Sessions/", 10) == 0 && strlen(p) > 18 &&
        strcmp(p + strlen(p) - 8, "/Playing") == 0) {
        http_reply_empty(req, m->play_refused ? 400 : 204);
        return;
    }
    http_reply_empty(req, 404);
}

/* ------------------------------------------------------------------ store / helpers */

typedef struct {
    cJSON *cfg;
    int locked; /* it can't be written */
    char logs[128][512];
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
    if (s->locked) return -1;
    cJSON_Delete(s->cfg);
    s->cfg = cJSON_Duplicate(cfg, 1);
    return 0;
}

static void st_log(const char *line, void *ctx)
{
    Store *s = ctx;
    if (s->nlogs < 128) snprintf(s->logs[s->nlogs++], sizeof s->logs[0], "%s", line);
}

static int logged(const Store *s, const char *line)
{
    for (int i = 0; i < s->nlogs; i++) {
        if (!strcmp(s->logs[i], line)) return 1;
    }
    return 0;
}

static MediaHooks st_hooks(Store *s)
{
    MediaHooks h = { .read_config = st_read, .write_config = st_write, .log_fn = st_log, .version = "test", .ctx = s };
    return h;
}

static cJSON *signed_in_cfg(const char *base)
{
    cJSON *cfg = cJSON_CreateObject();
    cJSON *jf = cJSON_CreateObject();
    cJSON_AddStringToObject(jf, "url", base);
    cJSON_AddStringToObject(jf, "name", "Home");
    cJSON_AddStringToObject(jf, "userId", "u1");
    cJSON_AddStringToObject(jf, "user", "Ann");
    cJSON_AddStringToObject(jf, "token", "tok");
    cJSON_AddItemToObject(cfg, "jellyfin", jf);
    cJSON_AddStringToObject(cfg, "jellyfinDevice", "dev1");
    return cfg;
}

static int64_t g_fake_now;
static int64_t fake_clock(void) { return g_fake_now; }

static void reset_mode(JfMode *m)
{
    memset(m, 0, sizeof *m);
    m->sessions_fn = default_listing_sessions;
}

static char *query_param(const char *query, const char *name)
{
    size_t nlen = strlen(name);
    const char *p = query;
    while (p && *p) {
        const char *amp = strchr(p, '&');
        size_t len = amp ? (size_t)(amp - p) : strlen(p);
        if (len > nlen && strncmp(p, name, nlen) == 0 && p[nlen] == '=') {
            char *raw = malloc(len - nlen);
            if (!raw) return NULL;
            memcpy(raw, p + nlen + 1, len - nlen - 1);
            raw[len - nlen - 1] = '\0';
            char *dec = url_decode(raw, 1);
            free(raw);
            return dec;
        }
        if (!amp) break;
        p = amp + 1;
    }
    return NULL;
}

/* Async wrappers */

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

static ItemsRes sync_items(Loop *loop, Jellyfin *jf, int fresh)
{
    ItemsRes r = { 0 };
    CHECK(jellyfin_items(jf, fresh, on_items, &r) == 0, "jellyfin_items start");
    int64_t dl = monotonic_ms() + 5000;
    while (!r.done && monotonic_ms() < dl) loop_step(loop, 20);
    CHECK(r.done == 1, "jellyfin_items finished");
    return r;
}

typedef struct {
    int done;
    cJSON *item;
    char err[256];
} KnownRes;

static void on_known(Loop *loop, cJSON *item, const char *err, void *ctx)
{
    (void)loop;
    KnownRes *r = ctx;
    r->done = 1;
    r->item = item;
    snprintf(r->err, sizeof r->err, "%s", err ? err : "");
}

static KnownRes sync_known(Loop *loop, Jellyfin *jf, const char *id)
{
    KnownRes r = { 0 };
    CHECK(jellyfin_known(jf, id, on_known, &r) == 0, "jellyfin_known start");
    int64_t dl = monotonic_ms() + 5000;
    while (!r.done && monotonic_ms() < dl) loop_step(loop, 20);
    CHECK(r.done == 1, "jellyfin_known finished");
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

static StatusRes sync_start_link(Loop *loop, Jellyfin *jf)
{
    StatusRes r = { 0 };
    CHECK(jellyfin_start_link(jf, on_status, &r) == 0, "start_link");
    int64_t dl = monotonic_ms() + 5000;
    while (!r.done && monotonic_ms() < dl) loop_step(loop, 20);
    CHECK(r.done == 1, "start_link finished");
    return r;
}

static StatusRes sync_disconnect(Loop *loop, Jellyfin *jf)
{
    StatusRes r = { 0 };
    CHECK(jellyfin_disconnect(jf, on_status, &r) == 0, "disconnect");
    int64_t dl = monotonic_ms() + 5000;
    while (!r.done && monotonic_ms() < dl) loop_step(loop, 20);
    CHECK(r.done == 1, "disconnect finished");
    return r;
}

typedef struct {
    int done;
    int started;
} PlayRes;

static void on_play(Loop *loop, int started, void *ctx)
{
    (void)loop;
    PlayRes *r = ctx;
    r->done = 1;
    r->started = started;
}

static int always_wanted(void *ctx) { (void)ctx; return 1; }
static int flag_wanted(void *ctx) { return *(int *)ctx; }

static const JellyfinPlayOpts FAST = { .session_ms = 150, .start_ms = 150, .poll_ms = 10, .register_ms = 4000 };

static int sync_play(Loop *loop, Jellyfin *jf, const char *id, int from_start,
                     const JellyfinPlayOpts *opts)
{
    PlayRes r = { 0 };
    CHECK(jellyfin_play_on_tv(jf, id, from_start, always_wanted, NULL, opts, on_play, &r) != 0, "play start");
    int64_t dl = monotonic_ms() + 5000;
    while (!r.done && monotonic_ms() < dl) loop_step(loop, 10);
    CHECK(r.done == 1, "play finished");
    return r.started;
}

/* Mock discovery & HTTP hooks for test #2 and #10 */
typedef struct {
    char payload[64];
    int port;
    char addr[64];
    int send_answers;
} DiscMock;

static void disc_mock_fn(const char *payload, int port, const char *addr,
                         MediaDiscoverFeedFn feed, void *feed_ctx, void *ctx)
{
    DiscMock *dm = ctx;
    snprintf(dm->payload, sizeof dm->payload, "%s", payload);
    dm->port = port;
    snprintf(dm->addr, sizeof dm->addr, "%s", addr);
    if (dm->send_answers) {
        const char *ans[] = {
            "not JSON",
            "{\"Address\":\"http://127.0.0.1:8096\",\"Name\":\"This TV\"}",
            "{\"Address\":\"http://[::ffff:127.0.0.1]:8096\"}",
            "{\"Address\":\"ftp://192.168.1.21\"}",
            "{\"Id\":\"a\",\"Address\":\"http://192.168.1.20:8096/\",\"Name\":\"Den\"}"
        };
        for (size_t i = 0; i < sizeof ans / sizeof ans[0]; i++) {
            feed(ans[i], strlen(ans[i]), feed_ctx);
        }
    }
}

typedef struct {
    int count;
    char method[16];
    char url[256];
} HttpMockCap;

static void http_mock_fail(const char *method, const char *url,
                           const HttpClientHeader *headers, size_t nheaders,
                           const void *body, size_t body_len,
                           int timeout_ms, HttpJsonResp *out, void *ctx)
{
    (void)headers; (void)nheaders; (void)body; (void)body_len; (void)timeout_ms;
    HttpMockCap *c = ctx;
    c->count++;
    snprintf(c->method, sizeof c->method, "%s", method);
    snprintf(c->url, sizeof c->url, "%s", url);
    out->err = HTTP_ERR_CONNECT;
    snprintf(out->error, sizeof out->error, "no network here");
}

/* Session JSON snippets */
#define HOME_S "{\"Id\":\"home\",\"DeviceId\":\"dev1\",\"DeviceName\":\"LG TV\",\"Client\":\"Home+\",\"RemoteEndPoint\":\"192.168.1.50\",\"SupportsRemoteControl\":false}"
#define APP_S  "{\"Id\":\"tv\",\"DeviceId\":\"TW96aWxsYQ1\",\"DeviceName\":\"LG Smart TV\",\"Client\":\"Jellyfin Web\",\"RemoteEndPoint\":\"192.168.1.50\",\"SupportsRemoteControl\":true}"
#define APP_PLAYING_M1 "{\"Id\":\"tv\",\"DeviceId\":\"TW96aWxsYQ1\",\"DeviceName\":\"LG Smart TV\",\"Client\":\"Jellyfin Web\",\"RemoteEndPoint\":\"192.168.1.50\",\"SupportsRemoteControl\":true,\"NowPlayingItem\":{\"Id\":\"m1\"}}"
#define APP_PLAYING_E2 "{\"Id\":\"tv\",\"DeviceId\":\"TW96aWxsYQ1\",\"DeviceName\":\"LG Smart TV\",\"Client\":\"Jellyfin Web\",\"RemoteEndPoint\":\"192.168.1.50\",\"SupportsRemoteControl\":true,\"NowPlayingItem\":{\"Id\":\"e2\"}}"

static char *delayed_connect_sessions(JfMode *m)
{
    if (count_playing_hits(m)) return strdup("[" HOME_S "," APP_PLAYING_M1 "]");
    m->session_reads++;
    return strdup(m->session_reads > 3 ? "[" HOME_S "," APP_S "]" : "[" HOME_S "]");
}

typedef struct {
    int *wants;
    JfMode *mode;
} DropLaterCtx;

static void on_drop_later(Loop *loop, void *ctx)
{
    (void)loop;
    DropLaterCtx *d = ctx;
    *d->wants = 0;
    set_listing(d->mode, "[" HOME_S "," APP_S "]", "[" HOME_S "," APP_PLAYING_M1 "]");
}

int main(void)
{
    Loop *loop = loop_new();
    WorkPool *work = work_pool_new(loop, 4);
    JfMode mode;
    reset_mode(&mode);

    HttpServer *srv = http_server_start(loop, "127.0.0.1", 0, jf_mock_handler, &mode);
    CHECK(srv != NULL, "mock jellyfin server started");
    char base[64];
    snprintf(base, sizeof base, "http://127.0.0.1:%d", http_server_port(srv));

    /* 1. what you're partway through, then the next episodes, without repeats */
    {
        reset_mode(&mode);
        Store st = { .cfg = signed_in_cfg(base) };
        MediaHooks h = st_hooks(&st);
        Jellyfin *jf = jellyfin_new(loop, work, &h);
        ItemsRes r = sync_items(loop, jf, 0);
        CHECK(!r.err[0] && cJSON_GetArraySize(r.items) == 3, "1: 3 items");
        const cJSON *ep = cJSON_GetArrayItem(r.items, 0);
        const cJSON *mv = cJSON_GetArrayItem(r.items, 1);
        const cJSON *nx = cJSON_GetArrayItem(r.items, 2);
        CHECK(strcmp(jstr(ep, "id"), "e1") == 0 && strcmp(jstr(mv, "id"), "m1") == 0 && strcmp(jstr(nx, "id"), "e2") == 0, "1: ids");
        CHECK(strcmp(jstr(ep, "type"), "series") == 0 && strcmp(jstr(ep, "name"), "Show") == 0, "1: ep meta");
        CHECK((int)jnum(ep, "season") == 1 && (int)jnum(ep, "episode") == 2, "1: s1e2");
        CHECK(fabs(jnum(ep, "progress") - 0.4) < 1e-9 && (int)jnum(ep, "remainingMin") == 30, "1: ep progress/rem");
        char want[256];
        snprintf(want, sizeof want, "%s/Items/show1/Images/Backdrop?maxWidth=1920&quality=85&tag=bk1&api_key=tok", base);
        CHECK(strcmp(jstr(ep, "background"), want) == 0, "1: ep bg");
        snprintf(want, sizeof want, "%s/Items/show1/Images/Logo?maxWidth=500&quality=85&tag=lg1&api_key=tok", base);
        CHECK(strcmp(jstr(ep, "logo"), want) == 0, "1: series logo");
        CHECK(strcmp(jstr(mv, "type"), "movie") == 0 && fabs(jnum(mv, "progress") - 0.25) < 1e-9 && (int)jnum(mv, "remainingMin") == 75, "1: movie");
        snprintf(want, sizeof want, "%s/Items/m1/Images/Logo?maxWidth=500&quality=85&tag=lg2&api_key=tok", base);
        CHECK(strcmp(jstr(mv, "logo"), want) == 0, "1: movie logo");
        snprintf(want, sizeof want, "%s/Items/m1/Images/Thumb?maxWidth=480&quality=85&tag=th2&api_key=tok", base);
        CHECK(strcmp(jstr(mv, "thumbnail"), want) == 0, "1: movie thumb");
        snprintf(want, sizeof want, "%s/Items/e2/Images/Primary?maxWidth=1920&quality=85&tag=p2&api_key=tok", base);
        CHECK(strcmp(jstr(nx, "background"), want) == 0, "1: next ep high-res primary bg");
        cJSON_Delete(r.items);
        jellyfin_free(jf);
        cJSON_Delete(st.cfg);
    }

    /* 2. found on the network, a server answering from this TV, or not as a web server, isn't taken */
    {
        reset_mode(&mode);
        Store st = { .cfg = cJSON_CreateObject() };
        MediaHooks h = st_hooks(&st);
        Jellyfin *jf = jellyfin_new(loop, work, &h);
        DiscMock dm = { .send_answers = 1 };
        HttpMockCap hc = { 0 };
        media_server_set_discover_mock(jellyfin_server(jf), disc_mock_fn, &dm);
        media_server_set_http_mock(jellyfin_server(jf), http_mock_fail, &hc);
        StatusRes r = sync_start_link(loop, jf);
        CHECK(strstr(r.err, "no network here") != NULL && r.status == NULL, "2: rejected with '%s'", r.err);
        CHECK(strcmp(dm.payload, "who is JellyfinServer?") == 0 && dm.port == 7359 && strcmp(dm.addr, "255.255.255.255") == 0, "2: broadcast");
        CHECK(hc.count == 1 && strcmp(hc.method, "POST") == 0 &&
              strcmp(hc.url, "http://192.168.1.20:8096/QuickConnect/Initiate") == 0,
              "2: hit valid LAN server '%s'", hc.url);
        jellyfin_free(jf);
        cJSON_Delete(st.cfg);
    }

    /* 3. older servers (and Emby) use the per-user resume route */
    {
        reset_mode(&mode);
        mode.old_server = 1;
        Store st = { .cfg = signed_in_cfg(base) };
        MediaHooks h = st_hooks(&st);
        Jellyfin *jf = jellyfin_new(loop, work, &h);
        ItemsRes r = sync_items(loop, jf, 0);
        CHECK(!r.err[0] && cJSON_GetArraySize(r.items) == 3, "3: 3 items");
        CHECK(count_path_hits(&mode, "/Users/u1/Items/Resume") == 1, "3: fallback route hit");
        cJSON_Delete(r.items);
        jellyfin_free(jf);
        cJSON_Delete(st.cfg);
    }

    /* 4. a rejected token signs out (first request AND /Shows/NextUp) */
    {
        const char *ats[] = { NULL, "/Shows/NextUp" };
        for (int i = 0; i < 2; i++) {
            reset_mode(&mode);
            if (!ats[i]) mode.expired_all = 1;
            else snprintf(mode.expired_path, sizeof mode.expired_path, "%s", ats[i]);
            Store st = { .cfg = signed_in_cfg(base) };
            MediaHooks h = st_hooks(&st);
            Jellyfin *jf = jellyfin_new(loop, work, &h);
            ItemsRes r1 = sync_items(loop, jf, 0);
            ItemsRes r2 = sync_items(loop, jf, 0);
            CHECK(!r1.err[0] && cJSON_GetArraySize(r1.items) == 0, "4.%d: first []", i);
            CHECK(!r2.err[0] && cJSON_GetArraySize(r2.items) == 0, "4.%d: no list kept", i);
            CHECK(cJSON_GetObjectItemCaseSensitive(st.cfg, "jellyfin") == NULL, "4.%d: cfg cleared", i);
            cJSON *s = jellyfin_status(jf);
            CHECK(jbool(s, "connected") == 0, "4.%d: disconnected", i);
            cJSON_Delete(s);
            cJSON_Delete(r1.items);
            cJSON_Delete(r2.items);
            jellyfin_free(jf);
            cJSON_Delete(st.cfg);
        }
    }

    /* 5. a failed refresh keeps the last list, says why, and is no refresh: the next question goes to the server */
    {
        reset_mode(&mode);
        Store st = { .cfg = signed_in_cfg(base) };
        MediaHooks h = st_hooks(&st);
        Jellyfin *jf = jellyfin_new(loop, work, &h);
        g_fake_now = 5000000LL;
        util_set_clock_fn(fake_clock);
        ItemsRes first = sync_items(loop, jf, 0);
        g_fake_now += 61 * 1000LL;
        mode.down = 1;
        ItemsRes second = sync_items(loop, jf, 0);
        CHECK(second.err[0] && cJSON_Compare(first.items, second.items, 1), "5: the last list, and why");
        mode.down = 0;
        int asked = mode.nhits;
        ItemsRes third = sync_items(loop, jf, 0);
        CHECK(!third.err[0] && cJSON_Compare(first.items, third.items, 1) && mode.nhits > asked, "5: asked again at once");
        cJSON_Delete(first.items);
        cJSON_Delete(second.items);
        cJSON_Delete(third.items);
        util_set_clock_fn(NULL);
        jellyfin_free(jf);
        cJSON_Delete(st.cfg);
    }

    /* 6. Quick Connect turned off says where to turn it on */
    {
        reset_mode(&mode);
        mode.quick_connect_off = 1;
        Store st = { .cfg = cJSON_CreateObject() };
        cJSON_AddStringToObject(st.cfg, "jellyfinServer", base);
        MediaHooks h = st_hooks(&st);
        Jellyfin *jf = jellyfin_new(loop, work, &h);
        StatusRes r = sync_start_link(loop, jf);
        CHECK(!r.err[0] && cJSON_IsNull(cJSON_GetObjectItemCaseSensitive(r.status, "pending")), "6: pending null");
        CHECK(strstr(jstr(r.status, "error"), "Dashboard") != NULL, "6: Dashboard msg '%s'", jstr(r.status, "error"));
        cJSON_Delete(r.status);
        jellyfin_free(jf);
        cJSON_Delete(st.cfg);
    }

    /* 7. sign-in with Quick Connect, approved on another device (+ 404 expiry) */
    {
        reset_mode(&mode);
        Store st = { .cfg = cJSON_CreateObject() };
        cJSON_AddStringToObject(st.cfg, "jellyfinServer", base);
        MediaHooks h = st_hooks(&st);
        Jellyfin *jf = jellyfin_new(loop, work, &h);
        jellyfin_set_link_poll_ms(jf, 30);
        StatusRes r = sync_start_link(loop, jf);
        CHECK(!r.err[0] && strcmp(jstr(cJSON_GetObjectItemCaseSensitive(r.status, "pending"), "code"), "123456") == 0, "7: code");
        cJSON_Delete(r.status);
        mode.approved = 1;
        int64_t dl = monotonic_ms() + 3000;
        int connected = 0;
        while (monotonic_ms() < dl) {
            loop_step(loop, 15);
            cJSON *s = jellyfin_status(jf);
            connected = jbool(s, "connected");
            cJSON_Delete(s);
            if (connected) break;
        }
        CHECK(connected == 1, "7: connected via QC");
        const cJSON *saved = cJSON_GetObjectItemCaseSensitive(st.cfg, "jellyfin");
        CHECK(strcmp(jstr(saved, "url"), base) == 0 &&
              strcmp(jstr(saved, "name"), "Jellyfin") == 0 &&
              strcmp(jstr(saved, "userId"), "u1") == 0 &&
              strcmp(jstr(saved, "user"), "Ann") == 0 &&
              strcmp(jstr(saved, "token"), "tok") == 0, "7: saved account");
        CHECK(cJSON_GetArraySize(saved) == 5, "7: and nothing else");
        jellyfin_free(jf);
        cJSON_Delete(st.cfg);

        /* 7b: 404 expiry during poll */
        reset_mode(&mode);
        mode.qc_expired_404 = 1;
        Store st2 = { .cfg = cJSON_CreateObject() };
        cJSON_AddStringToObject(st2.cfg, "jellyfinServer", base);
        MediaHooks h2 = st_hooks(&st2);
        Jellyfin *jf2 = jellyfin_new(loop, work, &h2);
        jellyfin_set_link_poll_ms(jf2, 20);
        StatusRes r2 = sync_start_link(loop, jf2);
        cJSON_Delete(r2.status);
        dl = monotonic_ms() + 2000;
        int expired = 0;
        while (monotonic_ms() < dl) {
            loop_step(loop, 15);
            cJSON *s = jellyfin_status(jf2);
            expired = cJSON_IsNull(cJSON_GetObjectItemCaseSensitive(s, "pending")) &&
                      strstr(jstr(s, "error"), "expired") != NULL;
            cJSON_Delete(s);
            if (expired) break;
        }
        CHECK(expired == 1, "7b: QC 404 sets expired error");
        jellyfin_free(jf2);
        cJSON_Delete(st2.cfg);
    }

    /* 8. signing out ends the session on the server too */
    {
        reset_mode(&mode);
        Store st = { .cfg = signed_in_cfg(base) };
        MediaHooks h = st_hooks(&st);
        Jellyfin *jf = jellyfin_new(loop, work, &h);
        StatusRes r = sync_disconnect(loop, jf);
        CHECK(!r.err[0] && jbool(r.status, "connected") == 0, "8: disconnected");
        int lidx = first_path_idx(&mode, "/Sessions/Logout");
        CHECK(lidx >= 0 && strstr(mode.hits[lidx].auth, "Token=\"tok\"") != NULL, "8: logout sent");
        CHECK(cJSON_GetObjectItemCaseSensitive(st.cfg, "jellyfin") == NULL, "8: cfg cleared");
        cJSON_Delete(r.status);
        jellyfin_free(jf);
        cJSON_Delete(st.cfg);
    }

    /* 9. a server address must be a valid http or https URL */
    {
        Store st = { .cfg = cJSON_CreateObject() };
        MediaHooks h = st_hooks(&st);
        Jellyfin *jf = jellyfin_new(loop, work, &h);
        LangProblem *err = NULL;
        CHECK(jellyfin_set_server(jf, "ftp://host", &err) == NULL && err && strstr(problem_message(err), "http"), "9: ftp");
        problem_free(err);
        CHECK(jellyfin_set_server(jf, "http://", &err) == NULL && err && strstr(problem_message(err), "valid server URL"), "9: empty host");
        problem_free(err);
        cJSON *s1 = jellyfin_set_server(jf, "  HTTP://host:8096/  ", &err);
        CHECK(s1 != NULL && !err, "9: set ok");
        CHECK(strcmp(jstr(st.cfg, "jellyfinServer"), "http://host:8096") == 0, "9: saved");
        CHECK(strcmp(jstr(s1, "serverUrl"), "http://host:8096") == 0 && jbool(s1, "notFound") == 0, "9: status");
        cJSON_Delete(s1);
        cJSON *s2 = jellyfin_set_server(jf, "", &err);
        CHECK(s2 != NULL && !err && cJSON_GetObjectItemCaseSensitive(st.cfg, "jellyfinServer") == NULL &&
              jstr(s2, "serverUrl")[0] == '\0', "9: cleared");
        cJSON_Delete(s2);
        jellyfin_free(jf);
        cJSON_Delete(st.cfg);
    }

    /* 10. discovery finding nothing marks notFound until a server URL is set */
    {
        reset_mode(&mode);
        Store st = { .cfg = cJSON_CreateObject() };
        MediaHooks h = st_hooks(&st);
        Jellyfin *jf = jellyfin_new(loop, work, &h);
        DiscMock dm = { .send_answers = 0 };
        media_server_set_discover_mock(jellyfin_server(jf), disc_mock_fn, &dm);
        StatusRes r = sync_start_link(loop, jf);
        CHECK(!r.err[0] && jbool(r.status, "notFound") == 1 &&
              strstr(jstr(r.status, "error"), "No Jellyfin server found") != NULL, "10: notFound");
        cJSON_Delete(r.status);
        LangProblem *err = NULL;
        cJSON *upd = jellyfin_set_server(jf, "https://jellyfin.example.com/", &err);
        CHECK(upd != NULL && !err && jbool(upd, "notFound") == 0 &&
              jstr(upd, "error")[0] == '\0' &&
              strcmp(jstr(upd, "serverUrl"), "https://jellyfin.example.com") == 0, "10: cleared on setServer");
        cJSON_Delete(upd);
        jellyfin_free(jf);
        cJSON_Delete(st.cfg);
    }

    /* 11. OK plays the title on this TV, from where it stopped */
    {
        reset_mode(&mode);
        set_listing(&mode, "[" HOME_S "," APP_S "]", "[" HOME_S "," APP_PLAYING_M1 "]");
        Store st = { .cfg = signed_in_cfg(base) };
        MediaHooks h = st_hooks(&st);
        Jellyfin *jf = jellyfin_new(loop, work, &h);
        CHECK(sync_play(loop, jf, "m1", 0, &FAST) == 1, "11: play started");
        CHECK(count_playing_hits(&mode) == 1, "11: 1 PlayNow");
        const Hit *play = first_playing_hit(&mode);
        CHECK(play && strcmp(play->path, "/Sessions/tv/Playing") == 0 && strcmp(play->method, "POST") == 0, "11: path/method");
        char *cmd = query_param(play->query, "playCommand");
        char *iid = query_param(play->query, "itemIds");
        char *pos = query_param(play->query, "startPositionTicks");
        CHECK(cmd && strcmp(cmd, "PlayNow") == 0, "11: playCommand");
        CHECK(iid && strcmp(iid, "m1") == 0, "11: itemIds");
        CHECK(pos && strcmp(pos, "15000000000") == 0, "11: startPositionTicks '%s'", pos ? pos : "");
        free(cmd); free(iid); free(pos);
        CHECK(strstr(play->auth, "Token=\"tok\"") != NULL, "11: auth header");
        int cap_idx = first_path_idx(&mode, "/Sessions/Capabilities");
        int ses_idx = first_path_idx(&mode, "/Sessions");
        CHECK(cap_idx >= 0 && cap_idx < ses_idx, "11: registers before /Sessions");
        CHECK(strcmp(mode.hits[cap_idx].method, "POST") == 0 && count_path_hits(&mode, "/Sessions/Capabilities") == 1, "11: POST cap once");
        jellyfin_free(jf);
        cJSON_Delete(st.cfg);
    }

    /* 12. From Beginning and a next episode start at 0 */
    {
        struct { const char *id; int from_start; const char *after; } cases[] = {
            { "m1", 1, "[" HOME_S "," APP_PLAYING_M1 "]" },
            { "e2", 0, "[" HOME_S "," APP_PLAYING_E2 "]" }
        };
        for (int i = 0; i < 2; i++) {
            reset_mode(&mode);
            set_listing(&mode, "[" HOME_S "," APP_S "]", cases[i].after);
            Store st = { .cfg = signed_in_cfg(base) };
            MediaHooks h = st_hooks(&st);
            Jellyfin *jf = jellyfin_new(loop, work, &h);
            CHECK(sync_play(loop, jf, cases[i].id, cases[i].from_start, &FAST) == 1, "12.%d: started", i);
            const Hit *play = first_playing_hit(&mode);
            char *pos = play ? query_param(play->query, "startPositionTicks") : NULL;
            CHECK(pos && strcmp(pos, "0") == 0, "12.%d: ticks=0", i);
            free(pos);
            jellyfin_free(jf);
            cJSON_Delete(st.cfg);
        }
    }

    /* 13. the position is the server's as of now, not the list's */
    {
        reset_mode(&mode);
        set_listing(&mode, "[" HOME_S "," APP_S "]", "[" HOME_S "," APP_PLAYING_M1 "]");
        Store st = { .cfg = signed_in_cfg(base) };
        MediaHooks h = st_hooks(&st);
        Jellyfin *jf = jellyfin_new(loop, work, &h);
        ItemsRes init = sync_items(loop, jf, 0);
        cJSON_Delete(init.items);
        snprintf(mode.resume_override, sizeof mode.resume_override,
                 "[{\"Id\":\"m1\",\"Type\":\"Movie\",\"Name\":\"Film\",\"RunTimeTicks\":60000000000,"
                 "\"UserData\":{\"PlaybackPositionTicks\":24000000000}}]");
        CHECK(sync_play(loop, jf, "m1", 0, &FAST) == 1, "13: started");
        const Hit *play = first_playing_hit(&mode);
        char *pos = play ? query_param(play->query, "startPositionTicks") : NULL;
        CHECK(pos && strcmp(pos, "24000000000") == 0, "13: fresh ticks '%s'", pos ? pos : "");
        free(pos);
        jellyfin_free(jf);
        cJSON_Delete(st.cfg);
    }

    /* 13b. the server doesn't say where it is now: from where the list last had it */
    {
        reset_mode(&mode);
        set_listing(&mode, "[" HOME_S "," APP_S "]", "[" HOME_S "," APP_PLAYING_M1 "]");
        Store st = { .cfg = signed_in_cfg(base) };
        MediaHooks h = st_hooks(&st);
        Jellyfin *jf = jellyfin_new(loop, work, &h);
        ItemsRes init = sync_items(loop, jf, 0);
        double last = 0;
        const cJSON *it;
        cJSON_ArrayForEach(it, init.items)
            if (!strcmp(jstr(it, "id"), "m1")) last = cJSON_GetNumberValue(cJSON_GetObjectItemCaseSensitive(it, "positionTicks"));
        cJSON_Delete(init.items);
        mode.resume_down = 1;
        CHECK(sync_play(loop, jf, "m1", 0, &FAST) == 1, "13b: started");
        const Hit *play = first_playing_hit(&mode);
        char *pos = play ? query_param(play->query, "startPositionTicks") : NULL;
        CHECK(last > 0 && pos && atof(pos) == last, "13b: the last ticks '%s'", pos ? pos : "");
        free(pos);
        jellyfin_free(jf);
        cJSON_Delete(st.cfg);
    }

    /* 14. the TV's session is found under either of its client names */
    {
        const char *clients[] = { "Jellyfin for WebOS", "Jellyfin Web" };
        for (int i = 0; i < 2; i++) {
            reset_mode(&mode);
            char before[1024], after[1024];
            snprintf(before, sizeof before, "[" HOME_S ",{\"Id\":\"tv\",\"DeviceId\":\"d2\",\"DeviceName\":\"LG Smart TV\",\"Client\":\"%s\",\"RemoteEndPoint\":\"" AT_IP "\",\"SupportsRemoteControl\":true}]", clients[i]);
            snprintf(after, sizeof after, "[" HOME_S ",{\"Id\":\"tv\",\"DeviceId\":\"d2\",\"DeviceName\":\"LG Smart TV\",\"Client\":\"%s\",\"RemoteEndPoint\":\"" AT_IP "\",\"SupportsRemoteControl\":true,\"NowPlayingItem\":{\"Id\":\"m1\"}}]", clients[i]);
            set_listing(&mode, before, after);
            Store st = { .cfg = signed_in_cfg(base) };
            MediaHooks h = st_hooks(&st);
            Jellyfin *jf = jellyfin_new(loop, work, &h);
            CHECK(sync_play(loop, jf, "m1", 0, &FAST) == 1, "14: %s", clients[i]);
            jellyfin_free(jf);
            cJSON_Delete(st.cfg);
        }
    }

    /* 15. which session is this TV's (all 8 subcases!) */
    {
        struct { const char *what; const char *list; const char *want_path; } cases[] = {
            { "another TV elsewhere", "[" HOME_S ",{\"Id\":\"tv\",\"DeviceId\":\"x\",\"DeviceName\":\"LG Smart TV\",\"Client\":\"Jellyfin Web\",\"RemoteEndPoint\":\"192.168.1.51\",\"SupportsRemoteControl\":true}]", NULL },
            { "another client", "[" HOME_S ",{\"Id\":\"tv\",\"DeviceId\":\"x\",\"DeviceName\":\"Chrome\",\"Client\":\"Jellyfin Web\",\"RemoteEndPoint\":\"" AT_IP "\",\"SupportsRemoteControl\":true}]", NULL },
            { "closed socket", "[" HOME_S ",{\"Id\":\"tv\",\"DeviceId\":\"x\",\"DeviceName\":\"LG Smart TV\",\"Client\":\"Jellyfin Web\",\"RemoteEndPoint\":\"" AT_IP "\",\"SupportsRemoteControl\":false}]", NULL },
            { "two at this address", "[" HOME_S ",{\"Id\":\"a\",\"DeviceId\":\"x1\",\"DeviceName\":\"LG Smart TV\",\"Client\":\"Jellyfin Web\",\"RemoteEndPoint\":\"" AT_IP "\",\"SupportsRemoteControl\":true},{\"Id\":\"b\",\"DeviceId\":\"x2\",\"DeviceName\":\"LG Smart TV\",\"Client\":\"Jellyfin Web\",\"RemoteEndPoint\":\"" AT_IP "\",\"SupportsRemoteControl\":true}]", NULL },
            { "Home+ missing", "[" APP_S "]", NULL },
            { "neither has address", "[{\"Id\":\"home\",\"DeviceId\":\"dev1\",\"DeviceName\":\"LG TV\",\"Client\":\"Home+\",\"RemoteEndPoint\":null,\"SupportsRemoteControl\":false},{\"Id\":\"tv\",\"DeviceId\":\"x\",\"DeviceName\":\"LG Smart TV\",\"Client\":\"Jellyfin Web\",\"RemoteEndPoint\":null,\"SupportsRemoteControl\":true}]", NULL },
            { "one here one elsewhere", "[" HOME_S ",{\"Id\":\"there\",\"DeviceId\":\"x1\",\"DeviceName\":\"LG Smart TV\",\"Client\":\"Jellyfin Web\",\"RemoteEndPoint\":\"192.168.1.51\",\"SupportsRemoteControl\":true},{\"Id\":\"here\",\"DeviceId\":\"x2\",\"DeviceName\":\"LG Smart TV\",\"Client\":\"Jellyfin Web\",\"RemoteEndPoint\":\"" AT_IP "\",\"SupportsRemoteControl\":true}]", "/Sessions/here/Playing" },
            { "reporting session non-remote", "[" HOME_S "," APP_S ",{\"Id\":\"reporting\",\"DeviceId\":\"b\",\"DeviceName\":\"LG Smart TV\",\"Client\":\"Jellyfin Web\",\"RemoteEndPoint\":\"" AT_IP "\",\"SupportsRemoteControl\":false}]", "/Sessions/tv/Playing" }
        };
        for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
            reset_mode(&mode);
            set_listing(&mode, cases[i].list, cases[i].list);
            Store st = { .cfg = signed_in_cfg(base) };
            MediaHooks h = st_hooks(&st);
            Jellyfin *jf = jellyfin_new(loop, work, &h);
            CHECK(sync_play(loop, jf, "m1", 0, &FAST) == 0, "15.%zu (%s): false", i, cases[i].what);
            if (cases[i].want_path) {
                const Hit *play = first_playing_hit(&mode);
                CHECK(count_playing_hits(&mode) == 1 && play && strcmp(play->path, cases[i].want_path) == 0,
                      "15.%zu (%s): sent to %s", i, cases[i].what, cases[i].want_path);
            } else {
                CHECK(count_playing_hits(&mode) == 0, "15.%zu (%s): nothing sent", i, cases[i].what);
            }
            jellyfin_free(jf);
            cJSON_Delete(st.cfg);
        }
    }

    /* 16. it waits for the app to connect, then sends PlayNow once */
    {
        reset_mode(&mode);
        mode.sessions_fn = delayed_connect_sessions;
        Store st = { .cfg = signed_in_cfg(base) };
        MediaHooks h = st_hooks(&st);
        Jellyfin *jf = jellyfin_new(loop, work, &h);
        CHECK(sync_play(loop, jf, "m1", 0, &FAST) == 1, "16: started");
        CHECK(mode.session_reads > 3 && count_playing_hits(&mode) == 1, "16: waited then sent once");
        jellyfin_free(jf);
        cJSON_Delete(st.cfg);
    }

    /* 17. a title that starts on another of this TV's sessions has started */
    {
        reset_mode(&mode);
        set_listing(&mode,
                    "[" HOME_S "," APP_S "]",
                    "[" HOME_S "," APP_S ",{\"Id\":\"reporting\",\"DeviceId\":\"second\",\"DeviceName\":\"LG Smart TV\",\"Client\":\"Jellyfin Web\",\"RemoteEndPoint\":\"" AT_IP "\",\"SupportsRemoteControl\":false,\"NowPlayingItem\":{\"Id\":\"m1\"}}]");
        Store st = { .cfg = signed_in_cfg(base) };
        MediaHooks h = st_hooks(&st);
        Jellyfin *jf = jellyfin_new(loop, work, &h);
        CHECK(sync_play(loop, jf, "m1", 0, &FAST) == 1, "17: detected on second session");
        const Hit *play = first_playing_hit(&mode);
        CHECK(play && strcmp(play->path, "/Sessions/tv/Playing") == 0, "17: PlayNow went to remote session");
        CHECK(count_playing_hits(&mode) == 1, "17: and only once");
        jellyfin_free(jf);
        cJSON_Delete(st.cfg);
    }

    /* 18. another TV playing the title, or this one playing another title, isn't it starting */
    {
        const char *others[] = {
            "{\"Id\":\"x\",\"DeviceId\":\"d2\",\"DeviceName\":\"LG Smart TV\",\"Client\":\"Jellyfin Web\",\"RemoteEndPoint\":\"192.168.1.51\",\"SupportsRemoteControl\":true,\"NowPlayingItem\":{\"Id\":\"m1\"}}",
            "{\"Id\":\"x\",\"DeviceId\":\"d2\",\"DeviceName\":\"LG Smart TV\",\"Client\":\"Jellyfin Web\",\"RemoteEndPoint\":\"" AT_IP "\",\"SupportsRemoteControl\":false,\"NowPlayingItem\":{\"Id\":\"e1\"}}"
        };
        for (int i = 0; i < 2; i++) {
            reset_mode(&mode);
            char after[1024];
            snprintf(after, sizeof after, "[" HOME_S "," APP_S ",%s]", others[i]);
            set_listing(&mode, "[" HOME_S "," APP_S "]", after);
            Store st = { .cfg = signed_in_cfg(base) };
            MediaHooks h = st_hooks(&st);
            Jellyfin *jf = jellyfin_new(loop, work, &h);
            CHECK(sync_play(loop, jf, "m1", 0, &FAST) == 0 && count_playing_hits(&mode) == 1, "18.%d", i);
            jellyfin_free(jf);
            cJSON_Delete(st.cfg);
        }
    }

    /* 19. it stops as soon as the title is no longer wanted, and sends nothing after */
    {
        reset_mode(&mode);
        set_listing(&mode, "[" HOME_S "]", "[]");
        Store st = { .cfg = signed_in_cfg(base) };
        MediaHooks h = st_hooks(&st);
        Jellyfin *jf = jellyfin_new(loop, work, &h);
        int wants = 1;
        DropLaterCtx dlc = { .wants = &wants, .mode = &mode };
        loop_timer_add(loop, 40, 0, on_drop_later, &dlc);
        JellyfinPlayOpts opts = { .session_ms = 5000, .start_ms = 150, .poll_ms = 10, .register_ms = 4000 };
        PlayRes r = { 0 };
        CHECK(jellyfin_play_on_tv(jf, "m1", 0, flag_wanted, &wants, &opts, on_play, &r) != 0, "19: start");
        int64_t dl = monotonic_ms() + 2000;
        while (!r.done && monotonic_ms() < dl) loop_step(loop, 10);
        CHECK(r.done == 1 && r.started == 0, "19: stopped early");
        int64_t wait_end = monotonic_ms() + 40;
        while (monotonic_ms() < wait_end) loop_step(loop, 10);
        CHECK(count_playing_hits(&mode) == 0, "19: sent nothing after");
        jellyfin_free(jf);
        cJSON_Delete(st.cfg);
    }

    /* 20. no longer wanted while the title starts, it stops watching */
    {
        reset_mode(&mode);
        set_listing(&mode, "[" HOME_S "," APP_S "]", "[" HOME_S "," APP_S "]");
        Store st = { .cfg = signed_in_cfg(base) };
        MediaHooks h = st_hooks(&st);
        Jellyfin *jf = jellyfin_new(loop, work, &h);
        int wants = 1;
        JellyfinPlayOpts opts = { .session_ms = 150, .start_ms = 5000, .poll_ms = 10, .register_ms = 4000 };
        PlayRes r = { 0 };
        CHECK(jellyfin_play_on_tv(jf, "m1", 0, flag_wanted, &wants, &opts, on_play, &r) != 0, "20: start");
        int64_t dl = monotonic_ms() + 2000;
        while (!count_playing_hits(&mode) && monotonic_ms() < dl) loop_step(loop, 10);
        CHECK(count_playing_hits(&mode) == 1, "20: PlayNow sent");
        wants = 0;
        int64_t stopped = monotonic_ms();
        while (!r.done && monotonic_ms() < stopped + 2000) loop_step(loop, 10);
        CHECK(r.done == 1 && r.started == 0 && monotonic_ms() - stopped < 1000, "20: stopped quickly");
        jellyfin_free(jf);
        cJSON_Delete(st.cfg);
    }

    /* 21. a title that has left the list isn't played */
    {
        reset_mode(&mode);
        set_listing(&mode, "[" HOME_S "," APP_S "]", "[]");
        Store st = { .cfg = signed_in_cfg(base) };
        MediaHooks h = st_hooks(&st);
        Jellyfin *jf = jellyfin_new(loop, work, &h);
        CHECK(sync_play(loop, jf, "gone", 0, &FAST) == 0 && count_playing_hits(&mode) == 0, "21: gone");
        jellyfin_free(jf);
        cJSON_Delete(st.cfg);
    }

    /* 22. a server that takes the call and never answers (it's asleep) is given up on soon */
    {
        reset_mode(&mode);
        Store st = { .cfg = signed_in_cfg(base) };
        MediaHooks h = st_hooks(&st);
        Jellyfin *jf = jellyfin_new(loop, work, &h);
        ItemsRes init = sync_items(loop, jf, 0);
        cJSON_Delete(init.items);
        mode.silent = 1;
        JellyfinPlayOpts opts = { .session_ms = 5000, .start_ms = 5000, .poll_ms = 10, .register_ms = 100 };
        int64_t began = monotonic_ms();
        CHECK(sync_play(loop, jf, "m1", 0, &opts) == 0, "22: asleep returns false");
        CHECK(monotonic_ms() - began < 1000, "22: gave up promptly (%lld ms)", (long long)(monotonic_ms() - began));
        CHECK(count_path_hits(&mode, "/Sessions") == 0, "22: never polled /Sessions");
        jellyfin_free(jf);
        cJSON_Delete(st.cfg);
    }

    /* 23. OK knows a title from the list as it stands, however old, without asking the server */
    {
        reset_mode(&mode);
        Store st = { .cfg = signed_in_cfg(base) };
        MediaHooks h = st_hooks(&st);
        Jellyfin *jf = jellyfin_new(loop, work, &h);
        g_fake_now = 9000000LL;
        util_set_clock_fn(fake_clock);
        ItemsRes init = sync_items(loop, jf, 0);
        cJSON_Delete(init.items);
        int before = mode.nhits;
        g_fake_now += 61 * 1000LL;
        mode.silent = 1;
        KnownRes k1 = sync_known(loop, jf, "m1");
        KnownRes k2 = sync_known(loop, jf, "gone");
        CHECK(!k1.err[0] && k1.item && strcmp(jstr(k1.item, "name"), "Film") == 0, "23: found Film");
        CHECK(!k2.err[0] && k2.item == NULL, "23: gone NULL");
        CHECK(mode.nhits == before, "23: 0 server hits");
        cJSON_Delete(k1.item);
        util_set_clock_fn(NULL);
        jellyfin_free(jf);
        cJSON_Delete(st.cfg);
    }

    /* 24. with no list yet, OK asks the server for one */
    {
        reset_mode(&mode);
        Store st = { .cfg = signed_in_cfg(base) };
        MediaHooks h = st_hooks(&st);
        Jellyfin *jf = jellyfin_new(loop, work, &h);
        KnownRes k = sync_known(loop, jf, "m1");
        CHECK(!k.err[0] && k.item && strcmp(jstr(k.item, "name"), "Film") == 0, "24: fetched Film");
        cJSON_Delete(k.item);
        jellyfin_free(jf);
        cJSON_Delete(st.cfg);
    }

    /* 25. a server that can't be reached is given up on right away */
    {
        reset_mode(&mode);
        Store st = { .cfg = signed_in_cfg(base) };
        MediaHooks h = st_hooks(&st);
        Jellyfin *jf = jellyfin_new(loop, work, &h);
        ItemsRes init = sync_items(loop, jf, 0);
        cJSON_Delete(init.items);
        mode.down = 1;
        JellyfinPlayOpts slow = { .session_ms = 5000, .start_ms = 5000, .poll_ms = 10, .register_ms = 4000 };
        int64_t began = monotonic_ms();
        CHECK(sync_play(loop, jf, "m1", 0, &slow) == 0, "25a: false");
        CHECK(monotonic_ms() - began < 1000, "25a: fast fail");
        jellyfin_free(jf);
        cJSON_Delete(st.cfg);

        Store st2 = { .cfg = signed_in_cfg(base) };
        MediaHooks h2 = st_hooks(&st2);
        Jellyfin *nothing = jellyfin_new(loop, work, &h2);
        CHECK(sync_play(loop, nothing, "m1", 0, &slow) == 0, "25b: no list fast fail");
        jellyfin_free(nothing);
        cJSON_Delete(st2.cfg);
    }

    /* 26. PlayNow refused: given up on right away */
    {
        reset_mode(&mode);
        mode.play_refused = 1;
        set_listing(&mode, "[" HOME_S "," APP_S "]", "[]");
        Store st = { .cfg = signed_in_cfg(base) };
        MediaHooks h = st_hooks(&st);
        Jellyfin *jf = jellyfin_new(loop, work, &h);
        JellyfinPlayOpts opts = { .session_ms = 150, .start_ms = 5000, .poll_ms = 10, .register_ms = 4000 };
        int64_t began = monotonic_ms();
        CHECK(sync_play(loop, jf, "m1", 0, &opts) == 0 && monotonic_ms() - began < 1000, "26: refused fast");
        jellyfin_free(jf);
        cJSON_Delete(st.cfg);
    }

    /* 27. a rejected token signs out (during playOnTV) */
    {
        reset_mode(&mode);
        Store st = { .cfg = signed_in_cfg(base) };
        MediaHooks h = st_hooks(&st);
        Jellyfin *jf = jellyfin_new(loop, work, &h);
        ItemsRes init = sync_items(loop, jf, 0);
        cJSON_Delete(init.items);
        mode.expired_all = 1;
        CHECK(sync_play(loop, jf, "m1", 0, &FAST) == 0, "27: returns false");
        CHECK(cJSON_GetObjectItemCaseSensitive(st.cfg, "jellyfin") == NULL, "27: signed out");
        jellyfin_free(jf);
        cJSON_Delete(st.cfg);
    }

    /* 28. playing a title logs each step, without tokens */
    {
        reset_mode(&mode);
        set_listing(&mode, "[" HOME_S "," APP_S "]", "[" HOME_S "," APP_PLAYING_M1 "]");
        Store st = { .cfg = signed_in_cfg(base) };
        MediaHooks h = st_hooks(&st);
        Jellyfin *jf = jellyfin_new(loop, work, &h);
        CHECK(sync_play(loop, jf, "m1", 0, &FAST) == 1, "28a: true");
        mode.down = 1;
        CHECK(sync_play(loop, jf, "m1", 0, &FAST) == 0, "28b: false");
        int saw_playnow = 0, saw_playing = 0, leaked_tok = 0;
        for (int i = 0; i < st.nlogs; i++) {
            if (strncmp(st.logs[i], "jellyfin: resume m1 ", 20) == 0 && strstr(st.logs[i], "PlayNow")) saw_playnow = 1;
            if (strncmp(st.logs[i], "jellyfin: resume m1 ", 20) == 0 && strstr(st.logs[i], "playing on")) saw_playing = 1;
            /* Check no raw "tok" (outside the word "token") */
            const char *p = st.logs[i];
            while ((p = strstr(p, "tok")) != NULL) {
                if (strncmp(p, "token", 5) != 0) leaked_tok = 1;
                p += 3;
            }
        }
        CHECK(saw_playnow && saw_playing && !leaked_tok, "28: logs ok (pn=%d pl=%d leak=%d)", saw_playnow, saw_playing, leaked_tok);
        jellyfin_free(jf);
        cJSON_Delete(st.cfg);
    }

    /* 29. matches IPv4-mapped IPv6 endpoints, renamed webOS clients and LG model device names */
    {
        struct { const char *what; const char *before; const char *after; } variants[] = {
            { "IPv4-mapped IPv6 on TV",
              "[" HOME_S ",{\"Id\":\"tv\",\"DeviceId\":\"d2\",\"DeviceName\":\"LG Smart TV\",\"Client\":\"Jellyfin Web\",\"RemoteEndPoint\":\"::ffff:" AT_IP "\",\"SupportsRemoteControl\":true}]",
              "[" HOME_S ",{\"Id\":\"tv\",\"DeviceId\":\"d2\",\"DeviceName\":\"LG Smart TV\",\"Client\":\"Jellyfin Web\",\"RemoteEndPoint\":\"::ffff:" AT_IP "\",\"SupportsRemoteControl\":true,\"NowPlayingItem\":{\"Id\":\"m1\"}}]" },
            { "IPv4-mapped IPv6 on Home+",
              "[{\"Id\":\"home\",\"DeviceId\":\"dev1\",\"DeviceName\":\"LG TV\",\"Client\":\"Home+\",\"RemoteEndPoint\":\"::ffff:" AT_IP "\",\"SupportsRemoteControl\":false}," APP_S "]",
              "[{\"Id\":\"home\",\"DeviceId\":\"dev1\",\"DeviceName\":\"LG TV\",\"Client\":\"Home+\",\"RemoteEndPoint\":\"::ffff:" AT_IP "\",\"SupportsRemoteControl\":false}," APP_PLAYING_M1 "]" },
            { "renamed Jellyfin for WebOS device",
              "[" HOME_S ",{\"Id\":\"tv\",\"DeviceId\":\"d2\",\"DeviceName\":\"Living Room TV\",\"Client\":\"Jellyfin for WebOS\",\"RemoteEndPoint\":\"" AT_IP "\",\"SupportsRemoteControl\":true}]",
              "[" HOME_S ",{\"Id\":\"tv\",\"DeviceId\":\"d2\",\"DeviceName\":\"Living Room TV\",\"Client\":\"Jellyfin for WebOS\",\"RemoteEndPoint\":\"" AT_IP "\",\"SupportsRemoteControl\":true,\"NowPlayingItem\":{\"Id\":\"m1\"}}]" },
            { "LG Smart TV with model suffix",
              "[" HOME_S ",{\"Id\":\"tv\",\"DeviceId\":\"d2\",\"DeviceName\":\"LG Smart TV (OLED65C54LA)\",\"Client\":\"Jellyfin Web\",\"RemoteEndPoint\":\"" AT_IP "\",\"SupportsRemoteControl\":true}]",
              "[" HOME_S ",{\"Id\":\"tv\",\"DeviceId\":\"d2\",\"DeviceName\":\"LG Smart TV (OLED65C54LA)\",\"Client\":\"Jellyfin Web\",\"RemoteEndPoint\":\"" AT_IP "\",\"SupportsRemoteControl\":true,\"NowPlayingItem\":{\"Id\":\"m1\"}}]" }
        };
        for (size_t i = 0; i < sizeof variants / sizeof variants[0]; i++) {
            reset_mode(&mode);
            set_listing(&mode, variants[i].before, variants[i].after);
            Store st = { .cfg = signed_in_cfg(base) };
            MediaHooks h = st_hooks(&st);
            Jellyfin *jf = jellyfin_new(loop, work, &h);
            CHECK(sync_play(loop, jf, "m1", 0, &FAST) == 1, "29.%zu: %s", i, variants[i].what);
            jellyfin_free(jf);
            cJSON_Delete(st.cfg);
        }
    }

    /* 29b. Native Jelly has a name of its own, and a title goes only to the app that was opened (#175) */
    {
#define NJ_S(more) "{\"Id\":\"nj\",\"DeviceId\":\"d3\",\"DeviceName\":\"Native Jelly (LG TV)\",\"Client\":\"Native Jelly\",\"RemoteEndPoint\":\"" AT_IP "\",\"SupportsRemoteControl\":" more "}"
        struct { const char *what; const char *app; const char *before; const char *after; const char *want_path; } cases[] = {
            { "Native Jelly", "com.sostk.nativejelly", "[" HOME_S "," NJ_S("true") "]",
              "[" HOME_S "," NJ_S("true,\"NowPlayingItem\":{\"Id\":\"m1\"}") "]", "/Sessions/nj/Playing" },
            { "Native Jelly, Jellyfin's app behind it", "com.sostk.nativejelly", "[" HOME_S "," APP_S "," NJ_S("true") "]",
              "[" HOME_S "," APP_S "," NJ_S("true,\"NowPlayingItem\":{\"Id\":\"m1\"}") "]", "/Sessions/nj/Playing" },
            { "Native Jelly that can't be controlled, Jellyfin's app behind it", "com.sostk.nativejelly",
              "[" HOME_S "," APP_S "," NJ_S("false") "]", "[]", NULL },
            { "Jellyfin's app, Native Jelly behind it", "org.jellyfin.webos", "[" HOME_S "," APP_S "," NJ_S("true") "]",
              "[" HOME_S "," APP_PLAYING_M1 "," NJ_S("true") "]", "/Sessions/tv/Playing" }
        };
#undef NJ_S
        for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
            reset_mode(&mode);
            set_listing(&mode, cases[i].before, cases[i].after);
            Store st = { .cfg = signed_in_cfg(base) };
            MediaHooks h = st_hooks(&st);
            Jellyfin *jf = jellyfin_new(loop, work, &h);
            JellyfinPlayOpts opts = FAST;
            opts.app = cases[i].app;
            CHECK(sync_play(loop, jf, "m1", 0, &opts) == (cases[i].want_path != NULL), "29b.%zu: %s", i, cases[i].what);
            const Hit *play = first_playing_hit(&mode);
            CHECK(count_playing_hits(&mode) == (cases[i].want_path ? 1 : 0), "29b.%zu: how often sent", i);
            CHECK(!cases[i].want_path || (play && !strcmp(play->path, cases[i].want_path)), "29b.%zu: whom it's sent to", i);
            jellyfin_free(jf);
            cJSON_Delete(st.cfg);
        }
    }

    /* 30. missing TV session logs a compact summary without IP addresses */
    {
        reset_mode(&mode);
        const char *other = "[" HOME_S ",{\"Id\":\"tv\",\"DeviceId\":\"d2\",\"DeviceName\":\"Living Room\",\"Client\":\"Jellyfin Web\",\"RemoteEndPoint\":\"192.168.1.99\",\"SupportsRemoteControl\":true}]";
        set_listing(&mode, other, other);
        Store st = { .cfg = signed_in_cfg(base) };
        MediaHooks h = st_hooks(&st);
        Jellyfin *jf = jellyfin_new(loop, work, &h);
        CHECK(sync_play(loop, jf, "m1", 0, &FAST) == 0, "30: false");
        const char *miss = NULL;
        for (int i = 0; i < st.nlogs; i++) {
            if (strstr(st.logs[i], "no session for this TV")) { miss = st.logs[i]; break; }
        }
        CHECK(miss != NULL, "30: miss line logged");
        if (miss) {
            CHECK(strstr(miss, "me=ok others=[Jellyfin Web/Living Room(remote=true,same=false)]") != NULL,
                  "30: summary '%s'", miss);
            CHECK(strstr(miss, "192.168.1.") == NULL, "30: no IP logged '%s'", miss);
        }
        jellyfin_free(jf);
        cJSON_Delete(st.cfg);
    }

    /* 31 (extra C check): explicit jellyfin_play_cancel() supersedes run immediately */
    {
        reset_mode(&mode);
        set_listing(&mode, "[" HOME_S "]", "[]");
        Store st = { .cfg = signed_in_cfg(base) };
        MediaHooks h = st_hooks(&st);
        Jellyfin *jf = jellyfin_new(loop, work, &h);
        JellyfinPlayOpts opts = { .session_ms = 5000, .start_ms = 5000, .poll_ms = 50, .register_ms = 4000 };
        PlayRes r1 = { 0 }, r2 = { 0 };
        JellyfinPlayId p1 = jellyfin_play_on_tv(jf, "m1", 0, always_wanted, NULL, &opts, on_play, &r1);
        CHECK(p1 != 0, "31: p1 started");
        int64_t t0 = monotonic_ms();
        while (count_path_hits(&mode, "/Sessions") == 0 && monotonic_ms() - t0 < 2000) loop_step(loop, 10);
        jellyfin_play_cancel(jf, p1);
        set_listing(&mode, "[" HOME_S "," APP_S "]", "[" HOME_S "," APP_PLAYING_E2 "]");
        JellyfinPlayId p2 = jellyfin_play_on_tv(jf, "e2", 0, always_wanted, NULL, &FAST, on_play, &r2);
        CHECK(p2 != 0, "31: p2 started");
        int64_t dl = monotonic_ms() + 2000;
        while ((!r1.done || !r2.done) && monotonic_ms() < dl) loop_step(loop, 10);
        CHECK(r1.done && r1.started == 0, "31: p1 cancelled cleanly");
        CHECK(r2.done && r2.started == 1, "31: p2 succeeded");
        jellyfin_free(jf);
        cJSON_Delete(st.cfg);
    }

    /* 32. signed out while the server is asked (was the code approved? then, to sign in): it stays signed out */
    {
        const char *asked[] = { "/QuickConnect/Connect", "/Users/AuthenticateWithQuickConnect" };
        for (int i = 0; i < 2; i++) {
            reset_mode(&mode);
            mode.approved = 1;
            mode.hold_path = asked[i];
            Store st = { .cfg = cJSON_CreateObject() };
            cJSON_AddStringToObject(st.cfg, "jellyfinServer", base);
            MediaHooks h = st_hooks(&st);
            Jellyfin *jf = jellyfin_new(loop, work, &h);
            jellyfin_set_link_poll_ms(jf, 10);
            StatusRes r = sync_start_link(loop, jf);
            CHECK(strcmp(jstr(cJSON_GetObjectItemCaseSensitive(r.status, "pending"), "code"), "123456") == 0,
                  "32.%d: the code", i);
            cJSON_Delete(r.status);
            CHECK(reached(loop, &mode), "32.%d: asked", i);
            StatusRes out = sync_disconnect(loop, jf);
            CHECK(cJSON_IsNull(cJSON_GetObjectItemCaseSensitive(out.status, "pending")), "32.%d: the code is gone", i);
            cJSON_Delete(out.status);
            release(&mode, 200, i ? "{\"AccessToken\":\"tok\",\"User\":{\"Id\":\"u1\",\"Name\":\"Ann\"}}"
                                  : "{\"Authenticated\":true}");
            run_for(loop, 150);
            cJSON *now = jellyfin_status(jf);
            CHECK(!jbool(now, "connected"), "32.%d: stays signed out", i);
            cJSON_Delete(now);
            CHECK(cJSON_GetObjectItemCaseSensitive(st.cfg, "jellyfin") == NULL, "32.%d: nothing of it kept", i);
            int hits = mode.nhits;
            run_for(loop, 100);
            CHECK(mode.nhits == hits, "32.%d: and the code isn't asked about again", i);
            jellyfin_free(jf);
            cJSON_Delete(st.cfg);
        }
    }

    /* 33. a code that another has replaced doesn't sign in any more */
    {
        reset_mode(&mode);
        mode.rotate_codes = 1;
        mode.approved_secret = "first";
        mode.hold_path = "/QuickConnect/Connect";
        Store st = { .cfg = cJSON_CreateObject() };
        cJSON_AddStringToObject(st.cfg, "jellyfinServer", base);
        MediaHooks h = st_hooks(&st);
        Jellyfin *jf = jellyfin_new(loop, work, &h);
        jellyfin_set_link_poll_ms(jf, 10);
        StatusRes r1 = sync_start_link(loop, jf);
        CHECK(strcmp(jstr(cJSON_GetObjectItemCaseSensitive(r1.status, "pending"), "code"), "111111") == 0, "33: first code");
        cJSON_Delete(r1.status);
        CHECK(reached(loop, &mode), "33: the first code is being asked about");
        HttpReq *first_poll = mode.held;
        StatusRes r2 = sync_start_link(loop, jf);
        CHECK(strcmp(jstr(cJSON_GetObjectItemCaseSensitive(r2.status, "pending"), "code"), "222222") == 0, "33: Sign In again: another code");
        cJSON_Delete(r2.status);
        CHECK(mode.held == first_poll, "33: the first poll is still waiting");
        release(&mode, 200, "{\"Authenticated\":true}"); /* ...the server says the first one was approved */
        run_for(loop, 200);
        cJSON *now = jellyfin_status(jf);
        CHECK(!jbool(now, "connected"), "33: only the code on show signs in");
        CHECK(strcmp(jstr(cJSON_GetObjectItemCaseSensitive(now, "pending"), "code"), "222222") == 0, "33: still on show");
        cJSON_Delete(now);
        CHECK(cJSON_GetObjectItemCaseSensitive(st.cfg, "jellyfin") == NULL, "33: nothing saved");
        StatusRes out = sync_disconnect(loop, jf); /* (nothing left asking) */
        cJSON_Delete(out.status);
        jellyfin_free(jf);
        cJSON_Delete(st.cfg);
    }

    /* 34. a code approved in its last seconds still signs in, though it runs out meanwhile */
    {
        reset_mode(&mode);
        mode.approved = 1;
        mode.hold_path = "/Users/AuthenticateWithQuickConnect";
        Store st = { .cfg = cJSON_CreateObject() };
        cJSON_AddStringToObject(st.cfg, "jellyfinServer", base);
        MediaHooks h = st_hooks(&st);
        Jellyfin *jf = jellyfin_new(loop, work, &h);
        jellyfin_set_link_poll_ms(jf, 10);
        g_fake_now = 1000000LL;
        util_set_clock_fn(fake_clock);
        StatusRes r = sync_start_link(loop, jf);
        cJSON_Delete(r.status);
        CHECK(reached(loop, &mode), "34: the server is signing it in");
        g_fake_now += 11 * 60 * 1000LL; /* ...which takes until after the code's 10 minutes */
        cJSON *now = jellyfin_status(jf);
        CHECK(strcmp(jstr(cJSON_GetObjectItemCaseSensitive(now, "pending"), "code"), "123456") == 0,
              "34: a look meanwhile doesn't end it");
        cJSON_Delete(now);
        release(&mode, 200, "{\"AccessToken\":\"tok\",\"User\":{\"Id\":\"u1\",\"Name\":\"Ann\"}}");
        int connected = 0;
        int64_t dl = monotonic_ms() + 3000;
        while (!connected && monotonic_ms() < dl) {
            loop_step(loop, 15);
            cJSON *st2 = jellyfin_status(jf);
            connected = jbool(st2, "connected");
            cJSON_Delete(st2);
        }
        CHECK(connected, "34: signed in");
        util_set_clock_fn(NULL);
        jellyfin_free(jf);
        cJSON_Delete(st.cfg);
    }

    /* 35. a list that arrives after signing out isn't kept, nor shown */
    {
        reset_mode(&mode);
        mode.hold_path = "/Shows/NextUp";
        Store st = { .cfg = signed_in_cfg(base) };
        MediaHooks h = st_hooks(&st);
        Jellyfin *jf = jellyfin_new(loop, work, &h);
        ItemsRes r = { 0 };
        CHECK(jellyfin_items(jf, 0, on_items, &r) == 0, "35: start");
        CHECK(reached(loop, &mode), "35: the server is still answering");
        StatusRes out = sync_disconnect(loop, jf);
        cJSON_Delete(out.status);
        char next[1024];
        snprintf(next, sizeof next, "{\"Items\":[%s]}", NEXT_JSON);
        release(&mode, 200, next);
        int64_t dl = monotonic_ms() + 3000;
        while (!r.done && monotonic_ms() < dl) loop_step(loop, 10);
        CHECK(r.done && !r.err[0] && cJSON_GetArraySize(r.items) == 0, "35: nothing shown");
        cJSON_Delete(r.items);
        ItemsRes again = sync_items(loop, jf, 0);
        CHECK(cJSON_GetArraySize(again.items) == 0, "35: signed out: nothing of that account's");
        cJSON_Delete(again.items);
        jellyfin_free(jf);
        cJSON_Delete(st.cfg);
    }

    /* 36. a token refused after signing in again doesn't sign the new sign-in out */
    {
        reset_mode(&mode);
        mode.hold_path = "/UserItems/Resume";
        Store st = { .cfg = signed_in_cfg(base) };
        MediaHooks h = st_hooks(&st);
        Jellyfin *jf = jellyfin_new(loop, work, &h);
        ItemsRes r = { 0 };
        CHECK(jellyfin_items(jf, 0, on_items, &r) == 0, "36: start");
        CHECK(reached(loop, &mode), "36: asked");
        cJSON *acct = cJSON_GetObjectItemCaseSensitive(st.cfg, "jellyfin"); /* signed in again meanwhile, as another */
        cJSON_ReplaceItemInObjectCaseSensitive(acct, "token", cJSON_CreateString("tok2"));
        cJSON_ReplaceItemInObjectCaseSensitive(acct, "user", cJSON_CreateString("Bea"));
        cJSON *again = cJSON_Duplicate(acct, 1);
        release(&mode, 401, "{}");
        int64_t dl = monotonic_ms() + 3000;
        while (!r.done && monotonic_ms() < dl) loop_step(loop, 10);
        CHECK(r.done && !r.err[0] && cJSON_GetArraySize(r.items) == 0, "36: []");
        cJSON_Delete(r.items);
        const cJSON *kept = cJSON_GetObjectItemCaseSensitive(st.cfg, "jellyfin");
        CHECK(cJSON_Compare(kept, again, 1), "36: the answer was about the sign-in before");
        cJSON_Delete(again);
        jellyfin_free(jf);
        cJSON_Delete(st.cfg);
    }

    /* 37. a token too long to carry is refused, not cut short */
    {
        reset_mode(&mode);
        mode.approved = 1;
        mode.hold_path = "/Users/AuthenticateWithQuickConnect";
        Store st = { .cfg = cJSON_CreateObject() };
        cJSON_AddStringToObject(st.cfg, "jellyfinServer", base);
        MediaHooks h = st_hooks(&st);
        Jellyfin *jf = jellyfin_new(loop, work, &h);
        jellyfin_set_link_poll_ms(jf, 10);
        StatusRes r = sync_start_link(loop, jf);
        cJSON_Delete(r.status);
        CHECK(reached(loop, &mode), "37: asked to sign in");
        char body[MEDIA_TOKEN_MAX + 200];
        char tok[MEDIA_TOKEN_MAX + 1];
        memset(tok, 'a', sizeof tok - 1);
        tok[sizeof tok - 1] = '\0';
        snprintf(body, sizeof body, "{\"AccessToken\":\"%s\",\"User\":{\"Id\":\"u1\",\"Name\":\"Ann\"}}", tok);
        mode.approved = 0; /* (it would be asked again, and answered well) */
        release(&mode, 200, body);
        run_for(loop, 100);
        cJSON *now = jellyfin_status(jf);
        CHECK(!jbool(now, "connected"), "37: not connected");
        cJSON_Delete(now);
        CHECK(cJSON_GetObjectItemCaseSensitive(st.cfg, "jellyfin") == NULL, "37: nothing kept");
        cJSON_Delete(sync_disconnect(loop, jf).status);
        jellyfin_free(jf);
        cJSON_Delete(st.cfg);
    }

    /* 38. config.json can't be written: an approved code is asked about again until its sign-in can be kept, and one the
     * server refuses isn't signed out of */
    {
        reset_mode(&mode);
        mode.approved = 1;
        Store st = { .cfg = cJSON_CreateObject() };
        cJSON_AddStringToObject(st.cfg, "jellyfinServer", base);
        cJSON_AddStringToObject(st.cfg, "jellyfinDevice", "dev1");
        MediaHooks h = st_hooks(&st);
        Jellyfin *jf = jellyfin_new(loop, work, &h);
        jellyfin_set_link_poll_ms(jf, 10);
        StatusRes r = sync_start_link(loop, jf);
        cJSON_Delete(r.status);
        st.locked = 1;
        int64_t dl = monotonic_ms() + 3000;
        while (!logged(&st, "jellyfin: poll error " CONFIG_NOT_WRITTEN) && monotonic_ms() < dl) loop_step(loop, 10);
        CHECK(logged(&st, "jellyfin: poll error " CONFIG_NOT_WRITTEN), "38: the log says why");
        cJSON *now = jellyfin_status(jf);
        CHECK(!jbool(now, "connected") &&
              !strcmp(jstr(cJSON_GetObjectItemCaseSensitive(now, "pending"), "code"), "123456"),
              "38: not signed in, its code still on show");
        cJSON_Delete(now);
        st.locked = 0;
        int connected = 0;
        dl = monotonic_ms() + 3000;
        while (!connected && monotonic_ms() < dl) {
            loop_step(loop, 10);
            now = jellyfin_status(jf);
            connected = jbool(now, "connected");
            cJSON_Delete(now);
        }
        CHECK(connected, "38: signed in once it can be written");

        st.locked = 1;
        snprintf(mode.expired_path, sizeof mode.expired_path, "/Shows/NextUp");
        ItemsRes items = sync_items(loop, jf, 0);
        CHECK(!items.items && !strcmp(items.err, CONFIG_NOT_WRITTEN), "38: half a list isn't one: %s", items.err);
        mode.expired_all = 1;
        items = sync_items(loop, jf, 0);
        CHECK(!items.items && items.err[0], "38: a refused token: no list, and why (%s)", items.err);
        now = jellyfin_status(jf);
        CHECK(jbool(now, "connected"), "38: still signed in");
        cJSON_Delete(now);
        jellyfin_free(jf);
        cJSON_Delete(st.cfg);
    }

    /* 39. signed in again while the server is still being told of the sign-out: its answer changes nothing */
    {
        reset_mode(&mode);
        Store st = { .cfg = signed_in_cfg(base) };
        MediaHooks h = st_hooks(&st);
        Jellyfin *jf = jellyfin_new(loop, work, &h);
        jellyfin_set_link_poll_ms(jf, 10);
        mode.hold_path = "/Sessions/Logout";
        StatusRes out = { 0 };
        CHECK(jellyfin_disconnect(jf, on_status, &out) == 0 && reached(loop, &mode), "39: the server is told");
        mode.approved = 1;
        cJSON_AddStringToObject(st.cfg, "jellyfinServer", base);
        cJSON_Delete(sync_start_link(loop, jf).status);
        int connected = 0;
        for (int64_t dl = monotonic_ms() + 3000; !connected && monotonic_ms() < dl;) {
            loop_step(loop, 10);
            cJSON *now = jellyfin_status(jf);
            connected = jbool(now, "connected");
            cJSON_Delete(now);
        }
        CHECK(connected && !out.done, "39: signed in again, before it has answered");
        release(&mode, 200, "{}");
        for (int64_t dl = monotonic_ms() + 3000; !out.done && monotonic_ms() < dl;) loop_step(loop, 10);
        CHECK(out.done && jbool(out.status, "connected"), "39: and still after it");
        cJSON_Delete(out.status);
        jellyfin_free(jf);
        cJSON_Delete(st.cfg);
    }

    http_server_stop(srv);
    work_pool_free(work);
    loop_free(loop);
    http_client_global_cleanup();

    if (failures) {
        printf("jellyfin_test: %d failure(s)\n", failures);
        return 1;
    }
    printf("jellyfin_test: ok\n");
    return 0;
}

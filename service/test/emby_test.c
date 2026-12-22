/* Unit tests for service/src/emby.c: sign-in and sign-out, Continue Watching and the address it suggests,
 * the stillWanted=false race and localized problem formatting. */
#include "emby.h"
#include "http_server.h"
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

#define PASSWORD "a pass&word with \"quotes\" "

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

/* ------------------------------------------------------------------ stand-in Emby server */

typedef struct {
    char method[16];
    char path[256];
    char query[256];
    char auth[512];
    char body[1024];
} Hit;

typedef struct {
    int expired;
    int use_custom;
    int custom_status;
    char custom_type[64];
    char custom_extra_hdr[256];
    char custom_body[1024];

    Hit hits[64];
    int nhits;
} EmbyMode;

static const char EPISODE_JSON[] =
    "{\"Id\":\"e1\",\"Type\":\"Episode\",\"Name\":\"Pilot\",\"SeriesName\":\"Show\","
    "\"ParentIndexNumber\":1,\"IndexNumber\":2,\"RunTimeTicks\":30000000000,"
    "\"UserData\":{\"PlaybackPositionTicks\":12000000000},"
    "\"ImageTags\":{\"Primary\":\"p1\"},\"ParentBackdropItemId\":\"show1\","
    "\"ParentBackdropImageTags\":[\"bk1\"]}";

static const char NEXT_JSON[] =
    "{\"Id\":\"e2\",\"Type\":\"Episode\",\"Name\":\"Next\",\"SeriesName\":\"Show\","
    "\"ParentIndexNumber\":1,\"IndexNumber\":3,\"RunTimeTicks\":30000000000,"
    "\"UserData\":{\"PlaybackPositionTicks\":0},\"ImageTags\":{\"Primary\":\"p2\"}}";

static void emby_mock_handler(HttpReq *req, void *ctx)
{
    EmbyMode *m = ctx;
    if (m->nhits < 64) {
        Hit *h = &m->hits[m->nhits++];
        memset(h, 0, sizeof *h);
        snprintf(h->method, sizeof h->method, "%s", http_req_method(req));
        snprintf(h->path, sizeof h->path, "%s", http_req_path(req));
        snprintf(h->query, sizeof h->query, "%s", http_req_query(req));
        const char *xa = http_req_header(req, "X-Emby-Authorization");
        snprintf(h->auth, sizeof h->auth, "%s", xa ? xa : "");
        const char *b = http_req_body(req, NULL);
        snprintf(h->body, sizeof h->body, "%s", b ? b : "");
    }

    if (m->use_custom) {
        http_reply(req, m->custom_status,
                   m->custom_type[0] ? m->custom_type : "application/json",
                   m->custom_extra_hdr[0] ? m->custom_extra_hdr : NULL,
                   m->custom_body, strlen(m->custom_body));
        return;
    }

    const char *p = http_req_path(req);
    if (strcmp(p, "/emby/Users/AuthenticateByName") == 0) {
        cJSON *sent = http_req_json(req);
        const char *u = jstr(sent, "Username");
        const char *pw = jstr(sent, "Pw");
        if (!u[0]) {
            cJSON_Delete(sent);
            http_reply_text(req, 400, "text/plain", "Value cannot be null. (Parameter 'name')");
            return;
        }
        if (strcmp(u, "ann") != 0 || strcmp(pw, PASSWORD) != 0) {
            cJSON_Delete(sent);
            http_reply_text(req, 401, "text/plain", "Invalid username or password entered.");
            return;
        }
        cJSON_Delete(sent);
        http_reply_json_str(req, 200,
                            "{\"AccessToken\":\"tok\",\"ServerId\":\"s1\",\"User\":{\"Id\":\"u1\",\"Name\":\"Ann\"}}");
        return;
    }

    const char *xa = http_req_header(req, "X-Emby-Authorization");
    if (!xa || !strstr(xa, "Token=\"tok\"")) {
        http_reply_json_str(req, 401, "{}");
        return;
    }
    if (strcmp(p, "/emby/Sessions/Logout") == 0) {
        http_reply_empty(req, 204);
        return;
    }
    if (m->expired) {
        http_reply_json_str(req, 401, "{}");
        return;
    }
    if (strcmp(p, "/emby/Users/u1/Items/Resume") == 0) {
        char buf[1024];
        snprintf(buf, sizeof buf, "{\"Items\":[%s]}", EPISODE_JSON);
        http_reply_json_str(req, 200, buf);
        return;
    }
    if (strcmp(p, "/emby/Shows/NextUp") == 0) {
        char buf[2048];
        snprintf(buf, sizeof buf, "{\"Items\":[%s,%s]}", EPISODE_JSON, NEXT_JSON);
        http_reply_json_str(req, 200, buf);
        return;
    }
    http_reply_empty(req, 404);
}

/* ------------------------------------------------------------------ store & sync helpers */

typedef struct {
    cJSON *cfg;
    int locked; /* it can't be written */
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
    if (s->locked) return -1;
    cJSON_Delete(s->cfg);
    s->cfg = cJSON_Duplicate(cfg, 1);
    return 0;
}

static void st_log(const char *line, void *ctx)
{
    Store *s = ctx;
    if (s->nlogs < 64) snprintf(s->logs[s->nlogs++], sizeof s->logs[0], "%s", line);
}

static int logs_contain(const Store *s, const char *needle)
{
    for (int i = 0; i < s->nlogs; i++) {
        if (strstr(s->logs[i], needle)) return 1;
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
    cJSON *e = cJSON_CreateObject();
    cJSON_AddStringToObject(e, "url", base);
    cJSON_AddStringToObject(e, "name", "Emby");
    cJSON_AddStringToObject(e, "userId", "u1");
    cJSON_AddStringToObject(e, "user", "Ann");
    cJSON_AddStringToObject(e, "token", "tok");
    cJSON_AddItemToObject(cfg, "emby", e);
    cJSON_AddStringToObject(cfg, "embyDevice", "dev1");
    cJSON_AddStringToObject(cfg, "embyServer", base);
    return cfg;
}

typedef struct {
    int done;
    cJSON *status;
    LangProblem *err;
} SignInRes;

static void on_signin(Loop *loop, cJSON *status, LangProblem *err, void *ctx)
{
    (void)loop;
    SignInRes *r = ctx;
    r->done = 1;
    r->status = status;
    r->err = err;
}

static SignInRes run_sign_in(Loop *loop, Emby *emby, const char *url, const char *user,
                             const char *pw, EmbyStillWantedFn wanted, void *wctx)
{
    SignInRes r = { 0 };
    CHECK(emby_sign_in(emby, url, user, pw, wanted, wctx, on_signin, &r) == 0, "emby_sign_in start");
    int64_t deadline = monotonic_ms() + 5000;
    while (!r.done && monotonic_ms() < deadline) loop_step(loop, 20);
    CHECK(r.done == 1, "sign_in completed");
    return r;
}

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

typedef struct {
    int done;
    char url[1024];
} SuggestRes;

static void on_suggest(Loop *loop, const char *url, void *ctx)
{
    (void)loop;
    SuggestRes *r = ctx;
    r->done = 1;
    snprintf(r->url, sizeof r->url, "%s", url ? url : "");
}

typedef struct {
    int done;
    cJSON *status;
    char err[256];
} DisconnRes;

static void on_disconn(Loop *loop, cJSON *status, const char *err, void *ctx)
{
    (void)loop;
    DisconnRes *r = ctx;
    r->done = 1;
    r->status = status;
    snprintf(r->err, sizeof r->err, "%s", err ? err : "");
}

static int return_false(void *ctx) { (void)ctx; return 0; }

typedef struct {
    int asked_count;
    char asked_payload[64];
    int asked_port;
    char asked_addr[64];
    const char *const *answers;
    int nanswers;
} MockNet;

static void mock_discover(const char *payload, int port, const char *addr,
                          MediaDiscoverFeedFn feed, void *feed_ctx, void *ctx)
{
    MockNet *n = ctx;
    n->asked_count++;
    snprintf(n->asked_payload, sizeof n->asked_payload, "%s", payload);
    n->asked_port = port;
    snprintf(n->asked_addr, sizeof n->asked_addr, "%s", addr);
    for (int i = 0; i < n->nanswers; i++) {
        feed(n->answers[i], strlen(n->answers[i]), feed_ctx);
    }
}

static int is_16_hex(const char *s)
{
    if (!s || strlen(s) != 16) return 0;
    for (int i = 0; i < 16; i++) {
        char c = s[i];
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) return 0;
    }
    return 1;
}

static void reset_mode(EmbyMode *m)
{
    memset(m, 0, sizeof *m);
}

static void set_custom(EmbyMode *m, int status, const char *type, const char *extra_hdr, const char *body)
{
    m->use_custom = 1;
    m->custom_status = status;
    snprintf(m->custom_type, sizeof m->custom_type, "%s", type ? type : "application/json");
    snprintf(m->custom_extra_hdr, sizeof m->custom_extra_hdr, "%s", extra_hdr ? extra_hdr : "");
    snprintf(m->custom_body, sizeof m->custom_body, "%s", body ? body : "");
}

int main(void)
{
    Loop *loop = loop_new();
    WorkPool *work = work_pool_new(loop, 4);
    EmbyMode mode;
    reset_mode(&mode);

    HttpServer *srv = http_server_start(loop, "127.0.0.1", 0, emby_mock_handler, &mode);
    CHECK(srv != NULL, "mock emby server started");
    char base[64];
    snprintf(base, sizeof base, "http://127.0.0.1:%d", http_server_port(srv));

    /* 1. signing in keeps the server's token, and the password nowhere */
    {
        reset_mode(&mode);
        Store st = { .cfg = cJSON_CreateObject() };
        MediaHooks h = st_hooks(&st);
        Emby *emby = emby_new(loop, work, &h);

        cJSON *s0 = emby_status(emby);
        CHECK(jbool(s0, "connected") == 0, "1: starts disconnected");
        cJSON_Delete(s0);

        SignInRes r = run_sign_in(loop, emby, base, "ann", PASSWORD, NULL, NULL);
        CHECK(!r.err && r.status != NULL, "1: sign-in ok");
        CHECK(mode.nhits == 1, "1: 1 HTTP hit");
        CHECK(strcmp(mode.hits[0].method, "POST") == 0 &&
              strcmp(mode.hits[0].path, "/emby/Users/AuthenticateByName") == 0 &&
              mode.hits[0].query[0] == '\0', "1: POST path & empty query");
        cJSON *sent_body = cJSON_Parse(mode.hits[0].body);
        CHECK(strcmp(jstr(sent_body, "Username"), "ann") == 0 &&
              strcmp(jstr(sent_body, "Pw"), PASSWORD) == 0, "1: JSON body matches");
        CHECK(cJSON_GetArraySize(sent_body) == 2, "1: and nothing else in the body");
        cJSON_Delete(sent_body);

        const char *xa = mode.hits[0].auth;
        const char *dev_tag = strstr(xa, "DeviceId=\"");
        char dev_id[32] = "";
        if (dev_tag) snprintf(dev_id, 17, "%s", dev_tag + 10);
        char want_auth[256];
        snprintf(want_auth, sizeof want_auth,
                 "MediaBrowser Client=\"Home+\", Device=\"LG TV\", DeviceId=\"%s\", Version=\"test\"", dev_id);
        CHECK(is_16_hex(dev_id) && strcmp(xa, want_auth) == 0, "1: X-Emby-Authorization '%s'", xa);

        const cJSON *saved = cJSON_GetObjectItemCaseSensitive(st.cfg, "emby");
        CHECK(strcmp(jstr(saved, "url"), base) == 0 &&
              strcmp(jstr(saved, "name"), "Emby") == 0 &&
              strcmp(jstr(saved, "userId"), "u1") == 0 &&
              strcmp(jstr(saved, "user"), "Ann") == 0 &&
              strcmp(jstr(saved, "token"), "tok") == 0, "1: saved account matches");
        CHECK(cJSON_GetArraySize(saved) == 5, "1: and nothing else kept");
        CHECK(jbool(r.status, "connected") == 1 && strcmp(jstr(r.status, "user"), "Ann") == 0, "1: status connected");

        char *cfg_s = cJSON_PrintUnformatted(st.cfg);
        char *st_s = cJSON_PrintUnformatted(r.status);
        CHECK(!strstr(cfg_s, "pass&word"), "1: password not in config");
        CHECK(!strstr(st_s, "pass&word"), "1: password not in status");
        CHECK(!logs_contain(&st, "pass&word"), "1: password not in log");
        CHECK(st.nlogs > 0 && !logs_contain(&st, "tok"), "1: token not in log");
        free(cfg_s);
        free(st_s);
        cJSON_Delete(r.status);
        emby_free(emby);
        cJSON_Delete(st.cfg);
    }

    /* 2. a user without a password signs in too */
    {
        reset_mode(&mode);
        set_custom(&mode, 200, "application/json", NULL,
                   "{\"AccessToken\":\"tok\",\"User\":{\"Id\":\"u2\",\"Name\":\"Guest\"}}");
        Store st = { .cfg = cJSON_CreateObject() };
        MediaHooks h = st_hooks(&st);
        Emby *emby = emby_new(loop, work, &h);

        SignInRes r1 = run_sign_in(loop, emby, base, "guest", "", NULL, NULL);
        CHECK(!r1.err && r1.status != NULL, "2: empty pw ok");
        cJSON *b1 = cJSON_Parse(mode.hits[mode.nhits - 1].body);
        cJSON *want1 = cJSON_Parse("{\"Username\":\"guest\",\"Pw\":\"\"}");
        CHECK(cJSON_Compare(b1, want1, 1), "2: Pw empty, and nothing else in the body");
        cJSON_Delete(want1);
        cJSON_Delete(b1);
        CHECK(strcmp(jstr(cJSON_GetObjectItemCaseSensitive(st.cfg, "emby"), "user"), "Guest") == 0, "2: Guest");
        cJSON_Delete(r1.status);

        set_custom(&mode, 200, "application/json", NULL,
                   "{\"AccessToken\":\"tok\",\"User\":{\"Id\":\"u2\"}}");
        SignInRes r2 = run_sign_in(loop, emby, base, "guest", "", NULL, NULL);
        CHECK(!r2.err && strcmp(jstr(r2.status, "user"), "guest") == 0, "2: fallback typed user");
        cJSON_Delete(r2.status);

        emby_free(emby);
        cJSON_Delete(st.cfg);
    }

    /* 3. what went wrong is told apart, and nothing is kept */
    {
        reset_mode(&mode);
        Store st = { .cfg = cJSON_CreateObject() };
        MediaHooks h = st_hooks(&st);
        Emby *emby = emby_new(loop, work, &h);

        /* wrong password -> 401 */
        SignInRes r = run_sign_in(loop, emby, base, "ann", "wrong", NULL, NULL);
        CHECK(r.err && strstr(problem_message(r.err), "Wrong user name or password"), "3: 401");
        problem_free(r.err);

        /* empty user -> not sent over network */
        mode.nhits = 0;
        r = run_sign_in(loop, emby, base, "", PASSWORD, NULL, NULL);
        CHECK(r.err && strstr(problem_message(r.err), "Wrong user name or password"), "3: empty user");
        CHECK(mode.nhits == 0, "3: password not sent without user");
        problem_free(r.err);

        /* missing scheme */
        r = run_sign_in(loop, emby, "den:8096", "ann", PASSWORD, NULL, NULL);
        CHECK(r.err && strstr(problem_message(r.err), "must start with http"), "3: no scheme");
        problem_free(r.err);

        /* empty URL */
        r = run_sign_in(loop, emby, "", "ann", PASSWORD, NULL, NULL);
        CHECK(r.err && strstr(problem_message(r.err), "valid server URL"), "3: empty url");
        problem_free(r.err);

        /* unreachable server */
        r = run_sign_in(loop, emby, "http://127.0.0.1:1", "ann", PASSWORD, NULL, NULL);
        CHECK(r.err && strstr(problem_message(r.err), "couldn\xE2\x80\x99t reach that server"),
              "3: unreachable '%s'", r.err ? problem_message(r.err) : "");
        problem_free(r.err);

        /* non-Emby responses */
        struct { int status; const char *type; const char *body; } bads[] = {
            { 404, "application/json", "{}" },
            { 200, "text/html", "<html>" },
            { 200, "application/json", "{}" },
            { 200, "application/json", "{\"AccessToken\":\"tok\"}" },
            { 200, "application/json", "{\"AccessToken\":\"tok\",\"User\":{}}" }
        };
        for (size_t i = 0; i < sizeof bads / sizeof bads[0]; i++) {
            set_custom(&mode, bads[i].status, bads[i].type, NULL, bads[i].body);
            r = run_sign_in(loop, emby, base, "ann", PASSWORD, NULL, NULL);
            CHECK(r.err && strstr(problem_message(r.err), "doesn\xE2\x80\x99t look like an Emby server"),
                  "3: non-emby #%zu '%s'", i, r.err ? problem_message(r.err) : "");
            problem_free(r.err);
        }

        /* 500 error */
        set_custom(&mode, 500, "application/json", NULL, "{}");
        r = run_sign_in(loop, emby, base, "ann", PASSWORD, NULL, NULL);
        CHECK(r.err && strstr(problem_message(r.err), "couldn\xE2\x80\x99t sign in there (500)"),
              "3: 500 '%s'", r.err ? problem_message(r.err) : "");
        problem_free(r.err);

        /* 302 redirect MUST NOT be followed */
        char loc_hdr[128];
        snprintf(loc_hdr, sizeof loc_hdr, "Location: %s/elsewhere\r\n", base);
        set_custom(&mode, 302, "text/plain", loc_hdr, "");
        mode.nhits = 0;
        r = run_sign_in(loop, emby, base, "ann", PASSWORD, NULL, NULL);
        CHECK(r.err && strstr(problem_message(r.err), "couldn\xE2\x80\x99t sign in there (302)"),
              "3: 302 '%s'", r.err ? problem_message(r.err) : "");
        CHECK(mode.nhits == 1, "3: redirect not followed (hits=%d)", mode.nhits);
        problem_free(r.err);

        CHECK(cJSON_GetObjectItemCaseSensitive(st.cfg, "emby") == NULL, "3: no account saved");
        CHECK(cJSON_GetObjectItemCaseSensitive(st.cfg, "embyServer") == NULL, "3: failed url not saved");
        CHECK(!logs_contain(&st, "pass&word"), "3: password never logged");

        emby_free(emby);
        cJSON_Delete(st.cfg);
    }

    /* 4. a sign-in that fails leaves the one there was (+ stillWanted=false race) */
    {
        reset_mode(&mode);
        Store st = { .cfg = signed_in_cfg(base) };
        MediaHooks h = st_hooks(&st);
        Emby *emby = emby_new(loop, work, &h);

        SignInRes r = run_sign_in(loop, emby, base, "ann", "wrong", NULL, NULL);
        CHECK(r.err != NULL, "4: wrong pw rejected");
        problem_free(r.err);
        const cJSON *saved = cJSON_GetObjectItemCaseSensitive(st.cfg, "emby");
        cJSON *was = signed_in_cfg(base);
        CHECK(cJSON_Compare(saved, cJSON_GetObjectItemCaseSensitive(was, "emby"), 1), "4: existing sign-in untouched");
        cJSON_Delete(was);

        /* stillWanted returning 0 discards late sign-in */
        Store st2 = { .cfg = cJSON_CreateObject() };
        MediaHooks h2 = st_hooks(&st2);
        Emby *emby2 = emby_new(loop, work, &h2);
        SignInRes r2 = run_sign_in(loop, emby2, base, "ann", PASSWORD, return_false, NULL);
        CHECK(!r2.err && jbool(r2.status, "connected") == 0, "4b: stillWanted=0 not saved");
        CHECK(cJSON_GetObjectItemCaseSensitive(st2.cfg, "emby") == NULL, "4b: config untouched");
        cJSON_Delete(r2.status);
        emby_free(emby2);
        cJSON_Delete(st2.cfg);

        emby_free(emby);
        cJSON_Delete(st.cfg);
    }

    /* 5. an address copied from the browser Emby is open in */
    {
        const char *ends[] = {
            "/", "/web/index.html#!/home", "/web/index.html?x=1#!/home",
            "/emby", "/emby/", "/emby/web/index.html", "/WEB"
        };
        for (size_t i = 0; i < sizeof ends / sizeof ends[0]; i++) {
            reset_mode(&mode);
            Store st = { .cfg = cJSON_CreateObject() };
            MediaHooks h = st_hooks(&st);
            Emby *emby = emby_new(loop, work, &h);
            char typed[256];
            snprintf(typed, sizeof typed, "  %s%s ", base, ends[i]);
            SignInRes r = run_sign_in(loop, emby, typed, "ann", PASSWORD, NULL, NULL);
            CHECK(!r.err && r.status != NULL, "5: trim %s ok", ends[i]);
            CHECK(strcmp(jstr(cJSON_GetObjectItemCaseSensitive(st.cfg, "emby"), "url"), base) == 0,
                  "5: trimmed url '%s' for '%s'", jstr(cJSON_GetObjectItemCaseSensitive(st.cfg, "emby"), "url"), ends[i]);
            cJSON_Delete(r.status);
            emby_free(emby);
            cJSON_Delete(st.cfg);
        }

        /* reverse proxy subpath preserved */
        reset_mode(&mode);
        set_custom(&mode, 200, "application/json", NULL,
                   "{\"AccessToken\":\"tok\",\"User\":{\"Id\":\"u1\",\"Name\":\"Ann\"}}");
        Store st = { .cfg = cJSON_CreateObject() };
        MediaHooks h = st_hooks(&st);
        Emby *emby = emby_new(loop, work, &h);
        char sub[128], want_sub[128];
        snprintf(sub, sizeof sub, "%s/media/", base);
        snprintf(want_sub, sizeof want_sub, "%s/media", base);
        SignInRes r = run_sign_in(loop, emby, sub, "ann", PASSWORD, NULL, NULL);
        CHECK(!r.err && strcmp(jstr(cJSON_GetObjectItemCaseSensitive(st.cfg, "emby"), "url"), want_sub) == 0,
              "5: subpath kept");
        CHECK(strcmp(mode.hits[mode.nhits - 1].path, "/media/emby/Users/AuthenticateByName") == 0,
              "5: auth hit subpath '%s'", mode.hits[mode.nhits - 1].path);
        cJSON_Delete(r.status);
        emby_free(emby);
        cJSON_Delete(st.cfg);
    }

    /* 5b. the address's folders, as a browser reads them */
    {
        static const struct { const char *typed, *want; } cases[] = {
            { "http://Example.COM:80/a b/", "http://example.com/a%20b" },
            { "http://host/media/./x/../web/index.html", "http://host/media" },
            { "http://host\\media\\web\\index.html", "http://host/media" },
            { "HTTP://host:8096/emby//", "http://host:8096" },
            { "http://host/caf\xC3\xA9/", "http://host/caf%C3%A9" },
            { "http://[::1]:8096/x/%2e%2E/y", "http://[::1]:8096/y" },
            { "https://u:p@host:443/{id}/", "https://host/%7Bid%7D" },
            { "http://host/a\tb/", "http://host/ab" },
            { "http://host/..", "http://host" },
        };
        for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
            char out[256] = "";
            LangProblem *err = NULL;
            int rc = emby_base_url(cases[i].typed, out, sizeof out, &err);
            CHECK(rc == 0 && strcmp(out, cases[i].want) == 0, "5b.%zu: '%s' not '%s'", i, out, cases[i].want);
            problem_free(err);
        }
    }

    /* 6. what you're partway through, then the next episodes, from its own routes */
    {
        reset_mode(&mode);
        Store st = { .cfg = signed_in_cfg(base) };
        MediaHooks h = st_hooks(&st);
        Emby *emby = emby_new(loop, work, &h);

        ItemsRes ir = { 0 };
        CHECK(emby_items(emby, 0, on_items, &ir) == 0, "6: items start");
        while (!ir.done) loop_step(loop, 20);
        CHECK(!ir.err[0] && cJSON_GetArraySize(ir.items) == 2, "6: 2 items");
        CHECK(mode.nhits == 2 &&
              strcmp(mode.hits[0].path, "/emby/Users/u1/Items/Resume") == 0 &&
              strcmp(mode.hits[1].path, "/emby/Shows/NextUp") == 0, "6: routes");
        const cJSON *i0 = cJSON_GetArrayItem(ir.items, 0);
        const cJSON *i1 = cJSON_GetArrayItem(ir.items, 1);
        CHECK(strcmp(jstr(i0, "id"), "e1") == 0 && strcmp(jstr(i0, "source"), "emby") == 0, "6: e1");
        CHECK(strcmp(jstr(i1, "id"), "e2") == 0 && strcmp(jstr(i1, "source"), "emby") == 0, "6: e2");
        CHECK(strcmp(jstr(i0, "name"), "Show") == 0 && fabs(jnum(i0, "progress") - 0.4) < 1e-9, "6: fields");
        char want_bg[256], want_th[256];
        snprintf(want_bg, sizeof want_bg, "%s/emby/Items/show1/Images/Backdrop?maxWidth=1920&quality=85&tag=bk1&api_key=tok", base);
        snprintf(want_th, sizeof want_th, "%s/emby/Items/e1/Images/Primary?maxWidth=480&quality=85&tag=p1&api_key=tok", base);
        CHECK(strcmp(jstr(i0, "background"), want_bg) == 0, "6: bg");
        CHECK(strcmp(jstr(i0, "thumbnail"), want_th) == 0, "6: thumb");
        cJSON_Delete(ir.items);
        emby_free(emby);
        cJSON_Delete(st.cfg);
    }

    /* 7. not signed in, it has nothing and asks nobody */
    {
        reset_mode(&mode);
        Store st = { .cfg = cJSON_CreateObject() };
        MediaHooks h = st_hooks(&st);
        Emby *emby = emby_new(loop, work, &h);
        ItemsRes ir = { 0 };
        CHECK(emby_items(emby, 0, on_items, &ir) == 0, "7: items start");
        while (!ir.done) loop_step(loop, 20);
        CHECK(!ir.err[0] && cJSON_GetArraySize(ir.items) == 0 && mode.nhits == 0, "7: empty & no network");
        cJSON_Delete(ir.items);
        emby_free(emby);
        cJSON_Delete(st.cfg);
    }

    /* 8. a token the server turns down signs out */
    {
        reset_mode(&mode);
        mode.expired = 1;
        Store st = { .cfg = signed_in_cfg(base) };
        MediaHooks h = st_hooks(&st);
        Emby *emby = emby_new(loop, work, &h);
        ItemsRes ir = { 0 };
        CHECK(emby_items(emby, 0, on_items, &ir) == 0, "8: items start");
        while (!ir.done) loop_step(loop, 20);
        CHECK(!ir.err[0] && cJSON_GetArraySize(ir.items) == 0, "8: empty");
        CHECK(cJSON_GetObjectItemCaseSensitive(st.cfg, "emby") == NULL, "8: removed from cfg");
        cJSON *s = emby_status(emby);
        CHECK(jbool(s, "connected") == 0, "8: disconnected");
        cJSON_Delete(s);
        cJSON_Delete(ir.items);
        emby_free(emby);
        cJSON_Delete(st.cfg);
    }

    /* 9. signing out ends the session on the server too, and keeps its address for next time */
    {
        reset_mode(&mode);
        Store st = { .cfg = signed_in_cfg(base) };
        MediaHooks h = st_hooks(&st);
        Emby *emby = emby_new(loop, work, &h);
        DisconnRes dr = { 0 };
        CHECK(emby_disconnect(emby, on_disconn, &dr) == 0, "9: disconnect start");
        while (!dr.done) loop_step(loop, 20);
        CHECK(jbool(dr.status, "connected") == 0, "9: disconnected");
        CHECK(mode.nhits > 0 &&
              strcmp(mode.hits[mode.nhits - 1].method, "POST") == 0 &&
              strcmp(mode.hits[mode.nhits - 1].path, "/emby/Sessions/Logout") == 0 &&
              strstr(mode.hits[mode.nhits - 1].auth, "Token=\"tok\"") != NULL, "9: logout sent");
        CHECK(cJSON_GetObjectItemCaseSensitive(st.cfg, "emby") == NULL, "9: account gone");
        cJSON_Delete(dr.status);

        SuggestRes sr = { 0 };
        CHECK(emby_suggest(emby, on_suggest, &sr) == 0, "9: suggest start");
        while (!sr.done) loop_step(loop, 20);
        CHECK(strcmp(sr.url, base) == 0, "9: suggests last url '%s'", sr.url);
        emby_free(emby);
        cJSON_Delete(st.cfg);
    }

    /* 10. the address to suggest is the last one signed in at, else a server's on the network */
    {
        static const char *const answers[] = {
            "{\"Id\":\"tv\",\"Address\":\"http://127.0.0.1:8096\",\"Name\":\"This TV\"}",
            "{\"Id\":\"a\",\"Address\":\"http://192.168.1.20:8096/\",\"Name\":\"Den\"}"
        };
        MockNet net = { .answers = answers, .nanswers = 2 };

        Store st1 = { .cfg = cJSON_CreateObject() };
        cJSON_AddStringToObject(st1.cfg, "embyServer", "http://den:8096");
        MediaHooks h1 = st_hooks(&st1);
        Emby *e1 = emby_new(loop, work, &h1);
        media_server_set_discover_mock(emby_server(e1), mock_discover, &net);
        SuggestRes sr1 = { 0 };
        CHECK(emby_suggest(e1, on_suggest, &sr1) == 0, "10a: suggest");
        while (!sr1.done) loop_step(loop, 20);
        CHECK(strcmp(sr1.url, "http://den:8096") == 0 && net.asked_count == 0, "10a: saved url, no UDP");
        emby_free(e1);
        cJSON_Delete(st1.cfg);

        Store st2 = { .cfg = cJSON_CreateObject() };
        MediaHooks h2 = st_hooks(&st2);
        Emby *e2 = emby_new(loop, work, &h2);
        media_server_set_discover_mock(emby_server(e2), mock_discover, &net);
        SuggestRes sr2 = { 0 };
        CHECK(emby_suggest(e2, on_suggest, &sr2) == 0, "10b: suggest");
        while (!sr2.done) loop_step(loop, 20);
        CHECK(strcmp(sr2.url, "http://192.168.1.20:8096") == 0, "10b: skipped loopback '%s'", sr2.url);
        CHECK(net.asked_count == 1 &&
              strcmp(net.asked_payload, "who is EmbyServer?") == 0 &&
              net.asked_port == 7359 &&
              strcmp(net.asked_addr, "255.255.255.255") == 0, "10b: exact UDP broadcast");
        emby_free(e2);
        cJSON_Delete(st2.cfg);
    }

    /* 11. with no server on the network, there's no address to suggest */
    {
        MockNet net = { .answers = NULL, .nanswers = 0 };
        Store st = { .cfg = cJSON_CreateObject() };
        MediaHooks h = st_hooks(&st);
        Emby *emby = emby_new(loop, work, &h);
        media_server_set_discover_mock(emby_server(emby), mock_discover, &net);
        SuggestRes sr = { 0 };
        CHECK(emby_suggest(emby, on_suggest, &sr) == 0, "11: suggest");
        while (!sr.done) loop_step(loop, 20);
        CHECK(sr.url[0] == '\0', "11: empty suggest");
        emby_free(emby);
        cJSON_Delete(st.cfg);
    }

    /* 12. config.json can't be written: that's why it isn't signed in, or still is */
    {
        reset_mode(&mode);
        Store st = { .cfg = cJSON_CreateObject() };
        cJSON_AddStringToObject(st.cfg, "embyDevice", "dev1");
        MediaHooks h = st_hooks(&st);
        Emby *emby = emby_new(loop, work, &h);
        st.locked = 1;
        SignInRes r = run_sign_in(loop, emby, base, "ann", PASSWORD, NULL, NULL);
        CHECK(!r.status && r.err && !strcmp(problem_message(r.err), CONFIG_NOT_WRITTEN), "12: the page is told why");
        problem_free(r.err);
        CHECK(!cJSON_GetObjectItemCaseSensitive(st.cfg, "emby"), "12: not signed in");
        st.locked = 0;
        r = run_sign_in(loop, emby, base, "ann", PASSWORD, NULL, NULL);
        CHECK(r.status && !r.err, "12: signed in once it can be written");
        cJSON_Delete(r.status);

        st.locked = 1;
        DisconnRes dr = { 0 };
        CHECK(emby_disconnect(emby, on_disconn, &dr) == 0, "12: signing out");
        int64_t dl = monotonic_ms() + 3000;
        while (!dr.done && monotonic_ms() < dl) loop_step(loop, 10);
        CHECK(dr.done && !dr.status && !strcmp(dr.err, CONFIG_NOT_WRITTEN), "12: told why not: %s", dr.err);
        for (int i = 0; i < mode.nhits; i++) CHECK(!strstr(mode.hits[i].path, "Logout"), "12: the server wasn't told");
        mode.expired = 1;
        ItemsRes ir = { 0 };
        CHECK(emby_items(emby, 0, on_items, &ir) == 0, "12: its list");
        dl = monotonic_ms() + 3000;
        while (!ir.done && monotonic_ms() < dl) loop_step(loop, 10);
        CHECK(ir.done && !ir.items && ir.err[0], "12: a refused token: no list, and why (%s)", ir.err);
        CHECK(cJSON_GetObjectItemCaseSensitive(st.cfg, "emby") != NULL, "12: still signed in");
        emby_free(emby);
        cJSON_Delete(st.cfg);
    }

    http_server_stop(srv);
    work_pool_free(work);
    loop_free(loop);
    http_client_global_cleanup();

    if (failures) {
        printf("emby_test: %d failure(s)\n", failures);
        return 1;
    }
    printf("emby_test: ok\n");
    return 0;
}

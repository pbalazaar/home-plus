/* Home+ native service: unit tests for keys.{c,h} (service/keys.js + test/keys-page.test.js +
 * test/lang-words.test.js keys-page parity). */
#include "keys.h"

#include <arpa/inet.h>
#include <ctype.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

#include "http_client.h"
#include "lang.h"
#include "loop.h"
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

/* ------------------------------------------------------------------ async HTTP helper */

typedef struct {
    int done;
    HttpClientResp resp;
} FetchWait;

static void on_fetch_done(Loop *loop, HttpClientResp *resp, void *ctx)
{
    (void)loop;
    FetchWait *fw = ctx;
    fw->resp = *resp;
    memset(resp, 0, sizeof *resp);
    fw->done = 1;
}

static void pump_until(Loop *loop, const int *flag, int max_ms)
{
    int64_t end = monotonic_ms() + max_ms;
    while (!*flag && monotonic_ms() < end) loop_step(loop, 10);
}

static void pump_ms(Loop *loop, int ms)
{
    int64_t end = monotonic_ms() + ms;
    while (monotonic_ms() < end) {
        int64_t rem = end - monotonic_ms();
        loop_step(loop, rem > 10 ? 10 : (int)(rem > 0 ? rem : 1));
    }
}

static void fetch_sync_on_loop(Loop *loop, WorkPool *pool, const char *url,
                               const char *form_body, HttpClientResp *out)
{
    memset(out, 0, sizeof *out);
    HttpClientReq req;
    memset(&req, 0, sizeof req);
    req.method = form_body ? "POST" : "GET";
    req.url = url;
    req.body = form_body;
    req.body_len = form_body ? strlen(form_body) : 0;
    req.content_type = form_body ? "application/x-www-form-urlencoded" : NULL;
    req.timeout_ms = 5000;
    req.deadline_ms = 5000;

    FetchWait fw;
    memset(&fw, 0, sizeof fw);
    WorkId id = http_fetch_async(pool, loop, &req, on_fetch_done, &fw);
    if (!id) return;
    pump_until(loop, &fw.done, 5000);
    *out = fw.resp;
}

static char *form_encode_kv(const char *const *keys, const char *const *vals, size_t n)
{
    StrBuf sb;
    sb_init(&sb);
    for (size_t i = 0; i < n; i++) {
        if (i > 0) sb_putc(&sb, '&');
        char *ek = url_encode(keys[i]);
        char *ev = url_encode(vals[i]);
        sb_puts(&sb, ek ? ek : "");
        sb_putc(&sb, '=');
        sb_puts(&sb, ev ? ev : "");
        free(ek);
        free(ev);
    }
    return sb_take(&sb);
}

/* ------------------------------------------------------------------ mock backend */

typedef struct {
    int tmdb_set;
    int trakt_set;
    int youtube_set;
    char jellyfin_url[256];
    int emby_connected;

    char saved_tmdb[128];
    char saved_trakt_id[128];
    char saved_trakt_secret[128];
    char saved_yt_id[128];
    char saved_yt_secret[128];
    char saved_emby_url[256];
    char saved_emby_user[128];
    char saved_emby_pass[128];

    char suggest_value[256];
    int suggest_defer;
    KeysStrCb pending_suggest_cb;
    void *pending_suggest_ctx;

    int tmdb_defer;
    KeysDoneCb pending_tmdb_cb;
    void *pending_tmdb_ctx;
    char pending_tmdb_key[128];

    int emby_defer;
    KeysDoneCb pending_emby_cb;
    void *pending_emby_ctx;
    KeysStillOpenFn pending_emby_still_open;
    void *pending_emby_still_ctx;

    int emit_count;
    char last_emit[64];

    int force_lang_errors;
} MockState;

static int m_tmdb_configured(void *ctx) { return ((MockState *)ctx)->tmdb_set; }
static int m_trakt_configured(void *ctx) { return ((MockState *)ctx)->trakt_set; }
static int m_youtube_configured(void *ctx) { return ((MockState *)ctx)->youtube_set; }
static const char *m_jellyfin_url(void *ctx) { return ((MockState *)ctx)->jellyfin_url; }
static int m_emby_connected(void *ctx) { return ((MockState *)ctx)->emby_connected; }

static void m_emit(const char *ev, void *ctx)
{
    MockState *m = ctx;
    m->emit_count++;
    snprintf(m->last_emit, sizeof m->last_emit, "%s", ev ? ev : "");
}

static void m_tmdb_set_key(const char *key, KeysDoneCb done, void *done_ctx, void *ctx)
{
    MockState *m = ctx;
    if (m->tmdb_defer) {
        m->pending_tmdb_cb = done;
        m->pending_tmdb_ctx = done_ctx;
        snprintf(m->pending_tmdb_key, sizeof m->pending_tmdb_key, "%s", key ? key : "");
        return;
    }
    if (m->force_lang_errors) {
        done(0, problem("TMDB didn't answer (%d)", 500), done_ctx);
        return;
    }
    if (!key || strcmp(key, "bad") == 0) {
        done(0, problem_raw(tn("TMDB didn't accept that key")), done_ctx);
        return;
    }
    m->tmdb_set = 1;
    snprintf(m->saved_tmdb, sizeof m->saved_tmdb, "%s", key);
    done(1, NULL, done_ctx);
}

static int m_trakt_setup(const char *id, const char *sec, LangProblem **out_err, void *ctx)
{
    (void)out_err;
    MockState *m = ctx;
    m->trakt_set = 1;
    snprintf(m->saved_trakt_id, sizeof m->saved_trakt_id, "%s", id ? id : "");
    snprintf(m->saved_trakt_secret, sizeof m->saved_trakt_secret, "%s", sec ? sec : "");
    return 0;
}

static int m_youtube_setup(const char *id, const char *sec, LangProblem **out_err, void *ctx)
{
    MockState *m = ctx;
    if (m->force_lang_errors) {
        if (out_err) *out_err = problem_raw(tn("YouTube needs the client\xE2\x80\x99s secret too"));
        return -1;
    }
    if (!id || strncmp(id, "AIza", 4) == 0) {
        if (out_err) *out_err = problem_raw(tn("That isn\xE2\x80\x99t a Google OAuth Client ID"));
        return -1;
    }
    if (!sec || !sec[0]) {
        if (out_err) *out_err = problem_raw(tn("YouTube needs the client\xE2\x80\x99s secret too"));
        return -1;
    }
    m->youtube_set = 1;
    snprintf(m->saved_yt_id, sizeof m->saved_yt_id, "%s", id);
    snprintf(m->saved_yt_secret, sizeof m->saved_yt_secret, "%s", sec);
    return 0;
}

static int m_jellyfin_set_server(const char *url, LangProblem **out_err, void *ctx)
{
    MockState *m = ctx;
    if (m->force_lang_errors) {
        if (out_err) *out_err = problem_raw(tn("The server URL must start with http:// or https://"));
        return -1;
    }
    if (!url || (strncasecmp(url, "http://", 7) != 0 && strncasecmp(url, "https://", 8) != 0)) {
        if (out_err) *out_err = problem_raw(tn("The server URL must start with http:// or https://"));
        return -1;
    }
    if (strcmp(url, "http://") == 0 || strcmp(url, "https://") == 0) {
        if (out_err) *out_err = problem_raw(tn("That doesn\xE2\x80\x99t look like a valid server URL"));
        return -1;
    }
    /* Normalize lowercase scheme and strip trailing slash */
    char norm[256];
    snprintf(norm, sizeof norm, "%s", url);
    for (int i = 0; i < 5 && norm[i]; i++) norm[i] = (char)tolower((unsigned char)norm[i]);
    size_t n = strlen(norm);
    while (n > 0 && norm[n - 1] == '/') norm[--n] = '\0';
    snprintf(m->jellyfin_url, sizeof m->jellyfin_url, "%s", norm);
    return 0;
}

static void m_emby_suggest(KeysStrCb done, void *done_ctx, void *ctx)
{
    MockState *m = ctx;
    if (m->suggest_defer) {
        m->pending_suggest_cb = done;
        m->pending_suggest_ctx = done_ctx;
        return;
    }
    done(m->suggest_value, done_ctx);
}

static const char *EMBY_PASS = " a+b&c=\"d\"% ";

static void m_emby_sign_in(const char *url, const char *user, const char *password,
                           KeysStillOpenFn still_open, void *still_open_ctx,
                           KeysDoneCb done, void *done_ctx, void *ctx)
{
    MockState *m = ctx;
    if (m->emby_defer) {
        m->pending_emby_cb = done;
        m->pending_emby_ctx = done_ctx;
        m->pending_emby_still_open = still_open;
        m->pending_emby_still_ctx = still_open_ctx;
        return;
    }
    if (m->force_lang_errors) {
        done(0, problem("Wrong user name or password"), done_ctx);
        return;
    }
    if (!url || (strncmp(url, "http://", 7) != 0 && strncmp(url, "https://", 8) != 0)) {
        done(0, problem_raw(tn("That doesn\xE2\x80\x99t look like a valid server URL")), done_ctx);
        return;
    }
    if (!user || strcmp(user, "ann") != 0 || !password || strcmp(password, EMBY_PASS) != 0) {
        done(0, problem("Wrong user name or password"), done_ctx);
        return;
    }
    if (still_open && !still_open(still_open_ctx)) {
        done(1, NULL, done_ctx);
        return;
    }
    m->emby_connected = 1;
    snprintf(m->saved_emby_url, sizeof m->saved_emby_url, "%s", url);
    snprintf(m->saved_emby_user, sizeof m->saved_emby_user, "%s", user);
    snprintf(m->saved_emby_pass, sizeof m->saved_emby_pass, "%s", password);
    done(1, NULL, done_ctx);
}

static KeysOpts make_opts(Loop *loop, MockState *m)
{
    KeysOpts o;
    memset(&o, 0, sizeof o);
    o.loop = loop;
    o.tmdb_configured = m_tmdb_configured;
    o.trakt_configured = m_trakt_configured;
    o.youtube_configured = m_youtube_configured;
    o.jellyfin_server_url = m_jellyfin_url;
    o.emby_connected = m_emby_connected;
    o.tmdb_set_key = m_tmdb_set_key;
    o.trakt_setup = m_trakt_setup;
    o.youtube_setup = m_youtube_setup;
    o.jellyfin_set_server = m_jellyfin_set_server;
    o.emby_suggest = m_emby_suggest;
    o.emby_sign_in = m_emby_sign_in;
    o.emit = m_emit;
    o.ctx = m;
    return o;
}

static int parse_port_from_url(const char *url)
{
    const char *p = strstr(url, "://");
    if (!p) return 0;
    p = strchr(p + 3, ':');
    return p ? atoi(p + 1) : 0;
}

static int is_32_hex(const char *s)
{
    if (!s || strlen(s) != 32) return 0;
    for (int i = 0; i < 32; i++) {
        if (!((s[i] >= '0' && s[i] <= '9') || (s[i] >= 'a' && s[i] <= 'f'))) return 0;
    }
    return 1;
}

/* ------------------------------------------------------------------ tests */

static void test_lifecycle_and_validation(Loop *loop, WorkPool *pool)
{
    MockState m;
    memset(&m, 0, sizeof m);
    KeysOpts o = make_opts(loop, &m);
    KeysPage *kp = keys_new(&o);
    CHECK(kp != NULL, "keys_new succeeds");

    /* Closed initially */
    cJSON *st = keys_status_json(kp);
    CHECK(cJSON_IsFalse(cJSON_GetObjectItem(st, "open")), "initial open is false");
    CHECK(strcmp(cJSON_GetObjectItem(st, "url")->valuestring, "") == 0, "initial url empty");
    CHECK(cJSON_IsFalse(cJSON_GetObjectItem(st, "tmdb")), "initial tmdb false");
    CHECK(cJSON_IsFalse(cJSON_GetObjectItem(st, "emby")), "initial emby false");
    cJSON_Delete(st);

    uint8_t *png = NULL;
    size_t png_len = 0;
    CHECK(keys_qr_png(kp, &png, &png_len) == -1 && png == NULL, "qr fails when closed");

    /* Open keys page */
    LangProblem *err = NULL;
    CHECK(keys_open(kp, NULL, &err) == 0 && err == NULL, "keys_open succeeds");
    const char *url = keys_url(kp);
    CHECK(strncmp(url, "http://127.0.0.1:", 17) == 0, "url uses 127.0.0.1");
    const char *slash = strrchr(url, '/');
    CHECK(slash && is_32_hex(slash + 1), "url ends with 32 lowercase hex chars");

    char saved_url[256];
    snprintf(saved_url, sizeof saved_url, "%s", url);
    CHECK(keys_open(kp, NULL, &err) == 0 && strcmp(keys_url(kp), saved_url) == 0,
          "re-opening returns same URL");

    CHECK(keys_qr_png(kp, &png, &png_len) == 0 && png != NULL && png_len > 64, "qr png succeeds");
    CHECK(png[0] == 0x89 && png[1] == 'P' && png[2] == 'N' && png[3] == 'G', "valid PNG sig");
    free(png);

    /* 404 on wrong paths + security headers */
    int port = parse_port_from_url(saved_url);
    char bad1[128], bad2[128], qurl[300];
    snprintf(bad1, sizeof bad1, "http://127.0.0.1:%d/", port);
    snprintf(bad2, sizeof bad2, "http://127.0.0.1:%d/00000000000000000000000000000000", port);
    snprintf(qurl, sizeof qurl, "%s?ignored=1", saved_url);

    HttpClientResp r;
    fetch_sync_on_loop(loop, pool, bad1, NULL, &r);
    CHECK(r.err == HTTP_OK && r.status == 404, "root path returns 404");
    CHECK(http_resp_header(&r, "Cache-Control") &&
          strcmp(http_resp_header(&r, "Cache-Control"), "no-store") == 0,
          "Cache-Control: no-store");
    CHECK(http_resp_header(&r, "Referrer-Policy") &&
          strcmp(http_resp_header(&r, "Referrer-Policy"), "no-referrer") == 0,
          "Referrer-Policy: no-referrer");
    http_client_resp_free(&r);

    fetch_sync_on_loop(loop, pool, bad2, NULL, &r);
    CHECK(r.err == HTTP_OK && r.status == 404, "wrong 32-hex path returns 404");
    http_client_resp_free(&r);

    /* GET valid path + query string */
    fetch_sync_on_loop(loop, pool, qurl, NULL, &r);
    CHECK(r.err == HTTP_OK && r.status == 200 && r.body, "GET valid path with query returns 200");
    CHECK(strstr(r.body, "name=\"tmdbKey\"") != NULL, "has tmdbKey input");
    CHECK(strstr(r.body, "name=\"traktClientSecret\"") != NULL, "has traktClientSecret input");
    CHECK(strstr(r.body, "name=\"youtubeClientId\"") != NULL, "has youtubeClientId input");
    CHECK(strstr(r.body, "name=\"youtubeClientSecret\"") != NULL, "has youtubeClientSecret input");
    CHECK(strstr(r.body, "name=\"jellyfinServer\"") != NULL, "has jellyfinServer input");
    http_client_resp_free(&r);

    /* Validation failures keep page open */
    fetch_sync_on_loop(loop, pool, saved_url, "tmdbKey=bad", &r);
    CHECK(r.status == 200 && r.body && strstr(r.body, "TMDB: TMDB didn&#39;t accept that key"),
          "bad TMDB key rejected");
    http_client_resp_free(&r);

    fetch_sync_on_loop(loop, pool, saved_url, "traktClientSecret=old-secret", &r);
    CHECK(r.status == 200 && r.body && strstr(r.body, "Trakt needs a Client ID."),
          "Trakt secret without ID rejected");
    http_client_resp_free(&r);

    fetch_sync_on_loop(loop, pool, saved_url, "youtubeClientId=AIzaSyAnApiKey&youtubeClientSecret=s", &r);
    CHECK(r.status == 200 && r.body && strstr(r.body, "YouTube: That isn\xE2\x80\x99t a Google OAuth Client ID."),
          "invalid YouTube client ID rejected");
    http_client_resp_free(&r);

    fetch_sync_on_loop(loop, pool, saved_url, "youtubeClientId=123-abc.apps.googleusercontent.com", &r);
    CHECK(r.status == 200 && r.body && strstr(r.body, "YouTube: YouTube needs the client\xE2\x80\x99s secret too."),
          "missing YouTube secret rejected");
    http_client_resp_free(&r);

    fetch_sync_on_loop(loop, pool, saved_url, "jellyfinServer=192.168.1.10%3A8096", &r);
    CHECK(r.status == 200 && r.body && strstr(r.body, "Jellyfin: The server URL must start with http:// or https://."),
          "Jellyfin URL without scheme rejected");
    http_client_resp_free(&r);

    fetch_sync_on_loop(loop, pool, saved_url, "jellyfinServer=http%3A%2F%2F", &r);
    CHECK(r.status == 200 && r.body && strstr(r.body, "Jellyfin: That doesn\xE2\x80\x99t look like a valid server URL."),
          "Jellyfin bare scheme rejected");
    http_client_resp_free(&r);

    fetch_sync_on_loop(loop, pool, saved_url, "", &r);
    CHECK(r.status == 200 && r.body && strstr(r.body, "Nothing to save: fill in a field first."),
          "empty POST shows Nothing to save");
    http_client_resp_free(&r);

    CHECK(keys_is_open(kp) && !m.tmdb_set && !m.trakt_set && !m.youtube_set && !m.jellyfin_url[0],
          "page stays open and nothing saved after failures");

    /* Valid save with trimming & XSS safety */
    const char *ks[] = { "tmdbKey", "traktClientId", "youtubeClientId", "youtubeClientSecret", "jellyfinServer" };
    const char *vs[] = { " good-key ", "id<script>", " 123-abc.apps.googleusercontent.com ",
                         " GOCSPX-secret ", " HTTP://192.168.1.10:8096/ " };
    char *body = form_encode_kv(ks, vs, 5);
    fetch_sync_on_loop(loop, pool, saved_url, body, &r);
    free(body);
    CHECK(r.status == 200 && r.body, "clean save returns 200");
    CHECK(strstr(r.body, "TMDB key saved.") != NULL, "TMDB saved note");
    CHECK(strstr(r.body, "Trakt saved.") != NULL, "Trakt saved note");
    CHECK(strstr(r.body, "YouTube saved.") != NULL, "YouTube saved note");
    CHECK(strstr(r.body, "Jellyfin server saved.") != NULL, "Jellyfin saved note");
    CHECK(strstr(r.body, "You can close this page.") != NULL, "closing note shown");
    CHECK(strstr(r.body, "<form") == NULL, "no form after clean save");
    CHECK(strstr(r.body, "<script") == NULL, "pasted <script> not reflected");
    http_client_resp_free(&r);

    CHECK(m.emit_count == 1 && strcmp(m.last_emit, "keys") == 0, "emit('keys') fired");
    CHECK(strcmp(m.saved_tmdb, "good-key") == 0, "tmdb trimmed");
    CHECK(strcmp(m.saved_trakt_id, "id<script>") == 0 && strcmp(m.saved_trakt_secret, "") == 0, "trakt saved");
    CHECK(strcmp(m.saved_yt_id, "123-abc.apps.googleusercontent.com") == 0 &&
          strcmp(m.saved_yt_secret, "GOCSPX-secret") == 0, "youtube saved");
    CHECK(strcmp(m.jellyfin_url, "http://192.168.1.10:8096") == 0, "jellyfin normalized");

    /* Wait >500 ms for close_soon */
    pump_ms(loop, 650);
    CHECK(!keys_is_open(kp), "page auto-closed after 500 ms");
    fetch_sync_on_loop(loop, pool, saved_url, NULL, &r);
    CHECK(r.err != HTTP_OK, "closed page rejects further requests");
    http_client_resp_free(&r);

    /* Older Trakt app with optional Client Secret */
    CHECK(keys_open(kp, NULL, &err) == 0, "re-open for older Trakt test");
    fetch_sync_on_loop(loop, pool, keys_url(kp), "traktClientId=old-id&traktClientSecret=old-secret", &r);
    CHECK(r.status == 200 && r.body && strstr(r.body, "Trakt saved.") != NULL, "older Trakt saved");
    CHECK(strcmp(m.saved_trakt_id, "old-id") == 0 && strcmp(m.saved_trakt_secret, "old-secret") == 0,
          "older Trakt secret stored");
    http_client_resp_free(&r);

    /* Re-opening within 500 ms cancels close_soon */
    char stay_url[256];
    snprintf(stay_url, sizeof stay_url, "%s", keys_url(kp));
    CHECK(keys_open(kp, NULL, &err) == 0 && strcmp(keys_url(kp), stay_url) == 0, "re-open resets timer");
    pump_ms(loop, 650);
    CHECK(keys_is_open(kp) && strcmp(keys_url(kp), stay_url) == 0, "page stays open after re-open");

    keys_free(kp);
}

static void test_emby_and_async_suggest(Loop *loop, WorkPool *pool)
{
    MockState m;
    memset(&m, 0, sizeof m);
    snprintf(m.suggest_value, sizeof m.suggest_value, "http://192.168.1.50:8096");
    m.suggest_defer = 1;

    KeysOpts o = make_opts(loop, &m);
    KeysPage *kp = keys_new(&o);
    LangProblem *err = NULL;
    CHECK(keys_open(kp, "emby", &err) == 0 && err == NULL, "open Emby mode");
    CHECK(m.pending_suggest_cb != NULL, "emby_suggest started");

    /* Start GET while suggest() is still pending */
    FetchWait fw;
    memset(&fw, 0, sizeof fw);
    HttpClientReq req;
    memset(&req, 0, sizeof req);
    req.method = "GET";
    req.url = keys_url(kp);
    req.timeout_ms = 5000;
    req.deadline_ms = 5000;
    http_fetch_async(pool, loop, &req, on_fetch_done, &fw);
    pump_ms(loop, 50);
    CHECK(!fw.done, "GET waits for async emby_suggest");

    /* Resolve emby_suggest */
    KeysStrCb scb = m.pending_suggest_cb;
    void *sctx = m.pending_suggest_ctx;
    m.pending_suggest_cb = NULL;
    scb(m.suggest_value, sctx);
    pump_until(loop, &fw.done, 2000);
    CHECK(fw.done && fw.resp.status == 200 && fw.resp.body, "GET completes after emby_suggest");
    CHECK(strstr(fw.resp.body, "value=\"http://192.168.1.50:8096\"") != NULL, "suggested server prefilled");
    CHECK(strstr(fw.resp.body, "name=\"embyServer\"") != NULL, "has embyServer");
    CHECK(strstr(fw.resp.body, "name=\"embyUser\"") != NULL, "has embyUser");
    CHECK(strstr(fw.resp.body, "name=\"embyPassword\" type=\"password\"") != NULL, "has embyPassword");
    CHECK(strstr(fw.resp.body, "name=\"tmdbKey\"") == NULL, "no tmdbKey in Emby mode");
    http_client_resp_free(&fw.resp);

    /* Failed sign-in preserves server + escaped user, NEVER echoes password */
    const char *fks[] = { "embyServer", "embyUser", "embyPassword" };
    const char *fvs[] = { "http://192.168.1.50:8096/", "a\"nn", "not-it" };
    char *fbody = form_encode_kv(fks, fvs, 3);
    HttpClientResp r;
    fetch_sync_on_loop(loop, pool, keys_url(kp), fbody, &r);
    free(fbody);
    CHECK(r.status == 200 && r.body, "failed Emby sign-in returns 200");
    CHECK(strstr(r.body, "class=\"err\">Wrong user name or password</") != NULL, "shows wrong credentials err");
    CHECK(strstr(r.body, "value=\"http://192.168.1.50:8096/\"") != NULL, "preserves server");
    CHECK(strstr(r.body, "value=\"a&quot;nn\"") != NULL, "preserves HTML-escaped user");
    CHECK(strstr(r.body, "not-it") == NULL, "password NEVER echoed back");
    http_client_resp_free(&r);

    /* Successful sign-in sends untrimmed password with spaces/+&="% */
    const char *svs[] = { "http://192.168.1.50:8096", " ann ", EMBY_PASS };
    char *sbody = form_encode_kv(fks, svs, 3);
    fetch_sync_on_loop(loop, pool, keys_url(kp), sbody, &r);
    free(sbody);
    CHECK(r.status == 200 && r.body, "successful Emby sign-in returns 200");
    CHECK(strstr(r.body, "class=\"ok\">Emby connected</") != NULL, "Emby connected note");
    CHECK(strstr(r.body, "<form") == NULL, "no form after Emby sign-in");
    CHECK(m.emby_connected && strcmp(m.saved_emby_user, "ann") == 0, "user trimmed");
    CHECK(strcmp(m.saved_emby_pass, EMBY_PASS) == 0, "password preserved verbatim untrimmed");
    CHECK(m.emit_count == 1 && strcmp(m.last_emit, "keys") == 0, "emit('keys') on Emby sign-in");
    http_client_resp_free(&r);

    /* Re-opening in keys mode after Emby switches back to keys form and cancels close_soon */
    CHECK(keys_open(kp, NULL, &err) == 0, "switch back to keys mode");
    pump_ms(loop, 650);
    CHECK(keys_is_open(kp), "stays open after switching to keys mode");
    fetch_sync_on_loop(loop, pool, keys_url(kp), NULL, &r);
    CHECK(r.status == 200 && r.body && strstr(r.body, "name=\"tmdbKey\"") != NULL &&
          strstr(r.body, "name=\"embyPassword\"") == NULL, "keys form shown after switching from Emby");
    http_client_resp_free(&r);

    /* Test keys_free while emby_suggest is still in flight (must NOT UAF) */
    m.suggest_defer = 1;
    m.pending_suggest_cb = NULL;
    CHECK(keys_open(kp, "emby", &err) == 0 && m.pending_suggest_cb != NULL, "deferred suggest armed");
    keys_free(kp);
    m.pending_suggest_cb("http://late:8096", m.pending_suggest_ctx);
}

static void test_slow_async_races(Loop *loop, WorkPool *pool)
{
    MockState m;
    memset(&m, 0, sizeof m);
    m.emby_defer = 1;
    m.tmdb_defer = 1;
    snprintf(m.suggest_value, sizeof m.suggest_value, "http://127.0.0.1:8096");

    KeysOpts o = make_opts(loop, &m);
    KeysPage *kp = keys_new(&o);
    LangProblem *err = NULL;

    /* Case 1: Slow Emby sign-in + keys_close() + keys_open("emby") -> hung up, still_open=0, new page stays open */
    CHECK(keys_open(kp, "emby", &err) == 0, "race 1 open");
    FetchWait fw;
    memset(&fw, 0, sizeof fw);
    HttpClientReq req;
    memset(&req, 0, sizeof req);
    req.method = "POST";
    req.url = keys_url(kp);
    req.body = "embyServer=http%3A%2F%2F127.0.0.1%3A8096&embyUser=ann&embyPassword=pw";
    req.body_len = strlen(req.body);
    req.content_type = "application/x-www-form-urlencoded";
    req.timeout_ms = 5000;
    http_fetch_async(pool, loop, &req, on_fetch_done, &fw);
    int64_t deadline = monotonic_ms() + 2000;
    while (!m.pending_emby_cb && monotonic_ms() < deadline) loop_step(loop, 10);
    CHECK(m.pending_emby_cb != NULL, "race 1 emby_sign_in pending");

    keys_close(kp);
    CHECK(keys_open(kp, "emby", &err) == 0, "race 1 reopen");
    char new_url[256];
    snprintf(new_url, sizeof new_url, "%s", keys_url(kp));
    CHECK(m.pending_emby_still_open(m.pending_emby_still_ctx) == 0, "race 1 still_open is 0");
    m.pending_emby_cb(1, NULL, m.pending_emby_ctx);
    m.pending_emby_cb = NULL;
    pump_until(loop, &fw.done, 2000);
    CHECK(fw.done && fw.resp.err != HTTP_OK, "race 1 old phone hung up");
    http_client_resp_free(&fw.resp);
    pump_ms(loop, 650);
    CHECK(keys_is_open(kp) && strcmp(keys_url(kp), new_url) == 0, "race 1 new page stays open");
    CHECK(m.emit_count == 0, "race 1 no emit");
    keys_close(kp);

    /* Case 2: Slow Emby sign-in + keys_open(NULL) (mode switch without close) -> 404, still_open=0, new page stays open */
    CHECK(keys_open(kp, "emby", &err) == 0, "race 2 open");
    memset(&fw, 0, sizeof fw);
    req.url = keys_url(kp);
    http_fetch_async(pool, loop, &req, on_fetch_done, &fw);
    deadline = monotonic_ms() + 2000;
    while (!m.pending_emby_cb && monotonic_ms() < deadline) loop_step(loop, 10);
    CHECK(m.pending_emby_cb != NULL, "race 2 emby_sign_in pending");

    CHECK(keys_open(kp, NULL, &err) == 0, "race 2 mode switch without close");
    snprintf(new_url, sizeof new_url, "%s", keys_url(kp));
    CHECK(m.pending_emby_still_open(m.pending_emby_still_ctx) == 0, "race 2 still_open is 0");
    m.pending_emby_cb(1, NULL, m.pending_emby_ctx);
    m.pending_emby_cb = NULL;
    pump_until(loop, &fw.done, 2000);
    CHECK(fw.done && fw.resp.err == HTTP_OK && fw.resp.status == 404, "race 2 old request gets 404");
    http_client_resp_free(&fw.resp);
    pump_ms(loop, 650);
    CHECK(keys_is_open(kp) && strcmp(keys_url(kp), new_url) == 0, "race 2 new page stays open");
    CHECK(m.emit_count == 0, "race 2 no emit");
    keys_close(kp);

    /* Case 3: Slow TMDB key + keys_close() + keys_open("emby") -> no emit, new page stays open */
    CHECK(keys_open(kp, NULL, &err) == 0, "race 3 open");
    memset(&fw, 0, sizeof fw);
    req.url = keys_url(kp);
    req.body = "tmdbKey=a-key";
    req.body_len = strlen(req.body);
    http_fetch_async(pool, loop, &req, on_fetch_done, &fw);
    deadline = monotonic_ms() + 2000;
    while (!m.pending_tmdb_cb && monotonic_ms() < deadline) loop_step(loop, 10);
    CHECK(m.pending_tmdb_cb != NULL, "race 3 tmdb pending");

    keys_close(kp);
    CHECK(keys_open(kp, "emby", &err) == 0, "race 3 open emby");
    snprintf(new_url, sizeof new_url, "%s", keys_url(kp));
    m.pending_tmdb_cb(1, NULL, m.pending_tmdb_ctx);
    m.pending_tmdb_cb = NULL;
    pump_until(loop, &fw.done, 2000);
    CHECK(fw.done && fw.resp.err != HTTP_OK, "race 3 old phone hung up");
    http_client_resp_free(&fw.resp);
    pump_ms(loop, 650);
    CHECK(keys_is_open(kp) && strcmp(keys_url(kp), new_url) == 0, "race 3 new page stays open");
    CHECK(m.emit_count == 0, "race 3 no emit when another page is on screen");
    keys_close(kp);

    /* Case 4: Slow TMDB key + keys_close() (no replacement page) -> emit('keys') STILL fires */
    CHECK(keys_open(kp, NULL, &err) == 0, "race 4 open");
    memset(&fw, 0, sizeof fw);
    req.url = keys_url(kp);
    http_fetch_async(pool, loop, &req, on_fetch_done, &fw);
    deadline = monotonic_ms() + 2000;
    while (!m.pending_tmdb_cb && monotonic_ms() < deadline) loop_step(loop, 10);
    CHECK(m.pending_tmdb_cb != NULL, "race 4 tmdb pending");

    keys_close(kp);
    m.pending_tmdb_cb(1, NULL, m.pending_tmdb_ctx);
    m.pending_tmdb_cb = NULL;
    pump_until(loop, &fw.done, 2000);
    http_client_resp_free(&fw.resp);
    CHECK(m.emit_count == 1 && strcmp(m.last_emit, "keys") == 0,
          "race 4 emit('keys') still fires when no replacement page is open");

    keys_free(kp);
}

static void test_translations_and_xss_and_ttl(Loop *loop, WorkPool *pool)
{
    char dir[] = "/tmp/homeplus-keys-lang-XXXXXX";
    CHECK(mkdtemp(dir) != NULL, "mkdtemp for locale");
    char path[256];
    snprintf(path, sizeof path, "%s/zz.json", dir);
    const char *json =
        "{\"name\":\"Markup\",\"strings\":{"
        "\"Save\":\"<script>alert(1)</script>\","
        "\"Create an app at %s with %s as its reply URI, then copy its Client ID.\":\"<b>%2$s</b> & %1$s\","
        "\"TMDB didn't answer (%d)\":\"<TMDB %d>\","
        "\"YouTube needs the client\\u2019s secret too\":\"<YT secret>\","
        "\"The server URL must start with http:// or https://\":\"<JF scheme>\","
        "\"Wrong user name or password\":\"<BAD PW>\""
        "}}";
    CHECK(write_file_atomic(path, json, strlen(json), 0600) == 0, "wrote zz.json");
    CHECK(lang_use("zz", dir) == 1, "lang_use('zz') succeeded");

    MockState m;
    memset(&m, 0, sizeof m);
    m.force_lang_errors = 1;
    KeysOpts o = make_opts(loop, &m);
    KeysPage *kp = keys_new(&o);
    LangProblem *err = NULL;
    CHECK(keys_open(kp, NULL, &err) == 0, "open keys page for locale test");

    HttpClientResp r;
    fetch_sync_on_loop(loop, pool, keys_url(kp), NULL, &r);
    CHECK(r.status == 200 && r.body, "GET translated page returns 200");
    CHECK(strstr(r.body, "<script>alert(1)</script>") == NULL, "script tag NOT raw in HTML");
    CHECK(strstr(r.body, "&lt;script&gt;alert(1)&lt;/script&gt;") != NULL, "script tag escaped");
    CHECK(strstr(r.body, "&lt;b&gt;<code>http://localhost</code>&lt;/b&gt; &amp; <a href=\"https://developer.trakt.tv/apps\">developer.trakt.tv/apps</a>") != NULL,
          "positional %2$s & %1$s splices trusted links into escaped translation");
    http_client_resp_free(&r);

    /* Translated errors on keys POST (including HTML-escaped < >) */
    fetch_sync_on_loop(loop, pool, keys_url(kp), "tmdbKey=x&youtubeClientId=y&jellyfinServer=bad", &r);
    CHECK(r.status == 200 && r.body, "POST translated errors returns 200");
    CHECK(strstr(r.body, "TMDB: &lt;TMDB 500&gt;") != NULL, "TMDB problem localized & escaped");
    CHECK(strstr(r.body, "YouTube: &lt;YT secret&gt;.") != NULL, "YouTube error localized & escaped");
    CHECK(strstr(r.body, "Jellyfin: &lt;JF scheme&gt;.") != NULL, "Jellyfin error localized & escaped");
    http_client_resp_free(&r);

    /* Translated error on Emby POST */
    CHECK(keys_open(kp, "emby", &err) == 0, "switch to Emby for locale test");
    fetch_sync_on_loop(loop, pool, keys_url(kp), "embyUser=x", &r);
    CHECK(r.status == 200 && r.body && strstr(r.body, "&lt;BAD PW&gt;") != NULL,
          "Emby error localized & escaped");
    http_client_resp_free(&r);

    keys_free(kp);
    lang_clear();
    unlink(path);
    rmdir(dir);

    /* TTL auto-expiry */
    setenv("HOMEPLUS_KEYS_TTL_MS", "120", 1);
    kp = keys_new(&o);
    CHECK(keys_open(kp, NULL, &err) == 0 && keys_is_open(kp), "TTL page opened");
    pump_ms(loop, 220);
    CHECK(!keys_is_open(kp), "TTL page closed automatically");
    unsetenv("HOMEPLUS_KEYS_TTL_MS");
    keys_free(kp);
}

int main(void)
{
    signal(SIGPIPE, SIG_IGN);
    setenv("HOMEPLUS_KEYS_HOST", "127.0.0.1", 1);

    Loop *loop = loop_new();
    WorkPool *pool = work_pool_new(loop, 2);
    CHECK(loop && pool, "loop and work pool created");

    test_lifecycle_and_validation(loop, pool);
    test_emby_and_async_suggest(loop, pool);
    test_slow_async_races(loop, pool);
    test_translations_and_xss_and_ttl(loop, pool);

    work_pool_free(pool);
    loop_free(loop);
    http_client_global_cleanup();

    printf("keys_test: %d checks, %d failed\n", checks, fails);
    return fails ? 1 : 0;
}

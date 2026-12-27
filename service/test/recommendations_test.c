/* service/src/recommendations.c: apps' own recommendations, and what JavaScript did by itself */
#include "recommendations.h"
#include "loop.h"
#include "luna_bus.h"
#include "util.h"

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

#define SAME(got, want, msg) \
    CHECK((got) != NULL && strcmp((got), (want)) == 0, "%s: got '%s', want '%s'", \
          (msg), (got) ? (got) : "(null)", (want))

static const char *jstr(const cJSON *o, const char *k)
{
    const char *s = o ? cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(o, k)) : NULL;
    return s ? s : "";
}

static int is_rec_id(const char *s)
{
    if (!s || strlen(s) != 44 || strncmp(s, "rec:", 4) != 0) return 0;
    for (int i = 4; i < 44; i++) {
        char c = s[i];
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) return 0;
    }
    return 1;
}

typedef struct {
    int done;
    cJSON *json;
} RecRes;

static void on_rec(cJSON *res, void *ctx)
{
    RecRes *r = ctx;
    r->json = res;
    r->done = 1;
}

static cJSON *featured_sync(Loop *loop, Recommendations *rec, const char *app_id,
                            const char *app_title, int details_enabled)
{
    RecRes r = { 0 };
    recommendations_featured(rec, app_id, app_title, details_enabled, on_rec, &r);
    int64_t end = monotonic_ms() + 6000;
    while (!r.done && monotonic_ms() < end) loop_step(loop, 20);
    CHECK(r.done, "recommendations_featured completed");
    return r.json;
}

static cJSON *launch_sync(Loop *loop, Recommendations *rec, const char *app_id, const char *rec_id)
{
    RecRes r = { 0 };
    recommendations_launch(rec, app_id, rec_id, on_rec, &r);
    int64_t end = monotonic_ms() + 6000;
    while (!r.done && monotonic_ms() < end) loop_step(loop, 20);
    CHECK(r.done, "recommendations_launch completed");
    return r.json;
}

/* ------------------------------------------------------------------ mock Luna & lookup hooks */

typedef struct {
    char uri[128];
    cJSON *params;
} LunaCallLog;

typedef struct {
    cJSON *rows; /* array for allContents */
    const char *deeplink_params;
    int unsupported_contents;
    int silent_luna;
    int silent_info; /* getAppInfo alone */
    Loop *loop;
    int later_ms; /* answers come that much later (needs loop) */

    LunaCallLog calls[64];
    size_t ncalls;
    int launch_count;
} MockLuna;

typedef struct {
    LunaCallCb cb;
    void *ctx;
    cJSON *resp;
    Loop *loop;
    LoopTimerId timer;
} LaterReply;

static LaterReply laters[8];

static void on_later_reply(Loop *loop, void *ctx)
{
    LaterReply *l = ctx;
    l->timer = 0;
    cJSON *resp = l->resp;
    l->resp = NULL;
    l->cb(resp, l->ctx);
    cJSON_Delete(resp);
}

static void mock_luna_reset(MockLuna *ml)
{
    for (size_t i = 0; i < ml->ncalls; i++) cJSON_Delete(ml->calls[i].params);
    if (ml->rows) cJSON_Delete(ml->rows);
    memset(ml, 0, sizeof *ml);
    ml->deeplink_params = "{\"contentTarget\":\"$CONTENTID\"}";
}

static LunaCallId mock_luna_call(const char *uri, const char *params_json, int timeout_ms,
                                 LunaCallCb cb, void *ctx, void *hook_ctx)
{
    (void)timeout_ms;
    MockLuna *ml = hook_ctx;
    if (ml->ncalls < 64) {
        snprintf(ml->calls[ml->ncalls].uri, sizeof ml->calls[ml->ncalls].uri, "%s", uri);
        ml->calls[ml->ncalls].params = cJSON_Parse(params_json ? params_json : "{}");
        ml->ncalls++;
    }
    if (ml->silent_luna || (ml->silent_info && strstr(uri, "/getAppInfo"))) {
        /* Never invoke cb -> tests timeout guard! */
        return 1;
    }

    cJSON *resp = cJSON_CreateObject();
    if (strstr(uri, "/getAllContents")) {
        if (ml->unsupported_contents) {
            cJSON_AddBoolToObject(resp, "returnValue", 0);
            cJSON_AddStringToObject(resp, "errorText", "unknown method");
        } else {
            cJSON_AddBoolToObject(resp, "returnValue", 1);
            cJSON_AddItemToObject(resp, "allContents",
                                  ml->rows ? cJSON_Duplicate(ml->rows, 1) : cJSON_CreateArray());
        }
    } else if (strstr(uri, "/getAppInfo")) {
        cJSON_AddBoolToObject(resp, "returnValue", 1);
        cJSON *ai = cJSON_CreateObject();
        if (ml->deeplink_params) cJSON_AddStringToObject(ai, "deeplinkingParams", ml->deeplink_params);
        cJSON_AddItemToObject(resp, "appInfo", ai);
    } else if (strstr(uri, "/launch")) {
        ml->launch_count++;
        cJSON_AddBoolToObject(resp, "returnValue", 1);
    }
    if (ml->later_ms) {
        for (size_t i = 0; i < 8; i++) {
            if (laters[i].timer) continue;
            laters[i] = (LaterReply){ .cb = cb, .ctx = ctx, .resp = resp, .loop = ml->loop };
            laters[i].timer = loop_timer_add(ml->loop, ml->later_ms, 0, on_later_reply, &laters[i]);
            return (LunaCallId)(100 + i);
        }
    }
    cb(resp, ctx);
    cJSON_Delete(resp);
    return 1;
}

static void mock_luna_cancel(uint64_t handle, void *hook_ctx)
{
    (void)hook_ctx;
    if (handle < 100 || handle >= 108 || !laters[handle - 100].timer) return;
    LaterReply *l = &laters[handle - 100];
    loop_timer_cancel(l->loop, l->timer);
    l->timer = 0;
    cJSON_Delete(l->resp);
    l->resp = NULL;
}

static void install_mock_luna(MockLuna *ml)
{
    LunaTestHooks hooks = {
        .call = mock_luna_call,
        .cancel = mock_luna_cancel,
        .hook_ctx = ml
    };
    luna_set_test_hooks(&hooks);
}

static size_t count_luna_suffix(const MockLuna *ml, const char *suf)
{
    size_t c = 0, sl = strlen(suf);
    for (size_t i = 0; i < ml->ncalls; i++) {
        size_t ul = strlen(ml->calls[i].uri);
        if (ul >= sl && strcmp(ml->calls[i].uri + ul - sl, suf) == 0) c++;
    }
    return c;
}

/* Mock TMDB & ArtworkFallback hooks */
typedef struct {
    char tmdb_titles[16][128];
    char tmdb_provs[16][64];
    int tmdb_years[16];
    size_t ntmdb;
    int tmdb_hang;
    const char *match_title;
    const char *match_bg;
    int return_full_crystal;

    char af_titles[16][128];
    char af_provs[16][64];
    size_t naf;
    const char *af_return;

    Loop *later; /* TMDB answers (nothing) a little later */
} MockMeta;

typedef struct {
    TmdbJsonCb cb;
    void *ctx;
} LaterTmdb;

static LaterTmdb later_tmdb[16];
static size_t nlater_tmdb;

static void on_later_tmdb(Loop *loop, void *ctx)
{
    LaterTmdb *l = ctx;
    l->cb(NULL, l->ctx);
}

static TmdbReqId mock_tmdb_lookup(const char *title, const char *provider, int hint_year,
                                  TmdbJsonCb cb, void *cb_ctx, void *hook_ctx)
{
    MockMeta *mm = hook_ctx;
    if (mm->ntmdb < 16) {
        snprintf(mm->tmdb_titles[mm->ntmdb], sizeof mm->tmdb_titles[0], "%s", title ? title : "");
        snprintf(mm->tmdb_provs[mm->ntmdb], sizeof mm->tmdb_provs[0], "%s", provider ? provider : "");
        mm->tmdb_years[mm->ntmdb] = hint_year;
        mm->ntmdb++;
    }
    if (mm->tmdb_hang) return 42;
    if (mm->later && nlater_tmdb < 16) {
        later_tmdb[nlater_tmdb] = (LaterTmdb){ cb, cb_ctx };
        loop_timer_add(mm->later, 20, 0, on_later_tmdb, &later_tmdb[nlater_tmdb++]);
        return 7;
    }

    cJSON *res = NULL;
    if (mm->return_full_crystal) {
        res = cJSON_CreateObject();
        cJSON_AddStringToObject(res, "type", "series");
        cJSON_AddStringToObject(res, "genre", "Horror");
        cJSON_AddNumberToObject(res, "year", 2026);
        cJSON_AddNumberToObject(res, "rating", 7.4);
        cJSON_AddStringToObject(res, "overview", "The story.");
        cJSON_AddStringToObject(res, "background", "");
        cJSON_AddStringToObject(res, "logo", "");
    } else if (mm->match_title && title && strcmp(title, mm->match_title) == 0) {
        res = cJSON_CreateObject();
        cJSON_AddStringToObject(res, "background", mm->match_bg);
    }
    cb(res, cb_ctx);
    return 0;
}

static void mock_tmdb_cancel(TmdbReqId id, void *hook_ctx)
{
    (void)id;
    (void)hook_ctx;
}

static ArtworkFallbackReqId mock_af_lookup(const char *title, const char *provider, int hint_year,
                                           ArtworkFallbackCb cb, void *cb_ctx, void *hook_ctx)
{
    (void)hint_year;
    MockMeta *mm = hook_ctx;
    if (mm->naf < 16) {
        snprintf(mm->af_titles[mm->naf], sizeof mm->af_titles[0], "%s", title ? title : "");
        snprintf(mm->af_provs[mm->naf], sizeof mm->af_provs[0], "%s", provider ? provider : "");
        mm->naf++;
    }
    cb(mm->af_return ? mm->af_return : "", cb_ctx);
    return 0;
}

static cJSON *make_card(const char *app_id, const char *title, const char *cid,
                        const char *img_url, const char *img4k_url)
{
    cJSON *c = cJSON_CreateObject();
    cJSON_AddStringToObject(c, "type", "content");
    cJSON_AddStringToObject(c, "titleText", title);
    if (img_url) {
        cJSON *im = cJSON_CreateObject();
        cJSON_AddStringToObject(im, "url", img_url);
        cJSON_AddItemToObject(c, "image", im);
    }
    if (img4k_url) {
        cJSON *im = cJSON_CreateObject();
        cJSON_AddStringToObject(im, "url", img4k_url);
        cJSON_AddItemToObject(c, "image_4k", im);
    }
    cJSON *oc = cJSON_CreateObject();
    cJSON_AddStringToObject(oc, "targetAppId", app_id);
    cJSON_AddStringToObject(oc, "contentId", cid);
    cJSON_AddItemToObject(c, "onClick", oc);
    return c;
}

static void check_artwork_cases(Loop *loop, const char *app_id, const char *app_title,
                                const char *const *pics, const char *const *thumbs, size_t n,
                                const char *const *want_bg, const char *const *want_fb,
                                const char *label)
{
    MockLuna ml = { 0 };
    mock_luna_reset(&ml);
    ml.rows = cJSON_CreateArray();
    cJSON *row = cJSON_CreateObject();
    char lp[800];
    snprintf(lp, sizeof lp, "%s_default", app_id);
    cJSON_AddStringToObject(row, "launchPointId", lp);
    cJSON *contents = cJSON_CreateArray();
    for (size_t i = 0; i < n; i++) {
        char t[32], cid[24];
        snprintf(t, sizeof t, "Title %zu", i);
        snprintf(cid, sizeof cid, "%zu", i);
        cJSON_AddItemToArray(contents, make_card(app_id, t, cid,
                                                 thumbs ? thumbs[i] : NULL, pics[i]));
    }
    cJSON_AddItemToObject(row, "contents", contents);
    cJSON_AddItemToArray(ml.rows, row);
    install_mock_luna(&ml);

    MockMeta mm = { 0 };
    RecommendationsOpts opts = {
        .loop = loop, .tmdb_lookup = mock_tmdb_lookup, .hook_ctx = &mm
    };
    Recommendations *rec = recommendations_new(&opts);
    cJSON *shelf = featured_sync(loop, rec, app_id, app_title, 1);
    CHECK(shelf != NULL, "%s: shelf returned", label);
    cJSON *items = shelf ? cJSON_GetObjectItemCaseSensitive(shelf, "items") : NULL;
    CHECK(items && cJSON_GetArraySize(items) == (int)n, "%s: item count", label);
    for (size_t i = 0; items && i < n; i++) {
        cJSON *it = cJSON_GetArrayItem(items, (int)i);
        SAME(jstr(it, "background"), want_bg[i], label);
        SAME(jstr(it, "backgroundFallback"), want_fb[i], label);
    }
    cJSON_Delete(shelf);
    recommendations_free(rec);
    mock_luna_reset(&ml);
}

int main(void)
{
    Loop *loop = loop_new();
    luna_init(loop, NULL);

    /* 1. provider recommendations keep title IDs private and launch the selected title */
    {
        MockLuna ml = { 0 };
        mock_luna_reset(&ml);
        ml.rows = cJSON_Parse(
            "[{\"launchPointId\":\"stan.webos2_default\",\"contents\":["
            "{\"type\":\"content\",\"titleText\":\"Crystal Lake\","
            "\"image\":{\"url\":\"https://example.com/card.jpg\"},"
            "\"image_4k\":{\"url\":\"https://example.com/card-4k.jpg\"},"
            "\"onClick\":{\"targetAppId\":\"stan.webos2\",\"contentId\":\"186547\"}},"
            "{\"type\":\"content\",\"titleText\":\"Wrong app\","
            "\"onClick\":{\"targetAppId\":\"other.app\",\"contentId\":\"1\"}},"
            "{\"type\":\"content\",\"titleText\":\"Crystal Lake\","
            "\"onClick\":{\"targetAppId\":\"stan.webos2\",\"contentId\":\"186547\"}}"
            "]}]");
        install_mock_luna(&ml);

        MockMeta mm = { .return_full_crystal = 1 };
        RecommendationsOpts opts = { .loop = loop, .tmdb_lookup = mock_tmdb_lookup, .hook_ctx = &mm };
        Recommendations *rec = recommendations_new(&opts);

        cJSON *shelf = featured_sync(loop, rec, "stan.webos2", "Stan", 1);
        SAME(jstr(shelf, "kind"), "recommendations", "kind");
        cJSON *items = cJSON_GetObjectItemCaseSensitive(shelf, "items");
        CHECK(cJSON_GetArraySize(items) == 1, "1 deduped item");
        cJSON *it0 = cJSON_GetArrayItem(items, 0);
        SAME(jstr(it0, "name"), "Crystal Lake", "name");
        CHECK(mm.ntmdb == 1, "1 TMDB lookup");
        SAME(mm.tmdb_titles[0], "Crystal Lake", "lookup title");
        SAME(mm.tmdb_provs[0], "Stan", "lookup provider");
        SAME(jstr(it0, "genre"), "Horror", "genre");
        SAME(jstr(it0, "background"), "https://example.com/card-4k.jpg", "background 4k");
        CHECK(is_rec_id(jstr(it0, "id")), "rec:<sha1> id");
        char *sjson = cJSON_PrintUnformatted(shelf);
        CHECK(strstr(sjson, "186547") == NULL, "contentId stays private");
        free(sjson);

        char rec_id[45];
        snprintf(rec_id, sizeof rec_id, "%s", jstr(it0, "id"));
        cJSON_Delete(shelf);

        cJSON *plain = featured_sync(loop, rec, "stan.webos2", "Stan", 0);
        SAME(jstr(cJSON_GetArrayItem(cJSON_GetObjectItemCaseSensitive(plain, "items"), 0), "overview"),
             "", "Details Off skips TMDB");
        CHECK(mm.ntmdb == 1, "no extra TMDB lookup");
        CHECK(count_luna_suffix(&ml, "/getAllContents") == 1, "hovering reuses cached rows");
        cJSON_Delete(plain);

        cJSON *l1 = launch_sync(loop, rec, "stan.webos2", rec_id);
        CHECK(l1 && cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(l1, "returnValue")), "launch ok");
        cJSON_Delete(l1);
        LunaCallLog *last = &ml.calls[ml.ncalls - 1];
        SAME(last->uri, "luna://com.webos.applicationManager/launch", "launch uri");
        cJSON *dp = cJSON_GetObjectItemCaseSensitive(
            cJSON_GetObjectItemCaseSensitive(last->params, "replaceParams"), "deeplinkingParams");
        SAME(jstr(last->params, "id"), "stan.webos2", "launch id");
        SAME(jstr(dp, "target"), "$CONTENTID", "launch target");
        SAME(jstr(dp, "value"), "186547", "launch value");
        cJSON *want = cJSON_Parse("{\"id\":\"stan.webos2\",\"replaceParams\":{\"deeplinkingParams\":"
                                  "{\"target\":\"$CONTENTID\",\"value\":\"186547\"}}}");
        CHECK(cJSON_Compare(last->params, want, 1), "launch params, and no others");
        cJSON_Delete(want);

        /* Update contentId in rows to verify launch rereads fresh rows */
        cJSON *contents = cJSON_GetObjectItemCaseSensitive(cJSON_GetArrayItem(ml.rows, 0), "contents");
        for (int i = 0; i < cJSON_GetArraySize(contents); i++) {
            cJSON *c = cJSON_GetArrayItem(contents, i);
            if (strcmp(jstr(c, "titleText"), "Crystal Lake") == 0) {
                cJSON *oc = cJSON_GetObjectItemCaseSensitive(c, "onClick");
                cJSON_ReplaceItemInObjectCaseSensitive(oc, "contentId", cJSON_CreateString("fresh-id"));
            }
        }
        cJSON *l2 = launch_sync(loop, rec, "stan.webos2", rec_id);
        cJSON_Delete(l2);
        last = &ml.calls[ml.ncalls - 1];
        dp = cJSON_GetObjectItemCaseSensitive(
            cJSON_GetObjectItemCaseSensitive(last->params, "replaceParams"), "deeplinkingParams");
        SAME(jstr(dp, "value"), "fresh-id", "launch rereads expiring app links");

        CHECK(launch_sync(loop, rec, "stan.webos2", "rec:not-an-id") == NULL, "invalid id rejected");

        recommendations_free(rec);
        mock_luna_reset(&ml);
    }

    /* 2. recommendations use only apps with a compatible title-link template */
    {
        MockLuna ml = { 0 };
        mock_luna_reset(&ml);
        ml.rows = cJSON_Parse(
            "[{\"launchPointId\":\"youtube.leanback.v4_default\",\"contents\":["
            "{\"type\":\"content\",\"titleText\":\"A video\","
            "\"onClick\":{\"targetAppId\":\"youtube.leanback.v4\",\"contentId\":\"v=abc\"}}]}]");
        ml.deeplink_params = "{\"contentTarget\":\"v=$CONTENTID\"}";
        install_mock_luna(&ml);

        RecommendationsOpts opts = { .loop = loop };
        Recommendations *rec = recommendations_new(&opts);
        CHECK(featured_sync(loop, rec, "youtube.leanback.v4", "YouTube", 1) == NULL, "incompatible template ignored");
        CHECK(launch_sync(loop, rec, "youtube.leanback.v4",
                          "rec:0000000000000000000000000000000000000000") == NULL, "incompatible launch NULL");
        recommendations_free(rec);
        mock_luna_reset(&ml);
    }

    /* 3. duplicate title links open the app instead of a different namesake */
    {
        MockLuna ml = { 0 };
        mock_luna_reset(&ml);
        ml.rows = cJSON_CreateArray();
        cJSON *row = cJSON_CreateObject();
        cJSON_AddStringToObject(row, "launchPointId", "netflix_default");
        cJSON *contents = cJSON_CreateArray();
        cJSON_AddItemToArray(contents, make_card("netflix", "Same Title", "A", "https://example.com/A", NULL));
        cJSON_AddItemToObject(row, "contents", contents);
        cJSON_AddItemToArray(ml.rows, row);
        install_mock_luna(&ml);

        RecommendationsOpts opts = { .loop = loop };
        Recommendations *rec = recommendations_new(&opts);
        cJSON *s1 = featured_sync(loop, rec, "netflix", "Netflix", 0);
        char sel_id[45];
        snprintf(sel_id, sizeof sel_id, "%s",
                 jstr(cJSON_GetArrayItem(cJSON_GetObjectItemCaseSensitive(s1, "items"), 0), "id"));
        cJSON_Delete(s1);

        cJSON_AddItemToArray(contents, make_card("netflix", "Same Title", "B", "https://example.com/B", NULL));
        CHECK(launch_sync(loop, rec, "netflix", sel_id) == NULL, "newly ambiguous title cannot be verified");

        /* Force fresh rows via launch above updated cached_rows_all with [A, B]! */
        cJSON *s2 = featured_sync(loop, rec, "netflix", "Netflix", 0);
        cJSON *amb = cJSON_GetArrayItem(cJSON_GetObjectItemCaseSensitive(s2, "items"), 0);
        SAME(jstr(amb, "background"), "https://example.com/A", "ambiguous keeps first art");
        CHECK(strncmp(jstr(amb, "id"), "app:", 4) == 0, "ambiguous id prefixed app:");
        char amb_id[45];
        snprintf(amb_id, sizeof amb_id, "%s", jstr(amb, "id"));
        cJSON_Delete(s2);

        /* Reverse [B, A] */
        cJSON_ReplaceItemInObjectCaseSensitive(row, "contents", cJSON_CreateArray());
        contents = cJSON_GetObjectItemCaseSensitive(row, "contents");
        cJSON_AddItemToArray(contents, make_card("netflix", "Same Title", "B", "https://example.com/B", NULL));
        cJSON_AddItemToArray(contents, make_card("netflix", "Same Title", "A", "https://example.com/A", NULL));
        CHECK(launch_sync(loop, rec, "netflix", amb_id) == NULL, "reordering cannot change selected title");

        /* Single [B] */
        cJSON_ReplaceItemInObjectCaseSensitive(row, "contents", cJSON_CreateArray());
        contents = cJSON_GetObjectItemCaseSensitive(row, "contents");
        cJSON_AddItemToArray(contents, make_card("netflix", "Same Title", "B", "https://example.com/B", NULL));
        CHECK(launch_sync(loop, rec, "netflix", amb_id) == NULL, "ambiguous displayed card stays app-only");
        CHECK(ml.launch_count == 0, "zero launches");

        recommendations_free(rec);
        mock_luna_reset(&ml);
    }

    /* 4. older webOS without recommendation methods leaves the TMDB fallback available */
    {
        MockLuna ml = { 0 };
        mock_luna_reset(&ml);
        ml.unsupported_contents = 1;
        install_mock_luna(&ml);

        RecommendationsOpts opts = { .loop = loop };
        Recommendations *rec = recommendations_new(&opts);
        CHECK(featured_sync(loop, rec, "netflix", "Netflix", 1) == NULL, "unsupported netflix NULL");
        CHECK(featured_sync(loop, rec, "prime", "Prime Video", 1) == NULL, "unsupported prime NULL");
        CHECK(count_luna_suffix(&ml, "/getAllContents") == 1, "unsupported method not retried per tile");
        CHECK(!recommendations_failures(rec), "a refusal is an answer");
        CHECK(launch_sync(loop, rec, "netflix", "rec:0000000000000000000000000000000000000000") == NULL, "launch NULL");
        recommendations_free(rec);
        mock_luna_reset(&ml);
    }

    /* 5. a private webOS method that never answers falls back promptly */
    {
        MockLuna ml = { 0 };
        mock_luna_reset(&ml);
        ml.silent_luna = 1;
        install_mock_luna(&ml);

        RecommendationsOpts opts = { .loop = loop };
        Recommendations *rec = recommendations_new(&opts);
        int64_t started = monotonic_ms();
        CHECK(featured_sync(loop, rec, "netflix", "Netflix", 1) == NULL, "silent luna returns NULL");
        int64_t elapsed = monotonic_ms() - started;
        CHECK(elapsed < 5000, "silent luna timed out promptly (%lld ms)", (long long)elapsed);
        CHECK(recommendations_failures(rec) == 1, "which isn't to say that the app publishes none");
        ml.rows = cJSON_Parse("[{\"launchPointId\":\"netflix_default\",\"contents\":[{\"type\":\"content\",\"titleText\":\"A title\","
                              "\"onClick\":{\"targetAppId\":\"netflix\",\"contentId\":\"card-1\"}}]}]");
        ml.silent_luna = 0;
        ml.silent_info = 1;
        CHECK(featured_sync(loop, rec, "netflix", "Netflix", 0) == NULL && recommendations_failures(rec) == 2, "nor is whether it opens titles known");
        ml.silent_info = 0;
        cJSON *shelf = featured_sync(loop, rec, "netflix", "Netflix", 0);
        CHECK(shelf && recommendations_failures(rec) == 2, "asked again, it's there");
        cJSON_Delete(shelf);
        recommendations_free(rec);
        mock_luna_reset(&ml);
    }

    /* 6. slow TMDB metadata does not hold an app recommendation shelf */
    {
        MockLuna ml = { 0 };
        mock_luna_reset(&ml);
        ml.rows = cJSON_Parse(
            "[{\"launchPointId\":\"netflix_default\",\"contents\":["
            "{\"type\":\"content\",\"titleText\":\"A title\","
            "\"onClick\":{\"targetAppId\":\"netflix\",\"contentId\":\"card-1\"}}]}]");
        install_mock_luna(&ml);

        MockMeta mm = { .tmdb_hang = 1 };
        RecommendationsOpts opts = {
            .loop = loop, .tmdb_lookup = mock_tmdb_lookup,
            .tmdb_cancel = mock_tmdb_cancel, .hook_ctx = &mm
        };
        Recommendations *rec = recommendations_new(&opts);
        int64_t started = monotonic_ms();
        cJSON *shelf = featured_sync(loop, rec, "netflix", "Netflix", 1);
        int64_t elapsed = monotonic_ms() - started;
        CHECK(shelf != NULL, "shelf returned despite hanging TMDB");
        cJSON *it0 = cJSON_GetArrayItem(cJSON_GetObjectItemCaseSensitive(shelf, "items"), 0);
        SAME(jstr(it0, "name"), "A title", "title preserved");
        SAME(jstr(it0, "overview"), "", "overview empty");
        CHECK(elapsed < 5000, "TMDB timeout < 5000ms (%lld ms)", (long long)elapsed);
        cJSON_Delete(shelf);
        recommendations_free(rec);
        mock_luna_reset(&ml);
    }

    /* 7. recommendations prefer image_4k or larger dimensions, and TMDB backdrops when available */
    {
        MockLuna ml = { 0 };
        mock_luna_reset(&ml);
        ml.rows = cJSON_Parse(
            "[{\"launchPointId\":\"netflix_default\",\"contents\":["
            "{\"type\":\"content\",\"titleText\":\"Has 4K\",\"image\":{\"url\":\"https://example.com/small.jpg\"},"
            "\"image_4k\":{\"url\":\"https://example.com/large.jpg\"},\"onClick\":{\"targetAppId\":\"netflix\",\"contentId\":\"1\"}},"
            "{\"type\":\"content\",\"titleText\":\"Only Standard\",\"image\":{\"url\":\"https://example.com/only.jpg\"},"
            "\"onClick\":{\"targetAppId\":\"netflix\",\"contentId\":\"2\"}},"
            "{\"type\":\"content\",\"titleText\":\"Explicit Sizes\","
            "\"image\":{\"url\":\"https://example.com/big-image.jpg\",\"width\":1280,\"height\":720},"
            "\"image_4k\":{\"url\":\"https://example.com/small-4k.jpg\",\"width\":480,\"height\":270},"
            "\"onClick\":{\"targetAppId\":\"netflix\",\"contentId\":\"3\"}},"
            "{\"type\":\"content\",\"titleText\":\"TMDB Match\",\"image\":{\"url\":\"https://example.com/small2.jpg\"},"
            "\"image_4k\":{\"url\":\"https://example.com/4k2.jpg\"},\"onClick\":{\"targetAppId\":\"netflix\",\"contentId\":\"4\"}}"
            "]}]");
        install_mock_luna(&ml);

        MockMeta mm = { .match_title = "TMDB Match", .match_bg = "https://image.tmdb.org/t/p/w1280/match.jpg" };
        RecommendationsOpts opts = { .loop = loop, .tmdb_lookup = mock_tmdb_lookup, .hook_ctx = &mm };
        Recommendations *rec = recommendations_new(&opts);
        cJSON *shelf = featured_sync(loop, rec, "netflix", "Netflix", 1);
        cJSON *items = cJSON_GetObjectItemCaseSensitive(shelf, "items");
        CHECK(cJSON_GetArraySize(items) == 4, "4 cards");
        SAME(jstr(cJSON_GetArrayItem(items, 0), "background"), "https://example.com/large.jpg", "4k preferred");
        SAME(jstr(cJSON_GetArrayItem(items, 1), "background"), "https://example.com/only.jpg", "standard fallback");
        SAME(jstr(cJSON_GetArrayItem(items, 2), "background"), "https://example.com/big-image.jpg", "larger dims win");
        SAME(jstr(cJSON_GetArrayItem(items, 3), "background"), "https://image.tmdb.org/t/p/w1280/match.jpg", "TMDB wins");
        cJSON_Delete(shelf);
        recommendations_free(rec);
        mock_luna_reset(&ml);
    }

    /* 8. Prime Video recommendations request a 1080p rendition of the same image */
    {
        const char *cdn = "https://images-eu.ssl-images-amazon.com/images/S/";
        char u0[256], u1[256], u2[256], u4[256], w0[256], w1[256];
        snprintf(u0, sizeof u0, "%spv-target-images/title._UR1920,1080_._QL65_._FMjpg_._UR480,270_.png", cdn);
        snprintf(u1, sizeof u1, "%sle-target-images-prod/BOXART-16X9/1920x1080._FMjpg_._UR480,270_.jpg", cdn);
        snprintf(u2, sizeof u2, "%spv-target-images/title._UR480,360_.png", cdn);
        const char *u3 = "https://example.com/images/S/pv-target-images/title._UR480,270_.jpg";
        snprintf(u4, sizeof u4, "%spv-target-images/title._FMjpg_._UR480,270_.jpg", cdn);
        snprintf(w0, sizeof w0, "%spv-target-images/title._UR1920,1080_._QL65_._FMjpg_._UR1920,1080_.png", cdn);
        snprintf(w1, sizeof w1, "%sle-target-images-prod/BOXART-16X9/1920x1080._FMjpg_._UR1920,1080_.jpg", cdn);

        MockLuna ml = { 0 };
        mock_luna_reset(&ml);
        ml.rows = cJSON_CreateArray();
        cJSON *row = cJSON_CreateObject();
        cJSON_AddStringToObject(row, "launchPointId", "amazon_default");
        cJSON *contents = cJSON_CreateArray();
        cJSON_AddItemToArray(contents, make_card("amazon", "Season artwork", "Season artwork", u0, NULL));
        cJSON_AddItemToArray(contents, make_card("amazon", "Sports artwork", "Sports artwork", u1, NULL));
        cJSON_AddItemToArray(contents, make_card("amazon", "Unrecognized rendition", "Unrecognized rendition", u2, NULL));
        cJSON_AddItemToArray(contents, make_card("amazon", "Other CDN", "Other CDN", u3, NULL));
        cJSON_AddItemToArray(contents, make_card("amazon", "TMDB Match", "TMDB Match", u4, NULL));
        cJSON_AddItemToObject(row, "contents", contents);
        cJSON_AddItemToArray(ml.rows, row);
        install_mock_luna(&ml);

        const char *tmdb_art = "https://image.tmdb.org/t/p/w1280/match.jpg";
        MockMeta mm = { .match_title = "TMDB Match", .match_bg = tmdb_art };
        RecommendationsOpts opts = { .loop = loop, .tmdb_lookup = mock_tmdb_lookup, .hook_ctx = &mm };
        Recommendations *rec = recommendations_new(&opts);
        cJSON *shelf = featured_sync(loop, rec, "amazon", "Prime Video", 1);
        cJSON *items = cJSON_GetObjectItemCaseSensitive(shelf, "items");
        CHECK(cJSON_GetArraySize(items) == 5, "5 cards");
        SAME(jstr(cJSON_GetArrayItem(items, 0), "background"), w0, "Prime season 1080p");
        SAME(jstr(cJSON_GetArrayItem(items, 0), "backgroundFallback"), u0, "Prime season fallback");
        SAME(jstr(cJSON_GetArrayItem(items, 1), "background"), w1, "Prime sports 1080p");
        SAME(jstr(cJSON_GetArrayItem(items, 1), "backgroundFallback"), u1, "Prime sports fallback");
        SAME(jstr(cJSON_GetArrayItem(items, 2), "background"), u2, "Prime non-16:9 unchanged");
        SAME(jstr(cJSON_GetArrayItem(items, 2), "backgroundFallback"), "", "Prime non-16:9 no fallback");
        SAME(jstr(cJSON_GetArrayItem(items, 3), "background"), u3, "Prime other CDN unchanged");
        SAME(jstr(cJSON_GetArrayItem(items, 3), "backgroundFallback"), "", "Prime other CDN no fallback");
        SAME(jstr(cJSON_GetArrayItem(items, 4), "background"), tmdb_art, "Prime TMDB art");
        SAME(jstr(cJSON_GetArrayItem(items, 4), "backgroundFallback"), "", "Prime TMDB no fallback");
        cJSON_Delete(shelf);
        recommendations_free(rec);
        mock_luna_reset(&ml);
    }

    /* 9. Joyn recommendations request a 1080p rendition from LG's image service */
    {
        const char *pics[] = {
            "http://eic.imagesvc.lgtvcommon.com/homeprv/joyn/DE/1/title.JPEG?h=540",
            "http://eic.imagesvc.lgtvcommon.com/homeprv/joyn/DE/1/other.JPEG?h=2160",
            "http://eic.imagesvc.lgtvcommon.com/homeprv/other/DE/1/title.JPEG?h=540",
            "https://img.joyn.de/ingest/t_001/title.jpg/profile:nextgen-iosphone-livestill-503x283"
        };
        const char *want_bg[] = {
            "http://eic.imagesvc.lgtvcommon.com/homeprv/joyn/DE/1/title.JPEG?h=1080",
            pics[1], pics[2], pics[3]
        };
        const char *want_fb[] = { pics[0], "", "", "" };
        check_artwork_cases(loop, "joyn", "Joyn", pics, NULL, 4, want_bg, want_fb, "Joyn LG proxy");
    }

    /* 10. Joyn prefers the sharper rendition of the same artwork from Joyn's own CDN */
    {
        const char *lg = "http://eic.imagesvc.lgtvcommon.com/homeprv/joyn/DE/1/title.JPEG?h=540";
        const char *lg1080 = "http://eic.imagesvc.lgtvcommon.com/homeprv/joyn/DE/1/title.JPEG?h=1080";
        const char *thumb = "https://img.joyn.de/ingest/t_001/title.jpg/profile:nextgen-iosphone-livestill-503x283";
        const char *larger = "https://img.joyn.de/ingest/t_001/title.jpg/profile:nextgen-web-primarycut-1920x1080";
        const char *other = "https://example.com/ingest/t_001/title.jpg/profile:nextgen-iosphone-livestill-503x283";
        const char *pics[] = { lg, "", lg };
        const char *thumbs[] = { thumb, thumb, other };
        const char *want_bg[] = { larger, larger, lg1080 };
        const char *want_fb[] = { lg, thumb, lg };
        check_artwork_cases(loop, "joyn", "Joyn", pics, thumbs, 3, want_bg, want_fb, "Joyn own CDN");
    }

    /* 11. Disney+ recommendations request full-HD artwork and keep composition parameters */
    {
        const char *pics[] = {
            "https://disney.images.edge.bamgrid.com/ripcut-delivery/v1/disney/disco/general/title/scale?width=960",
            "https://disney.images.edge.bamgrid.com/ripcut-delivery/v1/disney/disco/general/title/compose?label=Season%20Premiere&width=960",
            "https://disney.images.edge.bamgrid.com/ripcut-delivery/v1/disney/disco/general/title/scale?width=960&width=444",
            "https://disney.images.edge.bamgrid.com/ripcut-delivery/v1/disney/disco/general/title/scale?width=3840",
            "https://example.com/art/scale?width=960"
        };
        const char *want_bg[] = {
            "https://disney.images.edge.bamgrid.com/ripcut-delivery/v1/disney/disco/general/title/scale?width=1920",
            "https://disney.images.edge.bamgrid.com/ripcut-delivery/v1/disney/disco/general/title/compose?label=Season%20Premiere&width=1920",
            pics[2], pics[3], pics[4]
        };
        const char *want_fb[] = { pics[0], pics[1], "", "", "" };
        check_artwork_cases(loop, "com.disney.disneyplus-prod", "Disney+", pics, NULL, 5, want_bg, want_fb, "Disney+");
    }

    /* 12. Apple TV recommendations request 1080p artwork from mzstatic */
    {
        const char *full = "https://is1-ssl.mzstatic.com/image/thumb/vQE4XAK11RavRZXluNfj2g/1920x1080.jpg";
        const char *pics[] = {
            "https://is1-ssl.mzstatic.com/image/thumb/vQE4XAK11RavRZXluNfj2g/960x540.jpg",
            "https://is1-ssl.mzstatic.com/image/thumb/vQE4XAK11RavRZXluNfj2g/444x250.jpg",
            full,
            "https://is1-ssl.mzstatic.com/image/thumb/vQE4XAK11RavRZXluNfj2g/600x900.jpg",
            "https://example.com/image/thumb/abc/960x540.jpg"
        };
        const char *want_bg[] = { full, full, full, pics[3], pics[4] };
        const char *want_fb[] = { pics[0], pics[1], "", "", "" };
        check_artwork_cases(loop, "com.apple.appletv", "Apple TV", pics, NULL, 5, want_bg, want_fb, "Apple TV");
    }

    /* 13. YouTube recommendations request maxresdefault and fall back to LG's artwork */
    {
        const char *lg = "http://eic.imagesvc.lgtvcommon.com/homeprv/youtube.leanback.v4/IT/1/vid.JPEG?h=540";
        const char *lg1080 = "http://eic.imagesvc.lgtvcommon.com/homeprv/youtube.leanback.v4/IT/1/vid.JPEG?h=1080";
        const char *yt = "https://i.ytimg.com/vi/soLurfPEZGY/hqdefault.jpg?sqp=-oaymwEX";
        const char *maxres = "https://i.ytimg.com/vi/soLurfPEZGY/maxresdefault.jpg";
        const char *pics[] = { lg, "", lg };
        const char *thumbs[] = { yt, yt, "" };
        const char *want_bg[] = { maxres, maxres, lg1080 };
        const char *want_fb[] = { lg, yt, lg };
        check_artwork_cases(loop, "youtube.leanback.v4", "YouTube", pics, thumbs, 3, want_bg, want_fb, "YouTube");
    }

    /* 14. other apps using LG's image service request 1080p for their own path only */
    {
        const char *pics[] = {
            "http://eic.imagesvc.lgtvcommon.com/homeprv/stan.webos2/AU/1/title.JPEG?h=540",
            "http://eic.imagesvc.lgtvcommon.com/homeprv/netflix/AU/1/title.JPEG?h=540"
        };
        const char *want_bg[] = {
            "http://eic.imagesvc.lgtvcommon.com/homeprv/stan.webos2/AU/1/title.JPEG?h=1080",
            pics[1]
        };
        const char *want_fb[] = { pics[0], "" };
        check_artwork_cases(loop, "stan.webos2", "Stan", pics, NULL, 2, want_bg, want_fb, "Other LG proxy");
    }

    /* 15. Prime Video catalog metadata supplies clean titles and movie or season-1 release years to TMDB */
    {
        MockLuna ml = { 0 };
        mock_luna_reset(&ml);
        ml.rows = cJSON_Parse(
            "[{\"launchPointId\":\"amazon_default\",\"contents\":["
            "{\"type\":\"content\",\"titleText\":\"Reacher - Season 4\","
            "\"catalog\":{\"title\":\"Reacher\",\"season_number\":4,\"release_year\":2026},"
            "\"onClick\":{\"targetAppId\":\"amazon\",\"contentId\":\"1\"}},"
            "{\"type\":\"content\",\"titleText\":\"The Terminal List - Season 1\","
            "\"catalog\":{\"title\":\"The Terminal List\",\"season_number\":1,\"release_year\":2022},"
            "\"onClick\":{\"targetAppId\":\"amazon\",\"contentId\":\"2\"}},"
            "{\"type\":\"content\",\"titleText\":\"Stargate\","
            "\"catalog\":{\"release_year\":1994},"
            "\"onClick\":{\"targetAppId\":\"amazon\",\"contentId\":\"3\"}}"
            "]}]");
        install_mock_luna(&ml);

        MockMeta mm = { 0 };
        RecommendationsOpts opts = { .loop = loop, .tmdb_lookup = mock_tmdb_lookup, .hook_ctx = &mm };
        Recommendations *rec = recommendations_new(&opts);
        cJSON *shelf = featured_sync(loop, rec, "amazon", "Prime Video", 1);
        cJSON_Delete(shelf);
        CHECK(mm.ntmdb == 3, "3 TMDB lookups");
        SAME(mm.tmdb_titles[0], "Reacher", "catalog title 0");
        SAME(mm.tmdb_provs[0], "Prime Video", "prov 0");
        CHECK(mm.tmdb_years[0] == 0, "season 4 suppresses year");
        SAME(mm.tmdb_titles[1], "The Terminal List", "catalog title 1");
        SAME(mm.tmdb_provs[1], "Prime Video", "prov 1");
        CHECK(mm.tmdb_years[1] == 2022, "season 1 supplies year");
        SAME(mm.tmdb_titles[2], "Stargate", "movie title 2");
        SAME(mm.tmdb_provs[2], "Prime Video", "prov 2");
        CHECK(mm.tmdb_years[2] == 1994, "movie supplies year");
        recommendations_free(rec);
        mock_luna_reset(&ml);
    }

    /* 16. small thumbnails without TMDB or CDN upgrades use the keyless artwork fallback */
    {
        MockLuna ml = { 0 };
        mock_luna_reset(&ml);
        ml.rows = cJSON_Parse(
            "[{\"launchPointId\":\"netflix_default\",\"contents\":["
            "{\"type\":\"content\",\"titleText\":\"Small Thumb\","
            "\"image\":{\"url\":\"https://example.com/thumb.jpg\",\"width\":380,\"height\":215},"
            "\"onClick\":{\"targetAppId\":\"netflix\",\"contentId\":\"1\"}},"
            "{\"type\":\"content\",\"titleText\":\"Already HD\","
            "\"image\":{\"url\":\"https://example.com/hd.jpg\",\"width\":1280,\"height\":720},"
            "\"onClick\":{\"targetAppId\":\"netflix\",\"contentId\":\"2\"}},"
            "{\"type\":\"content\",\"titleText\":\"TMDB Matched\","
            "\"image\":{\"url\":\"https://example.com/thumb2.jpg\",\"width\":380,\"height\":215},"
            "\"onClick\":{\"targetAppId\":\"netflix\",\"contentId\":\"3\"}}"
            "]}]");
        install_mock_luna(&ml);

        MockMeta mm = {
            .match_title = "TMDB Matched",
            .match_bg = "https://image.tmdb.org/t/p/w1280/t.jpg",
            .af_return = "https://static.tvmaze.com/hd.jpg"
        };
        RecommendationsOpts opts = {
            .loop = loop,
            .tmdb_lookup = mock_tmdb_lookup,
            .artwork_lookup = mock_af_lookup,
            .hook_ctx = &mm
        };
        Recommendations *rec = recommendations_new(&opts);
        cJSON *shelf = featured_sync(loop, rec, "netflix", "Netflix", 1);
        CHECK(mm.naf == 1, "1 fallback lookup");
        SAME(mm.af_titles[0], "Small Thumb", "fallback title");
        SAME(mm.af_provs[0], "Netflix", "fallback provider");
        cJSON *items = cJSON_GetObjectItemCaseSensitive(shelf, "items");
        CHECK(cJSON_GetArraySize(items) == 3, "3 cards");
        SAME(jstr(cJSON_GetArrayItem(items, 0), "background"), "https://static.tvmaze.com/hd.jpg", "fallback bg");
        SAME(jstr(cJSON_GetArrayItem(items, 0), "backgroundFallback"), "https://example.com/thumb.jpg", "fallback fb");
        SAME(jstr(cJSON_GetArrayItem(items, 1), "background"), "https://example.com/hd.jpg", "already HD kept");
        SAME(jstr(cJSON_GetArrayItem(items, 1), "backgroundFallback"), "", "already HD no fb");
        SAME(jstr(cJSON_GetArrayItem(items, 2), "background"), "https://image.tmdb.org/t/p/w1280/t.jpg", "TMDB kept");
        SAME(jstr(cJSON_GetArrayItem(items, 2), "backgroundFallback"), "", "TMDB no fb");
        cJSON_Delete(shelf);

        cJSON *off = featured_sync(loop, rec, "netflix", "Netflix", 0);
        CHECK(mm.naf == 1, "Details Off skips external fallback lookups");
        SAME(jstr(cJSON_GetArrayItem(cJSON_GetObjectItemCaseSensitive(off, "items"), 0), "background"),
             "https://example.com/thumb.jpg", "Details Off keeps original thumb");
        cJSON_Delete(off);

        recommendations_free(rec);
        mock_luna_reset(&ml);
    }

    /* addresses are read as new URL() reads them */
    {
        const char *pics[] = {
            "HTTPS://EIC.IMAGESVC.LGTVCOMMON.COM:443/homeprv/netflix/IT/1/a b.jpg?h=540&x=%68#f g",
            " http://eic.imagesvc.lgtvcommon.com:80/homeprv/netflix//IT/./x/%2e%2E/a.jpg?h=540 ",
            "https:\\\\eic.imagesvc.lgtvcommon.com\\homeprv\\netflix\\\xc3\xa9.jpg?a=1&h=54",
            "http://eic.imagesvc.lgtvcommon.com:8080/homeprv/netflix/a.jpg?h=540",
            "http://user@eic.imagesvc.lgtvcommon.com/homeprv/netflix/a.jpg?h=540",
            "http://eic.imagesvc.lgtvcommon.com/homeprv/netflix/a.jpg?%68=540",
            "http://eic.imagesvc.lgtvcommon.com/homeprv/netflix/a.jpg?h=540&h=2"
        };
        const char *trimmed = "http://eic.imagesvc.lgtvcommon.com:80/homeprv/netflix//IT/./x/%2e%2E/a.jpg?h=540";
        const char *want_bg[] = {
            "https://eic.imagesvc.lgtvcommon.com/homeprv/netflix/IT/1/a%20b.jpg?h=1080&x=%68",
            "http://eic.imagesvc.lgtvcommon.com/homeprv/netflix//IT/a.jpg?h=1080",
            "https://eic.imagesvc.lgtvcommon.com/homeprv/netflix/%C3%A9.jpg?a=1&h=1080",
            pics[3], pics[4], pics[5], pics[6]
        };
        const char *want_fb[] = { pics[0], trimmed, pics[2], "", "", "", "" };
        check_artwork_cases(loop, "netflix", "Netflix", pics, NULL, 7, want_bg, want_fb, "URL parsing");
    }

    /* JavaScript's trim() and Number(), and the order of an item's fields */
    {
        MockLuna ml = { 0 };
        mock_luna_reset(&ml);
        ml.rows = cJSON_Parse(
            "[{\"launchPointId\":\"netflix_default\",\"contents\":["
            "{\"type\":\"content\",\"titleText\":\"\xc2\xa0\xe3\x80\x80\","
            "\"onClick\":{\"targetAppId\":\"netflix\",\"contentId\":\"0\"}},"
            "{\"type\":\"content\",\"titleText\":\"Shelf name\","
            "\"catalog\":{\"title\":\"\xc2\xa0 Clean \xe2\x80\x83\",\"season_number\":\"4\",\"release_year\":2022},"
            "\"image\":{\"url\":\"\xc2\xa0https://example.com/a.jpg\xef\xbb\xbf\",\"width\":\"1280\",\"height\":\"720\"},"
            "\"image_4k\":{\"url\":\"https://example.com/4k.jpg\",\"width\":\"12px\",\"height\":270},"
            "\"onClick\":{\"targetAppId\":\"netflix\",\"contentId\":\"1\"}},"
            "{\"type\":\"content\",\"titleText\":\"String year\","
            "\"catalog\":{\"release_year\":\"2022\"},"
            "\"onClick\":{\"targetAppId\":\"netflix\",\"contentId\":\"2\"}}"
            "]}]");
        install_mock_luna(&ml);

        MockMeta mm = { 0 };
        RecommendationsOpts opts = { .loop = loop, .tmdb_lookup = mock_tmdb_lookup, .hook_ctx = &mm };
        Recommendations *rec = recommendations_new(&opts);
        cJSON *shelf = featured_sync(loop, rec, "netflix", "Netflix", 1);
        cJSON *items = cJSON_GetObjectItemCaseSensitive(shelf, "items");
        CHECK(cJSON_GetArraySize(items) == 2, "a title of spaces alone is no card");
        SAME(mm.tmdb_titles[0], "Clean", "catalog title trimmed");
        CHECK(mm.tmdb_years[0] == 0, "season \"4\" is above 1");
        CHECK(mm.tmdb_years[1] == 0, "a year written as a string is no year");
        cJSON *first = cJSON_GetArrayItem(items, 0);
        SAME(jstr(first, "name"), "Shelf name", "name");
        /* (its 4K picture has no size JavaScript reads, so it stays the choice) */
        SAME(jstr(first, "background"), "https://example.com/4k.jpg", "4k kept over a sized one");
        const char *order[] = { "id", "name", "type", "genre", "year", "rating", "overview", "background", "logo" };
        int k = 0;
        for (const cJSON *f = first ? first->child : NULL; f; f = f->next, k++) {
            CHECK(k < 9 && strcmp(f->string, order[k]) == 0, "field %d is %s", k, f->string);
        }
        CHECK(k == 9, "%d fields", k);
        cJSON_Delete(shelf);
        recommendations_free(rec);
        mock_luna_reset(&ml);
    }

    /* a link template with something after it, an app id of any length */
    {
        MockLuna ml = { 0 };
        mock_luna_reset(&ml);
        ml.rows = cJSON_Parse(
            "[{\"launchPointId\":\"netflix_default\",\"contents\":["
            "{\"type\":\"content\",\"titleText\":\"A title\","
            "\"onClick\":{\"targetAppId\":\"netflix\",\"contentId\":\"1\"}}]}]");
        ml.deeplink_params = "{\"contentTarget\":\"$CONTENTID\"} x";
        install_mock_luna(&ml);
        RecommendationsOpts opts = { .loop = loop };
        Recommendations *rec = recommendations_new(&opts);
        CHECK(featured_sync(loop, rec, "netflix", "Netflix", 0) == NULL, "not JSON: no title link");
        recommendations_free(rec);
        mock_luna_reset(&ml);

        char app[700], pic[900], want[900];
        memset(app, 'a', sizeof app - 1);
        app[sizeof app - 1] = '\0';
        snprintf(pic, sizeof pic, "http://eic.imagesvc.lgtvcommon.com/homeprv/%s/t.jpg?h=540", app);
        snprintf(want, sizeof want, "http://eic.imagesvc.lgtvcommon.com/homeprv/%s/t.jpg?h=1080", app);
        const char *pics[] = { pic };
        const char *want_bg[] = { want };
        const char *want_fb[] = { pic };
        check_artwork_cases(loop, app, "Long", pics, NULL, 1, want_bg, want_fb, "long app id");
    }

    /* TMDB answers later, and the artwork fallback then at once */
    {
        MockLuna ml = { 0 };
        mock_luna_reset(&ml);
        ml.rows = cJSON_Parse(
            "[{\"launchPointId\":\"netflix_default\",\"contents\":["
            "{\"type\":\"content\",\"titleText\":\"One\",\"onClick\":{\"targetAppId\":\"netflix\",\"contentId\":\"1\"},"
            "\"image\":{\"url\":\"https://example.com/1.jpg\",\"width\":380,\"height\":215}},"
            "{\"type\":\"content\",\"titleText\":\"Two\",\"onClick\":{\"targetAppId\":\"netflix\",\"contentId\":\"2\"},"
            "\"image\":{\"url\":\"https://example.com/2.jpg\",\"width\":380,\"height\":215}}]}]");
        install_mock_luna(&ml);
        MockMeta mm = { .later = loop, .af_return = "https://example.com/hd.jpg" };
        RecommendationsOpts opts = { .loop = loop, .tmdb_lookup = mock_tmdb_lookup,
                                     .tmdb_cancel = mock_tmdb_cancel, .artwork_lookup = mock_af_lookup,
                                     .hook_ctx = &mm };
        Recommendations *rec = recommendations_new(&opts);
        cJSON *shelf = featured_sync(loop, rec, "netflix", "Netflix", 1);
        cJSON *items = cJSON_GetObjectItemCaseSensitive(shelf, "items");
        SAME(jstr(cJSON_GetArrayItem(items, 0), "background"), "https://example.com/hd.jpg", "first");
        SAME(jstr(cJSON_GetArrayItem(items, 1), "background"), "https://example.com/hd.jpg", "second");
        cJSON_Delete(shelf);
        recommendations_free(rec);
        mock_luna_reset(&ml);
    }

    /* a Luna method that answers after the wait: nothing to show, and its answer is taken quietly */
    {
        MockLuna ml = { 0 };
        mock_luna_reset(&ml);
        ml.loop = loop;
        ml.later_ms = 2800;
        install_mock_luna(&ml);
        RecommendationsOpts opts = { .loop = loop };
        Recommendations *rec = recommendations_new(&opts);
        CHECK(featured_sync(loop, rec, "netflix", "Netflix", 1) == NULL, "gave up waiting");
        int64_t end = monotonic_ms() + 600;
        while (monotonic_ms() < end) loop_step(loop, 50);
        CHECK(!laters[0].timer && !laters[0].resp, "the late answer came");
        recommendations_free(rec);

        /* ...and freed while one is still out: it's called off */
        rec = recommendations_new(&opts);
        RecRes r = { 0 };
        recommendations_featured(rec, "netflix", "Netflix", 1, on_rec, &r);
        recommendations_free(rec);
        CHECK(!laters[0].timer, "the call was cancelled");
        cJSON_Delete(r.json);
        mock_luna_reset(&ml);
    }

    luna_set_test_hooks(NULL);
    luna_shutdown();
    loop_free(loop);

    if (failures) {
        printf("recommendations_test: %d FAILED\n", failures);
        return 1;
    }
    printf("recommendations_test: ALL CASES PASSED\n");
    return 0;
}

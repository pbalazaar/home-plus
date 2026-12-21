/* service/src/artwork_fallback.c: the TVmaze and Cinemeta lookups, and what JavaScript did by itself */
#include "artwork_fallback.h"
#include "http_client.h"
#include "http_server.h"
#include "loop.h"
#include "util.h"
#include "work.h"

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

static int64_t g_clock_offset_ms = 0;

static int64_t mock_clock_ms(void)
{
    util_set_clock_fn(NULL);
    int64_t real = clock_now_ms();
    util_set_clock_fn(mock_clock_ms);
    return real + g_clock_offset_ms;
}

typedef struct {
    int tvmaze_down;
    int cinemeta_down;
    int total_hits;
    int tvmaze_search_hits;
    char last_search[256]; /* the query of the last TVmaze search, as sent */
} MockState;

static void mock_handler(HttpReq *req, void *ctx)
{
    MockState *st = ctx;
    st->total_hits++;
    const char *path = http_req_path(req);

    if (strcmp(path, "/tvmaze/search/shows") == 0) {
        st->tvmaze_search_hits++;
        snprintf(st->last_search, sizeof st->last_search, "%s", http_req_query(req));
        if (st->tvmaze_down) {
            http_reply_json_str(req, 500, "{}");
            return;
        }
        char *q = http_req_query_param(req, "q");
        if (q && strcmp(q, "Stranger Things") == 0) {
            http_reply_json_str(req, 200,
                "[{\"show\":{\"id\":1,\"name\":\"Stranger Things\",\"weight\":100,"
                "\"premiered\":\"2016-07-15\",\"webChannel\":{\"name\":\"Netflix\"},"
                "\"externals\":{\"imdb\":\"tt4574334\"}}},"
                "{\"show\":{\"id\":2,\"name\":\"Stranger Things\",\"weight\":95,"
                "\"premiered\":\"2010-01-01\",\"network\":{\"name\":\"Other\"}}}]");
        } else if (q && strcmp(q, "No Images Show") == 0) {
            http_reply_json_str(req, 200,
                "[{\"show\":{\"id\":3,\"name\":\"No Images Show\",\"weight\":90,"
                "\"premiered\":\"2022-01-01\",\"webChannel\":{\"name\":\"Netflix\"},"
                "\"externals\":{\"imdb\":\"tt9999999\"}}}]");
        } else if (q && strcmp(q, "Obscure Show") == 0) {
            http_reply_json_str(req, 200,
                "[{\"show\":{\"id\":4,\"name\":\"Obscure Show\",\"weight\":15,"
                "\"premiered\":\"2020-01-01\",\"network\":{\"name\":\"Local\"}}}]");
        } else if (q && strcmp(q, "Close Pair") == 0) {
            http_reply_json_str(req, 200,
                "[{\"show\":{\"id\":5,\"name\":\"Close Pair\",\"weight\":88,"
                "\"premiered\":\"2020-01-01\",\"network\":{\"name\":\"A\"}}},"
                "{\"show\":{\"id\":6,\"name\":\"Close Pair\",\"weight\":82,"
                "\"premiered\":\"2022-01-01\",\"network\":{\"name\":\"B\"}}}]");
        } else if (q && strcmp(q, "Ambiguous") == 0) {
            http_reply_json_str(req, 200,
                "[{\"show\":{\"id\":7,\"name\":\"Ambiguous\",\"weight\":85,"
                "\"premiered\":\"2020-01-01\",\"network\":{\"name\":\"A\"}}},"
                "{\"show\":{\"id\":8,\"name\":\"Ambiguous\",\"weight\":80,"
                "\"premiered\":\"2024-01-01\",\"network\":{\"name\":\"B\"}}}]");
        } else if (q && strcmp(q, "Held Images") == 0) {
            http_reply_json_str(req, 200,
                "[{\"show\":{\"id\":9,\"name\":\"Held Images\",\"weight\":90,"
                "\"externals\":{\"imdb\":\"tt1234567\"}}}]");
        } else if (q && strcmp(q, "1923") == 0) {
            http_reply_json_str(req, 200,
                "[{\"show\":{\"id\":\"ten\",\"name\":1923,\"weight\":\"90\"}}]");
        } else {
            http_reply_json_str(req, 200, "[]");
        }
        free(q);
        return;
    }

    if (strcmp(path, "/tvmaze/shows/9/images") == 0) {
        http_req_hold(req, NULL, NULL); /* (never answered: the request times out) */
        return;
    }
    if (strcmp(path, "/tvmaze/shows/ten/images") == 0) {
        http_reply_json_str(req, 200,
            "[{\"type\":\"background\",\"resolutions\":{\"original\":"
            "{\"url\":\"https://static.tvmaze.com/wide.jpg\",\"width\":\"3840\",\"height\":\"2160\"}}},"
            "{\"type\":\"background\",\"main\":{},\"resolutions\":{\"original\":"
            "{\"url\":\"https://static.tvmaze.com/chosen.jpg\",\"width\":\"1920\",\"height\":\"1080\"}}}]");
        return;
    }

    if (strncmp(path, "/tvmaze/shows/", 14) == 0) {
        const char *id_start = path + 14;
        const char *slash = strchr(id_start, '/');
        if (slash && strcmp(slash, "/images") == 0) {
            if ((size_t)(slash - id_start) == 1 && id_start[0] == '1') {
                http_reply_json_str(req, 200,
                    "[{\"type\":\"poster\",\"main\":true,\"resolutions\":{\"original\":"
                    "{\"url\":\"https://static.tvmaze.com/poster.jpg\",\"width\":1000,\"height\":1500}}},"
                    "{\"type\":\"background\",\"main\":false,\"resolutions\":{\"original\":"
                    "{\"url\":\"https://static.tvmaze.com/small.jpg\",\"width\":640,\"height\":360}}},"
                    "{\"type\":\"background\",\"main\":false,\"resolutions\":{\"original\":"
                    "{\"url\":\"https://static.tvmaze.com/bg-hd.jpg\",\"width\":1920,\"height\":1080}}},"
                    "{\"type\":\"background\",\"main\":true,\"resolutions\":{\"original\":"
                    "{\"url\":\"https://static.tvmaze.com/bg-main.jpg\",\"width\":1280,\"height\":720}}}]");
            } else {
                http_reply_json_str(req, 200, "[]");
            }
            return;
        }
    }

    const char *cm_prefix = "/cinemeta/catalog/";
    if (strncmp(path, cm_prefix, strlen(cm_prefix)) == 0) {
        if (st->cinemeta_down) {
            http_reply_json_str(req, 500, "{}");
            return;
        }
        const char *rest = path + strlen(cm_prefix);
        int is_movie = strncmp(rest, "movie/top/search=", 17) == 0;
        int is_series = strncmp(rest, "series/top/search=", 18) == 0;
        if (is_movie || is_series) {
            const char *q = rest + (is_movie ? 17 : 18);
            size_t qlen = strlen(q);
            if (qlen > 5 && strcmp(q + qlen - 5, ".json") == 0) {
                char query[256];
                size_t n = qlen - 5;
                if (n >= sizeof query) n = sizeof query - 1;
                memcpy(query, q, n);
                query[n] = '\0';
                if (is_movie && strcmp(query, "Held Images") == 0) {
                    http_reply_json_str(req, 200,
                        "{\"metas\":[{\"id\":\"tt7654321\",\"name\":\"Held Images\",\"releaseInfo\":2021}]}");
                    return;
                }
                if (is_movie && strcmp(query, "Glass Onion") == 0) {
                    http_reply_json_str(req, 200,
                        "{\"metas\":[{\"id\":\"tt11564570\",\"name\":\"Glass Onion\",\"releaseInfo\":\"2022\"}]}");
                    return;
                }
                if (is_movie && strcmp(query, "Ambiguous") == 0) {
                    http_reply_json_str(req, 200,
                        "{\"metas\":[{\"id\":\"tt1111111\",\"name\":\"Ambiguous\",\"releaseInfo\":\"2021\"},"
                        "{\"id\":\"tt2222222\",\"name\":\"Ambiguous\",\"releaseInfo\":\"1999\"}]}");
                    return;
                }
                if (is_series && strcmp(query, "Ambiguous") == 0) {
                    http_reply_json_str(req, 200,
                        "{\"metas\":[{\"id\":\"tt3333333\",\"name\":\"Ambiguous\",\"releaseInfo\":\"2024\"}]}");
                    return;
                }
                http_reply_json_str(req, 200, "{\"metas\":[]}");
                return;
            }
        }
    }

    http_reply_json_str(req, 404, "{}");
}

typedef struct {
    int done;
    char url[1024];
} FindResult;

static void on_find(const char *url, void *ctx)
{
    FindResult *r = ctx;
    snprintf(r->url, sizeof r->url, "%s", url ? url : "");
    r->done = 1;
}

static const char *find_sync(Loop *loop, ArtworkFallback *fb,
                             const char *input, const char *provider, int hint_year,
                             FindResult *out)
{
    memset(out, 0, sizeof *out);
    artwork_fallback_find(fb, input, provider, hint_year, on_find, out);
    int64_t deadline = monotonic_ms() + 5000;
    while (!out->done && monotonic_ms() < deadline) {
        loop_step(loop, 20);
    }
    CHECK(out->done, "artwork_fallback_find(%s) completed", input ? input : "");
    return out->url;
}

int main(void)
{
    Loop *loop = loop_new();
    WorkPool *work = work_pool_new(loop, 8);
    MockState st = { 0 };
    HttpServer *srv = http_server_start(loop, "127.0.0.1", 0, mock_handler, &st);
    CHECK(srv != NULL, "mock server started");

    int port = http_server_port(srv);
    char tvmaze_url[128], cinemeta_url[128];
    snprintf(tvmaze_url, sizeof tvmaze_url, "http://127.0.0.1:%d/tvmaze", port);
    snprintf(cinemeta_url, sizeof cinemeta_url, "http://127.0.0.1:%d/cinemeta", port);
    setenv("HOMEPLUS_TVMAZE", tvmaze_url, 1);
    setenv("HOMEPLUS_CINEMETA", cinemeta_url, 1);
    setenv("HOMEPLUS_METAHUB", "https://images.metahub.space", 1);
    unsetenv("HOMEPLUS_ARTWORK_CACHE_MAX");

    FindResult r;

    /* Test 1: TVmaze resolves series by channel, strips localized season suffixes and prefers main HD background */
    {
        ArtworkFallback *fb = artwork_fallback_new(loop, work);
        SAME(find_sync(loop, fb, "Stranger Things - Stagione 4", "Netflix", 0, &r),
             "https://static.tvmaze.com/bg-main.jpg", "Stagione 4 stripped + main HD bg");
        int hits = st.total_hits;
        SAME(find_sync(loop, fb, "Stranger Things: Staffel 2", "Netflix", 0, &r),
             "https://static.tvmaze.com/bg-main.jpg", "Staffel 2 cached");
        CHECK(st.total_hits == hits, "cached across season variants");
        SAME(find_sync(loop, fb, "Stranger Things (S\xC3\x84SONG 3)", "Netflix", 0, &r),
             "https://static.tvmaze.com/bg-main.jpg", "UTF-8 uppercase SÄSONG stripped & cached");
        SAME(find_sync(loop, fb, "Stranger Things | \xC3\xA9vad 1", "Netflix", 0, &r),
             "https://static.tvmaze.com/bg-main.jpg", "UTF-8 lowercase évad stripped & cached");
        CHECK(st.total_hits == hits, "all localized variants share cache");

        SAME(find_sync(loop, fb, "No Images Show", "Netflix", 0, &r),
             "https://images.metahub.space/background/large/tt9999999/img", "IMDb MetaHub fallback");
        SAME(find_sync(loop, fb, "Obscure Show", "Netflix", 0, &r), "", "low weight rejected");
        SAME(find_sync(loop, fb, "Close Pair", "Netflix", 0, &r), "", "close pair rejected");
        artwork_fallback_free(fb);
    }

    /* Test 2: Cinemeta resolves movies when TVmaze has no show, avoiding series collisions */
    {
        ArtworkFallback *fb = artwork_fallback_new(loop, work);
        SAME(find_sync(loop, fb, "Glass Onion", "Netflix", 0, &r),
             "https://images.metahub.space/background/large/tt11564570/img", "Cinemeta movie match");
        SAME(find_sync(loop, fb, "Ambiguous", "Netflix", 0, &r),
             "", "skips movie when TVmaze already has ambiguous series with same name");
        SAME(find_sync(loop, fb, "Ambiguous (1999)", "Netflix", 0, &r),
             "https://images.metahub.space/background/large/tt2222222/img", "strict year resolves Cinemeta movie");
        artwork_fallback_free(fb);
    }

    /* Test 3: failed lookups retry after the short backoff */
    {
        ArtworkFallback *fb = artwork_fallback_new(loop, work);
        st.tvmaze_down = st.cinemeta_down = 1;
        SAME(find_sync(loop, fb, "Glass Onion", "Netflix", 0, &r), "", "down returns empty");
        st.tvmaze_down = st.cinemeta_down = 0;
        g_clock_offset_ms = 6LL * 60LL * 1000LL;
        util_set_clock_fn(mock_clock_ms);
        SAME(find_sync(loop, fb, "Glass Onion", "Netflix", 0, &r),
             "https://images.metahub.space/background/large/tt11564570/img", "retries after 6 min backoff");
        util_set_clock_fn(NULL);
        g_clock_offset_ms = 0;
        artwork_fallback_free(fb);
    }

    /* Test 4: cache is bounded with LRU eviction */
    {
        setenv("HOMEPLUS_ARTWORK_CACHE_MAX", "2", 1);
        ArtworkFallback *fb = artwork_fallback_new(loop, work);
        int before = st.tvmaze_search_hits;
        find_sync(loop, fb, "Stranger Things", "Netflix", 0, &r);
        find_sync(loop, fb, "No Images Show", "Netflix", 0, &r);
        CHECK(st.tvmaze_search_hits == before + 2, "two initial fetches");
        /* Touch Stranger Things so No Images Show becomes LRU */
        find_sync(loop, fb, "Stranger Things", "Netflix", 0, &r);
        CHECK(st.tvmaze_search_hits == before + 2, "cached hit");
        /* Third unique title evicts No Images Show */
        find_sync(loop, fb, "Obscure Show", "Netflix", 0, &r);
        CHECK(st.tvmaze_search_hits == before + 3, "third title fetched");
        find_sync(loop, fb, "Stranger Things", "Netflix", 0, &r);
        CHECK(st.tvmaze_search_hits == before + 3, "recently touched title stays cached");
        find_sync(loop, fb, "No Images Show", "Netflix", 0, &r);
        CHECK(st.tvmaze_search_hits == before + 4, "LRU entry evicted and re-fetched");
        artwork_fallback_free(fb);
        unsetenv("HOMEPLUS_ARTWORK_CACHE_MAX");
    }

    /* Test 5: JavaScript's white space, lowercasing, encodeURIComponent() and numbers as text */
    {
        ArtworkFallback *fb = artwork_fallback_new(loop, work);
        SAME(find_sync(loop, fb, "\xC2\xA0Stranger Things\xE3\x80\x80", "Netflix\xEF\xBB\xBF", 0, &r),
             "https://static.tvmaze.com/bg-main.jpg", "no-break and wide spaces trimmed");
        SAME(find_sync(loop, fb, "What's Up! (*)", "Netflix", 0, &r), "", "nothing found");
        SAME(st.last_search, "q=What%27s%20Up!%20(*)", "as an address has it");
        /* "İ" is an "i" once lowered: the same title as this one, which is cached */
        SAME(find_sync(loop, fb, "\xC4\xB0" "ce", "Netflix", 0, &r), "", "nothing for it");
        int hits = st.total_hits;
        SAME(find_sync(loop, fb, "ice", "Netflix", 0, &r), "", "the same key");
        CHECK(st.total_hits == hits, "asked once for both");
        SAME(find_sync(loop, fb, "1923", "Netflix", 0, &r),
             "https://static.tvmaze.com/chosen.jpg", "numbers as text, an object for main");
        artwork_fallback_free(fb);
    }

    /* Test 6: the series' pictures can't be had: its films are looked for */
    {
        ArtworkFallback *fb = artwork_fallback_new(loop, work);
        SAME(find_sync(loop, fb, "Held Images", "Netflix", 0, &r),
             "https://images.metahub.space/background/large/tt7654321/img", "Cinemeta after all");
        artwork_fallback_free(fb);
    }

    http_server_stop(srv);
    work_pool_free(work);
    loop_free(loop);
    http_client_global_cleanup();

    if (failures) {
        printf("artwork_fallback_test: %d FAILED\n", failures);
        return 1;
    }
    printf("artwork_fallback_test: ALL PASSED\n");
    return 0;
}

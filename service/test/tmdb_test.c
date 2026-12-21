/* Unit tests for service/src/tmdb.c: the key, the catalogs, and what TMDB says about a title */
#include "tmdb.h"
#include "http_client.h"
#include "http_server.h"
#include "lang.h"
#include "loop.h"
#include "util.h"
#include "work.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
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

/* ------------------------------------------------------------------ hit log & mock server */

typedef struct {
    char path[256];
    char query[512];
    char auth[256];
} Hit;

typedef struct {
    int down;
    int genre_down;
    int find_hang;
    int genre_hang;
    int logo_hang;
    int availability_down;

    WorkPool *refuse; /* takes nothing more once the genres are asked for */
    /* A request to hold_path is kept unanswered until it's handed to mock_handler again */
    const char *hold_path;
    HttpReq *held;

    Hit *hits;
    size_t nhits;
    size_t hits_cap;
} MockTmdb;

static void record_hit(MockTmdb *m, HttpReq *req)
{
    if (m->nhits == m->hits_cap) {
        size_t nc = m->hits_cap ? m->hits_cap * 2 : 128;
        Hit *nh = realloc(m->hits, nc * sizeof *nh);
        if (!nh) return;
        m->hits = nh;
        m->hits_cap = nc;
    }
    Hit *h = &m->hits[m->nhits++];
    snprintf(h->path, sizeof h->path, "%s", http_req_path(req));
    snprintf(h->query, sizeof h->query, "%s", http_req_query(req));
    const char *a = http_req_header(req, "Authorization");
    snprintf(h->auth, sizeof h->auth, "%s", a ? a : "");
}

static size_t count_hits_prefix(const MockTmdb *m, const char *prefix)
{
    size_t plen = strlen(prefix), c = 0;
    for (size_t i = 0; i < m->nhits; i++) {
        if (strncmp(m->hits[i].path, prefix, plen) == 0) c++;
    }
    return c;
}

static size_t count_hits_exact(const MockTmdb *m, const char *path)
{
    size_t c = 0;
    for (size_t i = 0; i < m->nhits; i++) {
        if (strcmp(m->hits[i].path, path) == 0) c++;
    }
    return c;
}

static const Hit *last_hit_prefix(const MockTmdb *m, const char *prefix)
{
    size_t plen = strlen(prefix);
    for (size_t i = m->nhits; i > 0; i--) {
        if (strncmp(m->hits[i - 1].path, prefix, plen) == 0) return &m->hits[i - 1];
    }
    return NULL;
}

static char *query_get(const char *query, const char *name)
{
    if (!query || !name) return NULL;
    size_t nlen = strlen(name);
    const char *p = query;
    while (*p) {
        const char *amp = strchr(p, '&');
        size_t len = amp ? (size_t)(amp - p) : strlen(p);
        const char *eq = memchr(p, '=', len);
        if (eq && (size_t)(eq - p) == nlen && memcmp(p, name, nlen) == 0) {
            StrBuf sb;
            sb_init(&sb);
            url_decode_buf(eq + 1, len - nlen - 1, 1, &sb);
            return sb_take(&sb);
        }
        if (!amp) break;
        p = amp + 1;
    }
    return NULL;
}

static cJSON *make_titles(int provider, const char *kind, int n, int add_media_type)
{
    cJSON *arr = cJSON_CreateArray();
    int is_tv = strcmp(kind, "tv") == 0;
    for (int i = 0; i < n; i++) {
        cJSON *o = cJSON_CreateObject();
        cJSON_AddNumberToObject(o, "id", provider * 100 + i + (is_tv ? 0 : 50));
        char buf[128];
        snprintf(buf, sizeof buf, "%s %d-%d", kind, provider, i);
        cJSON_AddStringToObject(o, is_tv ? "name" : "title", buf);
        snprintf(buf, sizeof buf, "202%d-05-01", i);
        cJSON_AddStringToObject(o, is_tv ? "first_air_date" : "release_date", buf);
        cJSON_AddNumberToObject(o, "popularity", 100.0 - i - (is_tv ? 0.0 : 0.5));
        cJSON_AddNumberToObject(o, "vote_average", i == 3 ? 0.0 : 8.49 - i / 10.0);
        if (i == 3) {
            cJSON_AddStringToObject(o, "overview", "");
        } else {
            snprintf(buf, sizeof buf, "A %s story  about people\nwho discover an unexpected world.", kind);
            cJSON_AddStringToObject(o, "overview", buf);
        }
        cJSON *gids = cJSON_CreateArray();
        if (i != 3) cJSON_AddItemToArray(gids, cJSON_CreateNumber(is_tv ? 18 : 35));
        cJSON_AddItemToObject(o, "genre_ids", gids);
        snprintf(buf, sizeof buf, "/b%d-%s-%d.jpg", provider, kind, i);
        cJSON_AddStringToObject(o, "backdrop_path", buf);
        if (add_media_type) cJSON_AddStringToObject(o, "media_type", kind);
        cJSON_AddItemToArray(arr, o);
    }
    return arr;
}

static const char *PROVIDERS_JSON =
    "{\"results\":["
    "{\"provider_id\":8,\"provider_name\":\"Netflix\",\"display_priorities\":{\"US\":1}},"
    "{\"provider_id\":1796,\"provider_name\":\"Netflix basic with Ads\",\"display_priorities\":{\"US\":5}},"
    "{\"provider_id\":9,\"provider_name\":\"Amazon Prime Video\",\"display_priorities\":{\"US\":2}},"
    "{\"provider_id\":337,\"provider_name\":\"Disney Plus\",\"display_priorities\":{\"US\":3}},"
    "{\"provider_id\":21,\"provider_name\":\"Stan\",\"display_priorities\":{\"US\":4}},"
    "{\"provider_id\":188,\"provider_name\":\"YouTube Premium\",\"display_priorities\":{\"US\":9}}"
    "]}";

static void mock_handler(HttpReq *req, void *ctx)
{
    MockTmdb *m = ctx;
    record_hit(m, req);
    if (m->hold_path && !m->held && strcmp(http_req_path(req), m->hold_path) == 0) {
        m->held = req;
        http_req_hold(req, NULL, NULL);
        return;
    }

    if (m->down) {
        http_reply_json_str(req, 500, "{}");
        return;
    }

    const char *path = http_req_path(req);
    const char *auth_hdr = http_req_header(req, "Authorization");
    char *api_key = http_req_query_param(req, "api_key");
    int auth = (auth_hdr && strcmp(auth_hdr, "Bearer good.read.token") == 0) ||
               (api_key && strcmp(api_key, "goodkey") == 0);
    free(api_key);

    if (strcmp(path, "/3/configuration") == 0) {
        http_reply_json_str(req, auth ? 200 : 401, auth ? "{\"images\":{}}" : "{}");
        return;
    }
    if (!auth) {
        http_reply_json_str(req, 401, "{}");
        return;
    }

    if (strncmp(path, "/3/watch/providers/", 19) == 0) {
        http_reply_json_str(req, 200, PROVIDERS_JSON);
        return;
    }
    if (m->refuse && strncmp(path, "/3/genre/", 9) == 0) work_pool_refuse(m->refuse, 1);
    if (strcmp(path, "/3/genre/tv/list") == 0) {
        if (m->genre_hang) { http_req_hold(req, NULL, NULL); return; }
        if (m->genre_down) { http_reply_json_str(req, 500, "{}"); return; }
        http_reply_json_str(req, 200, "{\"genres\":[{\"id\":18,\"name\":\"Drama\"}]}");
        return;
    }
    if (strcmp(path, "/3/genre/movie/list") == 0) {
        if (m->genre_hang) { http_req_hold(req, NULL, NULL); return; }
        if (m->genre_down) { http_reply_json_str(req, 500, "{}"); return; }
        http_reply_json_str(req, 200, "{\"genres\":[{\"id\":35,\"name\":\"Comedy\"}]}");
        return;
    }

    if (strcmp(path, "/3/discover/tv") == 0 || strcmp(path, "/3/discover/movie") == 0) {
        const char *kind = strcmp(path, "/3/discover/tv") == 0 ? "tv" : "movie";
        char *wp = http_req_query_param(req, "with_watch_providers");
        int pid = wp ? atoi(wp) : 0;
        free(wp);
        cJSON *list = make_titles(pid, kind, 4, 0);
        cJSON *no_pic = cJSON_CreateObject();
        cJSON_AddNumberToObject(no_pic, "id", 999);
        cJSON_AddStringToObject(no_pic, "name", "no picture");
        cJSON_AddNumberToObject(no_pic, "popularity", 1000);
        cJSON_AddItemToArray(list, no_pic);
        cJSON *root = cJSON_CreateObject();
        cJSON_AddItemToObject(root, "results", list);
        http_reply_json(req, 200, root);
        cJSON_Delete(root);
        return;
    }

    if (strcmp(path, "/3/trending/all/day") == 0) {
        cJSON *tv = make_titles(7, "tv", 3, 1);
        cJSON *mv = make_titles(7, "movie", 3, 1);
        int n = cJSON_GetArraySize(mv);
        for (int i = 0; i < n; i++) {
            cJSON_AddItemToArray(tv, cJSON_Duplicate(cJSON_GetArrayItem(mv, i), 1));
        }
        cJSON_Delete(mv);
        cJSON *person = cJSON_CreateObject();
        cJSON_AddNumberToObject(person, "id", 5);
        cJSON_AddStringToObject(person, "name", "A Person");
        cJSON_AddStringToObject(person, "media_type", "person");
        cJSON_AddStringToObject(person, "backdrop_path", "/p.jpg");
        cJSON_AddItemToArray(tv, person);
        cJSON *root = cJSON_CreateObject();
        cJSON_AddItemToObject(root, "results", tv);
        http_reply_json(req, 200, root);
        cJSON_Delete(root);
        return;
    }

    /* /3/(tv|movie)/<id>/images */
    if ((strncmp(path, "/3/tv/", 6) == 0 || strncmp(path, "/3/movie/", 9) == 0) &&
        strstr(path, "/images") != NULL) {
        if (m->logo_hang) { http_req_hold(req, NULL, NULL); return; }
        char *inc = http_req_query_param(req, "include_image_language");
        if (inc && strncmp(inc, "zh,", 3) == 0) {
            http_reply_json_str(req, 200,
                "{\"logos\":[{\"file_path\":\"/zh-cn.png\",\"iso_639_1\":\"zh\",\"iso_3166_1\":\"CN\",\"vote_average\":9},"
                "{\"file_path\":\"/zh-tw.png\",\"iso_639_1\":\"zh\",\"iso_3166_1\":\"TW\",\"vote_average\":2},"
                "{\"file_path\":\"/en.png\",\"iso_639_1\":\"en\",\"vote_average\":5}]}");
        } else {
            http_reply_json_str(req, 200,
                "{\"logos\":[{\"file_path\":\"/fr.png\",\"iso_639_1\":\"fr\",\"vote_average\":9},"
                "{\"file_path\":\"/en.png\",\"iso_639_1\":\"en\",\"vote_average\":5}]}");
        }
        free(inc);
        return;
    }

    /* /3/(tv|movie)/<id>/watch/providers */
    if ((strncmp(path, "/3/tv/", 6) == 0 || strncmp(path, "/3/movie/", 9) == 0) &&
        strstr(path, "/watch/providers") != NULL) {
        if (m->availability_down) { http_reply_json_str(req, 500, "{}"); return; }
        const char *id_str = (path[3] == 't') ? path + 6 : path + 9;
        int id = atoi(id_str);
        int pid = 0;
        switch (id) {
        case 1: case 2: case 1001: pid = 8; break;
        case 123: case 1002: case 1004: pid = 9; break;
        case 213562: case 1003: pid = 21; break;
        case 1005: case 1006: case 1007: pid = 337; break;
        default: pid = 0; break;
        }
        char buf[128];
        if (pid) snprintf(buf, sizeof buf, "{\"results\":{\"US\":{\"flatrate\":[{\"provider_id\":%d}]}}}", pid);
        else snprintf(buf, sizeof buf, "{\"results\":{\"US\":{\"flatrate\":[]}}}");
        http_reply_json_str(req, 200, buf);
        return;
    }

    /* /3/find/tt... */
    if (strncmp(path, "/3/find/tt", 10) == 0) {
        if (m->find_hang) { http_req_hold(req, NULL, NULL); return; }
        const char *id = path + 8;
        if (strcmp(id, "tt1234567") == 0) {
            http_reply_json_str(req, 200,
                "{\"movie_results\":[{\"genre_ids\":[35],\"release_date\":\"2024-02-01\","
                "\"vote_average\":7.56,\"overview\":\"A film  about people\\nwho discover an unexpected world.\"}],"
                "\"tv_results\":[]}");
        } else if (strcmp(id, "tt7654321") == 0) {
            http_reply_json_str(req, 200,
                "{\"movie_results\":[],"
                "\"tv_results\":[{\"genre_ids\":[18],\"first_air_date\":\"2012-03-01\","
                "\"vote_average\":8.34,\"overview\":\"A series  about people\\nwho discover an unexpected world.\"}]}");
        } else {
            http_reply_json_str(req, 200, "{\"movie_results\":[],\"tv_results\":[]}");
        }
        return;
    }

    if (strcmp(path, "/3/search/multi") == 0) {
        char *query = http_req_query_param(req, "query");
        if (query && strcmp(query, "Just Add Magic") == 0) {
            http_reply_json_str(req, 200,
                "{\"results\":[{\"id\":123,\"media_type\":\"tv\",\"name\":\"Just Add Magic\","
                "\"genre_ids\":[18],\"first_air_date\":\"2015-01-01\",\"vote_average\":7.86,"
                "\"overview\":\"Three friends  find a cookbook.\",\"backdrop_path\":\"/magic.jpg\"}]}");
        } else if (query && strcmp(query, "Crystal Lake") == 0) {
            http_reply_json_str(req, 200,
                "{\"results\":[{\"id\":213562,\"media_type\":\"tv\",\"name\":\"Crystal Lake\","
                "\"popularity\":141,\"genre_ids\":[18],\"first_air_date\":\"2026-01-01\","
                "\"vote_average\":7.23,\"overview\":\"A series  story.\",\"backdrop_path\":\"/lake.jpg\"},"
                "{\"id\":1267470,\"media_type\":\"movie\",\"title\":\"Crystal Lake\",\"popularity\":1.7}]}");
        } else if (query && strcmp(query, "Same Title") == 0) {
            http_reply_json_str(req, 200,
                "{\"results\":[{\"id\":1,\"media_type\":\"movie\",\"title\":\"Same Title\",\"popularity\":25},"
                "{\"id\":2,\"media_type\":\"tv\",\"name\":\"Same Title\",\"popularity\":20}]}");
        } else if (query && strcmp(query, "The Rainmaker") == 0) {
            http_reply_json_str(req, 200,
                "{\"results\":[{\"id\":1001,\"media_type\":\"tv\",\"name\":\"The Rainmaker\","
                "\"popularity\":25,\"genre_ids\":[18],\"first_air_date\":\"2025-01-01\","
                "\"vote_average\":8,\"overview\":\"A new series.\",\"backdrop_path\":\"/new-rain.jpg\"},"
                "{\"id\":1002,\"media_type\":\"movie\",\"title\":\"The Rainmaker\","
                "\"popularity\":15,\"genre_ids\":[35],\"release_date\":\"1997-01-01\","
                "\"vote_average\":7,\"overview\":\"An older film.\",\"backdrop_path\":\"/old-rain.jpg\"}]}");
        } else if (query && strcmp(query, "Survivor USA") == 0) {
            http_reply_json_str(req, 200,
                "{\"results\":[{\"id\":1003,\"media_type\":\"tv\",\"name\":\"Survivor\","
                "\"popularity\":30,\"genre_ids\":[18],\"first_air_date\":\"2000-01-01\","
                "\"vote_average\":8,\"overview\":\"The competition.\",\"backdrop_path\":\"/survivor.jpg\"}]}");
        } else if (query && strcmp(query, "SVU: Special Victims Unit") == 0) {
            http_reply_json_str(req, 200,
                "{\"results\":[{\"id\":1004,\"media_type\":\"tv\",\"name\":\"Law & Order: Special Victims Unit\","
                "\"popularity\":40,\"genre_ids\":[18],\"first_air_date\":\"1999-01-01\","
                "\"vote_average\":8,\"overview\":\"The detectives.\",\"backdrop_path\":\"/svu.jpg\"}]}");
        } else if (query && strcmp(query, "Tim Burton's The Nightmare Before Christmas") == 0) {
            http_reply_json_str(req, 200,
                "{\"results\":[{\"id\":1005,\"media_type\":\"movie\",\"title\":\"The Nightmare Before Christmas\","
                "\"popularity\":40,\"genre_ids\":[35],\"release_date\":\"1993-01-01\","
                "\"vote_average\":8,\"overview\":\"A festive film.\",\"backdrop_path\":\"/nightmare.jpg\"}]}");
        } else if (query && strcmp(query, "Star Wars: The Mandalorian and Grogu") == 0) {
            http_reply_json_str(req, 200,
                "{\"results\":[{\"id\":1006,\"media_type\":\"movie\",\"title\":\"The Mandalorian and Grogu\","
                "\"popularity\":40,\"genre_ids\":[35],\"release_date\":\"2026-01-01\","
                "\"vote_average\":8,\"overview\":\"A space film.\",\"backdrop_path\":\"/grogu.jpg\"},"
                "{\"id\":1007,\"media_type\":\"tv\",\"name\":\"Star Wars: The Mandalorian and Grogu Official Podcast\","
                "\"popularity\":20,\"first_air_date\":\"2026-01-01\",\"overview\":\"A podcast.\"}]}");
        } else {
            http_reply_json_str(req, 200, "{\"results\":[]}");
        }
        free(query);
        return;
    }

    http_reply_json_str(req, 404, "{}");
}

/* ------------------------------------------------------------------ test config & sync helpers */

typedef struct {
    cJSON *cfg;
    int locked; /* it can't be written */
} MemStore;

static cJSON *mem_read(void *ctx)
{
    MemStore *ms = ctx;
    return cJSON_Duplicate(ms->cfg, 1);
}

static int mem_write(const cJSON *cfg, void *ctx)
{
    MemStore *ms = ctx;
    if (ms->locked) return -1;
    cJSON_Delete(ms->cfg);
    ms->cfg = cJSON_Duplicate(cfg, 1);
    return 0;
}

static void tv_region_us(TmdbRegionDoneCb done, void *done_ctx, void *ctx)
{
    (void)ctx;
    done("US", done_ctx);
}

static Tmdb *make_tmdb(Loop *loop, WorkPool *work, MemStore *ms, const char *init_key)
{
    ms->locked = 0;
    ms->cfg = cJSON_CreateObject();
    if (init_key) cJSON_AddStringToObject(ms->cfg, "tmdbKey", init_key);
    TmdbOpts opts = {
        .loop = loop,
        .work = work,
        .read_config = mem_read,
        .write_config = mem_write,
        .tv_region = tv_region_us,
        .cb_ctx = ms
    };
    return tmdb_new(&opts);
}

typedef struct {
    int done;
    cJSON *json;
    LangProblem *err;
} AsyncRes;

static void on_json_res(cJSON *res, void *ctx)
{
    AsyncRes *ar = ctx;
    ar->json = res;
    ar->done = 1;
}

static void on_key_res(cJSON *status, LangProblem *err, void *ctx)
{
    AsyncRes *ar = ctx;
    ar->json = status;
    ar->err = err;
    ar->done = 1;
}

static void wait_done(Loop *loop, int *done, int timeout_ms)
{
    int64_t end = monotonic_ms() + timeout_ms;
    while (!*done && monotonic_ms() < end) loop_step(loop, 20);
}

static cJSON *featured_sync(Loop *loop, Tmdb *t, const char *title, int has_art)
{
    AsyncRes ar = { 0 };
    tmdb_featured(t, title, has_art, on_json_res, &ar);
    wait_done(loop, &ar.done, 8000);
    CHECK(ar.done, "tmdb_featured completed");
    return ar.json;
}

static cJSON *imdb_sync(Loop *loop, Tmdb *t, const char *id, const char *type)
{
    AsyncRes ar = { 0 };
    tmdb_details_by_imdb(t, id, type, on_json_res, &ar);
    wait_done(loop, &ar.done, 8000);
    CHECK(ar.done, "tmdb_details_by_imdb completed");
    return ar.json;
}

static cJSON *title_sync(Loop *loop, Tmdb *t, const char *input, const char *prov, int year)
{
    AsyncRes ar = { 0 };
    tmdb_details_by_title(t, input, prov, year, on_json_res, &ar);
    wait_done(loop, &ar.done, 8000);
    CHECK(ar.done, "tmdb_details_by_title completed");
    return ar.json;
}

static const char *jstr(const cJSON *o, const char *k)
{
    const char *s = o ? cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(o, k)) : NULL;
    return s ? s : "";
}

static double jnum(const cJSON *o, const char *k)
{
    const cJSON *it = o ? cJSON_GetObjectItemCaseSensitive(o, k) : NULL;
    return cJSON_IsNumber(it) ? it->valuedouble : 0.0;
}

static void write_f(const char *dir, const char *name, const char *text)
{
    char p[512];
    snprintf(p, sizeof p, "%s/%s", dir, name);
    CHECK(write_file_atomic(p, text, strlen(text), 0644) == 0, "write %s", name);
}

int main(void)
{
    Loop *loop = loop_new();
    WorkPool *work = work_pool_new(loop, 16);
    MockTmdb m = { 0 };
    HttpServer *srv = http_server_start(loop, "127.0.0.1", 0, mock_handler, &m);
    CHECK(srv != NULL, "mock server started");

    int port = http_server_port(srv);
    char api_url[128], img_url[128];
    snprintf(api_url, sizeof api_url, "http://127.0.0.1:%d/3", port);
    snprintf(img_url, sizeof img_url, "http://127.0.0.1:%d/img", port);
    setenv("HOMEPLUS_TMDB", api_url, 1);
    setenv("HOMEPLUS_TMDB_IMAGES", img_url, 1);
    unsetenv("HOMEPLUS_TMDB_DETAILS_MAX");
    unsetenv("HOMEPLUS_TMDB_LISTS_MAX");

    char expect_buf[256];

    /* 1. without a key nothing is fetched */
    {
        size_t before = m.nhits;
        MemStore ms = { 0 };
        Tmdb *t = make_tmdb(loop, work, &ms, NULL);
        cJSON *f = featured_sync(loop, t, "Netflix", 0);
        SAME(jstr(f, "kind"), "", "no key kind");
        SAME(jstr(f, "provider"), "", "no key provider");
        CHECK(cJSON_GetArraySize(cJSON_GetObjectItemCaseSensitive(f, "items")) == 0, "no key items empty");
        CHECK(cJSON_GetArraySize(f) == 3, "kind, provider and items alone");
        CHECK(m.nhits == before, "no HTTP hits without key");
        cJSON *st = tmdb_status(t);
        CHECK(cJSON_IsFalse(cJSON_GetObjectItemCaseSensitive(st, "configured")), "configured false");
        cJSON_Delete(st);
        cJSON_Delete(f);
        tmdb_free(t);
        cJSON_Delete(ms.cfg);
    }

    /* 2. exact or clearly dominant provider title gets details; close namesakes stay plain */
    {
        MemStore ms = { 0 };
        Tmdb *t = make_tmdb(loop, work, &ms, "goodkey");
        cJSON *info = title_sync(loop, t, "Just Add Magic - Season 1", NULL, 0);
        CHECK(info != NULL, "Just Add Magic found");
        SAME(jstr(info, "type"), "series", "type");
        SAME(jstr(info, "genre"), "Drama", "genre");
        CHECK((int)jnum(info, "year") == 2015, "year 2015");
        CHECK(fabs(jnum(info, "rating") - 7.9) < 0.001, "rating 7.9");
        SAME(jstr(info, "overview"), "Three friends find a cookbook.", "overview");
        snprintf(expect_buf, sizeof expect_buf, "%s/w1280/magic.jpg", img_url);
        SAME(jstr(info, "background"), expect_buf, "background");
        snprintf(expect_buf, sizeof expect_buf, "%s/w500/en.png", img_url);
        SAME(jstr(info, "logo"), expect_buf, "logo");
        CHECK(cJSON_GetArraySize(info) == 7, "and nothing else");
        cJSON_Delete(info);

        cJSON *cl = title_sync(loop, t, "Crystal Lake", NULL, 0);
        CHECK(cl != NULL, "Crystal Lake dominant");
        SAME(jstr(cl, "type"), "series", "cl type");
        SAME(jstr(cl, "genre"), "Drama", "cl genre");
        CHECK((int)jnum(cl, "year") == 2026, "cl year");
        CHECK(fabs(jnum(cl, "rating") - 7.2) < 0.001, "cl rating");
        SAME(jstr(cl, "overview"), "A series story.", "cl overview");
        snprintf(expect_buf, sizeof expect_buf, "%s/w1280/lake.jpg", img_url);
        SAME(jstr(cl, "background"), expect_buf, "cl background");
        snprintf(expect_buf, sizeof expect_buf, "%s/w500/en.png", img_url);
        SAME(jstr(cl, "logo"), expect_buf, "cl logo");
        CHECK(cJSON_GetArraySize(cl) == 7, "cl: and nothing else");
        cJSON_Delete(cl);

        CHECK(title_sync(loop, t, "Same Title", NULL, 0) == NULL, "close namesakes stay plain");
        size_t hits = count_hits_prefix(&m, "/3/search/multi");
        cJSON *cached = title_sync(loop, t, "Just Add Magic - Season 1", NULL, 0);
        CHECK(cached != NULL, "cached returned");
        cJSON_Delete(cached);
        CHECK(count_hits_prefix(&m, "/3/search/multi") == hits, "details are cached");
        tmdb_free(t);
        cJSON_Delete(ms.cfg);
    }

    /* 3. provider availability resolves close namesakes, with separate caches per provider */
    {
        MemStore ms = { 0 };
        Tmdb *t = make_tmdb(loop, work, &ms, "goodkey");
        cJSON *r1 = title_sync(loop, t, "The Rainmaker", "Netflix", 0);
        SAME(jstr(r1, "overview"), "A new series.", "Netflix Rainmaker");
        cJSON_Delete(r1);
        cJSON *r2 = title_sync(loop, t, "The Rainmaker", "Prime Video", 0);
        SAME(jstr(r2, "overview"), "An older film.", "Prime Video Rainmaker");
        cJSON_Delete(r2);
        CHECK(title_sync(loop, t, "The Rainmaker", "Stan", 0) == NULL, "Stan cannot reuse Netflix match");
        CHECK(title_sync(loop, t, "Same Title", "Netflix", 0) == NULL, "two available namesakes remain plain");
        cJSON *r3 = title_sync(loop, t, "The Rainmaker (1997)", "Prime Video", 0);
        SAME(jstr(r3, "overview"), "An older film.", "explicit year identifies film");
        cJSON_Delete(r3);
        tmdb_free(t);
        cJSON_Delete(ms.cfg);
    }

    /* 4. even a dominant exact name must be on the selected provider */
    {
        MemStore ms = { 0 };
        Tmdb *t = make_tmdb(loop, work, &ms, "goodkey");
        cJSON *r1 = title_sync(loop, t, "Crystal Lake", "Stan", 0);
        SAME(jstr(r1, "overview"), "A series story.", "Crystal Lake on Stan");
        cJSON_Delete(r1);
        CHECK(title_sync(loop, t, "Crystal Lake", "Netflix", 0) == NULL, "Crystal Lake not on Netflix");
        CHECK(title_sync(loop, t, "Just Add Magic", "Netflix", 0) == NULL, "Just Add Magic not on Netflix");
        cJSON *r2 = title_sync(loop, t, "Just Add Magic", "Prime Video", 0);
        SAME(jstr(r2, "overview"), "Three friends find a cookbook.", "Just Add Magic on Prime");
        cJSON_Delete(r2);
        tmdb_free(t);
        cJSON_Delete(ms.cfg);
    }

    /* 5. provider availability confirms likely title aliases */
    {
        MemStore ms = { 0 };
        Tmdb *t = make_tmdb(loop, work, &ms, "goodkey");
        cJSON *r1 = title_sync(loop, t, "Survivor USA", "Stan", 0);
        SAME(jstr(r1, "overview"), "The competition.", "Survivor USA alias");
        cJSON_Delete(r1);
        cJSON *r2 = title_sync(loop, t, "SVU: Special Victims Unit", "Prime Video", 0);
        SAME(jstr(r2, "overview"), "The detectives.", "SVU alias");
        cJSON_Delete(r2);
        cJSON *r3 = title_sync(loop, t, "Tim Burton's The Nightmare Before Christmas", "Disney+", 0);
        SAME(jstr(r3, "overview"), "A festive film.", "Nightmare alias");
        cJSON_Delete(r3);
        cJSON *r4 = title_sync(loop, t, "Star Wars: The Mandalorian and Grogu", "Disney+", 0);
        SAME(jstr(r4, "overview"), "A space film.", "Grogu movie wins over podcast");
        cJSON_Delete(r4);
        CHECK(title_sync(loop, t, "Survivor USA", NULL, 0) == NULL, "inexact title needs provider check");
        tmdb_free(t);
        cJSON_Delete(ms.cfg);
    }

    /* 6. unavailable provider data leaves uncertain cards plain */
    {
        m.availability_down = 1;
        MemStore ms = { 0 };
        Tmdb *t = make_tmdb(loop, work, &ms, "goodkey");
        CHECK(title_sync(loop, t, "The Rainmaker", "Netflix", 0) == NULL, "unavailable Rainmaker");
        CHECK(title_sync(loop, t, "Just Add Magic", "Prime Video", 0) == NULL, "unverified exact stays plain");
        m.availability_down = 0;
        tmdb_free(t);
        cJSON_Delete(ms.cfg);
    }

    /* 7. failed availability requests retry after the short backoff */
    {
        MemStore ms = { 0 };
        Tmdb *t = make_tmdb(loop, work, &ms, "goodkey");
        m.availability_down = 1;
        CHECK(title_sync(loop, t, "The Rainmaker", "Netflix", 0) == NULL, "down -> NULL");
        m.availability_down = 0;
        g_clock_offset_ms = 6LL * 60LL * 1000LL;
        util_set_clock_fn(mock_clock_ms);
        cJSON *r = title_sync(loop, t, "The Rainmaker", "Netflix", 0);
        SAME(jstr(r, "overview"), "A new series.", "retried after 6m");
        cJSON_Delete(r);
        util_set_clock_fn(NULL);
        g_clock_offset_ms = 0;
        tmdb_free(t);
        cJSON_Delete(ms.cfg);
    }

    /* 8. an availability outage keeps previously verified details */
    {
        MemStore ms = { 0 };
        Tmdb *t = make_tmdb(loop, work, &ms, "goodkey");
        cJSON *first = title_sync(loop, t, "The Rainmaker", "Netflix", 0);
        CHECK(first != NULL, "initial verified");
        g_clock_offset_ms = 13LL * 3600LL * 1000LL;
        util_set_clock_fn(mock_clock_ms);
        m.availability_down = 1;
        cJSON *again = title_sync(loop, t, "The Rainmaker", "Netflix", 0);
        CHECK(again != NULL && cJSON_Compare(first, again, 1), "kept previously verified details");
        cJSON_Delete(first);
        cJSON_Delete(again);
        m.availability_down = 0;
        util_set_clock_fn(NULL);
        g_clock_offset_ms = 0;
        tmdb_free(t);
        cJSON_Delete(ms.cfg);
    }

    /* 9. simultaneous ambiguous cards share the provider list lookup */
    {
        MemStore ms = { 0 };
        Tmdb *t = make_tmdb(loop, work, &ms, "goodkey");
        size_t before = count_hits_prefix(&m, "/3/watch/providers/");
        AsyncRes a1 = { 0 }, a2 = { 0 };
        tmdb_details_by_title(t, "The Rainmaker", "Netflix", 0, on_json_res, &a1);
        tmdb_details_by_title(t, "Same Title", "Netflix", 0, on_json_res, &a2);
        int64_t end = monotonic_ms() + 8000;
        while ((!a1.done || !a2.done) && monotonic_ms() < end) loop_step(loop, 20);
        CHECK(a1.done && a2.done, "both simultaneous title lookups done");
        CHECK(count_hits_prefix(&m, "/3/watch/providers/") - before == 2, "shared single tv+movie provider lookup");
        cJSON_Delete(a1.json);
        cJSON_Delete(a2.json);
        tmdb_free(t);
        cJSON_Delete(ms.cfg);
    }

    /* 10. "Netflix" is Netflix, not "Netflix basic with Ads" */
    {
        MemStore ms = { 0 };
        Tmdb *t = make_tmdb(loop, work, &ms, "goodkey");
        cJSON *f = featured_sync(loop, t, "Netflix", 1);
        SAME(jstr(f, "kind"), "popular", "Netflix kind");
        SAME(jstr(f, "provider"), "Netflix", "Netflix provider");
        const Hit *lh = last_hit_prefix(&m, "/3/discover/");
        CHECK(lh != NULL, "discover hit exists");
        char *wp = query_get(lh->query, "with_watch_providers");
        char *wr = query_get(lh->query, "watch_region");
        SAME(wp, "8", "Netflix provider id 8");
        SAME(wr, "US", "watch_region US");
        free(wp);
        free(wr);
        cJSON_Delete(f);
        tmdb_free(t);
        cJSON_Delete(ms.cfg);
    }

    /* 11. "Prime Video" is Amazon Prime Video, and "Disney+" is Disney Plus */
    {
        MemStore ms = { 0 };
        Tmdb *t = make_tmdb(loop, work, &ms, "goodkey");
        cJSON *f1 = featured_sync(loop, t, "Prime Video", 1);
        SAME(jstr(f1, "provider"), "Amazon Prime Video", "Prime Video -> Amazon Prime Video");
        cJSON_Delete(f1);
        cJSON *f2 = featured_sync(loop, t, "Disney+", 1);
        SAME(jstr(f2, "provider"), "Disney Plus", "Disney+ -> Disney Plus");
        cJSON_Delete(f2);
        tmdb_free(t);
        cJSON_Delete(ms.cfg);
    }

    /* 12. "YouTube" isn't YouTube Premium: with no picture of its own it gets what's trending */
    {
        MemStore ms = { 0 };
        Tmdb *t = make_tmdb(loop, work, &ms, "goodkey");
        cJSON *tr = featured_sync(loop, t, "YouTube", 0);
        SAME(jstr(tr, "kind"), "trending", "YouTube trending");
        cJSON *items = cJSON_GetObjectItemCaseSensitive(tr, "items");
        int n = cJSON_GetArraySize(items);
        CHECK(n >= 3, "trending has >= 3 items");
        int all_tv_or_movie = 1;
        for (int i = 0; i < n; i++) {
            const char *ty = jstr(cJSON_GetArrayItem(items, i), "type");
            if (strcmp(ty, "series") != 0 && strcmp(ty, "movie") != 0) all_tv_or_movie = 0;
        }
        CHECK(all_tv_or_movie, "people are left out");
        cJSON_Delete(tr);

        cJSON *with_art = featured_sync(loop, t, "YouTube", 1);
        SAME(jstr(with_art, "kind"), "", "app with own art keeps it");
        cJSON_Delete(with_art);
        tmdb_free(t);
        cJSON_Delete(ms.cfg);
    }

    /* 13. titles have artwork, type, year, rating and synopsis, most popular first */
    {
        MemStore ms = { 0 };
        Tmdb *t = make_tmdb(loop, work, &ms, "goodkey");
        cJSON *f = featured_sync(loop, t, "Netflix", 1);
        cJSON *items = cJSON_GetObjectItemCaseSensitive(f, "items");
        int n = cJSON_GetArraySize(items);
        CHECK(n > 0 && n <= 10, "1..10 items");
        char bg_pre[256], en_logo[256];
        snprintf(bg_pre, sizeof bg_pre, "%s/w1280/", img_url);
        snprintf(en_logo, sizeof en_logo, "%s/w500/en.png", img_url);
        int all_bg = 1, all_logo = 1, has_missing = 0, has_nopic = 0;
        const char *movie_genre = NULL;
        for (int i = 0; i < n; i++) {
            cJSON *it = cJSON_GetArrayItem(items, i);
            if (strncmp(jstr(it, "background"), bg_pre, strlen(bg_pre)) != 0) all_bg = 0;
            if (strcmp(jstr(it, "logo"), en_logo) != 0) all_logo = 0;
            if (jnum(it, "rating") == 0.0 && jstr(it, "overview")[0] == '\0' && jstr(it, "genre")[0] == '\0') has_missing = 1;
            if (strcmp(jstr(it, "name"), "no picture") == 0) has_nopic = 1;
            if (!movie_genre && strcmp(jstr(it, "type"), "movie") == 0) movie_genre = jstr(it, "genre");
        }
        CHECK(all_bg, "every title has backdrop");
        CHECK(all_logo, "English logo wins");
        cJSON *it0 = cJSON_GetArrayItem(items, 0);
        SAME(jstr(it0, "type"), "series", "items[0] series");
        SAME(jstr(it0, "genre"), "Drama", "items[0] Drama");
        CHECK(movie_genre && strcmp(movie_genre, "Comedy") == 0, "first movie is Comedy");
        CHECK((int)jnum(it0, "year") == 2020, "items[0] year 2020");
        CHECK(fabs(jnum(it0, "rating") - 8.5) < 0.001, "items[0] rating 8.5");
        SAME(jstr(it0, "overview"), "A tv story about people who discover an unexpected world.", "items[0] overview");
        CHECK(has_missing, "titles with missing metadata stay usable");
        CHECK(!has_nopic, "no picture excluded");
        cJSON_Delete(f);
        tmdb_free(t);
        cJSON_Delete(ms.cfg);
    }

    /* 14. titles still appear if genre names are unavailable */
    {
        m.genre_down = 1;
        MemStore ms = { 0 };
        Tmdb *t = make_tmdb(loop, work, &ms, "goodkey");
        cJSON *f = featured_sync(loop, t, "Netflix", 1);
        cJSON *items = cJSON_GetObjectItemCaseSensitive(f, "items");
        CHECK(cJSON_GetArraySize(items) > 0, "items appear without genres");
        cJSON *it0 = cJSON_GetArrayItem(items, 0);
        SAME(jstr(it0, "genre"), "", "empty genre");
        CHECK(fabs(jnum(it0, "rating") - 8.5) < 0.001, "rating still 8.5");
        cJSON_Delete(f);
        m.genre_down = 0;
        tmdb_free(t);
        cJSON_Delete(ms.cfg);
    }

    /* 15. paused IMDb titles have genre, year, rating and synopsis */
    {
        MemStore ms = { 0 };
        Tmdb *t = make_tmdb(loop, work, &ms, "goodkey");
        size_t before = count_hits_exact(&m, "/3/find/tt1234567");
        AsyncRes a1 = { 0 }, a2 = { 0 };
        tmdb_details_by_imdb(t, "tt1234567", "movie", on_json_res, &a1);
        tmdb_details_by_imdb(t, "tt1234567", "movie", on_json_res, &a2);
        int64_t end = monotonic_ms() + 8000;
        while ((!a1.done || !a2.done) && monotonic_ms() < end) loop_step(loop, 20);
        CHECK(a1.done && a2.done && a1.json && a2.json, "simultaneous IMDb calls resolved");
        SAME(jstr(a1.json, "genre"), "Comedy", "movie genre");
        CHECK((int)jnum(a1.json, "year") == 2024, "movie year");
        CHECK(fabs(jnum(a1.json, "rating") - 7.6) < 0.001, "movie rating");
        SAME(jstr(a1.json, "overview"), "A film about people who discover an unexpected world.", "movie overview");
        CHECK(cJSON_GetArraySize(a1.json) == 4, "movie: and nothing else");
        CHECK(cJSON_Compare(a1.json, a2.json, 1), "duplicate equals movie");
        CHECK(count_hits_exact(&m, "/3/find/tt1234567") - before == 1, "one lookup for simultaneous requests");
        cJSON_Delete(a1.json);
        cJSON_Delete(a2.json);

        cJSON *ser = imdb_sync(loop, t, "tt7654321", "series");
        SAME(jstr(ser, "genre"), "Drama", "series genre");
        CHECK((int)jnum(ser, "year") == 2012, "series year");
        CHECK(fabs(jnum(ser, "rating") - 8.3) < 0.001, "series rating");
        SAME(jstr(ser, "overview"), "A series about people who discover an unexpected world.", "series overview");
        CHECK(cJSON_GetArraySize(ser) == 4, "series: and nothing else");
        cJSON_Delete(ser);

        CHECK(imdb_sync(loop, t, "tt0000000", "movie") == NULL, "unmatched IMDb NULL");
        CHECK(imdb_sync(loop, t, "kitsu:123", "series") == NULL, "non-IMDb NULL");
        tmdb_free(t);
        cJSON_Delete(ms.cfg);
    }

    /* 16. a stalled IMDb and genre lookup cannot hold the Continue Watching shelf */
    {
        m.find_hang = m.genre_hang = 1;
        MemStore ms = { 0 };
        Tmdb *t = make_tmdb(loop, work, &ms, "goodkey");
        int64_t started = monotonic_ms();
        cJSON *r = imdb_sync(loop, t, "tt1234567", "movie");
        int64_t elapsed = monotonic_ms() - started;
        CHECK(r == NULL, "stalled IMDb returns NULL");
        CHECK(elapsed < 5000, "both requests time out together (%lld ms)", (long long)elapsed);
        m.find_hang = m.genre_hang = 0;
        tmdb_free(t);
        cJSON_Delete(ms.cfg);
    }

    /* 17. a shared genre request keeps the Continue Watching deadline */
    {
        m.genre_hang = 1;
        MemStore ms = { 0 };
        Tmdb *t = make_tmdb(loop, work, &ms, "goodkey");
        size_t before = count_hits_prefix(&m, "/3/genre/");
        AsyncRes feat = { 0 };
        tmdb_featured(t, "Netflix", 1, on_json_res, &feat);
        int64_t wait_end = monotonic_ms() + 3000;
        while (count_hits_prefix(&m, "/3/genre/") == before && monotonic_ms() < wait_end) {
            loop_step(loop, 10);
        }
        CHECK(count_hits_prefix(&m, "/3/genre/") > before, "featured genres requested");
        int64_t started = monotonic_ms();
        cJSON *details = imdb_sync(loop, t, "tt1234567", "movie");
        int64_t elapsed = monotonic_ms() - started;
        CHECK(elapsed < 3200, "joining featured genres keeps short deadline (%lld ms)", (long long)elapsed);
        CHECK(details != NULL, "IMDb details resolved");
        SAME(jstr(details, "overview"), "A film about people who discover an unexpected world.", "overview ok");
        SAME(jstr(details, "genre"), "", "genre empty when hung");
        cJSON_Delete(details);
        wait_done(loop, &feat.done, 5000);
        CHECK(feat.done, "featured also finished");
        cJSON_Delete(feat.json);
        m.genre_hang = 0;
        tmdb_free(t);
        cJSON_Delete(ms.cfg);
    }

    /* 18. a list is fetched once, then kept */
    {
        MemStore ms = { 0 };
        Tmdb *t = make_tmdb(loop, work, &ms, "goodkey");
        cJSON *f1 = featured_sync(loop, t, "Netflix", 1);
        size_t n = count_hits_prefix(&m, "/3/discover/");
        cJSON *f2 = featured_sync(loop, t, "Netflix", 1);
        CHECK(count_hits_prefix(&m, "/3/discover/") == n, "list cached");
        cJSON_Delete(f1);
        cJSON_Delete(f2);
        tmdb_free(t);
        cJSON_Delete(ms.cfg);
    }

    /* 19. when TMDB stops answering, the last list stays */
    {
        MemStore ms = { 0 };
        Tmdb *t = make_tmdb(loop, work, &ms, "goodkey");
        cJSON *first = featured_sync(loop, t, "Netflix", 1);
        g_clock_offset_ms = 13LL * 3600LL * 1000LL;
        util_set_clock_fn(mock_clock_ms);
        m.down = 1;
        cJSON *again = featured_sync(loop, t, "Netflix", 1);
        CHECK(cJSON_Compare(cJSON_GetObjectItemCaseSensitive(first, "items"),
                            cJSON_GetObjectItemCaseSensitive(again, "items"), 1),
              "last list stays during outage");
        cJSON_Delete(first);
        cJSON_Delete(again);
        m.down = 0;
        util_set_clock_fn(NULL);
        g_clock_offset_ms = 0;
        tmdb_free(t);
        cJSON_Delete(ms.cfg);
    }

    /* 20. a key is checked before it's kept; "" removes it */
    {
        MemStore ms = { 0 };
        Tmdb *t = make_tmdb(loop, work, &ms, NULL);
        AsyncRes ar = { 0 };
        tmdb_set_key(t, "badkey", on_key_res, &ar);
        wait_done(loop, &ar.done, 5000);
        CHECK(ar.done && ar.json == NULL && ar.err != NULL, "badkey rejected");
        CHECK(strstr(problem_message(ar.err), "didn't accept") != NULL, "badkey msg");
        problem_free(ar.err);
        CHECK(cJSON_GetObjectItemCaseSensitive(ms.cfg, "tmdbKey") == NULL, "badkey not saved");

        memset(&ar, 0, sizeof ar);
        tmdb_set_key(t, " goodkey ", on_key_res, &ar);
        wait_done(loop, &ar.done, 5000);
        CHECK(ar.done && ar.json != NULL && ar.err == NULL, "goodkey accepted");
        CHECK(cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(ar.json, "configured")), "configured true");
        cJSON_Delete(ar.json);
        SAME(jstr(ms.cfg, "tmdbKey"), "goodkey", "trimmed key saved");

        ms.locked = 1; /* config.json can't be written: said, and the key there is stays */
        for (int i = 0; i < 2; i++) {
            memset(&ar, 0, sizeof ar);
            tmdb_set_key(t, i ? "" : "good.read.token", on_key_res, &ar);
            wait_done(loop, &ar.done, 5000);
            CHECK(ar.done && !ar.json && ar.err && !strcmp(problem_message(ar.err), CONFIG_NOT_WRITTEN), "%d: not kept", i);
            problem_free(ar.err);
        }
        char why[128] = "";
        CHECK(!tmdb_set_region(t, "AL", why, sizeof why) && !strcmp(why, CONFIG_NOT_WRITTEN), "nor a region: %s", why);
        SAME(jstr(ms.cfg, "tmdbKey"), "goodkey", "the key there was");
        ms.locked = 0;

        memset(&ar, 0, sizeof ar);
        tmdb_set_key(t, "", on_key_res, &ar);
        CHECK(ar.done && ar.json != NULL && ar.err == NULL, "empty removes key");
        CHECK(cJSON_IsFalse(cJSON_GetObjectItemCaseSensitive(ar.json, "configured")), "configured false");
        cJSON_Delete(ar.json);
        CHECK(cJSON_GetObjectItemCaseSensitive(ms.cfg, "tmdbKey") == NULL, "key deleted from config");
        tmdb_free(t);
        cJSON_Delete(ms.cfg);
    }

    /* 21. a Read Access Token is sent as a Bearer token */
    {
        MemStore ms = { 0 };
        Tmdb *t = make_tmdb(loop, work, &ms, NULL);
        AsyncRes ar = { 0 };
        tmdb_set_key(t, "good.read.token", on_key_res, &ar);
        wait_done(loop, &ar.done, 5000);
        CHECK(ar.done && ar.json != NULL && ar.err == NULL, "bearer token accepted");
        cJSON_Delete(ar.json);
        const Hit *last = &m.hits[m.nhits - 1];
        SAME(last->auth, "Bearer good.read.token", "Authorization Bearer header");
        char *ak = query_get(last->query, "api_key");
        CHECK(ak == NULL, "no api_key query param for bearer");
        free(ak);
        tmdb_free(t);
        cJSON_Delete(ms.cfg);
    }

    /* 22. the region is a two-letter country code */
    {
        MemStore ms = { 0 };
        Tmdb *t = make_tmdb(loop, work, &ms, "goodkey");
        char err[128] = "";
        cJSON *st = tmdb_set_region(t, "al", err, sizeof err);
        CHECK(st != NULL, "setRegion al ok");
        SAME(jstr(st, "region"), "AL", "uppercased AL");
        SAME(jstr(ms.cfg, "tmdbRegion"), "AL", "saved AL");
        cJSON_Delete(st);

        err[0] = '\0';
        CHECK(tmdb_set_region(t, "ALB", err, sizeof err) == NULL, "ALB rejected");
        CHECK(strstr(err, "two-letter") != NULL, "two-letter error");

        st = tmdb_set_region(t, "", err, sizeof err);
        CHECK(st != NULL, "clear region ok");
        cJSON_Delete(st);
        CHECK(cJSON_GetObjectItemCaseSensitive(ms.cfg, "tmdbRegion") == NULL, "tmdbRegion deleted");
        tmdb_free(t);
        cJSON_Delete(ms.cfg);
    }

    /* 23. asks in the language Home+ is in, and serves nothing it asked in another */
    {
        char dir[] = "/tmp/homeplus-tmdb-test-XXXXXX";
        CHECK(mkdtemp(dir) != NULL, "mkdtemp");
        write_f(dir, "fr.json", "{\"name\":\"Fran\\u00e7ais\",\"tmdb\":\"fr-FR\",\"strings\":{}}");
        write_f(dir, "de.json", "{\"name\":\"Deutsch\",\"tmdb\":\"de-DE\",\"strings\":{}}");
        write_f(dir, "zh-Hant.json", "{\"name\":\"\\u7e41\\u9ad4\\u4e2d\\u6587\",\"tmdb\":\"zh-TW\",\"strings\":{}}");
        write_f(dir, "ca.json", "{\"name\":\"Catal\\u00e0\",\"strings\":{}}");
        lang_clear();

        MemStore ms = { 0 };
        Tmdb *t = make_tmdb(loop, work, &ms, "goodkey");
        char logo_en[256], logo_fr[256], logo_zhtw[256];
        snprintf(logo_en, sizeof logo_en, "%s/w500/en.png", img_url);
        snprintf(logo_fr, sizeof logo_fr, "%s/w500/fr.png", img_url);
        snprintf(logo_zhtw, sizeof logo_zhtw, "%s/w500/zh-tw.png", img_url);

        cJSON *en_f = featured_sync(loop, t, "Netflix", 0);
        SAME(jstr(cJSON_GetArrayItem(cJSON_GetObjectItemCaseSensitive(en_f, "items"), 0), "logo"), logo_en, "en logo");
        cJSON_Delete(en_f);
        char *ql = query_get(last_hit_prefix(&m, "/3/discover/")->query, "language");
        SAME(ql, "en-US", "discover en-US"); free(ql);
        ql = query_get(last_hit_prefix(&m, "/3/genre/")->query, "language");
        SAME(ql, "en-US", "genre en-US"); free(ql);

        CHECK(lang_use("fr", dir) == 1, "lang_use fr");
        size_t disc_before = count_hits_prefix(&m, "/3/discover/");
        cJSON *fr_f = featured_sync(loop, t, "Netflix", 0);
        CHECK(count_hits_prefix(&m, "/3/discover/") == disc_before + 2, "fr fetches new list");
        ql = query_get(last_hit_prefix(&m, "/3/discover/")->query, "language");
        SAME(ql, "fr-FR", "discover fr-FR"); free(ql);
        ql = query_get(last_hit_prefix(&m, "/3/genre/")->query, "language");
        SAME(ql, "fr-FR", "genre fr-FR"); free(ql);
        ql = query_get(m.hits[m.nhits - 1].query, "include_image_language");
        SAME(ql, "fr,en,null", "include_image_language fr"); free(ql);
        SAME(jstr(cJSON_GetArrayItem(cJSON_GetObjectItemCaseSensitive(fr_f, "items"), 0), "logo"), logo_fr, "fr logo");
        cJSON_Delete(fr_f);

        cJSON *d1 = imdb_sync(loop, t, "tt1234567", "movie");
        cJSON_Delete(d1);
        ql = query_get(last_hit_prefix(&m, "/3/find/")->query, "language");
        SAME(ql, "fr-FR", "find fr-FR"); free(ql);

        cJSON *d2 = title_sync(loop, t, "Just Add Magic", NULL, 0);
        cJSON_Delete(d2);
        ql = query_get(last_hit_prefix(&m, "/3/search/multi")->query, "language");
        SAME(ql, "fr-FR", "search fr-FR"); free(ql);
        CHECK(strstr(last_hit_prefix(&m, "/3/search/multi")->query, "query=Just+Add+Magic") != NULL,
              "the query is form-encoded, as URLSearchParams does it");

        cJSON *tr = featured_sync(loop, t, "YouTube", 0);
        SAME(jstr(tr, "kind"), "trending", "trending fr");
        cJSON_Delete(tr);
        ql = query_get(last_hit_prefix(&m, "/3/trending/")->query, "language");
        SAME(ql, "fr-FR", "trending fr-FR"); free(ql);

        size_t before = m.nhits;
        cJSON_Delete(featured_sync(loop, t, "Netflix", 0));
        cJSON_Delete(imdb_sync(loop, t, "tt1234567", "movie"));
        cJSON_Delete(title_sync(loop, t, "Just Add Magic", NULL, 0));
        CHECK(m.nhits == before, "all kept in fr");

        CHECK(lang_use("de", dir) == 1, "lang_use de");
        cJSON *de_f = featured_sync(loop, t, "Netflix", 0);
        SAME(jstr(cJSON_GetArrayItem(cJSON_GetObjectItemCaseSensitive(de_f, "items"), 0), "logo"), logo_en, "de falls back to en logo");
        cJSON_Delete(de_f);
        ql = query_get(m.hits[m.nhits - 1].query, "include_image_language");
        SAME(ql, "de,en,null", "include_image_language de"); free(ql);

        CHECK(lang_use("zh-Hant", dir) == 1, "lang_use zh-Hant");
        cJSON *zh_f = featured_sync(loop, t, "Netflix", 0);
        SAME(jstr(cJSON_GetArrayItem(cJSON_GetObjectItemCaseSensitive(zh_f, "items"), 0), "logo"), logo_zhtw, "zh-TW country beats higher-voted zh-CN");
        cJSON_Delete(zh_f);
        ql = query_get(last_hit_prefix(&m, "/3/discover/")->query, "language");
        SAME(ql, "zh-TW", "discover zh-TW"); free(ql);

        CHECK(lang_use("ca", dir) == 1, "lang_use ca");
        before = m.nhits;
        cJSON *ca_f = featured_sync(loop, t, "Netflix", 0);
        SAME(jstr(cJSON_GetArrayItem(cJSON_GetObjectItemCaseSensitive(ca_f, "items"), 0), "logo"), logo_en, "ca reuses en-US");
        cJSON_Delete(ca_f);
        CHECK(m.nhits == before, "ca reused en-US cache");

        CHECK(lang_use("fr", dir) == 1, "back to fr");
        before = m.nhits;
        cJSON_Delete(featured_sync(loop, t, "Netflix", 0));
        CHECK(m.nhits == before, "fr still cached");

        tmdb_forget(t);
        cJSON_Delete(featured_sync(loop, t, "Netflix", 0));
        cJSON_Delete(imdb_sync(loop, t, "tt1234567", "movie"));
        cJSON_Delete(title_sync(loop, t, "Just Add Magic", NULL, 0));
        int saw_disc = 0, saw_genre = 0, saw_find = 0, saw_search = 0;
        for (size_t i = before; i < m.nhits; i++) {
            if (strncmp(m.hits[i].path, "/3/discover/", 12) == 0) saw_disc = 1;
            if (strncmp(m.hits[i].path, "/3/genre/", 9) == 0) saw_genre = 1;
            if (strncmp(m.hits[i].path, "/3/find/", 8) == 0) saw_find = 1;
            if (strncmp(m.hits[i].path, "/3/search/", 10) == 0) saw_search = 1;
        }
        CHECK(saw_disc && saw_genre && saw_find && saw_search, "forget cleared all caches");

        lang_clear();
        rm_rf(dir);
        tmdb_free(t);
        cJSON_Delete(ms.cfg);
    }

    /* 24. localized season suffixes, year hints and slow logos still resolve backdrops */
    {
        MemStore ms = { 0 };
        Tmdb *t = make_tmdb(loop, work, &ms, "goodkey");
        cJSON *r;
        r = title_sync(loop, t, "Just Add Magic - Stagione 2", "Prime Video", 0);
        snprintf(expect_buf, sizeof expect_buf, "%s/w1280/magic.jpg", img_url);
        SAME(jstr(r, "background"), expect_buf, "Stagione 2");
        cJSON_Delete(r);

        r = title_sync(loop, t, "Just Add Magic: Staffel 3", "Prime Video", 0);
        SAME(jstr(r, "overview"), "Three friends find a cookbook.", "Staffel 3");
        cJSON_Delete(r);

        r = title_sync(loop, t, "Just Add Magic (Saison 1)", "Prime Video", 0);
        SAME(jstr(r, "overview"), "Three friends find a cookbook.", "Saison 1");
        cJSON_Delete(r);

        r = title_sync(loop, t, "Just Add Magic - Limited Series", "Prime Video", 0);
        SAME(jstr(r, "overview"), "Three friends find a cookbook.", "Limited Series");
        cJSON_Delete(r);

        r = title_sync(loop, t, "The Rainmaker", NULL, 1997);
        SAME(jstr(r, "overview"), "An older film.", "year hint disambiguates");
        cJSON_Delete(r);

        r = title_sync(loop, t, "Just Add Magic", "Prime Video", 2016);
        SAME(jstr(r, "overview"), "Three friends find a cookbook.", "year hint doesn't discard unique match");
        cJSON_Delete(r);

        m.logo_hang = 1;
        int64_t started = monotonic_ms();
        r = title_sync(loop, t, "Crystal Lake", "Stan", 0);
        int64_t elapsed = monotonic_ms() - started;
        snprintf(expect_buf, sizeof expect_buf, "%s/w1280/lake.jpg", img_url);
        SAME(jstr(r, "background"), expect_buf, "backdrop kept on stalled logo");
        SAME(jstr(r, "logo"), "", "stalled logo is empty");
        CHECK(elapsed < 2500, "stalled logo finished promptly (%lld ms)", (long long)elapsed);
        cJSON_Delete(r);
        m.logo_hang = 0;
        tmdb_free(t);
        cJSON_Delete(ms.cfg);
    }

    /* 25. details cache is bounded with LRU eviction */
    {
        setenv("HOMEPLUS_TMDB_DETAILS_MAX", "2", 1);
        MemStore ms = { 0 };
        Tmdb *t = make_tmdb(loop, work, &ms, "goodkey");
        size_t before = count_hits_prefix(&m, "/3/find/");
        cJSON_Delete(imdb_sync(loop, t, "tt1111111", "movie"));
        cJSON_Delete(imdb_sync(loop, t, "tt2222222", "movie"));
        CHECK(count_hits_prefix(&m, "/3/find/") == before + 2, "two finds");
        cJSON_Delete(imdb_sync(loop, t, "tt1111111", "movie"));
        CHECK(count_hits_prefix(&m, "/3/find/") == before + 2, "cached hit");
        cJSON_Delete(imdb_sync(loop, t, "tt3333333", "movie"));
        CHECK(count_hits_prefix(&m, "/3/find/") == before + 3, "third evicts tt2222222");
        cJSON_Delete(imdb_sync(loop, t, "tt1111111", "movie"));
        CHECK(count_hits_prefix(&m, "/3/find/") == before + 3, "recently touched kept");
        cJSON_Delete(imdb_sync(loop, t, "tt2222222", "movie"));
        CHECK(count_hits_prefix(&m, "/3/find/") == before + 4, "evicted entry re-fetched");
        tmdb_free(t);
        cJSON_Delete(ms.cfg);
        unsetenv("HOMEPLUS_TMDB_DETAILS_MAX");
    }

    /* 26. what's saved while TMDB checks a key is still there once the key is kept */
    {
        MemStore ms = { 0 };
        Tmdb *t = make_tmdb(loop, work, &ms, NULL);
        cJSON_AddStringToObject(ms.cfg, "tmdbRegion", "US");
        cJSON_AddBoolToObject(cJSON_AddObjectToObject(ms.cfg, "prefs"), "sounds", 1);
        m.hold_path = "/3/configuration";
        AsyncRes ar = { 0 };
        tmdb_set_key(t, "goodkey", on_key_res, &ar);
        int64_t end = monotonic_ms() + 5000;
        while (!m.held && monotonic_ms() < end) loop_step(loop, 10);
        CHECK(m.held != NULL, "TMDB is being asked about the key");
        cJSON_ReplaceItemInObjectCaseSensitive(cJSON_GetObjectItemCaseSensitive(ms.cfg, "prefs"), "sounds",
                                               cJSON_CreateFalse()); /* a setting changed on the TV meanwhile */
        char err[128];
        cJSON_Delete(tmdb_set_region(t, "AL", err, sizeof err)); /* and TMDB's own region */
        HttpReq *req = m.held;
        m.held = NULL;
        m.hold_path = NULL;
        if (req) mock_handler(req, &m);
        wait_done(loop, &ar.done, 5000);
        CHECK(ar.done && ar.json && cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(ar.json, "configured")), "kept");
        cJSON_Delete(ar.json);
        SAME(jstr(ms.cfg, "tmdbKey"), "goodkey", "the key");
        SAME(jstr(ms.cfg, "tmdbRegion"), "AL", "the region set meanwhile");
        CHECK(cJSON_IsFalse(cJSON_GetObjectItemCaseSensitive(cJSON_GetObjectItemCaseSensitive(ms.cfg, "prefs"), "sounds")),
              "and the setting");
        CHECK(cJSON_GetArraySize(ms.cfg) == 3 &&
              cJSON_GetArraySize(cJSON_GetObjectItemCaseSensitive(ms.cfg, "prefs")) == 1, "and nothing else");
        tmdb_free(t);
        cJSON_Delete(ms.cfg);
    }

    /* 27. no logo can be asked for: the titles come without, each once */
    {
        MemStore ms = { 0 };
        Tmdb *t = make_tmdb(loop, work, &ms, "goodkey");
        m.refuse = work;
        cJSON *f = featured_sync(loop, t, "Netflix", 1);
        m.refuse = NULL;
        work_pool_refuse(work, 0);
        cJSON *items = cJSON_GetObjectItemCaseSensitive(f, "items"), *it;
        CHECK(cJSON_GetArraySize(items) > 1, "%d titles", cJSON_GetArraySize(items));
        cJSON_ArrayForEach(it, items) CHECK(jstr(it, "logo") && !*jstr(it, "logo") && *jstr(it, "name"), "without a logo");
        cJSON_Delete(f);
        tmdb_free(t);
        cJSON_Delete(ms.cfg);
    }

    free(m.hits);
    http_server_stop(srv);
    work_pool_free(work);
    loop_free(loop);
    http_client_global_cleanup();

    if (failures) {
        printf("tmdb_test: %d FAILED\n", failures);
        return 1;
    }
    printf("tmdb_test: ALL 27 CASES PASSED\n");
    return 0;
}

/* Keyless HD backdrop fallback for recommendation cards whose app only supplies
 * small thumbnails (such as Netflix's ~380x215 cards) when TMDB has no key or
 * no match. Uses TVmaze for series (official, keyless, carries channel & weight)
 * and Stremio's Cinemeta + MetaHub for movies. Only a backdrop URL is returned;
 * never text metadata, and the service's image proxy falls back to LG's
 * supplied thumbnail if the backdrop cannot be fetched. */
#include "artwork_fallback.h"

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cJSON.h"
#include "http_client.h"
#include "js.h"
#include "titles.h"
#include "util.h"

#define AF_LIST_MS    (12LL * 3600LL * 1000LL)
#define AF_RETRY_MS   (5LL * 60LL * 1000LL)
#define AF_TIMEOUT_MS 2000

/* ------------------------------------------------------------------ string helpers */

static int year_of_str(const char *s)
{
    if (!s) return 0;
    size_t w;
    while ((w = js_space(s)) != 0) s += w;
    if (((s[0] == '1' && s[1] == '9') || (s[0] == '2' && s[1] == '0')) &&
        isdigit((unsigned char)s[2]) && isdigit((unsigned char)s[3])) {
        return (s[0] - '0') * 1000 + (s[1] - '0') * 100 + (s[2] - '0') * 10 + (s[3] - '0');
    }
    return 0;
}

/* A field as String() writes it: a name or an id can come as a number. NULL for anything else. */
static const char *json_str(const cJSON *item, char num[32])
{
    if (cJSON_IsNumber(item)) {
        snprintf(num, 32, "%.15g", item->valuedouble);
        return num;
    }
    return cJSON_GetStringValue(item);
}

/* ------------------------------------------------------------------ TVmaze helpers */

static int channel_matches_norm(const char *c, const char *p)
{
    if (!c || !c[0]) return 0;
    if (strcmp(c, p) == 0) return 1;
    size_t pl = strlen(p);
    if (strncmp(c, p, pl) == 0 && strcmp(c + pl, "plus") == 0) return 1;
    if (pl >= 4 && (ends_with(c, p) || ends_with(p, c))) return 1;
    return 0;
}

static int channel_matches(const cJSON *show, const char *provider_title)
{
    if (!show || !provider_title || !provider_title[0]) return 0;
    char *p = title_letters(provider_title);
    if (!p) return 0;
    if (strlen(p) < 3) {
        free(p);
        return 0;
    }
    int matched = 0;
    const cJSON *wc = cJSON_GetObjectItemCaseSensitive(show, "webChannel");
    const char *wc_name = cJSON_IsObject(wc)
        ? cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(wc, "name")) : NULL;
    if (wc_name) {
        char *cn = title_letters(wc_name);
        if (cn) {
            matched = channel_matches_norm(cn, p);
            free(cn);
        }
    }
    if (!matched) {
        const cJSON *net = cJSON_GetObjectItemCaseSensitive(show, "network");
        const char *net_name = cJSON_IsObject(net)
            ? cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(net, "name")) : NULL;
        if (net_name) {
            char *cn = title_letters(net_name);
            if (cn) {
                matched = channel_matches_norm(cn, p);
                free(cn);
            }
        }
    }
    free(p);
    return matched;
}

typedef struct {
    const char *url;
    int is_main;
    double area;
} TvBg;

static int cmp_tvbg(const void *pa, const void *pb)
{
    const TvBg *a = pa, *b = pb;
    if (b->is_main != a->is_main) return b->is_main - a->is_main;
    const double cap = 1920.0 * 1080.0;
    double bc = b->area < cap ? b->area : cap;
    double ac = a->area < cap ? a->area : cap;
    if (bc != ac) return bc > ac ? 1 : -1;
    if (b->area != a->area) return b->area > a->area ? 1 : -1;
    return 0;
}

static char *best_tvmaze_background(const cJSON *images)
{
    if (!cJSON_IsArray(images)) return strdup("");
    int n = cJSON_GetArraySize(images);
    if (n <= 0) return strdup("");

    TvBg *bgs = calloc((size_t)n, sizeof *bgs);
    if (!bgs) return strdup("");
    size_t count = 0;

    for (int i = 0; i < n; i++) {
        const cJSON *img = cJSON_GetArrayItem(images, i);
        if (!cJSON_IsObject(img)) continue;
        const char *type = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(img, "type"));
        if (!type || strcmp(type, "background") != 0) continue;
        const cJSON *res = cJSON_GetObjectItemCaseSensitive(img, "resolutions");
        const cJSON *orig = cJSON_IsObject(res) ? cJSON_GetObjectItemCaseSensitive(res, "original") : NULL;
        if (!cJSON_IsObject(orig)) continue;
        const char *url = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(orig, "url"));
        if (!url || (strncmp(url, "http://", 7) != 0 && strncmp(url, "https://", 8) != 0)) continue;
        double w = js_number_or_0(cJSON_GetObjectItemCaseSensitive(orig, "width"));
        double h = js_number_or_0(cJSON_GetObjectItemCaseSensitive(orig, "height"));
        if (w < 960.0 || h < 540.0 || w <= h) continue;
        bgs[count].url = url;
        bgs[count].is_main = js_yes(cJSON_GetObjectItemCaseSensitive(img, "main")) ? 1 : 0;
        bgs[count].area = w * h;
        count++;
    }

    char *result = NULL;
    if (count > 0) {
        stable_sort(bgs, count, sizeof *bgs, cmp_tvbg);
        result = strdup(bgs[0].url);
    } else {
        result = strdup("");
    }
    free(bgs);
    return result;
}

typedef struct {
    const cJSON *show;
    double weight;
} ShowCand;

static int cmp_show_weight_desc(const void *pa, const void *pb)
{
    const ShowCand *a = pa, *b = pb;
    if (b->weight != a->weight) return b->weight > a->weight ? 1 : -1;
    return 0;
}

/* ------------------------------------------------------------------ LRU & state */

typedef struct CacheEntry {
    char *key;
    int64_t until;
    char *url;
    struct CacheEntry *prev, *next;
} CacheEntry;

typedef struct Waiter {
    ArtworkFallbackReqId id;
    ArtworkFallbackCb cb;
    void *ctx;
    int cancelled;
    struct Waiter *next;
} Waiter;

typedef struct FindJob {
    ArtworkFallback *fb;
    char *cache_id;
    char *title;
    char *title_key;
    char *provider_title;
    char *kept_url;
    int year;
    int strict_year;

    int failed;
    int saw_series;
    char *picked_imdb; /* the series' own, or NULL */

    WorkId active_work;
    Waiter *waiters;
    struct FindJob *next;
} FindJob;

struct ArtworkFallback {
    Loop *loop;
    WorkPool *work;
    char *tvmaze;
    char *cinemeta;
    char *metahub;
    size_t cache_max;

    CacheEntry *lru_head; /* MRU */
    CacheEntry *lru_tail; /* LRU */
    size_t lru_size;

    FindJob *jobs;
    ArtworkFallbackReqId next_req_id;

    int refs;
    int destroyed;
};

static void fb_release(ArtworkFallback *fb)
{
    if (!fb) return;
    if (--fb->refs > 0) return;

    CacheEntry *e = fb->lru_head;
    while (e) {
        CacheEntry *next = e->next;
        free(e->key);
        free(e->url);
        free(e);
        e = next;
    }
    free(fb->tvmaze);
    free(fb->cinemeta);
    free(fb->metahub);
    free(fb);
}

static CacheEntry *lru_find(ArtworkFallback *fb, const char *key)
{
    for (CacheEntry *e = fb->lru_head; e; e = e->next) {
        if (strcmp(e->key, key) == 0) return e;
    }
    return NULL;
}

static void lru_unlink(ArtworkFallback *fb, CacheEntry *e)
{
    if (e->prev) e->prev->next = e->next;
    else fb->lru_head = e->next;
    if (e->next) e->next->prev = e->prev;
    else fb->lru_tail = e->prev;
    e->prev = e->next = NULL;
    fb->lru_size--;
}

static void lru_push_front(ArtworkFallback *fb, CacheEntry *e)
{
    e->prev = NULL;
    e->next = fb->lru_head;
    if (fb->lru_head) fb->lru_head->prev = e;
    else fb->lru_tail = e;
    fb->lru_head = e;
    fb->lru_size++;
}

static void lru_put(ArtworkFallback *fb, const char *key, int64_t until, const char *url)
{
    CacheEntry *e = lru_find(fb, key);
    if (e) {
        lru_unlink(fb, e);
        free(e->url);
        e->url = strdup(url ? url : "");
        e->until = until;
    } else {
        e = calloc(1, sizeof *e);
        if (!e) return;
        e->key = strdup(key);
        e->url = strdup(url ? url : "");
        e->until = until;
        if (!e->key || !e->url) {
            free(e->key);
            free(e->url);
            free(e);
            return;
        }
    }
    lru_push_front(fb, e);
    while (fb->lru_size > fb->cache_max && fb->lru_tail) {
        CacheEntry *old = fb->lru_tail;
        lru_unlink(fb, old);
        free(old->key);
        free(old->url);
        free(old);
    }
}

static void job_unlink(ArtworkFallback *fb, FindJob *job)
{
    FindJob **pp = &fb->jobs;
    while (*pp) {
        if (*pp == job) {
            *pp = job->next;
            job->next = NULL;
            return;
        }
        pp = &(*pp)->next;
    }
}

static void job_free(FindJob *job)
{
    if (!job) return;
    Waiter *w = job->waiters;
    while (w) {
        Waiter *next = w->next;
        free(w);
        w = next;
    }
    free(job->cache_id);
    free(job->title);
    free(job->title_key);
    free(job->provider_title);
    free(job->kept_url);
    free(job->picked_imdb);
    free(job);
}

static void job_finish(FindJob *job, const char *found_url, int failed)
{
    ArtworkFallback *fb = job->fb;
    job->active_work = 0;
    job_unlink(fb, job);

    if (fb->destroyed) {
        job_free(job);
        fb_release(fb);
        return;
    }

    const char *url = (found_url && found_url[0]) ? found_url
                    : (job->kept_url ? job->kept_url : "");
    int64_t ttl = (failed && !(found_url && found_url[0])) ? AF_RETRY_MS : AF_LIST_MS;
    lru_put(fb, job->cache_id, clock_now_ms() + ttl, url);

    char *final_url = strdup(url);
    Waiter *waiters = job->waiters;
    job->waiters = NULL;
    job_free(job);

    /* Hold a ref across callbacks in case a callback calls artwork_fallback_free(). */
    fb->refs++;
    Waiter *w = waiters;
    while (w) {
        Waiter *next = w->next;
        if (!w->cancelled && !fb->destroyed && w->cb) {
            w->cb(final_url ? final_url : "", w->ctx);
        }
        free(w);
        w = next;
    }
    free(final_url);
    fb_release(fb); /* balances local hold */
    fb_release(fb); /* balances job's ref */
}

/* ------------------------------------------------------------------ Cinemeta step */

static void finish_with_metahub(FindJob *job, const char *imdb)
{
    StrBuf url;
    sb_init(&url);
    sb_printf(&url, "%s/background/large/%s/img", job->fb->metahub, imdb);
    job_finish(job, url.data ? url.data : "", 0);
    sb_free(&url);
}

static void on_cinemeta_done(Loop *loop, HttpJsonResp *resp, void *ctx)
{
    (void)loop;
    FindJob *job = ctx;
    ArtworkFallback *fb = job->fb;
    job->active_work = 0;

    if (fb->destroyed) {
        job_unlink(fb, job);
        job_free(job);
        fb_release(fb);
        return;
    }

    if (resp->err != HTTP_OK) {
        job->failed = 1;
        log_msg("artwork-fallback: Cinemeta %s", resp->error[0] ? resp->error : "request failed");
        job_finish(job, "", job->failed);
        return;
    }

    const cJSON *metas = resp->json ? cJSON_GetObjectItemCaseSensitive(resp->json, "metas") : NULL;
    if (resp->status != 200 || !resp->json || !cJSON_IsArray(metas)) {
        job->failed = 1;
        log_msg("artwork-fallback: Cinemeta Cinemeta search failed (%d)", resp->status);
        job_finish(job, "", job->failed);
        return;
    }

    int n = cJSON_GetArraySize(metas);
    const cJSON **exact = n > 0 ? calloc((size_t)n, sizeof *exact) : NULL;
    size_t nexact = 0;

    for (int i = 0; i < n; i++) {
        const cJSON *m = cJSON_GetArrayItem(metas, i);
        if (!cJSON_IsObject(m)) continue;
        char num[32], rel_num[32];
        const char *name = json_str(cJSON_GetObjectItemCaseSensitive(m, "name"), num);
        const char *id = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(m, "id"));
        const char *rel = json_str(cJSON_GetObjectItemCaseSensitive(m, "releaseInfo"), rel_num);
        if (!name || !is_imdb_id(id)) continue;
        char *nk = title_letters(name);
        int eq = nk && strcmp(nk, job->title_key) == 0;
        free(nk);
        if (!eq) continue;
        if (job->strict_year && year_of_str(rel) != job->strict_year) continue;
        if (exact) exact[nexact++] = m;
    }

    if (job->year && nexact > 1 && exact) {
        const cJSON **same = calloc(nexact, sizeof *same);
        size_t nsame = 0;
        if (same) {
            for (size_t i = 0; i < nexact; i++) {
                char num[32];
                const char *rel = json_str(cJSON_GetObjectItemCaseSensitive(exact[i], "releaseInfo"), num);
                if (year_of_str(rel) == job->year) same[nsame++] = exact[i];
            }
            if (nsame > 0) {
                memcpy(exact, same, nsame * sizeof *exact);
                nexact = nsame;
            }
            free(same);
        }
    }

    const char *imdb_id = NULL;
    for (size_t i = 0; i < nexact; i++) {
        char num[32];
        const char *rel = json_str(cJSON_GetObjectItemCaseSensitive(exact[i], "releaseInfo"), num);
        if (year_of_str(rel) > 0) {
            imdb_id = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(exact[i], "id"));
            break;
        }
    }
    free(exact);

    if (imdb_id) finish_with_metahub(job, imdb_id);
    else job_finish(job, "", job->failed);
}

static void start_cinemeta(FindJob *job)
{
    ArtworkFallback *fb = job->fb;
    if ((job->saw_series && !job->strict_year) || !fb->cinemeta[0]) {
        job_finish(job, "", job->failed);
        return;
    }

    char *q = url_encode(job->title);
    if (!q) {
        job->failed = 1;
        job_finish(job, "", job->failed);
        return;
    }
    StrBuf url;
    sb_init(&url);
    sb_printf(&url, "%s/catalog/movie/top/search=%s.json", fb->cinemeta, q);
    free(q);

    WorkId wid = http_request_json_async(fb->work, fb->loop, "GET", url.data,
                                         NULL, 0, NULL, 0, AF_TIMEOUT_MS,
                                         on_cinemeta_done, job);
    sb_free(&url);
    if (wid == 0) {
        job->failed = 1;
        job_finish(job, "", job->failed);
        return;
    }
    job->active_work = wid;
}

/* ------------------------------------------------------------------ TVmaze steps */

/* The series' pictures can't be had: its films are looked for as if no series had been found. */
static void images_failed(FindJob *job, const char *why)
{
    job->failed = 1;
    job->saw_series = 0;
    log_msg("artwork-fallback: TVmaze %s", why && why[0] ? why : "request failed");
    start_cinemeta(job);
}

static void on_tvmaze_images(Loop *loop, HttpJsonResp *resp, void *ctx)
{
    (void)loop;
    FindJob *job = ctx;
    ArtworkFallback *fb = job->fb;
    job->active_work = 0;

    if (fb->destroyed) {
        job_unlink(fb, job);
        job_free(job);
        fb_release(fb);
        return;
    }

    if (resp->err != HTTP_OK) {
        images_failed(job, resp->error);
        return;
    }

    if (resp->status == 200) {
        char *bg = best_tvmaze_background(resp->json);
        if (bg && bg[0]) {
            job_finish(job, bg, 0);
            free(bg);
            return;
        }
        free(bg);
    }

    if (job->picked_imdb) finish_with_metahub(job, job->picked_imdb);
    else start_cinemeta(job);
}

static void on_tvmaze_search(Loop *loop, HttpJsonResp *resp, void *ctx)
{
    (void)loop;
    FindJob *job = ctx;
    ArtworkFallback *fb = job->fb;
    job->active_work = 0;

    if (fb->destroyed) {
        job_unlink(fb, job);
        job_free(job);
        fb_release(fb);
        return;
    }

    if (resp->err != HTTP_OK) {
        job->failed = 1;
        log_msg("artwork-fallback: TVmaze %s", resp->error[0] ? resp->error : "request failed");
        start_cinemeta(job);
        return;
    }

    if (resp->status != 200 || !cJSON_IsArray(resp->json)) {
        job->failed = 1;
        log_msg("artwork-fallback: TVmaze TVmaze search failed (%d)", resp->status);
        start_cinemeta(job);
        return;
    }

    int n = cJSON_GetArraySize(resp->json);
    ShowCand *matches = n > 0 ? calloc((size_t)n, sizeof *matches) : NULL;
    size_t nmatches = 0;

    for (int i = 0; i < n; i++) {
        const cJSON *x = cJSON_GetArrayItem(resp->json, i);
        const cJSON *s = cJSON_IsObject(x) ? cJSON_GetObjectItemCaseSensitive(x, "show") : NULL;
        if (!cJSON_IsObject(s)) continue;
        char num[32];
        const char *name = json_str(cJSON_GetObjectItemCaseSensitive(s, "name"), num);
        if (!name) continue;
        char *nk = title_letters(name);
        int eq = nk && strcmp(nk, job->title_key) == 0;
        free(nk);
        if (!eq) continue;
        const char *prem = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(s, "premiered"));
        if (job->strict_year && year_of_str(prem) != job->strict_year) continue;
        if (matches) {
            matches[nmatches].show = s;
            matches[nmatches].weight = js_number_or_0(cJSON_GetObjectItemCaseSensitive(s, "weight"));
            nmatches++;
        }
    }

    if (job->year && nmatches > 1 && matches) {
        ShowCand *same = calloc(nmatches, sizeof *same);
        size_t nsame = 0;
        if (same) {
            for (size_t i = 0; i < nmatches; i++) {
                const char *prem = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(matches[i].show, "premiered"));
                if (year_of_str(prem) == job->year) same[nsame++] = matches[i];
            }
            if (nsame > 0) {
                memcpy(matches, same, nsame * sizeof *matches);
                nmatches = nsame;
            }
            free(same);
        }
    }

    if (nmatches == 0) {
        free(matches);
        job->saw_series = 0;
        start_cinemeta(job);
        return;
    }

    int saw_exact = 0;
    for (size_t i = 0; i < nmatches; i++) {
        if (matches[i].weight >= 30.0) saw_exact = 1;
    }
    job->saw_series = saw_exact;

    stable_sort(matches, nmatches, sizeof *matches, cmp_show_weight_desc);

    const cJSON *picked = NULL;
    if (job->provider_title && job->provider_title[0]) {
        ShowCand *on_ch = calloc(nmatches, sizeof *on_ch);
        size_t nch = 0;
        if (on_ch) {
            for (size_t i = 0; i < nmatches; i++) {
                if (channel_matches(matches[i].show, job->provider_title)) {
                    on_ch[nch++] = matches[i];
                }
            }
            if (nch == 1 || (nch > 1 && on_ch[0].weight >= on_ch[1].weight + 15.0)) {
                picked = on_ch[0].show;
            }
            free(on_ch);
        }
    }
    if (!picked) {
        if (nmatches == 1 && matches[0].weight >= 50.0) {
            picked = matches[0].show;
        } else if (nmatches > 1 && matches[0].weight >= 80.0 &&
                   matches[0].weight >= matches[1].weight + 20.0) {
            picked = matches[0].show;
        }
    }

    if (!picked) {
        free(matches);
        start_cinemeta(job);
        return;
    }

    char num[32];
    const cJSON *id = cJSON_GetObjectItemCaseSensitive(picked, "id");
    const char *show_id = json_str(id, num);
    StrBuf url;
    sb_init(&url);
    sb_printf(&url, "%s/shows/%s/images", fb->tvmaze, show_id ? show_id : cJSON_IsNull(id) ? "null" : "undefined");
    const cJSON *ext = cJSON_GetObjectItemCaseSensitive(picked, "externals");
    const char *imdb = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(ext, "imdb"));
    if (imdb && is_imdb_id(imdb)) job->picked_imdb = strdup(imdb);
    free(matches);

    WorkId wid = url.data ? http_request_json_async(fb->work, fb->loop, "GET", url.data,
                                                    NULL, 0, NULL, 0, AF_TIMEOUT_MS,
                                                    on_tvmaze_images, job) : 0;
    sb_free(&url);
    if (wid == 0) {
        images_failed(job, NULL);
        return;
    }
    job->active_work = wid;
}

/* ------------------------------------------------------------------ public API */

ArtworkFallback *artwork_fallback_new(Loop *loop, WorkPool *work)
{
    if (!loop || !work) return NULL;
    ArtworkFallback *fb = calloc(1, sizeof *fb);
    if (!fb) return NULL;
    fb->loop = loop;
    fb->work = work;
    fb->refs = 1;
    fb->next_req_id = 1;

    fb->tvmaze = strdup(env_str_raw("HOMEPLUS_TVMAZE", "https://api.tvmaze.com"));
    fb->cinemeta = strdup(env_str_raw("HOMEPLUS_CINEMETA", "https://v3-cinemeta.strem.io"));
    fb->metahub = strdup(env_str("HOMEPLUS_METAHUB", "https://images.metahub.space"));
    if (!fb->tvmaze || !fb->cinemeta || !fb->metahub) {
        fb_release(fb);
        return NULL;
    }

    int cmax = env_int("HOMEPLUS_ARTWORK_CACHE_MAX", 512);
    if (cmax == 0) cmax = 512;
    if (cmax < 1) cmax = 1;
    fb->cache_max = (size_t)cmax;
    return fb;
}

void artwork_fallback_free(ArtworkFallback *fb)
{
    if (!fb || fb->destroyed) return;
    fb->destroyed = 1;
    for (FindJob *j = fb->jobs; j; j = j->next) {
        if (j->active_work) {
            work_cancel(fb->work, j->active_work);
            j->active_work = 0;
        }
    }
    fb_release(fb);
}

ArtworkFallbackReqId artwork_fallback_find(ArtworkFallback *fb, const char *input,
                                           const char *provider_title, int hint_year,
                                           ArtworkFallbackCb cb, void *ctx)
{
    if (!fb || fb->destroyed || !cb) return 0;

    int strict_year = 0;
    char *title = title_clean(input, &strict_year);
    if (!title) {
        cb("", ctx);
        return 0;
    }
    char *title_key = title_letters(title);
    if (!title_key || strlen(title_key) < 2 || (!fb->tvmaze[0] && !fb->cinemeta[0])) {
        free(title);
        free(title_key);
        cb("", ctx);
        return 0;
    }

    int year = strict_year ? 0 : ((hint_year >= 1900 && hint_year <= 2100) ? hint_year : 0);
    char *prov_norm = title_letters(provider_title ? provider_title : "");
    StrBuf cid;
    sb_init(&cid);
    sb_printf(&cid, "%s:%s:%d:%d", prov_norm ? prov_norm : "", title_key, strict_year, year);
    free(prov_norm);

    CacheEntry *kept = lru_find(fb, cid.data);
    if (kept && clock_now_ms() < kept->until) {
        lru_unlink(fb, kept);
        lru_push_front(fb, kept);
        char *hit = strdup(kept->url);
        free(title);
        free(title_key);
        sb_free(&cid);
        cb(hit ? hit : "", ctx);
        free(hit);
        return 0;
    }

    ArtworkFallbackReqId req_id = fb->next_req_id++;
    if (req_id == 0) req_id = fb->next_req_id++;

    Waiter *w = calloc(1, sizeof *w);
    if (!w) {
        free(title);
        free(title_key);
        sb_free(&cid);
        cb("", ctx);
        return 0;
    }
    w->id = req_id;
    w->cb = cb;
    w->ctx = ctx;

    /* Join existing in-flight lookup for the same cache key. */
    for (FindJob *j = fb->jobs; j; j = j->next) {
        if (strcmp(j->cache_id, cid.data) == 0) {
            Waiter **pp = &j->waiters;
            while (*pp) pp = &(*pp)->next;
            *pp = w;
            free(title);
            free(title_key);
            sb_free(&cid);
            return req_id;
        }
    }

    FindJob *job = calloc(1, sizeof *job);
    if (!job) {
        free(w);
        free(title);
        free(title_key);
        sb_free(&cid);
        cb("", ctx);
        return 0;
    }
    job->fb = fb;
    job->cache_id = sb_take(&cid);
    job->title = title;
    job->title_key = title_key;
    job->provider_title = strdup(provider_title ? provider_title : "");
    job->kept_url = strdup(kept ? kept->url : "");
    job->year = year;
    job->strict_year = strict_year;
    job->waiters = w;

    job->next = fb->jobs;
    fb->jobs = job;
    fb->refs++;

    if (fb->tvmaze[0]) {
        char *q = url_encode(job->title);
        if (!q) {
            job->failed = 1;
            start_cinemeta(job);
            return req_id;
        }
        StrBuf url;
        sb_init(&url);
        sb_printf(&url, "%s/search/shows?q=%s", fb->tvmaze, q);
        free(q);
        WorkId wid = http_request_json_async(fb->work, fb->loop, "GET", url.data,
                                             NULL, 0, NULL, 0, AF_TIMEOUT_MS,
                                             on_tvmaze_search, job);
        sb_free(&url);
        if (wid == 0) {
            job->failed = 1;
            start_cinemeta(job);
            return req_id;
        }
        job->active_work = wid;
    } else {
        start_cinemeta(job);
    }

    return req_id;
}

void artwork_fallback_cancel(ArtworkFallback *fb, ArtworkFallbackReqId req_id)
{
    if (!fb || req_id == 0) return;
    for (FindJob *j = fb->jobs; j; j = j->next) {
        for (Waiter *w = j->waiters; w; w = w->next) {
            if (w->id == req_id) {
                w->cancelled = 1;
                w->cb = NULL;
                w->ctx = NULL;
                return;
            }
        }
    }
}

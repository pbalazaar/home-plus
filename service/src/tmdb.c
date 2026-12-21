/* TMDB: what's popular on a streaming service, for the Top Shelf of streaming
 * apps (Netflix, Prime Video, Disney+...), like the Apple TV app's "What to Watch",
 * and what's trending overall, for apps that have no picture of their own. */
#include "tmdb.h"

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "http_client.h"
#include "util.h"

#define TMDB_LIST_MS        (12LL * 3600LL * 1000LL)
#define TMDB_PROVIDERS_MS   (24LL * 3600LL * 1000LL)
#define TMDB_GENRE_RETRY_MS (5LL * 60LL * 1000LL)
#define TMDB_MIN_ITEMS      3
#define TMDB_GENRES_MAX     16

/* ------------------------------------------------------------------ generic helpers */

/* The length of the space that starts at s, or 0: the spaces of JavaScript's \s and trim(), which
 * TMDB's texts have more of than ASCII's (a no-break one in French, an ideographic one in Chinese). */
static size_t space_at(const char *s)
{
    const unsigned char *p = (const unsigned char *)s;
    if (p[0] == ' ' || (p[0] >= '\t' && p[0] <= '\r')) return 1;
    if (p[0] == 0xC2 && p[1] == 0xA0) return 2; /* U+00A0 */
    if (p[0] == 0xE1 && p[1] == 0x9A && p[2] == 0x80) return 3; /* U+1680 */
    if (p[0] == 0xE2 && p[1] == 0x80 &&
        ((p[2] >= 0x80 && p[2] <= 0x8A) || p[2] == 0xA8 || p[2] == 0xA9 || p[2] == 0xAF)) return 3; /* U+2000.. */
    if (p[0] == 0xE2 && p[1] == 0x81 && p[2] == 0x9F) return 3; /* U+205F */
    if (p[0] == 0xE3 && p[1] == 0x80 && p[2] == 0x80) return 3; /* U+3000 */
    if (p[0] == 0xEF && p[1] == 0xBB && p[2] == 0xBF) return 3; /* U+FEFF */
    return 0;
}

/* Where s[0..end) ends without its trailing spaces. */
static size_t before_spaces(const char *s, size_t end)
{
    for (;;) {
        size_t n = 1;
        while (n <= 3 && n <= end && space_at(s + end - n) != n) n++;
        if (n > 3 || n > end) return end;
        end -= n;
    }
}

static void trim_inplace(char *s)
{
    if (!s) return;
    size_t len = strlen(s);
    size_t start = 0, n;
    while (start < len && (n = space_at(s + start)) > 0) start += n;
    len = before_spaces(s, len);
    if (len < start) len = start;
    if (start > 0) memmove(s, s + start, len - start);
    s[len - start] = '\0';
}

static char *norm_str(const char *s)
{
    StrBuf sb;
    sb_init(&sb);
    if (!s) return sb_take(&sb);
    for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
        unsigned char c = *p;
        if (c == '+') sb_puts(&sb, "plus");
        else if (c >= 'A' && c <= 'Z') sb_putc(&sb, (char)(c + ('a' - 'A')));
        else if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9')) sb_putc(&sb, (char)c);
        else if (c == 0xC4 && p[1] == 0xB0) sb_putc(&sb, 'i'), p++; /* a Turkish capital I with a dot, */
        else if (c == 0xE2 && p[1] == 0x84 && p[2] == 0xAA) sb_putc(&sb, 'k'), p += 2; /* and the kelvin sign: */
        /* the only letters outside ASCII that have a lower case inside it */
    }
    return sb_take(&sb);
}

static int ends_with(const char *s, const char *suf)
{
    size_t sl = strlen(s), sufl = strlen(suf);
    return sufl <= sl && memcmp(s + sl - sufl, suf, sufl) == 0;
}

static char *collapse_ws_trim(const char *s)
{
    StrBuf sb;
    sb_init(&sb);
    if (!s) return sb_take(&sb);
    int in_ws = 0;
    for (const char *p = s; *p;) {
        size_t n = space_at(p);
        if (n) {
            if (sb.len > 0) in_ws = 1;
            p += n;
        } else {
            if (in_ws) {
                sb_putc(&sb, ' ');
                in_ws = 0;
            }
            sb_putc(&sb, *p++);
        }
    }
    return sb_take(&sb);
}

static int utf8_ieq_n(const char *a, const char *b, size_t n)
{
    for (size_t i = 0; i < n; ) {
        unsigned char ca = (unsigned char)a[i];
        unsigned char cb = (unsigned char)b[i];
        if (ca < 0x80 && cb < 0x80) {
            if (tolower(ca) != tolower(cb)) return 0;
            i++;
        } else if (ca == 0xC3 && cb == 0xC3 && i + 1 < n) {
            unsigned char la = (unsigned char)a[i + 1];
            unsigned char lb = (unsigned char)b[i + 1];
            if (la >= 0x80 && la <= 0x9E && la != 0x97) la = (unsigned char)(la + 0x20);
            if (lb >= 0x80 && lb <= 0x9E && lb != 0x97) lb = (unsigned char)(lb + 0x20);
            if (la != lb) return 0;
            i += 2;
        } else {
            if (ca != cb) return 0;
            i++;
        }
    }
    return 1;
}

static ssize_t match_season_word_before(const char *s, size_t end)
{
    static const char *const WORDS[] = {
        "Season", "Stagione", "Staffel", "Saison", "Temporada",
        "Seizoen", "Sezon", "S\xC3\xA4song", "\xC3\x89vad"
    };
    for (size_t i = 0; i < sizeof WORDS / sizeof WORDS[0]; i++) {
        size_t wl = strlen(WORDS[i]);
        if (end >= wl && utf8_ieq_n(s + end - wl, WORDS[i], wl)) {
            return (ssize_t)(end - wl);
        }
    }
    return -1;
}

static void strip_paren_season(char *s)
{
    size_t len = strlen(s);
    if (len < 4 || s[len - 1] != ')') return;
    size_t i = len - 1;
    size_t d_end = i;
    while (i > 0 && isdigit((unsigned char)s[i - 1])) i--;
    if (i == d_end) return;
    size_t ws_end = i;
    i = before_spaces(s, i);
    if (i == ws_end) return;
    ssize_t ws = match_season_word_before(s, i);
    if (ws <= 0 || s[ws - 1] != '(') return;
    s[before_spaces(s, (size_t)(ws - 1))] = '\0';
}

static void strip_sep_season(char *s)
{
    size_t len = strlen(s);
    size_t i = len;
    while (i > 0 && isdigit((unsigned char)s[i - 1])) i--;
    if (i == len) return;
    size_t ws_end = i;
    i = before_spaces(s, i);
    if (i == ws_end) return;
    ssize_t ws = match_season_word_before(s, i);
    if (ws < 0) return;
    size_t j = before_spaces(s, (size_t)ws);
    if (j == 0) return;
    char sep = s[j - 1];
    if (sep != '-' && sep != ':' && sep != '|') return;
    s[before_spaces(s, j - 1)] = '\0';
}

static void strip_sep_edition(char *s)
{
    size_t len = strlen(s);
    ssize_t word_start = -1;

    static const char *const FIXED[] = { "Limited Series", "Miniseries", "Miniserie" };
    for (size_t k = 0; k < sizeof FIXED / sizeof FIXED[0]; k++) {
        size_t wl = strlen(FIXED[k]);
        if (len >= wl && utf8_ieq_n(s + len - wl, FIXED[k], wl)) {
            word_start = (ssize_t)(len - wl);
            break;
        }
    }
    if (word_start < 0) {
        size_t i = len;
        while (i > 0 && isdigit((unsigned char)s[i - 1])) i--;
        if (i < len) {
            size_t ws_end = i;
            i = before_spaces(s, i);
            if (i < ws_end) {
                static const char *const PARTS[] = { "Partie", "Parte", "Part", "Teil" };
                for (size_t k = 0; k < sizeof PARTS / sizeof PARTS[0]; k++) {
                    size_t wl = strlen(PARTS[k]);
                    if (i >= wl && utf8_ieq_n(s + i - wl, PARTS[k], wl)) {
                        word_start = (ssize_t)(i - wl);
                        break;
                    }
                }
            }
        }
    }
    if (word_start < 0) return;
    size_t j = before_spaces(s, (size_t)word_start);
    if (j == 0) return;
    char sep = s[j - 1];
    if (sep != '-' && sep != ':' && sep != '|') return;
    s[before_spaces(s, j - 1)] = '\0';
}

static char *clean_title(const char *input, int *out_dated_year)
{
    *out_dated_year = 0;
    char *title = strdup(input ? input : "");
    if (!title) return NULL;
    trim_inplace(title);

    size_t len = strlen(title);
    if (len >= 7 && title[len - 1] == ')' && title[len - 6] == '(') {
        const char *y = title + len - 5;
        if (((y[0] == '1' && y[1] == '9') || (y[0] == '2' && y[1] == '0')) &&
            isdigit((unsigned char)y[2]) && isdigit((unsigned char)y[3])) {
            size_t ws_end = len - 6;
            size_t p = before_spaces(title, ws_end);
            if (p < ws_end) {
                *out_dated_year = (y[0] - '0') * 1000 + (y[1] - '0') * 100 +
                                  (y[2] - '0') * 10 + (y[3] - '0');
                title[p] = '\0';
                trim_inplace(title);
            }
        }
    }

    strip_paren_season(title);
    strip_sep_season(title);
    strip_sep_edition(title);
    trim_inplace(title);
    return title;
}

static int is_imdb_id(const char *s)
{
    if (!s || s[0] != 't' || s[1] != 't' || !isdigit((unsigned char)s[2])) return 0;
    for (const char *p = s + 3; *p; p++) {
        if (!isdigit((unsigned char)*p)) return 0;
    }
    return 1;
}

static double json_to_num(const cJSON *item)
{
    if (!item) return 0.0;
    if (cJSON_IsNumber(item)) {
        double v = item->valuedouble;
        return isnan(v) ? 0.0 : v;
    }
    if (cJSON_IsString(item) && item->valuestring) {
        char *end = NULL;
        double v = strtod(item->valuestring, &end);
        if (end && end != item->valuestring && !isnan(v)) return v;
    }
    return 0.0;
}

static int year_of_media(const cJSON *m)
{
    if (!cJSON_IsObject(m)) return 0;
    const char *d = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(m, "first_air_date"));
    if (!d || !d[0]) d = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(m, "release_date"));
    if (!d || !d[0]) return 0;
    char buf[5];
    size_t n = 0;
    while (n < 4 && d[n]) { buf[n] = d[n]; n++; }
    buf[n] = '\0';
    char *end = NULL;
    long v = strtol(buf, &end, 10);
    return (end && end != buf && v > 0) ? (int)v : 0;
}

static double rating_of_media(const cJSON *m)
{
    double v = json_to_num(cJSON_GetObjectItemCaseSensitive(m, "vote_average"));
    if (v > 0.0 && v <= 10.0) return floor(v * 10.0 + 0.5) / 10.0;
    return 0.0;
}

static int is_bearer_key(const char *k)
{
    if (!k) return 0;
    int dots = 0;
    for (const char *p = k; *p; p++) {
        if (*p == '.') dots++;
    }
    return dots == 2;
}

static void format_since_date(int years, char out[16])
{
    int64_t ms = clock_now_ms() - (int64_t)years * 365LL * 86400000LL;
    time_t sec = (time_t)(ms / 1000LL);
    struct tm tm;
    gmtime_r(&sec, &tm);
    snprintf(out, 16, "%04d-%02d-%02d", tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday);
}

static cJSON *empty_featured_json(void)
{
    cJSON *o = cJSON_CreateObject();
    cJSON_AddStringToObject(o, "kind", "");
    cJSON_AddStringToObject(o, "provider", "");
    cJSON_AddItemToObject(o, "items", cJSON_CreateArray());
    return o;
}

/* ------------------------------------------------------------------ LRU & Genre tables */

typedef struct {
    int id;
    char *name;
} GenrePair;

typedef struct {
    GenrePair *items;
    size_t count;
} GenreMap;

typedef struct GenreEntry {
    char *lang;
    int64_t until;
    GenreMap tv;
    GenreMap movie;
    struct GenreEntry *prev, *next;
} GenreEntry;

static void genre_map_free(GenreMap *gm)
{
    if (!gm) return;
    for (size_t i = 0; i < gm->count; i++) free(gm->items[i].name);
    free(gm->items);
    gm->items = NULL;
    gm->count = 0;
}

static GenreMap genre_map_clone(const GenreMap *src)
{
    GenreMap out = { NULL, 0 };
    if (!src || src->count == 0) return out;
    out.items = calloc(src->count, sizeof *out.items);
    if (!out.items) return out;
    for (size_t i = 0; i < src->count; i++) {
        out.items[i].id = src->items[i].id;
        out.items[i].name = strdup(src->items[i].name ? src->items[i].name : "");
    }
    out.count = src->count;
    return out;
}

static GenreMap genre_map_parse(const cJSON *json)
{
    GenreMap out = { NULL, 0 };
    const cJSON *arr = json ? cJSON_GetObjectItemCaseSensitive(json, "genres") : NULL;
    if (!cJSON_IsArray(arr)) return out;
    int n = cJSON_GetArraySize(arr);
    if (n <= 0) return out;
    out.items = calloc((size_t)n, sizeof *out.items);
    if (!out.items) return out;
    for (int i = 0; i < n; i++) {
        const cJSON *g = cJSON_GetArrayItem(arr, i);
        if (!cJSON_IsObject(g)) continue;
        const cJSON *id_it = cJSON_GetObjectItemCaseSensitive(g, "id");
        const char *name = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(g, "name"));
        if (!cJSON_IsNumber(id_it) || !name) continue;
        out.items[out.count].id = (int)id_it->valuedouble;
        out.items[out.count].name = strdup(name);
        out.count++;
    }
    return out;
}

static const char *genre_map_lookup(const GenreMap *gm, int id)
{
    if (!gm) return NULL;
    for (size_t i = 0; i < gm->count; i++) {
        if (gm->items[i].id == id && gm->items[i].name && gm->items[i].name[0]) {
            return gm->items[i].name;
        }
    }
    return NULL;
}

static const char *first_genre_name(const cJSON *m, const GenreMap *gm)
{
    const cJSON *ids = cJSON_GetObjectItemCaseSensitive(m, "genre_ids");
    if (!cJSON_IsArray(ids) || !gm) return "";
    int n = cJSON_GetArraySize(ids);
    for (int i = 0; i < n; i++) {
        const cJSON *it = cJSON_GetArrayItem(ids, i);
        if (!cJSON_IsNumber(it)) continue;
        const char *name = genre_map_lookup(gm, (int)it->valuedouble);
        if (name && name[0]) return name;
    }
    return "";
}

typedef struct JsonCacheEntry {
    char *key;
    int64_t at;
    cJSON *value; /* may be NULL (cached negative) */
    struct JsonCacheEntry *prev, *next;
} JsonCacheEntry;

typedef struct {
    JsonCacheEntry *head; /* MRU */
    JsonCacheEntry *tail; /* LRU */
    size_t size;
    size_t max;
} JsonLru;

static void json_lru_clear(JsonLru *lru)
{
    JsonCacheEntry *e = lru->head;
    while (e) {
        JsonCacheEntry *next = e->next;
        free(e->key);
        if (e->value) cJSON_Delete(e->value);
        free(e);
        e = next;
    }
    lru->head = lru->tail = NULL;
    lru->size = 0;
}

static JsonCacheEntry *json_lru_find(JsonLru *lru, const char *key)
{
    for (JsonCacheEntry *e = lru->head; e; e = e->next) {
        if (strcmp(e->key, key) == 0) return e;
    }
    return NULL;
}

static void json_lru_unlink(JsonLru *lru, JsonCacheEntry *e)
{
    if (e->prev) e->prev->next = e->next;
    else lru->head = e->next;
    if (e->next) e->next->prev = e->prev;
    else lru->tail = e->prev;
    e->prev = e->next = NULL;
    lru->size--;
}

static void json_lru_push(JsonLru *lru, JsonCacheEntry *e)
{
    e->prev = NULL;
    e->next = lru->head;
    if (lru->head) lru->head->prev = e;
    else lru->tail = e;
    lru->head = e;
    lru->size++;
}

static JsonCacheEntry *json_lru_get(JsonLru *lru, const char *key)
{
    JsonCacheEntry *e = json_lru_find(lru, key);
    if (!e) return NULL;
    json_lru_unlink(lru, e);
    json_lru_push(lru, e);
    return e;
}

/* Takes ownership of value (may be NULL). */
static void json_lru_set(JsonLru *lru, const char *key, int64_t at, cJSON *value)
{
    JsonCacheEntry *e = json_lru_find(lru, key);
    if (e) {
        json_lru_unlink(lru, e);
        if (e->value) cJSON_Delete(e->value);
        e->value = value;
        e->at = at;
    } else {
        e = calloc(1, sizeof *e);
        if (!e) {
            if (value) cJSON_Delete(value);
            return;
        }
        e->key = strdup(key);
        if (!e->key) {
            if (value) cJSON_Delete(value);
            free(e);
            return;
        }
        e->at = at;
        e->value = value;
    }
    json_lru_push(lru, e);
    while (lru->size > lru->max && lru->tail) {
        JsonCacheEntry *old = lru->tail;
        json_lru_unlink(lru, old);
        free(old->key);
        if (old->value) cJSON_Delete(old->value);
        free(old);
    }
}

/* ------------------------------------------------------------------ providers */

typedef struct {
    int id;
    char *name;
    char *key;
    double priority;
} Provider;

typedef struct {
    int id;
    char *name;
} ProviderRef;

static void providers_clear(Provider **list, size_t *count)
{
    if (*list) {
        for (size_t i = 0; i < *count; i++) {
            free((*list)[i].name);
            free((*list)[i].key);
        }
        free(*list);
    }
    *list = NULL;
    *count = 0;
}

/* ------------------------------------------------------------------ Tmdb struct & tracking */

typedef struct ActiveWork {
    WorkId wid;
    struct ActiveWork *next;
} ActiveWork;

typedef struct CallerReq {
    TmdbReqId id;
    int cancelled;
    struct CallerReq *next;
} CallerReq;

typedef struct ProvWaiter {
    void (*cb)(int ok, const char *err, void *ctx);
    void *ctx;
    struct ProvWaiter *next;
} ProvWaiter;

typedef struct ProvBuild {
    Tmdb *t;
    char region[16];
    WorkId work_tv;
    WorkId work_movie;
    int done_count;
    int failed;
    char err_msg[256];
    cJSON *tv_json;
    cJSON *movie_json;
    ProvWaiter *waiters;
} ProvBuild;

typedef struct GenreWaiter {
    void (*cb)(const GenreMap *tv, const GenreMap *movie, void *ctx);
    void *ctx;
    int cancelled;
    struct GenreWaiter *next;
} GenreWaiter;

typedef struct GenreBuild {
    Tmdb *t;
    char *lang;
    GenreMap kept_tv;
    GenreMap kept_movie;
    WorkId work_tv;
    WorkId work_movie;
    int done_count;
    int settled;
    cJSON *tv_json;
    cJSON *movie_json;
    GenreWaiter *waiters;
    struct GenreBuild *next;
} GenreBuild;

typedef struct ListWaiter {
    void (*cb)(cJSON *items, void *ctx);
    void *ctx;
    struct ListWaiter *next;
} ListWaiter;

typedef struct ListBuild ListBuild;

typedef struct JsonWaiter {
    TmdbJsonCb cb;
    void *ctx;
    CallerReq *creq;
    struct JsonWaiter *next;
} JsonWaiter;

typedef struct ImdbBuild ImdbBuild;
typedef struct TitleBuild TitleBuild;

struct Tmdb {
    Loop *loop;
    WorkPool *work;
    cJSON *(*read_config)(void *cb_ctx);
    int (*write_config)(const cJSON *cfg, void *cb_ctx);
    TmdbTvRegionFn tv_region;
    void *cb_ctx;

    char api_base[512];
    char img_base[512];

    int64_t providers_at;
    char providers_region[16];
    Provider *providers;
    size_t providers_count;
    ProvBuild *providers_building;

    JsonLru lists;
    JsonLru details;
    JsonLru title_details;

    GenreEntry *genres_head;
    GenreEntry *genres_tail;
    size_t genres_size;

    GenreBuild *genre_building;
    ListBuild *list_building;
    ImdbBuild *imdb_building;
    TitleBuild *title_building;

    ActiveWork *active_works;
    CallerReq *caller_reqs;
    TmdbReqId next_req_id;

    int refs;
    int destroyed;
};

static cJSON *tmdb_read_cfg(Tmdb *t)
{
    cJSON *cfg = t->read_config ? t->read_config(t->cb_ctx) : config_read();
    return cfg ? cfg : cJSON_CreateObject();
}

static int tmdb_write_cfg(Tmdb *t, const cJSON *cfg)
{
    return t->write_config ? t->write_config(cfg, t->cb_ctx) : config_write(cfg);
}

static char *tmdb_get_key(Tmdb *t)
{
    cJSON *cfg = tmdb_read_cfg(t);
    const char *k = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(cfg, "tmdbKey"));
    char *out = strdup(k ? k : "");
    cJSON_Delete(cfg);
    return out;
}

static void tmdb_track_work(Tmdb *t, WorkId wid)
{
    if (!wid) return;
    ActiveWork *aw = malloc(sizeof *aw);
    if (!aw) return;
    aw->wid = wid;
    aw->next = t->active_works;
    t->active_works = aw;
}

static void tmdb_untrack_work(Tmdb *t, WorkId wid)
{
    if (!wid) return;
    ActiveWork **pp = &t->active_works;
    while (*pp) {
        if ((*pp)->wid == wid) {
            ActiveWork *rm = *pp;
            *pp = rm->next;
            free(rm);
            return;
        }
        pp = &(*pp)->next;
    }
}

static CallerReq *caller_req_new(Tmdb *t)
{
    CallerReq *cr = calloc(1, sizeof *cr);
    if (!cr) return NULL;
    TmdbReqId id = t->next_req_id++;
    if (id == 0) id = t->next_req_id++;
    cr->id = id;
    cr->next = t->caller_reqs;
    t->caller_reqs = cr;
    return cr;
}

static void caller_req_finish(Tmdb *t, CallerReq *cr)
{
    if (!cr) return;
    CallerReq **pp = &t->caller_reqs;
    while (*pp) {
        if (*pp == cr) {
            *pp = cr->next;
            free(cr);
            return;
        }
        pp = &(*pp)->next;
    }
    free(cr);
}

static void genres_lru_clear(Tmdb *t)
{
    GenreEntry *e = t->genres_head;
    while (e) {
        GenreEntry *next = e->next;
        free(e->lang);
        genre_map_free(&e->tv);
        genre_map_free(&e->movie);
        free(e);
        e = next;
    }
    t->genres_head = t->genres_tail = NULL;
    t->genres_size = 0;
}

static void tmdb_release(Tmdb *t)
{
    if (!t) return;
    if (--t->refs > 0) return;

    providers_clear(&t->providers, &t->providers_count);
    json_lru_clear(&t->lists);
    json_lru_clear(&t->details);
    json_lru_clear(&t->title_details);
    genres_lru_clear(t);

    while (t->active_works) {
        ActiveWork *aw = t->active_works;
        t->active_works = aw->next;
        free(aw);
    }
    while (t->caller_reqs) {
        CallerReq *cr = t->caller_reqs;
        t->caller_reqs = cr->next;
        free(cr);
    }
    free(t);
}

/* ------------------------------------------------------------------ TMDB HTTP GET */

typedef struct {
    const char *k;
    const char *v;
} QueryKV;

typedef struct {
    Tmdb *t;
    WorkId wid;
    HttpJsonCb cb;
    void *ctx;
} TmdbHttpCall;

/* A name or value of a query as URLSearchParams writes it (a form's encoding): a space is "+". */
static void append_form(StrBuf *sb, const char *s)
{
    for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
        if (isalnum(*p) || strchr("*-._", *p)) sb_putc(sb, (char)*p);
        else if (*p == ' ') sb_putc(sb, '+');
        else sb_printf(sb, "%%%02X", *p);
    }
}

static void on_tmdb_http_done(Loop *loop, HttpJsonResp *resp, void *ctx)
{
    TmdbHttpCall *hc = ctx;
    Tmdb *t = hc->t;
    tmdb_untrack_work(t, hc->wid);
    HttpJsonCb cb = hc->cb;
    void *user_ctx = hc->ctx;
    free(hc);
    if (cb) cb(loop, resp, user_ctx);
    tmdb_release(t);
}

static WorkId tmdb_http_get(Tmdb *t, const char *path, const QueryKV *params, size_t nparams,
                            const char *override_key, int timeout_ms,
                            HttpJsonCb cb, void *ctx)
{
    char *own_key = override_key ? NULL : tmdb_get_key(t);
    const char *k = override_key ? override_key : (own_key ? own_key : "");
    int bearer = is_bearer_key(k);

    StrBuf url;
    sb_init(&url);
    sb_puts(&url, t->api_base);
    sb_puts(&url, path);

    int first_q = 1;
    for (size_t i = 0; i < nparams; i++) {
        if (!params[i].k || !params[i].v) continue;
        sb_putc(&url, first_q ? '?' : '&');
        append_form(&url, params[i].k);
        sb_putc(&url, '=');
        append_form(&url, params[i].v);
        first_q = 0;
    }
    if (!bearer) {
        sb_printf(&url, "%capi_key=", first_q ? '?' : '&');
        append_form(&url, k);
    }

    HttpClientHeader hdrs[1];
    size_t nhdrs = 0;
    char *auth_val = NULL;
    if (bearer) {
        StrBuf ab;
        sb_init(&ab);
        sb_printf(&ab, "Bearer %s", k);
        auth_val = sb_take(&ab);
        hdrs[0].name = "Authorization";
        hdrs[0].value = auth_val;
        nhdrs = 1;
    }

    TmdbHttpCall *hc = calloc(1, sizeof *hc);
    if (!hc) {
        free(own_key);
        free(auth_val);
        sb_free(&url);
        return 0;
    }
    hc->t = t;
    hc->cb = cb;
    hc->ctx = ctx;
    t->refs++;

    WorkId wid = http_request_json_async(t->work, t->loop, "GET", url.data,
                                         nhdrs ? hdrs : NULL, nhdrs,
                                         NULL, 0, timeout_ms > 0 ? timeout_ms : 10000,
                                         on_tmdb_http_done, hc);
    free(own_key);
    free(auth_val);
    sb_free(&url);
    if (wid == 0) {
        free(hc);
        tmdb_release(t);
        return 0;
    }
    hc->wid = wid;
    tmdb_track_work(t, wid);
    return wid;
}

/* ------------------------------------------------------------------ region() */

typedef struct {
    Tmdb *t;
    void (*cb)(const char *reg, void *ctx);
    void *ctx;
} RegionReq;

static void upper_region(const char *in, char out[16])
{
    const char *src = (in && in[0]) ? in : "US";
    size_t i = 0;
    for (; src[i] && i + 1 < 16; i++) out[i] = (char)toupper((unsigned char)src[i]);
    out[i] = '\0';
}

static void on_tv_region_done(const char *region, void *ctx)
{
    RegionReq *rr = ctx;
    Tmdb *t = rr->t;
    void (*cb)(const char *, void *) = rr->cb;
    void *user_ctx = rr->ctx;
    free(rr);
    if (cb) {
        char reg[16];
        upper_region(region, reg);
        cb(reg, user_ctx);
    }
    tmdb_release(t);
}

static void resolve_region(Tmdb *t, void (*cb)(const char *reg, void *ctx), void *ctx)
{
    cJSON *cfg = tmdb_read_cfg(t);
    const char *over = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(cfg, "tmdbRegion"));
    if (over && over[0]) {
        char reg[16];
        upper_region(over, reg);
        cJSON_Delete(cfg);
        cb(reg, ctx);
        return;
    }
    cJSON_Delete(cfg);

    if (!t->tv_region) {
        cb("US", ctx);
        return;
    }
    RegionReq *rr = calloc(1, sizeof *rr);
    if (!rr) {
        cb("US", ctx);
        return;
    }
    rr->t = t;
    rr->cb = cb;
    rr->ctx = ctx;
    t->refs++;
    t->tv_region(on_tv_region_done, rr, t->cb_ctx);
}

/* ------------------------------------------------------------------ loadProviders() */

static void prov_build_finish(ProvBuild *pb)
{
    Tmdb *t = pb->t;
    if (t->providers_building == pb) t->providers_building = NULL;

    int ok = 0;
    char err_copy[256] = "";

    if (!t->destroyed && !pb->failed && pb->tv_json && pb->movie_json) {
        const cJSON *arrs[2] = {
            cJSON_GetObjectItemCaseSensitive(pb->tv_json, "results"),
            cJSON_GetObjectItemCaseSensitive(pb->movie_json, "results")
        };
        size_t cap = 64, cnt = 0;
        Provider *list = calloc(cap, sizeof *list);
        if (list) {
            for (int a = 0; a < 2; a++) {
                if (!cJSON_IsArray(arrs[a])) continue;
                int n = cJSON_GetArraySize(arrs[a]);
                for (int i = 0; i < n; i++) {
                    const cJSON *p = cJSON_GetArrayItem(arrs[a], i);
                    if (!cJSON_IsObject(p)) continue;
                    const cJSON *pid_it = cJSON_GetObjectItemCaseSensitive(p, "provider_id");
                    if (!cJSON_IsNumber(pid_it)) continue;
                    int pid = (int)pid_it->valuedouble;
                    int dup = 0;
                    for (size_t j = 0; j < cnt; j++) {
                        if (list[j].id == pid) { dup = 1; break; }
                    }
                    if (dup) continue;
                    if (cnt == cap) {
                        cap *= 2;
                        Provider *nl = realloc(list, cap * sizeof *nl);
                        if (!nl) break;
                        list = nl;
                    }
                    const char *pname = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(p, "provider_name"));
                    const cJSON *dp = cJSON_GetObjectItemCaseSensitive(p, "display_priorities");
                    const cJSON *pr = cJSON_IsObject(dp) ? cJSON_GetObjectItemCaseSensitive(dp, pb->region) : NULL;
                    double prio = (pr && !cJSON_IsNull(pr)) ? json_to_num(pr) : 999.0;
                    list[cnt].id = pid;
                    list[cnt].name = strdup(pname ? pname : "");
                    list[cnt].key = norm_str(pname ? pname : "");
                    list[cnt].priority = prio;
                    cnt++;
                }
            }
            providers_clear(&t->providers, &t->providers_count);
            t->providers = list;
            t->providers_count = cnt;
            t->providers_at = clock_now_ms();
            snprintf(t->providers_region, sizeof t->providers_region, "%s", pb->region);
            log_msg("tmdb: %zu streaming services in %s", cnt, pb->region);
            ok = 1;
        }
    } else if (!t->destroyed) {
        snprintf(err_copy, sizeof err_copy, "%s",
                 pb->err_msg[0] ? pb->err_msg : "TMDB didn't list the streaming services (0)");
    }

    if (pb->tv_json) cJSON_Delete(pb->tv_json);
    if (pb->movie_json) cJSON_Delete(pb->movie_json);
    ProvWaiter *waiters = pb->waiters;
    free(pb);

    t->refs++;
    while (waiters) {
        ProvWaiter *next = waiters->next;
        if (waiters->cb) waiters->cb(ok, ok ? NULL : err_copy, waiters->ctx);
        free(waiters);
        waiters = next;
    }
    tmdb_release(t);
    tmdb_release(t); /* balances pb's ref */
}

static void on_prov_tv_done(Loop *loop, HttpJsonResp *resp, void *ctx)
{
    (void)loop;
    ProvBuild *pb = ctx;
    pb->work_tv = 0;
    if (resp->err != HTTP_OK) {
        if (!pb->failed) {
            pb->failed = 1;
            snprintf(pb->err_msg, sizeof pb->err_msg, "%s", resp->error);
        }
    } else if (resp->status != 200 || !resp->json) {
        if (!pb->failed) {
            pb->failed = 1;
            snprintf(pb->err_msg, sizeof pb->err_msg,
                     "TMDB didn't list the streaming services (%d)", resp->status);
        }
    } else {
        pb->tv_json = resp->json;
        resp->json = NULL;
    }
    if (++pb->done_count == 2) prov_build_finish(pb);
}

static void on_prov_movie_done(Loop *loop, HttpJsonResp *resp, void *ctx)
{
    (void)loop;
    ProvBuild *pb = ctx;
    pb->work_movie = 0;
    if (resp->err != HTTP_OK) {
        if (!pb->failed) {
            pb->failed = 1;
            snprintf(pb->err_msg, sizeof pb->err_msg, "%s", resp->error);
        }
    } else if (resp->status != 200 || !resp->json) {
        if (!pb->failed) {
            pb->failed = 1;
            snprintf(pb->err_msg, sizeof pb->err_msg,
                     "TMDB didn't list the streaming services (%d)", resp->status);
        }
    } else {
        pb->movie_json = resp->json;
        resp->json = NULL;
    }
    if (++pb->done_count == 2) prov_build_finish(pb);
}

typedef struct {
    Tmdb *t;
    void (*cb)(int ok, const char *err, void *ctx);
    void *ctx;
} LoadProvCtx;

static void on_load_prov_region(const char *reg, void *ctx)
{
    LoadProvCtx *lc = ctx;
    Tmdb *t = lc->t;
    void (*cb)(int, const char *, void *) = lc->cb;
    void *user_ctx = lc->ctx;
    free(lc);

    if (t->destroyed) {
        if (cb) cb(0, "destroyed", user_ctx);
        tmdb_release(t);
        return;
    }
    if (t->providers_count > 0 && strcmp(t->providers_region, reg) == 0 &&
        clock_now_ms() - t->providers_at < TMDB_PROVIDERS_MS) {
        if (cb) cb(1, NULL, user_ctx);
        tmdb_release(t);
        return;
    }

    ProvWaiter *w = calloc(1, sizeof *w);
    if (!w) {
        if (cb) cb(0, "out of memory", user_ctx);
        tmdb_release(t);
        return;
    }
    w->cb = cb;
    w->ctx = user_ctx;

    if (t->providers_building) {
        ProvWaiter **pp = &t->providers_building->waiters;
        while (*pp) pp = &(*pp)->next;
        *pp = w;
        tmdb_release(t);
        return;
    }

    ProvBuild *pb = calloc(1, sizeof *pb);
    if (!pb) {
        free(w);
        if (cb) cb(0, "out of memory", user_ctx);
        tmdb_release(t);
        return;
    }
    pb->t = t;
    snprintf(pb->region, sizeof pb->region, "%s", reg);
    pb->waiters = w;
    t->providers_building = pb;
    t->refs++;

    QueryKV q[1] = { { "watch_region", pb->region } };
    pb->work_tv = tmdb_http_get(t, "/watch/providers/tv", q, 1, NULL, 10000, on_prov_tv_done, pb);
    pb->work_movie = tmdb_http_get(t, "/watch/providers/movie", q, 1, NULL, 10000, on_prov_movie_done, pb);
    if (!pb->work_tv) {
        pb->failed = 1;
        snprintf(pb->err_msg, sizeof pb->err_msg, "request failed");
        pb->done_count++;
    }
    if (!pb->work_movie) {
        pb->failed = 1;
        snprintf(pb->err_msg, sizeof pb->err_msg, "request failed");
        pb->done_count++;
    }
    if (pb->done_count == 2) prov_build_finish(pb);
    tmdb_release(t);
}

static void load_providers(Tmdb *t, void (*cb)(int ok, const char *err, void *ctx), void *ctx)
{
    LoadProvCtx *lc = calloc(1, sizeof *lc);
    if (!lc) {
        if (cb) cb(0, "out of memory", ctx);
        return;
    }
    lc->t = t;
    lc->cb = cb;
    lc->ctx = ctx;
    t->refs++;
    resolve_region(t, on_load_prov_region, lc);
}

static int cmp_provider_prio(const void *pa, const void *pb)
{
    const Provider *a = *(const Provider *const *)pa;
    const Provider *b = *(const Provider *const *)pb;
    if (a->priority != b->priority) return a->priority < b->priority ? -1 : 1;
    return 0;
}

static size_t find_candidates(Tmdb *t, const char *title, ProviderRef out[3])
{
    char *tk = norm_str(title);
    if (!tk || strlen(tk) < 3 || t->providers_count == 0) {
        free(tk);
        return 0;
    }
    size_t tlen = strlen(tk);
    const Provider **exact = calloc(t->providers_count, sizeof *exact);
    const Provider **within = calloc(t->providers_count, sizeof *within);
    size_t nexact = 0, nwithin = 0;

    if (exact && within) {
        for (size_t i = 0; i < t->providers_count; i++) {
            const Provider *p = &t->providers[i];
            int is_exact = strcmp(p->key, tk) == 0 ||
                           (strncmp(p->key, tk, tlen) == 0 && strcmp(p->key + tlen, "plus") == 0);
            if (is_exact) {
                exact[nexact++] = p;
            } else if (tlen >= 4 && ends_with(p->key, tk)) {
                within[nwithin++] = p;
            }
        }
        if (nexact > 1) stable_sort(exact, nexact, sizeof *exact, cmp_provider_prio);
        if (nwithin > 1) stable_sort(within, nwithin, sizeof *within, cmp_provider_prio);
    }

    size_t cnt = 0;
    for (size_t i = 0; i < nexact && cnt < 3; i++) {
        out[cnt].id = exact[i]->id;
        out[cnt].name = strdup(exact[i]->name);
        cnt++;
    }
    for (size_t i = 0; i < nwithin && cnt < 3; i++) {
        out[cnt].id = within[i]->id;
        out[cnt].name = strdup(within[i]->name);
        cnt++;
    }

    free(exact);
    free(within);
    free(tk);
    return cnt;
}

/* ------------------------------------------------------------------ logoFor() */

typedef struct {
    const char *file_path;
    int rank;
    double vote;
} LogoCand;

static int cmp_logo(const void *pa, const void *pb)
{
    const LogoCand *a = pa, *b = pb;
    if (b->rank != a->rank) return b->rank - a->rank;
    if (b->vote != a->vote) return b->vote > a->vote ? 1 : -1;
    return 0;
}

typedef struct {
    Tmdb *t;
    char own[16];
    char country[16];
    int has_country;
    void (*cb)(const char *url, void *ctx);
    void *ctx;
} LogoReq;

static void on_logo_done(Loop *loop, HttpJsonResp *resp, void *ctx)
{
    (void)loop;
    LogoReq *lr = ctx;
    Tmdb *t = lr->t;
    char url[1024] = "";

    if (!t->destroyed && resp->err == HTTP_OK && resp->json) {
        const cJSON *logos = cJSON_GetObjectItemCaseSensitive(resp->json, "logos");
        if (cJSON_IsArray(logos)) {
            int n = cJSON_GetArraySize(logos);
            if (n > 0) {
                LogoCand *cands = calloc((size_t)n, sizeof *cands);
                size_t cnt = 0;
                if (cands) {
                    for (int i = 0; i < n; i++) {
                        const cJSON *l = cJSON_GetArrayItem(logos, i);
                        if (!cJSON_IsObject(l)) continue;
                        const char *fp = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(l, "file_path"));
                        const char *iso_l = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(l, "iso_639_1"));
                        const char *iso_c = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(l, "iso_3166_1"));
                        int rank = 0;
                        if (iso_l && strcmp(iso_l, lr->own) == 0) {
                            int c_eq = lr->has_country
                                ? (iso_c && strcmp(iso_c, lr->country) == 0)
                                : (!iso_c || !iso_c[0]);
                            rank = c_eq ? 3 : 2;
                        } else if (iso_l && strcmp(iso_l, "en") == 0) {
                            rank = 1;
                        }
                        cands[cnt].file_path = fp ? fp : "";
                        cands[cnt].rank = rank;
                        cands[cnt].vote = json_to_num(cJSON_GetObjectItemCaseSensitive(l, "vote_average"));
                        cnt++;
                    }
                    if (cnt > 0) {
                        stable_sort(cands, cnt, sizeof *cands, cmp_logo);
                        if (cands[0].file_path[0]) {
                            snprintf(url, sizeof url, "%s/w500%s", t->img_base, cands[0].file_path);
                        }
                    }
                    free(cands);
                }
            }
        }
    }

    void (*cb)(const char *, void *) = lr->cb;
    void *user_ctx = lr->ctx;
    free(lr);
    if (cb) cb(url, user_ctx);
    tmdb_release(t);
}

static void fetch_logo(Tmdb *t, const char *kind, long long id, const char *asks,
                       int timeout_ms, void (*cb)(const char *url, void *ctx), void *ctx)
{
    LogoReq *lr = calloc(1, sizeof *lr);
    if (!lr) {
        cb("", ctx);
        return;
    }
    lr->t = t;
    lr->cb = cb;
    lr->ctx = ctx;

    const char *dash = strchr(asks ? asks : "en-US", '-');
    if (dash) {
        size_t olen = (size_t)(dash - asks);
        if (olen >= sizeof lr->own) olen = sizeof lr->own - 1;
        memcpy(lr->own, asks, olen);
        lr->own[olen] = '\0';
        snprintf(lr->country, sizeof lr->country, "%s", dash + 1);
        lr->has_country = 1;
    } else {
        snprintf(lr->own, sizeof lr->own, "%s", (asks && asks[0]) ? asks : "en");
        lr->country[0] = '\0';
        lr->has_country = 0;
    }

    char inc[64];
    if (strcmp(lr->own, "en") == 0) snprintf(inc, sizeof inc, "en,null");
    else snprintf(inc, sizeof inc, "%s,en,null", lr->own);

    char path[128];
    snprintf(path, sizeof path, "/%s/%lld/images", kind, id);
    QueryKV q[1] = { { "include_image_language", inc } };
    t->refs++;
    WorkId wid = tmdb_http_get(t, path, q, 1, NULL, timeout_ms, on_logo_done, lr);
    if (!wid) {
        free(lr);
        tmdb_release(t);
        cb("", ctx);
    }
}

/* ------------------------------------------------------------------ genres() */

static GenreEntry *genres_lru_find(Tmdb *t, const char *lang)
{
    for (GenreEntry *e = t->genres_head; e; e = e->next) {
        if (strcmp(e->lang, lang) == 0) return e;
    }
    return NULL;
}

static void genres_lru_unlink(Tmdb *t, GenreEntry *e)
{
    if (e->prev) e->prev->next = e->next;
    else t->genres_head = e->next;
    if (e->next) e->next->prev = e->prev;
    else t->genres_tail = e->prev;
    e->prev = e->next = NULL;
    t->genres_size--;
}

static void genres_lru_push(Tmdb *t, GenreEntry *e)
{
    e->prev = NULL;
    e->next = t->genres_head;
    if (t->genres_head) t->genres_head->prev = e;
    else t->genres_tail = e;
    t->genres_head = e;
    t->genres_size++;
}

static GenreEntry *genres_lru_put(Tmdb *t, const char *lang, int64_t until,
                                  GenreMap tv, GenreMap movie)
{
    GenreEntry *e = genres_lru_find(t, lang);
    if (e) {
        genres_lru_unlink(t, e);
        genre_map_free(&e->tv);
        genre_map_free(&e->movie);
    } else {
        e = calloc(1, sizeof *e);
        if (!e) {
            genre_map_free(&tv);
            genre_map_free(&movie);
            return NULL;
        }
        e->lang = strdup(lang);
    }
    e->until = until;
    e->tv = tv;
    e->movie = movie;
    genres_lru_push(t, e);
    while (t->genres_size > TMDB_GENRES_MAX && t->genres_tail) {
        GenreEntry *old = t->genres_tail;
        genres_lru_unlink(t, old);
        free(old->lang);
        genre_map_free(&old->tv);
        genre_map_free(&old->movie);
        free(old);
    }
    return e;
}

static void genre_build_unlink(Tmdb *t, GenreBuild *gb)
{
    GenreBuild **pp = &t->genre_building;
    while (*pp) {
        if (*pp == gb) {
            *pp = gb->next;
            gb->next = NULL;
            return;
        }
        pp = &(*pp)->next;
    }
}

static void genre_build_settle(GenreBuild *gb, int failed, const char *err_msg)
{
    if (gb->settled) return;
    gb->settled = 1;
    Tmdb *t = gb->t;
    genre_build_unlink(t, gb);

    GenreMap res_tv = { NULL, 0 }, res_movie = { NULL, 0 };
    if (!t->destroyed) {
        if (failed || !gb->tv_json || !gb->movie_json) {
            log_msg("tmdb: %s", (err_msg && err_msg[0]) ? err_msg : "TMDB genres failed");
            res_tv = genre_map_clone(&gb->kept_tv);
            res_movie = genre_map_clone(&gb->kept_movie);
            genres_lru_put(t, gb->lang, clock_now_ms() + TMDB_GENRE_RETRY_MS,
                           genre_map_clone(&res_tv), genre_map_clone(&res_movie));
        } else {
            res_tv = genre_map_parse(gb->tv_json);
            res_movie = genre_map_parse(gb->movie_json);
            genres_lru_put(t, gb->lang, clock_now_ms() + TMDB_PROVIDERS_MS,
                           genre_map_clone(&res_tv), genre_map_clone(&res_movie));
        }
    }

    GenreWaiter *waiters = gb->waiters;
    gb->waiters = NULL;

    t->refs++;
    while (waiters) {
        GenreWaiter *next = waiters->next;
        if (!waiters->cancelled && waiters->cb) {
            waiters->cb(&res_tv, &res_movie, waiters->ctx);
        }
        free(waiters);
        waiters = next;
    }
    genre_map_free(&res_tv);
    genre_map_free(&res_movie);
    tmdb_release(t);
}

static void genre_build_maybe_free(GenreBuild *gb)
{
    if (gb->done_count < 2) return;
    Tmdb *t = gb->t;
    if (!gb->settled) genre_build_settle(gb, 1, "TMDB genres failed");
    free(gb->lang);
    genre_map_free(&gb->kept_tv);
    genre_map_free(&gb->kept_movie);
    if (gb->tv_json) cJSON_Delete(gb->tv_json);
    if (gb->movie_json) cJSON_Delete(gb->movie_json);
    free(gb);
    tmdb_release(t);
}

static void on_genre_tv_done(Loop *loop, HttpJsonResp *resp, void *ctx)
{
    (void)loop;
    GenreBuild *gb = ctx;
    gb->work_tv = 0;
    gb->done_count++;
    if (gb->t->destroyed) {
        genre_build_maybe_free(gb);
        return;
    }
    if (!gb->settled) {
        if (resp->err != HTTP_OK) {
            genre_build_settle(gb, 1, resp->error);
        } else if (resp->status != 200 || !resp->json) {
            char msg[64];
            snprintf(msg, sizeof msg, "TMDB genres failed (%d)", resp->status);
            genre_build_settle(gb, 1, msg);
        } else {
            gb->tv_json = resp->json;
            resp->json = NULL;
            if (gb->movie_json) genre_build_settle(gb, 0, NULL);
        }
    }
    genre_build_maybe_free(gb);
}

static void on_genre_movie_done(Loop *loop, HttpJsonResp *resp, void *ctx)
{
    (void)loop;
    GenreBuild *gb = ctx;
    gb->work_movie = 0;
    gb->done_count++;
    if (gb->t->destroyed) {
        genre_build_maybe_free(gb);
        return;
    }
    if (!gb->settled) {
        if (resp->err != HTTP_OK) {
            genre_build_settle(gb, 1, resp->error);
        } else if (resp->status != 200 || !resp->json) {
            char msg[64];
            snprintf(msg, sizeof msg, "TMDB genres failed (%d)", resp->status);
            genre_build_settle(gb, 1, msg);
        } else {
            gb->movie_json = resp->json;
            resp->json = NULL;
            if (gb->tv_json) genre_build_settle(gb, 0, NULL);
        }
    }
    genre_build_maybe_free(gb);
}

/* Returns waiter pointer if async (can be cancelled by setting waiter->cancelled = 1), else NULL. */
static GenreWaiter *fetch_genres(Tmdb *t, const char *asks,
                                 void (*cb)(const GenreMap *tv, const GenreMap *movie, void *ctx),
                                 void *ctx)
{
    GenreEntry *kept = genres_lru_find(t, asks);
    if (kept) {
        genres_lru_unlink(t, kept);
        genres_lru_push(t, kept);
        if (clock_now_ms() < kept->until) {
            cb(&kept->tv, &kept->movie, ctx);
            return NULL;
        }
    }

    GenreWaiter *w = calloc(1, sizeof *w);
    if (!w) {
        GenreMap empty = { NULL, 0 };
        cb(&empty, &empty, ctx);
        return NULL;
    }
    w->cb = cb;
    w->ctx = ctx;

    for (GenreBuild *gb = t->genre_building; gb; gb = gb->next) {
        if (strcmp(gb->lang, asks) == 0) {
            GenreWaiter **pp = &gb->waiters;
            while (*pp) pp = &(*pp)->next;
            *pp = w;
            return w;
        }
    }

    GenreBuild *gb = calloc(1, sizeof *gb);
    if (!gb) {
        free(w);
        GenreMap empty = { NULL, 0 };
        cb(&empty, &empty, ctx);
        return NULL;
    }
    gb->t = t;
    gb->lang = strdup(asks);
    if (kept) {
        gb->kept_tv = genre_map_clone(&kept->tv);
        gb->kept_movie = genre_map_clone(&kept->movie);
    }
    gb->waiters = w;
    gb->next = t->genre_building;
    t->genre_building = gb;
    t->refs++;

    QueryKV q[1] = { { "language", gb->lang } };
    gb->work_tv = tmdb_http_get(t, "/genre/tv/list", q, 1, NULL, 2500, on_genre_tv_done, gb);
    gb->work_movie = tmdb_http_get(t, "/genre/movie/list", q, 1, NULL, 2500, on_genre_movie_done, gb);
    if (!gb->work_tv) gb->done_count++;
    if (!gb->work_movie) gb->done_count++;
    if (!gb->work_tv || !gb->work_movie) {
        genre_build_settle(gb, 1, "TMDB genres request failed");
        genre_build_maybe_free(gb);
        return NULL;
    }
    return w;
}

/* ------------------------------------------------------------------ list() & build() */

typedef struct {
    int is_tv;
    double popularity;
    cJSON *media; /* owned clone */
} FoundItem;

struct ListBuild {
    Tmdb *t;
    char *cache_id;
    char *asks;
    int has_provider;
    int provider_id;
    char *provider_name;
    cJSON *fallback_items; /* owned clone of previous cached list, or NULL */

    int pass; /* 0 or 1 for discover */
    int step; /* 0 = tv, 1 = movie */
    FoundItem *found;
    size_t found_count;
    size_t found_cap;

    size_t top_count;
    GenreMap g_tv;
    GenreMap g_movie;
    char **logos;
    size_t logos_done;

    ListWaiter *waiters;
    struct ListBuild *next;
};

static void list_build_clear_found(ListBuild *lb)
{
    for (size_t i = 0; i < lb->found_count; i++) cJSON_Delete(lb->found[i].media);
    free(lb->found);
    lb->found = NULL;
    lb->found_count = 0;
    lb->found_cap = 0;
}

static void list_build_push_found(ListBuild *lb, int is_tv, const cJSON *m)
{
    if (lb->found_count == lb->found_cap) {
        size_t nc = lb->found_cap ? lb->found_cap * 2 : 32;
        FoundItem *nf = realloc(lb->found, nc * sizeof *nf);
        if (!nf) return;
        lb->found = nf;
        lb->found_cap = nc;
    }
    lb->found[lb->found_count].is_tv = is_tv;
    lb->found[lb->found_count].popularity = json_to_num(cJSON_GetObjectItemCaseSensitive(m, "popularity"));
    lb->found[lb->found_count].media = cJSON_Duplicate(m, 1);
    lb->found_count++;
}

static int cmp_found_pop_desc(const void *pa, const void *pb)
{
    const FoundItem *a = pa, *b = pb;
    if (b->popularity != a->popularity) return b->popularity > a->popularity ? 1 : -1;
    return 0;
}

static void list_build_unlink(Tmdb *t, ListBuild *lb)
{
    ListBuild **pp = &t->list_building;
    while (*pp) {
        if (*pp == lb) {
            *pp = lb->next;
            lb->next = NULL;
            return;
        }
        pp = &(*pp)->next;
    }
}

static void list_build_free(ListBuild *lb)
{
    if (!lb) return;
    list_build_clear_found(lb);
    genre_map_free(&lb->g_tv);
    genre_map_free(&lb->g_movie);
    if (lb->logos) {
        for (size_t i = 0; i < lb->top_count; i++) free(lb->logos[i]);
        free(lb->logos);
    }
    if (lb->fallback_items) cJSON_Delete(lb->fallback_items);
    free(lb->cache_id);
    free(lb->asks);
    free(lb->provider_name);
    while (lb->waiters) {
        ListWaiter *next = lb->waiters->next;
        free(lb->waiters);
        lb->waiters = next;
    }
    free(lb);
}

static void list_build_finish(ListBuild *lb, cJSON *items, const char *err_msg)
{
    Tmdb *t = lb->t;
    list_build_unlink(t, lb);

    if (t->destroyed) {
        if (items) cJSON_Delete(items);
        ListWaiter *waiters = lb->waiters;
        lb->waiters = NULL;
        list_build_free(lb);
        t->refs++;
        while (waiters) {
            ListWaiter *next = waiters->next;
            if (waiters->cb) waiters->cb(NULL, waiters->ctx);
            free(waiters);
            waiters = next;
        }
        tmdb_release(t);
        tmdb_release(t);
        return;
    }

    cJSON *deliver = NULL;
    if (items) {
        json_lru_set(&t->lists, lb->cache_id, clock_now_ms(), cJSON_Duplicate(items, 1));
        deliver = items;
    } else {
        log_msg("tmdb: %s %s", lb->has_provider ? lb->provider_name : "trending",
                err_msg ? err_msg : "failed");
        deliver = lb->fallback_items ? cJSON_Duplicate(lb->fallback_items, 1) : cJSON_CreateArray();
    }

    ListWaiter *waiters = lb->waiters;
    lb->waiters = NULL;
    list_build_free(lb);

    t->refs++;
    while (waiters) {
        ListWaiter *next = waiters->next;
        if (!t->destroyed && waiters->cb) {
            waiters->cb(cJSON_Duplicate(deliver, 1), waiters->ctx);
        }
        free(waiters);
        waiters = next;
    }
    cJSON_Delete(deliver);
    tmdb_release(t);
    tmdb_release(t);
}

typedef struct {
    ListBuild *lb;
    size_t idx;
} ListLogoCtx;

static void on_list_logo_done(const char *url, void *ctx)
{
    ListLogoCtx *lc = ctx;
    ListBuild *lb = lc->lb;
    size_t idx = lc->idx;
    free(lc);

    lb->logos[idx] = strdup(url ? url : "");
    lb->logos_done++;
    if (lb->logos_done < lb->top_count) return;

    if (lb->t->destroyed) {
        list_build_finish(lb, NULL, "destroyed");
        return;
    }

    cJSON *arr = cJSON_CreateArray();
    for (size_t i = 0; i < lb->top_count; i++) {
        const FoundItem *fi = &lb->found[i];
        const cJSON *m = fi->media;
        const char *kind = fi->is_tv ? "tv" : "movie";
        long long mid = (long long)json_to_num(cJSON_GetObjectItemCaseSensitive(m, "id"));
        const char *name = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(m, "name"));
        if (!name || !name[0]) name = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(m, "title"));
        const char *ov_raw = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(m, "overview"));
        const char *bp = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(m, "backdrop_path"));
        char *ov = collapse_ws_trim(ov_raw);
        char id_str[64], bg[1024];
        snprintf(id_str, sizeof id_str, "%s:%lld", kind, mid);
        snprintf(bg, sizeof bg, "%s/w1280%s", lb->t->img_base, bp ? bp : "");

        cJSON *it = cJSON_CreateObject();
        cJSON_AddStringToObject(it, "id", id_str);
        cJSON_AddStringToObject(it, "type", fi->is_tv ? "series" : "movie");
        cJSON_AddStringToObject(it, "name", name ? name : "");
        cJSON_AddStringToObject(it, "genre", first_genre_name(m, fi->is_tv ? &lb->g_tv : &lb->g_movie));
        cJSON_AddNumberToObject(it, "year", year_of_media(m));
        cJSON_AddNumberToObject(it, "rating", rating_of_media(m));
        cJSON_AddStringToObject(it, "overview", ov ? ov : "");
        cJSON_AddStringToObject(it, "background", bg);
        cJSON_AddStringToObject(it, "logo", lb->logos[i] ? lb->logos[i] : "");
        free(ov);
        cJSON_AddItemToArray(arr, it);
    }
    list_build_finish(lb, arr, NULL);
}

static void on_list_genres_done(const GenreMap *tv, const GenreMap *movie, void *ctx)
{
    ListBuild *lb = ctx;
    if (lb->t->destroyed) {
        list_build_finish(lb, NULL, "destroyed");
        return;
    }
    lb->g_tv = genre_map_clone(tv);
    lb->g_movie = genre_map_clone(movie);

    lb->top_count = lb->found_count < 10 ? lb->found_count : 10;
    if (lb->top_count == 0) {
        list_build_finish(lb, cJSON_CreateArray(), NULL);
        return;
    }
    lb->logos = calloc(lb->top_count, sizeof *lb->logos);
    lb->logos_done = 0;

    for (size_t i = 0; i < lb->top_count; i++) {
        ListLogoCtx *lc = calloc(1, sizeof *lc);
        lc->lb = lb;
        lc->idx = i;
        const FoundItem *fi = &lb->found[i];
        long long mid = (long long)json_to_num(cJSON_GetObjectItemCaseSensitive(fi->media, "id"));
        fetch_logo(lb->t, fi->is_tv ? "tv" : "movie", mid, lb->asks, 10000, on_list_logo_done, lc);
    }
}

static void start_discover_step(ListBuild *lb);

static void on_discover_done(Loop *loop, HttpJsonResp *resp, void *ctx)
{
    (void)loop;
    ListBuild *lb = ctx;
    if (lb->t->destroyed) {
        list_build_finish(lb, NULL, "destroyed");
        return;
    }
    if (resp->err != HTTP_OK) {
        list_build_finish(lb, NULL, resp->error);
        return;
    }
    if (resp->status != 200 || !resp->json) {
        char msg[64];
        snprintf(msg, sizeof msg, "TMDB discover failed (%d)", resp->status);
        list_build_finish(lb, NULL, msg);
        return;
    }
    const cJSON *results = cJSON_GetObjectItemCaseSensitive(resp->json, "results");
    if (cJSON_IsArray(results)) {
        int n = cJSON_GetArraySize(results);
        for (int i = 0; i < n; i++) {
            const cJSON *m = cJSON_GetArrayItem(results, i);
            const char *bp = cJSON_IsObject(m)
                ? cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(m, "backdrop_path")) : NULL;
            if (bp && bp[0]) list_build_push_found(lb, lb->step == 0, m);
        }
    }

    if (lb->step == 0) {
        lb->step = 1;
        start_discover_step(lb);
        return;
    }
    if (lb->pass == 0 && lb->found_count < 6) {
        lb->pass = 1;
        lb->step = 0;
        list_build_clear_found(lb);
        start_discover_step(lb);
        return;
    }

    if (lb->found_count > 1) {
        stable_sort(lb->found, lb->found_count, sizeof *lb->found, cmp_found_pop_desc);
    }
    fetch_genres(lb->t, lb->asks, on_list_genres_done, lb);
}

static void start_discover_step(ListBuild *lb)
{
    char pid_str[32];
    snprintf(pid_str, sizeof pid_str, "%d", lb->provider_id);
    char since_str[16];
    format_since_date(lb->step == 0 ? 4 : 2, since_str);

    QueryKV q[12];
    size_t nq = 0;
    q[nq++] = (QueryKV){ "watch_region", lb->t->providers_region };
    q[nq++] = (QueryKV){ "with_watch_providers", pid_str };
    q[nq++] = (QueryKV){ "with_watch_monetization_types", "flatrate" };
    q[nq++] = (QueryKV){ "sort_by", "popularity.desc" };
    q[nq++] = (QueryKV){ "include_adult", "false" };
    q[nq++] = (QueryKV){ "language", lb->asks };
    q[nq++] = (QueryKV){ "page", "1" };
    q[nq++] = (QueryKV){ "vote_count.gte", "20" };

    if (lb->step == 0) {
        if (lb->pass == 0) q[nq++] = (QueryKV){ "first_air_date.gte", since_str };
        q[nq++] = (QueryKV){ "without_genres", "10763,10764,10766,10767" };
    } else {
        if (lb->pass == 0) q[nq++] = (QueryKV){ "primary_release_date.gte", since_str };
    }

    const char *path = lb->step == 0 ? "/discover/tv" : "/discover/movie";
    if (!tmdb_http_get(lb->t, path, q, nq, NULL, 10000, on_discover_done, lb)) {
        list_build_finish(lb, NULL, "request failed");
    }
}

static void on_trending_done(Loop *loop, HttpJsonResp *resp, void *ctx)
{
    (void)loop;
    ListBuild *lb = ctx;
    if (lb->t->destroyed) {
        list_build_finish(lb, NULL, "destroyed");
        return;
    }
    if (resp->err != HTTP_OK) {
        list_build_finish(lb, NULL, resp->error);
        return;
    }
    if (resp->status != 200 || !resp->json) {
        char msg[64];
        snprintf(msg, sizeof msg, "TMDB trending failed (%d)", resp->status);
        list_build_finish(lb, NULL, msg);
        return;
    }
    const cJSON *results = cJSON_GetObjectItemCaseSensitive(resp->json, "results");
    if (cJSON_IsArray(results)) {
        int n = cJSON_GetArraySize(results);
        for (int i = 0; i < n; i++) {
            const cJSON *m = cJSON_GetArrayItem(results, i);
            if (!cJSON_IsObject(m)) continue;
            const char *bp = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(m, "backdrop_path"));
            const char *mt = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(m, "media_type"));
            if (bp && bp[0] && mt && (strcmp(mt, "tv") == 0 || strcmp(mt, "movie") == 0)) {
                list_build_push_found(lb, strcmp(mt, "tv") == 0, m);
            }
        }
    }
    fetch_genres(lb->t, lb->asks, on_list_genres_done, lb);
}

static void fetch_list(Tmdb *t, const ProviderRef *p, void (*cb)(cJSON *items, void *ctx), void *ctx)
{
    const char *asks = lang_tmdb();
    char cid[128];
    if (p) snprintf(cid, sizeof cid, "%s:%d", asks, p->id);
    else snprintf(cid, sizeof cid, "%s:trending", asks);

    JsonCacheEntry *c = json_lru_get(&t->lists, cid);
    if (c && clock_now_ms() - c->at < TMDB_LIST_MS) {
        cb(c->value ? cJSON_Duplicate(c->value, 1) : cJSON_CreateArray(), ctx);
        return;
    }

    ListWaiter *w = calloc(1, sizeof *w);
    if (!w) {
        cb(cJSON_CreateArray(), ctx);
        return;
    }
    w->cb = cb;
    w->ctx = ctx;

    for (ListBuild *lb = t->list_building; lb; lb = lb->next) {
        if (strcmp(lb->cache_id, cid) == 0) {
            ListWaiter **pp = &lb->waiters;
            while (*pp) pp = &(*pp)->next;
            *pp = w;
            return;
        }
    }

    ListBuild *lb = calloc(1, sizeof *lb);
    if (!lb) {
        free(w);
        cb(cJSON_CreateArray(), ctx);
        return;
    }
    lb->t = t;
    lb->cache_id = strdup(cid);
    lb->asks = strdup(asks);
    if (p) {
        lb->has_provider = 1;
        lb->provider_id = p->id;
        lb->provider_name = strdup(p->name ? p->name : "");
    }
    if (c && c->value) lb->fallback_items = cJSON_Duplicate(c->value, 1);
    lb->waiters = w;
    lb->next = t->list_building;
    t->list_building = lb;
    t->refs++;

    if (p) {
        start_discover_step(lb);
    } else {
        QueryKV q[1] = { { "language", lb->asks } };
        if (!tmdb_http_get(t, "/trending/all/day", q, 1, NULL, 10000, on_trending_done, lb)) {
            list_build_finish(lb, NULL, "request failed");
        }
    }
}

/* ------------------------------------------------------------------ featured() */

typedef struct {
    Tmdb *t;
    char *app_title;
    int has_art;
    ProviderRef cands[3];
    size_t ncands;
    size_t idx;
    TmdbJsonCb cb;
    void *ctx;
    CallerReq *creq;
} FeaturedJob;

static void featured_job_finish(FeaturedJob *fj, cJSON *res)
{
    Tmdb *t = fj->t;
    int deliver = !t->destroyed && !fj->creq->cancelled && fj->cb;
    TmdbJsonCb cb = fj->cb;
    void *ctx = fj->ctx;
    caller_req_finish(t, fj->creq);
    for (size_t i = 0; i < fj->ncands; i++) free(fj->cands[i].name);
    free(fj->app_title);
    free(fj);

    if (deliver) cb(res, ctx);
    else if (res) cJSON_Delete(res);
    tmdb_release(t);
}

static void on_featured_trending_done(cJSON *items, void *ctx)
{
    FeaturedJob *fj = ctx;
    if (items && cJSON_GetArraySize(items) >= TMDB_MIN_ITEMS) {
        cJSON *o = cJSON_CreateObject();
        cJSON_AddStringToObject(o, "kind", "trending");
        cJSON_AddStringToObject(o, "provider", "");
        cJSON_AddItemToObject(o, "items", items);
        featured_job_finish(fj, o);
    } else {
        if (items) cJSON_Delete(items);
        featured_job_finish(fj, empty_featured_json());
    }
}

static void on_featured_cand_done(cJSON *items, void *ctx)
{
    FeaturedJob *fj = ctx;
    if (fj->t->destroyed || fj->creq->cancelled) {
        if (items) cJSON_Delete(items);
        featured_job_finish(fj, NULL);
        return;
    }
    if (items && cJSON_GetArraySize(items) >= TMDB_MIN_ITEMS) {
        cJSON *o = cJSON_CreateObject();
        cJSON_AddStringToObject(o, "kind", "popular");
        cJSON_AddStringToObject(o, "provider", fj->cands[fj->idx].name ? fj->cands[fj->idx].name : "");
        cJSON_AddItemToObject(o, "items", items);
        featured_job_finish(fj, o);
        return;
    }
    if (items) cJSON_Delete(items);
    fj->idx++;
    if (fj->idx < fj->ncands) {
        fetch_list(fj->t, &fj->cands[fj->idx], on_featured_cand_done, fj);
        return;
    }
    if (fj->has_art) {
        featured_job_finish(fj, empty_featured_json());
        return;
    }
    fetch_list(fj->t, NULL, on_featured_trending_done, fj);
}

static void on_featured_providers_done(int ok, const char *err, void *ctx)
{
    FeaturedJob *fj = ctx;
    if (!ok && err && !fj->t->destroyed) log_msg("tmdb: %s", err);
    if (fj->t->destroyed || fj->creq->cancelled) {
        featured_job_finish(fj, NULL);
        return;
    }
    fj->ncands = find_candidates(fj->t, fj->app_title, fj->cands);
    fj->idx = 0;
    if (fj->ncands > 0) {
        fetch_list(fj->t, &fj->cands[0], on_featured_cand_done, fj);
        return;
    }
    if (fj->has_art) {
        featured_job_finish(fj, empty_featured_json());
        return;
    }
    fetch_list(fj->t, NULL, on_featured_trending_done, fj);
}

TmdbReqId tmdb_featured(Tmdb *t, const char *app_title, int has_art,
                        TmdbJsonCb cb, void *ctx)
{
    if (!t || t->destroyed || !cb) return 0;
    char *k = tmdb_get_key(t);
    int has_key = k && k[0];
    free(k);
    if (!has_key || !app_title) {
        cb(empty_featured_json(), ctx);
        return 0;
    }

    FeaturedJob *fj = calloc(1, sizeof *fj);
    CallerReq *cr = caller_req_new(t);
    if (!fj || !cr) {
        free(fj);
        caller_req_finish(t, cr);
        cb(empty_featured_json(), ctx);
        return 0;
    }
    fj->t = t;
    fj->app_title = strdup(app_title);
    fj->has_art = has_art;
    fj->cb = cb;
    fj->ctx = ctx;
    fj->creq = cr;
    TmdbReqId req_id = cr->id;
    t->refs++;

    load_providers(t, on_featured_providers_done, fj);
    return req_id;
}

/* ------------------------------------------------------------------ detailsByImdb() */

struct ImdbBuild {
    Tmdb *t;
    char *cache_id;
    char *asks;
    int is_series;
    cJSON *old_value;

    int find_done;
    int genres_done;
    int settled;
    int find_failed;
    char err_msg[256];
    cJSON *find_json;
    GenreMap g_tv;
    GenreMap g_movie;
    GenreWaiter *genre_waiter;

    JsonWaiter *waiters;
    struct ImdbBuild *next;
};

static void imdb_build_unlink(Tmdb *t, ImdbBuild *ib)
{
    ImdbBuild **pp = &t->imdb_building;
    while (*pp) {
        if (*pp == ib) {
            *pp = ib->next;
            ib->next = NULL;
            return;
        }
        pp = &(*pp)->next;
    }
}

static void imdb_build_free(ImdbBuild *ib)
{
    free(ib->cache_id);
    free(ib->asks);
    if (ib->old_value) cJSON_Delete(ib->old_value);
    if (ib->find_json) cJSON_Delete(ib->find_json);
    genre_map_free(&ib->g_tv);
    genre_map_free(&ib->g_movie);
    while (ib->waiters) {
        JsonWaiter *next = ib->waiters->next;
        caller_req_finish(ib->t, ib->waiters->creq);
        free(ib->waiters);
        ib->waiters = next;
    }
    free(ib);
}

static void imdb_build_settle(ImdbBuild *ib)
{
    if (ib->settled) return;
    ib->settled = 1;
    Tmdb *t = ib->t;
    imdb_build_unlink(t, ib);
    if (ib->genre_waiter) {
        ib->genre_waiter->cancelled = 1;
        ib->genre_waiter = NULL;
    }

    cJSON *result = NULL;
    if (!t->destroyed) {
        if (ib->find_failed || !ib->find_json) {
            log_msg("tmdb: IMDb details %s", ib->err_msg[0] ? ib->err_msg : "failed");
            cJSON *keep = ib->old_value ? cJSON_Duplicate(ib->old_value, 1) : NULL;
            json_lru_set(&t->details, ib->cache_id,
                         clock_now_ms() - TMDB_LIST_MS + TMDB_GENRE_RETRY_MS, keep);
            result = ib->old_value ? cJSON_Duplicate(ib->old_value, 1) : NULL;
        } else {
            const char *field = ib->is_series ? "tv_results" : "movie_results";
            const cJSON *arr = cJSON_GetObjectItemCaseSensitive(ib->find_json, field);
            const cJSON *m = (cJSON_IsArray(arr) && cJSON_GetArraySize(arr) > 0)
                ? cJSON_GetArrayItem(arr, 0) : NULL;
            if (cJSON_IsObject(m)) {
                const char *ov_raw = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(m, "overview"));
                char *ov = collapse_ws_trim(ov_raw);
                result = cJSON_CreateObject();
                cJSON_AddStringToObject(result, "genre",
                                        first_genre_name(m, ib->is_series ? &ib->g_tv : &ib->g_movie));
                cJSON_AddNumberToObject(result, "year", year_of_media(m));
                cJSON_AddNumberToObject(result, "rating", rating_of_media(m));
                cJSON_AddStringToObject(result, "overview", ov ? ov : "");
                free(ov);
            }
            json_lru_set(&t->details, ib->cache_id, clock_now_ms(),
                         result ? cJSON_Duplicate(result, 1) : NULL);
        }
    }

    JsonWaiter *waiters = ib->waiters;
    ib->waiters = NULL;

    t->refs++;
    while (waiters) {
        JsonWaiter *next = waiters->next;
        int deliver = !t->destroyed && !waiters->creq->cancelled && waiters->cb;
        TmdbJsonCb cb = waiters->cb;
        void *ctx = waiters->ctx;
        caller_req_finish(t, waiters->creq);
        free(waiters);
        if (deliver) cb(result ? cJSON_Duplicate(result, 1) : NULL, ctx);
        waiters = next;
    }
    if (result) cJSON_Delete(result);
    tmdb_release(t);
}

static void imdb_build_check(ImdbBuild *ib)
{
    if (!ib->settled) {
        if (ib->find_done && ib->find_failed) {
            imdb_build_settle(ib);
        } else if (ib->find_done && ib->genres_done) {
            imdb_build_settle(ib);
        }
    }
    if (ib->find_done && (ib->genres_done || !ib->genre_waiter)) {
        Tmdb *t = ib->t;
        imdb_build_free(ib);
        tmdb_release(t);
    }
}

static void on_imdb_find_done(Loop *loop, HttpJsonResp *resp, void *ctx)
{
    (void)loop;
    ImdbBuild *ib = ctx;
    ib->find_done = 1;
    if (resp->err != HTTP_OK) {
        ib->find_failed = 1;
        snprintf(ib->err_msg, sizeof ib->err_msg, "%s", resp->error);
    } else if (resp->status != 200 || !resp->json) {
        ib->find_failed = 1;
        snprintf(ib->err_msg, sizeof ib->err_msg, "TMDB find failed (%d)", resp->status);
    } else {
        ib->find_json = resp->json;
        resp->json = NULL;
    }
    imdb_build_check(ib);
}

static void on_imdb_genres_done(const GenreMap *tv, const GenreMap *movie, void *ctx)
{
    ImdbBuild *ib = ctx;
    ib->genre_waiter = NULL;
    ib->genres_done = 1;
    ib->g_tv = genre_map_clone(tv);
    ib->g_movie = genre_map_clone(movie);
    imdb_build_check(ib);
}

TmdbReqId tmdb_details_by_imdb(Tmdb *t, const char *imdb_id, const char *type,
                               TmdbJsonCb cb, void *ctx)
{
    if (!t || t->destroyed || !cb) return 0;
    char *k = tmdb_get_key(t);
    int has_key = k && k[0];
    free(k);
    if (!has_key || !is_imdb_id(imdb_id) || !type ||
        (strcmp(type, "movie") != 0 && strcmp(type, "series") != 0)) {
        cb(NULL, ctx);
        return 0;
    }

    const char *asks = lang_tmdb();
    char cid[128];
    snprintf(cid, sizeof cid, "%s:%s:%s", asks, type, imdb_id);

    JsonCacheEntry *c = json_lru_get(&t->details, cid);
    if (c && clock_now_ms() - c->at < TMDB_LIST_MS) {
        cb(c->value ? cJSON_Duplicate(c->value, 1) : NULL, ctx);
        return 0;
    }

    CallerReq *cr = caller_req_new(t);
    JsonWaiter *w = calloc(1, sizeof *w);
    if (!cr || !w) {
        caller_req_finish(t, cr);
        free(w);
        cb(NULL, ctx);
        return 0;
    }
    w->cb = cb;
    w->ctx = ctx;
    w->creq = cr;
    TmdbReqId req_id = cr->id;

    for (ImdbBuild *ib = t->imdb_building; ib; ib = ib->next) {
        if (strcmp(ib->cache_id, cid) == 0) {
            JsonWaiter **pp = &ib->waiters;
            while (*pp) pp = &(*pp)->next;
            *pp = w;
            return req_id;
        }
    }

    ImdbBuild *ib = calloc(1, sizeof *ib);
    if (!ib) {
        caller_req_finish(t, cr);
        free(w);
        cb(NULL, ctx);
        return 0;
    }
    ib->t = t;
    ib->cache_id = strdup(cid);
    ib->asks = strdup(asks);
    ib->is_series = (strcmp(type, "series") == 0);
    if (c && c->value) ib->old_value = cJSON_Duplicate(c->value, 1);
    ib->waiters = w;
    ib->next = t->imdb_building;
    t->imdb_building = ib;
    t->refs++;

    char path[128];
    snprintf(path, sizeof path, "/find/%s", imdb_id);
    QueryKV q[2] = { { "external_source", "imdb_id" }, { "language", ib->asks } };
    WorkId wid = tmdb_http_get(t, path, q, 2, NULL, 2500, on_imdb_find_done, ib);
    if (!wid) {
        ib->find_done = 1;
        ib->find_failed = 1;
        snprintf(ib->err_msg, sizeof ib->err_msg, "request failed");
        imdb_build_check(ib);
        return 0;
    }

    /* fetch_genres may complete synchronously (from cache) or async. */
    ib->genre_waiter = fetch_genres(t, ib->asks, on_imdb_genres_done, ib);
    return req_id;
}

/* ------------------------------------------------------------------ detailsByTitle() */

static size_t names_for_media(const cJSON *m, char *out[2])
{
    size_t n = 0;
    const char *n1 = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(m, "name"));
    if (!n1 || !n1[0]) n1 = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(m, "title"));
    const char *n2 = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(m, "original_name"));
    if (!n2 || !n2[0]) n2 = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(m, "original_title"));
    if (n1 && n1[0]) {
        char *k = norm_str(n1);
        if (k && k[0]) out[n++] = k;
        else free(k);
    }
    if (n2 && n2[0]) {
        char *k = norm_str(n2);
        if (k && k[0]) out[n++] = k;
        else free(k);
    }
    return n;
}

static int media_has_name_key(const cJSON *m, const char *key)
{
    char *names[2];
    size_t n = names_for_media(m, names);
    int hit = 0;
    for (size_t i = 0; i < n; i++) {
        if (strcmp(names[i], key) == 0) hit = 1;
        free(names[i]);
    }
    return hit;
}

static size_t title_variants(const char *title, char *out[3])
{
    size_t n = 0;
    char *v0 = norm_str(title);
    if (v0 && v0[0]) out[n++] = v0;
    else free(v0);

    /* afterColon: strip leading 2..25 non-colon chars + ":" + whitespace */
    const char *colon = strchr(title, ':');
    if (colon) {
        /* (counted as JavaScript counts a string: UTF-16 units, not bytes) */
        size_t prefix_len = 0;
        for (const char *p = title; p < colon; p++) {
            unsigned char c = (unsigned char)*p;
            if ((c & 0xC0) != 0x80) prefix_len += c >= 0xF0 ? 2 : 1;
        }
        if (prefix_len >= 2 && prefix_len <= 25) {
            const char *rest = colon + 1;
            size_t sp;
            while ((sp = space_at(rest)) > 0) rest += sp;
            if (strcmp(rest, title) != 0) {
                char *v1 = norm_str(rest);
                if (v1 && v1[0]) out[n++] = v1;
                else free(v1);
            }
        }
    }

    /* withoutRegion: title.replace(/\s+(?:USA|US)$/i, '') */
    size_t len = strlen(title);
    size_t cut = 0;
    if (len >= 4 && utf8_ieq_n(title + len - 3, "USA", 3)) cut = len - 3;
    else if (len >= 3 && utf8_ieq_n(title + len - 2, "US", 2)) cut = len - 2;
    if (cut > 0 && before_spaces(title, cut) < cut) {
        cut = before_spaces(title, cut);
        char *sub = malloc(cut + 1);
        if (sub) {
            memcpy(sub, title, cut);
            sub[cut] = '\0';
            char *v2 = norm_str(sub);
            free(sub);
            if (v2 && v2[0]) out[n++] = v2;
            else free(v2);
        }
    }
    return n;
}

static int plausible_alias(const cJSON *m, char *const *variants, size_t nvar)
{
    char *names[2];
    size_t nnames = names_for_media(m, names);
    int hit = 0;
    for (size_t i = 0; i < nnames && !hit; i++) {
        const char *name = names[i];
        size_t nlen = strlen(name);
        for (size_t j = 0; j < nvar; j++) {
            const char *v = variants[j];
            size_t vlen = strlen(v);
            if (strcmp(v, name) == 0) { hit = 1; break; }
            if (vlen >= 12 && nlen >= 12) {
                if ((strstr(v, name) != NULL && (double)nlen / (double)vlen >= 0.65) ||
                    (ends_with(name, v) && (double)vlen / (double)nlen >= 0.65)) {
                    hit = 1;
                    break;
                }
            }
        }
    }
    for (size_t i = 0; i < nnames; i++) free(names[i]);
    return hit;
}

struct TitleBuild {
    Tmdb *t;
    char *cache_id;
    char *asks;
    char *title;
    char *title_key;
    char *provider_title;
    char reg[16];
    int dated_year;
    int year_hint;
    cJSON *old_value;

    /* providerMatch state */
    cJSON **pm_cands;
    size_t pm_count;
    int pm_provider_id;
    int *pm_avail;
    size_t pm_done;
    int pm_failed;
    char pm_err[256];

    /* chosen media + metadata state */
    cJSON *chosen;
    int genres_done;
    int logo_done;
    GenreMap g_tv;
    GenreMap g_movie;
    char *logo_url;

    JsonWaiter *waiters;
    struct TitleBuild *next;
};

static void title_build_unlink(Tmdb *t, TitleBuild *tb)
{
    TitleBuild **pp = &t->title_building;
    while (*pp) {
        if (*pp == tb) {
            *pp = tb->next;
            tb->next = NULL;
            return;
        }
        pp = &(*pp)->next;
    }
}

static void title_build_clear_pm(TitleBuild *tb)
{
    if (tb->pm_cands) {
        for (size_t i = 0; i < tb->pm_count; i++) cJSON_Delete(tb->pm_cands[i]);
        free(tb->pm_cands);
        tb->pm_cands = NULL;
    }
    free(tb->pm_avail);
    tb->pm_avail = NULL;
    tb->pm_count = 0;
}

static void title_build_free(TitleBuild *tb)
{
    free(tb->cache_id);
    free(tb->asks);
    free(tb->title);
    free(tb->title_key);
    free(tb->provider_title);
    if (tb->old_value) cJSON_Delete(tb->old_value);
    title_build_clear_pm(tb);
    if (tb->chosen) cJSON_Delete(tb->chosen);
    genre_map_free(&tb->g_tv);
    genre_map_free(&tb->g_movie);
    free(tb->logo_url);
    while (tb->waiters) {
        JsonWaiter *next = tb->waiters->next;
        caller_req_finish(tb->t, tb->waiters->creq);
        free(tb->waiters);
        tb->waiters = next;
    }
    free(tb);
}

static void title_build_finish(TitleBuild *tb, cJSON *value, int failed, const char *err_msg)
{
    Tmdb *t = tb->t;
    title_build_unlink(t, tb);

    cJSON *deliver = NULL;
    if (!t->destroyed) {
        if (failed) {
            log_msg("tmdb: title details %s", err_msg ? err_msg : "failed");
            cJSON *keep = tb->old_value ? cJSON_Duplicate(tb->old_value, 1) : NULL;
            json_lru_set(&t->title_details, tb->cache_id,
                         clock_now_ms() - TMDB_LIST_MS + TMDB_GENRE_RETRY_MS, keep);
            deliver = tb->old_value ? cJSON_Duplicate(tb->old_value, 1) : NULL;
            if (value) cJSON_Delete(value);
        } else {
            json_lru_set(&t->title_details, tb->cache_id, clock_now_ms(),
                         value ? cJSON_Duplicate(value, 1) : NULL);
            deliver = value;
        }
    } else {
        if (value) cJSON_Delete(value);
    }

    JsonWaiter *waiters = tb->waiters;
    tb->waiters = NULL;
    title_build_free(tb);

    t->refs++;
    while (waiters) {
        JsonWaiter *next = waiters->next;
        int deliver_ok = !t->destroyed && !waiters->creq->cancelled && waiters->cb;
        TmdbJsonCb cb = waiters->cb;
        void *ctx = waiters->ctx;
        caller_req_finish(t, waiters->creq);
        free(waiters);
        if (deliver_ok) cb(deliver ? cJSON_Duplicate(deliver, 1) : NULL, ctx);
        waiters = next;
    }
    if (deliver) cJSON_Delete(deliver);
    tmdb_release(t);
    tmdb_release(t);
}

static void title_build_maybe_finalize(TitleBuild *tb)
{
    if (!tb->genres_done || !tb->logo_done) return;
    if (tb->t->destroyed) {
        title_build_finish(tb, NULL, 1, "destroyed");
        return;
    }
    const cJSON *m = tb->chosen;
    const char *kind = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(m, "media_type"));
    int is_tv = kind && strcmp(kind, "tv") == 0;
    const char *ov_raw = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(m, "overview"));
    const char *bp = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(m, "backdrop_path"));
    char *ov = collapse_ws_trim(ov_raw);
    char bg[1024] = "";
    if (bp && bp[0]) snprintf(bg, sizeof bg, "%s/w1280%s", tb->t->img_base, bp);

    cJSON *res = cJSON_CreateObject();
    cJSON_AddStringToObject(res, "type", is_tv ? "series" : "movie");
    cJSON_AddStringToObject(res, "genre", first_genre_name(m, is_tv ? &tb->g_tv : &tb->g_movie));
    cJSON_AddNumberToObject(res, "year", year_of_media(m));
    cJSON_AddNumberToObject(res, "rating", rating_of_media(m));
    cJSON_AddStringToObject(res, "overview", ov ? ov : "");
    cJSON_AddStringToObject(res, "background", bg);
    cJSON_AddStringToObject(res, "logo", tb->logo_url ? tb->logo_url : "");
    free(ov);
    title_build_finish(tb, res, 0, NULL);
}

static void on_title_genres_done(const GenreMap *tv, const GenreMap *movie, void *ctx)
{
    TitleBuild *tb = ctx;
    tb->g_tv = genre_map_clone(tv);
    tb->g_movie = genre_map_clone(movie);
    tb->genres_done = 1;
    title_build_maybe_finalize(tb);
}

static void on_title_logo_done(const char *url, void *ctx)
{
    TitleBuild *tb = ctx;
    tb->logo_url = strdup(url ? url : "");
    tb->logo_done = 1;
    title_build_maybe_finalize(tb);
}

static void title_build_got_media(TitleBuild *tb, cJSON *chosen_owned)
{
    if (!chosen_owned) {
        title_build_finish(tb, NULL, 0, NULL);
        return;
    }
    tb->chosen = chosen_owned;
    const char *kind = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(chosen_owned, "media_type"));
    long long mid = (long long)json_to_num(cJSON_GetObjectItemCaseSensitive(chosen_owned, "id"));

    /* Start both in parallel; fetch_genres may complete synchronously. */
    fetch_logo(tb->t, kind ? kind : "movie", mid, tb->asks, 1200, on_title_logo_done, tb);
    fetch_genres(tb->t, tb->asks, on_title_genres_done, tb);
}

typedef struct {
    TitleBuild *tb;
    size_t idx;
} AvailCtx;

static int offers_include_provider(const cJSON *offers, int provider_id)
{
    if (!cJSON_IsObject(offers)) return 0;
    static const char *const KINDS[] = { "flatrate", "ads", "free", "rent", "buy" };
    for (size_t k = 0; k < sizeof KINDS / sizeof KINDS[0]; k++) {
        const cJSON *arr = cJSON_GetObjectItemCaseSensitive(offers, KINDS[k]);
        if (!cJSON_IsArray(arr)) continue;
        int n = cJSON_GetArraySize(arr);
        for (int i = 0; i < n; i++) {
            const cJSON *p = cJSON_GetArrayItem(arr, i);
            const cJSON *pid = cJSON_IsObject(p) ? cJSON_GetObjectItemCaseSensitive(p, "provider_id") : NULL;
            if (cJSON_IsNumber(pid) && (int)pid->valuedouble == provider_id) return 1;
        }
    }
    return 0;
}

static void on_watch_providers_done(Loop *loop, HttpJsonResp *resp, void *ctx)
{
    (void)loop;
    AvailCtx *ac = ctx;
    TitleBuild *tb = ac->tb;
    size_t idx = ac->idx;
    free(ac);

    if (resp->err != HTTP_OK) {
        if (!tb->pm_failed) {
            tb->pm_failed = 1;
            snprintf(tb->pm_err, sizeof tb->pm_err, "%s", resp->error);
        }
    } else if (resp->status != 200 || !resp->json) {
        if (!tb->pm_failed) {
            tb->pm_failed = 1;
            snprintf(tb->pm_err, sizeof tb->pm_err, "TMDB availability failed (%d)", resp->status);
        }
    } else {
        const cJSON *results = cJSON_GetObjectItemCaseSensitive(resp->json, "results");
        const cJSON *offers = cJSON_IsObject(results)
            ? cJSON_GetObjectItemCaseSensitive(results, tb->reg) : NULL;
        tb->pm_avail[idx] = offers_include_provider(offers, tb->pm_provider_id);
    }

    if (++tb->pm_done < tb->pm_count) return;

    if (tb->t->destroyed) {
        title_build_finish(tb, NULL, 1, "destroyed");
        return;
    }
    if (tb->pm_failed) {
        log_msg("tmdb: recommendation availability %s", tb->pm_err);
        title_build_finish(tb, NULL, 1, tb->pm_err);
        return;
    }

    size_t offered_cnt = 0;
    size_t offered_idx = 0;
    for (size_t i = 0; i < tb->pm_count; i++) {
        if (tb->pm_avail[i]) {
            offered_cnt++;
            offered_idx = i;
        }
    }
    cJSON *picked = NULL;
    if (offered_cnt == 1) {
        picked = tb->pm_cands[offered_idx];
        tb->pm_cands[offered_idx] = NULL;
    }
    title_build_clear_pm(tb);
    title_build_got_media(tb, picked);
}

static void on_pm_providers_done(int ok, const char *err, void *ctx)
{
    TitleBuild *tb = ctx;
    if (tb->t->destroyed) {
        title_build_finish(tb, NULL, 1, "destroyed");
        return;
    }
    if (!ok) {
        log_msg("tmdb: recommendation availability %s", err ? err : "failed");
        title_build_finish(tb, NULL, 1, err ? err : "providers failed");
        return;
    }
    ProviderRef cands[3];
    size_t nc = find_candidates(tb->t, tb->provider_title, cands);
    int pid = nc > 0 ? cands[0].id : 0;
    for (size_t i = 0; i < nc; i++) free(cands[i].name);

    if (nc == 0 || strcmp(tb->t->providers_region, tb->reg) != 0) {
        title_build_clear_pm(tb);
        title_build_got_media(tb, NULL);
        return;
    }

    tb->pm_provider_id = pid;
    tb->pm_avail = calloc(tb->pm_count, sizeof *tb->pm_avail);
    tb->pm_done = 0;
    tb->pm_failed = 0;

    for (size_t i = 0; i < tb->pm_count; i++) {
        const cJSON *m = tb->pm_cands[i];
        const char *mt = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(m, "media_type"));
        long long mid = (long long)json_to_num(cJSON_GetObjectItemCaseSensitive(m, "id"));
        char path[128];
        snprintf(path, sizeof path, "/%s/%lld/watch/providers", mt ? mt : "movie", mid);
        AvailCtx *ac = calloc(1, sizeof *ac);
        ac->tb = tb;
        ac->idx = i;
        if (!tmdb_http_get(tb->t, path, NULL, 0, NULL, 2000, on_watch_providers_done, ac)) {
            free(ac);
            tb->pm_failed = 1;
            snprintf(tb->pm_err, sizeof tb->pm_err, "request failed");
            if (++tb->pm_done == tb->pm_count) {
                log_msg("tmdb: recommendation availability %s", tb->pm_err);
                title_build_finish(tb, NULL, 1, tb->pm_err);
                return;
            }
        }
    }
}

static void start_provider_match(TitleBuild *tb, const cJSON *const *list, size_t count)
{
    if (!tb->provider_title[0] || count == 0 || count > 8) {
        title_build_got_media(tb, NULL);
        return;
    }
    tb->pm_cands = calloc(count, sizeof *tb->pm_cands);
    if (!tb->pm_cands) {
        title_build_finish(tb, NULL, 1, "out of memory");
        return;
    }
    tb->pm_count = count;
    for (size_t i = 0; i < count; i++) tb->pm_cands[i] = cJSON_Duplicate(list[i], 1);
    load_providers(tb->t, on_pm_providers_done, tb);
}

static int cmp_json_pop_desc(const void *pa, const void *pb)
{
    const cJSON *a = *(const cJSON *const *)pa;
    const cJSON *b = *(const cJSON *const *)pb;
    double va = json_to_num(cJSON_GetObjectItemCaseSensitive(a, "popularity"));
    double vb = json_to_num(cJSON_GetObjectItemCaseSensitive(b, "popularity"));
    if (vb != va) return vb > va ? 1 : -1;
    return 0;
}

static void on_search_multi_done(Loop *loop, HttpJsonResp *resp, void *ctx)
{
    (void)loop;
    TitleBuild *tb = ctx;
    if (tb->t->destroyed) {
        title_build_finish(tb, NULL, 1, "destroyed");
        return;
    }
    if (resp->err != HTTP_OK) {
        title_build_finish(tb, NULL, 1, resp->error);
        return;
    }
    if (resp->status != 200 || !resp->json) {
        char msg[64];
        snprintf(msg, sizeof msg, "TMDB search failed (%d)", resp->status);
        title_build_finish(tb, NULL, 1, msg);
        return;
    }

    const cJSON *results = cJSON_GetObjectItemCaseSensitive(resp->json, "results");
    int n = cJSON_IsArray(results) ? cJSON_GetArraySize(results) : 0;
    const cJSON **choices = n > 0 ? calloc((size_t)n, sizeof *choices) : NULL;
    size_t nchoices = 0;

    for (int i = 0; i < n; i++) {
        const cJSON *m = cJSON_GetArrayItem(results, i);
        if (!cJSON_IsObject(m)) continue;
        const char *mt = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(m, "media_type"));
        if (!mt || (strcmp(mt, "tv") != 0 && strcmp(mt, "movie") != 0)) continue;
        if (tb->dated_year && year_of_media(m) != tb->dated_year) continue;
        if (choices) choices[nchoices++] = m;
    }

    const cJSON **matches = nchoices > 0 ? calloc(nchoices, sizeof *matches) : NULL;
    size_t nmatches = 0;
    for (size_t i = 0; i < nchoices; i++) {
        if (media_has_name_key(choices[i], tb->title_key)) {
            if (matches) matches[nmatches++] = choices[i];
        }
    }
    if (nmatches > 1) stable_sort(matches, nmatches, sizeof *matches, cmp_json_pop_desc);

    if (tb->year_hint && nmatches > 1) {
        const cJSON **same = calloc(nmatches, sizeof *same);
        size_t nsame = 0;
        if (same) {
            for (size_t i = 0; i < nmatches; i++) {
                if (year_of_media(matches[i]) == tb->year_hint) same[nsame++] = matches[i];
            }
            if (nsame > 0) {
                memcpy(matches, same, nsame * sizeof *matches);
                nmatches = nsame;
            }
            free(same);
        }
    }

    if (nmatches > 0 && tb->provider_title[0]) {
        start_provider_match(tb, matches, nmatches);
    } else if (nmatches > 0) {
        double p0 = json_to_num(cJSON_GetObjectItemCaseSensitive(matches[0], "popularity"));
        double p1 = nmatches > 1 ? json_to_num(cJSON_GetObjectItemCaseSensitive(matches[1], "popularity")) : 0.0;
        cJSON *picked = (nmatches == 1 || (p0 >= 20.0 && p0 >= 10.0 * p1))
            ? cJSON_Duplicate(matches[0], 1) : NULL;
        title_build_got_media(tb, picked);
    } else if (tb->provider_title[0]) {
        char *variants[3];
        size_t nvar = title_variants(tb->title, variants);
        const cJSON **aliases = nchoices > 0 ? calloc(nchoices, sizeof *aliases) : NULL;
        size_t naliases = 0;
        for (size_t i = 0; i < nchoices; i++) {
            if (plausible_alias(choices[i], variants, nvar)) {
                if (aliases) aliases[naliases++] = choices[i];
            }
        }
        for (size_t i = 0; i < nvar; i++) free(variants[i]);
        start_provider_match(tb, aliases, naliases);
        free(aliases);
    } else {
        title_build_got_media(tb, NULL);
    }

    free(matches);
    free(choices);
}

static void noop_prov_warm(int ok, const char *err, void *ctx)
{
    (void)ok;
    (void)err;
    (void)ctx;
}

typedef struct {
    Tmdb *t;
    char *title;
    char *title_key;
    char *provider_title;
    int dated_year;
    int year_hint;
    TmdbJsonCb cb;
    void *ctx;
    CallerReq *creq;
} TitleStartCtx;

static void on_title_region(const char *reg, void *ctx)
{
    TitleStartCtx *sc = ctx;
    Tmdb *t = sc->t;
    if (t->destroyed || sc->creq->cancelled) {
        caller_req_finish(t, sc->creq);
        free(sc->title);
        free(sc->title_key);
        free(sc->provider_title);
        free(sc);
        tmdb_release(t);
        return;
    }

    const char *asks = lang_tmdb();
    char *pnorm = norm_str(sc->provider_title);
    char dstr[16] = "", hstr[16] = "";
    if (sc->dated_year) snprintf(dstr, sizeof dstr, "%d", sc->dated_year);
    if (sc->year_hint) snprintf(hstr, sizeof hstr, "%d", sc->year_hint);

    StrBuf cid;
    sb_init(&cid);
    sb_printf(&cid, "%s:%s:%s:%s:%s:%s",
              asks, pnorm ? pnorm : "", reg ? reg : "", sc->title_key, dstr, hstr);
    free(pnorm);

    JsonCacheEntry *c = json_lru_get(&t->title_details, cid.data);
    if (c && clock_now_ms() - c->at < TMDB_LIST_MS) {
        cJSON *val = c->value ? cJSON_Duplicate(c->value, 1) : NULL;
        TmdbJsonCb cb = sc->cb;
        void *uctx = sc->ctx;
        caller_req_finish(t, sc->creq);
        free(sc->title);
        free(sc->title_key);
        free(sc->provider_title);
        free(sc);
        sb_free(&cid);
        if (cb) cb(val, uctx);
        else if (val) cJSON_Delete(val);
        tmdb_release(t);
        return;
    }

    JsonWaiter *w = calloc(1, sizeof *w);
    if (!w) {
        TmdbJsonCb cb = sc->cb;
        void *uctx = sc->ctx;
        caller_req_finish(t, sc->creq);
        free(sc->title);
        free(sc->title_key);
        free(sc->provider_title);
        free(sc);
        sb_free(&cid);
        if (cb) cb(NULL, uctx);
        tmdb_release(t);
        return;
    }
    w->cb = sc->cb;
    w->ctx = sc->ctx;
    w->creq = sc->creq;

    for (TitleBuild *tb = t->title_building; tb; tb = tb->next) {
        if (strcmp(tb->cache_id, cid.data) == 0) {
            JsonWaiter **pp = &tb->waiters;
            while (*pp) pp = &(*pp)->next;
            *pp = w;
            free(sc->title);
            free(sc->title_key);
            free(sc->provider_title);
            free(sc);
            sb_free(&cid);
            tmdb_release(t);
            return;
        }
    }

    TitleBuild *tb = calloc(1, sizeof *tb);
    if (!tb) {
        caller_req_finish(t, sc->creq);
        free(w);
        free(sc->title);
        free(sc->title_key);
        free(sc->provider_title);
        free(sc);
        sb_free(&cid);
        tmdb_release(t);
        return;
    }
    tb->t = t;
    tb->cache_id = sb_take(&cid);
    tb->asks = strdup(asks);
    tb->title = sc->title;
    tb->title_key = sc->title_key;
    tb->provider_title = sc->provider_title;
    snprintf(tb->reg, sizeof tb->reg, "%s", reg ? reg : "");
    tb->dated_year = sc->dated_year;
    tb->year_hint = sc->year_hint;
    if (c && c->value) tb->old_value = cJSON_Duplicate(c->value, 1);
    tb->waiters = w;
    free(sc);

    tb->next = t->title_building;
    t->title_building = tb;
    /* transfers sc's t->refs to tb */

    if (tb->provider_title[0]) {
        /* warm provider list in parallel with search */
        load_providers(t, noop_prov_warm, NULL);
    }

    QueryKV q[4] = {
        { "query", tb->title },
        { "include_adult", "false" },
        { "language", tb->asks },
        { "page", "1" }
    };
    if (!tmdb_http_get(t, "/search/multi", q, 4, NULL, 2500, on_search_multi_done, tb)) {
        title_build_finish(tb, NULL, 1, "request failed");
    }
}

TmdbReqId tmdb_details_by_title(Tmdb *t, const char *input,
                                const char *provider_title, int hint_year,
                                TmdbJsonCb cb, void *ctx)
{
    if (!t || t->destroyed || !cb) return 0;
    int dated_year = 0;
    char *title = clean_title(input, &dated_year);
    char *title_key = norm_str(title);
    char *k = tmdb_get_key(t);
    int has_key = k && k[0];
    free(k);

    if (!has_key || !title_key || strlen(title_key) < 2) {
        free(title);
        free(title_key);
        cb(NULL, ctx);
        return 0;
    }

    int year_hint = dated_year ? 0 : ((hint_year >= 1900 && hint_year <= 2100) ? hint_year : 0);
    CallerReq *cr = caller_req_new(t);
    TitleStartCtx *sc = calloc(1, sizeof *sc);
    if (!cr || !sc) {
        caller_req_finish(t, cr);
        free(sc);
        free(title);
        free(title_key);
        cb(NULL, ctx);
        return 0;
    }
    sc->t = t;
    sc->title = title;
    sc->title_key = title_key;
    sc->provider_title = strdup(provider_title ? provider_title : "");
    sc->dated_year = dated_year;
    sc->year_hint = year_hint;
    sc->cb = cb;
    sc->ctx = ctx;
    sc->creq = cr;
    TmdbReqId req_id = cr->id;
    t->refs++;

    if (sc->provider_title[0]) {
        resolve_region(t, on_title_region, sc);
    } else {
        on_title_region("", sc);
    }
    /* If it resolved synchronously on cache hit, cr was already freed and req_id is a safe no-op to cancel. */
    return req_id;
}

/* ------------------------------------------------------------------ status, forget, setRegion, setKey */

cJSON *tmdb_status(Tmdb *t)
{
    cJSON *o = cJSON_CreateObject();
    if (!t) {
        cJSON_AddBoolToObject(o, "configured", 0);
        cJSON_AddStringToObject(o, "region", "");
        return o;
    }
    cJSON *cfg = tmdb_read_cfg(t);
    const char *k = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(cfg, "tmdbKey"));
    const char *r = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(cfg, "tmdbRegion"));
    cJSON_AddBoolToObject(o, "configured", k && k[0]);
    cJSON_AddStringToObject(o, "region", (r && r[0]) ? r : t->providers_region);
    cJSON_Delete(cfg);
    return o;
}

void tmdb_forget(Tmdb *t)
{
    if (!t) return;
    json_lru_clear(&t->lists);
    json_lru_clear(&t->details);
    json_lru_clear(&t->title_details);
    genres_lru_clear(t);
}

static void tmdb_reset_data(Tmdb *t)
{
    json_lru_clear(&t->lists);
    json_lru_clear(&t->details);
    json_lru_clear(&t->title_details);
    providers_clear(&t->providers, &t->providers_count);
    t->providers_at = 0;
    t->providers_region[0] = '\0';
}

cJSON *tmdb_set_region(Tmdb *t, const char *region, char *err_buf, size_t err_cap)
{
    if (!t) return NULL;
    char *r = strdup(region ? region : "");
    if (!r) return NULL;
    trim_inplace(r);
    for (char *p = r; *p; p++) *p = (char)toupper((unsigned char)*p);

    if (r[0]) {
        if (strlen(r) != 2 || r[0] < 'A' || r[0] > 'Z' || r[1] < 'A' || r[1] > 'Z') {
            free(r);
            if (err_buf && err_cap) {
                snprintf(err_buf, err_cap,
                         "the region is a two-letter country code, such as AL or US");
            }
            return NULL;
        }
    }

    cJSON *cfg = tmdb_read_cfg(t);
    cJSON_DeleteItemFromObjectCaseSensitive(cfg, "tmdbRegion");
    if (r[0]) cJSON_AddStringToObject(cfg, "tmdbRegion", r);
    tmdb_write_cfg(t, cfg);
    cJSON_Delete(cfg);
    free(r);

    tmdb_reset_data(t);
    return tmdb_status(t);
}

typedef struct {
    Tmdb *t;
    char *key;
    TmdbSetKeyCb cb;
    void *ctx;
    CallerReq *creq;
} SetKeyReq;

static void on_set_key_done(Loop *loop, HttpJsonResp *resp, void *ctx)
{
    (void)loop;
    SetKeyReq *sk = ctx;
    Tmdb *t = sk->t;
    int deliver = !t->destroyed && !sk->creq->cancelled && sk->cb;
    TmdbSetKeyCb cb = sk->cb;
    void *uctx = sk->ctx;
    caller_req_finish(t, sk->creq);

    cJSON *status = NULL;
    LangProblem *err = NULL;

    if (!t->destroyed) {
        if (resp->err != HTTP_OK) {
            err = problem_raw(resp->error[0] ? resp->error : "TMDB request failed");
        } else if (resp->status == 401) {
            err = problem_raw(tn("TMDB didn't accept that key"));
        } else if (resp->status != 200) {
            err = problem("TMDB didn't answer (%d)", resp->status);
        } else {
            cJSON *cfg = tmdb_read_cfg(t);
            cJSON_DeleteItemFromObjectCaseSensitive(cfg, "tmdbKey");
            cJSON_AddStringToObject(cfg, "tmdbKey", sk->key);
            tmdb_write_cfg(t, cfg);
            cJSON_Delete(cfg);
            tmdb_reset_data(t);
            status = tmdb_status(t);
        }
    }

    free(sk->key);
    free(sk);

    if (deliver) {
        cb(status, err, uctx);
    } else {
        if (status) cJSON_Delete(status);
        if (err) problem_free(err);
    }
    tmdb_release(t);
}

TmdbReqId tmdb_set_key(Tmdb *t, const char *key, TmdbSetKeyCb cb, void *ctx)
{
    if (!t || t->destroyed || !cb) return 0;
    char *k = strdup(key ? key : "");
    if (!k) {
        cb(NULL, problem_raw("out of memory"), ctx);
        return 0;
    }
    trim_inplace(k);

    if (!k[0]) {
        free(k);
        cJSON *cfg = tmdb_read_cfg(t);
        cJSON_DeleteItemFromObjectCaseSensitive(cfg, "tmdbKey");
        tmdb_write_cfg(t, cfg);
        cJSON_Delete(cfg);
        tmdb_reset_data(t);
        cb(tmdb_status(t), NULL, ctx);
        return 0;
    }

    CallerReq *cr = caller_req_new(t);
    SetKeyReq *sk = calloc(1, sizeof *sk);
    if (!cr || !sk) {
        caller_req_finish(t, cr);
        free(sk);
        free(k);
        cb(NULL, problem_raw("out of memory"), ctx);
        return 0;
    }
    sk->t = t;
    sk->key = k;
    sk->cb = cb;
    sk->ctx = ctx;
    sk->creq = cr;
    TmdbReqId req_id = cr->id;
    t->refs++;

    if (!tmdb_http_get(t, "/configuration", NULL, 0, k, 10000, on_set_key_done, sk)) {
        caller_req_finish(t, cr);
        free(k);
        free(sk);
        tmdb_release(t);
        cb(NULL, problem_raw("request failed"), ctx);
        return 0;
    }
    return req_id;
}

/* ------------------------------------------------------------------ lifecycle */

Tmdb *tmdb_new(const TmdbOpts *opts)
{
    if (!opts || !opts->loop || !opts->work) return NULL;
    Tmdb *t = calloc(1, sizeof *t);
    if (!t) return NULL;

    t->loop = opts->loop;
    t->work = opts->work;
    t->read_config = opts->read_config;
    t->write_config = opts->write_config;
    t->tv_region = opts->tv_region;
    t->cb_ctx = opts->cb_ctx;
    t->refs = 1;
    t->next_req_id = 1;

    snprintf(t->api_base, sizeof t->api_base, "%s",
             env_str("HOMEPLUS_TMDB", "https://api.themoviedb.org/3"));
    snprintf(t->img_base, sizeof t->img_base, "%s",
             env_str("HOMEPLUS_TMDB_IMAGES", "https://image.tmdb.org/t/p"));

    int lmax = env_int("HOMEPLUS_TMDB_LISTS_MAX", 128);
    if (lmax == 0) lmax = 128;
    if (lmax < 1) lmax = 1;
    t->lists.max = (size_t)lmax;

    int dmax = env_int("HOMEPLUS_TMDB_DETAILS_MAX", 512);
    if (dmax == 0) dmax = 512;
    if (dmax < 1) dmax = 1;
    t->details.max = (size_t)dmax;
    t->title_details.max = (size_t)dmax;

    return t;
}

void tmdb_cancel(Tmdb *t, TmdbReqId req_id)
{
    if (!t || req_id == 0) return;
    for (CallerReq *cr = t->caller_reqs; cr; cr = cr->next) {
        if (cr->id == req_id) {
            cr->cancelled = 1;
            return;
        }
    }
}

void tmdb_free(Tmdb *t)
{
    if (!t || t->destroyed) return;
    t->destroyed = 1;
    for (CallerReq *cr = t->caller_reqs; cr; cr = cr->next) {
        cr->cancelled = 1;
    }
    for (ActiveWork *aw = t->active_works; aw; aw = aw->next) {
        work_cancel(t->work, aw->wid);
    }
    tmdb_release(t);
}

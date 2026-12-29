/* What the Top Shelf shows: what's on an app, and Continue Watching. Each picture's address goes through the service
 * (/img/): the launcher does no TLS, and a media server's address has its token.
 *
 * Each list is kept (kept.c), so it's there at once, as the TV starts too, and asked for again behind: the launcher hears
 * of one that has changed ("continue", "featured") and asks again. What's kept is a list as it came, its pictures at their
 * own addresses; whose accounts are signed in is said as it is when the launcher asks. */
#include "state.h"

#include "js.h"
#include "kept.h"
#include "util.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static Kept *shelf;
static Kept *shelf_kept(void);

void shelf_proxy(cJSON *item, const char *key, const char *fallback)
{
    char *path = images_register_dup(S.images, js_str(item, key), fallback);
    js_set(item, key, cJSON_CreateString(path ? path : ""));
    free(path);
}

/* ------------------------------------------------------------------ what's on an app */

/* An app's own recommendations, or what's popular on it or trending, from TMDB. The ones the owner hid (hold OK on the
 * app's tile: prefs.hiddenRecommendations, their apps' ids) give way to TMDB's, as for an app that publishes none.
 * YouTube's, for one, look like a list for the TV's store country, not the owner's (on the C3 their pictures are LG's,
 * under homeprv/youtube.leanback.v4/IT/, and they're music videos for Italy): signed in to YouTube (youtube.c), its Top
 * Shelf has the owner's subscriptions instead. */
typedef struct {
    char *id;
    unsigned number; /* the question's (kept.h) */
    int details, own, has_art, failures, own_failures;
    int late; /* YouTube's subscriptions aren't in yet: what's shown meanwhile isn't its list */
} Featured;

/* a list with nothing in it is no news while something couldn't be asked, nor is TMDB's if webOS never said whether the
 * app has its own */
static void featured_done(cJSON *f, void *ctx)
{
    Featured *w = ctx;
    char key[256];
    int whole = !w->late && recommendations_failures(S.recommendations) == w->own_failures &&
                (cJSON_GetArraySize(js_get(f, "items")) > 0 || tmdb_failures(S.tmdb) == w->failures);
    snprintf(key, sizeof key, "app:%s", w->id);
    kept_answer(shelf, key, w->number, f, whole);
    free(w->id);
    free(w);
}

static cJSON *featured_answer(cJSON *f) /* takes f */
{
    cJSON *o = cJSON_CreateObject();
    cJSON_AddStringToObject(o, "kind", js_str(f, "kind"));
    cJSON_AddStringToObject(o, "provider", js_str(f, "provider"));
    cJSON *items = cJSON_DetachItemFromObjectCaseSensitive(f, "items");
    if (!cJSON_IsArray(items)) {
        cJSON_Delete(items);
        items = cJSON_CreateArray();
    }
    cJSON_AddItemToObject(o, "items", items);
    cJSON *it;
    cJSON_ArrayForEach(it, items) {
        cJSON *fallback = cJSON_DetachItemFromObjectCaseSensitive(it, "backgroundFallback");
        shelf_proxy(it, "background", cJSON_GetStringValue(fallback));
        shelf_proxy(it, "logo", NULL);
        cJSON_Delete(fallback);
    }
    cJSON_Delete(f);
    return o;
}

static void on_recommendations(cJSON *f, void *ctx)
{
    Featured *w = ctx;
    if (f) featured_done(f, w);
    else tmdb_featured(S.tmdb, apps_title(S.apps, w->id), w->has_art, featured_done, w);
}

static void on_subscriptions(cJSON *f, void *ctx)
{
    Featured *w = ctx;
    w->late = !f && youtube_expected(S.youtube, w->id);
    if (f) featured_done(f, w);
    else if (w->own) recommendations_featured(S.recommendations, w->id, apps_title(S.apps, w->id), w->details, on_recommendations, w);
    else on_recommendations(NULL, w);
}

static void featured_settings(const char *app_id, const cJSON *cfg, int *details, int *own, int *has_art)
{
    const cJSON *prefs = js_get(cfg, "prefs"), *hidden = js_get(prefs, "hiddenRecommendations"), *id;
    /* an app with no artwork of its own: what's trending, unless there's a wallpaper to show behind it instead
     * (Settings -> Display & OLED -> Apps Without Artwork says which) */
    *has_art = apps_has_art(S.apps, app_id) ||
               (wallpaper_is_set(S.wallpaper) && strcmp(js_str(prefs, "appsWithoutArtwork"), "trending") != 0);
    *details = strcmp(js_str(prefs, "topShelfDetails"), "off") != 0;
    *own = 1;
    if (cJSON_IsArray(hidden)) {
        cJSON_ArrayForEach(id, hidden) {
            if (cJSON_IsString(id) && !strcmp(id->valuestring, app_id)) *own = 0;
        }
    }
}

static void featured_ask(const char *app_id, unsigned number)
{
    Featured *w = calloc(1, sizeof *w);
    w->id = strdup(app_id);
    w->number = number;
    w->failures = tmdb_failures(S.tmdb);
    w->own_failures = recommendations_failures(S.recommendations);
    cJSON *cfg = config_read();
    featured_settings(app_id, cfg, &w->details, &w->own, &w->has_art);
    cJSON_Delete(cfg);
    youtube_featured(S.youtube, w->id, on_subscriptions, w);
}

typedef struct {
    char *key;
    ShelfCb cb;
    void *ctx;
} Asked;

static void on_kept(cJSON *answer, void *ctx);

static void get(const char *key, ShelfCb cb, void *ctx)
{
    Asked *a = calloc(1, sizeof *a);
    a->key = strdup(key);
    a->cb = cb;
    a->ctx = ctx;
    kept_get(shelf_kept(), key, on_kept, a);
}

static void on_featured_apps(int err, const cJSON *result, const LangProblem *prob, void *ctx)
{
    Asked *a = ctx;
    kept_get(shelf_kept(), a->key, on_kept, a);
}

void shelf_featured(const char *app_id, ShelfCb cb, void *ctx)
{
    char key[256];
    snprintf(key, sizeof key, "app:%s", app_id);
    if (apps_title(S.apps, app_id)) {
        get(key, cb, ctx);
        return;
    }
    Asked *a = calloc(1, sizeof *a); /* the app's name and artwork come with webOS's list of apps */
    a->key = strdup(key);
    a->cb = cb;
    a->ctx = ctx;
    apps_list(S.apps, on_featured_apps, a);
}

/* ------------------------------------------------------------------ a media server's row, in its own app's Top Shelf */

typedef struct {
    const char *source;
    unsigned number;
} Media;

int shelf_is_media(const char *source)
{
    return !strcmp(source, "jellyfin") || !strcmp(source, "plex") || !strcmp(source, "emby");
}

static cJSON *media_status(const char *source)
{
    if (!strcmp(source, "plex")) return plex_status(S.plex);
    return !strcmp(source, "emby") ? emby_status(S.emby) : jellyfin_status(S.jellyfin);
}

static void on_media_items(Loop *loop, cJSON *items, const char *err, void *ctx)
{
    (void)loop;
    Media *w = ctx;
    if (err && !items) log_msg("%s continue failed %s", w->source, err);
    kept_answer(shelf, w->source, w->number, items, err && items ? KEPT_LAST : !err);
    free(w);
}

static cJSON *media_answer(const char *source, cJSON *items) /* takes items */
{
    if (!cJSON_IsArray(items)) {
        cJSON_Delete(items);
        items = cJSON_CreateArray();
    }
    cJSON *it;
    cJSON_ArrayForEach(it, items) {
        shelf_proxy(it, "background", NULL);
        shelf_proxy(it, "thumbnail", NULL);
        shelf_proxy(it, "logo", NULL);
    }
    cJSON *o = cJSON_CreateObject(), *st = media_status(source);
    cJSON_AddStringToObject(o, "source", source);
    cJSON_AddBoolToObject(o, "connected", js_yes(js_get(st, "connected")));
    cJSON_AddItemToObject(o, "items", items);
    cJSON_Delete(st);
    return o;
}

void shelf_media(const char *source, ShelfCb cb, void *ctx) { get(source, cb, ctx); }

static void media_ask(const char *source, unsigned number)
{
    Media *w = calloc(1, sizeof *w);
    w->source = !strcmp(source, "plex") ? "plex" : !strcmp(source, "emby") ? "emby" : "jellyfin";
    w->number = number;
    int asked = w->source[0] == 'p'   ? plex_items(S.plex, on_media_items, w)
                : w->source[0] == 'e' ? emby_items(S.emby, 0, on_media_items, w)
                                      : jellyfin_items(S.jellyfin, 0, on_media_items, w);
    if (asked != 0) on_media_items(S.loop, NULL, NULL, w);
}

/* ------------------------------------------------------------------ Continue Watching */

/* Stremio's library and Trakt's paused playback, newest first (stremio.c merges the two), each title with what TMDB says
 * about it */
#define CONTINUE "continue"

typedef struct {
    cJSON *items;
    int waiting; /* titles whose details are on their way, and 1 while they're being asked for */
    int failures, whole;
    unsigned number;
} Continue;

typedef struct {
    Continue *list;
    cJSON *item;
} Details;

static void continue_done(Continue *w)
{
    if (--w->waiting) return;
    kept_answer(shelf, CONTINUE, w->number, w->items, w->whole);
    free(w);
}

static cJSON *continue_answer(cJSON *items) /* takes items */
{
    if (!cJSON_IsArray(items)) {
        cJSON_Delete(items);
        items = cJSON_CreateArray();
    }
    cJSON *it;
    cJSON_ArrayForEach(it, items) {
        shelf_proxy(it, "background", NULL);
        shelf_proxy(it, "thumbnail", NULL);
        shelf_proxy(it, "logo", NULL);
        shelf_proxy(it, "poster", NULL);
    }
    cJSON *o = accounts_status(), *trakt = cJSON_DetachItemFromObjectCaseSensitive(o, "trakt");
    int stremio = stremio_is_connected(S.stremio);
    cJSON_DeleteItemFromObjectCaseSensitive(o, "stremio");
    cJSON *all = cJSON_CreateObject();
    cJSON_AddStringToObject(all, "source", "stremio");
    cJSON_AddBoolToObject(all, "connected", stremio || js_yes(js_get(trakt, "connected")));
    cJSON_AddBoolToObject(all, "stremio", stremio);
    cJSON_AddItemToObject(all, "trakt", trakt);
    cJSON_AddItemToObject(all, "items", items);
    while (cJSON_GetArraySize(o)) { /* the others, for Settings -> Accounts */
        cJSON *a = cJSON_DetachItemFromArray(o, 0);
        cJSON_AddItemToObject(all, a->string, a);
    }
    cJSON_Delete(o);
    return all;
}

static void on_details(cJSON *details, void *ctx)
{
    Details d = *(Details *)ctx;
    free(ctx);
    while (cJSON_GetArraySize(details)) {
        cJSON *v = cJSON_DetachItemFromArray(details, 0);
        char *key = v->string;
        v->string = NULL;
        js_set(d.item, key, v);
        cJSON_free(key);
    }
    cJSON_Delete(details);
    continue_done(d.list);
}

static void on_titles(const cJSON *items, const char *error, void *ctx)
{
    Continue *w = ctx;
    cJSON *cfg = config_read(), *it;
    int details = strcmp(js_str(js_get(cfg, "prefs"), "topShelfDetails"), "off") != 0;
    cJSON_Delete(cfg);
    if (error && !items) log_msg("continue failed %s", error);
    if (items && stremio_failures(S.stremio) == w->failures) w->whole = error ? KEPT_LAST : 1;
    w->items = cJSON_IsArray(items) ? cJSON_Duplicate(items, 1) : cJSON_CreateArray();
    w->waiting = 1;
    if (details) {
        cJSON_ArrayForEach(it, w->items) {
            Details *d = calloc(1, sizeof *d);
            d->list = w;
            d->item = it;
            w->waiting++;
            tmdb_details_by_imdb(S.tmdb, js_str(it, "id"), js_str(it, "type"), on_details, d);
        }
    }
    continue_done(w);
}

void shelf_continue(ShelfCb cb, void *ctx) { get(CONTINUE, cb, ctx); }

static void continue_ask(unsigned number)
{
    Continue *w = calloc(1, sizeof *w);
    w->number = number;
    w->failures = stremio_failures(S.stremio);
    stremio_continue_watching(S.stremio, S.trakt, on_titles, w);
}

/* ------------------------------------------------------------------ every account's Continue Watching, as one */

/* What's behind the button beside the clock: the lists above, of the accounts signed in, last watched first. Nobody is asked
 * more than for the lists themselves. A server that takes its time doesn't hold back the others' titles: once there are some,
 * they're given after WATCHING_MS, and what comes later is the event "continue". */
#define WATCHING_MS 1200
#define WATCHING_MOST 24

typedef struct {
    int waiting; /* the lists on their way, and 1 while they're being asked for */
    int titles, answered, late, connected;
    unsigned turn;   /* whose it is: an answer is of one person's lists, or has none (people_turn) */
    char person[16]; /* their id, for the launcher */
    cJSON *lists[4]; /* in the order of WATCHING */
    LoopTimerId timer;
    ShelfCb cb;
    void *ctx;
} Watching;

typedef struct {
    Watching *all;
    int i;
} WatchingList;

static const char *const WATCHING[4] = { CONTINUE, "jellyfin", "plex", "emby" };

/* When it was last watched, to the second: every server says it in UTC, some with fractions. A next episode, which hasn't
 * been, has none: after the others, in its list's order. */
static int cmp_watched_desc(const void *a, const void *b)
{
    return strncmp(js_str(*(cJSON *const *)b, "lastWatched"), js_str(*(cJSON *const *)a, "lastWatched"), 19);
}

static cJSON *watching_title(const cJSON *it)
{
    static const char *const KEYS[] = { "id", "source", "type", "name", "season", "episode", "progress", "remainingMin" };
    cJSON *o = cJSON_CreateObject();
    for (size_t k = 0; k < sizeof KEYS / sizeof *KEYS; k++) {
        const cJSON *v = js_get(it, KEYS[k]);
        if (v) cJSON_AddItemToObject(o, KEYS[k], cJSON_Duplicate(v, 1));
    }
    const char *picture = js_str(it, "background");
    cJSON_AddStringToObject(o, "picture", *picture ? picture : js_str(it, "thumbnail"));
    shelf_proxy(o, "picture", NULL);
    return o;
}

static void watching_say(Watching *w)
{
    const cJSON **all = malloc(((size_t)w->titles + 1) * sizeof *all), *it;
    size_t n = 0;
    if (w->turn != people_turn())
        for (int i = 0; i < 4; i++) cJSON_Delete(w->lists[i]), w->lists[i] = NULL;
    for (int i = 0; i < 4; i++)
        cJSON_ArrayForEach(it, w->lists[i]) all[n++] = it;
    stable_sort(all, n, sizeof *all, cmp_watched_desc);
    cJSON *o = cJSON_CreateObject();
    cJSON_AddBoolToObject(o, "connected", w->connected);
    cJSON_AddStringToObject(o, "person", w->person);
    cJSON *items = cJSON_AddArrayToObject(o, "items");
    for (size_t i = 0; i < n && i < WATCHING_MOST; i++) cJSON_AddItemToArray(items, watching_title(all[i]));
    free(all);
    loop_timer_cancel(S.loop, w->timer);
    w->timer = 0;
    w->answered = 1;
    w->cb(o, w->ctx);
}

static void watching_step(Watching *w)
{
    if (!w->answered && (!w->waiting || (w->late && w->titles))) watching_say(w);
    if (w->waiting) return;
    for (int i = 0; i < 4; i++) cJSON_Delete(w->lists[i]);
    free(w);
}

static void on_watching_due(Loop *loop, void *ctx)
{
    (void)loop;
    Watching *w = ctx;
    w->timer = 0;
    w->late = 1;
    watching_step(w);
}

static void on_watching_list(cJSON *list, void *ctx)
{
    WatchingList l = *(WatchingList *)ctx;
    Watching *w = l.all;
    free(ctx);
    w->waiting--;
    if (w->answered) { /* (only one that's kept: the next question has it at once, and doesn't wait again) */
        cJSON *kept = cJSON_GetArraySize(list) ? kept_look(shelf, WATCHING[l.i]) : NULL;
        if (kept) emit("continue");
        cJSON_Delete(kept);
        cJSON_Delete(list);
    } else {
        w->lists[l.i] = list;
        w->titles += cJSON_GetArraySize(list);
    }
    watching_step(w);
}

void shelf_watching(ShelfCb cb, void *ctx)
{
    Watching *w = calloc(1, sizeof *w);
    cJSON *accounts = accounts_status();
    w->turn = people_turn();
    snprintf(w->person, sizeof w->person, "%s", js_str(js_get(accounts, "people"), "now"));
    w->cb = cb;
    w->ctx = ctx;
    w->waiting = 1;
    w->timer = loop_timer_add(S.loop, WATCHING_MS, 0, on_watching_due, w);
    for (int i = 0; i < 4; i++) {
        int on = js_yes(js_get(js_get(accounts, i ? WATCHING[i] : "stremio"), "connected")) ||
                 (!i && js_yes(js_get(js_get(accounts, "trakt"), "connected")));
        if (!on) continue;
        w->connected = 1;
        w->waiting++;
        WatchingList *l = calloc(1, sizeof *l);
        l->all = w;
        l->i = i;
        kept_get(shelf_kept(), WATCHING[i], on_watching_list, l);
    }
    cJSON_Delete(accounts);
    w->waiting--;
    watching_step(w);
}

/* ------------------------------------------------------------------ the lists kept */

static void on_kept(cJSON *answer, void *ctx) /* takes answer: NULL if there's none */
{
    Asked *a = ctx;
    a->cb(!strcmp(a->key, CONTINUE) ? continue_answer(answer) : !strncmp(a->key, "app:", 4) ? featured_answer(answer) : media_answer(a->key, answer), a->ctx);
    free(a->key);
    free(a);
}

static void kept_ask(const char *key, unsigned number, void *ctx)
{
    if (!strcmp(key, CONTINUE)) continue_ask(number);
    else if (!strncmp(key, "app:", 4)) featured_ask(key + 4, number);
    else media_ask(key, number);
}

static void add(cJSON *on, const cJSON *value) { cJSON_AddItemToArray(on, value ? cJSON_Duplicate(value, 1) : cJSON_CreateNull()); }

/* The accounts and settings a list is made with. A Trakt account is known by its client and by being signed in, as both its
 * tokens are renewed all the time; YouTube's second one stays for as long as the sign-in does. */
static void kept_whose(const char *key, char sha1[41], void *ctx)
{
    cJSON *cfg = config_read(), *on = cJSON_CreateArray();
    cJSON_AddItemToArray(on, cJSON_CreateString(lang_tag()));
    if (shelf_is_media(key)) {
        add(on, js_get(cfg, key));
    } else {
        add(on, js_get(cfg, "tmdbKey"));
        add(on, js_get(cfg, "tmdbRegion"));
        add(on, js_get(js_get(cfg, "prefs"), "topShelfDetails"));
    }
    if (!strcmp(key, CONTINUE)) {
        add(on, js_get(cfg, "stremioAuthKey"));
        add(on, js_get(cfg, "traktClientId"));
        cJSON_AddItemToArray(on, cJSON_CreateBool(*js_str(cfg, "traktAccess") != 0));
    } else if (!strncmp(key, "app:", 4)) {
        int details, own, has_art;
        const char *title = apps_title(S.apps, key + 4);
        featured_settings(key + 4, cfg, &details, &own, &has_art);
        cJSON_AddItemToArray(on, cJSON_CreateNumber(own * 2 + has_art));
        cJSON_AddItemToArray(on, cJSON_CreateString(title ? title : ""));
        add(on, js_get(cfg, "youtubeClientId"));
        add(on, js_get(cfg, "youtubeRefresh"));
        cJSON_AddItemToArray(on, cJSON_CreateBool(*js_str(cfg, "youtubeAccess") != 0));
    }
    char *text = cJSON_PrintUnformatted(on);
    sha1_hex(text ? text : "", text ? strlen(text) : 0, sha1);
    free(text);
    cJSON_Delete(on);
    cJSON_Delete(cfg);
}

static void kept_changed(const char *key, void *ctx) { emit(!strncmp(key, "app:", 4) ? "featured" : "continue"); }

/* A person's file: the first one's is the one there was before anyone else. NULL: kept.c's own */
static const char *person_file(const char *id, char *path, size_t cap)
{
    const char *dir = config_dir_path();
    if (!strcmp(id, PEOPLE_FIRST) || !dir) return NULL;
    return snprintf(path, cap, "%s/top-shelf-%s", dir, id) < (int)cap ? path : NULL;
}

static const char *now_file(char *path, size_t cap)
{
    cJSON *cfg = config_read();
    const char *file = person_file(people_now(cfg), path, cap);
    cJSON_Delete(cfg);
    return file;
}

static Kept *shelf_kept(void)
{
    char path[1100];
    if (!shelf) shelf = kept_new(&(KeptOpts){ .loop = S.loop, .file = now_file(path, sizeof path), .work = S.work, .ask = kept_ask, .whose = kept_whose, .changed = kept_changed,
                                              /* (the tests don't wait a minute) */
                                              .write_ms = env_int("HOMEPLUS_LISTS_WRITE_MS", 0),
                                              .retry_ms = env_int("HOMEPLUS_LISTS_RETRY_MS", 0),
                                              .starting_ms = env_int("HOMEPLUS_LISTS_STARTING_MS", 0) });
    return shelf;
}

cJSON *shelf_title(const char *source, const char *id)
{
    cJSON *list = kept_look(shelf_kept(), shelf_is_media(source) ? source : CONTINUE), *it, *title = NULL;
    cJSON_ArrayForEach(it, list) {
        if (strcmp(js_str(it, "id"), id)) continue;
        title = cJSON_DetachItemViaPointer(list, it);
        break;
    }
    cJSON_Delete(list);
    return title;
}

void shelf_person(void)
{
    char path[1100];
    if (shelf) kept_move(shelf, now_file(path, sizeof path));
}

void shelf_person_gone(const char *id)
{
    char path[1100];
    const char *file = person_file(id, path, sizeof path);
    if (!file && snprintf(path, sizeof path, "%s/top-shelf", config_dir_path()) < (int)sizeof path) file = path;
    if (file) kept_drop(shelf_kept(), file);
}

void shelf_again(void) { kept_again(shelf_kept(), "app:"); }
void shelf_forget(void) { kept_forget(shelf_kept()); }

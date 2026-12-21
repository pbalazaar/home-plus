/* What the Top Shelf shows: what's on an app, and Continue Watching. Each picture's address goes through the service
 * (/img/): the launcher does no TLS, and a media server's address has its token. */
#include "state.h"

#include "js.h"
#include "util.h"

#include <stdlib.h>
#include <string.h>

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
    int details, own, has_art;
    ShelfCb cb;
    void *ctx;
} Featured;

static void featured_done(cJSON *f, void *ctx)
{
    Featured *w = ctx;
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
    w->cb(o, w->ctx);
    free(w->id);
    free(w);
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
    if (f) featured_done(f, w);
    else if (w->own) recommendations_featured(S.recommendations, w->id, apps_title(S.apps, w->id), w->details, on_recommendations, w);
    else on_recommendations(NULL, w);
}

static void featured(Featured *w)
{
    cJSON *cfg = config_read();
    const cJSON *prefs = js_get(cfg, "prefs"), *hidden = js_get(prefs, "hiddenRecommendations"), *id;
    /* an app with no artwork of its own: what's trending, unless there's a wallpaper to show behind it instead
     * (Settings -> Display & OLED -> Apps Without Artwork says which) */
    w->has_art = apps_has_art(S.apps, w->id) ||
                 (wallpaper_is_set(S.wallpaper) && strcmp(js_str(prefs, "appsWithoutArtwork"), "trending") != 0);
    w->details = strcmp(js_str(prefs, "topShelfDetails"), "off") != 0;
    w->own = 1;
    if (cJSON_IsArray(hidden)) {
        cJSON_ArrayForEach(id, hidden) {
            if (cJSON_IsString(id) && !strcmp(id->valuestring, w->id)) w->own = 0;
        }
    }
    cJSON_Delete(cfg);
    youtube_featured(S.youtube, w->id, on_subscriptions, w);
}

static void on_featured_apps(int err, const cJSON *result, const LangProblem *prob, void *ctx)
{
    featured(ctx);
}

void shelf_featured(const char *app_id, ShelfCb cb, void *ctx)
{
    Featured *w = calloc(1, sizeof *w);
    w->id = strdup(app_id);
    w->cb = cb;
    w->ctx = ctx;
    if (apps_title(S.apps, app_id)) featured(w);
    else apps_list(S.apps, on_featured_apps, w);
}

/* ------------------------------------------------------------------ a media server's row, in its own app's Top Shelf */

typedef struct {
    const char *source;
    ShelfCb cb;
    void *ctx;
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
    if (err) log_msg("%s continue failed %s", w->source, err);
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
    cJSON *o = cJSON_CreateObject(), *st = media_status(w->source);
    cJSON_AddStringToObject(o, "source", w->source);
    cJSON_AddBoolToObject(o, "connected", js_yes(js_get(st, "connected")));
    cJSON_AddItemToObject(o, "items", items);
    cJSON_Delete(st);
    w->cb(o, w->ctx);
    free(w);
}

void shelf_media(const char *source, ShelfCb cb, void *ctx)
{
    Media *w = calloc(1, sizeof *w);
    w->source = !strcmp(source, "plex") ? "plex" : !strcmp(source, "emby") ? "emby" : "jellyfin";
    w->cb = cb;
    w->ctx = ctx;
    int asked = w->source[0] == 'p'   ? plex_items(S.plex, on_media_items, w)
                : w->source[0] == 'e' ? emby_items(S.emby, 0, on_media_items, w)
                                      : jellyfin_items(S.jellyfin, 0, on_media_items, w);
    if (asked != 0) on_media_items(S.loop, NULL, NULL, w);
}

/* ------------------------------------------------------------------ Continue Watching */

/* Stremio's library and Trakt's paused playback, newest first (stremio.c merges the two), each title with what TMDB says
 * about it */
typedef struct {
    cJSON *items;
    int waiting; /* titles whose details are on their way, and 1 while they're being asked for */
    ShelfCb cb;
    void *ctx;
} Continue;

typedef struct {
    Continue *list;
    cJSON *item;
} Details;

static void continue_done(Continue *w)
{
    if (--w->waiting) return;
    cJSON *it;
    cJSON_ArrayForEach(it, w->items) {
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
    cJSON_AddItemToObject(all, "items", w->items);
    while (cJSON_GetArraySize(o)) { /* the others, for Settings -> Accounts */
        cJSON *a = cJSON_DetachItemFromArray(o, 0);
        cJSON_AddItemToObject(all, a->string, a);
    }
    cJSON_Delete(o);
    w->cb(all, w->ctx);
    free(w);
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
    if (error) log_msg("continue failed %s", error);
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

void shelf_continue(ShelfCb cb, void *ctx)
{
    Continue *w = calloc(1, sizeof *w);
    w->cb = cb;
    w->ctx = ctx;
    stremio_continue_watching(S.stremio, S.trakt, on_titles, w);
}

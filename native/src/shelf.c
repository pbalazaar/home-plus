/* Home+ native: the Top Shelf: an app's pictures, and the carousel of Continue Watching or popular titles. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "home.h"

/* Larger tiles and app names leave less room for a full synopsis. */
/* SHELF_FOOT: the dock's top, or the inputs' row's when it's on (inputs.c) */
#define FEATURED_SHIFT (SHELF_FOOT < 750 ? 36 : 0)
#define FEATURED_TITLE_Y (170 - FEATURED_SHIFT)
#define FEATURED_META_Y (375 - FEATURED_SHIFT)
#define FEATURED_OVERVIEW_Y (425 - FEATURED_SHIFT)
/* The carousel footer belongs to the dock, independent of each card's
 * artwork, metadata, synopsis length and whether the hints are visible. */
#define RAIL_DOTS_Y (SHELF_FOOT - 56)
#define RAIL_HINT_Y (RAIL_DOTS_Y - 56)
#define RAIL_PROGRESS_Y (RAIL_HINT_Y - 20)
#define OVERVIEW_MAX_CHARS 250 /* cap long synopses in Full mode so they read cleanly with an ellipsis */
#define TITLE_PX 66
#define TITLE_LONG_PX 56 /* a title too long for a line (a video's): two lines, a size down */
#define SHELF_DETAIL_ALPHA 230 /* readable over bright artwork without a text panel */
#define PLAYS_HINT TN("Left and right for more  \xC2\xB7  OK plays  \xC2\xB7  Hold OK for options")

static int rail_has_details(const RailItem *it)
{
    return it->genre[0] || it->rating > 0 || it->overview[0];
}

static int rail_enriched(const RailItem *it)
{
    return S.shelf_details != SHELF_DETAILS_OFF &&
           (S.rail_source == SRC_FEATURED || S.rail_source == SRC_STREMIO) && rail_has_details(it);
}

static int pic_eq(Pic a, Pic b) { return a.kind == b.kind && (a.kind == PIC_NONE || a.i == b.i); }

/* a layer lets go of its picture (a held one is freed) */
static void pic_drop(Pic *p)
{
    if (p->kind == PIC_HELD) tex_free(&S.pic_held[p->i]);
    *p = (Pic){ PIC_NONE, 0 };
}

/* The owner of layer p's picture is about to free it (*tex): the layer holds it instead,
 * in the slot the other layer isn't using, until something covers it. */
void pic_hold(Pic *p, Tex **tex)
{
    Pic *o = p == &S.pic_top ? &S.pic_under : &S.pic_top;
    int s = o->kind == PIC_HELD && o->i == 0;
    tex_free(&S.pic_held[s]);
    if (tex && *tex) {
        S.pic_held[s] = *tex;
        *tex = NULL;
        *p = (Pic){ PIC_HELD, s };
    } else {
        *p = (Pic){ PIC_NONE, 0 };
    }
}

/* the carousel title i's picture is on show (or fading in or out) */
int pic_rail(int i)
{
    return (S.pic_under.kind == PIC_RAIL && S.pic_under.i == i) || (S.pic_top.kind == PIC_RAIL && S.pic_top.i == i);
}

/* a title's text textures go (its pictures stay) */
static void rail_texts_free(RailItem *it)
{
    tex_free(&it->title_tex); tex_free(&it->title2_tex); tex_free(&it->meta_tex); tex_free(&it->resume_tex);
    for (int l = 0; l < OVERVIEW_LINES; l++) tex_free(&it->overview_tex[l]);
}

/* the big title and details, made only for the card on show */
static void ensure_rail_texts(RailItem *it)
{
    int layout = (S.large_text << 12) | (SHELF_FOOT & 0xfff);
    if (it->texts_made == layout) return; /* a name that renders to nothing is cached too */
    /* Extra Large keeps episode/time left ahead of optional genre, rating and synopsis. */
    int enriched = S.large_text < 2 && rail_enriched(it);
    /* Streaming titles lead with type, genre, year and rating; a paused title
     * keeps its episode and time left on a separate line below the synopsis. */
    char meta[320] = "";
    if (enriched && S.rail_source == SRC_STREMIO && !strcmp(it->type, "series"))
        text_fmt(meta, sizeof meta, T("Series"));
    else if (enriched && S.rail_source == SRC_STREMIO && !strcmp(it->type, "movie"))
        text_fmt(meta, sizeof meta, T("Movie"));
    else if (!strcmp(it->type, "series") && it->season)
        text_fmt(meta, sizeof meta, T("Season %d  \xC2\xB7  Episode %d"), it->season, it->episode);
    else if (it->episode)
        text_fmt(meta, sizeof meta, T("Episode %d"), it->episode);
    else if (!strcmp(it->type, "movie"))
        text_fmt(meta, sizeof meta, T("Movie"));
    else if (!strcmp(it->type, "series"))
        text_fmt(meta, sizeof meta, T("Series"));
    if (enriched && it->genre[0]) {
        if (meta[0]) append(meta, sizeof meta, "  \xC2\xB7  ");
        append(meta, sizeof meta, it->genre);
    }
    if (it->year) { /* popular titles: "Series · 2026" */
        char yr[24];
        snprintf(yr, sizeof yr, "%s%d", meta[0] ? "  \xC2\xB7  " : "", it->year);
        append(meta, sizeof meta, yr);
    }
    if (enriched && it->rating > 0) {
        char rated[48];
        snprintf(rated, sizeof rated, "%sTMDB %.1f/10", meta[0] ? "  \xC2\xB7  " : "", it->rating);
        append(meta, sizeof meta, rated);
    }
    if (it->note[0]) { /* a video from your subscriptions: "Channel  ·  13 min  ·  3 hours ago" */
        if (meta[0]) append(meta, sizeof meta, "  \xC2\xB7  ");
        append(meta, sizeof meta, it->note);
    }
    char resume[240] = "";
    if (enriched && S.rail_source == SRC_STREMIO && it->episode) {
        if (it->season)
            text_fmt(resume, sizeof resume, T("Season %d  \xC2\xB7  Episode %d"), it->season, it->episode);
        else text_fmt(resume, sizeof resume, T("Episode %d"), it->episode);
    }
    if (it->remaining) {
        char left[96];
        text_fmt(left, sizeof left, T("%d min left"), it->remaining);
        if (enriched && S.rail_source == SRC_STREMIO) {
            if (resume[0]) append(resume, sizeof resume, "  \xC2\xB7  ");
            append(resume, sizeof resume, left);
        } else {
            if (meta[0]) append(meta, sizeof meta, "  \xC2\xB7  ");
            append(meta, sizeof meta, left);
        }
    }
    rail_texts_free(it);
    int title_px = S.large_text ? 80 + S.large_text * 10 : TITLE_PX;
    int wrap_px = TITLE_LONG_PX + S.large_text * 8;
    if (text_width(S.f_bold, title_px, it->name) <= RAIL_TEXT_MAX_W) {
        it->title_tex = text_render(S.f_bold, title_px, it->name, RAIL_TEXT_MAX_W, &it->tw, &it->th);
    } else {
        char line[sizeof it->name]; /* (the synopsis and a long title: lines in the left half of the screen) */
        const char *next = text_wrap(S.f_bold, wrap_px, RAIL_TEXT_MAX_W, it->name, line, sizeof line, 0);
        it->title_tex = text_render(S.f_bold, wrap_px, line, RAIL_TEXT_MAX_W, &it->tw, &it->th);
        if (*next) {
            text_wrap(S.f_bold, wrap_px, RAIL_TEXT_MAX_W, next, line, sizeof line, 1);
            it->title2_tex = text_render(S.f_bold, wrap_px, line, RAIL_TEXT_MAX_W, &it->t2w, &it->t2h);
        }
    }
    it->meta_tex = text_render(S.f_medium, S.large_text ? 32 + S.large_text * 6 : 27, meta, RAIL_TEXT_MAX_W, &it->mw, &it->mh);
    if (resume[0]) it->resume_tex = text_render(S.f_medium, HINT_PX, resume, RAIL_TEXT_MAX_W, &it->rw, &it->rh);
    if (S.large_text < 2 && S.shelf_details == SHELF_DETAILS_FULL && it->overview[0]) {
        char capped[sizeof it->overview];
        text_truncate_chars(it->overview, capped, sizeof capped, OVERVIEW_MAX_CHARS);
        char line[256]; /* (a line of Chinese, three bytes a character) */
        const char *next = capped;
        int end = RAIL_PROGRESS_Y - (resume[0] ? it->rh + 14 : 0) - 8;
        int room = end - FEATURED_OVERVIEW_Y;
        int lines = room / 39; /* 26 px Inter plus its line gap */
        if (lines > OVERVIEW_LINES) lines = OVERVIEW_LINES;
        for (int l = 0; l < lines && *next; l++) {
            next = text_wrap(S.f_medium, HINT_PX, RAIL_TEXT_MAX_W, next, line, sizeof line, l == lines - 1);
            it->overview_tex[l] = text_render(S.f_medium, HINT_PX, line, RAIL_TEXT_MAX_W, &it->ow[l], &it->oh[l]);
            room -= it->oh[l] + 3;
            if (room < 0) { /* Taller fallback glyphs. Rewrap with an ellipsis. */
                tex_free(&it->overview_tex[l]);
                if (l) {
                    next = capped;
                    for (int j = 0; j < l; j++)
                        next = text_wrap(S.f_medium, HINT_PX, RAIL_TEXT_MAX_W, next, line, sizeof line, j == l-1);
                    tex_free(&it->overview_tex[l-1]);
                    it->overview_tex[l-1] = text_render(S.f_medium, HINT_PX, line, RAIL_TEXT_MAX_W, &it->ow[l-1], &it->oh[l-1]);
                }
                break;
            }
        }
    }
    it->texts_made = layout;
}

/* Shows title i in the Top Shelf carousel. */
void rail_focus(int i)
{
    S.rail_index = S.nrail <= 0 || i < 0 ? 0 : i >= S.nrail ? S.nrail - 1 : i;
}

/* The app whose Top Shelf is on show: the focused top-row app, or below the dock
 * the last one focused (its picture stays behind the grid). */
App *shelf_app(void) { return item_app(S.focus < COLS ? S.focus : S.shelf_cur); }

/* Whose carousel the Top Shelf wants: a media app's Continue Watching, or a
 * streaming app's popular titles. */
int want_source(void)
{
    App *a = shelf_app();
    int src = media_source(a);
    return src ? src : a && a->feat == 2 ? SRC_FEATURED : SRC_NONE;
}

/* the carousel holds app a's titles */
int rail_for(const App *a)
{
    if (!a || S.nrail <= 0) return 0;
    int src = media_source(a);
    if (src) return src == S.rail_source;
    return S.rail_source == SRC_FEATURED && !strcmp(S.rail_app, a->id);
}

/* asks the service whether app a is a streaming service, and what's popular on it */
void featured_request(App *a)
{
    char path[ID_LEN + 32];
    snprintf(path, sizeof path, "/api/featured?app=%s", a->id);
    if (!a->feat) a->feat = 1;
    a->feat_refresh = 0;
    S.feat_req = (int)(a - S.apps);
    net_get_json(path, TAG_FEATURED, S.feat_req, S.generation);
}

void rail_request(int src)
{
    if (src <= SRC_NONE || src >= SRC_COUNT) return; /* (an app's popular titles, SRC_FEATURED, are featured_request()'s) */
    char path[64];
    snprintf(path, sizeof path, "/api/continue?source=%s", SRC_ID[src]);
    S.rail_req = src;
    net_get_json(path, TAG_STREMIO, src, 0);
}

/* Empties the carousel (its source signed out), its pictures and texts with it: a picture
 * on show is held until something covers it, as when its title leaves. */
void rail_clear(void)
{
    for (int l = 0; l < 2; l++) {
        Pic *p = l ? &S.pic_top : &S.pic_under;
        if (p->kind == PIC_RAIL) pic_hold(p, p->i < S.nrail ? &S.rail[p->i].bg_tex : NULL);
    }
    for (int i = 0; i < S.nrail; i++) {
        RailItem *it = &S.rail[i];
        tex_free(&it->bg_tex); tex_free(&it->logo_tex);
        rail_texts_free(it);
    }
    S.nrail = 0;
    net_drop(TAG_RAIL_BG, -1, S.rail_generation);
    net_drop(TAG_RAIL_LOGO, -1, S.rail_generation);
    S.rail_generation++; /* pictures on the way are for titles gone */
}

/* its titles' texts go, made again as they're next drawn (their pictures stay) */
static void rail_texts_again(void)
{
    for (int i = 0; i < S.nrail; i++) {
        RailItem *it = &S.rail[i];
        rail_texts_free(it);
        it->texts_made = 0;
    }
}

/* A setting change redraws only the text. Pictures and the current carousel stay in place. */
void shelf_set_details(int mode)
{
    if (mode == S.shelf_details) return;
    S.shelf_details = mode;
    rail_texts_again();
}

/* Another language: what the Top Shelf says goes. Its titles' lines are made again as they're drawn, and its heading
 * and hints with its titles, asked for again in that language (language.c), even if they're as they were. */
void shelf_language(void)
{
    rail_texts_again();
    tex_free(&S.rail_plays);
    for (int s = 0; s < SRC_COUNT; s++) tex_free(&S.connect_tex[s]);
    S.rail_says[0] = 0;
}

/* what OK opens from a carousel: the app, or the title or the video on show, in it (each a sentence of its own) */
enum { OPENS_APP, OPENS_TITLE, OPENS_VIDEO };

/* Preserve the source text to rasterize the heading at the selected size,
 * even when a change to Accessibility didn't reload the carousel. */
static char rail_heading[sizeof S.rail_says];
static int heading_size;

static void render_heading(void)
{
    heading_size = S.large_text;
    int px = heading_size ? 28 + 5 * heading_size : HEADING_PX;
    tex_free(&S.heading_tex);
    S.heading_tex = text_render(S.f_semi, px, rail_heading, RAIL_TEXT_MAX_W, &S.hw, &S.hh);
}

/* Puts titles (a JSON array) in the Top Shelf carousel: source src's, and for
 * popular titles app's, under a heading. OK opens the app called opens, or what's on show in it. */
static void rail_fill(cJSON *arr, int src, const char *app, const char *heading, const char *opens, int what)
{
    char says[sizeof S.rail_says];
    snprintf(says, sizeof says, "%s\n%s\n%d", heading, opens, what);
    /* another carousel, or another kind for the same app (its own recommendations hidden, TMDB's instead): its
     * heading, from its first title */
    if (src != S.rail_source || strcmp(app, S.rail_app) || strcmp(says, S.rail_says)) {
        char hint[ID_LEN + 240];
        snprintf(S.rail_says, sizeof S.rail_says, "%s", says);
        snprintf(rail_heading, sizeof rail_heading, "%s", heading);
        render_heading();
        if (what == OPENS_TITLE) text_fmt(hint, sizeof hint, T("OK opens this title in %s"), opens);
        else if (what == OPENS_VIDEO) text_fmt(hint, sizeof hint, T("OK opens this video in %s"), opens);
        else text_fmt(hint, sizeof hint, T("OK opens %s"), opens);
        tex_free(&S.rail_hint);
        S.rail_hint = text_render(S.f_medium, HINT_PX, hint, RAIL_TEXT_MAX_W, &S.rail_hint_w, &S.rail_hint_h);
        /* while you step through them, OK is on the title: Jellyfin's can be played (and Stremio Origin's:
         * browse_hint) */
        if (src == SRC_JELLYFIN) text_fmt(hint, sizeof hint, "%s", T(PLAYS_HINT));
        else if (what == OPENS_TITLE) text_fmt(hint, sizeof hint, T("Left and right for more  \xC2\xB7  OK opens this title in %s"), opens);
        else if (what == OPENS_VIDEO) text_fmt(hint, sizeof hint, T("Left and right for more  \xC2\xB7  OK opens this video in %s"), opens);
        else text_fmt(hint, sizeof hint, T("Left and right for more  \xC2\xB7  OK opens %s"), opens);
        tex_free(&S.rail_browse);
        S.rail_browse = text_render(S.f_medium, HINT_PX, hint, RAIL_TEXT_MAX_W, &S.rail_browse_w, &S.rail_browse_h);
        S.rail_source = src;
        snprintf(S.rail_app, sizeof S.rail_app, "%s", app);
        S.rail_sig[0] = 0;
        S.rail_index = 0;
        S.rail_next = 0;
    }
    cJSON *v;
    char sig[2048] = "";
    cJSON_ArrayForEach(v, arr) {
        unsigned hash = 2166136261u;
        for (const unsigned char *p = (const unsigned char *)jstr(v, "name"); *p; p++) hash = (hash ^ *p) * 16777619u;
        hash = (hash ^ 255u) * 16777619u;
        for (const unsigned char *p = (const unsigned char *)jstr(v, "genre"); *p; p++) hash = (hash ^ *p) * 16777619u;
        hash = (hash ^ 255u) * 16777619u;
        for (const unsigned char *p = (const unsigned char *)jstr(v, "overview"); *p; p++) hash = (hash ^ *p) * 16777619u;
        hash = (hash ^ 255u) * 16777619u;
        for (const unsigned char *p = (const unsigned char *)jstr(v, "note"); *p; p++) hash = (hash ^ *p) * 16777619u;
        char part[120];
        snprintf(part, sizeof part, "%s:%.3f:%.1f:%d:%d:%d:%d:%08x,", jstr(v, "id"), jnum(v, "progress"), jnum(v, "rating"),
                 (int)jnum(v, "season"), (int)jnum(v, "episode"), (int)jnum(v, "remainingMin"), (int)jnum(v, "year"), hash);
        append(sig, sizeof sig, part);
    }
    if (sig[0] && !strcmp(sig, S.rail_sig) && S.nrail) return;
    int same = S.rail_sig[0] != 0; /* a refresh of the same carousel: stay on the same title */
    snprintf(S.rail_sig, sizeof S.rail_sig, "%s", sig);

    static RailItem old[MAX_RAIL]; /* its pictures and texts move over to the titles that stay */
    int nold = S.nrail;
    char keep[64] = "";
    if (same && S.rail_index < nold) snprintf(keep, sizeof keep, "%s", S.rail[S.rail_index].id);
    memcpy(old, S.rail, sizeof old);
    memset(S.rail, 0, sizeof S.rail);
    S.nrail = 0;
    net_drop(TAG_RAIL_BG, -1, S.rail_generation); /* pictures not yet on the way are for the old order */
    net_drop(TAG_RAIL_LOGO, -1, S.rail_generation);
    S.rail_generation++; /* and the ones on the way are ignored */
    cJSON_ArrayForEach(v, arr) {
        if (S.nrail >= MAX_RAIL) break;
        RailItem *it = &S.rail[S.nrail++];
        snprintf(it->id, sizeof it->id, "%s", jstr(v, "id"));
        snprintf(it->type, sizeof it->type, "%s", jstr(v, "type"));
        text_fmt(it->name, sizeof it->name, "%s", jstr(v, "name"));
        text_fmt(it->genre, sizeof it->genre, "%s", jstr(v, "genre"));
        text_fmt(it->overview, sizeof it->overview, "%s", jstr(v, "overview"));
        text_fmt(it->note, sizeof it->note, "%s", jstr(v, "note"));
        const char *bg = jstr(v, "background");
        snprintf(it->bg, sizeof it->bg, "%s", bg[0] ? bg : jstr(v, "thumbnail"));
        snprintf(it->logo, sizeof it->logo, "%s", jstr(v, "logo"));
        it->progress = (float)jnum(v, "progress");
        it->rating = (float)jnum(v, "rating");
        it->season = (int)jnum(v, "season");
        it->episode = (int)jnum(v, "episode");
        it->remaining = (int)jnum(v, "remainingMin");
        it->year = (int)jnum(v, "year");
    }
    int at = S.rail_index, moved[MAX_RAIL], pic_to[MAX_RAIL]; /* where each old title went, and its picture */
    for (int k = 0; k < nold; k++) moved[k] = pic_to[k] = -1;
    for (int i = 0; i < S.nrail; i++) {
        RailItem *it = &S.rail[i];
        for (int k = 0; k < nold; k++) {
            RailItem *o = &old[k];
            if (strcmp(o->id, it->id)) continue;
            moved[k] = i;
            if (strcmp(o->bg, it->bg) || strcmp(o->logo, it->logo)) break;
            if (o->bg_state == 2) it->bg_tex = o->bg_tex, it->bg_state = 2, o->bg_tex = NULL, pic_to[k] = i;
            if (o->logo_state == 2) it->logo_tex = o->logo_tex, it->logo_state = 2, it->lw = o->lw, it->lh = o->lh, o->logo_tex = NULL;
            if (it->progress == o->progress && it->remaining == o->remaining && it->rating == o->rating &&
                it->season == o->season && it->episode == o->episode &&
                it->year == o->year && !strcmp(it->name, o->name) && !strcmp(it->type, o->type) &&
                !strcmp(it->genre, o->genre) && !strcmp(it->overview, o->overview) && !strcmp(it->note, o->note)) {
                it->title_tex = o->title_tex, it->tw = o->tw, it->th = o->th, o->title_tex = NULL;
                it->title2_tex = o->title2_tex, it->t2w = o->t2w, it->t2h = o->t2h, o->title2_tex = NULL;
                it->meta_tex = o->meta_tex, it->mw = o->mw, it->mh = o->mh, o->meta_tex = NULL;
                it->resume_tex = o->resume_tex, it->rw = o->rw, it->rh = o->rh, o->resume_tex = NULL;
                for (int l = 0; l < OVERVIEW_LINES; l++) {
                    it->overview_tex[l] = o->overview_tex[l]; o->overview_tex[l] = NULL;
                    it->ow[l] = o->ow[l]; it->oh[l] = o->oh[l];
                }
                it->texts_made = o->texts_made;
            }
            break;
        }
        if (keep[0] && !strcmp(it->id, keep)) at = i;
    }
    /* what's on show stays: the pages follow their titles (-2: it left), and a picture
     * whose title left is held until something covers it */
    for (int l = 0; l < 2; l++) {
        Pic *p = l ? &S.pic_top : &S.pic_under;
        if (p->kind != PIC_RAIL) continue;
        if (p->i < nold && pic_to[p->i] >= 0) p->i = pic_to[p->i];
        else pic_hold(p, p->i < nold ? &old[p->i].bg_tex : NULL);
    }
    if (S.page_rail >= 0) S.page_rail = S.page_rail < nold && moved[S.page_rail] >= 0 ? moved[S.page_rail] : -2;
    if (S.prev_rail >= 0) S.prev_rail = S.prev_rail < nold && moved[S.prev_rail] >= 0 ? moved[S.prev_rail] : -2;
    for (int k = 0; k < nold; k++) {
        RailItem *o = &old[k];
        tex_free(&o->bg_tex); tex_free(&o->logo_tex);
        rail_texts_free(o);
    }
    rail_focus(at < S.nrail ? at : S.nrail - 1);
    if (!S.nrail && S.zone == ZONE_RAIL) S.zone = ZONE_GRID;
}

void parse_continue(const char *json, int src)
{
    cJSON *o = cJSON_Parse(json);
    if (src == S.rail_req) S.rail_req = SRC_NONE;
    if (!o) return;
    int connected = cJSON_IsTrue(cJSON_GetObjectItem(o, "connected"));
    S.src_connected[src] = connected;
    if (src == SRC_STREMIO) { /* this answer also carries every account's state, for Settings */
        S.rail_connected = connected;
        S.rail_stremio = cJSON_IsTrue(cJSON_GetObjectItem(o, "stremio"));
        cJSON *tr = cJSON_GetObjectItem(o, "trakt");
        S.trakt_configured = cJSON_IsTrue(cJSON_GetObjectItem(tr, "configured"));
        S.trakt_connected = cJSON_IsTrue(cJSON_GetObjectItem(tr, "connected"));
        S.src_connected[SRC_JELLYFIN] = cJSON_IsTrue(cJSON_GetObjectItem(cJSON_GetObjectItem(o, "jellyfin"), "connected"));
        S.src_connected[SRC_PLEX] = cJSON_IsTrue(cJSON_GetObjectItem(cJSON_GetObjectItem(o, "plex"), "connected"));
        S.src_connected[SRC_EMBY] = cJSON_IsTrue(cJSON_GetObjectItem(cJSON_GetObjectItem(o, "emby"), "connected"));
        cJSON *yt = cJSON_GetObjectItem(o, "youtube");
        S.youtube_configured = cJSON_IsTrue(cJSON_GetObjectItem(yt, "configured"));
        S.youtube_connected = cJSON_IsTrue(cJSON_GetObjectItem(yt, "connected"));
        S.origin_paired = cJSON_IsTrue(cJSON_GetObjectItem(cJSON_GetObjectItem(o, "stremioOrigin"), "paired"));
        int tmdb = cJSON_IsTrue(cJSON_GetObjectItem(cJSON_GetObjectItem(o, "tmdb"), "configured"));
        if (tmdb && !S.tmdb_configured) /* just set up: ask again about apps that had nothing */
            for (int i = 0; i < S.napps; i++) if (S.apps[i].feat == 3) S.apps[i].feat = 0;
        S.tmdb_configured = tmdb;
    }
    if (src != want_source()) { /* another app's carousel: not on show */
        cJSON_Delete(o);
        return;
    }
    char heading[200]; /* Continue Watching, and whose: names after a dot, so one text in any language */
    if (src == SRC_STREMIO)
        text_fmt(heading, sizeof heading, "%s%s%s", T("Continue Watching"), S.rail_stremio ? " \xC2\xB7 Stremio" : "",
                 S.trakt_connected ? " \xC2\xB7 Trakt" : "");
    else
        text_fmt(heading, sizeof heading, "%s \xC2\xB7 %s", T("Continue Watching"), SRC_NAME[src]);
    rail_fill(cJSON_GetObjectItem(o, "items"), src, "", heading, SRC_NAME[src], OPENS_APP);
    cJSON_Delete(o);
}

/* An app's own recommendations, YouTube's new videos from your subscriptions, or TMDB's popular/trending fallback. */
void parse_featured(const char *json, App *a)
{
    cJSON *o = cJSON_Parse(json);
    cJSON *arr = o ? cJSON_GetObjectItem(o, "items") : NULL;
    int n = cJSON_GetArraySize(arr), trending = o && !strcmp(jstr(o, "kind"), "trending");
    int recommended = o && !strcmp(jstr(o, "kind"), "recommendations");
    int subscriptions = o && !strcmp(jstr(o, "kind"), "subscriptions");
    a->feat = n > 0 ? 2 : 3;
    a->feat_recs = recommended && n > 0;
    a->feat_subs = subscriptions && n > 0;
    if (n == 0 && rail_for(a)) S.rail_source = SRC_NONE, rail_clear(); /* (asked again, and none now: its own page) */
    if (n > 0 && a == shelf_app()) {
        char heading[ID_LEN + 96], name[ID_LEN];
        short_title(a, name, sizeof name);
        if (trending) text_fmt(heading, sizeof heading, T("Trending Now"));
        else if (recommended) text_fmt(heading, sizeof heading, T("Recommended on %s"), name);
        else if (subscriptions) text_fmt(heading, sizeof heading, T("From Your Subscriptions"));
        else text_fmt(heading, sizeof heading, T("Popular on %s"), name);
        rail_fill(arr, SRC_FEATURED, a->id, heading, name, recommended ? OPENS_TITLE : subscriptions ? OPENS_VIDEO : OPENS_APP);
        S.rail_trending = trending;
    }
    cJSON_Delete(o);
}

/* Hold OK on an app, then Hide Recommendations: its own (the service's kind "recommendations") give way
 * in its Top Shelf to what Home+ shows for an app that publishes none (what's popular on it, or trending,
 * from TMDB), and Show Recommendations brings them back. The service keeps the list (prefs
 * hiddenRecommendations). The app's Top Shelf asks again once that's saved (TAG_RECS), not before: the
 * service could still answer with the old ones. */
int is_recs_hidden(const char *id)
{
    for (int i = 0; i < S.nrecs_hidden; i++) if (!strcmp(S.recs_hidden[i], id)) return 1;
    return 0;
}

void recs_parse(cJSON *prefs)
{
    cJSON *v;
    S.nrecs_hidden = 0;
    cJSON_ArrayForEach(v, cJSON_GetObjectItem(prefs, "hiddenRecommendations")) /* (none for a NULL prefs) */
        if (cJSON_IsString(v) && S.nrecs_hidden < MAX_APPS) snprintf(S.recs_hidden[S.nrecs_hidden++], ID_LEN, "%s", v->valuestring);
}

void recs_toggle(App *a)
{
    int at = -1;
    for (int i = 0; i < S.nrecs_hidden; i++) if (!strcmp(S.recs_hidden[i], a->id)) at = i;
    if (at >= 0) {
        memmove(&S.recs_hidden[at], &S.recs_hidden[at + 1], (size_t)(S.nrecs_hidden - at - 1) * ID_LEN);
        S.nrecs_hidden--;
    } else if (S.nrecs_hidden < MAX_APPS) {
        copy_id(S.recs_hidden[S.nrecs_hidden++], a->id);
    } else {
        return;
    }
    cJSON *o = cJSON_CreateObject(), *ids = cJSON_AddArrayToObject(o, "hiddenRecommendations");
    for (int i = 0; i < S.nrecs_hidden; i++) cJSON_AddItemToArray(ids, cJSON_CreateString(S.recs_hidden[i]));
    char *body = cJSON_PrintUnformatted(o);
    net_post("/api/prefs", body, TAG_RECS);
    free(body);
    cJSON_Delete(o);
    copy_id(S.recs_app, a->id);
    char name[ID_LEN], msg[ID_LEN + 120];
    short_title(a, name, sizeof name);
    if (at >= 0) text_fmt(msg, sizeof msg, T("%s\xE2\x80\x99s recommendations are back"), name);
    else text_fmt(msg, sizeof msg, T("%s\xE2\x80\x99s recommendations are hidden"), name);
    toast(msg, 3000);
}

/* ------------------------------------------------------------------ actions */

/* the focused top-row app's carousel is in the Top Shelf */
int rail_active(void)
{
    return S.focus < COLS && rail_for(item_app(S.focus));
}

/* app a's carousel is on the way: its Continue Watching, or what's popular on it */
int carousel_coming(const App *a)
{
    int src = media_source(a);
    if (src) return S.rail_req == src;
    return S.service_ok && (a->feat <= 1 || (a->feat == 2 && !rail_for(a)));
}

/* The wallpaper is the picture of the page (app a, rail): a has no artwork of its own (wall_for), and on a title's
 * page (rail >= 0) the title has no picture either, or it couldn't be had. A picture on its way is waited for:
 * the wallpaper doesn't show for a moment before it. */
static int page_wall(const App *a, int rail)
{
    if (!wall_for(a) || rail < -1) return 0;
    if (rail == -1) return 1;
    if (!rail_for(a)) return 0;
    return rail >= S.nrail || !S.rail[rail].bg[0] || S.rail[rail].bg_state >= 3;
}

/* The page on show, or the one the Top Shelf wants next, has the wallpaper for its picture: one of the two that
 * want it (wall_wanted). Not for an app whose carousel is still on its way: its own page may never show. */
int shelf_wants_wall(void)
{
    App *a = item_app(S.shelf_cur), *p = item_app(S.page_app);
    if (a && !carousel_coming(a) && page_wall(a, rail_for(a) ? S.rail_index : -1)) return 1;
    return p && page_wall(p, S.page_rail);
}

/* Whether the Top Shelf can show the page (item, rail) yet: a title once its picture and
 * logo are in (or failed, or it has none); an app's own page once no carousel is on the
 * way for it and its artwork isn't loading. A page whose picture is the wallpaper, once that's in (or failed). */
static int page_ready(int item, int rail)
{
    App *a = item_app(item);
    if (!a) return 1;
    int wall = page_wall(a, rail) && S.wall_state < 2;
    if (rail >= 0) return rail_ready(rail) && !wall;
    return !carousel_coming(a) && !(a->art[0] && a->art_state < 2) && !wall;
}

/* carousel title i's picture and logo are in (or failed, or it has none): it can be shown */
int rail_ready(int i)
{
    if (i < 0 || i >= S.nrail) return 0;
    const RailItem *r = &S.rail[i];
    return (r->bg_state >= 2 || !r->bg[0]) && (r->logo_state >= 2 || !r->logo[0]);
}

/* a page's picture: its title's, else its app's artwork, else the wallpaper if there's one, else the
 * app's glow (with its tile large on its own page; the glow alone behind a title). Once another carousel has
 * taken its place, the picture on show stays. */
static Pic page_pic(int item, int rail)
{
    App *a = item_app(item);
    int mine = a && rail_for(a);
    if (rail == -2 || (rail >= 0 && !mine)) return S.pic_top;
    if (rail >= 0 && rail < S.nrail && S.rail[rail].bg_tex) return (Pic){ PIC_RAIL, rail };
    if (!a) return (Pic){ PIC_NONE, 0 };
    if (page_wall(a, rail)) {
        if (S.wall_tex) return (Pic){ PIC_WALL, 0 };
        /* another picture was sent while the one before was on show (wall_set left it with the layer): it
         * stays until the next is in, with no glow in between */
        if (S.wall_state < 2 && S.pic_top.kind == PIC_HELD) return S.pic_top;
    }
    return (Pic){ a->art_tex ? PIC_ART : rail == -1 ? PIC_GLOW : PIC_COVER, (int)(a - S.apps) };
}

/* A title's picture couldn't be had: its server is asleep, or the TV has just come on and its network isn't up yet. Those that
 * couldn't are asked for again 2 s later, and twice as long after that each time (64 s at most) until one comes. */
void pics_wait(void)
{
    if (S.pics_again) return; /* (along with another's) */
    S.pics_again = (SDL_GetTicks() + (2000u << S.pics_tries)) | 1;
    if (S.pics_tries < 5) S.pics_tries++;
}

/* A picture to ask for: 1 (its state is now that it has been). One that couldn't be had stays so till it's in: what stands in
 * for it stays, and its page isn't waited for. */
static int pic_ask(const char *path, int *state, int again)
{
    if (!path[0] || (*state != 0 && !(*state == 4 && again))) return 0;
    *state = *state ? 5 : 1;
    return 1;
}

static int pic_asked(int state) { return state == 1 || state == 5; }

/* What the Top Shelf needs from the service: the carousel of the app it's for, and its pictures. On screen,
 * the selected title's first, then both of its neighbours, loaded ahead so turning or stepping through never
 * waits; and those still on show. The rest are let go (~8 MB each on this GPU), with their requests, waiting
 * or on their way. While hidden, only the page it comes back to (go_offscreen), so that's in when it's back:
 * its neighbours go too. */
void shelf_load(void)
{
    int again = !S.pics_again || (Sint32)(SDL_GetTicks() - S.pics_again) >= 0;
    if (again) S.pics_again = 0;
    if (wall_wanted()) wall_load();
    int want = want_source();
    if (want && want != SRC_FEATURED && want != S.rail_source && want != S.rail_req && S.service_ok) rail_request(want);
    App *sa = shelf_app();
    if (sa && !media_source(sa) && S.service_ok && S.feat_req < 0 &&
        (sa->feat_refresh || sa->feat == 0 || (sa->feat == 2 && !rail_for(sa))))
        featured_request(sa); /* a streaming service? (the service keeps its list) */
    if (rail_active()) {
        int nx = (S.rail_index + 1) % S.nrail, pv = (S.rail_index + S.nrail - 1) % S.nrail;
        int order[3] = { S.rail_index, nx, pv }, n = S.offscreen ? 1 : 3;
        RailItem *sel = &S.rail[S.rail_index];
        if (pic_asked(sel->logo_state)) net_bump(TAG_RAIL_LOGO, S.rail_index, S.rail_generation); /* asked for as a neighbour */
        if (pic_asked(sel->bg_state)) net_bump(TAG_RAIL_BG, S.rail_index, S.rail_generation);
        for (int k = 0; k < n; k++) {
            RailItem *it = &S.rail[order[k]];
            int prio = k ? PRIO_SOON : PRIO_NOW; /* (the selected title's, then its neighbours') */
            if (pic_ask(it->bg, &it->bg_state, again)) net_get_image(it->bg, TAG_RAIL_BG, order[k], S.rail_generation, 0, W, H, prio);
            if (pic_ask(it->logo, &it->logo_state, again)) net_get_image(it->logo, TAG_RAIL_LOGO, order[k], S.rail_generation, 0, 640, 240, prio);
        }
        for (int i = 0; i < S.nrail; i++) {
            int near = !S.offscreen && (i == nx || i == pv);
            if (i == S.rail_index || near || i == S.page_rail || i == S.prev_rail || pic_rail(i)) continue;
            RailItem *it = &S.rail[i];
            if (pic_asked(it->bg_state) && net_drop(TAG_RAIL_BG, i, S.rail_generation)) it->bg_state = 0;
            if (pic_asked(it->logo_state) && net_drop(TAG_RAIL_LOGO, i, S.rail_generation)) it->logo_state = 0;
            if (it->bg_tex) tex_free(&it->bg_tex), it->bg_state = 0;
            if (it->logo_tex) tex_free(&it->logo_tex), it->logo_state = 0;
            rail_texts_free(it);
            it->texts_made = 0;
        }
    } else {
        App *ca = item_app(S.shelf_cur);
        if (ca && ca->art[0] && ca->art_state == 0 && !rail_for(ca) && !carousel_coming(ca)) { /* its own page */
            ca->art_state = 1;
            net_get_image(ca->art, TAG_ART, S.items[S.shelf_cur], S.generation, 0, W, H, PRIO_NOW);
        }
    }
}

/* Back from another app (ready_home()): the Top Shelf shows the page it wants at once, without the wait or
 * the fade, once that page is ready; the page it left lets go of its picture. 1: it's on show. */
int shelf_jump(void)
{
    App *a = item_app(S.shelf_cur);
    int wi = S.shelf_cur, wr = a && rail_for(a) ? S.rail_index : -1;
    if (!page_ready(wi, wr)) return 0;
    Pic want = page_pic(wi, wr);
    if (!pic_eq(want, S.pic_top)) pic_drop(&S.pic_top);
    pic_drop(&S.pic_under);
    S.pic_top = want, S.pic_a = 1;
    S.want_app = S.page_app = wi, S.want_rail = S.page_rail = wr, S.want_at = SDL_GetTicks();
    S.prev_app = -1, S.prev_rail = -2, S.prev_vis = 0;
    S.page_step = 0, S.page_a = 1, S.page_leave = S.skel_a = 0;
    return 1;
}

/* 1: the Top Shelf shows the page it wants, with its own picture: nothing stands in for it; 2: and all of
 * that picture is in (perf.c, which times a return to the front) */
int shelf_complete(void)
{
    if (S.page_app != S.want_app || S.page_rail != S.want_rail || !page_ready(S.want_app, S.want_rail) || S.skel_a > 0.004f) return 0;
    return S.pic_a >= 1 && S.page_a > 0.996f && S.page_leave < 0.004f ? 2 : 1;
}

/* The Top Shelf's next page shows once it's ready, or after PAGE_WAIT_MS; meanwhile the
 * page on show stays and its text leaves. Its picture fades in over the one on show. */
void update_page(float dt, int *anim)
{
    App *a = item_app(S.shelf_cur);
    int wi = S.shelf_cur, wr = a && rail_for(a) ? S.rail_index : -1;
    Uint32 now = SDL_GetTicks();
    /* the wait starts over for another app, or another title (stepping through them),
     * not when the app's carousel comes in */
    if (wi != S.want_app || (wr >= 0 && S.want_rail >= 0 && wr != S.want_rail)) S.want_at = now;
    S.want_app = wi, S.want_rail = wr;
    int on = wi == S.page_app && wr == S.page_rail;
    if (!on && (page_ready(wi, wr) || now - S.want_at >= PAGE_WAIT_MS)) {
        S.page_step = wr >= 0 && S.page_rail >= 0 && wi == S.page_app; /* the next title, same carousel */
        S.prev_app = S.page_app, S.prev_rail = S.page_rail, S.prev_vis = 1 - S.page_leave;
        S.page_app = wi, S.page_rail = wr;
        S.page_a = S.page_leave = 0;
        on = 1;
    }
    approach(&S.page_leave, on ? 0 : 1, 10, dt, anim);
    approach(&S.page_a, 1, 9, dt, anim);
    /* a carousel's page that takes a while: placeholders stand in for its text */
    int slow = !on && now - S.want_at >= SKEL_MS && (wr >= 0 || (a && carousel_coming(a)));
    approach(&S.skel_a, slow ? 1 : 0, 8, dt, anim);
    if (S.skel_a > 0.004f && !S.reduce_motion) *anim = 1; /* their shimmer */
    Pic want = page_pic(S.page_app, S.page_rail);
    if (!pic_eq(want, S.pic_top)) {
        if (S.pic_a >= 0.5f) { /* mostly in: it's the one underneath now */
            pic_drop(&S.pic_under);
            S.pic_under = S.pic_top;
        } else {
            pic_drop(&S.pic_top);
        }
        S.pic_top = want;
        S.pic_a = 0;
    }
    approach(&S.pic_a, 1, 5, dt, anim);
    if (S.pic_a >= 1) pic_drop(&S.pic_under); /* covered */
}

/* The Top Shelf is a picture (artwork, or the app's tile large on a glow, under
 * scrims) and content (titles, the Continue Watching rail). The picture stays
 * behind the grid when you scroll down, blurred (under the wallpaper, if there's
 * one: wallpaper.c); the content scrolls away. */

/* Apps without artwork also get their tile, large, on the right. */
static void draw_app_bigtile(App *a, Uint8 alpha, int backdrop)
{
    if (!a || !alpha || !a->logo_tex) return;
    /* it leaves with the shelf's content, so it never ghosts behind the grid */
    float leave = fmaxf(0, 1 - 2.5f * S.scrolled);
    if (leave <= 0) return;
    /* it steps aside for the Control Center: gone before the panel, coming in from the right, is over it, and back
     * only once the panel is mostly out again (they'd show through each other) */
    float tw = 520, th = tw * TILE_H / TILE_W, cc = 1 - smooth01(0, 0.5f, S.cc.t);
    if (cc <= 0.004f) return;
    draw_big_tile(a, RIGHT - tw, SAFE_Y + 120, tw, th, TILE_R * tw / TILE_W, (Uint8)(alpha * leave * cc), 1, backdrop, 0);
}

/* Lift text from light artwork without putting a panel behind it. */
static void draw_shelf_text(Tex *t, int w, int h, float x, float y, Uint8 alpha)
{
    if (!t || !alpha) return;
    r_image(t, x + 1, y + 2, (float)w, (float)h, 0, 0, 0, (Uint8)(alpha * 0.75f), 0);
    draw_text(t, w, h, x, y, alpha);
}

/* Hints already composed for the remote can be long in translation. Keep the
 * enlarged line on the left half, clear of the Control Center. */
static void draw_hint(Tex *t, int w, int h, float x, float y, Uint8 alpha)
{
    if (!t || !w) return;
    float k = fminf(1 + 0.18f * S.large_text, (float)RAIL_TEXT_MAX_W / w);
    draw_shelf_text(t, (int)(w * k), (int)(h * k), x, y, (Uint8)(alpha * HINT_OPACITY));
}

static void draw_app_text(App *a, Uint8 alpha, float dy)
{
    if (!a || !alpha) return;
    ensure_big(a);
    draw_shelf_text(a->big, a->bw, a->bh, LEFT - 4, 340 + dy, alpha);
    if (S.hide_hints || S.moving || S.zone == ZONE_INPUTS) return; /* an input in focus: OK opens that, not the app */
    int first = a == item_app(0);
    Tex *sub = first ? S.sub_first_tex : S.sub_tex;
    int sw = first ? S.sfw : S.sw, sh = first ? S.sfh : S.sh, src = media_source(a);
    if (src && !S.src_connected[src]) { /* a media app: sign in from Settings */
        if (!S.connect_tex[src]) {
            char t[320];
            text_fmt(t, sizeof t, T("Connect %s in Settings \xE2\x86\x92 Accounts to see Continue Watching"), SRC_NAME[src]);
            S.connect_tex[src] = text_render(S.f_medium, HINT_PX, t, RAIL_TEXT_MAX_W, &S.connect_w[src], &S.connect_h[src]);
        }
        sub = S.connect_tex[src], sw = S.connect_w[src], sh = S.connect_h[src];
    }
    if (S.zone == ZONE_TOP) { /* while the top bar has focus, the hint is about it */
        sub = S.top_hint[S.top_index];
        sw = S.top_hw[S.top_index];
        sh = S.top_hh[S.top_index];
    }
    draw_hint(sub, sw, sh, LEFT, 340 + a->bh + 10 + dy,
                    (Uint8)(SHELF_DETAIL_ALPHA * alpha / 255 * (1 - fminf(fmaxf(S.cc.t, 0), 1)))); /* the Control Center says what OK does */
}

/* what a picture of the Top Shelf's is drawn as: a texture, or (NULL) a plain colour; a 0: nothing */
typedef struct {
    const Tex *t;
    Uint8 r, g, b, a;
} Layer;

static Layer pic_layer(Pic p, Uint8 alpha)
{
    App *a = (p.kind == PIC_ART || p.kind == PIC_GLOW || p.kind == PIC_COVER) && p.i >= 0 && p.i < S.napps ? &S.apps[p.i] : NULL;
    Layer l = { NULL, 255, 255, 255, (Uint8)(alpha * BACKDROP_IMAGE_OPACITY) };
    if (p.kind == PIC_ART && a) l.t = a->art_tex;
    else if (a && a->cover_tex) l.t = a->cover_tex;
    else if (a) {
        app_color(a, &l.r, &l.g, &l.b);
        l.a = (Uint8)(alpha * 0.25f);
        return l;
    } else if (p.kind == PIC_RAIL && p.i >= 0 && p.i < S.nrail) l.t = S.rail[p.i].bg_tex;
    else if (p.kind == PIC_HELD && p.i >= 0 && p.i < 2) l.t = S.pic_held[p.i];
    else if (p.kind == PIC_WALL) l.t = S.wall_tex;
    if (!l.t) l.a = 0;
    return l;
}

/* A picture, rather than an app's plain colour glow. */
static int pic_has_image(Pic p)
{
    return p.kind == PIC_ART || p.kind == PIC_RAIL || p.kind == PIC_HELD || p.kind == PIC_WALL ||
           ((p.kind == PIC_GLOW || p.kind == PIC_COVER) && S.apps[p.i].cover_tex);
}

/* The line under the title while you step through them: rail_browse, or "OK plays" on Stremio Origin's (its carousel
 * is Stremio's, shown for the Stremio tile too, so it's chosen as it's drawn) */
static Tex *browse_hint(int *w, int *h)
{
    if (S.rail_source == SRC_STREMIO && is_stremio_origin(item_app(S.focus))) {
        if (!S.rail_plays) S.rail_plays = text_render(S.f_medium, HINT_PX, T(PLAYS_HINT), RAIL_TEXT_MAX_W, &S.rail_plays_w, &S.rail_plays_h);
        if (S.rail_plays) {
            *w = S.rail_plays_w;
            *h = S.rail_plays_h;
            return S.rail_plays;
        }
    }
    *w = S.rail_browse_w;
    *h = S.rail_browse_h;
    return S.rail_browse;
}

/* Separate keycaps and instructions leave room for larger type. The action
 * changes while browsing, and Up only goes to Continue Watching for a media app. */
static void draw_large_hints(App *a, Uint8 alpha)
{
    if (!alpha || S.hide_hints || S.moving || !a || S.zone == ZONE_INPUTS) return;
    if (S.zone == ZONE_TOP) {
        draw_hint(S.top_hint[S.top_index], S.top_hw[S.top_index], S.top_hh[S.top_index], 100, 520, alpha);
        return;
    }
    if (S.zone == ZONE_RAIL) {
        int w, h;
        Tex *hint = browse_hint(&w, &h);
        draw_hint(hint, w, h, 100, 520, alpha);
        return;
    }
    static unsigned seen;
    static int size, featured;
    static char app[ID_LEN];
    static Tex *key[2], *action[2];
    static int kw[2], kh[2], aw[2], ah[2];
    if (lang_stale(&seen) || size != S.large_text || featured != (S.rail_source == SRC_FEATURED) || strcmp(app, a->id)) {
        char name[ID_LEN], open[ID_LEN + 96];
        short_title(a, name, sizeof name);
        text_fmt(open, sizeof open, T("Open %s"), name);
        size = S.large_text;
        featured = S.rail_source == SRC_FEATURED;
        snprintf(app, sizeof app, "%s", a->id);
        for (int i = 0; i < 2; i++) {
            const char *words = !i ? open : featured ? T("Browse titles") : T("Browse Continue Watching");
            tex_free(&key[i]);
            tex_free(&action[i]);
            key[i] = text_render(S.f_semi, 29, i ? "\xE2\x86\x91" : T("OK"), 64, &kw[i], &kh[i]);
            action[i] = text_render(S.f_medium, 31 + size * 5, words, RAIL_TEXT_MAX_W - 110, &aw[i], &ah[i]);
        }
    }
    for (int i = 0; i < 2; i++) {
        float y = 513 + 71 * i;
        r_shape(100, y, 78, 51, 14, 255, 255, 255, alpha, 3, 1, 1);
        draw_text(key[i], kw[i], kh[i], 139 - kw[i] / 2, y + (51 - kh[i]) / 2, alpha);
        draw_shelf_text(action[i], aw[i], ah[i], 200, y + (51 - ah[i]) / 2, (Uint8)(alpha * HINT_OPACITY));
    }
}

static void draw_large_rail(App *a, RailItem *cur, Uint8 alpha, Uint8 ta, float skel)
{
    /* Pin the metadata, progress and instructions below either one or two title
     * lines. Logos are replaced by readable text, including on bright artwork. */
    if (skel > 0.004f) {
        draw_skeleton(100, 266, 500, 68, 15, alpha / 255.0f * skel);
        draw_skeleton(100, 380, 340, 28, 14, alpha / 255.0f * skel);
    }
    float y = 355 - cur->th - (cur->title2_tex ? cur->t2h - 8 : 0);
    draw_shelf_text(cur->title_tex, cur->tw, cur->th, 100, y, ta);
    if (cur->title2_tex) draw_shelf_text(cur->title2_tex, cur->t2w, cur->t2h, 100, y + cur->th - 8, ta);
    draw_shelf_text(cur->meta_tex, cur->mw, cur->mh, 100, 396 - cur->mh / 2.0f, ta);
    if (cur->progress > 0) {
        r_shape(100, 450, 426, 12, 6, 255, 255, 255, (Uint8)(ta * 0.32f), 0, 1, 1);
        r_shape(100, 450, 426 * cur->progress, 12, 6, 255, 255, 255, ta, 0, 1, 1);
    }
    draw_large_hints(a, (Uint8)(alpha * (1 - fminf(fmaxf(S.cc.t, 0), 1))));
}

static void draw_dots(float y, Uint8 alpha)
{
    int n = S.nrail < MAX_DOTS ? S.nrail : MAX_DOTS;
    int browsing = S.zone == ZONE_RAIL;
    for (int i = 0; n > 1 && i < n; i++) {
        int on = i == (S.rail_index < n ? S.rail_index : n - 1);
        float d = on ? 10 : 8, dx = LEFT + i * 20 + (10 - d) / 2;
        r_shape(dx, y + (10 - d) / 2, d, d, d / 2, 255, 255, 255, (Uint8)(alpha * (on ? 0.95f : browsing ? 0.5f : 0.3f)), 0, 1, 1);
    }
}

/* The carousel's title, like tvOS's Top Shelf: a heading, the title's logo (or its
 * name), what it is, how far you are, where the app opens, and dots for where it
 * is among the others (brighter while you step through them). title: how far the
 * title itself is in (0..1), apart from the rest; skel: placeholders where the next
 * one goes, while it loads. */
static void draw_rail_content(App *a, RailItem *cur, Uint8 alpha, float title, float skel, int backdrop)
{
    if (!cur || !alpha) return;
    ensure_rail_texts(cur);
    skel *= HINT_OPACITY;
    if (heading_size != S.large_text && S.rail_says[0]) render_heading();
    float x = S.large_text ? LEFT : DOCK_X, pad = S.large_text ? 28 : 24, width = S.hw + 2 * pad;
    panel(backdrop, x, TOP_Y, width, BAR, BAR / 2, 1, 0, alpha / 255.0f);
    if (S.strong_focus && S.zone == ZONE_RAIL && !backdrop)
        r_shape(x - 9, TOP_Y - 9, width + 18, BAR + 18, BAR / 2 + 9, 255, 255, 255, alpha, 5, 1, 1);
    draw_text(S.heading_tex, S.hw, S.hh, x + pad, TOP_Y + (BAR - S.hh) / 2.0f, alpha);
    if (S.large_text) {
        draw_large_rail(a, cur, alpha, (Uint8)(alpha * title), skel);
        if (S.zone == ZONE_RAIL) draw_dots(608, alpha);
        return;
    }
    int logo = cur->logo_tex && cur->lw > 0 && cur->lh > 0;
    float k = logo ? fminf(fminf(560.0f / cur->lw, 190.0f / cur->lh), 1.6f) : 0;
    float title_h = logo ? cur->lh * k + 18 : cur->th + 8 + (cur->title2_tex ? cur->t2h - 8 : 0); /* (lines 8 px closer) */
    int enriched = rail_enriched(cur);
    int full = enriched && S.shelf_details == SHELF_DETAILS_FULL && cur->overview_tex[0];
    int resume = enriched && S.rail_source == SRC_STREMIO && cur->resume_tex;
    float resume_y = RAIL_PROGRESS_Y - cur->rh - 14;
    float meta_y = full ? FEATURED_META_Y : (resume ? resume_y : RAIL_PROGRESS_Y) - cur->mh - 14;
    Uint8 ta = (Uint8)(alpha * title);
    float y = full ? FEATURED_TITLE_Y : meta_y - title_h;
    if (skel > 0.004f) { /* placeholders follow the fixed featured anchors */
        float title_skel_y = full ? FEATURED_TITLE_Y : y + title_h - 82;
        float meta_skel_y = full ? FEATURED_META_Y : y + title_h;
        draw_skeleton(LEFT, title_skel_y, 400, 64, 14, alpha / 255.0f * skel);
        draw_skeleton(LEFT, meta_skel_y + (cur->mh - 20) / 2, 250, 20, 10, alpha / 255.0f * skel);
    }
    if (logo) {
        float lw = cur->lw * k, lh = cur->lh * k;
        r_image(cur->logo_tex, LEFT, y, lw, lh, 255, 255, 255, ta, 0);
    } else {
        draw_shelf_text(cur->title_tex, cur->tw, cur->th, LEFT - 3, y, ta);
        if (cur->title2_tex) draw_shelf_text(cur->title2_tex, cur->t2w, cur->t2h, LEFT - 3, y + cur->th - 8, ta);
    }
    Uint8 detail = (Uint8)(SHELF_DETAIL_ALPHA * ta / 255);
    draw_shelf_text(cur->meta_tex, cur->mw, cur->mh, LEFT, meta_y, detail);
    if (full) {
        float line_y = FEATURED_OVERVIEW_Y;
        for (int l = 0; l < OVERVIEW_LINES; l++) if (cur->overview_tex[l]) {
            draw_shelf_text(cur->overview_tex[l], cur->ow[l], cur->oh[l], LEFT, line_y, detail);
            line_y += cur->oh[l] + 3;
        }
    }
    if (resume) draw_shelf_text(cur->resume_tex, cur->rw, cur->rh, LEFT, resume_y, detail);
    if (cur->progress > 0) {
        const float bw = 240, bh = 5;
        r_shape(LEFT, RAIL_PROGRESS_Y, bw, bh, bh / 2, 255, 255, 255, (Uint8)(ta * 0.28f), 0, 1, 1);
        r_shape(LEFT, RAIL_PROGRESS_Y, bw * cur->progress, bh, bh / 2, 255, 255, 255, ta, 0, 1, 1);
    }
    float hint_alpha = SHELF_DETAIL_ALPHA * alpha / 255.0f * HINT_OPACITY;
    if (!S.hide_hints && S.zone == ZONE_RAIL) {
        int w = 0, h = 0;
        Tex *browse = browse_hint(&w, &h);
        if (browse) draw_shelf_text(browse, w, h, LEFT, RAIL_HINT_Y, (Uint8)hint_alpha);
    } else if (!S.hide_hints && !full && S.zone != ZONE_INPUTS) { /* (from an input, OK opens that) */
        float cc = 1 - fminf(fmaxf(S.cc.t, 0), 1);
        draw_shelf_text(S.rail_hint, S.rail_hint_w, S.rail_hint_h, LEFT, RAIL_HINT_Y, (Uint8)(hint_alpha * cc));
    }
    draw_dots(RAIL_DOTS_Y, alpha);
}

/* Pictures sit at 80% opacity on black. During a crossfade, their combined opacity
 * stays at 80% too, so the old picture disappears without a dark dip or a ghost.
 * It's the first thing drawn on a target (render() clears the screen to black for it), so its first picture is
 * drawn opaque, the black under it and the scrims over it worked in (r_shelf). */
void draw_shelf_art(Uint8 alpha, int backdrop)
{
    if (!alpha) return;
    float t = S.pic_a;
    Layer l[2] = { { 0 } };
    if (t < 1) {
        float under = 1 - t;
        if (pic_has_image(S.pic_under) && pic_has_image(S.pic_top))
            under /= 1 - BACKDROP_IMAGE_OPACITY * t;
        l[0] = pic_layer(S.pic_under, (Uint8)(alpha * under));
    }
    l[1] = pic_layer(S.pic_top, (Uint8)(alpha * t));
    if (S.high_contrast) { /* its scrims are its own, and they cover most of the picture */
        r_fill(0, 0, 0, alpha);
        for (int i = 0; i < 2; i++) {
            if (l[i].t) r_cover(l[i].t, 0, 0, W, H, l[i].a, 0);
            else r_shape(0, 0, W, H, 0, l[i].r, l[i].g, l[i].b, l[i].a, 0, 1, 1);
        }
        draw_scrims(alpha);
    } else {
        int one = !l[0].a || !l[1].a, i = one && l[1].a ? 1 : 0; /* (with nothing to show, black under the scrims) */
        r_shelf(l[i].t, l[i].r, l[i].g, l[i].b, l[i].a, 1, alpha / 255.0f);
        if (!one) r_shelf(l[1].t, l[1].r, l[1].g, l[1].b, l[1].a, 0, alpha / 255.0f);
    }
    if (t < 1 && S.pic_under.kind == PIC_GLOW) draw_app_bigtile(&S.apps[S.pic_under.i], (Uint8)(alpha * (1 - smooth01(0, 0.5f, t))), backdrop);
    if (S.pic_top.kind == PIC_GLOW) draw_app_bigtile(&S.apps[S.pic_top.i], (Uint8)(alpha * smooth01(0.3f, 1, t)), backdrop);
}

/* a page's text: its app's name, or its carousel's title (-2: none) */
static void draw_page(int item, int rail, Uint8 alpha, float title, float skel, float dy, int backdrop)
{
    App *a = item_app(item);
    if (!a || !alpha) return;
    if (rail == -1) draw_app_text(a, alpha, dy);
    else if (rail >= 0 && rail < S.nrail && rail_for(a)) draw_rail_content(a, &S.rail[rail], alpha, title, skel, backdrop);
}

/* The Top Shelf while a carousel loads: placeholders where its heading and title go. */
static void draw_shelf_skeleton(float a, int backdrop)
{
    panel(backdrop, DOCK_X, TOP_Y, 300, BAR, BAR / 2, 1, 0, a);
    a *= HINT_OPACITY;
    draw_skeleton(DOCK_X + 24, TOP_Y + (BAR - 14) / 2.0f, 220, 14, 7, a);
    float y = SHELF_FOOT - 64 - 170;
    draw_skeleton(LEFT, y, 400, 64, 14, a);
    draw_skeleton(LEFT, y + 84, 250, 20, 10, a);
    draw_skeleton(LEFT, y + 122, 330, 18, 9, a);
}

/* Stepping through a carousel, only the title changes, coming in with its picture.
 * Otherwise one page at a time: the old one leaves quickly, then the new one rises in.
 * While the next page loads, the text on show leaves (stepping through: the title). */
void draw_shelf_content(Uint8 alpha, int backdrop)
{
    if (!alpha) return;
    int stepping = S.want_app == S.page_app && S.want_rail >= 0 && S.page_rail >= 0;
    float stay = 1 - S.page_leave;
    float skel = S.skel_a; /* the next page is taking a while */
    if (skel > 0.004f && !stepping) draw_shelf_skeleton(alpha / 255.0f * skel, backdrop);
    if (S.page_step) {
        draw_page(S.page_app, S.page_rail, stepping ? alpha : (Uint8)(alpha * stay),
                  fminf(1, 0.25f + S.page_a) * (stepping ? stay : 1), stepping ? skel : 0, 0, backdrop);
        return;
    }
    float t = S.page_a, in = smooth01(0.35f, 1, t);
    if (t < 0.4f && S.prev_vis > 0)
        draw_page(S.prev_app, S.prev_rail, (Uint8)(alpha * S.prev_vis * (1 - smooth01(0, 0.4f, t))), 1, 0, 0, backdrop);
    draw_page(S.page_app, S.page_rail, (Uint8)(alpha * in * (stepping ? 1 : stay)), stepping ? stay : 1, stepping ? skel : 0,
              S.reduce_motion ? 0 : 14 * (1 - in), backdrop);
}

/* Home+ native: Continue Watching from every account signed in, as one row, last watched first: OK on the button beside
 * the clock. It lies over the home screen as Recents does, in its place (S.recents has the cards' springs, S.watch the
 * titles). The service puts the lists together (GET /api/watching); only the cards near the one in focus have their
 * words and pictures. */
#include <stdlib.h>
#include <string.h>

#include "home.h"

#define NEAR 1 /* the cards on screen either side of the one in focus; the next ones' pictures are asked for as well */
#define PIC_W (SW_W + SW_W / 12) /* (it grows a little as its app opens) */
#define TEXT_Y (SW_CY + SW_H / 2.0f + 26)

typedef __typeof__(S.watch.it[0]) Title;

static void words_free(int i)
{
    tex_free(&S.recents.c[i].name);
    tex_free(&S.watch.it[i].meta);
    tex_free(&S.watch.it[i].hint);
    S.watch.it[i].worded = 0;
}

static void pic_free(int i)
{
    Title *it = &S.watch.it[i];
    if (it->pic_state == 1) net_drop(TAG_WATCH_PIC, i, S.watch.pics);
    tex_free(&it->pic);
    it->pic_state = 0;
    it->pic_a = 0;
}

void watch_clear(void)
{
    if (!S.watch.on) return;
    for (int i = 0; i < S.recents.n; i++) words_free(i), pic_free(i);
    memset(S.watch.it, 0, sizeof S.watch.it);
    S.watch.on = S.watch.moved = S.watch.names = 0;
    S.watch.asked++; /* an answer on its way is nobody's */
    S.watch.pics++;
}

static void ask(void)
{
    if (S.people.busy) return; /* (someone else's sign-ins are being put in place: asked once they are, people.c) */
    S.watch.again = 0;
    net_get_json("/api/watching", TAG_WATCHING, 0, ++S.watch.asked);
}

/* Someone else is in use: these titles are nobody's now, and theirs take their place as they come */
void watch_turned(void)
{
    if (!S.watch.on || !S.recents.open || S.recents.zooming) return;
    for (int i = 0; i < S.recents.n; i++) words_free(i), pic_free(i);
    memset(S.watch.it, 0, sizeof S.watch.it);
    S.recents.n = S.recents.index = S.recents.failed = S.watch.moved = 0;
    S.recents.loading = 1;
    S.watch.asked++;
    S.watch.pics++;
}

void watch_open(void)
{
    sw_open_empty();
    S.watch.on = 1;
    ask();
}

/* The service has another list than it gave */
void watch_again(void)
{
    if (S.watch.on && S.recents.open && !S.recents.zooming) ask();
}

/* The app that plays a source's titles: of Stremio's, the one that opens a title Home+ names */
static App *player(int source)
{
    App *found = NULL;
    for (int i = 0; i < S.napps; i++) {
        App *a = &S.apps[i];
        if (a->deleted || a->input || media_source(a) != source) continue;
        if (is_stremio_origin(a)) return a;
        if (!found) found = a;
    }
    return found;
}

static int source_of(const char *name)
{
    for (int s = SRC_STREMIO; s < SRC_COUNT; s++)
        if (!strcmp(name, SRC_ID[s])) return s;
    return SRC_NONE;
}

/* The titles in place of those on show: the same one stays in focus once you've moved, and a picture that's in stays */
static void fill(cJSON *list)
{
    static Title old[MAX_WATCH];
    __typeof__(S.recents.c[0]) place = S.recents.c[S.recents.index];
    int n = S.recents.n, was = S.recents.index, had = n > 0;
    for (int i = 0; i < n; i++) {
        words_free(i);
        if (S.watch.it[i].pic_state != 2) pic_free(i);
    }
    memcpy(old, S.watch.it, sizeof old);
    memset(S.watch.it, 0, sizeof S.watch.it);
    memset(S.recents.c, 0, sizeof S.recents.c[0] * MAX_WATCH);
    S.recents.n = S.recents.index = 0;
    S.watch.pics++;

    App *apps[SRC_COUNT] = { 0 };
    for (int s = SRC_STREMIO; s < SRC_COUNT; s++) apps[s] = player(s);
    int same = -1;
    cJSON *v;
    cJSON_ArrayForEach(v, list) {
        int source = source_of(jstr(v, "source"));
        if (S.recents.n >= MAX_WATCH) break;
        if (!apps[source]) continue; /* nothing here plays it */
        int i = S.recents.n++;
        Title *it = &S.watch.it[i];
        it->source = source;
        text_fmt(it->id, sizeof it->id, "%s", jstr(v, "id"));
        text_fmt(it->name, sizeof it->name, "%s", jstr(v, "name"));
        text_fmt(it->path, sizeof it->path, "%s", jstr(v, "picture"));
        copy_id(S.recents.c[i].id, apps[source]->id);
        it->movie = !strcmp(jstr(v, "type"), "movie");
        it->season = (int)jnum(v, "season");
        it->episode = (int)jnum(v, "episode");
        it->remaining = (int)jnum(v, "remainingMin");
        it->progress = fminf(1, fmaxf(0, (float)jnum(v, "progress")));
        for (int k = 0; k < n; k++) {
            if (old[k].source != source || strcmp(old[k].id, it->id)) continue;
            if (k == was) same = i;
            if (old[k].pic && !strcmp(old[k].path, it->path)) {
                it->pic = old[k].pic, it->pic_state = 2, it->pic_a = old[k].pic_a;
                old[k].pic = NULL;
            }
            break;
        }
    }
    for (int k = 0; k < n; k++) tex_free(&old[k].pic);
    if (S.watch.moved && same >= 0) S.recents.index = same;
    for (int i = 0; i < S.recents.n; i++) S.recents.c[i].x = i - S.recents.index + (had ? 0 : 0.5f); /* they slide in from the right */
    if (had && S.recents.n) S.recents.c[S.recents.index].s = place.s;
}

void watch_answer(Result *r)
{
    if (r->generation != S.watch.asked || !S.watch.on || !S.recents.open || S.recents.zooming) return;
    cJSON *o = r->status == 200 && r->body ? cJSON_Parse(r->body) : NULL, *list = cJSON_GetObjectItem(o, "items");
    if (o && S.people.now[0] && strcmp(jstr(o, "person"), S.people.now)) { /* of someone who isn't in use: "people" says so next */
        S.watch.again = 1;
        cJSON_Delete(o);
        return;
    }
    if (cJSON_IsArray(list)) {
        S.recents.failed = 0;
        S.watch.connected = cJSON_IsTrue(cJSON_GetObjectItem(o, "connected"));
        fill(list);
        if (!S.recents.n && people_on()) S.watch.names = 1, S.watch.name = people_index(); /* (nothing else to be on) */
    } else if (S.recents.loading) {
        S.recents.failed = 1;
    }
    S.recents.loading = 0;
    cJSON_Delete(o);
}

void watch_picture(Result *r)
{
    if (!S.watch.on || r->generation != S.watch.pics || r->index < 0 || r->index >= S.recents.n) return;
    Title *it = &S.watch.it[r->index];
    if (it->pic_state != 1) return;
    it->pic = result_tex(r);
    it->pic_state = it->pic ? 2 : 3; /* (3: asked for again once it's come near again) */
}

static void words(int i)
{
    Title *it = &S.watch.it[i];
    __typeof__(S.recents.c[0]) *c = &S.recents.c[i];
    if (it->worded) return;
    it->worded = 1;
    char line[320], part[160] = "";
    text_fmt(line, sizeof line, "%s", SRC_NAME[it->source]);
    if (it->season) text_fmt(part, sizeof part, T("Season %d  \xC2\xB7  Episode %d"), it->season, it->episode);
    else if (it->episode) text_fmt(part, sizeof part, T("Episode %d"), it->episode);
    else if (it->movie) text_fmt(part, sizeof part, "%s", T("Movie"));
    if (part[0]) append(line, sizeof line, "  \xC2\xB7  "), append(line, sizeof line, part);
    if (it->remaining) {
        text_fmt(part, sizeof part, T("%d min left"), it->remaining);
        append(line, sizeof line, "  \xC2\xB7  ");
        append(line, sizeof line, part);
    }
    c->name = text_fit(S.f_semi, LIST_BIG(34), 30, it->name, SW_W - 8, &c->nw, &c->nh);
    it->meta = text_fit(S.f_medium, HINT_BIG, HINT_PX - 4, line, SW_W - 8, &it->mw, &it->mh);
    App *a = app_by_id(c->id);
    text_fmt(line, sizeof line, T("OK opens %s"), a ? a->title : SRC_NAME[it->source]);
    it->hint = text_fit(S.f_medium, HINT_BIG, HINT_PX, line, 1300, &it->hw, &it->hh);
}

/* What the cards near the focus need, and nothing for the others */
void watch_update(float dt, int *anim)
{
    if (!S.watch.on) return;
    if (S.recents.open)
        for (int i = 0; i < S.recents.n; i++) {
            Title *it = &S.watch.it[i];
            int d = abs(i - S.recents.index);
            if (d > NEAR + 1) {
                if (it->pic_state) pic_free(i);
                if (it->worded) words_free(i);
                continue;
            }
            if (d <= NEAR) words(i);
            if (!it->pic_state) {
                it->pic_state = it->path[0] ? 1 : 3;
                if (it->path[0]) net_get_image(it->path, TAG_WATCH_PIC, i, S.watch.pics, 0, PIC_W, PIC_W * TILE_H / TILE_W, d <= NEAR ? PRIO_NOW : PRIO_SOON);
            }
        }
    for (int i = 0; i < S.recents.n; i++) {
        Title *it = &S.watch.it[i];
        if (abs(i - S.recents.index) > NEAR) {
            if (it->pic_state == 2) it->pic_a = 1; /* (it comes on screen whole) */
        } else if (it->pic_state == 1) {
            *anim = 1; /* its placeholder shimmers */
        } else if (it->pic_state == 2 && it->pic_a < 1) {
            it->pic_a = S.reduce_motion ? 1 : fminf(1, it->pic_a + dt * 4);
            *anim = 1;
        }
    }
}

void watch_key(SDL_Keycode k)
{
    if (S.watch.names) { /* everyone's names: OK switches (watch_ok), Down goes back to the cards */
        int to = S.watch.name + (k == SDLK_RIGHT) - (k == SDLK_LEFT);
        if (k == SDLK_DOWN && S.recents.n) S.watch.names = 0;
        else if (to >= 0 && to < S.people.n) S.watch.name = to;
        return;
    }
    if (k == SDLK_UP && people_on()) {
        S.watch.names = 1;
        S.watch.name = people_index();
        return;
    }
    int to = S.recents.index + (k == SDLK_RIGHT) - (k == SDLK_LEFT);
    if (to == S.recents.index || to < 0 || to >= S.recents.n) return;
    S.recents.index = to;
    S.watch.moved = 1;
}

/* As OK on the title's card in its app's Top Shelf: at its place where its app can be told, else its app opens, with a
 * word on what to look for. Home+ stays as it is until the app is in front (sw_update gives up after 10 s). */
void watch_ok(void)
{
    if (S.recents.zooming) return;
    if (S.watch.names) {
        people_use(S.people.who[S.watch.name].id);
        return;
    }
    if (!S.recents.n) return;
    const Title *it = &S.watch.it[S.recents.index];
    App *a = app_by_id(S.recents.c[S.recents.index].id);
    if (!a) return;
    S.recents.zooming = 1;
    S.recents.zoom_at = SDL_GetTicks();
    if (it->source == SRC_JELLYFIN || is_stremio_origin(a)) {
        resume_title(a, it->id, 0);
        text_fmt(S.resume_hint, sizeof S.resume_hint, T(CONTINUE_HINT), it->name, a->title);
    } else open_at_title(a, it->name);
}

/* What's in focus, for spoken guidance */
const char *watch_says(void)
{
    if (S.watch.names) return S.people.who[S.watch.name].name;
    return S.recents.index < S.recents.n ? S.watch.it[S.recents.index].name : T("Continue Watching");
}

static void draw_card(int i, float t)
{
    Title *it = &S.watch.it[i];
    __typeof__(S.recents.c[0]) *c = &S.recents.c[i];
    float z = S.recents.zooming ? fminf(fmaxf(S.recents.zoom, 0), 1) : 0, focus = fminf(fmaxf(c->s, 0), 1);
    int on = i == S.recents.index;
    float sc = (0.84f + 0.16f * c->s) * (0.92f + 0.08f * t) * (on ? 1 + 0.06f * z : 1);
    float w = SW_W * sc, h = SW_H * sc, rad = TILE_R * w / TILE_W;
    float x = W / 2.0f + c->x * SW_PITCH - w / 2, y = SW_CY + 40 * (1 - t) - h / 2;
    float alpha = t * (on ? 1 : 1 - z);
    if (alpha < 0.004f || x > W || x + w < 0) return;
    Uint8 al = (Uint8)(255 * fminf(1, alpha));
    if (focus > 0.01f) r_shadow(x, y, w, h, rad, 40, 20, 0.45f * alpha * focus);
    if (it->pic_state == 1) {
        draw_skeleton(x, y, w, h, rad, alpha);
    } else {
        App *a = it->pic_a < 1 ? app_by_id(c->id) : NULL;
        if (it->pic_state == 3 && a) draw_big_tile(a, x, y, w, h, rad, al, 0, 0, t); /* no picture: its app's tile */
        else if (it->pic_a < 1) r_shape(x, y, w, h, rad, 58, 58, 64, al, 0, 1, 1);
        if (it->pic) r_cover(it->pic, x, y, w, h, (Uint8)(al * it->pic_a), rad);
    }
    if (focus < 0.99f) r_shape(x, y, w, h, rad, 0, 0, 0, (Uint8)(al * 0.45f * (1 - focus)), 0, 1, 1); /* the others dimmed */
    if (S.strong_focus && on && !S.watch.names) r_shape(x - 9, y - 9, w + 18, h + 18, rad + 9, 255, 255, 255, al, 5, 1, 1);
    if (it->progress > 0) {
        float bx = x + 28 * sc, bw = w - 56 * sc, bh = 10 * sc, by = y + h - 34 * sc;
        r_shape(bx - 3, by - 3, bw + 6, bh + 6, bh / 2 + 3, 0, 0, 0, (Uint8)(al * 0.45f), 0, 1, 1);
        r_shape(bx, by, bw, bh, bh / 2, 255, 255, 255, (Uint8)(al * 0.35f), 0, 1, 1);
        r_shape(bx, by, fmaxf(bh, bw * it->progress), bh, bh / 2, 255, 255, 255, (Uint8)(al * (0.6f + 0.4f * focus)), 0, 1, 1);
    }
    /* its words come with the focus */
    float tx = W / 2.0f + c->x * SW_PITCH - SW_W / 2.0f + 4, ty = TEXT_Y + 40 * (1 - t);
    if (!it->worded || focus < 0.004f) return;
    Uint8 ta = (Uint8)(255 * t * focus * focus);
    draw_text(c->name, c->nw, c->nh, tx, ty, ta);
    draw_text(it->meta, it->mw, it->mh, tx, ty + c->nh + 8, (Uint8)(ta * TEXT_SECONDARY / 255));
}

/* over the blurred home screen (draw_switcher) */
void draw_watching(float t)
{
    static Tex *heading, *says[3];
    static int hw, hh, sw[3], sh[3], size;
    static unsigned seen; /* (made again in another language, or at another size) */
    Uint8 ca = (Uint8)(255 * t);
    if (lang_stale(&seen) || size != S.large_text) {
        tex_free(&heading);
        for (int i = 0; i < 3; i++) tex_free(&says[i]);
        size = S.large_text;
    }
    if (!heading) heading = text_fit(S.f_semi, LIST_BIG(44), 40, T("Continue Watching"), 1300, &hw, &hh);
    draw_text(heading, hw, hh, (W - hw) / 2.0f, 150 - hh / 2.0f, (Uint8)(TEXT_STATIC * t));
    people_draw(t);
    if (!S.recents.n && S.recents.loading) { /* placeholders where the cards go */
        for (int k = -1; k <= 1; k++) {
            float sc = k ? 0.84f : 1, w = SW_W * sc, h = SW_H * sc;
            draw_skeleton(W / 2.0f + k * SW_PITCH - w / 2, SW_CY + 40 * (1 - t) - h / 2, w, h, TILE_R * w / TILE_W, t * (k ? 0.6f : 1));
        }
        return;
    }
    if (!S.recents.n) {
        int i = S.recents.failed ? 1 : S.watch.connected ? 0 : 2;
        if (!says[i]) {
            char line[300];
            if (i == 2) text_fmt(line, sizeof line, T("Connect %s in Settings \xE2\x86\x92 Accounts to see Continue Watching"), "Stremio, Trakt, Jellyfin, Plex, Emby");
            else text_fmt(line, sizeof line, "%s", i ? T("Couldn\xE2\x80\x99t load Continue Watching") : T("Nothing to continue watching"));
            says[i] = text_fit(S.f_medium, HINT_BIG, HINT_PX - 4, line, 1700, &sw[i], &sh[i]);
        }
        draw_text(says[i], sw[i], sh[i], (W - sw[i]) / 2.0f, SW_CY - sh[i] / 2.0f, (Uint8)(TEXT_SECONDARY * t));
        return;
    }
    for (int i = 0; i < S.recents.n; i++)
        if (i != S.recents.index) draw_card(i, t);
    draw_card(S.recents.index, t); /* the focused card on top */
    const Title *it = &S.watch.it[S.recents.index];
    if (!S.hide_hints && !S.recents.zooming && !S.watch.names && it->hint) /* (not with On-screen tips off) */
        draw_text(it->hint, it->hw, it->hh, (W - it->hw) / 2.0f, H - SAFE_Y - 40 - it->hh, (Uint8)(TEXT_SECONDARY * ca / 255));
}

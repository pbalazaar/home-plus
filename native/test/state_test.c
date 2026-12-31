/* Home+ native: state/lifecycle regression tests (results.c, apps.c, shelf.c, cc.c, cc_list.c, sheet.c, settings.c,
 * accounts.c, wallpaper.c, updates.c).
 * Exercises texture lifecycle, bounds guards, apps_sig hashing past 4 KB, sheet_close zeroing,
 * input_key() cleanup, cc_gallery_build() zero-throwaway measurement, cc_list_pointer(), Large Text in the
 * Control Center, and answers that come after what they're about has changed (the Control Center's list, a sign-in,
 * the wallpaper). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "home.h"

State S;

/* ---- lightweight stand-ins for renderer/text/network/other features ---- */
static char posted[1024];
static int live_tex, tex_created, tex_freed, actions_run, posts_sent, offset_resets;
static struct { char path[96]; int tag, index, generation; } asked; /* the last request made, a GET or a POST */
static struct { char path[96]; int tag, index, generation, n; } pictured; /* the last picture asked for, and how many */
static int drops; /* what net_drop() says it dropped */
static struct { const Tex *t; int shade, alpha, n; } shaded; /* the last picture drawn darkened, and how many were */
static char said[256]; /* the last words made to fit their room: a toast's, right after one */

Tex *r_tex(const unsigned char *rgba, int w, int h)
{
    (void)rgba;
    Tex *t = calloc(1, sizeof *t);
    t->id = (unsigned)(++tex_created);
    t->w = w;
    t->h = h;
    live_tex++;
    return t;
}

void r_tex_free(Tex **t)
{
    if (!t || !*t) return;
    free(*t);
    *t = NULL;
    live_tex--;
    tex_freed++;
}

void text_middle(Font *f, float px, const char *letter, float *x, float *y) { (void)f, (void)px, (void)letter; *x = *y = 0; }
Tex *text_render(Font *f, float px, const char *utf8, int max_w, int *out_w, int *out_h)
{
    (void)f;
    (void)max_w;
    if (!utf8 || !*utf8) return NULL;
    int w = (int)strlen(utf8) * 10 + 4;
    int h = (int)px + 4;
    if (out_w) *out_w = w;
    if (out_h) *out_h = h;
    return r_tex(NULL, w, h);
}

float top_x(void) { return RIGHT - 200; }
float top_w(void) { return 200; }
Tex *gfx_gradient(int vertical, float from, float to) { (void)vertical; (void)from; (void)to; return NULL; }
Tex *text_fit(Font *f, int px, int minimum, const char *s, int limit, int *w, int *h)
{
    (void)minimum;
    snprintf(said, sizeof said, "%s", s);
    return text_render(f, (float)px, s, limit, w, h);
}

int text_width(Font *f, float px, const char *utf8)
{
    (void)f;
    (void)px;
    return utf8 && *utf8 ? (int)strlen(utf8) * 10 + 4 : 0;
}

const char *text_wrap(Font *f, float px, int w, const char *from, char *line, size_t cap, int last)
{
    (void)f; (void)px; (void)w; (void)last;
    snprintf(line, cap, "%s", from);
    return from + strlen(from);
}

void text_note_hold(int on) { (void)on; }
void text_note_wrap(const Font *f, float px, int max_w, int max_lines, int cut, const char *utf8)
{
    (void)f; (void)px; (void)max_w; (void)max_lines; (void)cut; (void)utf8;
}

const char *T(const char *s) { return s; }
int lang_stale(unsigned *seen) { (void)seen; return 0; }
const char *lang_tag(void) { return "en"; }
static Uint32 fake_ticks = 5000;
Uint32 SDL_GetTicks(void) { return fake_ticks; }

void r_set_offset(float dx, float dy) { if (dx == 0 && dy == 0) offset_resets++; }
void r_transform(float scale, float dx, float dy) { (void)scale; (void)dx; (void)dy; }
Tex *gfx_icon(int kind, int size) { (void)kind; return r_tex(NULL, size, size); }
void r_image(const Tex *t, float x, float y, float w, float h, Uint8 r, Uint8 g, Uint8 b, Uint8 a, float radius)
{ (void)t; (void)x; (void)y; (void)w; (void)h; (void)r; (void)g; (void)b; (void)a; (void)radius; }
void r_shape(float x, float y, float w, float h, float radius, Uint8 r, Uint8 g, Uint8 b, Uint8 a, float stroke, float top_a, float bottom_a)
{ (void)x; (void)y; (void)w; (void)h; (void)radius; (void)r; (void)g; (void)b; (void)a; (void)stroke; (void)top_a; (void)bottom_a; }
void r_shadow(float x, float y, float w, float h, float radius, float blur, float dy, float alpha)
{ (void)x; (void)y; (void)w; (void)h; (void)radius; (void)blur; (void)dy; (void)alpha; }
void r_fill(Uint8 r, Uint8 g, Uint8 b, Uint8 a) { (void)r; (void)g; (void)b; (void)a; }
void r_shelf(const Tex *t, Uint8 r, Uint8 g, Uint8 b, Uint8 a, int first, float scrims) { (void)t; (void)r; (void)g; (void)b; (void)a; (void)first; (void)scrims; }
void glass(const Glass *g) { (void)g; }
void glass_shadow(float x, float y, float w, float h, float radius, float blur, float dy, float alpha)
{ (void)x; (void)y; (void)w; (void)h; (void)radius; (void)blur; (void)dy; (void)alpha; }
void panel(int backdrop, float x, float y, float w, float h, float radius, float legible, float focus, float alpha)
{ (void)backdrop; (void)x; (void)y; (void)w; (void)h; (void)radius; (void)legible; (void)focus; (void)alpha; }
void draw_text(Tex *t, int w, int h, float x, float y, Uint8 a) { (void)t; (void)w; (void)h; (void)x; (void)y; (void)a; }
void draw_marquee(Tex *t, int tw, int th, float x, float y, float room, Uint8 c, Uint8 a, Uint32 since)
{ (void)t; (void)tw; (void)th; (void)x; (void)y; (void)room; (void)c; (void)a; (void)since; }
void sway(float *dx, float *dy) { *dx = *dy = 0; }
int app_shown(int i) { (void)i; return 1; }

static void (*home_asked)(int tag, int index, int generation, const char *body); /* (test_people_random) */
static void tv_asked(int tag, int index, int generation, const char *body); /* (test_cc_random_answers) */
static void note_asked(const char *path, int tag, int index, int generation)
{
    snprintf(asked.path, sizeof asked.path, "%s", path);
    asked.tag = tag, asked.index = index, asked.generation = generation;
}
void net_get_json(const char *path, int tag, int index, int generation)
{
    note_asked(path, tag, index, generation);
    tv_asked(tag, index, generation, NULL);
}
void net_post_for(const char *path, const char *body, int tag, int index, int generation)
{
    note_asked(path, tag, index, generation);
    snprintf(posted, sizeof posted, "%s", body);
    posts_sent++;
    tv_asked(tag, index, generation, body);
}
void net_post(const char *path, const char *body, int tag) { net_post_for(path, body, tag, 0, 0); }
void net_get_image(const char *path, int tag, int index, int generation, int sample, int fit_w, int fit_h, int prio)
{
    (void)sample; (void)fit_w; (void)fit_h; (void)prio;
    snprintf(pictured.path, sizeof pictured.path, "%s", path);
    pictured.tag = tag, pictured.index = index, pictured.generation = generation;
    pictured.n++;
}
int net_drop(int tag, int index, int generation) { (void)tag; (void)index; (void)generation; return drops; }
static int pings, elevations, asked_all;
void net_wake_service(int tag) { (void)tag; pings++; }
void net_luna(const char *uri, const char *payload, int tag) { (void)uri; (void)payload; (void)tag; elevations++; }
void request_data(void) { asked_all++; }
void language_use(const char *tag) { (void)tag; }
void language_offer_fill(void) {}
void snd_enable(int on) { (void)on; }
void snd_play(int which, float x) { (void)which; (void)x; }
int focus_tick(void) { return 0; }
float focus_x(void) { return 0.5f; }
void focus_rect(float *x, float *y, float *w, float *h) { *x = *y = 0; *w = 100; *h = 100; }
int is_back(SDL_Keycode k) { return k == SDLK_ESCAPE; }
void enter_top(int col) { (void)col; S.zone = ZONE_TOP; }
int wake(int key) { (void)key; return 0; }

void icon_apply(App *a, const IconPrep *ip) { (void)a; (void)ip; }
void make_logo(App *a, const unsigned char *px, int w, int h) { (void)a; (void)px; (void)w; (void)h; }
void r_cover(const Tex *t, float x, float y, float w, float h, Uint8 a, float r)
{ (void)t; (void)x; (void)y; (void)w; (void)h; (void)a; (void)r; }
void r_cover_shaded(const Tex *t, float x, float y, float w, float h, Uint8 shade, Uint8 a)
{
    (void)x; (void)y; (void)w; (void)h;
    if (!t || !a) return; /* (as the renderer: nothing to draw) */
    shaded.t = t, shaded.shade = shade, shaded.alpha = a, shaded.n++;
}
void draw_shelf_text(Tex *t, int w, int h, float x, float y, Uint8 a)
{ (void)t; (void)w; (void)h; (void)x; (void)y; (void)a; }
void draw_hint(Tex *t, int w, int h, float x, float y, Uint8 a)
{ (void)t; (void)w; (void)h; (void)x; (void)y; (void)a; }
void draw_skeleton(float x, float y, float w, float h, float r, float a)
{ (void)x; (void)y; (void)w; (void)h; (void)r; (void)a; }
void draw_scrims(Uint8 a) { (void)a; }
void draw_big_tile(App *a, float x, float y, float w, float h, float radius, Uint8 alpha, int shadow, int backdrop, float on_blur)
{ (void)a; (void)x; (void)y; (void)w; (void)h; (void)radius; (void)alpha; (void)shadow; (void)backdrop; (void)on_blur; }
void ensure_big(App *a) { (void)a; }
int is_stremio_origin(const App *a) { return a && !strcmp(a->id, STREMIO_ORIGIN_APP); }
void net_bump(int tag, int index, int generation) { (void)tag; (void)index; (void)generation; }
void r_backdrop_image(int blur, Uint8 a, Uint8 dim) { (void)blur; (void)a; (void)dim; }
void on_language(Result *r) { (void)r; }
void on_origin(Result *r) { (void)r; }
void design_clear(void) {}
void design_speech(char *line, size_t cap, int entering) { (void)line; (void)cap; (void)entering; }
int design_draw(void) { return 0; }
int design_hint(float x, float y, Uint8 alpha) { (void)x; (void)y; (void)alpha; return 0; }
void design_page(int page, int index) { (void)page; (void)index; }
void language_ask(void) {}
const char *language_name(const char *tag) { (void)tag; return "English"; }
void language_list(void) {}
void open_asked(int what) { (void)what; }
void run_action(Action act, int arg, const char *id) { (void)act; (void)arg; (void)id; actions_run++; }
void draw_code(float px, float pw, float y, Uint8 ca) { (void)px; (void)pw; (void)y; (void)ca; }
void draw_keypad(float bx, float y, float bw, int focused, Uint8 a) { (void)bx; (void)y; (void)bw; (void)focused; (void)a; }

static int failures;
static void check(int ok, const char *what)
{
    if (!ok) {
        printf("  FAIL: %s\n", what);
        failures++;
    }
}

static void reset(void)
{
    sheet_close();
    for (int i = 0; i < S.napps; i++) {
        tex_free(&S.apps[i].art_tex);
        tex_free(&S.apps[i].logo_tex);
        tex_free(&S.apps[i].cover_tex);
        tex_free(&S.apps[i].label);
        tex_free(&S.apps[i].big);
        tex_free(&S.apps[i].in_name);
        tex_free(&S.apps[i].in_dev);
    }
    for (int i = 0; i < S.cc.n; i++) {
        tex_free(&S.cc.it[i].title);
        tex_free(&S.cc.it[i].value);
    }
    for (int i = 0; i < ICON_COUNT; i++) {
        tex_free(&S.cc.glyph[i]);
        tex_free(&S.cc.glyph_big[i]);
    }
    tex_free(&S.cc.problem);
    tex_free(&S.cc.list_title);
    for (int i = 0; i < 24; i++) {
        tex_free(&S.cc.list_row[i]);
        tex_free(&S.cc.list_val[i]);
    }
    for (int i = 0; i < MAX_CAT; i++) {
        tex_free(&S.cc.gal_label[i][0]);
        tex_free(&S.cc.gal_label[i][1]);
    }
    for (int i = 0; i < 6; i++) tex_free(&S.cc.gal_head[i]);
    tex_free(&S.toast_tex);
    rail_clear();
    tex_free(&S.heading_tex);
    tex_free(&S.rail_hint);
    tex_free(&S.rail_browse);
    tex_free(&S.rail_plays);
    tex_free(&S.pic_held[0]);
    tex_free(&S.pic_held[1]);
    tex_free(&S.wall_tex);
    tex_free(&S.grid_old);
    memset(&S, 0, sizeof S);
    S.home_trial_available = 1;
    S.cc.picked = S.cc.ran = -1;
    fake_ticks = 5000;
    access_speak_reset();
    live_tex = tex_created = tex_freed = actions_run = posts_sent = offset_resets = drops = 0;
    memset(&asked, 0, sizeof asked);
    memset(&pictured, 0, sizeof pictured);
    memset(&shaded, 0, sizeof shaded);
    posted[0] = said[0] = 0;
}

static void test_art_leak_and_bounds(void)
{
    reset();
    S.napps = 2;
    S.generation = 5;
    unsigned char px[16] = { 255 };
    Result r = { 0 };
    r.tag = TAG_ART;
    r.generation = 5;
    r.index = 0;
    r.rgba = px;
    r.w = 2;
    r.h = 2;

    check(handle_result(&r) == 1 && S.apps[0].art_tex && live_tex == 1, "first TAG_ART creates texture");
    check(handle_result(&r) == 1 && S.apps[0].art_tex && live_tex == 1, "second TAG_ART frees previous texture without leaking");

    /* its texture may be made already, a part at a time */
    int made = tex_created;
    Tex *whole = r_tex(NULL, 2, 2);
    r.tex = whole;
    check(handle_result(&r) == 1 && S.apps[0].art_tex == whole && !r.tex && live_tex == 1 && tex_created == made + 1, "a texture that's there is taken");
    r.generation = 4;
    r.tex = whole = r_tex(NULL, 2, 2);
    check(handle_result(&r) == 0 && r.tex == whole, "one for an old list stays whose it was");
    r_tex_free(&whole);
    r.tex = NULL;

    /* stale generation returns 0 (no wasted redraw) */
    r.generation = 4;
    check(handle_result(&r) == 0, "stale TAG_ART returns 0");
    r.tag = TAG_FEATURED;
    check(handle_result(&r) == 0, "stale TAG_FEATURED returns 0");
    r.tag = TAG_QR;
    check(handle_result(&r) == 0, "stale TAG_QR returns 0");
    r.tag = TAG_RAIL_BG;
    r.generation = S.rail_generation + 1;
    check(handle_result(&r) == 0, "stale TAG_RAIL_BG returns 0");

    /* negative index returns 0 safely */
    r.generation = 5;
    r.index = -1;
    r.tag = TAG_ICON;
    check(handle_result(&r) == 0, "negative index TAG_ICON returns 0");
    r.tag = TAG_ART;
    check(handle_result(&r) == 0, "negative index TAG_ART returns 0");
    r.tag = TAG_RAIL_BG;
    r.generation = S.rail_generation;
    check(handle_result(&r) == 0, "negative index TAG_RAIL_BG returns 0");

    /* TAG_PREFS with pixelShift:false immediately resets offset */
    Result pr = { 0 };
    pr.tag = TAG_PREFS;
    pr.status = 200;
    pr.body = "{\"pixelShift\":false}";
    handle_result(&pr);
    check(S.orbit_off && offset_resets == 1, "TAG_PREFS pixelShift:false resets orbit offset immediately");
    reset();
}

static void test_apps_sig_past_4k(void)
{
    reset();
    /* 128 apps with ~45-byte IDs = ~5.8 KB, exceeding the old 4096-byte apps_sig buffer */
    const size_t cap = 32768;
    char *json1 = malloc(cap), *json2 = malloc(cap);
    size_t p1 = 0, p2 = 0;
    int n = snprintf(json1, cap, "{\"apps\":[");
    if (n > 0 && (size_t)n < cap) p1 = (size_t)n;
    n = snprintf(json2, cap, "{\"apps\":[");
    if (n > 0 && (size_t)n < cap) p2 = (size_t)n;
    for (int i = 0; i < MAX_APPS; i++) {
        n = snprintf(json1 + p1, cap - p1, "%s{\"id\":\"com.example.very.long.webos.application.id.%03d\",\"title\":\"App %d\"}",
                     i ? "," : "", i, i);
        if (n > 0 && (size_t)n < cap - p1) p1 += (size_t)n;
        n = snprintf(json2 + p2, cap - p2, "%s{\"id\":\"com.example.very.long.webos.application.id.%03d%s\",\"title\":\"App %d\"}",
                     i ? "," : "", i, i == MAX_APPS - 1 ? "x" : "", i);
        if (n > 0 && (size_t)n < cap - p2) p2 += (size_t)n;
    }
    snprintf(json1 + p1, cap - p1, "]}");
    snprintf(json2 + p2, cap - p2, "]}");

    check(parse_apps(json1, 0) == 1 && S.napps == MAX_APPS, "parse_apps loads 128 long-ID apps");
    int g1 = S.generation;
    check(parse_apps(json1, 0) == 1 && S.generation == g1, "identical 128-app list skips rebuild");
    check(parse_apps(json2, 0) == 1 && S.generation == g1 + 1, "change in 128th app (>4 KB) triggers rebuild");
    free(json1);
    free(json2);
    reset();
}

/* the inputs' row (inputs.c): off by default, a listed HDMI input stays a tile and Live TV is nowhere; on, both are
 * capsules and out of the grid; what's plugged in rebuilds the list, which one was used last doesn't */
static void test_inputs_row(void)
{
    reset();
    const char *list = "{\"apps\":["
        "{\"id\":\"com.webos.app.livetv\",\"title\":\"Live TV\",\"input\":true,\"listed\":false},"
        "{\"id\":\"com.webos.app.hdmi2\",\"title\":\"HDMI 2\",\"input\":true,\"listed\":true,\"place\":0,\"device\":\"PS5\"},"
        "{\"id\":\"netflix\",\"title\":\"Netflix\"}]}";
    S.inputs_off = 1;
    check(parse_apps(list, 0) == 1 && S.ninputs == 0 && S.nitems == 2, "row off: no capsules, the HDMI input and the app are tiles");
    check(item_app(0) && item_app(1) && strcmp(item_app(0)->id, "com.webos.app.livetv") && strcmp(item_app(1)->id, "com.webos.app.livetv"),
          "row off: Live TV, not an app to show, has no tile");
    check(!strcmp(S.apps[0].id, "com.webos.app.hdmi2") && !strcmp(S.apps[1].id, "netflix") && !strcmp(S.apps[2].id, "com.webos.app.livetv"),
          "S.apps: what webOS lists, in its order, then the inputs it doesn't");
    S.inputs_off = 0;
    inputs_rebuild();
    rebuild_items();
    check(S.ninputs == 2 && S.nitems == 1 && !strcmp(item_app(0)->id, "netflix"), "row on: both inputs in the row, only the app in the grid");
    check(!strcmp(S.apps[S.inputs[1]].device, "PS5"), "an input keeps what's plugged in");
    int g = S.generation;
    const char *active = "{\"apps\":["
        "{\"id\":\"com.webos.app.livetv\",\"title\":\"Live TV\",\"input\":true,\"listed\":false},"
        "{\"id\":\"com.webos.app.hdmi2\",\"title\":\"HDMI 2\",\"input\":true,\"listed\":true,\"place\":0,\"device\":\"PS5\",\"active\":true},"
        "{\"id\":\"netflix\",\"title\":\"Netflix\"}]}";
    check(parse_apps(active, 0) == 1 && S.generation == g && S.apps[S.inputs[1]].active, "the input used last changes in place");
    const char *other = "{\"apps\":["
        "{\"id\":\"com.webos.app.livetv\",\"title\":\"Live TV\",\"input\":true,\"listed\":false},"
        "{\"id\":\"com.webos.app.hdmi2\",\"title\":\"HDMI 2\",\"input\":true,\"listed\":true,\"place\":0,\"device\":\"Switch\"},"
        "{\"id\":\"netflix\",\"title\":\"Netflix\"}]}";
    int ni = 0;
    for (int i = 0; i < S.napps; i++) if (!strcmp(S.apps[i].id, "netflix")) ni = i;
    S.apps[ni].icon_tex = (Tex *)1; /* (a picture it has: kept) */
    check(parse_apps(other, 0) == 1 && S.generation == g && !strcmp(S.apps[S.inputs[1]].device, "Switch"),
          "another device plugged in: the inputs made again in place, the apps not rebuilt");
    check(S.apps[ni].icon_tex == (Tex *)1 && !strcmp(S.apps[ni].id, "netflix"), "and the app keeps its place and its picture");
    const char *behind = "{\"apps\":["
        "{\"id\":\"com.webos.app.livetv\",\"title\":\"Live TV\",\"input\":true,\"listed\":false},"
        "{\"id\":\"com.webos.app.hdmi2\",\"title\":\"SR6010\",\"input\":true,\"listed\":true,\"place\":0},"
        "{\"id\":\"com.webos.app.hdmi2#11#2300\",\"title\":\"Z9X 8K\",\"input\":true},"
        "{\"id\":\"netflix\",\"title\":\"Netflix\"}]}";
    S.zone = ZONE_INPUTS;
    S.input_index = 1;
    check(parse_apps(behind, 0) == 1 && S.generation == g && S.ninputs == 3 && !strcmp(S.apps[S.inputs[2]].title, "Z9X 8K"),
          "a player behind the receiver turned on: one more capsule, no rebuild");
    check(S.input_index == 1 && S.apps[ni].icon_tex == (Tex *)1, "the focus stays on its capsule, the app keeps its picture");
    const char *unplugged = "{\"apps\":["
        "{\"id\":\"com.webos.app.livetv\",\"title\":\"TV en direct\",\"input\":true,\"listed\":false},"
        "{\"id\":\"com.webos.app.hdmi2\",\"title\":\"HDMI 2\"},"
        "{\"id\":\"netflix\",\"title\":\"Netflix\"}]}";
    check(parse_apps(unplugged, 0) == 1 && S.generation == g && S.ninputs == 1 && S.nitems == 2 && !strcmp(item_app(0)->id, "com.webos.app.hdmi2"),
          "a listed HDMI input unplugged: a tile again, in webOS's place, no rebuild");
    check(!strcmp(S.apps[S.inputs[0]].title, "TV en direct"), "Live TV's name in another language: taken in place");
    check(parse_apps(behind, 0) == 1 && S.generation == g && S.ninputs == 3 && S.nitems == 1 && S.apps[ni].icon_tex == (Tex *)1
          && !strcmp(S.apps[S.inputs[0]].id, "com.webos.app.livetv") && !strcmp(S.apps[S.inputs[1]].id, "com.webos.app.hdmi2")
          && !strcmp(S.apps[S.inputs[2]].id, "com.webos.app.hdmi2#11#2300"),
          "plugged in again: a capsule, in the row's order, no rebuild and no picture asked again");
    S.apps[ni].icon_tex = NULL;
    S.zone = ZONE_GRID;
    S.zone = ZONE_INPUTS;
    S.inputs_off = 1;
    inputs_rebuild();
    check(S.ninputs == 0 && S.zone == ZONE_GRID, "turning the row off takes the focus back to the grid");

    /* the row on: an HDMI input webOS lists, out of the grid, keeps its place in the layout when it's saved */
    reset();
    const char *three = "{\"apps\":["
        "{\"id\":\"com.webos.app.hdmi1\",\"title\":\"HDMI 1\",\"input\":true,\"listed\":true,\"place\":0},"
        "{\"id\":\"a\",\"title\":\"A\"},{\"id\":\"b\",\"title\":\"B\"},{\"id\":\"c\",\"title\":\"C\"}]}";
    parse_layout("{\"order\":[\"a\",\"com.webos.app.hdmi1\",\"b\",\"c\"],\"hidden\":[]}");
    S.inputs_off = 0;
    parse_apps(three, 0);
    check(S.ninputs == 1 && S.nitems == 3, "row on: the HDMI input in the row, three tiles");
    save_layout();
    check(S.norder == 4 && !strcmp(S.order[0], "a") && !strcmp(S.order[1], "com.webos.app.hdmi1") && !strcmp(S.order[2], "b"),
          "saving the layout keeps the HDMI input where it was, after A");
    S.inputs_off = 1;
    rebuild_items();
    check(S.nitems == 4 && item_app(1) && !strcmp(item_app(1)->id, "com.webos.app.hdmi1"), "the row off: its tile is back in its place");

    /* The saved layout can arrive after the apps. */
    S.inputs_off = 0;
    inputs_rebuild();
    parse_layout("{\"hidden\":[\"com.webos.app.hdmi1\"]}");
    check(S.ninputs == 0 && S.nitems == 4 && !item_app(3), "a hidden port leaves the row but can be restored from Hidden");
    reset();
    const char *both = "{\"apps\":[{\"id\":\"com.webos.app.hdmi2\",\"title\":\"PS5\",\"input\":true,\"hdmiGrid\":true},"
                       "{\"id\":\"com.webos.app.hdmi1\",\"title\":\"HDMI 1\",\"hdmiGrid\":true},{\"id\":\"a\"}]}";
    parse_layout("{\"order\":[\"a\",\"com.webos.app.hdmi2\",\"com.webos.app.hdmi1\"]}");
    parse_apps(both, 0);
    S.focus = 1;
    move_item_to(0);
    save_layout();
    check(S.norder == 3 && !strcmp(S.order[0], "com.webos.app.hdmi2"), "move port to front without duplicating it");
    check(S.ninputs == 1 && S.nitems == 3 && item_app(0) == &S.apps[S.inputs[0]], "Both shares a port, unplugged is grid only");
    int anim = 0;
    item_app(0)->s = 1;
    inputs_update(0.016f, &anim, 1, 0.35f, 0.7f);
    check(item_app(0)->s == 1, "a capsule's focus animation leaves the tile alone");
    copy_id(S.hidden[S.nhidden++], "com.webos.app.hdmi2");
    save_layout(); /* ACT_HIDE saves before rebuilding */
    check(S.norder == 3, "hiding a port saves its ID just once");
    rebuild_items();
    inputs_rebuild();
    check(S.ninputs == 0 && S.nitems == 3 && !item_app(2), "Hide removes both the tile and capsule");
    parse_apps("{\"apps\":[{\"id\":\"a\"}]}", 0);
    save_layout();
    parse_apps(both, 0);
    check(S.nhidden == 1 && S.ninputs == 0 && !item_app(2), "hidden port stays hidden after Off");
    S.nhidden = 0;
    rebuild_items();
    inputs_rebuild();
    check(S.ninputs == 1 && item_app(0) == &S.apps[S.inputs[0]] && !strcmp(item_app(0)->title, "PS5"), "restore HDMI tile and capsule");
    parse_apps("{\"apps\":[{\"id\":\"a\"}]}", 0);
    save_layout();
    parse_apps(both, 0);
    check(S.nitems == 3 && item_app(1) && !strcmp(item_app(1)->id, "a"), "saving while Off keeps HDMI positions");

    reset();
    const char *devices = "{\"apps\":[{\"id\":\"com.webos.app.livetv\",\"input\":true,\"hdmiGrid\":true},"
        "{\"id\":\"com.webos.app.hdmi3#11#2300\",\"input\":true,\"hdmiGrid\":true},{\"id\":\"a\"}]}";
    parse_layout("{\"order\":[\"com.webos.app.hdmi3#11#2300\",\"com.webos.app.livetv\",\"a\"]}");
    parse_apps(devices, 0);
    parse_apps("{\"apps\":[{\"id\":\"com.webos.app.livetv\",\"input\":true,\"hdmiGrid\":true},{\"id\":\"a\"}]}", 0);
    check(S.nitems == 2 && S.ninputs == 1, "disconnected player leaves both locations");
    save_layout();
    parse_apps("{\"apps\":[{\"id\":\"a\"}]}", 0);
    save_layout();
    parse_apps(devices, 0);
    check(S.nitems == 3 && S.ninputs == 2 && !strcmp(item_app(0)->id, "com.webos.app.hdmi3#11#2300")
          && !strcmp(item_app(1)->id, "com.webos.app.livetv"), "player and Live TV retain their positions after Off");
    reset();
}

static void test_input_icon_replacement(void)
{
    reset();
    parse_apps("{\"apps\":[{\"id\":\"a\",\"icon\":\"/icon/a\"},"
               "{\"id\":\"com.webos.app.livetv\",\"hdmiGrid\":true,\"icon\":\"/icon/tv\"},"
               "{\"id\":\"com.webos.app.hdmi3#11#2300\",\"hdmiGrid\":true,\"icon\":\"/icon/old\"}]}", 0);
    check(pictured.tag == TAG_ICON && pictured.index == 2 && !strcmp(pictured.path, "/icon/old"), "old device icon is pending");
    Result old = { .tag = TAG_ICON, .index = pictured.index, .generation = pictured.generation };
    int requests = pictured.n;
    parse_apps("{\"apps\":[{\"id\":\"a\",\"icon\":\"/icon/a\"},"
               "{\"id\":\"com.webos.app.livetv\",\"hdmiGrid\":true,\"icon\":\"/icon/tv\"},"
               "{\"id\":\"com.webos.app.hdmi3#12#2400\",\"hdmiGrid\":true,\"icon\":\"/icon/new\"}]}", 0);
    check(pictured.n == requests + 1 && pictured.tag == TAG_ICON && pictured.index == 2 && !strcmp(pictured.path, "/icon/new"),
          "only the replacement device requests an icon");
    check(handle_result(&old) == 0 && S.apps[2].icon_state == 1, "old device result cannot affect the replacement");
    unsigned char px[4] = { 255, 255, 255, 255 };
    Result current = { .tag = TAG_ICON, .index = pictured.index, .generation = pictured.generation, .rgba = px, .w = 1, .h = 1 };
    check(handle_result(&current) == 1 && S.apps[2].icon_state == 2, "replacement device accepts its icon result");
    reset();
}

static void test_sort_by_name(void)
{
    static const char list[] = "{\"apps\":["
        "{\"id\":\"com.webos.app.hdmi1\",\"title\":\"HDMI 1\",\"input\":true,\"listed\":true,\"place\":0},"
        "{\"id\":\"com.webos.app.livetv\",\"title\":\"Live TV\",\"input\":true,\"listed\":false},"
        "{\"id\":\"y\",\"title\":\"YouTube\"},{\"id\":\"n\",\"title\":\"netflix\"},{\"id\":\"g\",\"title\":\"Gallery\"},"
        "{\"id\":\"n2\",\"title\":\"Netflix\"},{\"id\":\"a\",\"title\":\"Apple TV\"},{\"id\":\"b\",\"title\":\"Browser\"}]}";
    static const char *const sorted[] = { "a", "g", "com.webos.app.hdmi1", "n", "n2", "y", "b" };
    reset();
    parse_layout("{\"order\":[\"y\",\"n2\",\"g\"],\"hidden\":[\"b\"]}");
    S.inputs_off = 0;
    parse_apps(list, 0);
    check(S.nitems == 6 && !strcmp(item_app(0)->id, "y") && !strcmp(item_app(1)->id, "n2"), "before: the saved order, then webOS's");
    S.focus = 1;
    int sent = posts_sent;
    sort_apps();
    check(posts_sent == sent + 1 && !strcmp(asked.path, "/api/layout"), "sorting saves the layout, once");
    int same = S.norder == 7;
    for (int i = 0; same && i < 7; i++) same = !strcmp(S.order[i], sorted[i]);
    check(same, "sorted whatever the case, the same names in webOS's order, the row's HDMI input in its place, hidden apps last");
    check(S.nitems == 6 && !strcmp(item_app(0)->id, "a") && !strcmp(item_app(4)->id, "y") && S.items[5] == -1, "the tiles too, Hidden at the end");
    check(item_app(S.focus) && !strcmp(item_app(S.focus)->id, "n2"), "the focus stays on its app");
    S.focus = 4;
    move_item_to(0);
    save_layout();
    check(!strcmp(S.order[0], "y") && !strcmp(S.order[1], "a"), "an app can still be moved afterwards");
    S.inputs_off = 1;
    inputs_rebuild();
    rebuild_items();
    check(!strcmp(item_app(3)->id, "com.webos.app.hdmi1"), "the row off: the HDMI input's tile is after Gallery");
    reset();
}

/* Saving replaces the order and what's hidden whole: never before what was saved is known */
static void test_layout_not_in_yet(void)
{
    reset();
    S.next_retry = 0;
    S.layout_tries = 0;
    parse_apps("{\"apps\":[{\"id\":\"b\",\"title\":\"B\"},{\"id\":\"a\",\"title\":\"A\"}]}", 0);
    int sent = posts_sent;
    Result r = { 0 };
    r.tag = TAG_LAYOUT;
    r.status = 503;
    handle_result(&r);
    check(!S.layout_loaded && S.next_retry && S.layout_tries == 1, "a layout that couldn't be had is asked for again");
    r.status = 200;
    r.body = (char *)"[]";
    handle_result(&r);
    check(!S.layout_loaded, "an answer that's no layout isn't taken for an empty one");
    sort_apps();
    save_layout();
    check(posts_sent == sent && !strcmp(item_app(0)->id, "b"), "nothing is sorted or saved until it's in");
    check(!layout_ready() && (Sint32)(SDL_GetTicks() - S.next_retry) >= -1, "trying to change it asks at once");
    r.body = (char *)"{\"order\":[\"b\",\"a\"],\"hidden\":[\"x\"]}";
    handle_result(&r);
    check(layout_ready() && !S.layout_tries, "then it's in");
    sort_apps();
    check(posts_sent == sent + 1 && !strcmp(item_app(0)->id, "a") && S.nhidden == 1, "and it can be sorted, what's hidden kept");
    S.next_retry = 0;
    reset();
}

static void test_sort_inputs_in_both(void)
{
    reset();
    S.layout_loaded = 1;
    S.inputs_off = 0;
    S.inputs_grid = 1;
    parse_apps("{\"apps\":[{\"id\":\"com.webos.app.hdmi1\",\"title\":\"HDMI 1\",\"hdmiGrid\":true},"
               "{\"id\":\"com.webos.app.livetv\",\"title\":\"Live TV\",\"input\":true,\"hdmiGrid\":true},"
               "{\"id\":\"com.webos.app.hdmi2#4#2100\",\"title\":\"PlayStation\",\"input\":true,\"hdmiGrid\":true},"
               "{\"id\":\"y\",\"title\":\"YouTube\"}]}", 0);
    sort_apps();
    check(S.nitems == 4 && !strcmp(item_app(0)->title, "HDMI 1") && !strcmp(item_app(1)->title, "Live TV") &&
          !strcmp(item_app(2)->title, "PlayStation") && !strcmp(item_app(3)->title, "YouTube"),
          "Both sorts unplugged ports, Live TV and downstream devices in the grid");
    check(S.ninputs == 2 && !strcmp(S.apps[S.inputs[0]].title, "Live TV"), "sorting the grid leaves the inputs row alone");
    reset();
}

static void test_sheet_zero_and_empty_split(void)
{
    reset();
    sheet_open("Test");
    sheet_add("Toggle", ACT_SOUNDS, 0, 0);
    sheet_close();
    check(S.sheet.it[0].act == ACT_NONE, "sheet_close zeroes stale SheetItem action");

    /* empty split sheet: Left/Right must not run stale action */
    sheet_open("Settings");
    S.sheet.split = 1;
    S.sheet.side = 0;
    S.sheet.n = 0;
    S.sheet.index = 0;
    actions_run = 0;
    settings_keydown(SDLK_RIGHT);
    check(actions_run == 0, "settings_keydown on empty split sheet does not run actions");
    reset();
}

static void test_access_preferences(void)
{
    reset();
    S.napps = 1;
    S.apps[0].label = r_tex(NULL, 110, 32);
    S.apps[0].big = r_tex(NULL, 220, 64);
    S.apps[0].logo_tex = r_tex(NULL, 100, 100);
    cJSON *prefs = cJSON_Parse("{\"largeText\":1,\"columns\":4,\"showNames\":true,\"highContrast\":true,\"strongFocus\":true,"
                               "\"holdMs\":1000,\"pointerSpeed\":-1,\"slowRepeat\":true,\"accessibilityPreset\":\"read\"}");
    access_read(prefs);
    cJSON_Delete(prefs);
    check(S.large_text == 1 && COLS == 4 && S.show_names && S.high_contrast && S.strong_focus, "readable Home preferences apply together");
    check(!S.apps[0].label && !S.apps[0].big && S.apps[0].logo_tex && S.clock_min == -1, "size changes invalidate text and retain artwork");
    check(HOLD_MS == 1000 && S.pointer_speed == -1 && S.slow_repeat, "remote preferences set input thresholds");
    prefs = cJSON_Parse("{\"largeText\":4,\"columns\":7,\"holdMs\":1,\"pointerSpeed\":-20}");
    access_read(prefs);
    cJSON_Delete(prefs);
    check(!S.large_text && COLS == 6 && HOLD_MS == LONG_PRESS_MS && !S.pointer_speed, "unknown preferences restore safe defaults");
    /* Re-reading an identical or partial preference object must not drop cached app labels. */
    S.apps[0].label = r_tex(NULL, 110, 32);
    S.apps[0].big = r_tex(NULL, 220, 64);
    S.clock_min = 42;
    prefs = cJSON_Parse("{\"sounds\":false}");
    access_read(prefs);
    cJSON_Delete(prefs);
    check(S.apps[0].label && S.apps[0].big && S.clock_min == 42, "unchanged layout prefs keep cached labels and clock");
    reset();
}

static void test_access_actions(void)
{
    reset();
    access_change(ACT_PRESET, 1, 1);
    cJSON *o = cJSON_Parse(posted);
    check(o && S.access_pending && !S.large_text && posts_sent == 1, "preset waits for the service before applying");
    check(jnum(o, "columns") == 4 && jnum(o, "largeText") == 1 && !strcmp(jstr(o, "accessibilityPreset"), "read"),
          "Easy to Read saves the previewed preference set");
    check(cJSON_IsFalse(cJSON_GetObjectItem(o, "pointerOff")) && cJSON_IsFalse(cJSON_GetObjectItem(o, "hideHints")),
          "preset resets pointerOff and hideHints back to visible defaults");
    check(!cJSON_GetObjectItem(o, "spoken") && !cJSON_GetObjectItem(o, "iconLook"), "preset preserves speech and tile appearance");
    cJSON_Delete(o);
    access_change(ACT_PRESET, 2, 1);
    check(posts_sent == 1, "duplicate presses during a save do not race");
    /* Backward stepping on multi-value accessibility steppers (Left arrow) */
    S.access_pending = 0;
    S.large_text = 0;
    access_change(ACT_ACCESS_STEP, 0, -1); /* SIZE: 0 -> 2 */
    o = cJSON_Parse(posted);
    check(o && jnum(o, "largeText") == 2, "Left steps Text size backward from Standard to Extra Large");
    cJSON_Delete(o);
    S.access_pending = 0;
    S.columns = 6;
    access_change(ACT_ACCESS_STEP, 4, -1); /* COUNT: 6 -> 4 */
    o = cJSON_Parse(posted);
    check(o && jnum(o, "columns") == 4, "Left steps Apps per row backward from 6 to 4");
    cJSON_Delete(o);
    S.access_pending = 0;
    S.hold_ms = LONG_PRESS_MS;
    access_change(ACT_ACCESS_STEP, 8, -1); /* HOLD: Standard -> Short */
    o = cJSON_Parse(posted);
    check(o && jnum(o, "holdMs") == 450, "Left steps Hold OK backward from Standard to Short");
    cJSON_Delete(o);
    S.access_pending = 0;
    S.pointer_speed = 0;
    access_change(ACT_ACCESS_STEP, 10, -1); /* SPEED: Standard -> Low */
    o = cJSON_Parse(posted);
    check(o && jnum(o, "pointerSpeed") == -1, "Left steps Pointer sensitivity backward from Standard to Low");
    cJSON_Delete(o);
    S.access_pending = 0;
    /* Verify boolean toggles flip polarity in both directions (regression for On-screen tips / HINTS) */
    S.hide_hints = 0;
    access_change(ACT_ACCESS_STEP, 14, 1); /* HINTS: On -> Off (hideHints: true) */
    o = cJSON_Parse(posted);
    check(o && cJSON_IsTrue(cJSON_GetObjectItem(o, "hideHints")), "On-screen tips toggles from On to Off (hideHints: true)");
    access_read(o);
    cJSON_Delete(o);
    check(S.hide_hints == 1, "access_read applies hideHints: true");
    S.access_pending = 0;
    access_change(ACT_ACCESS_STEP, 14, 1); /* HINTS: Off -> On (hideHints: false) */
    o = cJSON_Parse(posted);
    check(o && cJSON_IsFalse(cJSON_GetObjectItem(o, "hideHints")), "On-screen tips toggles back from Off to On (hideHints: false)");
    access_read(o);
    cJSON_Delete(o);
    check(S.hide_hints == 0, "access_read applies hideHints: false");
    S.access_pending = 0;
    S.pointer_off = 0;
    access_change(ACT_ACCESS_STEP, 11, 1); /* POINTER: On -> Off (pointerOff: true) */
    o = cJSON_Parse(posted);
    check(o && cJSON_IsTrue(cJSON_GetObjectItem(o, "pointerOff")), "Use pointer toggles to pointerOff: true");
    cJSON_Delete(o);
    S.access_pending = 0;
    S.sounds_off = 0;
    access_change(ACT_ACCESS_STEP, 12, 1); /* SOUND: On -> Off (sounds: false) */
    o = cJSON_Parse(posted);
    check(o && cJSON_IsFalse(cJSON_GetObjectItem(o, "sounds")), "Focus sounds toggles to sounds: false");
    cJSON_Delete(o);
    S.access_pending = 0;

    /* Spoken guidance: 150 ms trailing debounce, quote escaping, offscreen guard, and special slots */
    int base_posts = posts_sent;
    S.spoken = 1;
    S.zone = ZONE_RAIL;
    S.nrail = 1;
    strcpy(S.rail[0].name, "A \"title\"");
    access_speak();
    check(posts_sent == base_posts && S.speak_due != 0, "speech waits for focus to settle before posting");
    fake_ticks += 100;
    access_speak();
    check(posts_sent == base_posts, "speech does not fire before the 150 ms debounce expires");
    fake_ticks += 60;
    access_speak();
    access_speak();
    o = cJSON_Parse(posted);
    check(posts_sent == base_posts + 1 && !strcmp(jstr(o, "text"), S.rail[0].name), "announce a title once after settle and escape its quotes");
    cJSON_Delete(o);
    S.offscreen = 1;
    S.zone = ZONE_TOP;
    access_speak();
    fake_ticks += 200;
    access_speak();
    check(posts_sent == base_posts + 1, "never announce a hidden interface");
    S.offscreen = 0;
    access_page(PAGE_AUDIO, 1);
    access_speak();
    fake_ticks += 160;
    access_speak();
    access_speak();
    check(posts_sent == base_posts + 2 && strstr(posted, "Audio & Hints. Spoken guidance, On"), "announce the page and value once");
    /* Rapid row switch during debounce only announces the final settled row */
    S.sheet.index = 0;
    access_speak();
    fake_ticks += 50;
    S.sheet.index = 2;
    access_speak();
    fake_ticks += 160;
    access_speak();
    check(posts_sent == base_posts + 3 && strstr(posted, "On-screen tips, On") && !strstr(posted, "Audio & Hints"),
          "only speak the settled row and do not repeat the heading between rows");
    sheet_close();
    /* Special tiles: Hidden Apps on the grid, + and Reset in CC edit mode */
    S.zone = ZONE_GRID;
    S.nitems = 1;
    S.items[0] = -1;
    S.focus = 0;
    access_speak();
    fake_ticks += 160;
    access_speak();
    check(posts_sent == base_posts + 4 && strstr(posted, "Hidden Apps"), "announce the Hidden Apps tile");
    S.cc.open = 1;
    S.cc.editing = 1;
    S.cc.n = 1;
    S.cc.index = 1;
    access_speak();
    fake_ticks += 160;
    access_speak();
    check(posts_sent == base_posts + 5 && strstr(posted, "Add a Control"), "announce the CC + slot");
    S.cc.index = 2;
    access_speak();
    fake_ticks += 160;
    access_speak();
    check(posts_sent == base_posts + 6 && strstr(posted, "Reset"), "announce the CC Reset slot");
    reset();
}

static void test_cc_adjacent_controls(void)
{
    reset();
    /* Two wide controls above and below a row of four small controls. A
     * center-distance score used to jump over the small row in both directions. */
    const int units[] = { 2, 2, 1, 1, 1, 1, 2, 2 };
    S.cc.n = sizeof units / sizeof units[0];
    for (int i = 0; i < S.cc.n; i++) S.cc.it[i].units = units[i];
    cc_pack();
    S.cc.index = 0;
    cc_move(0, 1);
    check(S.cc.index == 2, "Down from a wide control stops on the first small control underneath");
    cc_move(1, 0);
    check(S.cc.index == 3, "Right reaches the other small control directly underneath");
    cc_move(0, 1);
    check(S.cc.index == 6, "Down from a small control finds the aligned wide control");
    cc_move(0, -1);
    check(S.cc.index == 2, "Up from a wide control also stops at the adjacent small row");
    S.cc.index = 1;
    cc_move(0, 1);
    check(S.cc.index == 4, "the other wide control uses the pair beneath its own columns");
    cc_move(0, -1);
    check(S.cc.index == 1, "Up returns to the original wide control");
    reset();
}

static void test_cc_input_key_gallery_and_pointer(void)
{
    reset();
    const char *ctrl =
        "{\"controls\":[{\"id\":\"network\",\"kind\":\"action\",\"title\":\"Wi-Fi\",\"icon\":\"wifi\",\"size\":\"wide\",\"available\":true}],"
        "\"catalog\":["
        "{\"id\":\"network\",\"title\":\"Wi-Fi\",\"group\":\"Network\",\"sizes\":[\"wide\"],\"available\":true,\"placed\":true,\"icon\":\"wifi\"},"
        "{\"id\":\"hdr\",\"title\":\"Dynamic Tone Mapping\",\"group\":\"Picture\",\"sizes\":[\"wide\"],\"available\":true,\"placed\":false,\"icon\":\"hdr\"}"
        "],"
        "\"inputs\":[{\"appId\":\"com.webos.app.hdmi1\",\"label\":\"HDMI 1\",\"plugged\":true},"
        "{\"appId\":\"com.webos.app.hdmi2\",\"label\":\"HDMI 2\",\"plugged\":false}]}";
    parse_control(ctrl, ++S.cc.asked);

    /* gallery build must not create throwaway textures to measure widths */
    tex_created = tex_freed = 0;
    cc_list_open(3);
    check(S.cc.gal_n == 1 && tex_freed == 0 && tex_created > 0, "cc_gallery_build measures via text_width with zero throwaway textures");

    /* gallery pointer hit-test */
    S.cc.t = 1.0f;
    S.cc.list_index = 0;
    float gx = RIGHT - 680 + S.cc.gal_x[0] + 36, gy = cc_grid_y() + S.cc.gal_y[0] + 36;
    check(cc_list_pointer((int)gx, (int)gy, 1) == 1 && S.cc.list_index == 0, "cc_list_pointer hits gallery item");
    check(cc_list_pointer(10, 10, 1) == 0, "cc_list_pointer misses outside gallery");

    /* input_key while CC is open with a sheet open and a control picked */
    S.cc.open = 1;
    S.cc.list = 0;
    S.cc.editing = 1;
    S.cc.picked = 0;
    sheet_open("Overlay");
    posts_sent = 0;
    input_key();
    check(!S.sheet.open && S.cc.picked < 0 && !S.cc.editing && posts_sent > 0 && S.cc.list == 2,
          "input_key dismisses sheet, commits picked tile, exits editing, and opens Inputs");

    /* Inputs list pointer hit-test */
    float lx = cc_grid_x() + 100, ly0 = cc_grid_y() + CC_LIST_HEAD + 10, ly1 = ly0 + CC_LIST_ROW_H + CC_LIST_GAP;
    check(cc_list_pointer((int)lx, (int)ly1, 1) == 1 && S.cc.list_index == 1, "cc_list_pointer selects second input row");
    check(cc_list_pointer((int)lx, (int)ly0, 1) == 1 && S.cc.list_index == 0, "cc_list_pointer selects first input row");
    check(cc_list_pointer(50, 50, 1) == 0, "cc_list_pointer misses outside Inputs list");
    S.cc.t = 0.5f;
    float scale = 0.88f, anchor_y = TOP_Y + BAR / 2.0f;
    check(cc_list_pointer(RIGHT + (lx - RIGHT) * scale, anchor_y + (ly1 - anchor_y) * scale - 9, 1) &&
          S.cc.list_index == 1, "the pointer follows a list row while the panel scales in");
    S.reduce_motion = 1;
    check(cc_list_pointer(lx, ly0, 1) && S.cc.list_index == 0, "Reduce Motion fades the panel without transforming its hit areas");
    reset();
}

/* an answer from the service: its request's tag, index and generation, as net.c gives them back */
static void answer(int tag, int index, int generation, int status, const char *body)
{
    Result r = { 0 };
    r.tag = tag, r.index = index, r.generation = generation, r.status = status;
    r.body = (char *)body;
    handle_result(&r);
}

/* OK on a card whose title the service doesn't know: its app opens, as from any card. The answer can take long. */
static void test_resume_unknown(void)
{
    reset();
    copy_id(S.resume_app, "org.jellyfin.webos");
    int before = posts_sent;
    S.offscreen = 1;
    answer(TAG_RESUME, 0, 0, 404, "{}");
    check(posts_sent == before, "nothing opens over what was opened meanwhile");
    S.offscreen = 0;
    answer(TAG_RESUME, 0, 0, 404, "{}");
    check(posts_sent == before + 1 && !strcmp(asked.path, "/api/launch") && strstr(posted, "org.jellyfin.webos"), "a title that isn't known: its app opens");
    reset();
}

/* a Control Center as the service says it: Sleep Timer at a size, Mute on or off, Dynamic Tone Mapping placed or
 * not, and one input or two */
static const char *control_state(const char *size, int mute_on, int hdr, int inputs)
{
    static char json[1600];
    snprintf(json, sizeof json,
             "{\"controls\":[{\"id\":\"sleep\",\"kind\":\"stepper\",\"title\":\"Sleep Timer\",\"value\":\"Off\",\"icon\":\"sleep\",\"size\":\"%s\",\"available\":true},"
             "{\"id\":\"mute\",\"kind\":\"switch\",\"title\":\"Mute\",\"value\":\"\",\"icon\":\"mute\",\"size\":\"small\",\"on\":%s,\"available\":true}%s],"
             "\"catalog\":["
             "{\"id\":\"sleep\",\"title\":\"Sleep Timer\",\"group\":\"General\",\"sizes\":[\"small\",\"wide\"],\"available\":true,\"placed\":true,\"icon\":\"sleep\"},"
             "{\"id\":\"mute\",\"title\":\"Mute\",\"group\":\"Sound\",\"sizes\":[\"small\",\"wide\"],\"available\":true,\"placed\":true,\"icon\":\"mute\"},"
             "{\"id\":\"hdr\",\"title\":\"Dynamic Tone Mapping\",\"group\":\"Picture\",\"sizes\":[\"wide\"],\"available\":true,\"placed\":%s,\"icon\":\"hdr\"}],"
             "\"inputs\":[{\"appId\":\"com.webos.app.hdmi1\",\"label\":\"HDMI 1\",\"plugged\":true}%s]}",
             size, mute_on ? "true" : "false",
             hdr ? ",{\"id\":\"hdr\",\"kind\":\"switch\",\"title\":\"Dynamic Tone Mapping\",\"value\":\"\",\"icon\":\"hdr\",\"size\":\"wide\",\"on\":true,\"available\":true}" : "",
             hdr ? "true" : "false", inputs > 1 ? ",{\"appId\":\"com.webos.app.hdmi2\",\"label\":\"HDMI 2\",\"plugged\":false}" : "");
    return json;
}

/* The Control Center's list is changed here (a size, a move, one added, one removed) while an answer is on its way:
 * that answer is the list from before the change, and must not put it back. The save that follows each change
 * answers with the list as it is then. */
static void test_cc_older_answers(void)
{
    reset();
    cc_ask(CC_QUIET);
    check(!strcmp(asked.path, "/api/control") && asked.tag == TAG_CONTROL && asked.index == CC_QUIET, "the controls are asked for quietly as Home+ starts");
    cc_open();
    check(!strcmp(asked.path, "/api/control") && asked.tag == TAG_CONTROL && asked.index == CC_LOOK, "opening the Control Center asks for them");
    answer(TAG_CONTROL, CC_LOOK, asked.generation, 200, control_state("small", 0, 0, 1));
    check(S.cc.n == 2 && S.cc.it[0].units == 1 && !S.cc.it[1].on && S.cc.ninputs == 1, "the opening's answer is the list on show");

    /* Mute is switched, and its answer is still on its way when Sleep Timer is made Wide */
    S.cc.index = 1;
    cc_activate();
    int ran = asked.generation;
    check(strstr(posted, "\"run\"") != NULL, "OK on a switch asks the service to switch it");
    S.cc.index = 0;
    cc_resize(2);
    int saved = asked.generation;
    check(S.cc.it[0].units == 2 && strstr(posted, "\"layout\"") && strstr(posted, "\"wide\"") && saved != ran,
          "a new size is saved, in a request that says the list has changed");
    answer(TAG_CONTROL, CC_DO, ran, 200, control_state("small", 1, 0, 2));
    check(S.cc.n == 2 && S.cc.it[0].units == 2, "an answer from before a new size doesn't put the old one back");
    check(S.cc.ninputs == 2, "...but what isn't the list is taken from it: the inputs");
    answer(TAG_CONTROL, CC_DO, saved, 200, control_state("wide", 1, 0, 2));
    check(S.cc.it[0].units == 2 && S.cc.it[1].on, "the save's own answer is the list from then on");

    /* one is moved (picked up, a place right, put down), with an answer from before on its way */
    cc_ask(CC_LOOK);
    int old = asked.generation;
    S.cc.editing = 1;
    S.cc.index = 0;
    cc_activate();
    cc_move(1, 0);
    cc_activate();
    saved = asked.generation;
    check(S.cc.picked < 0 && !strcmp(S.cc.it[0].id, "mute") && !strcmp(S.cc.it[1].id, "sleep") && saved != old, "a control is moved, and the list saved");
    answer(TAG_CONTROL, CC_LOOK, old, 200, control_state("wide", 1, 0, 2));
    check(!strcmp(S.cc.it[0].id, "mute") && !strcmp(S.cc.it[1].id, "sleep"), "an answer from before a move doesn't undo it");

    /* one is added from the gallery */
    cc_ask(CC_LOOK);
    old = asked.generation;
    cc_add(2);
    saved = asked.generation;
    check(S.cc.n == 3 && !strcmp(S.cc.it[2].id, "hdr") && saved != old, "a control is added, and the list saved");
    answer(TAG_CONTROL, CC_LOOK, old, 200, control_state("wide", 1, 0, 2));
    check(S.cc.n == 3 && !strcmp(S.cc.it[2].id, "hdr"), "an answer from before one was added doesn't take it off");

    /* ...and removed again */
    cc_ask(CC_LOOK);
    old = asked.generation;
    S.cc.index = 2;
    cc_remove();
    saved = asked.generation;
    check(S.cc.n == 2 && saved != old, "a control is removed, and the list saved");
    answer(TAG_CONTROL, CC_LOOK, old, 200, control_state("wide", 1, 1, 2));
    check(S.cc.n == 2, "an answer from before one was removed doesn't bring it back");

    /* What there's no room for changes nothing, so an answer on its way is still the list. The grid is full: the
     * three in its first row (Sleep Timer and Mute small, Dynamic Tone Mapping wide), six Large ones in the six under it. */
    answer(TAG_CONTROL, asked.index, asked.generation, 200, control_state("small", 0, 1, 1));
    for (int i = 0; i < 6; i++) {
        CCItem *c = &S.cc.it[S.cc.n++];
        memset(c, 0, sizeof *c);
        snprintf(c->id, sizeof c->id, "large%d", i);
        c->units = 4;
        c->available = 1;
    }
    cc_pack();
    check(S.cc.n == 9 && cc_placed() == 9 && S.cc.plus_row < 0, "the grid is full, every control on it");
    cc_ask(CC_LOOK);
    old = asked.generation;
    int edited = S.cc.edited, posts = posts_sent;
    S.cc.index = 0;
    cc_resize(3);
    check(S.cc.edited == edited && posts_sent == posts, "a size that isn't one changes nothing");
    cc_resize(2);
    check(S.cc.it[0].units == 1 && cc_placed() == 9 && S.cc.edited == edited && posts_sent == posts && S.cc.problem != NULL,
          "a size there's no room for is said, and changes nothing");
    cc_add(2);
    check(S.cc.n == 9 && cc_placed() == 9 && S.cc.edited == edited && posts_sent == posts, "nor does a control there's no room for");
    answer(TAG_CONTROL, CC_LOOK, old, 200, control_state("small", 1, 1, 1));
    check(S.cc.n == 3 && S.cc.it[1].on, "with nothing changed here, the answer that was on its way is the list");
    reset();
}

/* a stepper as the service says it: quick, with only the change in what it knew */
static const char *stepper_state(const char *value, int quick)
{
    static char json[500];
    snprintf(json, sizeof json, "{\"controls\":[{\"id\":\"brightness\",\"kind\":\"stepper\",\"title\":\"OLED Brightness\",\"value\":\"%s\","
             "\"icon\":\"brightness\",\"size\":\"wide\",\"available\":true}],\"catalog\":[],\"inputs\":[],"
             "\"picture\":{\"mode\":\"%s\",\"modes\":[{\"id\":\"cinema\",\"label\":\"Cinema\"},{\"id\":\"vivid\",\"label\":\"Vivid\"}]}%s}",
             value, quick ? "vivid" : "cinema", quick ? ",\"quick\":true" : "");
    return json;
}

/* A control's new value shows as soon as the TV has taken it, before the rest of its state is read again. Several
 * requests are then on their way at once, and may be answered in any order: what's on show never goes back. */
static void test_cc_quick_answers(void)
{
    reset();
    cc_open();
    int opening = asked.generation;
    answer(TAG_CONTROL, CC_LOOK, opening, 200, stepper_state("10", 0));
    S.cc.index = 0;
    cc_ask(CC_LOOK); /* one more on its way, from before the press */
    int before = asked.generation;
    cc_activate();
    int first = asked.generation;
    cJSON *sent = cJSON_Parse(posted);
    check(sent && cJSON_IsTrue(cJSON_GetObjectItem(sent, "quick")) && !strcmp(jstr(sent, "action"), "run") && !strcmp(jstr(sent, "value"), "brightness"),
          "OK on a stepper asks for its new value without waiting for the rest");
    cJSON_Delete(sent);
    answer(TAG_CONTROL, CC_DO, first, 200, stepper_state("20", 1));
    check(!strcmp(S.cc.it[0].value_s, "20") && S.cc.mode == 1, "it shows");
    int state = asked.generation;
    check(state > first && asked.index == CC_QUIET && !strcmp(asked.path, "/api/control"), "and the TV's own state is asked for, quietly");
    answer(TAG_CONTROL, CC_LOOK, before, 200, stepper_state("10", 0));
    check(!strcmp(S.cc.it[0].value_s, "20") && S.cc.mode == 1, "an answer from before the press doesn't take it back");

    /* pressed again before that state is in, then again; the answers come in another order */
    cc_activate();
    int second = asked.generation;
    cc_activate();
    int third = asked.generation;
    answer(TAG_CONTROL, CC_QUIET, state, 200, stepper_state("20", 0));
    check(!strcmp(S.cc.it[0].value_s, "20") && asked.generation == third, "the state after the first press; nothing more to ask");
    answer(TAG_CONTROL, CC_DO, third, 200, stepper_state("40", 1));
    int last = asked.generation;
    check(!strcmp(S.cc.it[0].value_s, "40") && last > third, "the third press's value, and the state after it is asked for");
    answer(TAG_CONTROL, CC_DO, second, 200, stepper_state("30", 1));
    check(!strcmp(S.cc.it[0].value_s, "40") && asked.generation > last, "the second's comes too late to show, but that state may be from before its change: asked for again");
    int after = asked.generation;
    answer(TAG_CONTROL, CC_QUIET, last, 200, stepper_state("30", 0));
    check(!strcmp(S.cc.it[0].value_s, "40"), "...and the one before isn't taken");
    answer(TAG_CONTROL, CC_QUIET, after, 200, stepper_state("40", 0));
    check(!strcmp(S.cc.it[0].value_s, "40") && S.cc.mode == 0 && asked.generation == after, "the state after them all, with what else had changed");

    /* refused: the control shakes, though another answer came first */
    cc_ask(CC_QUIET);
    int quiet = asked.generation;
    cc_activate();
    int refused = asked.generation;
    answer(TAG_CONTROL, CC_QUIET, quiet, 200, stepper_state("40", 0));
    check(!S.cc.it[0].shake && S.cc.ran == 0, "an answer to something else isn't the control's");
    answer(TAG_CONTROL, CC_DO, refused, 500, "");
    check(S.cc.it[0].shake && S.cc.problem && S.cc.ran < 0 && asked.generation > refused, "the TV refused it: it shakes, says so, and how things are is asked for");
    cc_problem(NULL);
    reset();
}

/* A control the TV takes long over, with others used meanwhile: how the TV is, is asked for once more when it's done,
 * whatever was answered before. (It stayed at its old value until the next press.) */
static void test_cc_slow_control(void)
{
    static const char *const capture[] = { "Off", "On" }; /* (the stepper's value, for one of two) */
    reset();
    cc_open();
    answer(TAG_CONTROL, asked.index, asked.generation, 200, stepper_state(capture[0], 0));
    S.cc.index = 0;
    cc_activate();
    int slow = asked.generation;
    cc_post("{\"action\":\"pictureMode\",\"value\":\"vivid\"}");
    int quick = asked.generation;
    answer(TAG_CONTROL, CC_DO, quick, 200, stepper_state(capture[0], 1));
    int state = asked.generation;
    check(state > quick, "something quicker is answered: the TV's state is asked for");
    answer(TAG_CONTROL, CC_QUIET, state, 200, stepper_state(capture[0], 0));
    answer(TAG_CONTROL, CC_DO, slow, 200, stepper_state(capture[1], 1));
    check(asked.generation > state && asked.index == CC_QUIET, "the slow one is done: asked for again");
    answer(TAG_CONTROL, asked.index, asked.generation, 200, stepper_state(capture[1], 0));
    check(!strcmp(S.cc.it[0].value_s, capture[1]), "and it's on show");

    /* closed and opened again meanwhile: the state asked for then is from before it was done, and answered after */
    cc_activate();
    slow = asked.generation;
    cc_close();
    cc_open();
    int opening = asked.generation;
    answer(TAG_CONTROL, CC_DO, slow, 200, stepper_state(capture[0], 1));
    check(!strcmp(S.cc.it[0].value_s, capture[0]) && asked.generation > opening, "opened again, it's done: on show, and the TV's state asked for");
    state = asked.generation;
    answer(TAG_CONTROL, CC_LOOK, opening, 200, stepper_state(capture[1], 0));
    check(!strcmp(S.cc.it[0].value_s, capture[0]), "the opening's state, from before, doesn't undo it");
    answer(TAG_CONTROL, CC_QUIET, state, 200, stepper_state(capture[0], 0));
    check(!strcmp(S.cc.it[0].value_s, capture[0]) && asked.generation == state, "nor does anything after");

    /* an answer in full (the service had no state to put the change in): the TV's own, so that's all; unless it's late */
    cc_activate();
    int full = asked.generation;
    answer(TAG_CONTROL, CC_DO, full, 200, stepper_state(capture[1], 0));
    check(!strcmp(S.cc.it[0].value_s, capture[1]) && asked.generation == full, "an answer in full: nothing more to ask");
    cc_activate();
    slow = asked.generation;
    cc_ask(CC_LOOK);
    answer(TAG_CONTROL, CC_LOOK, asked.generation, 200, stepper_state(capture[1], 0));
    state = asked.generation;
    answer(TAG_CONTROL, CC_DO, slow, 200, stepper_state(capture[0], 0));
    check(asked.generation > state, "one in full that's late isn't shown, so it's asked for");
    answer(TAG_CONTROL, asked.index, asked.generation, 200, stepper_state(capture[0], 0));

    /* the last thing asked is refused, whatever it was: what's before it still counts */
    cc_activate();
    slow = asked.generation;
    cc_post("{\"action\":\"pictureMode\",\"value\":\"vivid\"}");
    int refused = asked.generation;
    said[0] = 0;
    answer(TAG_CONTROL, CC_DO, slow, 200, stepper_state(capture[1], 1));
    check(!strcmp(S.cc.it[0].value_s, capture[1]) && asked.generation == refused, "one more on its way: the state isn't asked for yet");
    answer(TAG_CONTROL, CC_DO, refused, 500, "");
    check(said[0] && asked.generation > refused && asked.index == CC_QUIET, "that's refused: said, and then it is");
    state = asked.generation;
    said[0] = 0;
    answer(TAG_CONTROL, CC_QUIET, state, 500, "");
    check(!said[0] && asked.generation == state, "and if that fails, it's not said nor asked for again");
    reset();
}

/* The TV's own state isn't the last word when something else was done after it was read. */
static void test_cc_own_state_from_before(void)
{
    static const char *const capture[] = { "Off", "On" };
    reset();
    cc_open();
    answer(TAG_CONTROL, asked.index, asked.generation, 200, stepper_state(capture[0], 0));

    /* a slow control, and a later one answered in full: the slow one is done, and answered, in between */
    S.cc.index = 0;
    cc_activate();
    int slow = asked.generation;
    cc_post("{\"action\":\"pictureMode\",\"value\":\"vivid\"}");
    int full = asked.generation;
    answer(TAG_CONTROL, CC_DO, slow, 200, stepper_state(capture[1], 1));
    check(!strcmp(S.cc.it[0].value_s, capture[1]) && asked.generation == full, "the slow one is done, with one more on its way");
    answer(TAG_CONTROL, CC_DO, full, 200, stepper_state(capture[0], 0));
    int state = asked.generation;
    check(state > full && asked.index == CC_QUIET, "that one's state was read before the slow one was done: it's asked for again");
    answer(TAG_CONTROL, CC_QUIET, state, 200, stepper_state(capture[1], 0));
    check(!strcmp(S.cc.it[0].value_s, capture[1]) && asked.generation == state, "and the slow one's value is on show");
    cc_activate();
    full = asked.generation;
    answer(TAG_CONTROL, CC_DO, full, 200, stepper_state(capture[0], 0));
    check(!strcmp(S.cc.it[0].value_s, capture[0]) && asked.generation == full, "that's settled: the next one answered in full is the last word again");

    /* closed and opened again while a control is on its way: the state asked for then, read before it was done, comes last */
    cc_activate();
    full = asked.generation;
    cc_close();
    cc_open();
    int opening = asked.generation;
    answer(TAG_CONTROL, CC_DO, full, 200, stepper_state(capture[1], 0));
    check(!strcmp(S.cc.it[0].value_s, capture[1]) && asked.generation == opening, "done, with how the TV is after it: nothing more to ask");
    answer(TAG_CONTROL, CC_LOOK, opening, 200, stepper_state(capture[0], 0));
    check(!strcmp(S.cc.it[0].value_s, capture[1]), "the opening's state, from before, doesn't undo it");
    reset();
}

/* A control pressed, then held and moved before the TV has done it: the state asked for as the answer comes is from
 * before the list is saved, and doesn't undo the move. (It did, until the save was answered.) */
static void test_cc_moved_meanwhile(void)
{
    reset();
    cc_open();
    answer(TAG_CONTROL, asked.index, asked.generation, 200, control_state("small", 0, 0, 1));
    S.cc.index = 1;
    cc_activate();
    int press = asked.generation;
    S.cc.editing = 1;
    S.cc.index = 0;
    cc_activate();
    cc_move(1, 0);
    char quick[1700];
    snprintf(quick, sizeof quick, "{\"quick\":true,%s", control_state("small", 1, 0, 1) + 1);
    answer(TAG_CONTROL, CC_DO, press, 200, quick);
    int state = asked.generation;
    check(state > press && S.cc.picked == 1 && !strcmp(S.cc.it[0].id, "mute"), "the press is answered while a control is held: it stays where it is");
    cc_activate(); /* put down */
    int saved = asked.generation;
    check(saved > state && asked.index == CC_DO && strstr(posted, "\"layout\""), "put down, the list is saved");
    answer(TAG_CONTROL, CC_QUIET, state, 200, control_state("small", 1, 0, 2));
    check(!strcmp(S.cc.it[0].id, "mute") && !strcmp(S.cc.it[1].id, "sleep") && S.cc.ninputs == 2, "a state from before the save has the old list: it isn't taken");
    answer(TAG_CONTROL, CC_DO, saved, 500, "");
    check(asked.generation > saved, "the save is refused: the list there is is asked for");
    answer(TAG_CONTROL, asked.index, asked.generation, 200, control_state("small", 1, 0, 2));
    check(!strcmp(S.cc.it[0].id, "sleep"), "and shown");
    reset();
}

/* A TV with three controls, the second of which changes the third. They're pressed, moved and looked at again at random,
 * and what's asked of it is done, read and answered in any order, now and then refused, or answered in full. Whenever
 * everything is answered, what's on show is how the TV is. */
enum { TVC = 3 };
typedef struct { int index, number, run, saves, full, refused, read, was, value[TVC], order[TVC]; } TvReq;
static struct {
    int on, n, changes, value[TVC], known[TVC], order[TVC]; /* known: as the service has it, for a quick answer */
    TvReq req[64];                                          /* what's on its way */
} tv;

/* Chance, the same on every computer (rand() isn't: an order that went wrong on a Mac never came up in CI) */
static Uint32 dice;
static int roll(int sides) /* 0 to sides - 1 */
{
    dice ^= dice << 13, dice ^= dice >> 17, dice ^= dice << 5;
    return (int)(dice % (Uint32)sides);
}

static void tv_asked(int tag, int index, int generation, const char *body)
{
    if (home_asked) { home_asked(tag, index, generation, body); return; }
    if (!tv.on || tag != TAG_CONTROL) return;
    if (tv.n == 64) {
        check(0, "no more than 64 on their way");
        return;
    }
    TvReq *r = &tv.req[tv.n++];
    memset(r, 0, sizeof *r);
    r->index = index, r->number = generation, r->run = -1;
    r->was = tv.changes;
    if (!body) return;
    char id[24];
    for (int c = 0; c < TVC; c++) {
        snprintf(id, sizeof id, "\"value\":\"c%d\"", c);
        if (strstr(body, id)) r->run = c;
    }
    r->saves = r->run < 0;
    for (int c = 0; r->saves && c < TVC; c++) { /* (where each is among them) */
        const char *at[TVC];
        for (int k = 0; k < TVC; k++) snprintf(id, sizeof id, "\"id\":\"c%d\"", k), at[k] = strstr(body, id);
        int place = 0;
        for (int k = 0; k < TVC; k++) place += at[k] < at[c];
        r->order[place] = c;
    }
    r->full = r->saves || roll(4) == 0;
    r->refused = roll(12) == 0;
}

/* What r will be answered with: how it is at this moment, or as far as the service knows */
static void tv_says(TvReq *r, const int *values)
{
    memcpy(r->value, values, sizeof r->value);
    memcpy(r->order, tv.order, sizeof r->order);
    r->read = 1;
}

/* One of those on their way, whichever, goes a step further: the TV does it, how it is then is read, it's answered (0:
 * there's none) */
static int tv_next(void)
{
    if (!tv.n) return 0;
    TvReq *r = &tv.req[roll(tv.n)];
    if (!r->refused && (r->run >= 0 || r->saves)) {
        if (r->run >= 0) tv.known[r->run] = ++tv.value[r->run];
        else memcpy(tv.order, r->order, sizeof tv.order);
        if (r->run == 1) tv.value[2] += 10;
        r->run = -1, r->saves = 0, r->was = ++tv.changes;
        if (!r->full) tv_says(r, tv.known);
        return 1;
    }
    if (!r->refused && !r->read) {
        if (r->was == tv.changes) memcpy(tv.known, tv.value, sizeof tv.known);
        tv_says(r, tv.value);
        r->full = 1;
        return 1;
    }
    if (roll(3)) return 1; /* (an answer can be long on its way) */
    TvReq a = *r;
    *r = tv.req[--tv.n];
    char json[700] = "{", part[160];
    if (!a.full) append(json, sizeof json, "\"quick\":true,");
    append(json, sizeof json, "\"controls\":[");
    for (int c = 0; c < TVC; c++) {
        snprintf(part, sizeof part, "%s{\"id\":\"c%d\",\"kind\":\"stepper\",\"title\":\"C\",\"value\":\"%d\",\"icon\":\"timer\",\"size\":\"small\",\"available\":true}",
                 c ? "," : "", a.order[c], a.value[a.order[c]]);
        append(json, sizeof json, part);
    }
    append(json, sizeof json, "],\"catalog\":[],\"inputs\":[]}");
    answer(TAG_CONTROL, a.index, a.number, a.refused ? 500 : 200, a.refused ? "{}" : json);
    return 1;
}

static void test_cc_random_answers(void)
{
    int values = 0, orders = 0, settled = 0, pressed = 0, moved = 0;
    for (int run = 1; run <= 3000; run++) {
        dice = (Uint32)run * 2654435761u; /* (never 0) */
        reset();
        memset(&tv, 0, sizeof tv);
        for (int c = 0; c < TVC; c++) tv.order[c] = c;
        tv.on = 1;
        cc_open();
        while (tv_next()) {}
        for (int k = 0; k < 14; k++) {
            for (int n = roll(4); n > 0; n--) tv_next();
            int what = roll(8);
            if (S.cc.picked >= 0) { /* one is held: moved, or put down */
                if (what < 5) cc_move(what % 2 ? 1 : -1, 0), moved++;
                else cc_activate(), S.cc.editing = 0;
            } else if (!what) {
                cc_close();
                cc_open();
            } else {
                S.cc.editing = what == 1;
                S.cc.index = roll(TVC);
                cc_activate();
                pressed++;
            }
            if (k < 13 && (S.cc.picked >= 0 || roll(2))) continue;
            if (S.cc.picked >= 0) cc_activate();
            while (tv_next()) {}
            int value = S.cc.n != TVC, order = 0;
            for (int i = 0; i < S.cc.n; i++) {
                int c = S.cc.it[i].id[1] - '0';
                value |= atoi(S.cc.it[i].value_s) != tv.value[c], order |= c != tv.order[i];
            }
            values += value, orders += order, settled++;
        }
    }
    tv.on = 0;
    char what[180];
    snprintf(what, sizeof what, "%d presses and %d moves at random: %d of the %d times everything is answered a value isn't the TV's, and %d times the list",
             pressed, moved, values, settled, orders);
    check(!values && !orders && pressed > 10000 && moved > 3000, what);
    reset();
}

/* The service isn't up yet: it's looked for often, and at once when the bus has heard from it */
static void test_waiting_for_the_service(void)
{
#define ROOT_SAYS(yes) "{\"id\":\"" SERVICE_ID "\",\"version\":\"1\",\"elevated\":" yes ",\"homeMode\":\"watch\",\"homeAsked\":true,\"onboarded\":true}"
    reset();
    S.setup = SETUP_CHECK;
    S.setup_since = 0;
    S.elevate_tries = 0;
    S.setup_retry = 0;
    pings = elevations = asked_all = 0;
    answer(TAG_STATUS, 0, 0, 0, NULL);
    check(pings == 1 && S.setup_retry && S.setup_retry - fake_ticks <= 250, "nothing answers: it's started, and looked for again soon");
    check(S.setup == SETUP_CHECK && !S.sheet.open, "with no screen about it for a moment's wait");
    memset(&asked, 0, sizeof asked);
    answer(TAG_WAKE, 0, 0, 0, NULL);
    check(!asked.path[0] && S.setup_retry, "a ping that failed says nothing");
    answer(TAG_WAKE, 0, 0, 200, NULL);
    check(!strcmp(asked.path, "/api/status") && !S.setup_retry, "one that's answered: it's asked at once");
    memset(&asked, 0, sizeof asked);
    answer(TAG_WAKE, 0, 0, 200, NULL);
    check(!asked.path[0], "once");

    for (int slow = 0; slow <= 2000; slow += 2000) { /* (each look takes no time, then 2 s) */
        setup_retry_now();
        Uint32 since = fake_ticks;
        while (S.setup != SETUP_FAILED && fake_ticks - since < 60000) {
            if (fake_ticks - since >= 1500 && fake_ticks - since < 20000) check(S.setup == SETUP_STARTING && S.sheet.open && S.sheet.locked, "after a second it says what it waits for");
            fake_ticks += slow;
            answer(TAG_STATUS, 0, 0, 0, NULL);
            fake_ticks += LOOK_MS;
        }
        check(fake_ticks - since >= 20000 && fake_ticks - since <= 30000, "it isn't given up before 20 seconds, nor waited for much longer");
        check(S.sheet.open && S.sheet.n == 1, "then there's Try Again");
    }

    setup_retry_now();
    answer(TAG_STATUS, 0, 0, 200, ROOT_SAYS("false"));
    check(S.setup == SETUP_ELEVATING && elevations == 1 && !asked_all, "up, but not root: permission is asked for");
    answer(TAG_ELEVATE, 0, 0, 200, "{\"returnValue\":true}");
    check(S.setup == SETUP_RESTARTING && S.setup_retry - fake_ticks <= 250, "given: it starts again, and is looked for");
    for (int i = 0; i < 5000 / LOOK_MS; i++) answer(TAG_STATUS, 0, 0, 200, ROOT_SAYS("false")), fake_ticks += LOOK_MS;
    check(S.setup == SETUP_RESTARTING && elevations == 1, "the one from before may answer for some seconds yet");
    answer(TAG_STATUS, 0, 0, 200, ROOT_SAYS("true"));
    check(S.setup == SETUP_DONE && asked_all == 1 && !(S.sheet.open && S.sheet.locked), "root: the home screen");
    reset();

    /* up, but with no apps to give yet */
    S.setup = SETUP_DONE;
    S.none_since = 0;
    S.toast_until = 0;
    Uint32 since = fake_ticks;
    answer(TAG_APPS, 0, 0, 0, NULL);
    check(!S.toast_until && S.next_retry && S.next_retry - fake_ticks <= APPS_AGAIN_MS + 1, "no apps: asked for again soon, and nothing said for a moment's wait");
    while (S.setup != SETUP_FAILED && fake_ticks - since < 60000) {
        fake_ticks += APPS_AGAIN_MS + 700;
        S.next_retry = 0;
        answer(TAG_APPS, 0, 0, 0, NULL);
        if (S.setup != SETUP_FAILED) check((Sint32)(S.toast_until - fake_ticks) > 100000 && S.next_retry, "then it says so, and goes on asking");
    }
    check(fake_ticks - since >= 20000 && fake_ticks - since <= 22000 && !S.next_retry, "for 20 seconds, however slow the answers");
    reset();
}

/* The service gives the list it had at once, and says so when there's another: it's asked for again */
static void test_another_list(void)
{
    reset();
    memset(&asked, 0, sizeof asked);
    answer(TAG_EVENTS, 0, 0, 200, "{\"events\":[\"rest\"]}");
    check(S.rest_asked, "the service waits to be told that nobody's at the remote");
    answer(TAG_EVENTS, 0, 0, 200, "{\"events\":[\"prefs\"]}");
    check(strcmp(asked.path, "/api/continue?source=stremio") != 0, "not for anything else");
    answer(TAG_EVENTS, 0, 0, 200, "{\"events\":[\"continue\"]}");
    check(!strcmp(asked.path, "/api/continue?source=stremio") && asked.tag == TAG_STREMIO, "Continue Watching is another list: asked for again");

    /* with popular titles on show, which come from no source of Continue Watching's (its name was read past the end) */
    S.napps = S.nitems = 1;
    copy_id(S.apps[0].id, "netflix");
    S.apps[0].feat = 2;
    check(want_source() == SRC_FEATURED, "an app's popular titles are on show");
    memset(&asked, 0, sizeof asked);
    answer(TAG_EVENTS, 0, 0, 200, "{\"events\":[\"continue\"]}");
    check(!strcmp(asked.path, "/api/continue?source=stremio") && S.rail_req == SRC_STREMIO, "Stremio's list alone is asked for");
    reset();
}

/* What's known of a release is asked for as Home+ starts, and then when the service says there's news of one: the
 * answer that was on its way by then may be from before it, whichever comes first */
static void test_release_news(void)
{
    static const char idle[] = "{\"returnValue\":true,\"phase\":\"idle\",\"currentVersion\":\"0.32.0\",\"automatic\":true}";
    static const char ready[] = "{\"returnValue\":true,\"phase\":\"ready\",\"currentVersion\":\"0.32.0\",\"upstreamVersion\":\"0.33.0\",\"automatic\":true}";
    reset();
    S.setup = SETUP_DONE;
    S.onboarded = 1;
#define ASKED() (!strcmp(asked.path, "/api/updates") && asked.tag == TAG_UPDATES)
    updates_tick();
    check(ASKED(), "asked for as it starts");
    answer(TAG_UPDATES, 0, asked.generation, 200, idle);
    memset(&asked, 0, sizeof asked);
    fake_ticks += 5 * 60 * 1000;
    updates_tick();
    check(!ASKED(), "not every minute");

    answer(TAG_EVENTS, 0, 0, 200, "{\"events\":[\"release\"]}");
    updates_tick();
    check(ASKED(), "there's news: asked for at once");
    int older = asked.generation;
    answer(TAG_EVENTS, 0, 0, 200, "{\"events\":[\"release\"]}"); /* (a check has ended, before that was answered) */
    answer(TAG_UPDATES, 0, older, 200, idle);
    memset(&asked, 0, sizeof asked);
    updates_tick();
    check(ASKED() && asked.generation != older, "asked for again, whatever the first answer says");
    answer(TAG_UPDATES, 0, asked.generation, 200, ready);
    memset(&asked, 0, sizeof asked);
    updates_tick();
    check(!ASKED() && S.updates_automatic, "and that's all");

    fake_ticks += 16 * 60 * 1000;
    updates_tick();
    check(ASKED(), "now and then all the same");
    answer(TAG_UPDATES, 0, asked.generation, 0, NULL);
    memset(&asked, 0, sizeof asked);
    fake_ticks += 61 * 1000;
    updates_tick();
    check(ASKED(), "nobody answered (the service was starting again): asked after a minute, not a quarter of an hour");

    updates_open(1); /* Check for Updates: its answer says it's checking, and the news of its end can come first */
    check(!strcmp(asked.path, "/api/updates") && asked.tag == TAG_UPDATE_ACTION, "a check, asked for");
    answer(TAG_EVENTS, 0, 0, 200, "{\"events\":[\"release\"]}");
    answer(TAG_UPDATE_ACTION, 0, 0, 200, idle);
    memset(&asked, 0, sizeof asked);
    updates_tick();
    check(ASKED(), "so what came of it is asked for");
    answer(TAG_UPDATES, 0, asked.generation, 200, idle);

    S.offscreen = 1;
    memset(&asked, 0, sizeof asked);
    answer(TAG_EVENTS, 0, 0, 200, "{\"events\":[\"release\"]}");
    updates_tick();
    check(!ASKED(), "hidden, nothing's asked");
    S.offscreen = 0;
    updates_tick();
    check(ASKED(), "till it's back");
#undef ASKED
    answer(TAG_UPDATES, 0, asked.generation, 200, idle);
    reset();
}

static void test_update_store(void)
{
    static const char ready[] = "{\"returnValue\":true,\"phase\":\"ready\",\"upstreamVersion\":\"99.0.0\",\"prompt\":true}";
    static const char both[] = "{\"apps\":[{\"id\":\"org.webosbrew.hbchannel\"},{\"id\":\"io.github.mbenitez343.homecraft\"}]}";
    static const char channel[] = "{\"apps\":[{\"id\":\"org.webosbrew.hbchannel\"},{\"id\":\"other\",\"title\":\"Homecraft\"}]}";
    reset();
    S.setup = SETUP_DONE;
    S.onboarded = 1;
    updates_tick();
    answer(TAG_UPDATES, 0, asked.generation, 200, ready);
    updates_tick();
    check(!S.sheet.open, "a cached release waits for the app list");
    parse_layout("{\"hidden\":[\"io.github.mbenitez343.homecraft\"]}");
    parse_apps(both, 0);
    updates_tick();
    check(S.sheet.open && S.sheet.it[0].act == ACT_UPDATE_OPEN && !strcmp(S.sheet.it[0].spoken, "Open Homecraft") &&
          !strcmp(S.sheet.it[0].id, "io.github.mbenitez343.homecraft"), "Homecraft even when its tile is hidden");
    parse_apps(channel, 0);
    updates_tick();
    check(!strcmp(S.sheet.it[0].spoken, "Open Homebrew Channel") && !strcmp(S.sheet.it[0].id, HBC_APP),
          "back to the Homebrew Channel when Homecraft is gone, even with a namesake");
    reset();
}

/* The remote's Settings key with the focus below the first row. The Control Center opens from the clock, and the
 * home screen has scrolled the clock away there: left on it, the focus was on nothing on screen once the Control
 * Center had closed (Up did nothing, and Down went to the first row). So however it's closed there (Back, the key
 * again, Up out of it, a control that closes it, the Input key's list) the tile the key found the focus on has it
 * again. On the first row the clock is on screen, and it closes back to the clock as it always did; so does one
 * opened from the clock. */
static void test_keys_below_the_first_row(void)
{
    static const char list[] = "{\"apps\":[{\"id\":\"a.one\",\"title\":\"One\"},{\"id\":\"a.two\",\"title\":\"Two\"},{\"id\":\"a.three\",\"title\":\"Three\"},"
                               "{\"id\":\"a.four\",\"title\":\"Four\"},{\"id\":\"a.five\",\"title\":\"Five\"},{\"id\":\"a.six\",\"title\":\"Six\"},"
                               "{\"id\":\"b.seven\",\"title\":\"Seven\"},{\"id\":\"b.eight\",\"title\":\"Eight\"}]}";
    static const char recents[] = "{\"controls\":[{\"id\":\"recents\",\"kind\":\"action\",\"title\":\"Recents\",\"icon\":\"recents\",\"size\":\"wide\",\"available\":true}],"
                                  "\"catalog\":[],\"inputs\":[{\"appId\":\"com.webos.app.hdmi1\",\"label\":\"HDMI 1\",\"plugged\":true}]}";
    reset();
    apps_ask();
    answer(TAG_APPS, 0, asked.generation, 200, list);
    check(S.nitems == 8 && COLS == 6, "eight apps, six to a row");

    /* the second row: Back (input.c: cc_close()) */
    S.focus = 7;
    settings_key();
    check(S.cc.open && S.zone == ZONE_TOP && S.focus == 7, "the Settings key opens the Control Center from the second row, as from the clock");
    cc_close();
    check(!S.cc.open && S.zone == ZONE_GRID && S.focus == 7, "Back: that tile has the focus again");

    /* the key again */
    settings_key();
    settings_key();
    check(!S.cc.open && S.zone == ZONE_GRID && S.focus == 7, "the key again: the same");

    /* Up out of it */
    settings_key();
    answer(TAG_CONTROL, CC_LOOK, asked.generation, 200, control_state("small", 0, 0, 1));
    S.cc.index = 0;
    cc_move(0, -1);
    check(S.cc.open && S.cc.on_tabs, "Up goes to its tabs");
    cc_tabs_key(SDLK_UP);
    check(!S.cc.open && S.zone == ZONE_GRID && S.focus == 7, "Up out of it: the same");

    /* a control that closes it for something else (Recents), which then opens over that tile */
    settings_key();
    answer(TAG_CONTROL, CC_LOOK, asked.generation, 200, recents);
    S.cc.index = 0;
    cc_activate();
    check(!S.cc.open && S.zone == ZONE_GRID && S.focus == 7, "a control that closes it: the same");

    /* the Input key's inputs, opened for them alone: Back, the key again, and an input chosen */
    input_key();
    check(S.cc.open && S.cc.list == 2 && S.cc.list_only && S.zone == ZONE_TOP, "the Input key opens its inputs from the second row");
    cc_list_key(SDLK_ESCAPE);
    check(!S.cc.open && S.zone == ZONE_GRID && S.focus == 7, "Back from the inputs: the tile again");
    input_key();
    input_key();
    check(!S.cc.open && S.zone == ZONE_GRID && S.focus == 7, "the Input key again: the same");
    input_key();
    cc_list_ok();
    check(!S.cc.open && S.zone == ZONE_GRID && S.focus == 7, "an input chosen: the same, for when Home+ is back");

    /* its tile gone while it was open (the app removed): the focus is on a tile all the same */
    settings_key();
    S.nitems = 6;
    S.focus = 5;
    cc_close();
    check(S.zone == ZONE_GRID && S.focus == 5, "closed after its tile went, the focus is on the tile it was moved to");
    S.nitems = 8;

    /* the first row, where the clock is on screen: as before, it closes to the clock */
    S.focus = 2;
    settings_key();
    check(S.cc.open && S.zone == ZONE_TOP, "on the first row the key opens it from the clock too");
    cc_close();
    check(S.zone == ZONE_TOP && S.focus == 2, "and closed, the clock has the focus, as it had before");

    /* ...and from the clock itself, after one opened below the first row */
    S.zone = ZONE_GRID;
    S.focus = 7;
    settings_key();
    cc_close();
    S.focus = 1;
    S.zone = ZONE_TOP; /* (Up from the first row) */
    cc_open();         /* (OK on the clock) */
    cc_close();
    check(S.zone == ZONE_TOP && S.focus == 1, "one opened from the clock closes to the clock, whatever the one before did");
    settings_key(); /* (and the key, pressed with the focus on the clock) */
    cc_close();
    check(S.zone == ZONE_TOP && S.focus == 1, "as does the key's, pressed with the focus on the clock");
    reset();
}

/* What the service says about a sign-in belongs to that sign-in: an answer about one that was cancelled, or that
 * another has replaced, doesn't start asking again, show its code as another account's, or mark another account
 * connected. */
static void test_signin_older_answers(void)
{
    static const char pending[] = "{\"connected\":false,\"pending\":{\"code\":\"123456\",\"url\":\"example.test/link\",\"qr\":\"\"}}";
    static const char connected[] = "{\"connected\":true}";
    reset();

    /* Jellyfin's sign-in: its code shows, and Home+ asks whether it was approved */
    signin_start("/api/jellyfin/link", TAG_MEDIA_LINK, SRC_JELLYFIN);
    int jellyfin = asked.generation;
    check(!strcmp(asked.path, "/api/jellyfin/link") && asked.tag == TAG_MEDIA_LINK && asked.index == SRC_JELLYFIN && !strcmp(posted, "{}"),
          "a sign-in's request says whose it is");
    answer(TAG_MEDIA_LINK, SRC_JELLYFIN, jellyfin, 200, pending);
    check(S.sheet.open && S.sheet.page == PAGE_SIGNIN && S.signin_for == SRC_JELLYFIN && S.sheet_big && S.media_poll, "its code is on show");
    fake_ticks += 3100;
    signin_poll(fake_ticks);
    check(!strcmp(asked.path, "/api/jellyfin/status") && asked.tag == TAG_MEDIA_STATUS && asked.index == SRC_JELLYFIN && asked.generation == jellyfin && !S.media_poll,
          "it asks whether the code was approved, as the same sign-in");
    answer(TAG_MEDIA_STATUS, SRC_JELLYFIN, jellyfin, 200, pending);
    check(S.media_poll && S.sheet.open, "not yet: it'll ask again");
    fake_ticks += 3100;
    signin_poll(fake_ticks);

    /* Cancel, with that question on its way: its answer doesn't start the asking again */
    sheet_dismiss();
    check(!S.sheet.open && !S.media_poll, "Cancel closes the code and stops asking");
    answer(TAG_MEDIA_STATUS, SRC_JELLYFIN, jellyfin, 200, pending);
    check(!S.media_poll && !S.sheet.open, "an answer about a cancelled sign-in doesn't start asking again");

    /* Plex's sign-in, then Jellyfin's code approved on a phone after all: that's not Plex connected */
    signin_start("/api/plex/link", TAG_MEDIA_LINK, SRC_PLEX);
    int plex = asked.generation;
    check(plex != jellyfin, "another sign-in is another request");
    answer(TAG_MEDIA_LINK, SRC_JELLYFIN, jellyfin, 200, pending);
    check(!S.sheet.open, "the cancelled sign-in's code isn't shown as the new one's");
    answer(TAG_MEDIA_LINK, SRC_PLEX, plex, 200, pending);
    check(S.sheet.open && S.signin_for == SRC_PLEX && S.media_poll, "Plex's code is on show");
    answer(TAG_MEDIA_STATUS, SRC_JELLYFIN, jellyfin, 200, connected);
    check(!S.src_connected[SRC_PLEX] && !S.src_connected[SRC_JELLYFIN] && S.sheet.open && S.signin_for == SRC_PLEX && S.media_poll,
          "Jellyfin's late answer doesn't connect Plex, or close its code");
    fake_ticks += 3100;
    signin_poll(fake_ticks);
    check(!strcmp(asked.path, "/api/plex/status") && asked.index == SRC_PLEX && asked.generation == plex, "Plex's code is asked about as Plex's");
    answer(TAG_MEDIA_STATUS, SRC_PLEX, plex, 200, connected);
    check(S.src_connected[SRC_PLEX] && !S.src_connected[SRC_JELLYFIN] && !S.sheet.open && !S.media_poll, "its own answer connects Plex, and closes its code");
    answer(TAG_MEDIA_STATUS, SRC_PLEX, plex, 200, pending);
    check(!S.media_poll, "an answer after the sign-in is done doesn't start asking again");

    /* Trakt's and YouTube's the same way */
    signin_start("/api/trakt/link", TAG_TRAKT_LINK, 0);
    int trakt = asked.generation;
    answer(TAG_TRAKT_LINK, 0, trakt, 200, pending);
    check(S.sheet.open && S.sheet_big && S.trakt_poll, "Trakt's code is on show");
    fake_ticks += 3100;
    signin_poll(fake_ticks);
    check(!strcmp(asked.path, "/api/trakt/status") && asked.tag == TAG_TRAKT_STATUS && asked.generation == trakt, "it's asked about as that sign-in");
    sheet_dismiss();
    answer(TAG_TRAKT_STATUS, 0, trakt, 200, pending);
    check(!S.trakt_poll && !S.sheet.open, "Trakt's cancelled sign-in doesn't start asking again");
    answer(TAG_TRAKT_STATUS, 0, trakt, 200, connected);
    check(!S.trakt_connected, "...and isn't said to have worked here (the Top Shelf's next answer says who's connected)");

    signin_start("/api/youtube/link", TAG_YOUTUBE_LINK, 0);
    int youtube = asked.generation;
    answer(TAG_TRAKT_LINK, 0, trakt, 200, pending);
    check(!S.sheet.open && !S.trakt_poll, "Trakt's late code doesn't take the screen from YouTube's sign-in");
    answer(TAG_YOUTUBE_LINK, 0, youtube, 200, pending);
    check(S.sheet.open && S.sheet.page == PAGE_SIGNIN && S.signin_for == ACCOUNT_YOUTUBE && S.youtube_poll, "Google's code is on show");
    fake_ticks += 3100;
    signin_poll(fake_ticks);
    check(!strcmp(asked.path, "/api/youtube/status") && asked.tag == TAG_YOUTUBE_STATUS && asked.generation == youtube, "it's asked about as that sign-in");
    sheet_dismiss();
    answer(TAG_YOUTUBE_STATUS, 0, youtube, 200, pending);
    check(!S.youtube_poll && !S.sheet.open, "YouTube's cancelled sign-in doesn't start asking again");
    reset();
}

/* A code nobody entered in time, or one that was turned down: the next answer about it has no code any more. It leaves
 * the screen then, and a toast says so, whoever's sign-in it was; the same if the service can't be asked. */
static void test_signin_code_expired(void)
{
    static const char pending[] = "{\"connected\":false,\"pending\":{\"code\":\"123456\",\"url\":\"example.test/link\"}}";
    static const char over[] = "{\"connected\":false,\"pending\":null}";
    static const struct { const char *name; int link, status, src; } SIGNIN[] = {
        { "Trakt", TAG_TRAKT_LINK, TAG_TRAKT_STATUS, 0 },
        { "YouTube", TAG_YOUTUBE_LINK, TAG_YOUTUBE_STATUS, 0 },
        { "Plex", TAG_MEDIA_LINK, TAG_MEDIA_STATUS, SRC_PLEX },
    };
    char what[128];
    for (int i = 0; i < 6; i++) {
        const char *name = SIGNIN[i / 2].name;
        int src = SIGNIN[i / 2].src, unasked = i % 2;
        reset();
        signin_start("/api/link", SIGNIN[i / 2].link, src);
        int generation = asked.generation;
        answer(SIGNIN[i / 2].link, src, generation, 200, pending);
        fake_ticks += 3100;
        signin_poll(fake_ticks);
        snprintf(what, sizeof what, "%s: its code is on show, and it's asked about", name);
        check(S.sheet.open && S.sheet_big && asked.tag == SIGNIN[i / 2].status, what);
        answer(SIGNIN[i / 2].status, src, generation, unasked ? 500 : 200, unasked ? "" : over);
        snprintf(what, sizeof what, "%s: %s, so its code leaves the screen", name, unasked ? "the service can't be asked" : "the code ran out");
        check(!S.sheet.open && !S.sheet_big && !S.trakt_poll && !S.youtube_poll && !S.media_poll, what);
        snprintf(what, sizeof what, "%s: ...and a toast says so (\"%s\")", name, said);
        check(toast_on() && !strcmp(said, "The code expired. Try again."), what);
    }

    /* Trakt's cancelled, with that question on its way, and another sheet open by the time it's answered */
    reset();
    signin_start("/api/trakt/link", TAG_TRAKT_LINK, 0);
    int trakt = asked.generation;
    answer(TAG_TRAKT_LINK, 0, trakt, 200, pending);
    sheet_dismiss();
    sheet_open("Another");
    answer(TAG_TRAKT_STATUS, 0, trakt, 200, over);
    check(S.sheet.open && !toast_on(), "a cancelled code that ran out leaves the sheet that's open now alone");

    /* Trakt gives no code, or isn't set up: the page it was asked from stays, and a toast says why */
    for (int unset = 0; unset < 2; unset++) {
        reset();
        sheet_open("Accounts");
        signin_start("/api/trakt/link", TAG_TRAKT_LINK, 0);
        answer(TAG_TRAKT_LINK, 0, asked.generation, unset ? 500 : 200, unset ? "" : over);
        snprintf(what, sizeof what, "no code from Trakt: the page stays open, and a toast says why (\"%s\")", said);
        check(S.sheet.open && toast_on() && strstr(said, unset ? "set up yet" : "start. Check the Client ID"), what);
    }
    reset();
}

/* Settings' Accounts has a row that says so of that account, and OK on it does act */
static int account_says(const char *name, const char *value, Action act)
{
    char row[96];
    snprintf(row, sizeof row, "%s, %s", name, value);
    for (int i = 0; i < S.sheet.n; i++)
        if (!strcmp(S.sheet.it[i].spoken, row)) return S.sheet.it[i].act == act;
    return 0;
}

static int sheet_has(Action act)
{
    for (int i = 0; i < S.sheet.n; i++) if (S.sheet.it[i].act == act) return 1;
    return 0;
}

/* Home+ has just started: Stremio's app and Plex's are installed, and nobody has said yet who's signed in */
static void just_started(void)
{
    reset();
    S.napps = S.nitems = 2;
    snprintf(S.apps[0].id, sizeof S.apps[0].id, "io.strem.tv");
    snprintf(S.apps[0].title, sizeof S.apps[0].title, "Stremio");
    snprintf(S.apps[1].id, sizeof S.apps[1].id, "cdp-30");
    snprintf(S.apps[1].title, sizeof S.apps[1].title, "Plex");
    S.items[1] = 1;
    S.tmdb_configured = 1; /* (/api/status has said this one) */
}

/* As the TV starts, Stremio's Continue Watching can wait for as long as the TV's network does. The service says who's signed
 * in without waiting, and until it has, nobody is "Not Signed In": an account's row says "…" and OK does nothing, an app's
 * menu has no Sign In, and the Top Shelf doesn't ask for one. */
static void test_accounts_at_the_start(void)
{
    static const char ACCOUNTS[] = "{\"stremio\":{\"connected\":true,\"user\":\"Ann\"},\"trakt\":{\"configured\":true,\"connected\":false},"
        "\"jellyfin\":{\"connected\":true},\"plex\":{\"connected\":false},\"emby\":{\"connected\":false},\"tmdb\":{\"configured\":true},"
        "\"youtube\":{\"configured\":true,\"connected\":false},\"stremioOrigin\":{\"paired\":true}}";
    static const char LIST[] = "{\"source\":\"stremio\",\"connected\":true,\"stremio\":true,\"trakt\":{\"configured\":true,\"connected\":true},"
        "\"plex\":{\"connected\":true},\"tmdb\":{\"configured\":true},\"items\":[]}";
    static const char SOON[] = "\xE2\x80\xA6";

    just_started();
    accounts_ask();
    check(!strcmp(asked.path, "/api/accounts") && asked.tag == TAG_ACCOUNTS, "it asks who's signed in, apart from any list");
    settings_page(PAGE_ACCOUNTS, 1);
    check(account_says("Stremio", SOON, ACT_NONE) && account_says("Trakt", SOON, ACT_NONE) && account_says("Plex", SOON, ACT_NONE),
          "not known yet: no account is said to be signed out, and OK starts no sign-in");
    check(account_says("TMDB", "Set Up", ACT_KEYS), "TMDB's key is known already");
    answer(TAG_STREMIO, SRC_STREMIO, 0, 0, NULL);
    answer(TAG_ACCOUNTS, 0, 0, 0, NULL);
    check(account_says("Stremio", SOON, ACT_NONE), "no answer says nothing about it");
    memset(&asked, 0, sizeof asked);
    accounts_ask();
    check(!strcmp(asked.path, "/api/accounts"), "...and it's asked again");

    /* the answer, with Accounts open and the focus on Trakt: signed in without their apps, two more have rows now */
    check(S.sheet.it[S.sheet.index].arg == SRC_COUNT, "the focus is on Trakt");
    answer(TAG_ACCOUNTS, 0, 0, 200, ACCOUNTS);
    check(account_says("Stremio", "Signed In", ACT_ACCOUNT_ASK) && account_says("Stremio Origin", "Paired", ACT_ACCOUNT_ASK) &&
          account_says("Trakt", "Not Connected", ACT_TRAKT_LINK) && account_says("Jellyfin", "Connected", ACT_ACCOUNT_ASK) &&
          account_says("Plex", "Not Connected", ACT_MEDIA_LINK), "the page on show says how each one is");
    check(S.sheet.page == PAGE_ACCOUNTS && S.sheet.index == 2 && S.sheet.it[2].arg == SRC_COUNT, "...with the focus on Trakt still, a row further down");
    memset(&asked, 0, sizeof asked);
    accounts_ask();
    check(!asked.path[0], "known, it isn't asked again");
    S.src_connected[SRC_JELLYFIN] = 0;
    answer(TAG_ACCOUNTS, 0, 0, 200, ACCOUNTS);
    check(!S.src_connected[SRC_JELLYFIN], "asked twice: the second answer doesn't undo a sign-out made after the first");

    /* beside the list of pages; and any other page stays as it is */
    just_started();
    settings_page(PAGE_MAIN, 0);
    int cat = 0;
    while (cat < S.sheet.ncat && S.sheet.cat_page[cat] != PAGE_ACCOUNTS) cat++;
    settings_page(PAGE_MAIN, cat);
    check(account_says("Stremio", SOON, ACT_NONE), "not known yet, beside the list of pages");
    answer(TAG_ACCOUNTS, 0, 0, 200, ACCOUNTS);
    check(S.sheet.page == PAGE_MAIN && S.sheet.side && S.sheet.cat == cat && account_says("Stremio", "Signed In", ACT_ACCOUNT_ASK), "...then it says so there");
    just_started();
    settings_page(PAGE_GENERAL, 1);
    int made = tex_created;
    answer(TAG_ACCOUNTS, 0, 0, 200, ACCOUNTS);
    check(S.sheet.page == PAGE_GENERAL && S.sheet.index == 1 && tex_created == made, "another page isn't made again");
    just_started();
    answer(TAG_ACCOUNTS, 0, 0, 200, ACCOUNTS);
    check(!S.sheet.open && S.accounts_known, "nor is anything opened");

    /* Continue Watching's answer says it too: all there is from a service that doesn't know the question */
    just_started();
    settings_page(PAGE_ACCOUNTS, 0);
    answer(TAG_ACCOUNTS, 0, 0, 404, "{}");
    check(account_says("Stremio", SOON, ACT_NONE), "an older service: not known yet");
    answer(TAG_STREMIO, SRC_STREMIO, 0, 200, LIST);
    check(account_says("Stremio", "Signed In", ACT_ACCOUNT_ASK) && account_says("Trakt", "Connected", ACT_ACCOUNT_ASK) &&
          account_says("Plex", "Connected", ACT_ACCOUNT_ASK), "...until its Continue Watching says so");

    /* Plex's menu, and its page in the Top Shelf */
    just_started();
    S.focus = S.page_app = 1;
    S.page_rail = -1;
    S.page_a = 1;
    open_app_sheet();
    draw_shelf_content(255, 0);
    check(S.sheet.open && !sheet_has(ACT_MEDIA_LINK) && !S.connect_tex[SRC_PLEX], "not known yet: neither offers a sign-in");
    sheet_close();
    answer(TAG_ACCOUNTS, 0, 0, 200, ACCOUNTS);
    open_app_sheet();
    draw_shelf_content(255, 0);
    check(sheet_has(ACT_MEDIA_LINK) && S.connect_tex[SRC_PLEX], "signed out: both do");
    tex_free(&S.connect_tex[SRC_PLEX]);
    S.focus = 0;
    open_app_sheet();
    check(!sheet_has(ACT_MEDIA_LINK), "signed in to Stremio: its menu doesn't");

    /* a sign-in made here */
    just_started();
    answer(TAG_ACCOUNTS, 0, 0, 200, "{\"stremio\":{\"connected\":false}}");
    settings_page(PAGE_ACCOUNTS, 0);
    check(account_says("Stremio", "Not Signed In", ACT_MEDIA_LINK), "signed out, it says so");
    signin_start("/api/stremio/link", TAG_MEDIA_LINK, SRC_STREMIO);
    answer(TAG_MEDIA_STATUS, SRC_STREMIO, asked.generation, 200, "{\"connected\":true}");
    settings_page(PAGE_ACCOUNTS, 0);
    check(account_says("Stremio", "Signed In", ACT_ACCOUNT_ASK), "just signed in to, it doesn't any more");
    reset();
}

/* Large Text reaches the Control Center's words, its lists' and a toast's, by the overlay's steps (names and values
 * 2 px a step, hints and toasts 3, a list's rows 4), and a change of size makes them again. (The stand-in text is as
 * tall as its size and 4 px.) */
static void test_large_text_control_center(void)
{
    static const char prefs[3][20] = { "{\"largeText\":0}", "{\"largeText\":1}", "{\"largeText\":2}" };
    reset();
    parse_control("{\"controls\":["
                  "{\"id\":\"sleep\",\"kind\":\"stepper\",\"title\":\"Sleep Timer\",\"value\":\"Off\",\"icon\":\"sleep\",\"size\":\"wide\",\"available\":true},"
                  "{\"id\":\"pictureMode\",\"kind\":\"list\",\"title\":\"Picture Mode\",\"value\":\"\",\"icon\":\"picture\",\"size\":\"large\",\"available\":true}],"
                  "\"inputs\":[{\"appId\":\"com.webos.app.hdmi1\",\"label\":\"HDMI 1\",\"plugged\":true},"
                  "{\"appId\":\"com.webos.app.hdmi2\",\"label\":\"HDMI 2\",\"plugged\":false}]}", ++S.cc.asked);
    cc_list_open(2);
    for (int step = 0; step < 4; step++) {
        int size = step == 3 ? 0 : step; /* Standard, Large, Extra Large, and Standard again */
        char what[96];
        cJSON *o = cJSON_Parse(prefs[size]);
        cc_problem("No room for it at that size");
        int had = live_tex;
        access_read(o);
        cJSON_Delete(o);
        snprintf(what, sizeof what, "text size %d: the Control Center's names and values", size);
        check(S.large_text == size && S.cc.it[0].th == CC_TITLE_PX + 2 * size + 4 && S.cc.it[0].vh == 18 + 2 * size + 4 &&
              S.cc.it[1].th == 24 + 2 * size + 4, what);
        snprintf(what, sizeof what, "text size %d: a list's title, its rows and their details", size);
        check(S.cc.lth == 24 + 2 * size + 4 && S.cc.lrh[0] == CC_LIST_PX + 4 * size + 4 && S.cc.lvh[1] == CC_DETAIL_PX + 4 * size + 4, what);
        if (step) {
            snprintf(what, sizeof what, "text size %d: what went wrong before the change goes, and no text is left behind", size);
            check(!S.cc.problem && live_tex == had - 1, what);
        }
        cc_problem("No room for it at that size");
        toast("Saved", 1000);
        snprintf(what, sizeof what, "text size %d: what went wrong, and a toast", size);
        check(S.cc.prh == HINT_PX + 3 * size + 4 && S.toast_h == HINT_PX + 3 * size + 4, what);
    }
    reset();
}

static void test_rail_switch_to_empty(void)
{
    reset();
    S.napps = 2;
    S.nitems = 2;
    S.items[0] = 0;
    S.items[1] = 1;
    snprintf(S.apps[0].id, sizeof S.apps[0].id, "youtube.leanback.v4");
    snprintf(S.apps[0].title, sizeof S.apps[0].title, "YouTube");
    snprintf(S.apps[1].id, sizeof S.apps[1].id, "org.jellyfin.webos");
    snprintf(S.apps[1].title, sizeof S.apps[1].title, "Jellyfin");

    /* Focus YouTube and populate its Subscriptions carousel */
    S.focus = 0;
    S.shelf_cur = 0;
    parse_featured("{\"kind\":\"subscriptions\",\"items\":[{\"id\":\"yt1\",\"name\":\"Video One\"},{\"id\":\"yt2\",\"name\":\"Video Two\"}]}",
                   &S.apps[0]);
    check(S.rail_source == SRC_FEATURED && S.nrail == 2 && rail_for(&S.apps[0]),
          "YouTube subscriptions populate Top Shelf carousel");

    /* Switch to disconnected Jellyfin returning an empty Continue Watching list */
    S.focus = 1;
    S.shelf_cur = 1;
    parse_continue("{\"connected\":false,\"items\":[]}", SRC_JELLYFIN);
    check(S.nrail == 0 && !rail_for(&S.apps[1]),
          "switching from YouTube to empty/disconnected Jellyfin clears previous carousel items");

    /* Populated Jellyfin carousel, identical refresh keeps items, empty refresh clears them */
    parse_continue("{\"connected\":true,\"items\":[{\"id\":\"jf1\",\"name\":\"Movie One\"}]}", SRC_JELLYFIN);
    check(S.nrail == 1 && rail_for(&S.apps[1]) && !strcmp(S.rail[0].id, "jf1"),
          "connected Jellyfin populates its own carousel");
    int gen = S.rail_generation;
    parse_continue("{\"connected\":true,\"items\":[{\"id\":\"jf1\",\"name\":\"Movie One\"}]}", SRC_JELLYFIN);
    check(S.nrail == 1 && S.rail_generation == gen,
          "identical carousel refresh skips rebuilding rail");
    parse_continue("{\"connected\":true,\"items\":[]}", SRC_JELLYFIN);
    check(S.nrail == 0 && !rail_for(&S.apps[1]),
          "same-source refresh with empty items clears carousel");
    reset();
}

/* What main.c does for the Top Shelf and the wallpaper, a frame at a time: the focused app's page is wanted, what
 * it needs is asked for, and it shows once that's in; below the first row, the wallpaper comes in behind the apps. */
static void frame(void)
{
    int anim = 0;
    if (S.focus < COLS) S.shelf_cur = S.focus;
    shelf_load();
    update_page(0.016f, &anim);
    wall_grid_tick(0.016f, &anim);
}

static void frames(int n) { while (n-- > 0) frame(); }

/* a picture's answer: its pixels, or none (it couldn't be had) */
static int picture(int tag, int index, int generation, int ok)
{
    unsigned char px[16] = { 255 };
    Result r = { 0 };
    r.kind = JOB_IMAGE, r.tag = tag, r.index = index, r.generation = generation, r.status = ok ? 200 : 404;
    if (ok) r.rgba = px, r.w = r.h = 2;
    return handle_result(&r);
}

/* 404: there's none; 503: not now; 0: the service itself didn't answer */
static void no_picture(int tag, int index, int generation, int status)
{
    Result r = { 0 };
    r.kind = JOB_IMAGE, r.tag = tag, r.index = index, r.generation = generation, r.status = status;
    handle_result(&r);
}

/* With a wallpaper, whether it would stand in for the picture of the page on show */
static int wallpaper_stands_in(void)
{
    snprintf(S.wall_path, sizeof S.wall_path, "/wallpaper/1");
    int yes = shelf_wants_wall();
    S.wall_path[0] = 0;
    return yes;
}

/* A title's picture that couldn't be had (as the TV starts, before its network is up) is asked for again by itself, after a while
 * that grows; what stands in for it stays until it's in, and one there isn't is never asked for again. */
static void test_picture_had_later(void)
{
    static const char LIST[] = "{\"connected\":true,\"items\":[{\"id\":\"a\",\"name\":\"A\",\"background\":\"/img/a\",\"logo\":\"/img/la\"},"
                               "{\"id\":\"b\",\"name\":\"B\",\"background\":\"/img/b\",\"logo\":\"/img/lb\"}]}";
    reset();
    S.napps = S.nitems = 2;
    S.items[1] = 1;
    S.service_ok = 1;
    copy_id(S.apps[0].id, "org.jellyfin.webos");
    copy_id(S.apps[1].id, "com.example.other");
    S.apps[1].feat = 1; /* (it has no titles) */
    parse_continue(LIST, SRC_JELLYFIN);
    frame();
    int gen = S.rail_generation;
    check(S.nrail == 2 && pictured.n == 4, "two titles' pictures and logos are asked for");
    no_picture(TAG_RAIL_BG, 0, gen, 503), no_picture(TAG_RAIL_LOGO, 0, gen, 404); /* (as service/src/images.c answers) */
    picture(TAG_RAIL_BG, 1, gen, 1), no_picture(TAG_RAIL_LOGO, 1, gen, 0);
    frames(60);
    check(S.page_rail == 0 && rail_ready(0) && pictured.n == 4, "the first is on show without them, and they aren't asked for over and over");
    check(wallpaper_stands_in(), "(with a wallpaper, on that)");
    check(S.pics_again == ((fake_ticks + 2000) | 1), "they're to be asked for again in 2 s");
    fake_ticks += 1900;
    frame();
    check(pictured.n == 4, "not before");
    fake_ticks += 200;
    frames(5);
    check(pictured.n == 6 && !S.pics_again, "then the picture and the logo that couldn't be had are, once; not the logo there isn't, nor what's in");
    check(S.page_rail == 0 && rail_ready(0) && rail_ready(1) && wallpaper_stands_in(), "and meanwhile their pages are as they were, not still to come");
    parse_continue(LIST, SRC_JELLYFIN);
    fake_ticks += 5000;
    frames(5);
    check(S.rail_generation == gen && pictured.n == 6, "nor are they asked for twice while they're on their way, though the list is given again");
    picture(TAG_RAIL_BG, 0, gen, 1), no_picture(TAG_RAIL_LOGO, 1, gen, 503);
    frames(60);
    check(S.rail[0].bg_state == 2 && S.pic_top.kind == PIC_RAIL && S.pic_top.i == 0 && pictured.n == 6, "it's in now, and on show");

    /* one that still can't: after 2 s (another has come), 4, 8... and never more than 64 */
    static const Uint32 waits[] = { 2000, 4000, 8000, 16000, 32000, 64000, 64000 };
    for (int i = 0; i < 7; i++) {
        char what[96];
        fake_ticks += waits[i] - 100;
        frame();
        int early = pictured.n;
        fake_ticks += 200;
        frame();
        snprintf(what, sizeof what, "what still can't be had is asked for again after %d s", (int)(waits[i] / 1000));
        check(early == 6 + i && pictured.n == 7 + i && pictured.tag == TAG_RAIL_LOGO && pictured.index == 1, what);
        no_picture(TAG_RAIL_LOGO, 1, gen, 503);
    }

    /* meanwhile the focus was on another app: it's asked for as soon as it's wanted */
    S.focus = 1;
    fake_ticks += 70000;
    frames(60);
    check(pictured.n == 13 && !S.pics_again, "on another app it isn't asked for, and nothing waits for it any more");
    S.focus = 0;
    frame();
    check(pictured.n == 14 && pictured.tag == TAG_RAIL_LOGO, "back on its app, it is");
    picture(TAG_RAIL_LOGO, 1, gen, 1);
    fake_ticks += 200000;
    frames(5);
    check(pictured.n == 14 && !S.pics_again && !S.pics_tries && S.rail[0].logo_state == 3, "all are in, but for the one there isn't");

    /* asked for again, and then its title is far from the one on show: it's let go with its request, for when it's near */
    parse_continue("{\"connected\":true,\"items\":[{\"id\":\"1\",\"background\":\"/img/1\"},{\"id\":\"2\",\"background\":\"/img/2\"},"
                   "{\"id\":\"3\",\"background\":\"/img/3\"},{\"id\":\"4\",\"background\":\"/img/4\"},{\"id\":\"5\",\"background\":\"/img/5\"},"
                   "{\"id\":\"6\",\"background\":\"/img/6\"}]}", SRC_JELLYFIN);
    gen = S.rail_generation, pictured.n = 0;
    frame();
    no_picture(TAG_RAIL_BG, 0, gen, 503), no_picture(TAG_RAIL_BG, 1, gen, 503), no_picture(TAG_RAIL_BG, 5, gen, 503);
    fake_ticks += 2100;
    frame();
    check(pictured.n == 6 && S.rail[1].bg_state == 5 && S.rail[5].bg_state == 5, "six titles: the first and those beside it, asked for again");
    drops = 1;
    rail_focus(3);
    frame();
    picture(TAG_RAIL_BG, 3, gen, 1);
    frames(120);
    check(S.page_rail == 3 && !S.rail[1].bg_state && !S.rail[5].bg_state, "far from the one on show, they're let go");
    drops = 0, pictured.n = 0;
    rail_focus(0);
    frame();
    check(pictured.n >= 2 && S.rail[1].bg_state == 1 && S.rail[5].bg_state == 1, "near again, they're asked for");
    reset();
}

/* The wallpaper: where it is comes with the app list and after the "wallpaper" event; its picture is loaded when a
 * page with no artwork wants it and shown where the glow was; and what comes late changes nothing (a picture asked
 * for at the address before, an app list or an answer from before the last question). */
static void test_wallpaper(void)
{
    static const char first[] = "/wallpaper/0123456789abcdef", second[] = "/wallpaper/fedcba9876543210";
    static const char list[] = "{\"apps\":[{\"id\":\"com.example.art\",\"title\":\"Art\",\"art\":\"/art/com.example.art\"},"
                               "{\"id\":\"com.example.plain\",\"title\":\"Plain\"}],\"wallpaper\":\"/wallpaper/0123456789abcdef\"}";
    static const char bare[] = "{\"apps\":[{\"id\":\"com.example.art\",\"title\":\"Art\",\"art\":\"/art/com.example.art\"},"
                               "{\"id\":\"com.example.plain\",\"title\":\"Plain\"}]}";
    static const char none[] = "{\"kind\":\"\",\"provider\":\"\",\"items\":[]}", event[] = "{\"events\":[\"wallpaper\"]}";
    static const char is_first[] = "{\"set\":true,\"path\":\"/wallpaper/0123456789abcdef\"}";
    static const char is_second[] = "{\"set\":true,\"path\":\"/wallpaper/fedcba9876543210\"}", is_none[] = "{\"set\":false,\"path\":\"\"}";
    reset();
    S.page_rail = S.prev_rail = S.want_rail = -2, S.feat_req = -1; /* (as Home+ starts) */

    /* the app list says where it is, so the first page drawn can have it */
    apps_ask();
    check(!strcmp(asked.path, "/api/apps") && asked.tag == TAG_APPS && asked.generation == S.wall_req, "the app list is asked for with the wallpaper's question count");
    answer(TAG_APPS, 0, asked.generation, 200, list);
    check(S.napps == 2 && S.service_ok && !strcmp(S.wall_path, first), "the app list says where the wallpaper is");
    check(!wall_for(&S.apps[0]) && wall_for(&S.apps[1]), "an app with no artwork shows it, one with artwork doesn't");
    check(!pictured.n || pictured.tag != TAG_WALL, "its picture isn't asked for until a page wants it");

    /* the app with no artwork: its page waits for the picture, then shows it where the glow was */
    S.focus = 1;
    frame();
    check(asked.tag == TAG_FEATURED && S.wall_state == 0, "not while the app's carousel may still come");
    answer(TAG_FEATURED, 1, S.generation, 200, none);
    frame();
    check(pictured.tag == TAG_WALL && !strcmp(pictured.path, first) && pictured.generation == S.wall_gen && S.wall_state == 1,
          "its own page asks for the picture");
    int asked_once = pictured.n;
    frame();
    check(pictured.n == asked_once && S.page_app != 1, "asked for once, and the page waits for it");
    check(picture(TAG_WALL, 0, S.wall_gen, 1) == 1 && S.wall_tex && S.wall_state == 2, "the picture is in");
    frame();
    check(S.page_app == 1 && S.page_rail == -1 && S.pic_top.kind == PIC_WALL, "the page shows the wallpaper, where its glow was");
    frames(200);
    check(S.pic_a >= 1 && S.pic_under.kind == PIC_NONE, "it has faded in");

    /* the app with artwork keeps its own */
    S.focus = 0;
    frame();
    answer(TAG_FEATURED, 0, S.generation, 200, none);
    frame();
    check(pictured.tag == TAG_ART && S.apps[0].art_state == 1, "an app with artwork asks for its own");
    picture(TAG_ART, 0, S.generation, 1);
    frames(200);
    check(S.page_app == 0 && S.pic_top.kind == PIC_ART && S.pic_top.i == 0 && S.wall_tex, "and shows that, not the wallpaper (kept for the other app)");
    int with_both = live_tex;

    /* another app is in front: the wallpaper goes with the other big pictures, unless it's on show or wanted back */
    wall_release(1);
    check(S.wall_tex && S.wall_state == 2, "hidden, it's kept for the page Home+ comes back to");
    wall_release(0);
    check(!S.wall_tex && S.wall_state == 0 && live_tex == with_both - 1, "hidden and not on show, its texture goes");
    S.focus = 1;
    frame();
    check(pictured.tag == TAG_WALL && S.wall_state == 1, "back on the app with no artwork, it's asked for again");
    wall_release(0); /* (net_drop says it couldn't: the answer is on its way) */
    check(S.wall_state == 1, "one that can't be dropped is still on its way");
    drops = 1;
    wall_release(0);
    check(S.wall_state == 0, "one dropped is asked for again when it's wanted");
    drops = 0;
    frame();
    picture(TAG_WALL, 0, S.wall_gen, 1);
    frames(200);
    check(S.page_app == 1 && S.pic_top.kind == PIC_WALL && S.pic_a >= 1, "the wallpaper is on show again");
    wall_release(0);
    check(S.wall_tex != NULL, "on show, it isn't let go of while hidden");

    /* another picture is sent from a phone: the service says so, and Home+ asks where the wallpaper is now */
    int gen = S.wall_gen, shown = live_tex;
    answer(TAG_EVENTS, 0, 0, 200, event);
    check(!strcmp(asked.path, "/api/wallpaper") && asked.tag == TAG_WALLPAPER && asked.generation == S.wall_req && S.wall_req == 1,
          "the wallpaper event asks where it is");
    answer(TAG_WALLPAPER, 0, asked.generation, 200, is_second);
    check(!strcmp(S.wall_path, second) && S.wall_gen == gen + 1 && !S.wall_tex && S.wall_state == 0, "another address is another picture");
    check(S.pic_top.kind == PIC_HELD && S.pic_held[S.pic_top.i] && live_tex == shown, "the one on show stays, held by its layer");
    frame();
    check(pictured.tag == TAG_WALL && !strcmp(pictured.path, second) && pictured.generation == gen + 1, "the new picture is asked for");
    check(S.pic_top.kind == PIC_HELD, "with no glow in between");
    check(picture(TAG_WALL, 0, gen, 1) == 0 && !S.wall_tex && S.wall_state == 1, "a picture asked for at the address before isn't this wallpaper's");
    picture(TAG_WALL, 0, gen + 1, 1);
    frame();
    check(S.pic_top.kind == PIC_WALL && S.pic_under.kind == PIC_HELD, "the new one fades in over the one before");
    frames(200);
    check(S.pic_a >= 1 && S.pic_under.kind == PIC_NONE && !S.pic_held[0] && !S.pic_held[1] && live_tex == shown, "which goes once it's covered");

    /* an app list asked for before a change, answered after it, says where the wallpaper was */
    apps_ask();
    int stale = asked.generation;
    answer(TAG_EVENTS, 0, 0, 200, event);
    answer(TAG_WALLPAPER, 0, asked.generation, 200, is_none);
    check(!S.wall_path[0] && S.pic_top.kind == PIC_HELD, "removed: none now, the picture on show held until the glow covers it");
    answer(TAG_APPS, 0, stale, 200, list);
    check(!S.wall_path[0], "an app list asked for before the change doesn't bring it back");
    frames(200);
    check(S.pic_top.kind == PIC_GLOW && S.pic_top.i == 1 && !S.pic_held[0] && !S.pic_held[1], "the app's glow is back");
    apps_ask();
    answer(TAG_APPS, 0, asked.generation, 200, list);
    check(!strcmp(S.wall_path, first), "one asked for since is believed");
    answer(TAG_APPS, 0, asked.generation, 200, bare);
    check(!S.wall_path[0], "a list with no word of one: none");

    /* two questions on their way: only the last one's answer counts */
    answer(TAG_EVENTS, 0, 0, 200, event);
    int older = asked.generation;
    answer(TAG_EVENTS, 0, 0, 200, event);
    int newer = asked.generation;
    answer(TAG_WALLPAPER, 0, older, 200, is_first);
    check(newer == older + 1 && !S.wall_path[0], "an answer to an older question is dropped");
    answer(TAG_WALLPAPER, 0, newer, 200, is_none);
    check(!S.wall_path[0], "the last question's answer is how things are");

    /* Settings: the Wallpaper row, and with a wallpaper and a TMDB key the choice between it and Trending Now */
    settings_page(PAGE_DISPLAY, 0);
    check(S.sheet.n == 8 && S.sheet.it[6].act == ACT_WALLPAPER, "Display & OLED has a Wallpaper row");
    S.tmdb_configured = 1;
    settings_page(PAGE_DISPLAY, 0);
    check(S.sheet.n == 8, "no choice to make without a wallpaper");

    /* its row, with none: the phone's page for a picture (actions.c posts /api/keys/open; here its answer) */
    S.at_page = PAGE_DISPLAY, S.at_index = 6;
    int ran = actions_run;
    wall_action(0);
    check(actions_run == ran + 1 && S.sheet.page == PAGE_DISPLAY, "with no wallpaper, the row opens the phone's page");
    S.keys_for = KEYS_WALLPAPER;
    answer(TAG_KEYS, 0, 0, 200, "{\"open\":true}");
    check(S.sheet.open && S.sheet.page == PAGE_KEYS && S.sheet.parent == PAGE_DISPLAY && S.sheet.parent_index == 6 && S.sheet_qr_s,
          "its QR code is on show, and Back goes back to the row");
    answer(TAG_KEYS_STATUS, 0, 0, 200, "{\"tmdb\":true}");
    check(S.sheet.open && S.sheet.page == PAGE_KEYS && S.keys_for == KEYS_WALLPAPER, "keys saved elsewhere don't close a picture's page");
    answer(TAG_EVENTS, 0, 0, 200, event);
    answer(TAG_WALLPAPER, 0, asked.generation, 200, is_first);
    check(!strcmp(S.wall_path, first) && S.sheet.open && S.sheet.page == PAGE_DISPLAY && S.sheet.index == 6 && S.keys_for == SRC_NONE && S.toast_tex,
          "the picture sent is in: back on its row, and it says so");
    check(S.sheet.n == 9 && S.sheet.it[7].act == ACT_ARTLESS && settings_steps(ACT_ARTLESS) && !settings_steps(ACT_WALLPAPER),
          "with a wallpaper and a TMDB key, Apps Without Artwork chooses between them");

    /* the same picture sent again is the same address: the page still closes */
    S.at_page = PAGE_DISPLAY, S.at_index = 6;
    wall_action(0);
    check(S.sheet.open && S.sheet.page == PAGE_CONFIRM && S.sheet.n == 3 && S.sheet.parent == PAGE_DISPLAY && S.sheet.parent_index == 6,
          "with a wallpaper, the row asks what to do with it");
    S.at_page = PAGE_CONFIRM, S.at_index = 0, S.at_parent_index = 6;
    wall_action(1);
    S.keys_for = KEYS_WALLPAPER;
    answer(TAG_KEYS, 0, 0, 200, "{\"open\":true}");
    check(S.sheet.page == PAGE_KEYS && S.sheet.parent == PAGE_DISPLAY && S.sheet.parent_index == 6, "Choose Another Picture opens the phone's page, from the same row");
    answer(TAG_EVENTS, 0, 0, 200, event);
    answer(TAG_WALLPAPER, 0, asked.generation, 200, is_first);
    check(S.sheet.page == PAGE_DISPLAY && S.sheet.index == 6, "the same picture sent again closes the page too");

    /* Remove Wallpaper: gone at once, and the service is told; if that didn't reach it, the row says what's true */
    S.at_page = PAGE_CONFIRM, S.at_index = 1, S.at_parent_index = 6;
    wall_action(2);
    check(!S.wall_path[0] && !strcmp(asked.path, "/api/wallpaper") && asked.tag == TAG_WALLPAPER && asked.generation == S.wall_req &&
          !strcmp(posted, "{\"remove\":true}"), "Remove Wallpaper tells the service");
    check(S.sheet.page == PAGE_DISPLAY && S.sheet.index == 6 && S.sheet.n == 8, "and its row says so, with no choice left to make");
    Result failed = { 0 };
    failed.kind = JOB_POST, failed.tag = TAG_WALLPAPER, failed.generation = S.wall_req;
    handle_result(&failed);
    check(!strcmp(asked.path, "/api/wallpaper") && asked.generation == S.wall_req, "it didn't reach the service: Home+ asks how things are");
    answer(TAG_WALLPAPER, 0, asked.generation, 200, is_first);
    check(!strcmp(S.wall_path, first) && S.sheet.page == PAGE_DISPLAY && S.sheet.n == 9, "and the page on show says there's still one");

    /* a picture that can't be had: the glow, as with no wallpaper */
    sheet_close();
    S.focus = 1;
    frame();
    check(S.wall_state == 1, "asked for");
    check(picture(TAG_WALL, 0, S.wall_gen, 0) == 1 && S.wall_state == 3 && !wall_for(&S.apps[1]), "it couldn't be had");
    frames(200);
    check(S.page_app == 1 && S.pic_top.kind == PIC_GLOW && S.pic_top.i == 1, "the app's glow stands in");
    wall_release(0);
    check(S.wall_state == 0 && wall_for(&S.apps[1]), "and it's tried again after Home+ was hidden");
    reset();
}

/* how many pictures a draw of the wallpaper behind the apps makes (on the screen, or in a backdrop) */
static int grid_draws(int backdrop)
{
    int before = shaded.n;
    draw_wall_grid(backdrop);
    return shaded.n - before;
}

/* The wallpaper behind the apps below the first row, where the Top Shelf's picture was, blurred: asked for at the
 * first move there, in as its picture is, gone on the first row; kept while another app is in front only if the
 * focus is there; the one before it held until the next has covered it, or fading out when it's removed; not with
 * High Contrast. The Top Shelf's own pages stay as they are. */
static void test_wallpaper_behind_the_grid(void)
{
    static const char second[] = "/wallpaper/fedcba9876543210";
    /* a first row of apps that all have artwork, as on the owner's TV, and two apps below it */
    static const char list[] = "{\"apps\":[{\"id\":\"a.one\",\"title\":\"One\",\"art\":\"/art/a.one\"},{\"id\":\"a.two\",\"title\":\"Two\",\"art\":\"/art/a.two\"},"
                               "{\"id\":\"a.three\",\"title\":\"Three\",\"art\":\"/art/a.three\"},{\"id\":\"a.four\",\"title\":\"Four\",\"art\":\"/art/a.four\"},"
                               "{\"id\":\"a.five\",\"title\":\"Five\",\"art\":\"/art/a.five\"},{\"id\":\"a.six\",\"title\":\"Six\",\"art\":\"/art/a.six\"},"
                               "{\"id\":\"b.seven\",\"title\":\"Seven\"},{\"id\":\"b.eight\",\"title\":\"Eight\"}],"
                               "\"wallpaper\":\"/wallpaper/0123456789abcdef\"}";
    static const char none[] = "{\"kind\":\"\",\"provider\":\"\",\"items\":[]}", event[] = "{\"events\":[\"wallpaper\"]}";
    static const char is_first[] = "{\"set\":true,\"path\":\"/wallpaper/0123456789abcdef\"}";
    static const char is_second[] = "{\"set\":true,\"path\":\"/wallpaper/fedcba9876543210\"}", is_none[] = "{\"set\":false,\"path\":\"\"}";
    reset();
    S.page_rail = S.prev_rail = S.want_rail = -2, S.feat_req = -1; /* (as Home+ starts) */
    apps_ask();
    answer(TAG_APPS, 0, asked.generation, 200, list);
    check(S.nitems == 8 && COLS == 6 && S.wall_path[0], "eight apps, six to a row, and a wallpaper");

    /* the first row: an app's own artwork, and no wallpaper anywhere */
    frame();
    answer(TAG_FEATURED, 0, S.generation, 200, none);
    frame();
    picture(TAG_ART, 0, S.generation, 1);
    frames(200);
    check(S.pic_top.kind == PIC_ART && S.pic_top.i == 0 && S.pic_a >= 1, "on the first row, the app's own artwork");
    check(!wall_wanted() && S.wall_state == 0 && pictured.tag != TAG_WALL, "nothing there wants the wallpaper: it isn't asked for");
    check(S.grid_wall == 0 && !wall_grid_covers() && !grid_draws(0) && !grid_draws(1), "and nothing of it is drawn");

    /* down to the second row: asked for at once, and in behind the apps once its picture is */
    S.focus = 6;
    frame();
    check(wall_wanted() && pictured.tag == TAG_WALL && pictured.generation == S.wall_gen && S.wall_state == 1, "below the first row, it's asked for");
    int asked_once = pictured.n;
    frames(20);
    check(pictured.n == asked_once && S.grid_wall == 0 && !wall_grid_covers() && !grid_draws(0), "asked for once, and not drawn before it's in");
    picture(TAG_WALL, 0, S.wall_gen, 1);
    frame();
    check(S.grid_wall > 0 && S.grid_wall < 1 && !wall_grid_covers(), "its picture in, it comes in over the blurred picture");
    check(grid_draws(0) == 1 && shaded.t == S.wall_tex && shaded.alpha > 0 && shaded.alpha < 255, "drawn as far as it's in");
    frames(200);
    check(S.grid_wall >= 1 && wall_grid_covers(), "and covers it");
    check(grid_draws(0) == 1 && shaded.t == S.wall_tex && shaded.shade == 116 && shaded.alpha == 255,
          "on the screen: dimmed as the blurred picture was (45% of the picture)");
    check(grid_draws(1) == 1 && shaded.shade == 204 && shaded.alpha == 255, "in a backdrop: at the Top Shelf's strength, for the glass over it");
    check(S.page_app == 0 && S.pic_top.kind == PIC_ART && S.pic_top.i == 0, "the Top Shelf's page keeps its own picture");
    int with_it = live_tex;

    /* another app in front, opened from there: kept, and there on the first frame back */
    wall_release(wall_wanted());
    check(S.wall_tex && S.grid_wall >= 1 && live_tex == with_it, "hidden with the focus below the first row, it's kept");

    /* back up: it goes, and the first row is as it was */
    S.focus = 0;
    frame();
    check(S.grid_wall < 1 && S.grid_wall > 0 && !wall_grid_covers(), "back on the first row, it goes");
    frames(200);
    check(S.grid_wall == 0 && !grid_draws(0) && !grid_draws(1) && S.wall_tex, "and is gone (its picture kept while Home+ is in front)");
    check(S.pic_top.kind == PIC_ART && S.pic_top.i == 0, "the Top Shelf has the app's artwork");
    wall_release(wall_wanted());
    check(!S.wall_tex && S.wall_state == 0 && live_tex == with_it - 1, "hidden on the first row, nothing wants it: its texture goes");
    S.focus = 7;
    frame();
    check(pictured.tag == TAG_WALL && S.wall_state == 1, "down again, it's asked for again");
    picture(TAG_WALL, 0, S.wall_gen, 1);
    frames(200);
    check(S.grid_wall >= 1 && live_tex == with_it, "and in");

    /* another picture sent while it's on show: the one before stays until the next has covered it */
    int gen = S.wall_gen;
    answer(TAG_EVENTS, 0, 0, 200, event);
    answer(TAG_WALLPAPER, 0, asked.generation, 200, is_second);
    check(!strcmp(S.wall_path, second) && !S.wall_tex && S.grid_old && S.grid_old_a >= 1 && S.grid_wall == 0 && live_tex == with_it,
          "another picture: the one on show is kept behind the apps");
    check(wall_grid_covers() && grid_draws(0) == 1 && shaded.t == S.grid_old && shaded.alpha == 255, "and still covers what's behind");
    frame();
    check(pictured.tag == TAG_WALL && !strcmp(pictured.path, second) && pictured.generation == gen + 1, "the new one is asked for");
    frames(50);
    check(S.grid_old && S.grid_old_a >= 1 && S.grid_wall == 0, "the one before waits for it");
    check(picture(TAG_WALL, 0, gen, 1) == 0 && !S.wall_tex, "a picture asked for at the address before isn't this wallpaper's");
    picture(TAG_WALL, 0, gen + 1, 1);
    frame();
    check(S.grid_old && S.grid_wall > 0 && grid_draws(0) == 2, "the new one comes in over it");
    frames(200);
    check(S.grid_wall >= 1 && !S.grid_old && S.grid_old_a == 0 && live_tex == with_it && grid_draws(0) == 1 && shaded.t == S.wall_tex,
          "and the one before goes once it's covered");

    /* Home+ hidden from the first row while the layer is still on its way out, the picture before it too: nothing
     * of it is kept, and nothing is left to fade on the first frame back */
    answer(TAG_EVENTS, 0, 0, 200, event);
    answer(TAG_WALLPAPER, 0, asked.generation, 200, is_first);
    S.focus = 0;
    frame();
    check(S.grid_old && S.grid_old_a > 0 && S.grid_old_a < 1 && !S.wall_tex, "another picture, and up before it came: the one before is on its way out");
    wall_release(wall_wanted());
    check(!S.grid_old && S.grid_old_a == 0 && S.grid_wall == 0 && live_tex == with_it - 1, "hidden then, it goes at once, with its texture");
    S.focus = 6;
    frame();
    picture(TAG_WALL, 0, S.wall_gen, 1);
    frames(200);
    check(S.grid_wall >= 1 && live_tex == with_it, "down again, the new one is in");
    S.focus = 0;
    frame();
    check(S.grid_wall > 0 && S.grid_wall < 1 && S.wall_tex, "up, it's on its way out");
    wall_release(wall_wanted());
    check(S.grid_wall == 0 && !S.wall_tex && live_tex == with_it - 1, "hidden then, it's gone too");
    S.focus = 6;
    frame();
    picture(TAG_WALL, 0, S.wall_gen, 1);
    frames(200);
    check(S.grid_wall >= 1 && live_tex == with_it, "and back when it's wanted again");

    /* removed while it's on show: it fades out to the blurred picture */
    answer(TAG_EVENTS, 0, 0, 200, event);
    answer(TAG_WALLPAPER, 0, asked.generation, 200, is_none);
    check(!S.wall_path[0] && !S.wall_tex && S.grid_old && live_tex == with_it, "removed: the picture on show is kept for its way out");
    frame();
    check(S.grid_old && S.grid_old_a < 1 && S.grid_old_a > 0 && !wall_grid_covers(), "it fades out");
    frames(200);
    check(!S.grid_old && S.grid_old_a == 0 && live_tex == with_it - 1 && !grid_draws(0) && !wall_wanted(), "and is gone, with its texture");

    /* one that can't be had leaves the blurred picture, and is tried again after Home+ was hidden */
    answer(TAG_EVENTS, 0, 0, 200, event);
    answer(TAG_WALLPAPER, 0, asked.generation, 200, is_first);
    frame();
    check(S.wall_state == 1, "a wallpaper again: asked for");
    picture(TAG_WALL, 0, S.wall_gen, 0);
    frames(50);
    check(S.wall_state == 3 && !wall_wanted() && S.grid_wall == 0 && !grid_draws(0), "it couldn't be had: nothing behind the apps but the blurred picture");
    wall_release(wall_wanted());
    frame();
    check(S.wall_state == 1, "tried again after Home+ was hidden");
    picture(TAG_WALL, 0, S.wall_gen, 1);
    frames(200);
    check(S.grid_wall >= 1 && live_tex == with_it, "and in this time");

    /* High Contrast keeps its plain dark background behind the rows */
    S.high_contrast = 1;
    frames(200);
    check(S.grid_wall == 0 && !wall_wanted() && !grid_draws(0), "with High Contrast, no wallpaper behind the apps");
    wall_release(wall_wanted());
    check(!S.wall_tex && live_tex == with_it - 1, "nor its texture, once Home+ was hidden");
    S.high_contrast = 0;
    frame();
    picture(TAG_WALL, 0, S.wall_gen, 1);
    frames(200);
    check(S.grid_wall >= 1, "without it, the wallpaper is back");

    /* Reduce Motion: there at once, and gone at once */
    S.reduce_motion = 1;
    S.focus = 0;
    frame();
    check(S.grid_wall == 0, "with Reduce Motion, it's gone at once");
    S.focus = 6;
    frame();
    check(S.grid_wall >= 1 && wall_grid_covers(), "and there at once");
    answer(TAG_EVENTS, 0, 0, 200, event);
    answer(TAG_WALLPAPER, 0, asked.generation, 200, is_none);
    frame();
    check(!S.grid_old && S.grid_wall == 0 && live_tex == with_it - 1, "removed, it's gone at once too");
    S.reduce_motion = 0;

    /* a first-row app with no artwork shows the wallpaper in its Top Shelf, and the rows below it have it too: one
     * texture, with one owner when another picture comes */
    S.apps[0].art[0] = 0;
    tex_free(&S.apps[0].art_tex);
    S.apps[0].art_state = 0;
    S.focus = 0;
    answer(TAG_EVENTS, 0, 0, 200, event);
    answer(TAG_WALLPAPER, 0, asked.generation, 200, is_first);
    frame();
    picture(TAG_WALL, 0, S.wall_gen, 1);
    frames(200);
    check(S.pic_top.kind == PIC_WALL && S.pic_a >= 1 && S.grid_wall == 0, "an app with no artwork: the wallpaper is its page's picture");
    int both = live_tex;
    S.focus = 6;
    frames(200);
    check(S.grid_wall >= 1 && S.pic_top.kind == PIC_WALL && live_tex == both, "below it, the same picture behind the apps");
    answer(TAG_EVENTS, 0, 0, 200, event);
    answer(TAG_WALLPAPER, 0, asked.generation, 200, is_second);
    check(S.grid_old && S.pic_top.kind != PIC_WALL && S.pic_top.kind != PIC_HELD && !S.pic_held[0] && !S.pic_held[1] && live_tex == both,
          "another picture: the apps' layer keeps the one before, the Top Shelf's under it lets go");
    frame();
    picture(TAG_WALL, 0, S.wall_gen, 1);
    frames(200);
    check(S.grid_wall >= 1 && !S.grid_old && S.pic_top.kind == PIC_WALL && S.pic_a >= 1 && live_tex == both,
          "the new one is behind the apps, and the page's picture again");
    S.focus = 0;
    frames(200);
    answer(TAG_EVENTS, 0, 0, 200, event);
    answer(TAG_WALLPAPER, 0, asked.generation, 200, is_first);
    check(!S.grid_old && S.pic_top.kind == PIC_HELD && live_tex == both, "on the first row, the page's layer is the one that keeps it");
    reset();
    check(live_tex == 0, "nothing of it is left");
}

/* the sheet on show says so much, on one line (this test's text is ten pixels to a byte) */
static int sheet_says(const char *words)
{
    return S.sheet.nbody == 1 && S.sheet.bw[0] == (int)strlen(words) * 10 + 4;
}

/* The wallpaper from an Immich album: the app list and the service's answers say so and name it; its row in Settings
 * and its sheet; Next Picture, whose answer comes beside the picture's own; and the pictures that come by themselves,
 * which ask nothing of the apps and are in when Home+ is back. */
static void test_wallpaper_album(void)
{
    static const char second[] = "/wallpaper/fedcba9876543210";
    static const char list[] = "{\"apps\":[{\"id\":\"com.example.plain\",\"title\":\"Plain\"}],"
                               "\"wallpaper\":\"/wallpaper/0123456789abcdef\",\"wallpaperAlbum\":\"Alps 2026\"}";
    static const char event[] = "{\"events\":[\"wallpaper\"]}", none[] = "{\"set\":false,\"path\":\"\"}";
    static const char mine[] = "{\"set\":true,\"path\":\"/wallpaper/0123456789abcdef\"}";
    static const char is_first[] = "{\"set\":true,\"path\":\"/wallpaper/0123456789abcdef\",\"album\":\"Alps 2026\"}";
    static const char is_second[] = "{\"set\":true,\"path\":\"/wallpaper/fedcba9876543210\",\"album\":\"Alps 2026\"}";
    static const char nameless[] = "{\"set\":true,\"path\":\"/wallpaper/fedcba9876543210\",\"album\":\"\"}";
    reset();
    S.page_rail = S.prev_rail = S.want_rail = -2, S.feat_req = -1; /* (as Home+ starts) */

    /* where it's from comes with where it is */
    apps_ask();
    answer(TAG_APPS, 0, asked.generation, 200, list);
    check(S.wall_from_album && !strcmp(S.wall_album, "Alps 2026"), "the app list names the wallpaper's album");
    apps_ask();
    int stale = asked.generation;
    answer(TAG_EVENTS, 0, 0, 200, event);
    answer(TAG_WALLPAPER, 0, asked.generation, 200, mine);
    check(S.wall_path[0] && !S.wall_from_album && !S.wall_album[0], "a picture from a phone is from no album");
    answer(TAG_APPS, 0, stale, 200, list);
    check(!S.wall_from_album, "an app list asked for before that says how it was");

    /* Settings: New Picture, under Wallpaper, only with an album; on show, the rows follow */
    settings_page(PAGE_DISPLAY, 6);
    check(S.sheet.n == 8 && S.sheet.it[6].act == ACT_WALLPAPER, "with a picture from a phone, no New Picture");
    answer(TAG_EVENTS, 0, 0, 200, event);
    answer(TAG_WALLPAPER, 0, asked.generation, 200, is_first);
    check(S.wall_from_album && S.sheet.n == 9 && S.sheet.index == 6 && S.sheet.it[7].act == ACT_WALL_EVERY && settings_steps(ACT_WALL_EVERY),
          "with an album, New Picture is under it, and Left and Right change it");
    S.tmdb_configured = 1;
    settings_page(PAGE_DISPLAY, 6);
    check(S.sheet.n == 10 && S.sheet.it[7].act == ACT_WALL_EVERY && S.sheet.it[8].act == ACT_ARTLESS, "and Apps Without Artwork after it");
    check(!strcmp(wall_every(), "Every Day"), "every day, unless it was chosen");
    answer(TAG_PREFS, 0, 0, 200, "{\"wallpaperMinutes\":15}");
    check(!strcmp(wall_every(), "Every 15 Minutes"), "every 15 minutes");
    answer(TAG_PREFS, 0, 0, 200, "{\"wallpaperMinutes\":60}");
    check(!strcmp(wall_every(), "Every Hour"), "every hour");
    answer(TAG_PREFS, 0, 0, 200, "{\"wallpaperMinutes\":1440}");
    check(!strcmp(wall_every(), "Every Day"), "every day again");

    /* the row's sheet: the album's name, and Next Picture first */
    S.at_page = PAGE_DISPLAY, S.at_index = 6;
    wall_action(0);
    check(S.sheet.page == PAGE_CONFIRM && S.sheet.parent == PAGE_DISPLAY && S.sheet.parent_index == 6 && S.sheet.n == 4 &&
          S.sheet.it[0].act == ACT_WALLPAPER && S.sheet.it[0].arg == 3 && S.sheet.it[1].arg == 1 && S.sheet.it[2].arg == 2 && S.sheet.it[3].act == ACT_UP,
          "with an album: Next Picture, Choose Another, Remove Wallpaper, Cancel");
    check(sheet_says("From your Immich album \xE2\x80\x9C" "Alps 2026\xE2\x80\x9D."), "and which album it is");

    /* Next Picture: one at a time, the sheet stays, and the picture comes with the event as any does */
    S.at_page = PAGE_CONFIRM, S.at_index = 0, S.at_parent_index = 6;
    int posts = posts_sent;
    wall_action(3);
    int one = asked.generation;
    check(posts_sent == posts + 1 && !strcmp(asked.path, "/api/wallpaper") && asked.tag == TAG_WALL_NEXT && !strcmp(posted, "{\"next\":true}"),
          "Next Picture asks the service for one");
    check(S.sheet.page == PAGE_CONFIRM && toast_on() && !strcmp(said, "Getting the next picture\xE2\x80\xA6"), "and says so, the sheet still there");
    wall_action(3);
    check(posts_sent == posts + 1, "pressed again meanwhile, it's the same one");
    S.apps[0].feat = 3, S.apps[0].feat_refresh = 0;
    answer(TAG_EVENTS, 0, 0, 200, event);
    answer(TAG_WALLPAPER, 0, asked.generation, 200, is_second);
    check(!strcmp(S.wall_path, second) && S.sheet.page == PAGE_CONFIRM && S.sheet.n == 4, "the picture is another, under the same sheet");
    check(!S.apps[0].feat_refresh, "one picture after another asks nothing of the apps");
    answer(TAG_WALL_NEXT, 0, one, 200, is_second);
    check(!strcmp(said, "Wallpaper changed") && S.sheet.page == PAGE_CONFIRM, "and it says so");
    wall_action(3);
    check(posts_sent == posts + 2 && asked.generation != one, "pressed again after that, it's the next one");
    answer(TAG_WALL_NEXT, 0, one, 200, is_second);
    check(!strcmp(said, "Getting the next picture\xE2\x80\xA6"), "whose answer isn't the one before's");
    answer(TAG_WALL_NEXT, 0, asked.generation, 500, "{\"errorText\":\"Home+ couldn\xE2\x80\x99t reach that server\"}");
    check(!strcmp(said, "Home+ couldn\xE2\x80\x99t reach that server") && !strcmp(S.wall_path, second), "none came: why, in the service's words");
    wall_action(3);
    answer(TAG_WALL_NEXT, 0, asked.generation, 0, NULL);
    check(!strcmp(said, "Couldn\xE2\x80\x99t get the next picture"), "no answer at all: in Home+'s");

    /* back to Settings and on the row again while one is on its way: how it went is still said */
    wall_action(3);
    one = asked.generation;
    settings_page(PAGE_DISPLAY, 6);
    S.at_page = PAGE_DISPLAY, S.at_index = 6;
    wall_action(0);
    check(S.sheet.page == PAGE_CONFIRM && toast_on() && !strcmp(said, "Getting the next picture\xE2\x80\xA6"), "the sheet again, and one's still on its way");
    posts = posts_sent;
    S.at_page = PAGE_CONFIRM, S.at_index = 0, S.at_parent_index = 6;
    wall_action(3);
    check(posts_sent == posts, "so pressed there, it's the same one");
    answer(TAG_WALL_NEXT, 0, one, 200, is_second);
    check(!strcmp(said, "Wallpaper changed"), "and what came of it is said");

    /* Change Album or Picture while one is on its way: nothing more is said of that one */
    wall_action(3);
    one = asked.generation;
    int ran = actions_run;
    wall_action(1);
    check(actions_run == ran + 1 && !toast_on(), "Change Album or Picture opens the phone's page");
    S.keys_for = KEYS_WALLPAPER;
    answer(TAG_KEYS, 0, 0, 200, "{\"open\":true}");
    said[0] = 0;
    answer(TAG_WALL_NEXT, 0, one, 500, "{\"errorText\":\"cancelled\"}");
    check(!said[0] && !toast_on() && S.sheet.page == PAGE_KEYS, "and the picture given up for it isn't a failure");

    /* an album from the phone: the page closes on the row with its first picture, whose name may be empty */
    answer(TAG_EVENTS, 0, 0, 200, event);
    answer(TAG_WALLPAPER, 0, asked.generation, 200, nameless);
    check(S.sheet.page == PAGE_DISPLAY && S.sheet.index == 6 && S.sheet.n == 10 && !strcmp(said, "Wallpaper saved") && S.wall_from_album && !S.wall_album[0],
          "an album's first picture closes the phone's page, back on its row");
    wall_action(0);
    check(S.sheet.n == 4 && sheet_says("From your Immich album."), "an album with no name is an album too");

    /* only what it's from changes: the rows on show follow that as well */
    settings_page(PAGE_DISPLAY, 6);
    answer(TAG_EVENTS, 0, 0, 200, event);
    answer(TAG_WALLPAPER, 0, asked.generation, 200, "{\"set\":true,\"path\":\"/wallpaper/fedcba9876543210\"}");
    check(!strcmp(S.wall_path, second) && !S.wall_from_album && S.sheet.n == 9 && S.sheet.it[7].act == ACT_ARTLESS,
          "the same picture and no album any more: New Picture goes");
    answer(TAG_EVENTS, 0, 0, 200, event);
    answer(TAG_WALLPAPER, 0, asked.generation, 200, is_second);
    check(S.sheet.n == 10, "and comes back with one");

    /* Remove Wallpaper forgets the album, and the apps ask again (Trending Now may come instead); so with a first one */
    S.at_page = PAGE_CONFIRM, S.at_index = 2, S.at_parent_index = 6;
    S.apps[0].feat = 3, S.apps[0].feat_refresh = 0;
    wall_action(2);
    check(!S.wall_path[0] && !S.wall_from_album && !S.wall_album[0] && !strcmp(posted, "{\"remove\":true}") && S.sheet.n == 8,
          "Remove Wallpaper: no picture, no album, neither row");
    check(S.apps[0].feat_refresh, "with no wallpaper any more, the apps ask about their Top Shelf again");
    answer(TAG_WALLPAPER, 0, asked.generation, 200, none);
    S.apps[0].feat_refresh = 0;
    answer(TAG_EVENTS, 0, 0, 200, event);
    answer(TAG_WALLPAPER, 0, asked.generation, 200, is_first);
    check(S.apps[0].feat_refresh, "and so with the first one");

    /* a picture that comes while another app is in front is loaded there and then, so it's in when Home+ is back;
     * one nothing wants waits */
    sheet_close();
    S.apps[0].feat = 3, S.apps[0].feat_refresh = 0;
    frame();
    picture(TAG_WALL, 0, S.wall_gen, 1);
    frames(200);
    check(S.pic_top.kind == PIC_WALL && S.pic_a >= 1, "the wallpaper is on show");
    int shown = live_tex, before = pictured.n;
    S.offscreen = 1;
    answer(TAG_EVENTS, 0, 0, 200, event);
    answer(TAG_WALLPAPER, 0, asked.generation, 200, is_second);
    check(pictured.n == before + 1 && !strcmp(pictured.path, second) && S.wall_state == 1, "hidden, the next picture is asked for at once");
    picture(TAG_WALL, 0, S.wall_gen, 1);
    check(live_tex == shown, "in: the one before goes at once, with nobody to see it change");
    S.offscreen = 0;
    frames(200);
    check(S.pic_top.kind == PIC_WALL && S.pic_a >= 1 && live_tex == shown, "and it's the one on show when Home+ is back");
    S.apps[0].art_state = 2;
    snprintf(S.apps[0].art, sizeof S.apps[0].art, "/art/com.example.plain"); /* an app with artwork of its own */
    S.apps[0].art_tex = r_tex(NULL, 2, 2);
    frames(200);
    wall_release(wall_wanted());
    S.offscreen = 1;
    before = pictured.n;
    answer(TAG_EVENTS, 0, 0, 200, event);
    answer(TAG_WALLPAPER, 0, asked.generation, 200, is_first);
    check(pictured.n == before && S.wall_state == 0 && !S.wall_tex, "hidden with nothing that wants it, it isn't");
    S.offscreen = 0;
    reset();

    /* hidden below the first row: the new picture takes the place of the one before as it comes, unseen */
    static const char rows[] = "{\"apps\":[{\"id\":\"a.one\",\"title\":\"One\"},{\"id\":\"a.two\",\"title\":\"Two\"},{\"id\":\"a.three\",\"title\":\"Three\"},"
                               "{\"id\":\"a.four\",\"title\":\"Four\"},{\"id\":\"a.five\",\"title\":\"Five\"},{\"id\":\"a.six\",\"title\":\"Six\"},"
                               "{\"id\":\"b.seven\",\"title\":\"Seven\"}],\"wallpaper\":\"/wallpaper/0123456789abcdef\",\"wallpaperAlbum\":\"Alps 2026\"}";
    S.page_rail = S.prev_rail = S.want_rail = -2, S.feat_req = -1;
    apps_ask();
    answer(TAG_APPS, 0, asked.generation, 200, rows);
    S.focus = 6;
    frame();
    picture(TAG_WALL, 0, S.wall_gen, 1);
    frames(200);
    check(S.grid_wall >= 1 && !S.grid_old, "behind the apps, the album's picture");
    shown = live_tex;
    S.offscreen = 1;
    answer(TAG_EVENTS, 0, 0, 200, event);
    answer(TAG_WALLPAPER, 0, asked.generation, 200, is_second);
    check(S.grid_old && !S.wall_tex, "another while hidden: the one before is kept until it's in");
    wall_release(wall_wanted());
    check(S.grid_old && live_tex == shown, "with nothing yet to take its place, it stays");
    picture(TAG_WALL, 0, S.wall_gen, 1);
    check(!S.grid_old && S.grid_old_a == 0 && S.wall_tex && S.grid_wall >= 1 && live_tex == shown, "in: the one before goes, with nobody to see it change");
    S.offscreen = 0;
    reset();
    check(live_tex == 0, "nothing of it is left");
}

static void frames_go(int n)
{
    for (int i = 0; i < n; i++) {
        int anim = 0;
        sw_update(0.016f, &anim);
    }
}

static void app_add(const char *id, const char *title)
{
    App *a = &S.apps[S.napps++];
    copy_id(a->id, id);
    snprintf(a->title, sizeof a->title, "%s", title);
}

/* ------------------------------------------------------------------ the people of the household (people.c) */

#define WHO(id, name) "{\"id\":\"" id "\",\"name\":\"" name "\",\"color\":1}"
#define PEOPLE(now, list) "{\"people\":{\"now\":\"" now "\",\"list\":[" list "]},\"stremio\":{\"connected\":true}}"
#define TWO(now) PEOPLE(now, WHO("1", "Anna") "," WHO("2", "Bea"))
#define THREE(now) PEOPLE(now, WHO("1", "Anna") "," WHO("2", "Bea") "," WHO("3", "Carlo"))
#define TITLE(id) "{\"id\":\"" id "\",\"name\":\"Name " id "\",\"type\":\"movie\",\"progress\":0.4}"
#define THEIRS(list) "{\"connected\":true,\"stremio\":true,\"items\":[" list "]}" /* the Top Shelf's Continue Watching */

static void people_apps(void)
{
    reset();
    app_add("io.strem.tv", "Stremio");
    app_add(YOUTUBE_APP, "YouTube");
    rebuild_items();
    S.service_ok = 1;
}

static void test_people(void)
{
    people_apps();
    int before = live_tex;

    /* one person: as it was */
    accounts_ask();
    answer(TAG_ACCOUNTS, 0, asked.generation, 200, "{\"people\":{\"now\":\"1\",\"list\":[]},\"stremio\":{\"connected\":true}}");
    check(S.accounts_known && !people_on() && S.rail_stremio, "one person, whose accounts are known");
    rail_request(SRC_STREMIO);
    answer(TAG_STREMIO, SRC_STREMIO, asked.generation, 200, THEIRS(TITLE("s1")));
    check(S.nrail == 1, "their titles");

    /* a second one is added on a phone, and is in use */
    int old_rail = S.people.turn;
    answer(TAG_EVENTS, 0, 0, 200, "{\"events\":[\"people\",\"keys\"]}");
    answer(TAG_ACCOUNTS, 1, S.people.asked, 200, TWO("2"));
    check(people_on() && !strcmp(people_name(), "Bea") && S.people.turn == old_rail + 1, "the one added is in use");
    check(!S.nrail && asked.tag == TAG_STREMIO && asked.generation == S.people.turn, "and their titles are asked for");
    answer(TAG_STREMIO, SRC_STREMIO, old_rail, 200, "{\"connected\":true,\"stremio\":false,\"items\":[]}");
    check(S.rail_stremio, "an answer about the one before isn't taken");
    answer(TAG_STREMIO, SRC_STREMIO, old_rail, 200, THEIRS(TITLE("s1")));
    check(!S.nrail, "nor are their titles");
    answer(TAG_STREMIO, SRC_STREMIO, S.people.turn, 200, THEIRS(TITLE("s2") "," TITLE("s3")));
    check(S.nrail == 2 && !strcmp(S.rail[0].id, "s2") && !S.recents.open, "hers are, on the Top Shelf");

    int sent = posts_sent;
    people_use("2");
    check(posts_sent == sent, "picking whoever is in use does nothing");
    people_use("1");
    check(posts_sent == sent + 1 && !strcmp(posted, "{\"use\":\"1\"}") && !strcmp(people_name(), "Anna"), "a switch, said at once");
    check(!S.nrail && !S.accounts_known, "with nothing of hers left");
    asked.tag = 0;
    rail_request(SRC_STREMIO), accounts_ask();
    check(!asked.tag, "nothing is asked for while the service changes over");
    people_use("2"), people_use("1"), people_use("2");
    check(posts_sent == sent + 1, "nor another change");
    answer(TAG_PEOPLE, 0, S.people.asked, 200, TWO("1"));
    check(posts_sent == sent + 2 && !strcmp(posted, "{\"use\":\"2\"}") && S.people.busy && !S.accounts_known, "the last one picked goes next");
    answer(TAG_PEOPLE, 0, S.people.asked, 200, TWO("2"));
    check(!S.people.busy && S.accounts_known && asked.tag == TAG_STREMIO && !strcmp(people_name(), "Bea"), "and then their titles");
    int turn = S.people.turn;
    answer(TAG_EVENTS, 0, 0, 200, "{\"events\":[\"people\"]}");
    answer(TAG_ACCOUNTS, 1, S.people.asked, 200, TWO("2"));
    check(S.people.turn == turn && asked.tag == TAG_ACCOUNTS, "the event about it changes nothing");
    answer(TAG_STREMIO, SRC_STREMIO, turn, 200, THEIRS(""));
    check(!S.nrail, "who has no titles");

    /* the service refuses, and says what's true */
    people_use("1");
    answer(TAG_PEOPLE, 0, S.people.asked, 0, NULL);
    check(!S.people.busy && asked.tag == TAG_ACCOUNTS && asked.index == 1, "a change that failed asks who it is");
    answer(TAG_ACCOUNTS, 1, S.people.asked, 200, TWO("2"));
    check(!strcmp(people_name(), "Bea") && S.accounts_known && asked.tag == TAG_STREMIO, "and goes back to them");

    /* YouTube's Top Shelf is the owner's of the sign-in */
    App *yt = app_by_id(YOUTUBE_APP);
    featured_request(yt);
    int at = asked.index, gen = asked.generation;
    people_use("1");
    answer(TAG_FEATURED, at, gen, 200, "{\"kind\":\"subscriptions\",\"items\":[{\"id\":\"yt:1\",\"name\":\"Hers\"}]}");
    check(yt->feat == 0 && S.feat_req < 0, "someone else's subscriptions aren't taken");
    answer(TAG_PEOPLE, 0, S.people.asked, 200, TWO("1"));

    /* Settings */
    settings_page(PAGE_ACCOUNTS, 0);
    check(S.sheet.it[0].act == ACT_PEOPLE && strstr(S.sheet.it[0].spoken, "Anna"), "Accounts says whose they are");
    settings_page(PAGE_PEOPLE, 0);
    check(S.sheet.n == 4 && S.sheet.it[0].check && !S.sheet.it[1].check, "the two of them, Add Profile and Done");
    people_action(ACT_PERSON, 0, "2");
    check(S.sheet.page == PAGE_PERSON && S.sheet.it[0].act == ACT_PERSON_USE && S.sheet.parent == PAGE_PEOPLE && S.sheet.parent_index == 1, "her sheet");
    S.at_page = PAGE_PERSON, S.at_index = 2;
    people_action(ACT_PERSON_COLOR, 0, "");
    check(!strcmp(posted, "{\"id\":\"2\",\"color\":2}") && S.people.who[1].color == 2 && S.sheet.index == 2, "another colour");
    answer(TAG_PEOPLE, 0, S.people.asked, 200, TWO("1"));
    check(S.sheet.page == PAGE_PERSON && S.sheet.index == 2, "the sheet stays where it is");
    S.at_index = 1;
    people_action(ACT_PERSON_NAME, 1, "");
    check(!strcmp(posted, "{\"for\":\"person\",\"id\":\"2\"}") && asked.tag == TAG_KEYS, "her name, on a phone");
    answer(TAG_KEYS, 0, 0, 200, "{\"open\":true}");
    check(S.sheet.page == PAGE_KEYS && S.sheet.parent == PAGE_PERSON && S.sheet.parent_index == 1, "its QR code");
    answer(TAG_EVENTS, 0, 0, 200, "{\"events\":[\"people\",\"keys\"]}");
    answer(TAG_ACCOUNTS, 1, S.people.asked, 200, PEOPLE("1", WHO("1", "Anna") "," WHO("2", "Beatrice")));
    check(S.sheet.page == PAGE_PERSON && !strcmp(S.sheet.heading, "Beatrice"), "typed, it's back on her sheet");
    S.at_index = 3;
    people_action(ACT_PERSON_REMOVE, 0, "");
    check(S.sheet.page == PAGE_CONFIRM && S.sheet.index == 1 && S.sheet.parent == PAGE_PERSON, "Remove asks first, on Cancel");
    people_action(ACT_PERSON_REMOVE, 1, "");
    check(!strcmp(posted, "{\"remove\":\"2\"}"), "then removes her");
    answer(TAG_PEOPLE, 0, S.people.asked, 200, PEOPLE("1", ""));
    check(!people_on() && S.sheet.page == PAGE_ACCOUNTS && S.sheet.it[S.sheet.n - 1].act == ACT_PERSON_NAME, "one person again: Accounts, with Add Profile");
    check(people_index() == -1, "nobody has a profile: the top bar has the figure");
    answer(TAG_EVENTS, 0, 0, 200, "{\"events\":[\"people\"]}");
    answer(TAG_ACCOUNTS, 1, S.people.asked, 200, PEOPLE("1", WHO("1", "Anna")));
    check(!people_on() && people_index() == 0, "the last one left keeps their picture in the top bar");
    sheet_close();
    reset();
    check(live_tex == before, "nothing of them is left");
}

#define FACED(id, name, picture) "{\"id\":\"" id "\",\"name\":\"" name "\",\"color\":1,\"picture\":\"" picture "\"}"

static void people_say(const char *json)
{
    answer(TAG_EVENTS, 0, 0, 200, "{\"events\":[\"people\"]}");
    answer(TAG_ACCOUNTS, 1, S.people.asked, 200, json);
}

static int face_in(int large, int gen, int ok)
{
    unsigned char px[16] = { 0 };
    Result r = { .tag = TAG_FACE, .index = large, .generation = gen, .status = ok ? 200 : 404 };
    if (ok) r.rgba = px, r.w = r.h = 2;
    return handle_result(&r);
}

/* A picture of their own: asked for once, kept while it's the same, another in its place, the letter when there's none */
static void test_faces(void)
{
    people_apps();
    int before = live_tex;
    pictured.n = 0;
    answer(TAG_ACCOUNTS, 0, S.people.turn, 200, PEOPLE("1", FACED("1", "Anna", "aa") "," WHO("2", "Bea")));
    __typeof__(S.people.who[0]) *anna = &S.people.who[0];
    check(pictured.n == 1 && pictured.tag == TAG_FACE && !strcmp(pictured.path, "/face/1/aa") && anna->face_state == 1, "hers is asked for, nobody else's");
    int gen = anna->face_gen, sent = live_tex;
    people_picture(0, 0, 0, 40, 255);
    check(!anna->letter, "no letter for the moment it takes");
    check(face_in(0, gen, 1) && anna->face && anna->face_state == 2, "it's in");
    answer(TAG_EVENTS, 0, 0, 200, "{\"events\":[\"people\"]}");
    answer(TAG_ACCOUNTS, 1, S.people.asked, 200, PEOPLE("1", WHO("2", "Bea") "," FACED("1", "Annie", "aa")));
    anna = &S.people.who[1];
    check(pictured.n == 1 && anna->face && anna->face_gen == gen, "another name, another place: the same picture, not asked for again");

    answer(TAG_EVENTS, 0, 0, 200, "{\"events\":[\"people\"]}");
    answer(TAG_ACCOUNTS, 1, S.people.asked, 200, PEOPLE("1", FACED("1", "Annie", "bb") "," WHO("2", "Bea")));
    anna = &S.people.who[0];
    check(pictured.n == 2 && !strcmp(pictured.path, "/face/1/bb") && !anna->face, "another picture");
    check(!face_in(0, gen, 1) && !anna->face, "the one before comes too late");
    face_in(0, anna->face_gen, 0);
    people_picture(0, 0, 0, 40, 255);
    check(anna->face_state == 3 && anna->letter, "it can't be had: her letter");
    answer(TAG_EVENTS, 0, 0, 200, "{\"events\":[\"people\"]}");
    answer(TAG_ACCOUNTS, 1, S.people.asked, 200, PEOPLE("1", FACED("1", "Annie", "bb") "," WHO("2", "Bea") ));
    anna = &S.people.who[0];
    check(pictured.n == 3 && anna->face_state == 1, "it's tried again with the next answer");
    face_in(0, anna->face_gen, 1);

    /* the first setup's end: the look is saved, setup is over, and whoever set it up stays in use */
    S.welcome = WELCOME_TILES, S.onboarded = 0, S.preview_look = LOOK_CLEAR;
    welcome_page(0);
    check(S.sheet.n == 6 && S.sheet.it[4].act == ACT_FINISH_LOOK && S.sheet.it[5].arg == 1, "Start Using Home+, and Add Family Profiles beside it");
    welcome_finish();
    people_first();
    check(S.onboarded && !strcmp(posted, "{\"for\":\"person\",\"id\":\"\",\"stay\":true}"), "the phone's page, for someone who isn't in use yet");
    answer(TAG_KEYS, 0, 0, 200, "{\"open\":true}");
    check(S.sheet.page == PAGE_KEYS && !S.sheet.parent, "Cancel goes to the home screen");
    int turn = S.people.turn;
    people_say(PEOPLE("1", FACED("1", "Annie", "bb") "," WHO("2", "Bea") "," WHO("3", "Carlo")));
    check(S.sheet.page == PAGE_PEOPLE && !S.sheet.parent && S.people.turn == turn, "then who there is, nobody switched");
    people_action(ACT_PERSON_NAME, 0, "");
    check(strstr(posted, "\"stay\":true") != NULL, "another one stays out of use too");
    people_action(ACT_PEOPLE, 0, "");
    people_action(ACT_PERSON_NAME, 0, "");
    check(!strstr(posted, "stay"), "later, someone new is in use");

    /* Settings: Remove Picture in Colour's place */
    settings_page(PAGE_PEOPLE, 0);
    people_action(ACT_PERSON, 0, "1");
    check(S.sheet.it[1].act == ACT_PERSON_NO_PICTURE, "with a picture there's no colour to choose");
    S.at_page = PAGE_PERSON, S.at_index = 1;
    people_action(ACT_PERSON_NO_PICTURE, 0, "");
    check(!strcmp(posted, "{\"id\":\"1\",\"picture\":false}"), "Remove Picture");
    answer(TAG_PEOPLE, 0, S.people.asked, 200, TWO("1"));
    check(!S.people.who[0].face && S.sheet.page == PAGE_PERSON && S.sheet.it[1].act == ACT_PERSON_COLOR, "gone, and its colour is there again");
    sheet_close();
    reset();
    check(live_tex == before && sent >= before, "no picture is left");
}

#define ASKS(now, n) "{\"people\":{\"now\":\"" now "\",\"list\":[" WHO("1", "Anna") "," WHO("2", "Bea") "],\"choose\":" n "},\"stremio\":{\"connected\":true}}"


/* The Control Center's tabs, and the profiles in the first */
static void test_tabs(void)
{
    people_apps();
    int before = live_tex;
    answer(TAG_ACCOUNTS, 0, S.people.turn, 200, TWO("1"));
    cc_open();
    check(S.cc.tab == CC_CONTROLS && !S.cc.on_tabs && !S.cc.list, "it opens on its controls");
    S.cc.on_tabs = 1; /* (Up from the top row: input.c has the keys) */
    cc_tabs_key(SDLK_LEFT);
    check(S.cc.tab == CC_PEOPLE && S.cc.list == CC_LIST_PEOPLE && S.cc.list_n == 3 && S.cc.on_tabs, "Left shows the profiles and Add Profile at once");
    cc_tabs_key(SDLK_LEFT);
    check(S.cc.tab == CC_PEOPLE, "nothing before the first tab");
    cc_tabs_key(SDLK_RIGHT);
    check(S.cc.tab == CC_CONTROLS && !S.cc.list, "Right goes back to the controls");
    cc_tabs_key(SDLK_RIGHT);
    check(S.cc.tab == CC_CONTROLS, "nothing after the last");
    cc_close();

    cc_open();
    cc_tab(CC_PEOPLE);
    check(S.cc.list_index == 0, "the one in use has the focus");
    int sent = posts_sent;
    cc_list_key(SDLK_DOWN);
    cc_activate();
    check(posts_sent == sent + 1 && !strcmp(posted, "{\"use\":\"2\"}") && !S.cc.open && S.people.told_until, "OK on another switches, closes it and says the name in the top bar");
    check(!S.recents.open, "and opens nothing in its place");
    answer(TAG_PEOPLE, 0, S.people.asked, 200, TWO("2"));
    fake_ticks += 5000;
    int anim = 0;
    choose_update(0.016f, &anim);
    check(!S.people.told_until, "for a moment");
    cc_open();
    cc_tab(CC_PEOPLE);
    cc_list_key(SDLK_UP), cc_list_key(SDLK_UP);
    check(S.cc.on_tabs, "Up from the first row goes to the tabs");
    cc_tabs_key(SDLK_UP);
    check(!S.cc.open, "and Up again closes it");
    cc_open();
    cc_tab(CC_PEOPLE);
    people_say(TWO("1"));
    check(S.cc.list == CC_LIST_PEOPLE && S.cc.list_val[0] && !S.cc.list_val[1], "someone else in use meanwhile: the tick moves");
    people_say(PEOPLE("1", ""));
    check(S.cc.list_n == 1 && S.cc.list_index == 0, "alone again: only Add Profile");
    cc_activate();
    check(!strcmp(posted, "{\"for\":\"person\",\"id\":\"\"}"), "which opens the phone's page");
    cc_close();
    reset();
    check(live_tex == before, "nothing of the tabs is left");
}

/* A switch: all of Home+ is the other's, and nothing of the one before comes late or is saved as theirs */
static int seen_ask[4], first_gen;
static void settings_asks(int tag, int index, int generation, const char *body)
{
    (void)index, (void)body;
    seen_ask[0] += tag == TAG_PREFS, seen_ask[1] += tag == TAG_LAYOUT, seen_ask[2] += tag == TAG_APPS, seen_ask[3] += tag == TAG_CONTROL;
    if (tag == TAG_PREFS) first_gen = generation;
}

static void test_people_settings(void)
{
    people_apps();
    S.focus = S.people.turn = 0;
    answer(TAG_LAYOUT, 0, S.people.mine, 200, "{\"order\":[\"" YOUTUBE_APP "\"],\"hidden\":[]}");
    check(!S.focus && !strcmp(item_app(0)->id, YOUTUBE_APP), "as Home+ starts, the focus is on the first app, whichever comes first, the apps or their order");
    people_apps();
    answer(TAG_ACCOUNTS, 0, S.people.turn, 200, TWO("1"));
    answer(TAG_PREFS, 0, S.people.mine, 200, "{\"iconLook\":\"clear\",\"largeText\":2,\"highContrast\":true}");
    answer(TAG_LAYOUT, 0, S.people.mine, 200, "{\"order\":[\"" YOUTUBE_APP "\"],\"hidden\":[]}");
    check(S.icon_look == LOOK_CLEAR && S.large_text == 2 && !strcmp(item_app(0)->id, YOUTUBE_APP), "Home+ as Anna has made it");
    int before = S.people.mine, wall = S.wall_req, sent = posts_sent;
    S.focus = 2;
    home_asked = settings_asks;
    people_use("2");
    save_layout();
    check(posts_sent == sent + 1 && !strcmp(posted, "{\"use\":\"2\"}"), "her apps aren't saved as Bea's");
    check(!seen_ask[0] && !seen_ask[1], "nothing's asked for till the service has Bea's in place");
    answer(TAG_PEOPLE, 0, S.people.asked, 200, TWO("2"));
    home_asked = NULL;
    check(seen_ask[0] == 1 && seen_ask[1] == 1 && seen_ask[2] == 1 && seen_ask[3] == 1 && S.wall_req != wall, "then all of it, once");
    answer(TAG_PREFS, 0, before, 200, "{\"iconLook\":\"tinted\",\"largeText\":1}");
    answer(TAG_LAYOUT, 0, before, 200, "{\"order\":[\"io.strem.tv\"],\"hidden\":[]}");
    check(S.icon_look == LOOK_CLEAR && !S.layout_loaded, "a late answer about Anna's isn't taken");
    answer(TAG_PREFS, 0, first_gen, 200, "{\"iconLook\":\"dark\"}");
    S.focus = 0;
    answer(TAG_LAYOUT, 0, S.people.mine, 200, "{\"order\":[],\"hidden\":[\"" YOUTUBE_APP "\"]}");
    check(S.icon_look == LOOK_DARK && !S.large_text && !S.high_contrast, "Bea's look and Accessibility");
    check(S.layout_loaded && strcmp(item_app(0)->id, YOUTUBE_APP) && !S.focus, "and her apps, from the first, as the one in focus isn't among them");
    answer(TAG_LAYOUT, 0, S.people.mine, 200, "{\"order\":[\"" YOUTUBE_APP "\"],\"hidden\":[]}");
    check(S.focus == 1 && !strcmp(item_app(1)->id, "io.strem.tv"), "one that is keeps the focus, so the Top Shelf stays on it");
    sent = posts_sent;
    save_layout();
    check(posts_sent == sent + 1, "which she can change");
    S.large_text = S.high_contrast = 0;
    reset();
}

/* "Who's Watching?" as the TV comes on */
static void test_choosing(void)
{
    people_apps();
    S.setup = SETUP_DONE, S.onboarded = 1;
    answer(TAG_ACCOUNTS, 0, S.people.turn, 200, TWO("1"));
    check(!S.people.choosing, "nobody asks while it's on");
    people_say(ASKS("1", "7"));
    check(S.people.choosing && S.recents.open && S.people.index == 0, "it asks, on the one in use");
    sw_key(SDLK_LEFT);
    check(S.people.index == 0, "nothing before the first");
    sw_key(SDLK_RIGHT);
    check(S.people.index == 1 && !strcmp(choose_says(), "Bea"), "Right goes to the next");
    int sent = posts_sent;
    sw_ok();
    check(posts_sent == sent + 1 && S.people.busy && !strcmp(people_name(), "Bea"), "OK switches");
    frames_go(200);
    check(!S.people.choosing && !strcmp(posted, "{\"chosen\":7}"), "and it says that it's answered");
    check(!S.recents.open && !S.nrail, "the home screen is there again, with nothing of Anna's");
    answer(TAG_PEOPLE, 0, S.people.asked, 200, ASKS("2", "7"));
    check(!S.people.choosing, "an answer from before that doesn't ask again");
    answer(TAG_STREMIO, SRC_STREMIO, S.people.turn, 200, THEIRS(TITLE("s2")));
    frames_go(200);
    check(!S.recents.open && S.zone == ZONE_GRID && !strcmp(shelf_app()->id, "io.strem.tv") && !strcmp(S.rail[0].id, "s2"), "and the Top Shelf has her titles, on the app it was on");
    people_say(ASKS("2", "8"));
    check(S.people.choosing && S.people.index == 1, "the next time the TV comes on does");
    sw_key(SDLK_ESCAPE);
    sent = posts_sent;
    frames_go(200);
    check(!S.people.choosing && posts_sent == sent + 1 && !strcmp(posted, "{\"chosen\":8}") && !strcmp(people_name(), "Bea"), "Back goes on as before");

    people_say(ASKS("2", "20"));
    sent = posts_sent;
    sw_ok();
    check(!S.people.busy && !S.recents.open && posts_sent == sent && S.nrail == 1, "the same one again: Home+ as it was");
    frames_go(200);

    S.sheet.open = 1, S.sheet.page = PAGE_SIGNIN;
    people_say(ASKS("2", "9"));
    check(!S.people.choosing && !strcmp(posted, "{\"chosen\":9}"), "a sign-in under way isn't interrupted, now or after it");
    S.sheet.open = 0, S.sheet.page = 0;
    people_say(ASKS("2", "10"));
    people_say(PEOPLE("2", ""));
    sw_ok();
    frames_go(200);
    check(!S.people.choosing, "the others removed while it asks: it still ends");
    reset();
}

static struct { int tag, index, gen, use, is; } on_way[64]; /* use: who a change is to; is: whose the answer is, -1: the service hasn't got to it */
static int n_on_way;
static void home_asks(int tag, int index, int generation, const char *body)
{
    if ((tag != TAG_PEOPLE && tag != TAG_ACCOUNTS && tag != TAG_STREMIO) || n_on_way == 64) return;
    int use = -1;
    if (tag == TAG_PEOPLE) sscanf(body, "{\"use\":\"%d", &use), use--;
    on_way[n_on_way].tag = tag, on_way[n_on_way].index = index, on_way[n_on_way].gen = generation;
    on_way[n_on_way].use = use, on_way[n_on_way++].is = -1;
}

/* Switches, changes from outside and answers in any order (the same on every computer): in the end what's on show is of the
 * one in use, and nothing of anyone else's was ever shown */
static void test_people_random(void)
{
    unsigned seed = 7;
#define RND(n) ((seed = seed * 1103515245u + 12345u, seed >> 16) % (n))
    static const char *const status[] = { THREE("1"), THREE("2"), THREE("3") };
    static const char *const lists[] = { THEIRS(TITLE("s1")), THEIRS(TITLE("s2")), THEIRS(TITLE("s3")) };
    int bad = 0, wrong = 0;
    for (int run = 0; run < 300; run++) {
        people_apps();
        int now = 0;
        n_on_way = 0;
        answer(TAG_ACCOUNTS, 0, S.people.turn, 200, status[0]);
        home_asked = home_asks;
        rail_request(SRC_STREMIO);
        for (int step = 0; step < 60 || n_on_way; step++) {
            int what = step < 60 ? (int)RND(5) : 4, k = n_on_way ? (int)RND(n_on_way) : -1;
            if (what == 0) people_use(S.people.who[RND(3)].id);
            else if (what == 1 && run % 2 && RND(3) == 0) now = (int)RND(3), answer(TAG_EVENTS, 0, 0, 200, "{\"events\":[\"people\"]}"); /* over another app */
            else if (what >= 2 && k >= 0) {
                __typeof__(on_way[0]) *q = &on_way[k], a;
                if (q->is < 0) { /* the service gets to it: whose it is, is who's in use now */
                    int change = q->tag == TAG_PEOPLE;
                    if (change) now = q->use;
                    q->is = now;
                    if (change) answer(TAG_EVENTS, 0, 0, 200, "{\"events\":[\"people\"]}");
                } else { /* its answer arrives */
                    a = *q;
                    *q = on_way[--n_on_way];
                    answer(a.tag, a.index, a.gen, 200, a.tag == TAG_STREMIO ? lists[a.is] : status[a.is]);
                }
            }
            if (!(run % 2) && S.nrail && S.rail[0].id[1] != S.people.now[0]) wrong++; /* (changed from outside, they can come before the event) */
        }
        home_asked = NULL;
        if (S.people.now[0] != '1' + now || !S.accounts_known || S.people.busy || !S.nrail || S.rail[0].id[1] != '1' + now) bad++;
        sw_reset();
    }
    reset();
    if (wrong || bad) printf("  (%d shown under another name, %d ends wrong)\n", wrong, bad);
    check(!wrong, "nobody's titles are ever shown under another name");
    check(!bad, "and in the end they're of the one in use");
}

int main(void)
{
    test_people();
    test_faces();
    test_tabs();
    test_people_settings();
    test_choosing();
    test_people_random();
    test_art_leak_and_bounds();
    test_apps_sig_past_4k();
    test_inputs_row();
    test_input_icon_replacement();
    test_sort_by_name();
    test_layout_not_in_yet();
    test_sort_inputs_in_both();
    test_sheet_zero_and_empty_split();
    test_access_preferences();
    test_access_actions();
    test_cc_adjacent_controls();
    test_cc_input_key_gallery_and_pointer();
    test_resume_unknown();
    test_cc_older_answers();
    test_cc_quick_answers();
    test_cc_slow_control();
    test_cc_own_state_from_before();
    test_cc_moved_meanwhile();
    test_cc_random_answers();
    test_another_list();
    test_release_news();
    test_update_store();
    test_waiting_for_the_service();
    test_keys_below_the_first_row();
    test_signin_older_answers();
    test_signin_code_expired();
    test_accounts_at_the_start();
    test_large_text_control_center();
    test_rail_switch_to_empty();
    test_picture_had_later();
    test_wallpaper();
    test_wallpaper_behind_the_grid();
    test_wallpaper_album();
    printf(failures ? "state: %d failed\n" : "state: all passed\n", failures);
    return failures != 0;
}

/* Home+ native: state/lifecycle regression tests (results.c, apps.c, shelf.c, cc.c, cc_list.c, sheet.c, settings.c,
 * accounts.c, wallpaper.c).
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

static void note_asked(const char *path, int tag, int index, int generation)
{
    snprintf(asked.path, sizeof asked.path, "%s", path);
    asked.tag = tag, asked.index = index, asked.generation = generation;
}
void net_get_json(const char *path, int tag, int index, int generation) { note_asked(path, tag, index, generation); }
void net_post_for(const char *path, const char *body, int tag, int index, int generation)
{
    note_asked(path, tag, index, generation);
    snprintf(posted, sizeof posted, "%s", body);
    posts_sent++;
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
void net_wake_service(void) {}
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
int is_stremio_origin(const App *a) { (void)a; return 0; }
void net_bump(int tag, int index, int generation) { (void)tag; (void)index; (void)generation; }
void sw_open(void) {}
void sw_reset(void) { S.recents.open = 0; }
void sw_fill(const char *json) { (void)json; }
void updates_result(Result *r) { (void)r; }
void on_status(Result *r) { (void)r; }
void on_language(Result *r) { (void)r; }
void on_elevate(Result *r) { (void)r; }
void on_origin(Result *r) { (void)r; }
void setup_set(int state) { S.setup = state; }
void welcome_page(int index) { (void)index; }
void welcome_next(void) {}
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

    /* an input hidden while it was a tile isn't in the row */
    snprintf(S.hidden[S.nhidden++], ID_LEN, "%s", "com.webos.app.hdmi1");
    S.inputs_off = 0;
    inputs_rebuild();
    check(S.ninputs == 0, "a hidden input stays out of the row");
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
    parse_control(ctrl, S.cc.edits);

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
    cc_ask(1);
    check(!strcmp(asked.path, "/api/control") && asked.tag == TAG_CONTROL && asked.index == 1, "the controls are asked for quietly as Home+ starts");
    cc_open();
    check(!strcmp(asked.path, "/api/control") && asked.tag == TAG_CONTROL && !asked.index, "opening the Control Center asks for them");
    answer(TAG_CONTROL, 0, asked.generation, 200, control_state("small", 0, 0, 1));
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
    answer(TAG_CONTROL, 0, ran, 200, control_state("small", 1, 0, 2));
    check(S.cc.n == 2 && S.cc.it[0].units == 2, "an answer from before a new size doesn't put the old one back");
    check(S.cc.ninputs == 2, "...but what isn't the list is taken from it: the inputs");
    answer(TAG_CONTROL, 0, saved, 200, control_state("wide", 1, 0, 2));
    check(S.cc.it[0].units == 2 && S.cc.it[1].on, "the save's own answer is the list from then on");

    /* one is moved (picked up, a place right, put down), with an answer from before on its way */
    cc_ask(0);
    int old = asked.generation;
    S.cc.editing = 1;
    S.cc.index = 0;
    cc_activate();
    cc_move(1, 0);
    cc_activate();
    saved = asked.generation;
    check(S.cc.picked < 0 && !strcmp(S.cc.it[0].id, "mute") && !strcmp(S.cc.it[1].id, "sleep") && saved != old, "a control is moved, and the list saved");
    answer(TAG_CONTROL, 0, old, 200, control_state("wide", 1, 0, 2));
    check(!strcmp(S.cc.it[0].id, "mute") && !strcmp(S.cc.it[1].id, "sleep"), "an answer from before a move doesn't undo it");

    /* one is added from the gallery */
    cc_ask(0);
    old = asked.generation;
    cc_add(2);
    saved = asked.generation;
    check(S.cc.n == 3 && !strcmp(S.cc.it[2].id, "hdr") && saved != old, "a control is added, and the list saved");
    answer(TAG_CONTROL, 0, old, 200, control_state("wide", 1, 0, 2));
    check(S.cc.n == 3 && !strcmp(S.cc.it[2].id, "hdr"), "an answer from before one was added doesn't take it off");

    /* ...and removed again */
    cc_ask(0);
    old = asked.generation;
    S.cc.index = 2;
    cc_remove();
    saved = asked.generation;
    check(S.cc.n == 2 && saved != old, "a control is removed, and the list saved");
    answer(TAG_CONTROL, 0, old, 200, control_state("wide", 1, 1, 2));
    check(S.cc.n == 2, "an answer from before one was removed doesn't bring it back");

    /* What there's no room for changes nothing, so an answer on its way is still the list. The grid is full: the
     * three in its first row (Sleep Timer and Mute small, Dynamic Tone Mapping wide), six Large ones in the six under it. */
    answer(TAG_CONTROL, 0, asked.generation, 200, control_state("small", 0, 1, 1));
    for (int i = 0; i < 6; i++) {
        CCItem *c = &S.cc.it[S.cc.n++];
        memset(c, 0, sizeof *c);
        snprintf(c->id, sizeof c->id, "large%d", i);
        c->units = 4;
        c->available = 1;
    }
    cc_pack();
    check(S.cc.n == 9 && cc_placed() == 9 && S.cc.plus_row < 0, "the grid is full, every control on it");
    cc_ask(0);
    old = asked.generation;
    int edits = S.cc.edits, posts = posts_sent;
    S.cc.index = 0;
    cc_resize(3);
    check(S.cc.edits == edits && posts_sent == posts, "a size that isn't one changes nothing");
    cc_resize(2);
    check(S.cc.it[0].units == 1 && cc_placed() == 9 && S.cc.edits == edits && posts_sent == posts && S.cc.problem != NULL,
          "a size there's no room for is said, and changes nothing");
    cc_add(2);
    check(S.cc.n == 9 && cc_placed() == 9 && S.cc.edits == edits && posts_sent == posts, "nor does a control there's no room for");
    answer(TAG_CONTROL, 0, old, 200, control_state("small", 1, 1, 1));
    check(S.cc.n == 3 && S.cc.it[1].on, "with nothing changed here, the answer that was on its way is the list");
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
    answer(TAG_CONTROL, 0, asked.generation, 200, control_state("small", 0, 0, 1));
    S.cc.index = 0;
    cc_move(0, -1);
    check(!S.cc.open && S.zone == ZONE_GRID && S.focus == 7, "Up out of it: the same");

    /* a control that closes it for something else (Recents), which then opens over that tile */
    settings_key();
    answer(TAG_CONTROL, 0, asked.generation, 200, recents);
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
                  "{\"appId\":\"com.webos.app.hdmi2\",\"label\":\"HDMI 2\",\"plugged\":false}]}", S.cc.edits);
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

int main(void)
{
    test_art_leak_and_bounds();
    test_apps_sig_past_4k();
    test_inputs_row();
    test_sheet_zero_and_empty_split();
    test_access_preferences();
    test_access_actions();
    test_cc_adjacent_controls();
    test_cc_input_key_gallery_and_pointer();
    test_cc_older_answers();
    test_keys_below_the_first_row();
    test_signin_older_answers();
    test_signin_code_expired();
    test_large_text_control_center();
    test_rail_switch_to_empty();
    test_wallpaper();
    test_wallpaper_behind_the_grid();
    test_wallpaper_album();
    printf(failures ? "state: %d failed\n" : "state: all passed\n", failures);
    return failures != 0;
}

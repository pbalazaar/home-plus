/* Home+ native: state/lifecycle regression tests (results.c, apps.c, cc.c, cc_list.c, sheet.c, settings.c).
 * Exercises texture lifecycle, bounds guards, apps_sig hashing past 4 KB, sheet_close zeroing,
 * input_key() cleanup, cc_gallery_build() zero-throwaway measurement, and cc_list_pointer(). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "home.h"

State S;

/* ---- lightweight stand-ins for renderer/text/network/other features ---- */
static char posted[1024];
static int live_tex, tex_created, tex_freed, actions_run, posts_sent, offset_resets;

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

void net_get_json(const char *path, int tag, int index, int generation) { (void)path; (void)tag; (void)index; (void)generation; }
void net_post(const char *path, const char *body, int tag) { (void)path; (void)tag; snprintf(posted, sizeof posted, "%s", body); posts_sent++; }
void net_get_image(const char *path, int tag, int index, int generation, int sample, int fit_w, int fit_h, int prio)
{ (void)path; (void)tag; (void)index; (void)generation; (void)sample; (void)fit_w; (void)fit_h; (void)prio; }
int net_drop(int tag, int index, int generation) { (void)tag; (void)index; (void)generation; return 0; }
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
void on_media_signin(Result *r) { (void)r; }
void on_trakt_signin(Result *r) { (void)r; }
void on_youtube_signin(Result *r) { (void)r; }
void on_origin(Result *r) { (void)r; }
void on_keys(Result *r) { (void)r; }
void on_keys_status(Result *r) { (void)r; }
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
int source_installed(int src) { (void)src; return 0; }
int stremio_installed(void) { return 0; }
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
    }
    for (int i = 0; i < S.cc.n; i++) {
        tex_free(&S.cc.it[i].title);
        tex_free(&S.cc.it[i].value);
    }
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
    memset(&S, 0, sizeof S);
    S.home_trial_available = 1;
    S.cc.picked = S.cc.ran = -1;
    fake_ticks = 5000;
    access_speak_reset();
    live_tex = tex_created = tex_freed = actions_run = posts_sent = offset_resets = 0;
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

    check(parse_apps(json1) == 1 && S.napps == MAX_APPS, "parse_apps loads 128 long-ID apps");
    int g1 = S.generation;
    check(parse_apps(json1) == 1 && S.generation == g1, "identical 128-app list skips rebuild");
    check(parse_apps(json2) == 1 && S.generation == g1 + 1, "change in 128th app (>4 KB) triggers rebuild");
    free(json1);
    free(json2);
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
    parse_control(ctrl);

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

int main(void)
{
    test_art_leak_and_bounds();
    test_apps_sig_past_4k();
    test_sheet_zero_and_empty_split();
    test_access_preferences();
    test_access_actions();
    test_cc_adjacent_controls();
    test_cc_input_key_gallery_and_pointer();
    test_rail_switch_to_empty();
    printf(failures ? "state: %d failed\n" : "state: all passed\n", failures);
    return failures != 0;
}

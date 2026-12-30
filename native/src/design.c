/* Home+ guided setup, remote help and preset preview. Use the sheet's actions
 * for both pointers and keys. The illustrated pages share their hit rectangles. */
#include <stdio.h>
#include <string.h>
#include "home.h"
#include "stb_image.h"

static int chooser(void) { return !strcmp(S.home_mode, "chooser"); }
static int home_on(void) { return S.home_mode[0] && strcmp(S.home_mode, "off"); }
static int welcome(void) { return S.sheet.page == PAGE_WELCOME; }
static int home_choice(void) { return S.sheet.page == PAGE_HOME_CHOICE || (welcome() && S.welcome == WELCOME_HOME); }

void design_page(int page, int index)
{
    int parent = PAGE_HOME, row = 0;
    switch (page) {
    case PAGE_HOME_CHOICE:
        if (chooser()) { settings_page(PAGE_HOME, 0); return; }
        sheet_open(T("Home Button"));
        sheet_add("Home+", home_on() ? ACT_UP : ACT_HOME_YES, 0, 0);
        sheet_add(T("LG Home"), home_on() ? ACT_HOME_NO : ACT_UP, 0, 0);
        index = !home_on();
        break;
    case PAGE_TRIAL:
        sheet_open(T("Keep this Home button setting?"));
        sheet_add(T("Keep Home+"), ACT_TRIAL, 0, 0);
        sheet_add(T("Restore LG Home"), ACT_TRIAL, 1, 0);
        sheet_add(T("Give Me More Time"), ACT_TRIAL, 2, 0);
        S.sheet.locked = 1;
        break;
    case PAGE_ADVANCED:
        row = chooser() ? 4 : 5;
        sheet_open(T("Advanced Settings"));
        S.sheet.wide = 1;
        if (chooser()) sheet_body(T("Home Chooser manages this button."));
        if (!S.settings_key_available)
            sheet_body(S.no_overlay
                ? T("This TV can\xE2\x80\x99t show the Control Center over other apps, so its Settings and Input buttons stay LG\xE2\x80\x99s.")
                : T("Install LG Input Hook from Homebrew Channel to change the Settings and Input buttons."));
        if (!chooser()) {
            if (!S.default_home_available && S.default_home_reason[0]) sheet_body(S.default_home_reason);
            settings_row(T("Default Home App"), S.default_home_enabled ? "Home+" : T("LG Home"), ACT_DEFAULT_HOME, 0, 0, 0);
            if (home_on() && S.noflash_available && !S.no_lg_home_app && !S.default_home_enabled)
                settings_row(T("No Flash"), S.noflash_active ? T("On") : T("Off"), ACT_HOME_MODE, 0, 0, 0);
        }
        if (!chooser()) sheet_add(T("Restore LG Defaults"), ACT_REMOTE_RESET, 0, 1);
        if (!S.sheet.n && S.settings_key_available) sheet_body(T("Settings and Input are available in Remote & Startup."));
        sheet_add(T("Done"), ACT_UP, 0, 0);
        break;
    case PAGE_GUIDE:
        row = chooser() ? 3 : 4;
        sheet_open(T("Learn Your Remote"));
        sheet_add(T("Home"), ACT_GUIDE, 0, 0);
        sheet_add(T("Settings"), ACT_GUIDE, 1, 0);
        sheet_add(T("Input"), ACT_GUIDE, 2, 0);
        sheet_add(T("Hold OK"), ACT_GUIDE, 3, 0);
        break;
    case PAGE_PRESETS:
        parent = PAGE_ACCESS;
        sheet_open(T("Choose a preset"));
        for (int i = 0; i < 5; i++) sheet_add(preset_name(i), ACT_PRESET, i, 0);
        index = S.preset;
        break;
    default: access_page(page, index); return;
    }
    S.sheet.page = page;
    S.sheet.parent = parent;
    S.sheet.parent_index = row;
    if (index >= 0 && index < S.sheet.n) S.sheet.index = index;
}

int design_open(const char *what)
{
    static const struct { const char *name; int page; } links[] = {
        { "homeButton", PAGE_HOME_CHOICE }, { "remoteGuide", PAGE_GUIDE }, { "remoteAdvanced", PAGE_ADVANCED },
        { "presets", PAGE_PRESETS }, { "textDisplay", PAGE_TEXT }, { "focusSettings", PAGE_FOCUS },
        { "motionSettings", PAGE_MOTION }, { "remoteControls", PAGE_MOTOR }, { "audioHints", PAGE_AUDIO }
    };
    for (unsigned i = 0; i < sizeof links / sizeof links[0]; i++) {
        if (strcmp(what, links[i].name)) continue;
        design_page(links[i].page, 0);
        return 1;
    }
    return 0;
}

void design_try(int index)
{
    /* LG actions must be tried with the physical key. A demo never rebinds it. */
    if ((index == 0 && (!home_on() || chooser())) || (index == 1 && !S.settings_key) || (index == 2 && !S.input_key)) {
        toast(T("Press the highlighted button on your remote to try it."), 4500);
        return;
    }
    sheet_close();
    if (S.cc.open) cc_close();
    if (index == 1) settings_key();
    else if (index == 2) input_key();
    else {
        S.zone = ZONE_GRID;
        if (index == 3) open_app_sheet();
    }
}

int design_tick(void)
{
    access_speak();
    if (S.trial_end && (Sint32)(SDL_GetTicks() - S.trial_end) >= 0) {
        S.trial_end = 0;
        if (!S.home_pending) net_get_json("/api/home", TAG_HOME_SET, 0, 0);
    }
    return 0;
}

int design_key(SDL_Keycode k)
{
    int i = S.sheet.index;
    if (S.sheet.page == PAGE_TRIAL && is_back(k)) {
        run_action(ACT_TRIAL, 1, "");
        return 1;
    }
    if (S.sheet.page == PAGE_ADVANCED && i >= 0 && i < S.sheet.n &&
        S.sheet.it[i].act != ACT_UP && S.sheet.it[i].act != ACT_REMOTE_RESET &&
        (k == SDLK_LEFT || k == SDLK_RIGHT)) {
        snd_play(focus_tick(), focus_x());
        run_action(S.sheet.it[i].act, 0, "");
        return 1;
    }
    if (S.sheet.page >= PAGE_TEXT && S.sheet.page <= PAGE_AUDIO && i >= 0 && i < S.sheet.n &&
        S.sheet.it[i].act == ACT_ACCESS_STEP && (k == SDLK_LEFT || k == SDLK_RIGHT)) {
        snd_play(focus_tick(), focus_x());
        access_change(ACT_ACCESS_STEP, S.sheet.it[i].arg, k == SDLK_RIGHT ? 1 : -1);
        return 1;
    }
    if (S.welcome_access && (S.sheet.page == PAGE_ACCESS || S.sheet.page == PAGE_MAIN) && (is_back(k) || k == SDLK_LEFT)) {
        welcome_page(2);
        return 1;
    }
    if (S.sheet.page == PAGE_LANGUAGES && S.sheet.parent == PAGE_WELCOME && is_back(k)) {
        welcome_page(3);
        return 1;
    }
    if (!welcome()) return 0;
    if (is_back(k)) {
        if (S.home_pending) return 1;
        if (S.welcome == WELCOME_HELLO) S.sheet.index = 1;
        else {
            S.welcome = S.welcome == WELCOME_TILES ? WELCOME_HOME : WELCOME_HELLO;
            welcome_page(0);
        }
        return 1;
    }
    if (S.welcome == WELCOME_HELLO && i >= 2) {
        if (k == SDLK_UP) S.sheet.index = 1;
        else if (k == SDLK_LEFT) S.sheet.index = 2;
        else if (k == SDLK_RIGHT && S.sheet.n == 4) S.sheet.index = 3;
        else return k == SDLK_DOWN;
        return 1;
    }
    if (S.welcome != WELCOME_TILES) return 0;
    if (k == SDLK_UP) S.sheet.index = S.preview_look;
    else if (k == SDLK_DOWN) { if (i < 4) S.sheet.index = 4; }
    else if (k == SDLK_LEFT || k == SDLK_RIGHT) {
        if (i < 4) {
            int next = S.preview_look + (k == SDLK_RIGHT ? 1 : -1);
            if (next >= 0 && next < 4) S.sheet.index = S.preview_look = next;
        } else S.sheet.index = k == SDLK_RIGHT ? 5 : 4;
    } else return 0;
    return 1;
}

typedef struct { int x, y, w, h; } Box;
static Box rect(int i)
{
    if (home_choice()) return (Box){184, 505 + 148 * i, 865, 128};
    if (S.sheet.page == PAGE_GUIDE) return (Box){820, 442 + 100 * i, 840, 86};
    if (S.sheet.page == PAGE_PRESETS) return (Box){232, 366 + 95 * i, 610, 86};
    if (S.sheet.page == PAGE_TRIAL) return (Box){540, 576 + 98 * i, 840, 82};
    if (welcome() && S.welcome == WELCOME_HELLO) {
        if (S.large_text) {
            if (i < 2) return (Box){594, 560 + 120 * i, 732, 100};
            if (S.sheet.n == 3) return (Box){710, 830, 500, 88};
            return i == 2 ? (Box){500, 830, 492, 88} : (Box){1016, 830, 404, 88};
        }
        if (i < 2) return (Box){688, 570 + 107 * i, 544, 90};
        if (S.sheet.n == 3) return (Box){772, 830, 376, 72};
        return i == 2 ? (Box){666, 830, 360, 72} : (Box){1042, 830, 212, 72};
    }
    if (welcome() && S.welcome == WELCOME_TILES)
        return i < 4 ? (Box){235 + 370 * i, 320, 340, 205} :
            S.large_text ? (i == 4 ? (Box){234, 570, 752, 102} : (Box){1010, 570, 676, 102}) :
            i == 4 ? (Box){430, 580, 552, 82} : (Box){1006, 580, 484, 82};
    return (Box){0};
}

int design_hit(int mx, int my, int apply)
{
    if (!rect(0).w) return -1;
    for (int i = 0; i < S.sheet.n; i++) {
        Box b = rect(i);
        if (mx < b.x || mx >= b.x + b.w || my < b.y || my >= b.y + b.h) continue;
        if (apply) {
            S.sheet.index = i;
            if (welcome() && S.welcome == WELCOME_TILES && i < 4) S.preview_look = i;
        }
        return 1;
    }
    return 0;
}

/* Per-page text and illustrations. A timer tick only replaces its two changed labels. */
typedef struct { Tex *t; int w, h, px, limit; char value[512]; } Label;
static Label labels[48];
static int cursor;
static Tex *art, *badge;
static Tex *png(const char *dir, const char *name)
{
    char path[1024], *base = SDL_GetBasePath();
    snprintf(path, sizeof path, "%s%s/%s.png", base ? base : "./", dir, name);
    SDL_free(base);
    int w, h;
    unsigned char *pixels = stbi_load(path, &w, &h, NULL, 4);
    if (!pixels) return NULL;
    Tex *t = r_tex(pixels, w, h);
    stbi_image_free(pixels);
    return t;
}

void design_clear(void)
{
    for (unsigned i = 0; i < sizeof labels / sizeof labels[0]; i++) tex_free(&labels[i].t);
    tex_free(&art);
    tex_free(&badge);
}

static int label_draw(Font *font, int px, int minimum, const char *s, int x, int y, int max, int align, int color, Uint8 alpha)
{
    if (cursor >= (int)(sizeof labels / sizeof labels[0])) return 0;
    Label *l = &labels[cursor++];
    if (!l->t || px != l->px || max != l->limit || strcmp(l->value, s)) {
        tex_free(&l->t);
        snprintf(l->value, sizeof l->value, "%s", s);
        l->px = px;
        l->limit = max;
        l->t = text_fit(font, px, minimum, s, max, &l->w, &l->h);
    }
    r_image(l->t, x - align * l->w / 2, y - l->h / 2, l->w, l->h, color, color, color, alpha, 0);
    return l->w;
}

static int label_alpha(const char *s, int x, int y, int max, int px, int align, int color, Uint8 alpha)
{
    /* Rows already follow ROW_PX. Enlarge captions and actions along with them.
     * Headings have space for a smaller increment between adjacent baselines. */
    if (S.large_text && px != ROW_PX)
        px += (px >= 45 ? 3 : px >= 36 ? 4 : 5) * S.large_text;
    Font *font = px >= 45 ? S.f_bold : px >= 31 ? S.f_semi : S.f_medium;
    int minimum = px >= 60 ? 42 : px >= 45 ? 34 : px < 24 ? px : 24;
    return label_draw(font, px, minimum, s, x, y, max, align, color, alpha);
}

static int label(const char *s, int x, int y, int max, int px, int align, int color)
{
    return label_alpha(s, x, y, max, px, align, color, 255);
}

static int hint_label(const char *s, int x, int y, int max, int px, int align, int color)
{
    return label_alpha(s, x, y, max, px, align, color, (Uint8)(255 * HINT_OPACITY));
}

/* A full sentence wrapped across up to `lines` baselines, shrinking if needed so translations never split. */
static void label_wrap(const char *s, int x, int y, int max, int px, int gap, int lines, int align, int color)
{
    if (!s || !*s || lines < 1) return;
    if (lines > 4) lines = 4;
    if (S.large_text && px != ROW_PX)
        px += (px >= 45 ? 3 : px >= 36 ? 4 : 5) * S.large_text;
    Font *font = px >= 45 ? S.f_bold : px >= 31 ? S.f_semi : S.f_medium;
    int minimum = px >= 60 ? 42 : px >= 45 ? 34 : px < 24 ? px : 24;
    char parts[4][512];
    int use_px = px;
    for (;;) {
        const char *q = s;
        for (int i = 0; i < lines && *q; i++)
            q = text_wrap(font, use_px, max, q, parts[i], sizeof parts[i], 0);
        if (!*q || use_px <= minimum) break;
        use_px = use_px - 2 < minimum ? minimum : use_px - 2;
    }
    const char *p = s;
    int used = 0, cut = 0;
    for (int i = 0; i < lines && *p; i++) {
        p = text_wrap(font, use_px, max, p, parts[i], sizeof parts[i], i == lines - 1);
        if (text_width(font, use_px, parts[i]) - 4 > max) cut = 1;
        used++;
    }
    if (*p) cut = 1;
    int changed = cursor < (int)(sizeof labels / sizeof labels[0]) &&
        (!labels[cursor].t || use_px != labels[cursor].px || max != labels[cursor].limit || strcmp(labels[cursor].value, parts[0]));
    text_note_hold(1);
    for (int i = 0; i < lines; i++) {
        if (i < used) label_draw(font, use_px, minimum, parts[i], x, y + i * gap, max, align, color, 255);
        else if (cursor < (int)(sizeof labels / sizeof labels[0])) cursor++;
    }
    text_note_hold(0);
    if (changed) text_note_wrap(font, minimum, max, lines, cut, s);
}

static void icon_alpha(Tex *t, int x, int y, int size, int c, Uint8 alpha)
{
    r_image(t, x - size / 2, y - size / 2, size, size, c, c, c, alpha, 0);
}

static void icon(Tex *t, int x, int y, int size, int c)
{
    icon_alpha(t, x, y, size, c, 255);
}

static void guide_panel(Box b)
{
    int r = 66;
    if (S.high_contrast || S.reduce_transparency) r_shape(b.x,b.y,b.w,b.h,r, 8,11,16,255,0,1,1);
    else {
        Glass g = { b.x,b.y,b.w,b.h,r,1,1,-0.6f,-0.8f,0,1,SHEET_TINT };
        glass(&g);
    }
    r_shape(b.x,b.y,b.w,b.h,r,255,255,255,S.high_contrast ? 255 : 48,2,1,1);
}

static int button(Box b, int active, int rad)
{
    if (active) {
        r_shadow(b.x,b.y,b.w,b.h,rad,26,10,0.48f);
        if (S.strong_focus)
            r_shape(b.x-8,b.y-8,b.w+16,b.h+16,rad+8,255,255,255,255,4,1,1);
        r_shape(b.x,b.y,b.w,b.h,rad,246,246,248,255,0,1,1);
        return 24;
    }
    r_shape(b.x,b.y,b.w,b.h,rad,34,40,52,S.high_contrast ? 255 : 135,0,1,1);
    r_shape(b.x,b.y,b.w,b.h,rad,255,255,255,35,1,1,1);
    return 250;
}

static void step(int n)
{
    for (int i = 0, x = 915; i < 3; i++) {
        int w = i == n ? 38 : 12;
        r_shape(x,1000,w,12,6,255,255,255,i == n ? 255 : 95,0,1,1);
        x += w + 13;
    }
    if (n && !S.hide_hints) {
        icon_alpha(cc_glyph(ICON_BACK, 0), 96, 1008, 28 + 4*S.large_text, 245, (Uint8)(255 * HINT_OPACITY));
        hint_label(T("Back"), 122, 1008, 360, 28, 0, 245);
    }
}

static void keycap_alpha(const char *key, int x, int y, int w, int h, Uint8 alpha)
{
    r_shape(x, y - h/2, w, h, 10, 255,255,255,(Uint8)(200 * alpha / 255),2,1,1);
    label_alpha(key, x + w/2, y, w-8, h-12-5*S.large_text, 1, 255, alpha);
}

static void keycap(const char *key, int x, int y, int w, int h)
{
    keycap_alpha(key, x, y, w, h, 255);
}

int design_hint(float x, float y, Uint8 alpha)
{
    if (S.sheet.side || !COMPACT_ROWS) return 0;
    cursor = 0;
    int h = 32 + 6*S.large_text;
    Uint8 ha = (Uint8)(alpha * HINT_OPACITY);
    keycap_alpha(T("OK"), x, y, h+20, h, alpha);
    int dx = label_alpha(S.sheet.page == PAGE_HOME ? T("Choose") : T("Open"), x+h+34, y, 335, 24, 0, 244, ha);
    x += dx+h+90;
    icon_alpha(cc_glyph(ICON_BACK, 0), x, y, h, 244, ha);
    label_alpha(T("Back"), x+26, y, 475, 24, 0, 244, ha);
    return 1;
}

static void hello(void)
{
    if (!art) art = png("assets", "welcome");
    r_image(art,878,145,164,164,255,255,255,255,36);
    label(T("Welcome to Home+"),960,392,1520,86,1,255);
    label(T("Set up your home screen in two quick steps."),960,484,1530,35,1,226);
    for (int i = 0; i < S.sheet.n; i++) {
        Box b = rect(i);
        int c = button(b, i == S.sheet.index, b.h/2), y = b.y+b.h/2;
        if (i >= 2) icon(cc_glyph(i == 2 ? ICON_ACCESS : ICON_GLOBE, 0), b.x+44, y, 30+4*S.large_text, c);
        label(S.sheet.it[i].spoken,b.x+b.w/2+(i >= 2 ? 20 : 0),y,b.w-(i >= 2 ? 104 : 42),i >= 2 ? 26 : 33,1,c);
    }
    step(0);
}

/* Original stylised TV remote artwork (tools/make-remote-art.py).
 * Input is above the scroll wheel, Settings below it, with generic lower keys. */
static const char *home_about(int i)
{
    return chooser() ? (i ? T("Keep your current Home Chooser selection.") : T("Home Chooser will ask you to confirm."))
            : i ? T("Use your TV’s original home screen.") : T("Return here when you close an app, too.");
}

static void home(void)
{
    if (!art) art = png("assets", "mr23-home");
    r_image(art,930,0,800,H,255,255,255,255,0);
    label_wrap(T("What should the Home button open?"),184,254,860,74,83,2,0,255);
    label(T("Choose where you go when you press Home."),184,427,930,34,0,232);
    for (int i = 0; i < 2; i++) {
        Box b = rect(i);
        int c = button(b, i == S.sheet.index, 36);
        if (i) icon(cc_glyph(ICON_TV,0),b.x+72,b.y+64,38,c);
        else {
            if (!badge) badge = png("assets", "welcome");
            r_image(badge,b.x+36,b.y+28,72,72,255,255,255,255,15);
        }
        label(S.sheet.it[i].spoken,b.x+134,b.y+39,625,36,0,c);
        label(home_about(i),b.x+134,b.y+91,650,26,0,c == 24 ? 74 : 225);
        label("›",b.x+b.w-48,b.y+64,30,42,1,c);
    }
    label(chooser() ? T("You can change this later in Home Chooser.") :
          T("You can change this later in Settings → Remote & Startup."),184,840,856,25,0,222);
    if (welcome()) step(1);
}

static void looks(void)
{
    label(T("Choose your look"),960,164,1640,76,1,255);
    label(T("Use the arrows to preview your app tiles."),960,248,1580,35,1,228);
    for (int i = 0; i < 4; i++) {
        Box b = rect(i);
        if (i == S.sheet.index) b.x-=10, b.w+=20, b.y-=6, b.h+=12;
        int c = button(b,i == S.sheet.index,40);
        r_shape(b.x+18,b.y+18,b.w-36,104,20,3,4,8,225,0,1,1);
        for (int j = 0; j < 3; j++) preview_tile(j,i,b.x+b.w/2-141+j*98,b.y+42,86,52,255);
        char name[128];
        text_fmt(name,sizeof name,"%s%s",i == S.preview_look ? "✓  " : "",T(LOOK_NAME[i]));
        label(name,b.x+b.w/2,b.y+158,b.w-30,32,1,c);
    }
    int c = button(rect(4),S.sheet.index == 4,41);
    int mid = rect(4).x + rect(4).w/2, width = label(T("Start Using Home+"),mid-27,621,rect(4).w-110,32,1,c);
    label("→", mid + 12 + width/2,621,46,34,1,c);
    c = button(rect(5),S.sheet.index == 5,41);
    mid = rect(5).x + rect(5).w/2, width = label(T("Add Family Profiles"),mid+22,621,rect(5).w-110,32,1,c);
    icon(cc_glyph(ICON_PERSON,0),mid - 8 - width/2,621,34,c);
    r_shape(48,758,1824,228,53,0,0,0,175,0,1,1);
    r_shape(48,758,1824,228,53,255,255,255,48,2,1,1);
    for (int j = 0; j < 6; j++) preview_tile(j,S.preview_look,90+298*j,796,248,150,255);
    step(2);
}

static void trial(void)
{
    guide_panel((Box){466,164,988,752});
    int left = (Sint32)(S.trial_end - SDL_GetTicks());
    int sec = left > 0 ? (left + 999) / 1000 : 0;
    char count[12], line[320];
    snprintf(count,sizeof count,"%d",sec);
    text_fmt(line,sizeof line,T("Home now opens Home+. If you don’t choose, we’ll restore LG Home in %d seconds."),sec);
    r_shape(903,225,114,114,57,255,255,255,55,6,1,1);
    for (int i = 0; i < 2 * sec && i < 120; i++) {
        float a = i * (float)M_PI / 60;
        r_shape(957 + 54*sinf(a),279 - 54*cosf(a),6,6,3,255,255,255,255,0,1,1);
    }
    label(count,960,282,92,46,1,255);
    label(T("Keep this Home button setting?"),960,395,900,51,1,255);
    label_wrap(line,960,465,908,32,53,2,1,230);
    for (int i = 0; i < 3; i++) {
        Box b = rect(i);
        int c = button(b,i == S.sheet.index,40);
        int width = label(S.sheet.it[i].spoken,i == 2 ? 983 : 960,b.y+41,b.w-110,34,1,c);
        if (i == 2) icon(cc_glyph(ICON_TIMER,0),942-width/2,b.y+41,34,c);
    }
}

typedef struct { const char *title, *value, *first, *second; } KeyHelp;
static KeyHelp key_help(int k)
{
    const char *title[] = { T("Home button"), T("Settings button"), T("Input button"), T("Hold OK") };
    const char *value[] = { chooser() ? "Home Chooser" : home_on() ? "Home+" : T("LG Home"),
        S.settings_key ? T("Control Center") : T("LG Quick Settings"),
        S.input_key ? T("Home+ Inputs") : T("LG Input Picker"), T("App options") };
    const char *first[] = { chooser() ? T("Home Chooser decides which app opens.") : T("Press once to return to your home screen."),
        S.settings_key ? T("Press once to open Control Center without leaving what you’re watching.") : T("Press once for LG Quick Settings."),
        S.input_key ? T("Press once to see your Home+ inputs.") : T("Press once for the LG Input Picker."),
        T("Hold the wheel on an app to see its options.") };
    const char *second[] = { T("For Control Center, move up to the clock and press OK."),
        S.settings_key ? "" : T("For Control Center, move up to the clock and press OK."),
        T("Select a connected device and press OK."), T("Move it, hide it or manage its settings.") };
    return (KeyHelp){title[k],value[k],first[k],second[k]};
}

static void guide(void)
{
    int k = S.sheet.index;
    if (!art) art = png("assets", "mr23-guide");
    r_image(art,110,110,800,860,255,255,255,255,0);
    /* Centres in the rendered artwork (tools/make-remote-art.py), after its nine-degree tilt. */
    static const int key[][2] = { {392,546}, {628,794}, {584,515}, {510,670} };
    int x = key[k][0], y = key[k][1], radius = k == 3 ? 58 : 42;
    for (int i = 0; i < 6; i++) {
        int r = radius + i*7;
        r_shape(x-r,y-r,r*2,r*2,r,56,203,255,24,0,1,1);
    }
    r_shape(x-radius,y-radius,2*radius,2*radius,radius,187,247,255,255,3,1,1);
    Tex *icons[] = { cc_glyph(ICON_HOME,0), cc_glyph(ICON_SETTINGS,0), cc_glyph(ICON_INPUT,0) };
    if (k < 3) {
        r_shape(x-33,y-33,66,66,33,255,255,255,255,0,1,1);
        icon(icons[k],x,y,35,23);
    }
    int ry = 442 + 100 * k + 43, elbow = 768;
    if (elbow > x + radius) r_shape(x + radius, y - 1, elbow - x - radius, 3, 1, 170, 225, 255, 184, 0, 1, 1);
    int y0 = y < ry ? y : ry, y1 = y < ry ? ry : y;
    if (y1 > y0) r_shape(elbow - 1, y0, 3, y1 - y0 + 2, 1, 170, 225, 255, 184, 0, 1, 1);
    r_shape(elbow, ry - 1, 814 - elbow, 3, 1, 170, 225, 255, 184, 0, 1, 1);
    r_shape(810, ry - 4, 8, 8, 4, 187, 247, 255, 230, 0, 1, 1);
    icon(cc_glyph(ICON_REMOTE,0),836,186,30,230);
    label(T("Remote & Startup  ›  Learn Your Remote"),866,186,790,26,0,228);
    KeyHelp selected = key_help(k);
    label(selected.title,820,268,860,60,0,255);
    if (selected.second && selected.second[0]) {
        label(selected.first,820,340,880,32,0,234);
        label(selected.second,820,392,880,32,0,234);
    } else {
        label_wrap(selected.first,820,340,880,32,52,2,0,234);
    }
    for (int i = 0; i < 4; i++) {
        Box b = rect(i);
        int c = button(b,k == i,26), cy = b.y + b.h/2;
        if (i == 3) label(T("OK"),874,cy,60,25,1,c);
        else icon(icons[i],874,cy,34,c);
        label(S.sheet.it[i].spoken,920,cy,292,ROW_PX,0,c);
        label(key_help(i).value,1628,cy,402,30,2,c);
    }
    if (!S.hide_hints) {
        int h = 35 + 6*S.large_text;
        keycap("↑ ↓",820,900,78,h);
        hint_label(T("Explore buttons"),914,900,282,24,0,245);
        keycap(T("OK"),1208,900,72,h);
        hint_label(T("Try it"),1294,900,155,24,0,245);
        icon(cc_glyph(ICON_BACK,0),1470,900,h-6,244);
        hint_label(T("Back"),1499,900,205,24,0,244);
    }
}

typedef struct { const char *what[4], *values[4]; } Preview;

static Preview preview(int k)
{
    int read = k == 1, nav = k == 3, custom = k == 4;
    int strong = read || nav || (custom && S.strong_focus);
    Preview p = { { T("Text size"), T("Focus highlight"), T("High contrast"), T("Show app names") }, { custom && S.large_text == 2 ? T("Extra Large") : read || (custom && S.large_text) ? T("Large") : T("Standard"),
        strong ? T("Strong") : T("Standard"), read || (custom && S.high_contrast) ? T("On") : T("Off"),
        read || nav || (custom && S.show_names) ? T("Always") : T("On focus") } };
    if (k == 2) {
        p.what[0] = T("Reduce Motion"); p.values[0] = T("On");
        p.what[1] = T("Reduce Transparency"); p.values[1] = T("On");
        p.what[2] = T("Rotate Top Shelf"); p.values[2] = T("Off");
    } else if (nav) {
        p.what[0] = T("Slow button repeat"); p.values[0] = T("On");
        p.what[2] = T("Hold OK"); p.values[2] = T("Long");
    }
    return p;
}

/* Speak the same directions and values shown for the highlighted choice.
 * Only read a countdown on entry, never interrupt it on each timer tick. */
void design_speech(char *line, size_t cap, int entering)
{
    int i = S.sheet.index;
    if (home_choice()) append(line,cap,home_about(i));
    else if (welcome() && S.welcome == WELCOME_HELLO && entering)
        append(line,cap,T("Set up your home screen in two quick steps."));
    else if (welcome() && S.welcome == WELCOME_TILES && entering)
        append(line,cap,T("Use the arrows to preview your app tiles."));
    else if (S.sheet.page == PAGE_TRIAL && entering) {
        char msg[320];
        int left = (Sint32)(S.trial_end - SDL_GetTicks());
        text_fmt(msg, sizeof msg, T("Home now opens Home+. If you don’t choose, we’ll restore LG Home in %d seconds."), left > 0 ? (left + 999)/1000 : 0);
        append(line, cap, msg);
    } else if (S.sheet.page == PAGE_GUIDE && i < 4) {
        KeyHelp help = key_help(i);
        append(line, cap, help.first);
        if (help.second && help.second[0]) {
            append(line, cap, " ");
            append(line, cap, help.second);
        }
    } else if (S.sheet.page == PAGE_PRESETS && i < 5) {
        Preview p = preview(i);
        append(line,cap,T("Preview"));
        for (int j = 0; j < 4; j++) {
            append(line,cap,". ");
            append(line,cap,p.what[j]);
            append(line,cap,", ");
            append(line,cap,p.values[j]);
        }
    }
}

static void presets(void)
{
    int k = S.sheet.index, read = k == 1, nav = k == 3, custom = k == 4;
    icon(cc_glyph(ICON_ACCESS,0),246,187,30,234);
    label(T("Accessibility  ›  Presets"),277,187,555,27,0,235);
    label(T("Choose a preset"),232,258,622,53,0,255);
    label(T("You can fine-tune it later."),232,315,620,28,0,233);
    Tex *icons[] = { cc_glyph(ICON_TILES,0), cc_glyph(ICON_TEXT,0), cc_glyph(ICON_STILL,0),
                     cc_glyph(ICON_REMOTE,0), cc_glyph(ICON_SLIDERS,0) };
    for (int i = 0; i < 5; i++) {
        Box b = rect(i);
        int c = button(b,k == i,28);
        icon(icons[i],281,b.y+43,34,c);
        label(preset_name(i),320,b.y+43,444,ROW_PX,0,c);
        if (i == S.preset || i == 4) label(i == S.preset ? "✓" : "›",798,b.y+43,46,33,1,c);
    }
    r_shape(908,234,780,604,44,8,11,17,216,0,1,1);
    r_shape(908,234,780,604,44,255,255,255,36,2,1,1);
    label(preset_name(k),952,292,482,34,0,255);
    label(T("Preview"),1644,292,185,24,2,225);
    r_shape(952,340,692,210,30,7,8,13,255,0,1,1);
    int strong = read || nav || (custom && S.strong_focus);
    for (int i = 0; i < 3; i++) {
        int x = 1016+197*i;
        App *a = item_app(i);
        if (!a) continue;
        preview_tile(i,S.icon_look,x,377,167,101,255);
        if (i == 1) r_shape(x-9,368,185,119,25,255,255,255,255,strong ? 6 : 2,1,1);
        if (i == 1 || read || nav || (custom && S.show_names)) label(a->title,x+83,511,188,24,1,242);
    }
    Preview p = preview(k);
    for (int i = 0; i < 4; i++) {
        label(p.what[i],952,615+56*i,448,30,0,225);
        label(p.values[i],1644,615+56*i,232,30,2,255);
    }
    if (!S.hide_hints) {
        keycap(T("OK"),232,902,72,35+6*S.large_text);
        hint_label(custom ? T("Open") : T("Apply preset"),320,902,300,25,0,240);
        icon(cc_glyph(ICON_BACK,0),650,902,28+5*S.large_text,240);
        hint_label(T("Cancel"),684,902,260,25,0,240);
    }
}

int design_draw(void)
{
    if (!rect(0).w) return 0;
    cursor = 0;
    S.sheet.pw = 0; /* a full-screen page has no button morph */
    if (S.sheet.page == PAGE_GUIDE || S.sheet.page == PAGE_PRESETS) {
        r_fill(0,0,0,96);
        guide_panel((Box){160,110,1600,860});
        if (S.sheet.page == PAGE_GUIDE) guide();
        else presets();
        return 1;
    }
    if (S.high_contrast || S.reduce_transparency) r_fill(7,10,16,255);
    else {
        r_backdrop_image(1,255,96);
        r_fill(3,7,16,98);
    }
    if (home_choice()) home();
    else if (S.sheet.page == PAGE_TRIAL) trial();
    else if (S.welcome == WELCOME_HELLO) hello();
    else looks();
    return 1;
}

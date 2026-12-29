/* Home+ native: drawing what's shared: text, glass panels, tiles' faces, skeletons; the home screen itself. */
#include <math.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#include "home.h"

/* ------------------------------------------------------------------ animation */

/* OLED protection: after a while without input the screen dims (all but the
 * focused tile, like tvOS), then fades to black and stops drawing. */

void update_clock(void)
{
    static time_t last_epoch_min = -1;
    time_t now = time(NULL), epoch_min = now / 60;
    if (epoch_min == last_epoch_min && S.clock_min >= 0 && S.clock_tex) return;
    last_epoch_min = epoch_min;
    struct tm lt;
    if (!localtime_r(&now, &lt)) return;
    int m = lt.tm_hour * 60 + lt.tm_min;
    if (m == S.clock_min && S.clock_tex) return;
    char buf[48];
    int h12 = lt.tm_hour % 12 ? lt.tm_hour % 12 : 12;
    if (S.clock24) snprintf(buf, sizeof buf, "%02d:%02d", lt.tm_hour, lt.tm_min);
    else text_fmt(buf, sizeof buf, "%d:%02d %s", h12, lt.tm_min, lt.tm_hour < 12 ? T("AM") : T("PM"));
    tex_free(&S.clock_tex);
    S.clock_tex = text_render(S.f_semi, S.large_text ? 29 + 5 * S.large_text : HEADING_PX, buf, 0, &S.clock_w, &S.clock_h);
    S.clock_min = m;
}

/* The home screen's hints, made at start-up and again in another language. The Top Shelf's heading and hint are
 * its first ones only until titles come with their own (rail_fill): after that, they come again with its titles. */
void home_texts(void)
{
    if (!S.rail_says[0]) {
        char words[200];
        text_fmt(words, sizeof words, "%s \xC2\xB7 Stremio", T("Continue Watching"));
        tex_free(&S.heading_tex);
        S.heading_tex = text_render(S.f_semi, HEADING_PX, words, RAIL_TEXT_MAX_W, &S.hw, &S.hh);
        text_fmt(words, sizeof words, T("OK opens %s"), "Stremio");
        tex_free(&S.rail_hint);
        S.rail_hint = text_render(S.f_medium, HINT_PX, words, RAIL_TEXT_MAX_W, &S.rail_hint_w, &S.rail_hint_h);
    }
    static const char *const top_hints[TOP_COUNT] = { TN("OK opens Control Center  \xC2\xB7  Down returns to your apps"), TN("Accounts") };
    for (int i = 0; i < TOP_COUNT; i++) {
        tex_free(&S.top_hint[i]);
        S.top_hint[i] = text_render(S.f_medium, HINT_PX, T(top_hints[i]), RAIL_TEXT_MAX_W, &S.top_hw[i], &S.top_hh[i]);
    }
    tex_free(&S.sub_tex);
    S.sub_tex = text_render(S.f_medium, HINT_PX, T("OK opens  \xC2\xB7  Hold for options"), RAIL_TEXT_MAX_W, &S.sw, &S.sh);
    tex_free(&S.sub_first_tex);
    S.sub_first_tex = text_render(S.f_medium, HINT_PX, T("OK opens  \xC2\xB7  Hold for options  \xC2\xB7  Back for Recents"), RAIL_TEXT_MAX_W,
                                  &S.sfw, &S.sfh); /* Back on the first app opens Recents */
}

/* ------------------------------------------------------------------ drawing */

void draw_text(Tex *t, int w, int h, float x, float y, Uint8 a)
{
    r_image(t, x, y, (float)w, (float)h, 255, 255, 255, a, 0);
}

/* offset of the focused element while it sways after focus lands */
void sway(float *dx, float *dy)
{
    float amp = S.sway_t < 1.6f ? 1 - S.sway_t / 1.6f : 0;
    amp *= amp;
    *dx = 3.0f * amp * sinf(S.sway_t * 2 * (float)M_PI / 1.1f);
    *dy = 1.5f * amp * sinf(S.sway_t * 2 * (float)M_PI / 0.9f + 1);
}

/* Liquid Glass (render.h): clear unless what's on it must stay legible. In the
 * backdrop pass glass can't sample itself, so a faint flat panel stands in. */
/* Glass, or with Reduce Transparency a solid dark panel (and a light wash when focused). */
void glass(const Glass *g)
{
    if (S.high_contrast) {
        float a = g->alpha * fminf(1, g->lens);
        r_shape(g->x, g->y, g->w, g->h, g->radius, 6, 9, 13, (Uint8)(255 * a), 0, 1, 1);
        r_shape(g->x, g->y, g->w, g->h, g->radius, 255, 255, 255, (Uint8)(a * (g->focus > 0 ? 255 : 120)),
                g->focus > 0 ? 4 : 2, 1, 1);
        return;
    }
    if (!S.reduce_transparency) {
        r_glass(g);
        return;
    }
    float a = g->alpha * (g->lens < 1 ? g->lens : 1);
    r_shape(g->x, g->y, g->w, g->h, g->radius, 38, 38, 44, (Uint8)(245 * a), 0, 1, 1);
    if (g->focus > 0.01f) r_shape(g->x, g->y, g->w, g->h, g->radius, 255, 255, 255, (Uint8)(60 * g->focus * a), 0, 1, 1);
    r_shape(g->x, g->y, g->w, g->h, g->radius, 255, 255, 255, (Uint8)(50 * a), 1.5f, 1, 1); /* a hairline edge */
}

/* A shadow under glass at full strength: only what shows around it (Reduce Transparency's panel lets a little through) */
void glass_shadow(float x, float y, float w, float h, float radius, float blur, float dy, float alpha)
{
    if (S.reduce_transparency) r_shadow(x, y, w, h, radius, blur, dy, alpha);
    else r_shadow_under(x, y, w, h, radius, blur, dy, alpha);
}

void panel(int backdrop, float x, float y, float w, float h, float radius, float legible, float focus, float alpha)
{
    if (alpha <= 0.004f) return;
    if (backdrop) {
        r_shape(x, y, w, h, radius, 255, 255, 255, (Uint8)(14 * alpha), 0, 1, 1);
        return;
    }
    int lit = focus > 0.01f; /* focused glass catches the moving light */
    Glass g = { x, y, w, h, radius, legible, 1.0f, lit ? S.light_x : -0.6f, lit ? S.light_y : -0.8f, focus, alpha, 0, 0, 0, 0 };
    glass(&g);
}

/* text is made when first shown: a big title is ~0.4 MB of GPU memory */
static void ensure_label(App *a)
{
    if (a->label) return;
    char name[ID_LEN];
    short_title(a, name, sizeof name);
    a->label = text_render(S.show_names ? S.f_semi : S.f_medium, S.large_text ? 30 + 5 * S.large_text : 26, name, GRID_W + (S.show_names ? 0 : 60), &a->lw, &a->lh);
}

void ensure_big(App *a)
{
    if (a->big) return;
    char name[ID_LEN];
    short_title(a, name, sizeof name);
    a->big = text_render(S.f_bold, 84 + 6 * S.large_text, name, 1000, &a->bw, &a->bh);
}

/* a colour light enough to read on a dark tile: luminance 0.55 at least */
static void lift(const Uint8 *c, Uint8 *out)
{
    float l = (0.299f * c[0] + 0.587f * c[1] + 0.114f * c[2]) / 255, k = l < 0.55f ? 0.55f / fmaxf(l, 0.05f) : 1, v[3];
    for (int i = 0; i < 3; i++) v[i] = fminf(255, c[i] * k);
    float l2 = (0.299f * v[0] + 0.587f * v[1] + 0.114f * v[2]) / 255, w = l2 < 0.55f ? (0.55f - l2) / (1 - l2) : 0;
    for (int i = 0; i < 3; i++) out[i] = (Uint8)(v[i] + (255 - v[i]) * w + 0.5f); /* blue can't get there alone */
}

/* An app's tile and logo in the look Settings picks (Display & OLED -> App Tiles): the icon's own
 * colours; a dark tile with the logo in colour (a light icon's dark ink turned light, a white logo
 * on a coloured icon in that colour); or frosted glass with the logo in white (Clear) or, on glass
 * in a colour, in a pale tint of it (Tinted). lk: the logo's scale. 0 when there's no logo (its name or a placeholder
 * goes there). In the backdrop pass glass can't sample itself: a faint flat tile stands in. on_blur: how far it sits
 * on the blurred, dimmed picture (the grid's, Recents'), which its glass then shows as it is, not sharp and bright. */
static int draw_face(App *a, float x, float y, float w, float h, float rad, float lk, Uint8 alpha, float focus, int backdrop,
                     float on_blur, int look, int grid)
{
    int glassy = look == LOOK_CLEAR || look == LOOK_TINTED;
    const Uint8 *t = TINTS[S.icon_tint].rgb;
    float f = fminf(fmaxf(focus, 0), 1);
    Uint8 r, g, b;
    app_color(a, &r, &g, &b);
    if (look == LOOK_DARK) r = g = 14, b = 16; /* near black: the hairline keeps its shape */
    if (glassy && backdrop) {
        r_shape(x, y, w, h, rad, 255, 255, 255, (Uint8)(24 * alpha / 255), 0, 1, 1);
    } else if (glassy) {
        /* a dark tint keeps a white logo readable over a bright picture; focused, the glass lights up */
        int lit = focus > 0.01f, tinted = look == LOOK_TINTED;
        float k = 0.55f + 0.15f * f;
        Glass gl = { x, y, w, h, rad, 0.7f, 1.0f, lit ? S.light_x : -0.6f, lit ? S.light_y : -0.8f, focus, alpha / 255.0f,
                     (Uint8)(tinted ? t[0] * k : 0), (Uint8)(tinted ? t[1] * k : 0), (Uint8)(tinted ? t[2] * k : 0),
                     (Uint8)(tinted ? 150 : 46 - 26 * f), on_blur, on_blur * BLUR_DIM / 255.0f };
        glass(&gl);
    } else {
        r_shape(x, y, w, h, rad, r, g, b, alpha, 0, 1, 1);
        if (0.299f * r + 0.587f * g + 0.114f * b < 32) /* dark tiles keep their shape */
            r_shape(x, y, w, h, rad, 255, 255, 255, (Uint8)(26 * alpha / 255), 1.5f, 1, 1);
    }
    if (grid && !a->logo_tex && a->icon_state != 1 && a->hdmi_grid &&
        !strncmp(a->id, "com.webos.app.hdmi", 18) && !strchr(a->id, '#')) {
        float size = h * 0.6f;
        if (!(glassy && backdrop))
            r_image(cc_glyph(ICON_INPUT, 1), x + (w - size) / 2, y + (h - size) / 2, size, size, 255, 255, 255, alpha, 0);
        return 1;
    }
    if (!a->logo_tex) return 0;
    if (glassy && backdrop) return 1; /* glass would refract its own logo, as a halo */
    float lw = a->logo_w * lk, lh = a->logo_h * lk, lx = x + (w - lw) / 2, ly = y + (h - lh) / 2, lr = a->logo_r * lk;
    if (look == LOOK_DEFAULT || (look == LOOK_DARK && lr > 0)) { /* a picture keeps its colours */
        r_image(a->logo_tex, lx, ly, lw, lh, 255, 255, 255, alpha, lr);
    } else if (look == LOOK_DARK) {
        Uint8 c[3];
        lift(a->col, c);
        LogoLook l = { 0, a->ink_ref, 0, 0, a->ink_tint, c[0], c[1], c[2] };
        r_logo(a->logo_tex, lx, ly, lw, lh, lr, &l, alpha);
    } else {
        Uint8 c[3] = { 255, 255, 255 };
        if (look == LOOK_TINTED)
            for (int i = 0; i < 3; i++) c[i] = (Uint8)(t[i] + (255 - t[i]) * (0.6f + 0.4f * f)); /* a pale tint, white focused */
        LogoLook shade = { 1, a->ink_ref, a->ink_span, lr > 0 ? 0 : 0.45f, 0, 0, 0, 0 };
        LogoLook l = { 1, a->ink_ref, a->ink_span, lr > 0 ? 0 : 0.45f, 0, c[0], c[1], c[2] };
        r_logo(a->logo_tex, lx, ly + 2 * lk, lw, lh, lr, &shade, (Uint8)(alpha * 0.3f)); /* lifts it off the glass */
        r_logo(a->logo_tex, lx, ly, lw, lh, lr, &l, (Uint8)(alpha * (0.92f + 0.08f * f)));
    }
    return 1;
}

/* A placeholder while something loads (a skeleton): a soft bar that a slow shimmer passes over. */
void draw_skeleton(float x, float y, float w, float h, float radius, float alpha)
{
    float wave = S.reduce_motion ? 0.5f : 0.5f + 0.5f * sinf(2 * (float)M_PI * (SDL_GetTicks() / 1400.0f - (x + 0.5f * y) / 1800.0f));
    r_shape(x, y, w, h, radius, 255, 255, 255, (Uint8)(255 * alpha * (0.08f + 0.08f * wave)), 0, 1, 1);
}

/* High Contrast's scrims: the title and dock on near-black, fading into the artwork to the right. (Without it,
 * the picture is drawn with its own, r_shelf: darker at the bottom, the left and the top.) */
void draw_scrims(Uint8 alpha)
{
    static Tex *side, *bottom;
    if (!side) side = gfx_gradient(0, 1, 0);
    if (!bottom) bottom = gfx_gradient(1, 0, 1);
    float edge = GRID_TOP - 6;
    r_shape(0, 0, 710, H, 0, 3, 6, 9, alpha, 0, 1, 1);
    r_image(side, 710, 0, 560, H, 255, 255, 255, alpha, 0);
    r_image(bottom, 0, edge - 220, W, 220, 255, 255, 255, alpha, 0);
    r_shape(0, edge, W, H - edge, 0, 3, 6, 9, alpha, 0, 1, 1);
}

/* An app's tile drawn large: the Top Shelf's big tile and the App Switcher's
 * cards. Its logo grows with it (up to 3.5x); a tile without one shows its name. */
static void tile_face(App *a, float x, float y, float w, float h, float radius, Uint8 alpha, int shadow, int backdrop,
                      float on_blur, int look)
{
    float k = fminf(fminf(w / TILE_W, h / TILE_H), 3.5f);
    if (shadow) r_shadow(x, y, w, h, radius, 40, 20, 0.45f * alpha / 255);
    if (draw_face(a, x, y, w, h, radius, k, alpha, 0, backdrop, on_blur, look, 0)) return;
    ensure_big(a);
    if (!a->big) return;
    float f = fminf(fminf(1, w * 0.8f / a->bw), k / 2.5f), bw = a->bw * f, bh = a->bh * f;
    r_image(a->big, x + (w - bw) / 2, y + (h - bh) / 2, bw, bh, 255, 255, 255, alpha, 0);
}

void draw_big_tile(App *a, float x, float y, float w, float h, float radius, Uint8 alpha, int shadow, int backdrop, float on_blur)
{
    tile_face(a, x, y, w, h, radius, alpha, shadow, backdrop, on_blur, S.icon_look);
}

/* The setup preview uses the actual installed apps without changing their selected look. */
void preview_tile(int index, int look, float x, float y, float w, float h, Uint8 alpha)
{
    App *a = item_app(index);
    float radius = TILE_R * w / TILE_W;
    if (!a) draw_skeleton(x, y, w, h, radius, alpha / 255.0f);
    else tile_face(a, x, y, w, h, radius, alpha, 0, 0, 1, look);
}

/* The clock and Accounts share one capsule. The circle at the end opens Accounts. */
static void draw_clock(Uint8 alpha, int backdrop)
{
    if (!alpha) return;
    float k = S.top_s[TOP_SETTINGS], g = fminf(fmaxf(k, 0), 1), sc = 1 + 0.08f * k;
    float w0 = top_w(), pw = w0 * sc, ph = BAR * sc, cx = top_x() + w0 / 2, cy = TOP_Y + BAR / 2.0f;
    if (k > 0.01f) {
        float dx, dy;
        sway(&dx, &dy);
        cx += dx * k;
        cy += dy * k;
    }
    float x = cx - pw / 2, y = cy - ph / 2, o = fminf(fmaxf(S.cc.t, 0), 1) * (1 - g);
    /* Accounts shares the normal capsule, then disappears as the Control Center grows from the clock.
     * The time travels to the panel's left edge and the plate stretches to keep it inside, as on main. */
    float extra = account_width(), account = fminf(1, fmaxf(0, S.top_s[TOP_ACCOUNTS]));
    float right = top_x() + w0 + extra;
    float time_x = x + 24 * sc;
    time_x += (cc_grid_x() - time_x) * (S.reduce_motion ? (float)S.cc.open : fminf(fmaxf(S.cc.t, 0), 1));
    float px = S.reduce_motion ? x : fminf(x, time_x - 24 * sc), plate = x + pw - px;
    if (k > 0.01f && !backdrop) r_shadow(px, y, plate, ph, ph / 2, 16, 6, 0.35f * k * alpha / 255.0f);
    panel(backdrop, px, y, extra > 0 ? fmaxf(plate, right - px) : plate, ph, ph / 2, 1, k, alpha / 255.0f * (1 - o));
    if (g > 0.01f) /* focused: an opaque white platter with dark contents, like the sheet buttons */
        r_shape(px, y, plate, ph, ph / 2, 245, 245, 247, (Uint8)(alpha * g), 0, 1, 1);
    if (S.strong_focus && S.zone == ZONE_TOP && S.top_index == TOP_SETTINGS && !S.cc.open && !backdrop)
        r_shape(px - 9, y - 9, plate + 18, ph + 18, ph / 2 + 9, 255, 255, 255, alpha, 5, 1, 1);
    Uint8 tc = (Uint8)(255 - 227 * g); /* the time stays its own size, so it stays sharp */
    r_image(S.clock_tex, time_x, cy - S.clock_h / 2.0f, S.clock_w, S.clock_h, tc, tc, (Uint8)(255 - 225 * g),
            S.high_contrast ? alpha : (Uint8)(alpha * (TEXT_STATIC + (255 - TEXT_STATIC) * g) / 255), 0);
    float dc = x + pw - 5 * sc - TOP_DOT * sc / 2; /* the circle's centre: it grows around it */
    float d = (TOP_DOT + (BAR + 2 - TOP_DOT) * o) * sc, ox = dc - d / 2, oy = cy - d / 2;
    if (o > 0.01f && !backdrop) r_shadow(ox, oy, d, d, d / 2, 14, 5, 0.3f * o * alpha / 255.0f);
    if (!S.high_contrast || o > 0.01f) r_shape(ox, oy, d, d, d / 2, 255, 255, 255, (Uint8)(alpha * (0.16f * (1 - g) * (1 - o) + 0.97f * o)), 0, 1, 1);
    if (g > 0.01f) r_shape(ox, oy, d, d, d / 2, 0, 0, 0, (Uint8)(alpha * 0.07f * g), 0, 1, 1);
    float is = S.top_w[TOP_SETTINGS] * (S.large_text ? 1.28f : 1) * sc * (1 + 0.2f * o), gk = fmaxf(g, o);
    Uint8 gc = (Uint8)(255 - 227 * gk);
    r_image(S.top_tex[TOP_SETTINGS], ox + (d - is) / 2, oy + (d - is) / 2, is, is, gc, gc, (Uint8)(255 - 225 * gk),
            (Uint8)(alpha * (0.85f + 0.15f * gk)), 0);

    if (extra < 1) return;
    float size = TOP_DOT + 8 * account, ax = right - 5 - TOP_DOT / 2.0f;
    float ay = cy - size / 2;
    Uint8 aa = (Uint8)(alpha * smooth01(0.5f, 1, extra / (TOP_DOT + 6)));
    r_shape(ax - size / 2, ay, size, size, size / 2, 255, 255, 255, (Uint8)(aa * (0.2f + 0.8f * account)), 0, 1, 1);
    if (S.strong_focus && S.zone == ZONE_TOP && S.top_index == TOP_ACCOUNTS && !S.cc.open && !backdrop)
        r_shape(ax - size / 2 - 9, ay - 9, size + 18, size + 18, size / 2 + 9, 255, 255, 255, aa, 5, 1, 1);
    float icon = size * 0.62f;
    Uint8 ink = (Uint8)(255 - 227 * account);
    r_image(cc_glyph(ICON_PERSON, 0), ax - icon / 2, cy - icon / 2, icon, icon, ink, ink, ink, aa, 0);
}

/* item i's tile is on screen (draw_tile draws it) */
static int tile_on_screen(int i)
{
    float by = grid_y(i);
    return !(by > H + 40 || by + ROW_H < -40);
}

/* App i is on show, or may be (what's over the grid shows apps too; the Top Shelf, its cover or tile):
 * something new of it redraws. */
int app_shown(int i)
{
    if (S.recents.t > 0.004f || S.sheet.open || S.ghost.on || S.cc.t > 0.004f || S.moving || S.pic_a < 1) return 1;
    const App *a = &S.apps[i];
    if (a == item_app(S.shelf_cur) || a == item_app(S.focus)) return 1;
    for (int k = 0; k < S.nitems; k++)
        if (S.items[k] == i) return tile_on_screen(k);
    return 0;
}

static void draw_tile(int i, int backdrop)
{
    App *a = item_app(i);
    float bx = LEFT + (i % COLS) * (GRID_W + GAP_X);
    float by = grid_y(i);
    if (!tile_on_screen(i)) return;
    int focused = i == S.focus && S.zone == ZONE_GRID;
    float k = a ? a->s : S.special_s;
    float grow = S.strong_focus ? 1.05f : COLS < 6 ? 1.13f : FOCUS_SCALE;
    float sc = 1 + (grow - 1) * k;
    int launching = S.launching && i == S.launch_item;
    if (launching) { /* opening: breathes a little below its focus size for 2 s, then holds */
        float lt = (SDL_GetTicks() - S.launch_at) / 1000.0f;
        k = 1;
        sc = !S.reduce_motion && lt < 2 ? grow - 0.015f + 0.015f * cosf(lt * 2 * (float)M_PI * 1.25f) : grow;
    }
    float scale = GRID_W / (float)TILE_W, lift = S.strong_focus ? 0 : 6 * k;
    /* The focused dock tile grows into its padding: its corners stay concentric with the dock's; rows below match it */
    float w = GRID_W * sc, h = GRID_H * sc, rad = TILE_R * scale + (h - GRID_H) / 2 + lift;
    float x = bx - (w - GRID_W) / 2, y = by - (h - GRID_H) / 2 - lift;
    if (S.moving && focused && !S.reduce_motion) x += sinf(SDL_GetTicks() / 40.0f) * 2.0f; /* gentle wobble while moving */
    if (k > 0.01f) {
        float dx, dy;
        sway(&dx, &dy);
        x += dx * k;
        y += dy * k;
    }
    if (k > 0.01f && !backdrop) { /* an app's face covers its tile: opaque, or glass at full strength */
        if (a) glass_shadow(x, y, w, h, rad, 28, 16, 0.5f * k);
        else r_shadow(x, y, w, h, rad, 28, 16, 0.5f * k);
    }
    if (!a) {
        static Tex *ht;
        static int hw, hh, ht_cols, ht_large;
        static unsigned seen; /* (made again in another language, or when grid size / text size changes) */
        r_shape(x, y, w, h, rad, 70, 70, 82, 34, 0, 1, 1);
        if (lang_stale(&seen) || ht_cols != COLS || ht_large != S.large_text) {
            tex_free(&ht);
            ht_cols = COLS;
            ht_large = S.large_text;
        }
        if (!ht) ht = text_render(S.f_semi, S.large_text ? 28 + 4 * S.large_text : 28, T("\xE2\x80\xA2 \xE2\x80\xA2 \xE2\x80\xA2   Hidden"), GRID_W - 32, &hw, &hh);
        draw_text(ht, hw, hh, x + (w - hw) / 2, y + (h - hh) / 2, 205);
    } else if (draw_face(a, x, y, w, h, rad, sc * scale, 255, k, backdrop, S.scrolled, S.icon_look, 1)) { /* opaque, the icon's own colour (or a look's) */
    } else if (a->icon_state == 1) { /* its icon is on its way: a placeholder */
        float bw = w * 0.46f, bh = h * 0.15f;
        draw_skeleton(x + (w - bw) / 2, y + (h - bh) / 2, bw, bh, bh / 2, 1);
    } else { /* no icon: its name, kept inside the tile */
        ensure_label(a);
        if (a->label) {
            float k = fminf(1, (w - 32) / a->lw), lw = a->lw * k, lh = a->lh * k;
            r_image(a->label, x + (w - lw) / 2, y + (h - lh) / 2, lw, lh, 255, 255, 255, 230, 0);
        }
    }
    if (focused && S.strong_focus && !backdrop) {
        /* A dark gap keeps the ring distinct even on white app tiles. */
        r_shape(x - 18, y - 18, w + 36, h + 36, rad + 18, 0, 0, 0, 255, 18, 1, 1);
        r_shape(x - 18, y - 18, w + 36, h + 36, rad + 18, 255, 255, 255, 255, 10, 1, 1);
    } else if (S.high_contrast && !backdrop) {
        r_shape(x, y, w, h, rad, 255, 255, 255, 84, 2, 1, 1);
    }
    if (a && !S.high_contrast && k > 0.01f && !backdrop && (S.icon_look == LOOK_DEFAULT || S.icon_look == LOOK_DARK))
        r_sheen(x, y, w, h, rad, S.light_x, S.light_y, k); /* focused, it catches the moving light as glass does */
    if (S.moving && focused) r_shape(x, y, w, h, rad, 255, 255, 255, 200, 2.0f, 1, 1); /* the tile you're moving */
    if (S.zone == ZONE_TOP && i == top_down_tile() && !backdrop) /* where the focus goes from the top bar */
        r_shape(x, y, w, h, rad, 255, 255, 255, 128, 2.0f, 1, 1);
    if (focused && S.ok_down && !S.ok_long && !S.sheet.open && !S.recents.open && !S.moving && !backdrop) {
        float p = ((float)(SDL_GetTicks() - S.ok_down) - 250.0f) / (float)(HOLD_MS - 250);
        if (p > 0) { /* holding OK: a bar fills until the options open */
            float hw = w * 0.5f, hx = x + (w - hw) / 2, hy = S.strong_focus ? y + h + 21 : y + h + 10;
            r_shape(hx, hy, hw, 4, 2, 255, 255, 255, 60, 0, 1, 1);
            r_shape(hx, hy, hw * fminf(p, 1), 4, 2, 255, 255, 255, 230, 0, 1, 1);
        }
    }
    if (a && !backdrop && (S.show_names || (k > 0.01f && (i >= COLS || launching)))) {
        ensure_label(a);
        float ly = i < COLS ? DOCK_Y + S.scroll + DOCK_H + 6 : by + GRID_H + 26; /* "Opening…" under the dock */
        Tex *lt = launching && S.launch_tex ? S.launch_tex : a->label;
        int lw = lt == a->label ? a->lw : S.launch_w, lh = lt == a->label ? a->lh : S.launch_h;
        if (S.show_names) ly = by + GRID_H + NAME_CENTER - lh / 2;
        /* A row above the viewport shouldn't leave detached names across the top. */
        float opacity = S.show_names ? fminf(fmaxf((by + GRID_H) / 48, 0), 1) : fminf(k, 1);
        float lx = bx + (GRID_W - lw) / 2;
        Uint8 ink = (Uint8)((S.high_contrast || (focused && S.show_names) ? 255 : TEXT_STATIC) * opacity);
        draw_text(lt, lw, lh, lx, ly, ink);
    }
}

/* Everything below the overlays. backdrop: the copy the glass refracts. */
static void draw_scene(int backdrop)
{
    Uint8 shelf_a = (Uint8)(255 * (1 - S.scrolled));
    /* The backdrop (what glass refracts, and what's blurred below the dock) keeps the
     * picture at full strength and never holds its own blur: blurring last frame's blur
     * smeared it wider every frame. */
    draw_shelf_art(backdrop ? 255 : shelf_a, backdrop);
    /* below the dock the picture stays, blurred and dimmed, so the apps stand out (not drawn once the wallpaper
     * covers it) */
    if (S.scrolled > 0.004f && !backdrop && !wall_grid_covers()) {
        if (S.high_contrast) r_fill(3, 6, 9, (Uint8)(255 * S.scrolled));
        else r_backdrop_image(1, (Uint8)(255 * S.scrolled), (Uint8)(BLUR_DIM * S.scrolled));
    }
    draw_wall_grid(backdrop); /* ...or, with a wallpaper, that: sharp, and dimmed as much */
    /* The Top Shelf content and the app rows move by the same amount. */
    r_translate(0, S.scroll);
    draw_shelf_content((Uint8)(255 * fmaxf(0, 1 - 2.5f * S.scrolled)), backdrop);
    r_translate(0, 0);
    /* The dock keeps its shape and follows its tiles up the screen. */
    float dock_y = DOCK_Y + S.scroll, dock_a = 1 - S.scrolled, t = smooth01(0, 1, S.scrolled);
    if (dock_y + DOCK_H > -60 && !S.high_contrast) {
        if (backdrop) panel(1, DOCK_X, dock_y, DOCK_W, DOCK_H, TILE_R + PAD, 0, 0, 1);
        else {
            if (S.scrolled <= 0.004f && fabsf(S.scroll) < 0.5f) /* only at rest: it'd be a big moving blur */
                glass_shadow(DOCK_X, dock_y, DOCK_W, DOCK_H, TILE_R + PAD, 40, 14, 0.3f);
            /* Clear at rest, it frosts over as it leaves and clears as it comes back; what's behind it is dimmed as
             * behind the app tiles. */
            Glass dock = { DOCK_X, dock_y, DOCK_W, DOCK_H, TILE_R + PAD, smooth01(0, 0.15f, t), 1, -0.6f, -0.8f,
                           0, 1, 0, 0, 0, 0, S.scrolled, S.scrolled * BLUR_DIM / 255.0f };
            glass(&dock);
        }
    }
    if (!backdrop && S.chevron_a > 0.004f && dock_a > 0.004f) { /* tvOS's chevron, 30 px above the dock */
        float cs = 56, cx = (W - cs) / 2, cy = dock_y - 30 - cs / 2;
        Uint8 ca = (Uint8)(S.chevron_a * dock_a * 255);
        r_image(S.chevron, cx, cy + 2, cs, cs, 0, 0, 0, (Uint8)(ca * 0.35f), 0); /* a soft shadow, for bright pictures */
        r_image(S.chevron, cx, cy, cs, cs, 255, 255, 255, (Uint8)(ca * 0.7f), 0);
    }
    draw_inputs(dock_a * (1 - smooth01(0, 0.4f, S.scrolled)), backdrop); /* the inputs' row, above the dock */
    int dimmed = !backdrop && S.dim > 0.004f, top = S.zone == ZONE_TOP;
    if (!(dimmed && top)) draw_clock((Uint8)(255 * (1 - S.scrolled)), backdrop);
    if (apps_loading()) /* the apps are on their way: placeholders in the dock */
        for (int c = 0; c < COLS; c++) draw_skeleton(LEFT + c * (GRID_W + GAP_X), GRID_TOP + S.scroll, GRID_W, GRID_H, TILE_R, 1);
    for (int i = 0; i < S.nitems; i++)
        if (i != S.focus) draw_tile(i, backdrop);
    if (dimmed) r_fill(0, 0, 0, (Uint8)(S.dim * 115)); /* OLED: idle dims all but what has focus */
    if (S.launching && !backdrop) { /* the rest steps back while the app opens */
        float d = ((float)(SDL_GetTicks() - S.launch_at) - 250.0f) / 200.0f;
        if (d > 0) r_fill(0, 0, 0, (Uint8)(77 * fminf(d, 1)));
    }
    if (S.focus < S.nitems) draw_tile(S.focus, backdrop);
    if (dimmed && top) draw_clock((Uint8)(255 * (1 - S.scrolled)), backdrop);
    if (S.moving && !S.hide_hints) { /* how to finish, in a capsule at the top while an app is being moved */
        static Tex *hint;
        static int hw, hh;
        static unsigned seen;
        static int size;
        if (lang_stale(&seen) || size != S.large_text) tex_free(&hint), size = S.large_text;
        if (!hint) hint = text_fit(S.f_medium, HINT_BIG, HINT_PX, T("Arrows move it  \xC2\xB7  OK puts it down"), 1300, &hw, &hh); /* (a toast's) */
        float pw = hw + 56, px = (W - pw) / 2;
        panel(backdrop, px, SAFE_Y, pw, BAR, BAR / 2, 1, 0, 1);
        draw_text(hint, hw, hh, px + 28, SAFE_Y + (BAR - hh) / 2.0f, (Uint8)(TEXT_STATIC * HINT_OPACITY));
    }
}

/* Text in a room it may not fit, like tvOS's: what doesn't fit fades out at the room's edge,
 * and from `since` (0: never) it waits 2 s, then slides left to show the rest, a gap, then
 * the start again. Sets S.cc.marquee while it moves. */
void draw_marquee(Tex *t, int tw, int th, float x, float y, float room, Uint8 c, Uint8 a, Uint32 since)
{
    if (!t || !a) return;
    if (tw <= room) {
        r_image(t, x, y, tw, th, c, c, c, a, 0);
        return;
    }
    const float gap = 40, speed = 36, rest = 2.0f, fade = 16; /* px, px/s, s, px */
    float period = tw + gap, off = 0;
    if (since && !S.reduce_motion) {
        float cyc = rest + period / speed, ts = fmodf((SDL_GetTicks() - since) / 1000.0f, cyc);
        off = ts > rest ? (ts - rest) * speed : 0;
        S.cc.marquee = 1;
    }
    /* the strip is the text, a gap and the text again; [s0, s1] of it is drawn at x + s0 - off */
    for (int k = 0; k < 2; k++) {
        float base = k * period, s0 = fmaxf(off, base), s1 = fminf(off + room, base + tw);
        if (s1 <= s0) continue;
        /* the middle at full strength, the edges in thin slices that fade (the left one only
         * while the text has moved) */
        float lo = off > 0.5f ? off + fade : off, hi = off + room - fade;
        for (float u = s0; u < s1;) {
            float e = u < lo ? fminf(fminf(u + 2, lo), s1) : u < hi ? fminf(hi, s1) : fminf(u + 2, s1);
            float m = (u + e) / 2, f = m < lo ? (m - off) / fade : m > hi ? (off + room - m) / fade : 1;
            r_image_part(t, x + u - off, y, e - u, th, (u - base) / tw, (e - base) / tw, c, c, c, (Uint8)(a * fmaxf(0, fminf(1, f))));
            u = e;
        }
    }
}

static void draw_toast(void)
{
    float t = S.toast_t < 0 ? 0 : S.toast_t > 1 ? 1 : S.toast_t;
    if (!S.toast_tex || t < 0.01f) return;
    float tw = S.toast_w + 72, th = S.toast_h + 40, tx = (W - tw) / 2, ty = H - SAFE_Y - th + (1 - S.toast_t) * 40;
    r_shadow(tx, ty, tw, th, th / 2, 30, 12, 0.4f * t);
    Glass g = { tx, ty, tw, th, th / 2, 1, t, -0.6f, -0.8f, 0, t, 0, 0, 0, 0 };
    glass(&g);
    draw_text(S.toast_tex, S.toast_w, S.toast_h, (W - S.toast_w) / 2, ty + 20, (Uint8)(245 * t));
}

extern int homeplus_screenshot(const char *path);

/* What a backdrop holds: 0 the Top Shelf picture alone (under the wallpaper, below the first row), what the dock
 * and top bar refract (the icons sit on the glass), and the blurred background below the dock; 1 the whole scene,
 * what overlays refract */
static void backdrop_content(int which)
{
    if (which == 0) {
        draw_shelf_art(255, 1);
        draw_wall_grid(1);
        return;
    }
    draw_scene(1);
    if (cc_dim() > 0.002f) r_fill(0, 0, 0, (Uint8)(255 * cc_dim())); /* (what the glass refracts steps back too) */
}

/* A backdrop is drawn (and blurred) only when what it holds would change: noted first, drawn if the
 * fingerprint differs. A sheet, Recents or the Control Center moving over a still scene, or the grid
 * under a picture that stays, no longer redraws and blurs both backdrops every frame. */
static void draw_backdrop(int which)
{
    r_backdrop_note();
    backdrop_content(which);
    if (r_backdrop_unchanged(which)) return;
    r_backdrop_begin(which);
    backdrop_content(which);
    r_backdrop_end();
}

/* Back from another app, the home screen comes into focus, as tvOS's does: its blurred, dimmed copy over it
 * clears. A gentle ease out (quadratic): a cubic one cleared most of it in its first fifth, and felt like a cut.
 * 1: in focus. */
static float back_in(void)
{
    if (!S.back_at) return 1;
    float t = (SDL_GetTicks() - S.back_at) / (float)BACK_MS;
    if (t >= 1) {
        S.back_at = 0;
        return 1;
    }
    return 1 - (1 - t) * (1 - t);
}

int render(float dt, const char *shot)
{
    perf_begin(dt);
    int anim = update(dt);
    perf_updated();
    float in = back_in();
    if (S.recents.t < 1 && !S.high_contrast && (!S.reduce_transparency || S.scrolled > 0.004f)) {
        draw_backdrop(0);
        perf_probe(PROBE_ART);
    }
    if (S.recents.t > 0.004f || in < 1 ||
        (!S.reduce_transparency && (S.sheet.open || S.ghost.on || S.toast_t > 0.01f || S.cc.t > 0.004f))) {
        /* overlays refract the whole scene (and it's what comes into focus) */
        draw_backdrop(1);
        perf_probe(PROBE_BACKDROP);
    }

    /* The Top Shelf's picture is the first layer, on black; as it goes, below the first row, what's behind it shows.
     * (It's drawn opaque, that colour worked in: draw_shelf_art.) */
    float bare = S.recents.t < 1 && !S.high_contrast ? S.scrolled : 1;
    r_frame_begin((Uint8)(8 * bare), (Uint8)(8 * bare), (Uint8)(11 * bare));
    perf_probe(PROBE_SCREEN);
    r_use_backdrop(0);
    if (S.recents.t < 1) draw_scene(0); /* (open, Recents covers it) */
    perf_probe(PROBE_SCENE);
    r_use_backdrop(1);
    draw_switcher();
    draw_control_center();
    draw_ghost();
    draw_sheet();
    draw_toast();
    if (in < 1) r_backdrop_image(1, (Uint8)(255 * (1 - in)), (Uint8)(BLUR_DIM * (1 - in)));
    if (S.black > 0.004f) r_fill(0, 0, 0, (Uint8)(S.black * 255)); /* OLED: idle fades to black */
    perf_probe(PROBE_OVERLAYS);
    if (shot) homeplus_screenshot(shot);
    perf_drawn();
    r_present();
    perf_end();
    return anim;
}

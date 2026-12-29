/* Home+ native: the inputs' row: Live TV and the inputs with something plugged in now, as glass capsules
 * between the Top Shelf and the dock (the service lists them first in /api/apps, `input: true`). Up from the
 * dock comes here, Up again goes on to the Top Shelf's carousel (or the clock), Down goes back to the dock;
 * OK opens the input. They look as the clock's capsule does: glass at rest, a white platter with focus. */
#include <stdio.h>
#include <string.h>

#include "home.h"

#define IN_GLYPH 29   /* its glyph (Live TV's screen, an input's arrow) */
#define IN_PAD 21     /* from the capsule's ends */
#define IN_GAP 12     /* between the glyph and the name */
#define IN_SPACE 19   /* between capsules */
#define IN_DOT 9      /* the green dot: the input in front last */
#define IN_PX (20 + 3 * S.large_text) /* (Larger Text: still inside the capsule) */

/* Live TV and the inputs, in the service's order (apps.c: parse_apps) */
void inputs_rebuild(void)
{
    S.ninputs = 0;
    for (int i = 0; i < S.napps && S.ninputs < MAX_INPUTS && !S.inputs_off; i++) {
        if (!S.apps[i].input || is_hidden(S.apps[i].id)) continue; /* (one hidden while it was a tile stays hidden) */
        int k = S.ninputs++;
        for (; k > 0 && S.apps[S.inputs[k - 1]].row > S.apps[i].row; k--) S.inputs[k] = S.inputs[k - 1];
        S.inputs[k] = i;
    }
    if (S.input_index >= S.ninputs) S.input_index = S.ninputs ? S.ninputs - 1 : 0;
    if (S.input_first > S.input_index) S.input_first = S.input_index;
    if (!S.ninputs && S.zone == ZONE_INPUTS) S.zone = ZONE_GRID;
    input_show(S.input_index);
}

/* its name, and what's plugged in, made when first drawn */
static void input_texts(App *a)
{
    if (a->in_px != IN_PX) { /* made at another size: Larger Text changed */
        tex_free(&a->in_name);
        tex_free(&a->in_dev);
        a->in_px = IN_PX;
    }
    if (!a->in_name) a->in_name = text_render(S.f_semi, IN_PX, a->title, 420, &a->inw, &a->inh);
    if (!a->in_dev && a->device[0]) {
        char t[ID_LEN + 16];
        snprintf(t, sizeof t, "\xC2\xB7  %s", a->device); /* "·  PS5" */
        a->in_dev = text_render(S.f_medium, IN_PX, t, 360, &a->idw, &a->idh);
    }
}

static float input_w(App *a)
{
    input_texts(a);
    return IN_PAD + IN_GLYPH + IN_GAP + a->inw + (a->in_dev ? 12 + a->idw : 0) + (a->active ? 12 + IN_DOT : 0) + IN_PAD;
}

/* capsule i's place at rest (0: it isn't on show: before the first, or past the row's end) */
int input_rect(int i, float *x, float *y, float *w, float *h)
{
    float cx = LEFT;
    if (i < S.input_first) return 0;
    for (int k = S.input_first; k <= i && k < S.ninputs; k++) {
        float cw = input_w(&S.apps[S.inputs[k]]);
        if (cx + cw > RIGHT) return 0;
        if (k == i) {
            *x = cx;
            *y = INPUTS_Y + S.scroll;
            *w = cw;
            *h = INPUTS_H;
            return 1;
        }
        cx += cw + IN_SPACE;
    }
    return 0;
}

/* the capsule nearest a point across the screen: Up from a dock tile lands on the one above it */
int input_nearest(float cx)
{
    float bd = 1e9f, x, y, w, h;
    int best = S.input_first;
    for (int i = S.input_first; i < S.ninputs; i++) {
        if (!input_rect(i, &x, &y, &w, &h)) break;
        float d = cx < x ? x - cx : cx > x + w ? cx - x - w : 0;
        if (d < bd) bd = d, best = i;
    }
    return best;
}

/* the capsule under the pointer, or -1 */
int input_at(int mx, int my)
{
    float x, y, w, h;
    for (int i = S.input_first; i < S.ninputs; i++) {
        if (!input_rect(i, &x, &y, &w, &h)) break;
        if (mx >= x && mx < x + w && my >= y && my < y + h) return i;
    }
    return -1;
}

int input_last_shown(void)
{
    float x, y, w, h;
    int n = S.input_first;
    while (n < S.ninputs && input_rect(n, &x, &y, &w, &h)) n++;
    return n - 1;
}

/* the row moved along so capsule i is on show (more capsules than fit: Larger Text, many inputs) */
void input_show(int i)
{
    float x, y, w, h;
    if (i < 0 || i >= S.ninputs) return;
    if (i < S.input_first) S.input_first = i;
    while (S.input_first < i && !input_rect(i, &x, &y, &w, &h)) S.input_first++;
}

/* a chevron where more capsules lie beyond the row's end */
static void draw_more(float x, float cy, int right, float alpha)
{
    static Tex *t[2];
    static int px[2], tw[2], th[2];
    if (!t[right] || px[right] != IN_PX) {
        tex_free(&t[right]);
        t[right] = text_render(S.f_semi, IN_PX + 6, right ? "\xE2\x80\xBA" : "\xE2\x80\xB9", 60, &tw[right], &th[right]);
        px[right] = IN_PX;
    }
    if (t[right]) r_image(t[right], right ? x : x - tw[right], cy - th[right] / 2.0f, tw[right], th[right], 255, 255, 255,
                          (Uint8)(255 * alpha * TEXT_SECONDARY / 255), 0);
}

/* focus springs, as the tiles' (main.c: update) */
void inputs_update(float dt, int *anim, float on, float resp, float damp)
{
    for (int i = 0; i < S.ninputs; i++) {
        App *a = &S.apps[S.inputs[i]];
        int f = S.zone == ZONE_INPUTS && S.input_index == i && !S.sheet.open && !S.recents.open && !S.cc.open;
        spring(&a->in_s, &a->in_sv, f ? on : 0.0f, f ? resp : 0.35f, f ? damp : 0.7f, dt, anim);
    }
}

void inputs_open(void)
{
    static Uint32 opened;
    App *a = S.input_index < S.ninputs ? &S.apps[S.inputs[S.input_index]] : NULL;
    if (!a || (opened && SDL_GetTicks() - opened < 3000) || (S.launching && SDL_GetTicks() - S.launch_at < 3000)) return; /* a second OK while it opens */
    opened = SDL_GetTicks();
    launch(a->id, NULL);
    char msg[200];
    text_fmt(msg, sizeof msg, T("Opening %s\xE2\x80\xA6"), a->title);
    toast(msg, 3000);
}

/* alpha: the row leaves as the grid scrolls, with the dock's glass */
void draw_inputs(float alpha, int backdrop)
{
    if (alpha <= 0.004f) return;
    for (int pass = 0; pass < 2; pass++) /* the focused one last: it grows over its neighbours */
        for (int i = 0; i < S.ninputs; i++) {
            App *a = &S.apps[S.inputs[i]];
            float k = a->in_s, g = fminf(fmaxf(k, 0), 1);
            if ((g > 0.01f) != pass) continue;
            float x0, y0, w0, h0;
            if (!input_rect(i, &x0, &y0, &w0, &h0)) break;
            float sc = 1 + 0.08f * k, w = w0 * sc, h = h0 * sc, cx = x0 + w0 / 2, cy = y0 + h0 / 2;
            if (k > 0.01f) {
                float dx, dy;
                sway(&dx, &dy);
                cx += dx * k;
                cy += dy * k;
            }
            float x = cx - w / 2, y = cy - h / 2;
            if (k > 0.01f && !backdrop) r_shadow(x, y, w, h, h / 2, 16, 6, 0.35f * k * alpha);
            panel(backdrop, x, y, w, h, h / 2, 1, k, alpha);
            if (backdrop) continue;
            if (g > 0.01f) /* focused: an opaque white platter with dark contents, as the clock's */
                r_shape(x, y, w, h, h / 2, 245, 245, 247, (Uint8)(255 * alpha * g), 0, 1, 1);
            if (S.strong_focus && S.zone == ZONE_INPUTS && i == S.input_index && !S.cc.open) /* Focus Highlight: Strong, as the clock's */
                r_shape(x - 9, y - 9, w + 18, h + 18, h / 2 + 9, 255, 255, 255, (Uint8)(255 * alpha), 5, 1, 1);
            Uint8 tc = (Uint8)(255 - 227 * g), tb = (Uint8)(255 - 225 * g);
            Uint8 ta = S.high_contrast ? (Uint8)(255 * alpha) : (Uint8)(255 * alpha * (TEXT_STATIC + (255 - TEXT_STATIC) * g) / 255);
            float gs = IN_GLYPH * sc, tx = x + IN_PAD * sc;
            r_image(cc_glyph(!strcmp(a->id, "com.webos.app.livetv") ? ICON_TV : ICON_INPUT, 0), tx, cy - gs / 2, gs, gs,
                    tc, tc, tb, ta, 0);
            tx += (IN_GLYPH + IN_GAP) * sc;
            input_texts(a);
            if (a->in_name) r_image(a->in_name, tx, cy - a->inh * sc / 2, a->inw * sc, a->inh * sc, tc, tc, tb, ta, 0);
            tx += (a->inw + 12) * sc;
            if (a->in_dev) { /* what's plugged in, quieter */
                Uint8 da = S.high_contrast ? ta : (Uint8)(255 * alpha * (TEXT_SECONDARY + (255 - TEXT_SECONDARY) * g * 0.6f) / 255);
                r_image(a->in_dev, tx, cy - a->idh * sc / 2, a->idw * sc, a->idh * sc, tc, tc, tb, da, 0);
                tx += (a->idw + 12) * sc;
            }
            if (a->active) { /* the input in front last */
                float d = IN_DOT * sc;
                r_shape(tx, cy - d / 2, d, d, d / 2, 52, 199, 89, (Uint8)(255 * alpha), 0, 1, 1);
            }
        }
    float x, y, w, h;
    int last = input_last_shown();
    if (backdrop || last < S.input_first) return;
    if (S.input_first > 0 && input_rect(S.input_first, &x, &y, &w, &h)) draw_more(x - 8, y + h / 2, 0, alpha);
    if (last < S.ninputs - 1 && input_rect(last, &x, &y, &w, &h)) draw_more(x + w + 8, y + h / 2, 1, alpha);
}

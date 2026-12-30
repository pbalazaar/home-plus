/* Home+ native: glyphs and text. See gfx.h. */
#include "gfx.h"

#include <fcntl.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#define STB_TRUETYPE_IMPLEMENTATION
#include "stb_truetype.h"

/* Signed distance from p to a rounded box with half-extents (bx, by) and corner radius rad. */
static float sd_round_box(float px, float py, float bx, float by, float rad)
{
    float qx = fabsf(px) - bx + rad, qy = fabsf(py) - by + rad;
    float ox = qx > 0 ? qx : 0, oy = qy > 0 ? qy : 0;
    float inside = qx > qy ? qx : qy;
    return sqrtf(ox * ox + oy * oy) + (inside < 0 ? inside : 0) - rad;
}

Tex *gfx_gradient(int vertical, float a0, float a1)
{
    enum { N = 256 };
    unsigned char px[N * 4];
    for (int i = 0; i < N; i++) {
        px[i * 4 + 0] = px[i * 4 + 1] = px[i * 4 + 2] = 0;
        float t = i / (float)(N - 1);
        t = t * t * (3 - 2 * t); /* smoothstep: no visible edge where it ends */
        px[i * 4 + 3] = (unsigned char)((a0 + (a1 - a0) * t) * 255.0f);
    }
    return vertical ? r_tex(px, 1, N) : r_tex(px, N, 1);
}

/* ------------------------------------------------------------------ icons */

/* Inside tests in a unit square centred on 0 (x, y in -0.5..0.5, y down). */
static int in_rrect(float x, float y, float cx, float cy, float hw, float hh, float r)
{
    return sd_round_box(x - cx, y - cy, hw, hh, r) <= 0;
}

static int in_ring_rrect(float x, float y, float cx, float cy, float hw, float hh, float r, float t)
{
    float d = sd_round_box(x - cx, y - cy, hw, hh, r);
    return d <= 0 && d > -t;
}

/* distance from (px, py) to the segment a-b */
static float sd_segment(float px, float py, float ax, float ay, float bx, float by)
{
    float pax = px - ax, pay = py - ay, bax = bx - ax, bay = by - ay;
    float h = (pax * bax + pay * bay) / (bax * bax + bay * bay);
    h = h < 0 ? 0 : h > 1 ? 1 : h;
    float dx = pax - bax * h, dy = pay - bay * h;
    return sqrtf(dx * dx + dy * dy);
}

static int icon_inside(int kind, float x, float y)
{
    const float T = 0.075f; /* stroke width */
    switch (kind) {
    case ICON_RECENTS:
        /* two stacked cards, the back one peeking out top-right */
        if (in_ring_rrect(x, y, -0.06f, 0.07f, 0.28f, 0.22f, 0.08f, T)) return 1;
        return in_ring_rrect(x, y, 0.06f, -0.07f, 0.28f, 0.22f, 0.08f, T) &&
               !in_rrect(x, y, -0.06f, 0.07f, 0.28f, 0.22f, 0.08f);
    case ICON_SETTINGS: {
        /* gear: 8 teeth around a ring with a hole */
        float rr = sqrtf(x * x + y * y), a = atan2f(y, x);
        float tooth = cosf(a * 8) > 0.25f ? 0.44f : 0.34f;
        return rr <= tooth && rr >= 0.14f;
    }
    case ICON_CHEVRON: /* tvOS's: a wide, shallow caret with round ends */
        return sd_segment(x, y, -0.42f, 0.08f, 0.0f, -0.08f) < 0.04f || sd_segment(x, y, 0.0f, -0.08f, 0.42f, 0.08f) < 0.04f;
    case ICON_CONTROLS: { /* Apple's Control Center glyph: two filled switches, knobs cut out, left and right */
        float py = y < 0 ? -0.15f : 0.15f, kx = y < 0 ? -0.2f : 0.2f;
        if (!in_rrect(x, y, 0, py, 0.34f, 0.12f, 0.12f)) return 0;
        return (x - kx) * (x - kx) + (y - py) * (y - py) > 0.085f * 0.085f;
    }
    case ICON_POWER: { /* a ring open at the top, and a bar into the gap */
        float rr = sqrtf(x * x + y * y), up = atan2f(x, -y);
        return (fabsf(rr - 0.31f) < T / 2 && fabsf(up) > 0.62f) || sd_segment(x, y, 0, -0.42f, 0, -0.06f) < T / 2;
    }
    case ICON_WIFI: { /* three arcs over a dot */
        float dy = y - 0.27f, rr = sqrtf(x * x + dy * dy), up = atan2f(x, -dy);
        if (rr < 0.06f) return 1;
        if (fabsf(up) > 0.78f) return 0;
        return fabsf(rr - 0.18f) < T / 2 || fabsf(rr - 0.33f) < T / 2 || fabsf(rr - 0.48f) < T / 2;
    }
    case ICON_SCREEN_OFF: /* a screen on a stand, struck through */
        if (in_ring_rrect(x, y, 0, -0.05f, 0.38f, 0.25f, 0.06f, T)) return sd_segment(x, y, -0.36f, -0.36f, 0.36f, 0.26f) > T * 1.4f;
        if (sd_segment(x, y, -0.13f, 0.32f, 0.13f, 0.32f) < T / 2) return 1;
        return sd_segment(x, y, -0.36f, -0.36f, 0.36f, 0.26f) < T / 2;
    case ICON_SOUND: { /* a speaker and two waves */
        if (x >= -0.36f && x <= -0.2f && fabsf(y) <= 0.11f) return 1;
        if (x >= -0.2f && x <= -0.02f && fabsf(y) <= 0.11f + (x + 0.2f) * 1.0f) return 1;
        float rr = sqrtf((x + 0.02f) * (x + 0.02f) + y * y), side = atan2f(y, x + 0.02f);
        return fabsf(side) < 0.8f && (fabsf(rr - 0.2f) < T / 2 || fabsf(rr - 0.36f) < T / 2);
    }
    case ICON_TIMER: { /* a stopwatch: a ring, a hand, a button on top */
        float dy = y - 0.05f, rr = sqrtf(x * x + dy * dy);
        if (fabsf(rr - 0.3f) < T / 2) return 1;
        if (sd_segment(x, y, 0, 0.05f, 0, -0.12f) < T / 2 || sd_segment(x, y, 0, 0.05f, 0.12f, 0.05f) < T / 2) return 1;
        return sd_segment(x, y, -0.09f, -0.38f, 0.09f, -0.38f) < T / 2 || sd_segment(x, y, 0, -0.38f, 0, -0.27f) < T / 2;
    }
    case ICON_INPUT: /* a screen with an arrow going in */
        if (in_ring_rrect(x, y, 0.1f, 0, 0.3f, 0.24f, 0.06f, T) && !(x < -0.1f && fabsf(y) < 0.12f)) return 1;
        return sd_segment(x, y, -0.44f, 0, 0.1f, 0) < T / 2 || sd_segment(x, y, 0.1f, 0, -0.03f, -0.13f) < T / 2 ||
               sd_segment(x, y, 0.1f, 0, -0.03f, 0.13f) < T / 2;
    case ICON_ETHERNET: /* a network socket: its outline, the latch on top, three pins */
        if (in_ring_rrect(x, y, 0, 0.04f, 0.36f, 0.28f, 0.06f, T)) return 1;
        if (x >= -0.13f && x <= 0.13f && y >= -0.24f && y <= -0.12f) return 1;
        return sd_segment(x, y, -0.13f, 0.02f, -0.13f, 0.16f) < T / 2 || sd_segment(x, y, 0, 0.02f, 0, 0.16f) < T / 2 ||
               sd_segment(x, y, 0.13f, 0.02f, 0.13f, 0.16f) < T / 2;
    case ICON_PICTURE: /* a photo: its frame, a mountain and the sun */
        if (in_ring_rrect(x, y, 0, 0, 0.4f, 0.3f, 0.07f, T)) return 1;
        if (!in_rrect(x, y, 0, 0, 0.4f - T, 0.3f - T, 0.02f)) return 0;
        if ((x - 0.15f) * (x - 0.15f) + (y + 0.1f) * (y + 0.1f) < 0.065f * 0.065f) return 1;
        return y > -0.04f + fabsf(x + 0.09f) * 0.95f && y < 0.24f;
    case ICON_EYE: { /* an eye: the lid's outline (where two circles overlap) and the pupil */
        const float R = 0.5f, C = 0.32f;
        float a = sqrtf(x * x + (y - C) * (y - C)), b = sqrtf(x * x + (y + C) * (y + C));
        if (x * x + y * y < 0.11f * 0.11f) return 1;
        return a < R && b < R && (a > R - T || b > R - T);
    }
    case ICON_SOUND_MODE: /* an equaliser: four bars of different heights */
        for (int k = 0; k < 4; k++) {
            static const float hgt[4] = { 0.18f, 0.36f, 0.26f, 0.12f };
            float bx = -0.27f + k * 0.18f;
            if (sd_segment(x, y, bx, 0.3f, bx, 0.3f - 2 * hgt[k]) < T / 2 + 0.01f) return 1;
        }
        return 0;
    case ICON_BRIGHTNESS: { /* the sun: a disc and eight rays */
        float rr = sqrtf(x * x + y * y), a = atan2f(y, x);
        if (rr < 0.17f) return 1;
        float ray = fmodf(a + 2 * (float)M_PI + (float)M_PI / 8, (float)M_PI / 4) - (float)M_PI / 8;
        return rr > 0.27f && rr < 0.42f && fabsf(ray) * rr < T / 2;
    }
    case ICON_ENERGY: { /* a leaf: two arcs meeting at its tip, and its vein */
        float a = sqrtf((x + 0.17f) * (x + 0.17f) + (y + 0.17f) * (y + 0.17f)), b = sqrtf((x - 0.17f) * (x - 0.17f) + (y - 0.17f) * (y - 0.17f));
        if (a < 0.42f && b < 0.42f) return a > 0.42f - T || b > 0.42f - T || fabsf(x + y) < T / 2;
        return sd_segment(x, y, -0.3f, 0.3f, -0.18f, 0.18f) < T / 2;
    }
    case ICON_GAME: /* a gamepad: its body, a cross on the left, two buttons on the right */
        if (!in_rrect(x, y, 0, 0.02f, 0.42f, 0.2f, 0.18f)) return 0;
        if ((fabsf(x + 0.2f) < 0.03f && fabsf(y - 0.02f) < 0.1f) || (fabsf(y - 0.02f) < 0.03f && fabsf(x + 0.2f) < 0.1f)) return 0;
        return (x - 0.17f) * (x - 0.17f) + (y + 0.03f) * (y + 0.03f) > 0.045f * 0.045f &&
               (x - 0.27f) * (x - 0.27f) + (y - 0.07f) * (y - 0.07f) > 0.045f * 0.045f;
    case ICON_HDR: { /* contrast: a ring, its right half filled */
        float rr = sqrtf(x * x + y * y);
        return fabsf(rr - 0.34f) < T / 2 || (rr < 0.34f && x > 0);
    }
    case ICON_AMBIENT: /* a screen glowing at its edges: the screen, and short rays around it */
        if (in_ring_rrect(x, y, 0, 0, 0.24f, 0.16f, 0.04f, T)) return 1;
        return sd_segment(x, y, -0.36f, -0.28f, -0.3f, -0.22f) < T / 2 || sd_segment(x, y, 0.36f, -0.28f, 0.3f, -0.22f) < T / 2 ||
               sd_segment(x, y, -0.36f, 0.28f, -0.3f, 0.22f) < T / 2 || sd_segment(x, y, 0.36f, 0.28f, 0.3f, 0.22f) < T / 2 ||
               sd_segment(x, y, -0.44f, 0, -0.34f, 0) < T / 2 || sd_segment(x, y, 0.44f, 0, 0.34f, 0) < T / 2 ||
               sd_segment(x, y, 0, -0.36f, 0, -0.26f) < T / 2 || sd_segment(x, y, 0, 0.36f, 0, 0.26f) < T / 2;
    case ICON_CAPTURE: /* a screen recording: the screen and a dot in it */
        if (in_ring_rrect(x, y, 0, -0.03f, 0.38f, 0.26f, 0.06f, T)) return 1;
        if (sd_segment(x, y, -0.13f, 0.34f, 0.13f, 0.34f) < T / 2) return 1;
        return x * x + (y + 0.03f) * (y + 0.03f) < 0.1f * 0.1f;
    case ICON_PLUS:
        return (fabsf(x) < T / 2 && fabsf(y) < 0.3f) || (fabsf(y) < T / 2 && fabsf(x) < 0.3f);
    case ICON_REMOTE: /* a remote, upright: its outline, the ring of arrows and two buttons below */
        if (in_ring_rrect(x, y, 0, 0, 0.17f, 0.44f, 0.13f, T)) return 1;
        if (fabsf(sqrtf(x * x + (y + 0.2f) * (y + 0.2f)) - 0.075f) < T / 2) return 1;
        return x * x + (y - 0.08f) * (y - 0.08f) < 0.04f * 0.04f || x * x + (y - 0.22f) * (y - 0.22f) < 0.04f * 0.04f;
    case ICON_TILES: /* four app tiles */
        return in_rrect(x, y, -0.19f, -0.19f, 0.15f, 0.15f, 0.06f) || in_rrect(x, y, 0.19f, -0.19f, 0.15f, 0.15f, 0.06f) ||
               in_rrect(x, y, -0.19f, 0.19f, 0.15f, 0.15f, 0.06f) || in_rrect(x, y, 0.19f, 0.19f, 0.15f, 0.15f, 0.06f);
    case ICON_PERSON: { /* a head over shoulders */
        if (x * x + (y + 0.17f) * (y + 0.17f) < 0.15f * 0.15f) return 1;
        float d = sqrtf(x * x + (y - 0.4f) * (y - 0.4f));
        return y < 0.4f && d < 0.36f && d > 0;
    }
    case ICON_INFO: { /* an i in a ring */
        float rr = sqrtf(x * x + y * y);
        if (fabsf(rr - 0.42f) < T / 2) return 1;
        if (x * x + (y + 0.18f) * (y + 0.18f) < 0.055f * 0.055f) return 1;
        return sd_segment(x, y, 0, -0.04f, 0, 0.22f) < T / 2 + 0.005f;
    }
    case ICON_TV: /* a screen on a stand */
        if (in_ring_rrect(x, y, 0, -0.05f, 0.4f, 0.26f, 0.06f, T)) return 1;
        return sd_segment(x, y, -0.15f, 0.34f, 0.15f, 0.34f) < T / 2 || sd_segment(x, y, 0, 0.21f, 0, 0.34f) < T / 2;
    case ICON_ACCESS: { /* the accessibility figure in a ring */
        float rr = sqrtf(x * x + y * y);
        if (fabsf(rr - 0.42f) < T / 2) return 1;
        if (x * x + (y + 0.2f) * (y + 0.2f) < 0.065f * 0.065f) return 1;
        return sd_segment(x, y, -0.22f, -0.07f, 0.22f, -0.07f) < T / 2 || sd_segment(x, y, 0, -0.07f, 0, 0.08f) < T / 2 ||
               sd_segment(x, y, 0, 0.08f, -0.11f, 0.27f) < T / 2 || sd_segment(x, y, 0, 0.08f, 0.11f, 0.27f) < T / 2;
    }
    case ICON_HOME: { /* a crisp house with pitched roof and doorway cutout */
        if (sd_segment(x, y, -0.40f, -0.02f, 0.0f, -0.38f) < T * 0.58f ||
            sd_segment(x, y, 0.0f, -0.38f, 0.40f, -0.02f) < T * 0.58f) return 1;
        if (y >= -0.04f && y <= 0.36f && fabsf(x) <= 0.29f && y >= fabsf(x) * 0.9f - 0.36f) {
            if (fabsf(x) < 0.095f && y > 0.11f) return 0; /* doorway */
            return 1;
        }
        return 0;
    }
    case ICON_SLIDERS: { /* three horizontal rails with circular knobs */
        static const float ys[3] = { -0.26f, 0.0f, 0.26f };
        static const float ks[3] = { -0.16f, 0.18f, -0.06f };
        for (int k = 0; k < 3; k++) {
            float dx = x - ks[k], dy = y - ys[k], r = sqrtf(dx * dx + dy * dy);
            if (r < 0.095f) return 1;
            if (r > 0.125f && sd_segment(x, y, -0.38f, ys[k], 0.38f, ys[k]) < T * 0.45f) return 1;
        }
        return 0;
    }
    case ICON_TEXT: { /* Aa: tall A on left, smaller a on right */
        if (sd_segment(x, y, -0.40f, 0.28f, -0.18f, -0.30f) < T * 0.48f ||
            sd_segment(x, y, -0.18f, -0.30f, 0.04f, 0.28f) < T * 0.48f ||
            sd_segment(x, y, -0.31f, 0.08f, -0.05f, 0.08f) < T * 0.45f) return 1;
        /* lowercase a: right stem tangent to both the top arch and lower bowl */
        if (sd_segment(x, y, 0.38f, -0.01f, 0.38f, 0.28f) < T * 0.46f) return 1;
        float bx = x - 0.25f, by = y - 0.16f, br = sqrtf(bx * bx + by * by);
        if (fabsf(br - 0.13f) < T * 0.46f && x <= 0.38f) return 1;
        float tx = x - 0.25f, ty = y + 0.01f, tr = sqrtf(tx * tx + ty * ty);
        if (fabsf(tr - 0.13f) < T * 0.46f && y <= -0.01f && (x >= 0.25f || y <= -0.07f)) return 1;
        return sd_segment(x, y, 0.137f, -0.075f, 0.137f, -0.075f) < T * 0.46f;
    }
    case ICON_FOCUS: { /* four rounded corner brackets framing a center dot */
        if (x * x + y * y < 0.09f * 0.09f) return 1;
        if (!in_ring_rrect(x, y, 0, 0, 0.38f, 0.32f, 0.12f, T)) return 0;
        return fabsf(x) > 0.14f && fabsf(y) > 0.10f;
    }
    case ICON_STILL: { /* two pause bars inside a soft ring (reduce motion) */
        float rr = sqrtf(x * x + y * y);
        if (fabsf(rr - 0.40f) < T * 0.48f) return 1;
        return sd_segment(x, y, -0.11f, -0.15f, -0.11f, 0.15f) < T * 0.50f ||
               sd_segment(x, y, 0.11f, -0.15f, 0.11f, 0.15f) < T * 0.50f;
    }
    case ICON_HAND: { /* raised hand: palm, four fingers and thumb */
        if (in_rrect(x, y, 0.01f, 0.15f, 0.22f, 0.20f, 0.14f)) return 1;
        if (sd_segment(x, y, -0.16f, 0.06f, -0.16f, -0.22f) < 0.048f ||
            sd_segment(x, y, -0.05f, 0.02f, -0.05f, -0.34f) < 0.048f ||
            sd_segment(x, y, 0.06f, 0.02f, 0.06f, -0.32f) < 0.048f ||
            sd_segment(x, y, 0.17f, 0.06f, 0.17f, -0.22f) < 0.048f) return 1;
        return sd_segment(x, y, -0.18f, 0.22f, -0.33f, 0.05f) < 0.052f;
    }
    case ICON_BACK: { /* curved return arrow: left arrowhead on top, semicircular right bend, lower return */
        if (sd_segment(x, y, -0.34f, -0.14f, 0.12f, -0.14f) < T * 0.5f ||
            sd_segment(x, y, -0.34f, -0.14f, -0.16f, -0.30f) < T * 0.5f ||
            sd_segment(x, y, -0.34f, -0.14f, -0.16f, 0.02f) < T * 0.5f ||
            sd_segment(x, y, -0.24f, 0.26f, 0.12f, 0.26f) < T * 0.5f) return 1;
        float dx = x - 0.12f, dy = y - 0.06f, rr = sqrtf(dx * dx + dy * dy);
        return x >= 0.12f && fabsf(rr - 0.20f) < T * 0.5f;
    }
    case ICON_GLOBE: { /* globe: outer ring, equator, vertical meridian, and two latitude/longitude curves */
        float rr = sqrtf(x * x + y * y);
        if (rr > 0.42f + T * 0.45f) return 0;
        if (fabsf(rr - 0.40f) < T * 0.45f) return 1;
        if (fabsf(y) < T * 0.40f || fabsf(x) < T * 0.40f) return 1;
        float el = sqrtf((x * 1.95f) * (x * 1.95f) + y * y);
        return fabsf(el - 0.40f) < T * 0.55f || fabsf(fabsf(y) - 0.20f) < T * 0.38f;
    }
    }
    return 0;
}

/* A pixel is as strong as the share of its 4 x 4 points that are inside. Most have no edge near them: one whose middle
 * is like the middles of all the pixels around it is taken as all in or all out, and its points aren't asked. That's a
 * quarter of the work, and wrong only at a tip or a notch smaller than a pixel (three pixels of one glyph at most:
 * test/gfx_test.c holds every glyph to asking them all). */
Tex *gfx_icon(int kind, int size)
{
    enum { SS = 4 };
    unsigned char *px = malloc((size_t)size * size * 2);
    if (!px) return NULL;
    unsigned char *mid = px + (size_t)size * size;
    for (int y = 0; y < size; y++)
        for (int x = 0; x < size; x++) mid[y * size + x] = (unsigned char)icon_inside(kind, (x + 0.5f) / size - 0.5f, (y + 0.5f) / size - 0.5f);
    for (int y = 0; y < size; y++) {
        for (int x = 0; x < size; x++) {
            int in = mid[y * size + x], edge = 0;
            for (int ny = y > 0 ? y - 1 : 0; ny <= y + 1 && ny < size; ny++)
                for (int nx = x > 0 ? x - 1 : 0; nx <= x + 1 && nx < size; nx++) edge |= mid[ny * size + nx] != in;
            int n = in ? SS * SS : 0;
            if (edge) {
                n = 0;
                for (int sy = 0; sy < SS; sy++)
                    for (int sx = 0; sx < SS; sx++)
                        n += icon_inside(kind, (x + (sx + 0.5f) / SS) / size - 0.5f, (y + (sy + 0.5f) / SS) / size - 0.5f);
            }
            px[y * size + x] = (unsigned char)(255 * n / (SS * SS));
        }
    }
    Tex *t = r_tex_alpha(px, size, size);
    free(px);
    return t;
}

/* ------------------------------------------------------------------ text */

struct Font {
    unsigned char *data; /* the font file, mapped read-only: pages load as glyphs need them */
    size_t size;
    stbtt_fontinfo info;
    char name[48]; /* its file's, for the list of where texts are drawn (note_place) */
};

Font *font_load(const char *path)
{
    int fd = open(path, O_RDONLY);
    if (fd < 0) return NULL;
    struct stat st;
    void *map = fstat(fd, &st) == 0 && st.st_size > 0 ? mmap(NULL, (size_t)st.st_size, PROT_READ, MAP_PRIVATE, fd, 0) : MAP_FAILED;
    close(fd);
    if (map == MAP_FAILED) return NULL;
    Font *f = calloc(1, sizeof *f);
    int off = f ? stbtt_GetFontOffsetForIndex(map, 0) : -1;
    if (!f || off < 0 || !stbtt_InitFont(&f->info, map, off)) {
        munmap(map, (size_t)st.st_size);
        free(f);
        return NULL;
    }
    f->data = map;
    f->size = (size_t)st.st_size;
    const char *slash = strrchr(path, '/');
    snprintf(f->name, sizeof f->name, "%s", slash ? slash + 1 : path);
    return f;
}

static void kept_forget(const Font *f); /* the texts kept, of one font or (NULL) all */

void font_free(Font *f)
{
    if (!f) return;
    kept_forget(f);
    munmap(f->data, f->size);
    free(f);
}

/* System fonts for what Inter lacks, mapped when a title first needs one. On the
 * TV they're LG's own; on a Linux desktop, common ones. SC and TC groups swap
 * order via font_prefer_tc() so zh-Hans and zh-Hant pick their own glyph forms. */
static const char *const FALLBACK_HEAD[] = {
    "/usr/share/fonts/LG_Smart_UI_AR_HE_TH-SemiBold.ttf", /* Arabic, Hebrew, Thai */
};
static const char *const FALLBACK_SC[] = {
    "/usr/share/fonts/LG_Smart_UI_SC.ttf",
    "/usr/share/fonts/LG_Smart_UI_SC-SemiBold.ttf",
    "/usr/share/fonts/LG_Smart_UI_SC-Regular.ttf",
    "/usr/share/fonts/NotoSansSC-Medium.otf",
    "/usr/share/fonts/NotoSansSC-Regular.ttf",
};
static const char *const FALLBACK_TC[] = {
    "/usr/share/fonts/LG_Smart_UI_TC.ttf",
    "/usr/share/fonts/LG_Smart_UI_TC-SemiBold.ttf",
    "/usr/share/fonts/LG_Smart_UI_TC-Regular.ttf",
    "/usr/share/fonts/NotoSansTC-Medium.otf",
    "/usr/share/fonts/NotoSansTC-Regular.ttf",
};
static const char *const FALLBACK_TAIL[] = {
    "/usr/share/fonts/LG_Smart_UI_JP.ttf",
    "/usr/share/fonts/NanumGothic-Bold.ttf",
    "/usr/share/fonts/NotoSansCJK-Medium.ttc",
    "/usr/share/fonts/NotoSansCJK-Regular.ttc",
    "/usr/share/fonts/DroidSansFallback.ttf",             /* Chinese, Japanese, Korean */
    "/usr/share/fonts/LG_Smart_UI_Devanagari.ttf",
    "/usr/share/fonts/NotoEmoji-Regular.ttf",
    "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf",
    "/usr/share/fonts/truetype/droid/DroidSansFallbackFull.ttf",
    "/usr/share/fonts/opentype/noto/NotoSansCJK-Regular.ttc",
    "/usr/share/fonts/truetype/noto/NotoSansCJK-Regular.ttc",
};
static Font *fb_head[sizeof FALLBACK_HEAD / sizeof *FALLBACK_HEAD];
static Font *fb_sc[sizeof FALLBACK_SC / sizeof *FALLBACK_SC];
static Font *fb_tc[sizeof FALLBACK_TC / sizeof *FALLBACK_TC];
static Font *fb_tail[sizeof FALLBACK_TAIL / sizeof *FALLBACK_TAIL];
static int fallback_tc;

void font_prefer_tc(int prefer_tc)
{
    if (fallback_tc != !!prefer_tc) kept_forget(NULL); /* (their Chinese is in the other's forms) */
    fallback_tc = !!prefer_tc;
}

static void fallback_load(const char *const *paths, Font **fonts, size_t n)
{
    for (size_t i = 0; i < n; i++) fonts[i] = font_load(paths[i]);
}

static Font *fallback_find(Font **fonts, size_t n, int c, int *glyph)
{
    for (size_t i = 0; i < n; i++) {
        int g = fonts[i] ? stbtt_FindGlyphIndex(&fonts[i]->info, c) : 0;
        if (g) {
            *glyph = g;
            return fonts[i];
        }
    }
    return NULL;
}

/* The font that draws codepoint c, and its glyph: f, else the first fallback that has it. */
static Font *font_for(Font *f, int c, int *glyph)
{
    static int loaded;
    *glyph = stbtt_FindGlyphIndex(&f->info, c);
    if (*glyph) return f;
    if (!loaded) {
        loaded = 1;
        fallback_load(FALLBACK_HEAD, fb_head, sizeof fb_head / sizeof *fb_head);
        fallback_load(FALLBACK_SC, fb_sc, sizeof fb_sc / sizeof *fb_sc);
        fallback_load(FALLBACK_TC, fb_tc, sizeof fb_tc / sizeof *fb_tc);
        fallback_load(FALLBACK_TAIL, fb_tail, sizeof fb_tail / sizeof *fb_tail);
    }
    Font *hit = fallback_find(fb_head, sizeof fb_head / sizeof *fb_head, c, glyph);
    if (!hit) hit = fallback_tc
        ? fallback_find(fb_tc, sizeof fb_tc / sizeof *fb_tc, c, glyph)
        : fallback_find(fb_sc, sizeof fb_sc / sizeof *fb_sc, c, glyph);
    if (!hit) hit = fallback_tc
        ? fallback_find(fb_sc, sizeof fb_sc / sizeof *fb_sc, c, glyph)
        : fallback_find(fb_tc, sizeof fb_tc / sizeof *fb_tc, c, glyph);
    if (!hit) hit = fallback_find(fb_tail, sizeof fb_tail / sizeof *fb_tail, c, glyph);
    return hit ? hit : f; /* else: its missing-glyph box */
}

/* Decodes one UTF-8 codepoint; advances *s. Invalid bytes map to '?'. */
static int utf8_next(const char **s)
{
    const unsigned char *p = (const unsigned char *)*s;
    int c = p[0], n = 0;
    if (c < 0x80) n = 0;
    else if ((c & 0xE0) == 0xC0) { c &= 0x1F; n = 1; }
    else if ((c & 0xF0) == 0xE0) { c &= 0x0F; n = 2; }
    else if ((c & 0xF8) == 0xF0) { c &= 0x07; n = 3; }
    else { (*s)++; return '?'; }
    for (int i = 1; i <= n; i++) {
        if ((p[i] & 0xC0) != 0x80) { *s += i; return '?'; }
        c = (c << 6) | (p[i] & 0x3F);
    }
    *s += n + 1;
    return c;
}

/* control and zero-width formatting characters: joiners, bidi marks, variation selectors */
static int ignorable(int c)
{
    return c < 0x20 || (c >= 0x200B && c <= 0x200F) || (c >= 0x202A && c <= 0x202E) || (c >= 0x2060 && c <= 0x206F) ||
           (c >= 0xFE00 && c <= 0xFE0F) || c == 0xFEFF;
}

/* ---- Arabic: each letter takes the form that joins its neighbours (U+FE70..FEFF) */

/* first presentation form (isolated) of U+0621..064A; 0 = none */
static const unsigned short AR_BASE[] = {
    0xFE80, 0xFE81, 0xFE83, 0xFE85, 0xFE87, 0xFE89, 0xFE8D, 0xFE8F, 0xFE93, 0xFE95, 0xFE99, 0xFE9D, 0xFEA1, 0xFEA5,
    0xFEA9, 0xFEAB, 0xFEAD, 0xFEAF, 0xFEB1, 0xFEB5, 0xFEB9, 0xFEBD, 0xFEC1, 0xFEC5, 0xFEC9, 0xFECD,
    0, 0, 0, 0, 0, 0, /* 063B..0640 */
    0xFED1, 0xFED5, 0xFED9, 0xFEDD, 0xFEE1, 0xFEE5, 0xFEE9, 0xFEED, 0xFEEF, 0xFEF1,
};

/* joining type: 'D' joins both sides, 'R' only the letter before it, 'U' neither,
 * 'T' marks (skipped when looking for neighbours), 0 not Arabic */
static int ar_type(int c)
{
    if ((c >= 0x064B && c <= 0x065F) || c == 0x0670) return 'T';
    if (c == 0x0640) return 'D'; /* tatweel */
    if (c < 0x0621 || c > 0x064A) return 0;
    switch (c) {
    case 0x0621: return 'U';
    case 0x0622: case 0x0623: case 0x0624: case 0x0625: case 0x0627: case 0x0629:
    case 0x062F: case 0x0630: case 0x0631: case 0x0632: case 0x0648: case 0x0649: return 'R';
    }
    return AR_BASE[c - 0x0621] ? 'D' : 0;
}

static int shape_arabic(const int *in, int n, int *out)
{
    int m = 0;
    for (int i = 0; i < n; i++) {
        int c = in[i], t = ar_type(c);
        if (t != 'D' && t != 'R' && t != 'U') {
            out[m++] = c;
            continue;
        }
        int p = i - 1, q = i + 1;
        while (p >= 0 && ar_type(in[p]) == 'T') p--;
        while (q < n && ar_type(in[q]) == 'T') q++;
        int tq = q < n ? ar_type(in[q]) : 0;
        int join_prev = t != 'U' && p >= 0 && ar_type(in[p]) == 'D';
        int join_next = t == 'D' && (tq == 'D' || tq == 'R');
        if (c == 0x0644 && (tq == 'R') && (in[q] == 0x0622 || in[q] == 0x0623 || in[q] == 0x0625 || in[q] == 0x0627)) {
            /* lam + alef are one ligature */
            out[m++] = (in[q] == 0x0622 ? 0xFEF5 : in[q] == 0x0623 ? 0xFEF7 : in[q] == 0x0625 ? 0xFEF9 : 0xFEFB) + join_prev;
            for (int k = i + 1; k < q; k++) out[m++] = in[k];
            i = q;
            continue;
        }
        int base = c == 0x0640 ? 0 : AR_BASE[c - 0x0621];
        out[m++] = base ? base + (join_prev && join_next ? 3 : join_prev ? 1 : join_next ? 2 : 0) : c;
    }
    return m;
}

/* ---- Devanagari: the i-matra (ि) is typed after its consonant but drawn before it */

static int deva_consonant(int c) { return (c >= 0x0915 && c <= 0x0939) || (c >= 0x0958 && c <= 0x095F); }

static void order_devanagari(int *c, int n)
{
    for (int i = 1; i < n; i++) {
        if (c[i] != 0x093F) continue;
        int s = i - 1;
        if (s > 0 && c[s] == 0x093C) s--; /* nukta */
        while (s >= 2 && c[s - 1] == 0x094D && deva_consonant(c[s - 2])) s -= 2; /* conjunct */
        if (!deva_consonant(c[s])) continue;
        memmove(&c[s + 1], &c[s], (size_t)(i - s) * sizeof *c);
        c[s] = 0x093F;
    }
}

/* ---- right-to-left: lines are drawn left to right, so Hebrew and Arabic runs are
 * reversed (numbers inside them keep their order). A line that starts with
 * right-to-left text is laid out right to left as a whole, Latin words in it kept
 * as they are; its ellipsis then sits on the left. No full Unicode bidi. */

static int is_rtl(int c) { return (c >= 0x0590 && c <= 0x08FF) || (c >= 0xFB1D && c <= 0xFDFF) || (c >= 0xFE70 && c <= 0xFEFF); }
static int is_digit(int c) { return c >= '0' && c <= '9'; }
static int is_neutral(int c)
{
    return (c < 0x80 && !((c | 0x20) >= 'a' && (c | 0x20) <= 'z')) || (c >= 0xA0 && c <= 0xBF) ||
           (c >= 0x2000 && c <= 0x206F) || (c >= 0x3000 && c <= 0x303F);
}

static void reverse(int *a, int n)
{
    for (int i = 0, j = n - 1; i < j; i++, j--) {
        int t = a[i];
        a[i] = a[j];
        a[j] = t;
    }
}

/* reverses each run of characters matching want, with the neutrals inside it;
 * keep_numbers: numbers inside a run still read left to right. Returns 1 when any run was reversed. */
static int reverse_runs(int *c, int n, int (*want)(int), int keep_numbers)
{
    int changed = 0;
    for (int i = 0; i < n; i++) {
        if (!want(c[i])) continue;
        int end = i;
        for (int j = i + 1; j < n && (want(c[j]) || is_neutral(c[j])); j++)
            if (want(c[j])) end = j;
        if (end > i) {
            reverse(c + i, end - i + 1);
            changed = 1;
        }
        for (int k = i; keep_numbers && k <= end; k++) {
            int e = k;
            while (e <= end && is_digit(c[e])) e++;
            if (e - k > 1) reverse(c + k, e - k);
            if (e > k) k = e - 1;
        }
        i = end;
    }
    return changed;
}

static int is_ltr_word(int c) { return !is_rtl(c) && (!is_neutral(c) || is_digit(c)); }

static int visual_order(int *c, int n)
{
    int first = 0; /* the line's direction: its first strong character */
    for (int i = 0; i < n && !first; i++)
        if (is_rtl(c[i])) first = 'R';
        else if (!is_neutral(c[i])) first = 'L';
    if (first != 'R') return reverse_runs(c, n, is_rtl, 1);
    reverse(c, n);
    reverse_runs(c, n, is_ltr_word, 0); /* Latin words and numbers read left to right */
    return 1;
}

/* ---- layout */

#define MAX_CPS 512

typedef struct {
    Font *f;
    int g;
    float scale;
} Glyph;

/* Picks each character's font and fills pos[0..n] with pen positions (pos[n] = width). */
static float layout_line(Font *f, float px, const int *cps, int n, Glyph *gl, float *pos)
{
    float pen = 0, base_scale = stbtt_ScaleForMappingEmToPixels(&f->info, px);
    for (int i = 0; i < n; i++) {
        gl[i].f = font_for(f, cps[i], &gl[i].g);
        gl[i].scale = gl[i].f == f ? base_scale : stbtt_ScaleForMappingEmToPixels(&gl[i].f->info, px);
    }
    for (int i = 0; i < n; i++) {
        int adv, lsb;
        pos[i] = pen;
        stbtt_GetGlyphHMetrics(&gl[i].f->info, gl[i].g, &adv, &lsb);
        pen += adv * gl[i].scale;
        if (i + 1 < n && gl[i + 1].f == gl[i].f) pen += gl[i].scale * stbtt_GetGlyphKernAdvance(&gl[i].f->info, gl[i].g, gl[i + 1].g);
    }
    pos[n] = pen;
    return pen;
}

/* typed text -> what is drawn: Arabic joined, Devanagari reordered */
static int shape(const int *in, int n, int *out)
{
    int m = shape_arabic(in, n, out);
    order_devanagari(out, m);
    return m;
}

/* Match text_render's shaping and line-box width without making a texture. */
int text_width(Font *f, float px, const char *utf8)
{
    if (!f || !utf8 || !*utf8) return 0;
    int src[MAX_CPS + 1], cps[MAX_CPS + 1], n = 0;
    Glyph gl[MAX_CPS + 1];
    float pos[MAX_CPS + 2];
    for (const char *s = utf8; *s && n < MAX_CPS;) {
        int c = utf8_next(&s);
        if (!ignorable(c)) src[n++] = c;
    }
    if (!n) return 0;
    int m = shape(src, n, cps);
    return (int)ceilf(layout_line(f, px, cps, m, gl, pos)) + 4;
}

/* ---- lines: a text too long for one is broken between words, or in Chinese and Japanese (written without spaces)
 * between two characters, but never before closing punctuation nor after opening (a line doesn't start with "。") */

static int in_list(int c, const int *list)
{
    for (; *list; list++)
        if (*list == c) return 1;
    return 0;
}

/* Chinese and Japanese: their punctuation and symbols, kana, ideographs, and full-width forms */
static int cjk(int c)
{
    return (c >= 0x2E80 && c <= 0x9FFF) || (c >= 0xF900 && c <= 0xFAFF) || (c >= 0xFE30 && c <= 0xFE4F) ||
           (c >= 0xFF00 && c <= 0xFFEF) || (c >= 0x20000 && c <= 0x3FFFF);
}

static const int CLOSING[] = { ',', '.', ';', ':', '!', '?', ')', ']', '}', '%', 0x2019, 0x201D, 0x2026, 0x00BB, 0x203A,
    0x3001, 0x3002, 0x3009, 0x300B, 0x300D, 0x300F, 0x3011, 0x3015, 0x3017, 0x30FB, 0x30FC, 0xFF01, 0xFF09, 0xFF0C, 0xFF0E,
    0xFF1A, 0xFF1B, 0xFF1F, 0xFF3D, 0xFF5D, 0 };
static const int OPENING[] = { '(', '[', '{', 0x2018, 0x201C, 0x00AB, 0x2039, 0x3008, 0x300A, 0x300C, 0x300E, 0x3010, 0x3014,
    0x3016, 0xFF08, 0xFF3B, 0xFF5B, 0 };

/* a line may end between a and b (two characters, a first) */
static int may_break(int a, int b)
{
    if (b == ' ') return a != ' '; /* (before a space: the next line starts after it) */
    return a != ' ' && (cjk(a) || cjk(b)) && !in_list(b, CLOSING) && !in_list(a, OPENING);
}

/* the line from..end (end - from bytes, under cap), with an ellipsis if more of the text is left */
static void line_of(const char *from, const char *end, char *line, size_t cap, int more)
{
    size_t n = (size_t)(end - from);
    memcpy(line, from, n);
    line[n] = 0;
    if (more && n + 4 <= cap) memcpy(line + n, "\xE2\x80\xA6", 4);
}

const char *text_wrap(Font *f, float px, int w, const char *from, char *line, size_t cap, int last)
{
    if (!cap) return from;
    if (cap <= 4) {
        line[0] = 0;
        return from;
    }
    while (*from == ' ') from++;
    const char *best = NULL, *first = NULL;
    int prev = 0;
    for (const char *p = from;;) {
        const char *q = p;
        int c = *p ? utf8_next(&q) : 0;
        if (p > from && (!c || may_break(prev, c))) { /* a place this line may end */
            const char *next = p;
            while (*next == ' ') next++;
            if ((size_t)(p - from) > cap - 4) break; /* (room for an ellipsis) */
            line_of(from, p, line, cap, last && *next);
            if (!first) first = p;
            if (text_width(f, px, line) > w) break;
            best = p;
            if (!*next) break;
        }
        if (!c) break;
        prev = c;
        p = q;
    }
    if (!best) best = first ? first : from + strlen(from); /* a single word may need text_render's own ellipsis */
    if ((size_t)(best - from) > cap - 4) { /* (cut between two characters) */
        best = from + cap - 4;
        while (best > from && ((unsigned char)*best & 0xC0) == 0x80) best--;
    }
    const char *next = best;
    while (*next == ' ') next++;
    line_of(from, best, line, cap, last && *next);
    return next;
}

/* The preview's list of where texts are drawn (HOMEPLUS_TEXT_PLACES names its file; on the TV nothing does):
 * a line for each text drawn with a limit, with its font, size and limit (or widthxlines for a wrapped block),
 * and whether it had to be cut. tools/locales.mjs keeps those that are Home+'s own, so a translation can be
 * measured where it'll be drawn. */
static int note_held;
void text_note_hold(int on) { note_held = on; }

static void note_place(const Font *f, float px, int max_w, int max_lines, int cut, const char *utf8)
{
    static char file[512];
    static int asked;
    if (!asked) {
        asked = 1;
        const char *named = getenv("HOMEPLUS_TEXT_PLACES");
        if (named) snprintf(file, sizeof file, "%s", named);
    }
    FILE *out = *file ? fopen(file, "a") : NULL;
    if (!out) return;
    if (max_lines > 0) fprintf(out, "%s\t%g\t%dx%d\t%d\t", f->name, px, max_w, max_lines, cut);
    else fprintf(out, "%s\t%g\t%d\t%d\t", f->name, px, max_w, cut);
    for (const char *s = utf8; *s; s++) {
        if (*s == '\n' || *s == '\t' || *s == '\\') fprintf(out, "\\%c", *s == '\n' ? 'n' : *s == '\t' ? 't' : '\\');
        else fputc(*s, out);
    }
    fputc('\n', out);
    fclose(out);
}

void text_note_wrap(const Font *f, float px, int max_w, int max_lines, int cut, const char *utf8)
{
    if (f && utf8 && *utf8 && max_w > 0 && max_lines > 0) note_place(f, px, max_w, max_lines, cut, utf8);
}

/* Only for labels that can shrink in their box. Check translations against
 * the smallest allowed size, independent of how much space English needs. */
Tex *text_fit(Font *f, int px, int minimum, const char *s, int limit, int *w, int *h)
{
    int width = text_width(f, px, s);
    while (px > minimum && width > limit - 6) {
        int next = px * (limit - 6) / width;
        px = next < minimum ? minimum : next;
        width = text_width(f, px, s);
    }
    if (!note_held && f && s && *s) note_place(f, minimum, limit, 0, width > limit, s);
    int held = note_held;
    note_held = 1;
    Tex *t = text_render(f, px, s, limit, w, h);
    note_held = held;
    return t;
}

/* ---- texts kept (text_render): the main thread's */

enum { KEPT_TEXTS = 512, KEPT_BYTES = 2 << 20 }; /* at most so many, and those nobody shows hold so much */

typedef struct {
    Uint32 hash;
    const Font *f;
    float px;
    int max_w, cut; /* (cut: it didn't fit, for note_place) */
    char *words;
    Tex *tex;      /* (its own share of it: tex->shared is how many show it) */
    unsigned used; /* when it was last asked for */
} Kept;

static struct {
    Kept t[KEPT_TEXTS];
    int n;
    unsigned clock;
} K;

static void kept_drop(int i)
{
    r_tex_free(&K.t[i].tex);
    free(K.t[i].words);
    K.t[i] = K.t[--K.n];
}

/* Of those nobody shows, the last used ones stay, as many as hold `most` bytes, and with them all at most `count`. */
static void kept_trim(size_t most, int count)
{
    size_t idle = 0;
    for (int i = 0; i < K.n; i++)
        if (!K.t[i].tex->shared) idle += (size_t)K.t[i].tex->w * K.t[i].tex->h;
    while (idle > most || K.n > count) {
        int old = -1;
        for (int i = 0; i < K.n; i++)
            if (!K.t[i].tex->shared && (old < 0 || (int)(K.t[i].used - K.t[old].used) < 0)) old = i;
        if (old < 0) return;
        idle -= (size_t)K.t[old].tex->w * K.t[old].tex->h;
        kept_drop(old);
    }
}

void text_forget(void) { kept_trim(0, KEPT_TEXTS); }

static void kept_forget(const Font *f)
{
    for (int i = K.n; i-- > 0;)
        if (!f || K.t[i].f == f) kept_drop(i); /* (one on show stays its owners') */
}

static Uint32 words_hash(const char *s)
{
    Uint32 h = 2166136261u;
    for (; *s; s++) h = (h ^ (unsigned char)*s) * 16777619u;
    return h;
}

static Tex *render_words(Font *f, float px, const char *utf8, int max_w, int *was_cut);

Tex *text_render(Font *f, float px, const char *utf8, int max_w, int *out_w, int *out_h)
{
    if (!f || !utf8 || !*utf8) return NULL;
    Uint32 hash = words_hash(utf8);
    Tex *t = NULL;
    int cut = 0;
    for (int i = 0; i < K.n && !t; i++) {
        Kept *k = &K.t[i];
        if (k->hash != hash || k->f != f || k->px != px || k->max_w != max_w || strcmp(k->words, utf8)) continue;
        k->used = ++K.clock;
        cut = k->cut;
        t = r_tex_share(k->tex);
    }
    if (!t) {
        t = render_words(f, px, utf8, max_w, &cut);
        if (!t) return NULL;
        kept_trim(KEPT_BYTES, KEPT_TEXTS - 1);
        char *words = K.n < KEPT_TEXTS ? strdup(utf8) : NULL;
        if (words) K.t[K.n++] = (Kept){ hash, f, px, max_w, cut, words, r_tex_share(t), ++K.clock };
    }
    if (max_w > 0 && !note_held) note_place(f, px, max_w, 0, cut, utf8);
    if (out_w) *out_w = t->w;
    if (out_h) *out_h = t->h;
    return t;
}

/* How far down a line's box its letters stand (the box fits every font used) */
static int line_box(Font *f, float px, const Glyph *gl, int m, int *h)
{
    int asc, desc, gap;
    stbtt_GetFontVMetrics(&f->info, &asc, &desc, &gap);
    float scale = stbtt_ScaleForMappingEmToPixels(&f->info, px), top = asc * scale, bottom = desc * scale;
    for (int i = 0; i < m; i++) {
        if (gl[i].f == f) continue;
        stbtt_GetFontVMetrics(&gl[i].f->info, &asc, &desc, &gap);
        top = fmaxf(top, asc * gl[i].scale);
        bottom = fminf(bottom, desc * gl[i].scale);
    }
    *h = (int)ceilf(top - bottom) + 4;
    return (int)roundf(top) + 2;
}

/* The middle of one letter in its texture (text_render's), to put it in the middle of something: across, what's drawn of it;
 * down, the font's capitals, so that an accent or a tail doesn't move it */
void text_middle(Font *f, float px, const char *letter, float *x, float *y)
{
    Glyph gl[1];
    float pos[2];
    const char *s = letter;
    int c = f && *letter ? utf8_next(&s) : 0, h, x0 = 0, y0 = 0, x1 = 0, y1 = 0, cap = 0;
    *x = *y = 0;
    if (!c) return;
    layout_line(f, px, &c, 1, gl, pos);
    stbtt_GetGlyphBox(&gl[0].f->info, gl[0].g, &x0, &y0, &x1, &y1);
    *x = pos[0] + 1 + (x0 + x1) / 2.0f * gl[0].scale;
    if (gl[0].f == f) y0 = 0, stbtt_GetCodepointBox(&f->info, 'H', &cap, &cap, &cap, &y1);
    *y = line_box(f, px, gl, 1, &h) - (y0 + y1) / 2.0f * gl[0].scale;
}

static Tex *render_words(Font *f, float px, const char *utf8, int max_w, int *was_cut)
{
    int src[MAX_CPS + 1], n = 0;
    for (const char *s = utf8; *s && n < MAX_CPS;) {
        int c = utf8_next(&s);
        if (!ignorable(c)) src[n++] = c;
    }
    if (!n) return NULL;

    /* lay out; if too wide, replace trailing characters with an ellipsis (cut in
     * typed order, so joining and right-to-left order are redone around it) */
    static int cps[MAX_CPS + 1];
    static Glyph gl[MAX_CPS + 1];
    static float pos[MAX_CPS + 2];
    int m = shape(src, n, cps);
    int cut = 0;
    if (max_w > 0) {
        cut = layout_line(f, px, cps, m, gl, pos) > max_w;
        if (cut) {
            /* A letter more than an em past the room can't make way for an ellipsis that fits: those needn't be laid
             * out again (unless letters change shape with their neighbours, and move the ones before). */
            if (m == n && !memcmp(cps, src, (size_t)n * sizeof *cps))
                while (n > 2 && pos[n - 2] > max_w + px) n--;
            while (n > 1) {
                n--;
                src[n - 1] = 0x2026;
                m = shape(src, n, cps);
                if (layout_line(f, px, cps, m, gl, pos) <= max_w) break;
            }
        }
        if (visual_order(cps, m)) layout_line(f, px, cps, m, gl, pos);
    } else {
        visual_order(cps, m);
        layout_line(f, px, cps, m, gl, pos);
    }

    int w = (int)ceilf(pos[m]) + 4, h, baseline = line_box(f, px, gl, m, &h);
    unsigned char *cov = calloc((size_t)w * h, 1);
    if (!cov) return NULL;
    unsigned char stack_g[4096], *heap_g = NULL;
    size_t heap_cap = 0;
    for (int i = 0; i < m; i++) {
        float x = pos[i] + 1;
        int ix = (int)floorf(x);
        int x0, y0, x1, y1;
        const stbtt_fontinfo *info = &gl[i].f->info;
        stbtt_GetGlyphBitmapBoxSubpixel(info, gl[i].g, gl[i].scale, gl[i].scale, x - ix, 0, &x0, &y0, &x1, &y1);
        int gw = x1 - x0, gh = y1 - y0;
        if (gw <= 0 || gh <= 0) continue;
        size_t need = (size_t)gw * gh;
        unsigned char *g = stack_g;
        if (need > sizeof stack_g) {
            if (need > heap_cap) {
                unsigned char *grown = realloc(heap_g, need);
                if (!grown) continue;
                heap_g = grown;
                heap_cap = need;
            }
            g = heap_g;
        }
        stbtt_MakeGlyphBitmapSubpixel(info, g, gw, gh, gw, gl[i].scale, gl[i].scale, x - ix, 0, gl[i].g);
        for (int yy = 0; yy < gh; yy++) {
            int ty = baseline + y0 + yy;
            if (ty < 0 || ty >= h) continue;
            for (int xx = 0; xx < gw; xx++) {
                int tx = ix + x0 + xx;
                if (tx < 0 || tx >= w) continue;
                int v = cov[ty * w + tx] + g[yy * gw + xx];
                cov[ty * w + tx] = v > 255 ? 255 : (unsigned char)v;
            }
        }
    }
    free(heap_g);

    Tex *t = r_tex_alpha(cov, w, h);
    free(cov);
    *was_cut = cut;
    return t;
}

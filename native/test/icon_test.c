/* Home+ native: icon.c, off the GPU. The cover's blur, carried along from pixel to pixel, gives what the
 * sums it replaced gave; icons with a solid background, a bare logo and a picture make the tiles they
 * should; and all kinds of icons make exactly the tiles they made when every pixel was worked out in full.
 * `make -C native test` builds and runs it (tools/test.sh native). */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "home.h"

static int failures;

#define CHECK(cond, ...)                            \
    do {                                            \
        if (!(cond)) {                              \
            failures++;                             \
            printf("  FAIL (line %d): ", __LINE__); \
            printf(__VA_ARGS__);                    \
            printf("\n");                           \
        }                                           \
    } while (0)

/* the blur tiles.c made covers with before: every pixel's 15 values summed, 3 times across and down */
static void old_blur(float *f, float *t)
{
    enum { CW = COVER_W, CH = COVER_H, PASSES = 3, R = 7 };
    for (int pass = 0; pass < PASSES; pass++) {
        for (int y = 0; y < CH; y++)
            for (int x = 0; x < CW; x++)
                for (int c = 0; c < 3; c++) {
                    float sum = 0;
                    for (int k = -R; k <= R; k++) {
                        int xx = x + k < 0 ? 0 : x + k >= CW ? CW - 1 : x + k;
                        sum += f[(y * CW + xx) * 3 + c];
                    }
                    t[(y * CW + x) * 3 + c] = sum / (2 * R + 1);
                }
        for (int y = 0; y < CH; y++)
            for (int x = 0; x < CW; x++)
                for (int c = 0; c < 3; c++) {
                    float sum = 0;
                    for (int k = -R; k <= R; k++) {
                        int yy = y + k < 0 ? 0 : y + k >= CH ? CH - 1 : y + k;
                        sum += t[(yy * CW + x) * 3 + c];
                    }
                    f[(y * CW + x) * 3 + c] = sum / (2 * R + 1);
                }
    }
}

static void blur_matches(void)
{
    puts("the cover's blur gives what the old one did");
    enum { N = COVER_W * COVER_H * 3 };
    static float a[N], b[N], t[N];
    srand(7);
    for (int round = 0; round < 3; round++) {
        for (int i = 0; i < N; i++) /* noise, a hard edge, then a gradient */
            a[i] = round == 0 ? (float)(rand() % 256) : round == 1 ? (i / 3 % COVER_W < COVER_W / 2 ? 255.0f : 0) : (float)(i % 256);
        memcpy(b, a, sizeof a);
        old_blur(a, t);
        cover_blur(b, t);
        float most = 0;
        int levels = 0; /* where the 8-bit colours differ */
        for (int i = 0; i < N; i++) {
            most = fmaxf(most, fabsf(a[i] - b[i]));
            levels += (int)a[i] != (int)b[i];
        }
        CHECK(most < 0.01f, "round %d: up to %.4f apart", round, most);
        CHECK(levels <= N / 1000, "round %d: %d of %d values a level apart", round, levels, N);
    }
}

/* a 256 x 256 icon: background bg (alpha 0: transparent), with a disc of colour ink in its middle;
 * noisy: every pixel different (a photo) */
static unsigned char *icon(const unsigned char bg[4], const unsigned char ink[3], int noisy)
{
    enum { S = 256 };
    unsigned char *px = malloc(S * S * 4);
    srand(11);
    for (int y = 0; y < S; y++)
        for (int x = 0; x < S; x++) {
            unsigned char *p = px + (y * S + x) * 4;
            int in = (x - 128) * (x - 128) + (y - 128) * (y - 128) < 50 * 50;
            for (int c = 0; c < 3; c++) p[c] = noisy ? (unsigned char)(rand() % 256) : in ? ink[c] : bg[c];
            p[3] = noisy || in ? 255 : bg[3];
        }
    return px;
}

static void tiles(void)
{
    puts("icons with a solid background, a bare logo and a picture make their tiles");
    const unsigned char red[4] = { 200, 30, 40, 255 }, clear[4] = { 0, 0, 0, 0 }, white[3] = { 250, 250, 250 }, dark[3] = { 20, 20, 30 },
                        black[3] = { 0, 0, 0 };
    unsigned char *px = icon(red, white, 0);
    IconPrep *p = icon_prepare(px, 256, 256);
    CHECK(p, "no tile for a red icon");
    if (p) {
        CHECK(p->fullbleed && abs(p->col[0] - 200) <= 1 && abs(p->col[1] - 30) <= 1, "red icon: fullbleed %d, colour %d,%d,%d",
              p->fullbleed, p->col[0], p->col[1], p->col[2]);
        CHECK(p->cw >= 100 && p->cw <= 110 && p->ch >= 100 && p->ch <= 110, "red icon: its logo cut to %d x %d, not the disc's 100 + 4", p->cw, p->ch);
        CHECK(p->crop[3] == 0 && p->crop[((p->ch / 2) * p->cw + p->cw / 2) * 4 + 3] == 255, "red icon: its background isn't keyed out");
        CHECK(!icon_keeps_color(p, black), "red icon: its app's colour is used over its own background");
        CHECK(p->has_cover && p->logo_w > 0 && p->logo_r == 0, "red icon: cover %d, logo %.0f wide", p->has_cover, p->logo_w);
        unsigned char calm[COVER_W * COVER_H * 4], vivid[COVER_W * COVER_H * 4];
        icon_cover(p, 0, calm);
        icon_cover(p, 1, vivid);
        int at = (COVER_H / 2 * COVER_W + COVER_W / 2) * 4;
        CHECK(calm[at + 3] == 255 && vivid[at] > calm[at], "red icon: its calm cover isn't calmer (%d against %d)", calm[at], vivid[at]);
    }
    free(p);
    free(px);
    px = icon(clear, dark, 0);
    p = icon_prepare(px, 256, 256);
    CHECK(p && !p->fullbleed && p->col[0] == 236 && p->col[2] == 240, "a dark logo alone isn't on a light tile");
    CHECK(p && icon_keeps_color(p, red), "a dark logo alone doesn't keep its app's red");
    CHECK(p && !icon_keeps_color(p, black), "a dark logo alone is left on its app's black, where it can't be seen");
    free(p);
    free(px);
    px = icon(clear, white, 0);
    p = icon_prepare(px, 256, 256);
    CHECK(p && !p->fullbleed && p->col[0] == 40, "a white logo alone isn't on a graphite tile");
    CHECK(p && icon_keeps_color(p, red), "a white logo alone doesn't keep its app's red");
    CHECK(p && !icon_keeps_color(p, white), "a white logo alone is left on its app's white, where it can't be seen");
    free(p);
    free(px);
    px = icon(red, white, 1);
    p = icon_prepare(px, 256, 256);
    CHECK(p && !p->fullbleed && p->cw == 256 && fabsf(p->logo_w - TILE_H * 0.66f) < 0.01f && p->logo_r > 0,
          "a picture isn't kept whole, rounded, at one size");
    CHECK(p && !icon_keeps_color(p, black), "a picture's tile takes its app's colour");
    free(p);
    free(px);
}

/* ------------------------------------------------------------------ as it was
 * icon.c up to 0.32.0, word for word: what the quicker way is held to. */

/* the most (or least) of v within 2 px, across then down: out (tmp is scratch) */
static void old_spread(const unsigned short *v, unsigned short *tmp, unsigned short *out, int w, int h, int most)
{
    for (int pass = 0; pass < 2; pass++) {
        const unsigned short *from = pass ? tmp : v;
        unsigned short *to = pass ? out : tmp;
        for (int y = 0; y < h; y++)
            for (int x = 0; x < w; x++) {
                int at = pass ? y : x, len = pass ? h : w, step = pass ? w : 1;
                unsigned short r = from[y * w + x];
                for (int d = at > 2 ? -2 : -at; d <= 2 && at + d < len; d++) {
                    unsigned short u = from[y * w + x + d * step];
                    r = most ? (u > r ? u : r) : (u < r ? u : r);
                }
                to[y * w + x] = r;
            }
    }
}

enum { BLUR_R = 7, BLUR_PASSES = 3 };

static int old_clampi(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }

/* one box blur of radius BLUR_R along a line of n pixels, step floats apart (3 channels each), the line's
 * ends held: each sum is carried from the one before (the window's newest pixel in, its oldest out) */
static void old_box_line(const float *src, float *dst, int n, int step)
{
    for (int c = 0; c < 3; c++) {
        double sum = 0;
        for (int k = -BLUR_R; k <= BLUR_R; k++) sum += src[old_clampi(k, 0, n - 1) * step + c];
        for (int i = 0; i < n; i++) {
            dst[i * step + c] = (float)(sum / (2 * BLUR_R + 1));
            sum += src[old_clampi(i + BLUR_R + 1, 0, n - 1) * step + c] - src[old_clampi(i - BLUR_R, 0, n - 1) * step + c];
        }
    }
}

/* box blurs across then down, BLUR_PASSES times (close to a Gaussian): f in place (t is scratch) */
static void old_cover_blur(float *f, float *t)
{
    for (int pass = 0; pass < BLUR_PASSES; pass++) {
        for (int y = 0; y < COVER_H; y++) old_box_line(f + y * COVER_W * 3, t + y * COVER_W * 3, COVER_W, 3);
        for (int x = 0; x < COVER_W; x++) old_box_line(t + x * 3, f + x * 3, COVER_H, COVER_W * 3);
    }
}

/* A cover for apps without artwork: the icon stretched over a small 16:9 frame (over the tile's colour where
 * it's transparent), blurred into soft colour fields; icon_cover shades it. Drawn full screen, the GPU's
 * filtering smooths it further. 0: no memory for it. */
static int old_cover_base(const unsigned char *px, int w, int h, const unsigned char col[3], float *f)
{
    float *t = malloc(sizeof(float) * COVER_W * COVER_H * 3);
    if (!t) return 0;
    float sc = fmaxf((float)COVER_W / w, (float)COVER_H / h);
    for (int y = 0; y < COVER_H; y++) {
        for (int x = 0; x < COVER_W; x++) {
            int sx = (int)((x + 0.5f - COVER_W / 2.0f) / sc + w / 2.0f), sy = (int)((y + 0.5f - COVER_H / 2.0f) / sc + h / 2.0f);
            sx = sx < 0 ? 0 : sx >= w ? w - 1 : sx;
            sy = sy < 0 ? 0 : sy >= h ? h - 1 : sy;
            const unsigned char *p = px + ((size_t)sy * w + sx) * 4;
            float al = p[3] / 255.0f;
            for (int c = 0; c < 3; c++) f[(y * COVER_W + x) * 3 + c] = p[c] * al + col[c] * (1 - al);
        }
    }
    old_cover_blur(f, t);
    free(t);
    return 1;
}

static IconPrep *old_icon_prepare(const unsigned char *px, int w, int h)
{
    /* background: the first opaque pixel (2 px in, past the anti-aliased edge)
     * on 24 lines inward from each side */
    enum { LINES = 24 };
    unsigned char samp[4 * LINES][3];
    int n = 0;
    double m[3] = { 0 };
    for (int side = 0; side < 4; side++) {
        for (int k = 1; k <= LINES; k++) {
            int along = side < 2 ? w : h, depth = side < 2 ? h : w, t = k * along / (LINES + 1);
            for (int d = 0; d < depth / 3; d++) {
                int dd = d;
                int x = side == 0 || side == 1 ? t : side == 2 ? dd : w - 1 - dd;
                int y = side == 0 ? dd : side == 1 ? h - 1 - dd : t;
                if (px[((size_t)y * w + x) * 4 + 3] <= 200) continue;
                dd = d + 2 < depth ? d + 2 : d;
                x = side == 0 || side == 1 ? t : side == 2 ? dd : w - 1 - dd;
                y = side == 0 ? dd : side == 1 ? h - 1 - dd : t;
                const unsigned char *p = px + ((size_t)y * w + x) * 4;
                memcpy(samp[n++], p, 3);
                m[0] += p[0];
                m[1] += p[1];
                m[2] += p[2];
                break;
            }
        }
    }
    enum { SOLID, PICTURE, CLEAR } mode = CLEAR;
    if (n >= 4 * LINES * 3 / 4) {
        double dev = 0;
        for (int c = 0; c < 3; c++) m[c] /= n;
        for (int i = 0; i < n; i++) dev += fabs(samp[i][0] - m[0]) + fabs(samp[i][1] - m[1]) + fabs(samp[i][2] - m[2]);
        mode = dev / n < 24 ? SOLID : PICTURE;
    }
    IconPrep o = { 0 }; /* (copied to the block it's answered in, with its pictures) */

    /* keyed copy: background pixels fade to transparent; then the logo's bounding box */
    unsigned char *k = malloc((size_t)w * h * 4);
    if (!k) return NULL;
    int x0 = w, y0 = h, x1 = -1, y1 = -1;
    double lum = 0, lum_n = 0;
    /* for the looks: how far the logo's ink stands out from the icon's background (a logo with
     * none: its own luminance), and how much of it is grey or white */
    float ref = mode == CLEAR ? -1 : (float)((0.299 * m[0] + 0.587 * m[1] + 0.114 * m[2]) / 255);
    int stand[32] = { 0 }, grey = 0, far = 0;
    /* A logo's edge pixels are part background. How far one is from the background, against how far
     * the logo's ink is nearby (the most within 2 px), says how much of it is logo; taking the
     * background's part out of its colour leaves the ink's. On the icon's own colour the tile looks
     * the same; on a look's tile no rim of the old background shows round the logo. */
    unsigned short *dist = mode == SOLID ? malloc(sizeof *dist * (size_t)w * h * 4) : NULL, *ink_near = NULL, *bg_near = NULL;
    unsigned char *key = dist ? malloc((size_t)w * h) : NULL; /* the plain key: the logo's box and size, as before */
    if (dist) {
        unsigned short *tmp = dist + (size_t)w * h;
        ink_near = tmp + (size_t)w * h;
        bg_near = ink_near + (size_t)w * h;
        for (int i = 0; i < w * h; i++) {
            const unsigned char *p = px + (size_t)i * 4;
            dist[i] = (unsigned short)(fabs(p[0] - m[0]) + fabs(p[1] - m[1]) + fabs(p[2] - m[2]));
        }
        old_spread(dist, tmp, ink_near, w, h, 1);
        old_spread(dist, tmp, bg_near, w, h, 0); /* only where the background is near: inside, two inks meet */
    }
    for (int i = 0; i < w * h; i++) {
        const unsigned char *p = px + (size_t)i * 4;
        unsigned char *q = k + (size_t)i * 4;
        float alpha = p[3], d = 0, plain;
        memcpy(q, p, 3);
        if (dist && key) {
            float nn = ink_near[i], logo = bg_near[i] >= 24 ? 1 : nn > 24 ? fminf(1, fmaxf(0, (dist[i] - 12) / (nn - 12))) : 0;
            d = dist[i];
            key[i] = (unsigned char)(alpha * smooth01(24, 72, d));
            alpha *= logo * smooth01(24, 72, nn);
            if (logo > 0.02f)
                for (int c = 0; c < 3; c++) q[c] = (unsigned char)fmin(255, fmax(0, m[c] + (p[c] - m[c]) / logo + 0.5));
        } else if (mode == SOLID) { /* (no memory for that: a plain key) */
            d = fabsf(p[0] - (float)m[0]) + fabsf(p[1] - (float)m[1]) + fabsf(p[2] - (float)m[2]);
            alpha *= smooth01(24, 72, d);
        }
        q[3] = (unsigned char)alpha;
        plain = key ? key[i] : alpha;
        if (mode == PICTURE ? p[3] > 40 : plain > 40) {
            int x = i % w, y = i / w;
            if (x < x0) x0 = x;
            if (x > x1) x1 = x;
            if (y < y0) y0 = y;
            if (y > y1) y1 = y;
            float l = (0.299f * p[0] + 0.587f * p[1] + 0.114f * p[2]) / 255, lq = (0.299f * q[0] + 0.587f * q[1] + 0.114f * q[2]) / 255;
            lum += l;
            lum_n++;
            stand[(int)((ref < 0 ? lq : fabsf(lq - ref)) * 31.99f)]++;
            if (d > 200) { /* the ink itself, not its edge blending into the background */
                int hi = p[0] > p[1] ? (p[0] > p[2] ? p[0] : p[2]) : (p[1] > p[2] ? p[1] : p[2]);
                int lo = p[0] < p[1] ? (p[0] < p[2] ? p[0] : p[2]) : (p[1] < p[2] ? p[1] : p[2]);
                far++;
                if (hi - lo < 40) grey++;
            }
        }
    }
    free(dist);
    /* the most it stands out: past all but its 5% that stand out most (a few stray pixels don't count) */
    o.ink_ref = ref;
    o.ink_span = 1;
    for (int b = 31, acc = 0; b >= 0; b--)
        if ((acc += stand[b]) > lum_n / 20) {
            o.ink_span = (b + 1) / 32.0f;
            break;
        }
    int hi = (int)fmax(m[0], fmax(m[1], m[2])), lo = (int)fmin(m[0], fmin(m[1], m[2]));
    o.ink_tint = mode == SOLID && hi - lo > 60 && far && grey > far * 0.85;
    if (x1 < x0) { /* nothing but background: keep the whole icon */
        x0 = y0 = 0;
        x1 = w - 1;
        y1 = h - 1;
        mode = PICTURE;
        o.ink_ref = -1;
        o.ink_span = 1;
    }
    if (mode == PICTURE) {
        memcpy(k, px, (size_t)w * h * 4);
        free(key), key = NULL;
    }
    double ink = 0; /* how much logo there is: sizes logos by what you see, not their box */
    x0 = x0 > 2 ? x0 - 2 : 0;
    y0 = y0 > 2 ? y0 - 2 : 0;
    x1 = x1 < w - 3 ? x1 + 2 : w - 1;
    y1 = y1 < h - 3 ? y1 + 2 : h - 1;
    int cw = x1 - x0 + 1, ch = y1 - y0 + 1;
    size_t cover_bytes = sizeof(float) * COVER_W * COVER_H * 3;
    IconPrep *ip = malloc(sizeof *ip + cover_bytes + (size_t)cw * ch * 4); /* one block: it's freed whole */
    if (!ip) {
        free(k);
        free(key);
        return NULL;
    }
    *ip = o;
    ip->cover = (float *)(ip + 1);
    ip->crop = (unsigned char *)ip->cover + cover_bytes;
    ip->cw = cw, ip->ch = ch;
    for (int y = 0; y < ch; y++) memcpy(ip->crop + (size_t)y * cw * 4, k + ((size_t)(y0 + y) * w + x0) * 4, (size_t)cw * 4);
    for (int y = 0; y < ch; y++)
        for (int x = 0; x < cw; x++) ink += (key ? key[(size_t)(y0 + y) * w + x0 + x] : ip->crop[((size_t)y * cw + x) * 4 + 3]) / 255.0;
    free(key);
    free(k);

    /* one visual size: about the same area for every logo, within a box; as
     * big as tvOS's glyphs, which fill about 60% of a tile's height */
    if (mode == PICTURE) {
        float side = TILE_H * 0.66f;
        ip->logo_w = ip->logo_h = side;
        ip->logo_r = TILE_R * side / TILE_H; /* same corner-to-size ratio as the tile */
    } else {
        /* the same amount of logo on every tile (a square of about 40% of the
         * tile's height, filled), but never wider or taller than the tile allows */
        float sc = TILE_H * 0.42f / sqrtf((float)(ink > 1 ? ink : 1));
        sc = fminf(sc, fminf(TILE_W * 0.72f / cw, TILE_H * 0.62f / ch));
        sc = fminf(sc, 1.5f); /* LG ships 130 px icons: more than this goes soft */
        ip->logo_w = cw * sc;
        ip->logo_h = ch * sc;
        ip->logo_r = 0;
    }
    /* the tile: the icon's background, a darkened average behind pictures, graphite behind bare logos */
    if (mode == SOLID) {
        for (int c = 0; c < 3; c++) ip->col[c] = (Uint8)(m[c] + 0.5);
    } else if (mode == PICTURE) {
        for (int c = 0; c < 3; c++) ip->col[c] = (Uint8)(n ? m[c] * 0.55 : 40);
    } else {
        int light = lum_n > 0 && lum / lum_n < 0.25;
        ip->col[0] = ip->col[1] = light ? 236 : 40;
        ip->col[2] = light ? 240 : 46;
    }
    ip->fullbleed = mode == SOLID;
    ip->has_cover = old_cover_base(px, w, h, ip->col, ip->cover);
    return ip;
}

/* ------------------------------------------------------------------ every kind of icon */

static unsigned rnd_state = 1;
static int rnd(int n) /* 0..n-1, the same on every machine */
{
    rnd_state = rnd_state * 1103515245u + 12345u;
    return (int)((rnd_state >> 16) % (unsigned)n);
}

/* col over the pixel, cover (0..1) of it */
static void lay(unsigned char *p, const int col[3], float cover)
{
    if (cover <= 0) return;
    float under = p[3] / 255.0f * (1 - cover), a = cover + under;
    for (int c = 0; c < 3; c++) p[c] = (unsigned char)((col[c] * cover + p[c] * under) / a + 0.5f);
    p[3] = (unsigned char)(a * 255 + 0.5f);
}

/* An icon out of a few choices made at random: a background (none, one colour, a gradient, or a photo's), some grain
 * in it, round corners, and discs, bars, rings and hairlines over it, their edges soft or hard. */
static unsigned char *any_icon(int w, int h)
{
    unsigned char *px = calloc((size_t)w * h, 4);
    int ground = rnd(7), grain = rnd(3) ? 0 : 1 + rnd(12), a[3], b[3], hard = rnd(3) == 0, inside = rnd(5);
    float round = rnd(3) ? 0 : fminf(w, h) * (0.1f + rnd(40) / 100.0f);
    int plain = rnd(4) ? -1 : 255 * rnd(2); /* (black or white, as many are) */
    for (int c = 0; c < 3; c++) a[c] = plain >= 0 ? plain : rnd(256), b[c] = a[c] + rnd(61) - 30;
    for (int y = 0; ground && y < h; y++)
        for (int x = 0; x < w; x++) {
            unsigned char *p = px + ((size_t)y * w + x) * 4;
            for (int c = 0; c < 3; c++) {
                int v = ground == 1 ? rnd(256) : ground < 6 ? a[c] : a[c] + (b[c] - a[c]) * y / h;
                v += grain ? rnd(2 * grain + 1) - grain : 0;
                p[c] = (unsigned char)(v < 0 ? 0 : v > 255 ? 255 : v);
            }
            float dx = fmaxf(0, fmaxf(round - x - 0.5f, x + 0.5f - (w - round))), dy = fmaxf(0, fmaxf(round - y - 0.5f, y + 0.5f - (h - round)));
            float in = round > 0 ? fminf(1, fmaxf(0, round - sqrtf(dx * dx + dy * dy) + 0.5f)) : 1;
            p[3] = (unsigned char)(255 * in);
        }
    for (int shapes = rnd(5); shapes > 0; shapes--) { /* (inside: clear of the edges, as a logo is) */
        int col[3], kind = rnd(inside ? 3 : 4), t = 1 + rnd(1 + w / 16);
        float cx = inside ? w * (0.35f + rnd(30) / 100.0f) : (float)rnd(w), cy = inside ? h * (0.35f + rnd(30) / 100.0f) : (float)rnd(h);
        float r = 1 + rnd(1 + (w < h ? w : h) / (inside ? 4 : 2)), see = rnd(4) ? 1 : (1 + rnd(99)) / 100.0f;
        for (int c = 0; c < 3; c++) col[c] = rnd(3) ? rnd(256) : ground ? a[c] + rnd(41) - 20 : 255 * rnd(2); /* (often close to the background) */
        for (int c = 0; c < 3; c++) col[c] = col[c] < 0 ? 0 : col[c] > 255 ? 255 : col[c];
        for (int y = 0; y < h; y++)
            for (int x = 0; x < w; x++) {
                float dx = x + 0.5f - cx, dy = y + 0.5f - cy, d = sqrtf(dx * dx + dy * dy);
                float out = kind == 0 ? d - r : kind == 1 ? fmaxf(fabsf(dx) - r, fabsf(dy) - t) : kind == 2 ? fabsf(d - r) - t : fabsf(dx * 0.8f + dy * 0.6f) - 0.6f;
                lay(px + ((size_t)y * w + x) * 4, col, see * (hard ? out < 0 : fminf(1, fmaxf(0, 0.5f - out))));
            }
    }
    return px;
}

/* what they differ in, or NULL */
static const char *differs(const IconPrep *a, const IconPrep *b)
{
    if (!a || !b) return a == b ? NULL : "one of them is none";
    if (a->ink_ref != b->ink_ref || a->ink_span != b->ink_span || a->ink_tint != b->ink_tint) return "its ink";
    if (a->logo_w != b->logo_w || a->logo_h != b->logo_h || a->logo_r != b->logo_r) return "its logo's size";
    if (a->fullbleed != b->fullbleed || a->has_cover != b->has_cover || memcmp(a->col, b->col, sizeof a->col)) return "its tile";
    if (a->cw != b->cw || a->ch != b->ch || memcmp(a->crop, b->crop, (size_t)a->cw * a->ch * 4)) return "its logo";
    if (memcmp(a->cover, b->cover, sizeof(float) * COVER_W * COVER_H * 3)) return "its cover";
    return NULL;
}

/* The blur, to the last bit, over what covers are made of and over worse: noise, noise of all sizes (sums whose
 * smallest parts are at the end of a double), stretches of one colour, and a sum that's a hair above fifteen times
 * the middle between two floats, where its product with 1/15 rounds the other way than the division. */
static void blur_as_before(void)
{
    puts("the cover's blur is what dividing every sum gave, to the last bit");
    enum { N = COVER_W * COVER_H * 3 };
    static float a[N], b[N], t[N];
    rnd_state = 3;
    for (int kind = 0; kind < 5; kind++) {
        for (int i = 0; i < N; i++) {
            int x = i / 3 % COVER_W, y = i / 3 / COVER_W;
            float v = (float)rnd(256);
            a[i] = kind == 0 ? v : kind == 1 ? v * rnd(32768) / 32767 : kind == 2 ? ldexpf(v + rnd(32768) / 32768.0f, -rnd(44))
                 : kind == 3 ? (x / 23 + y / 19) % 3 * 90.0f + i % 3 : 0;
        }
        if (kind == 4) /* 15 in one of fifteen, and in five others what makes it 15 (1 + 2^-24) and a little: all the way down */
            for (int y = 0; y < COVER_H; y++)
                for (int j = 0; j < 6; j++) a[(y * COVER_W + 70 + j) * 3] = j ? ldexpf(1, j < 5 ? -20 - j : -49) : 15;
        memcpy(b, a, sizeof a);
        old_cover_blur(a, t);
        cover_blur(b, t);
        CHECK(!memcmp(a, b, sizeof a), "kind %d: not the same", kind);
    }
}

/* px as it was made into a tile and as it is now: 0 solid, 1 a picture, 2 a bare logo */
static int held(const unsigned char *px, int w, int h, const char *what, int which)
{
    IconPrep *was = old_icon_prepare(px, w, h), *is = icon_prepare(px, w, h);
    const char *how = differs(was, is);
    CHECK(!how, "%s %d (%d x %d): %s", what, which, w, h, how);
    int kind = !was || was->fullbleed ? 0 : was->logo_r > 0 ? 1 : 2;
    free(was);
    free(is);
    return kind;
}

static void as_before(void)
{
    puts("all kinds of icons make the very tiles they made before, to the last bit");
    static const int size[][2] = { { 256, 256 }, { 130, 130 }, { 80, 80 }, { 256, 144 }, { 97, 256 }, { 33, 21 }, { 7, 5 }, { 3, 4 }, { 1, 1 }, { 300, 2 } };
    int kinds[3] = { 0 };
    for (int i = 0; i < 1000; i++) {
        int w = size[i % 10][0], h = size[i % 10][1];
        rnd_state = (unsigned)i * 7919 + 1;
        unsigned char *px = any_icon(w, h);
        kinds[held(px, w, h, "icon", i)]++;
        free(px);
    }
    CHECK(kinds[0] > 300 && kinds[1] > 150 && kinds[2] > 150, "%d solid, %d pictures, %d bare logos: too few of a kind", kinds[0], kinds[1], kinds[2]);
    /* a disc on red, soft or hard, of every distance from it up to grey ones: each limit passed one by one */
    enum { S1 = 48 };
    static unsigned char px[S1 * S1 * 4];
    for (int far = 0; far <= 300; far++)
        for (int soft = 0; soft < 2; soft++) {
            const int red[3] = { 200, 20, 30 }, x = far - 150, ink[3] = { far < 180 ? 200 - (far < 150 ? far : 150) : x, far < 180 ? 20 + (x > 0 ? x : 0) : x, far < 180 ? 30 : x };
            for (int i = 0; i < S1 * S1; i++) {
                float d = 14 - hypotf(i % S1 + 0.5f - S1 / 2, i / S1 + 0.5f - S1 / 2), in = soft ? fminf(1, fmaxf(0, d / 3)) : d > 0;
                for (int c = 0; c < 3; c++) px[i * 4 + c] = (unsigned char)(red[c] + (ink[c] - red[c]) * in + 0.5f);
                px[i * 4 + 3] = 255;
            }
            held(px, S1, S1, soft ? "a soft disc at" : "a disc at", far);
        }
}

int main(void)
{
    blur_matches();
    tiles();
    blur_as_before();
    as_before();
    printf(failures ? "icon: %d failed\n" : "icon: all passed\n", failures);
    return failures ? 1 : 0;
}

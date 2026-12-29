/* Home+ native: an icon's tile, worked out from its pixels: its logo cut out of its background, the tile's
 * colour and the logo's size on it, and the cover made from it (tiles.c says how they look). This is the
 * heavy part, so a network worker does it as the icon arrives (net_prepare); it touches neither the GPU nor
 * the launcher's state, and the main thread only uploads what it made (icon_apply). */
#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#ifdef __ARM_NEON
#include <arm_neon.h>
#endif

#include "home.h"

enum { BLUR_R = 7, BLUR_W = 2 * BLUR_R + 1, BLUR_PASSES = 3 };

static inline uint32_t pixel(const void *p) /* four bytes at once: an icon's pixel, or a float's bits */
{
    uint32_t v;
    memcpy(&v, p, sizeof v);
    return v;
}

static int clampi(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }

/* sum / BLUR_W as a float. Divisions are slow on a TV, and the product with 1/15 (which a double holds very
 * closely: another width would want this looked at again) rounds to the same float, but where it comes to exactly
 * halfway between two, the 29 bits a float has no room for a one and zeros: there the sum can be a hair above
 * halfway, which only the division can tell. (That's a call of its own: in its place it would be a
 * conditional instruction on a TV, which may keep the divider busy for every pixel all the same.) */
static __attribute__((cold, noinline)) double divided(double sum) { return sum / BLUR_W; }

static inline float mean(double sum)
{
    union { double d; uint64_t bits; } m = { sum * (1.0 / BLUR_W) };
    if ((uint32_t)m.bits << 3 == 0x80000000u) m.d = divided(sum);
    return (float)m.d;
}

static inline int same(const float *a, const float *b) /* (bit by bit: that's quicker than comparing floats) */
{
    return pixel(a) == pixel(b) && pixel(a + 1) == pixel(b + 1) && pixel(a + 2) == pixel(b + 2);
}

/* one box blur of radius BLUR_R along a line of n pixels, step floats apart (3 channels each), the line's
 * ends held: each sum is carried from the one before (the window's newest pixel in, its oldest out). Where
 * those two are the same, as all along a stretch of one colour, so are the sum and its mean. */
static void box_line(const float *src, float *dst, int n, int step)
{
    const float *in = src + clampi(BLUR_R + 1, 0, n - 1) * step, *out = src, *last = src + (n - 1) * step;
    double r = 0, g = 0, b = 0;
    for (int k = -BLUR_R; k <= BLUR_R; k++) {
        const float *p = src + clampi(k, 0, n - 1) * step;
        r += p[0], g += p[1], b += p[2];
    }
    float mr = mean(r), mg = mean(g), mb = mean(b);
    for (int i = 0; i < n; i++, dst += step) {
        dst[0] = mr, dst[1] = mg, dst[2] = mb;
        if (!same(in, out)) {
            r += in[0] - out[0], g += in[1] - out[1], b += in[2] - out[2];
            mr = mean(r), mg = mean(g), mb = mean(b);
        }
        if (in < last) in += step;
        if (i >= BLUR_R) out += step;
    }
}

/* box blurs across then down, BLUR_PASSES times (close to a Gaussian): f in place (t is scratch) */
void cover_blur(float *f, float *t)
{
    for (int pass = 0; pass < BLUR_PASSES; pass++) {
        for (int y = 0; y < COVER_H; y++) box_line(f + y * COVER_W * 3, t + y * COVER_W * 3, COVER_W, 3);
        for (int x = 0; x < COVER_W; x++) box_line(t + x * 3, f + x * 3, COVER_H, COVER_W * 3);
    }
}

/* A cover for apps without artwork: the icon stretched over a small 16:9 frame (over the tile's colour where
 * it's transparent), blurred into soft colour fields; icon_cover shades it. Drawn full screen, the GPU's
 * filtering smooths it further. 0: no memory for it. */
static int cover_base(const unsigned char *px, int w, int h, const unsigned char col[3], float *f)
{
    float *t = malloc(sizeof(float) * COVER_W * COVER_H * 3);
    if (!t) return 0;
    float sc = fmaxf((float)COVER_W / w, (float)COVER_H / h), *to = f;
    int from[COVER_W]; /* each column's in the icon */
    for (int x = 0; x < COVER_W; x++) from[x] = clampi((int)((x + 0.5f - COVER_W / 2.0f) / sc + w / 2.0f), 0, w - 1) * 4;
    for (int y = 0; y < COVER_H; y++) {
        const unsigned char *row = px + (size_t)clampi((int)((y + 0.5f - COVER_H / 2.0f) / sc + h / 2.0f), 0, h - 1) * w * 4;
        for (int x = 0; x < COVER_W; x++, to += 3) {
            const unsigned char *p = row + from[x];
            if (p[3] == 255) {
                to[0] = p[0], to[1] = p[1], to[2] = p[2];
                continue;
            }
            float al = p[3] / 255.0f;
            for (int c = 0; c < 3; c++) to[c] = p[c] * al + col[c] * (1 - al);
        }
    }
    cover_blur(f, t);
    free(t);
    return 1;
}

/* The cover, shaded: calm (vivid 0) is halfway to grey and dark, so a focused app doesn't flood the room
 * (HyperHDR mirrors the screen into the lights); darker towards the edges. out: COVER_W x COVER_H RGBA. */
void icon_cover(const IconPrep *ip, int vivid, unsigned char *out)
{
    for (int y = 0; y < COVER_H; y++) {
        for (int x = 0; x < COVER_W; x++) {
            float dx = (x - COVER_W / 2.0f) / (COVER_W / 2.0f), dy = (y - COVER_H / 2.0f) / (COVER_H / 2.0f);
            float shade = (vivid ? 0.82f : 0.45f) * (1 - 0.35f * fminf(1, (dx * dx + dy * dy) * 0.6f));
            const float *pc = &ip->cover[(y * COVER_W + x) * 3];
            float luma = 0.299f * pc[0] + 0.587f * pc[1] + 0.114f * pc[2];
            unsigned char *o = out + ((size_t)y * COVER_W + x) * 4;
            for (int c = 0; c < 3; c++) {
                float v = (pc[c] + (luma - pc[c]) * (vivid ? 0 : 0.55f)) * shade;
                o[c] = (unsigned char)(v > 255 ? 255 : v);
            }
            o[3] = 255;
        }
    }
}

/* Whether a tile keeps the colour its app declares (iconColor or bgColor in its appinfo.json): behind a bare
 * logo, which has no background of its own to take one from, if the logo stands out from it. */
int icon_keeps_color(const IconPrep *ip, const Uint8 col[3])
{
    if (ip->fullbleed || ip->logo_r > 0) return 0; /* a solid background, or a picture */
    float lum = (0.299f * col[0] + 0.587f * col[1] + 0.114f * col[2]) / 255;
    return fabsf(lum - ip->logo_lum) > 0.15f;
}

/* What's found out about an icon's logo: the box its pixels are in and, for the looks, how far they stand out from
 * the icon's background (how many by each of 32 steps; a logo with none: by its own luminance), and how much of
 * its ink is grey or white; of a logo without a background, its luminance all told as well */
typedef struct {
    int x0, y0, x1, y1, stand[32], far, grey;
    double lum;
} Logo;

static inline float luminance(const unsigned char *p) { return (0.299f * p[0] + 0.587f * p[1] + 0.114f * p[2]) / 255; }

/* which of the 32 steps p stands out by */
static inline int step_of(const unsigned char *p, float ref) { return (int)(fabsf(luminance(p) - ref) * 31.99f); }

/* row y has pixels of the logo, from x0 to before x1 (none: x1 is 0) */
static inline void widen(Logo *l, int x0, int x1, int y)
{
    if (!x1) return;
    if (x0 < l->x0) l->x0 = x0;
    if (x1 - 1 > l->x1) l->x1 = x1 - 1;
    if (y < l->y0) l->y0 = y;
    l->y1 = y;
}

/* an icon that's all logo: a picture, or one with nothing behind it */
static void look_over(const unsigned char *px, int w, int h, float ref, Logo *l)
{
    double sum = 0;
    for (int y = 0; y < h; y++) {
        int first = 0, end = 0;
        for (int x = 0, n; x < w; x += n, px += n * 4) {
            uint32_t v = pixel(px);
            for (n = 1; x + n < w && pixel(px + n * 4) == v; n++) {} /* (many have long stretches of one colour) */
            if (px[3] <= 40) continue;
            if (!end) first = x;
            end = x + n;
            sum += (double)luminance(px) * n;
            l->stand[step_of(px, ref)] += n;
        }
        widen(l, first, end, y);
    }
    l->lum = sum;
}

enum { NEAR = 2, ROWS = 2 * NEAR + 1 };

/* What a logo is cut out with: how far each value of each channel is from the background's, and how much of a
 * pixel is there by its distance (nothing up to 24, all from 72); then the distances of the last five rows, the
 * most and the least of them within 2 px across, and at the end one row's within 2 px all round. */
typedef struct {
    double off[3][256];
    float there[73];
    uint16_t rows[];
} Cutter;

/* out: the most (or the least) of each five, r[0][i] to r[4][i]. With NEON eight at a time, and up to seven more than n. */
static inline void of_five(const uint16_t *const r[ROWS], uint16_t *out, int n, int most)
{
    const uint16_t *a = r[0], *b = r[1], *c = r[2], *d = r[3], *e = r[4];
#ifdef __ARM_NEON
#define OF(a, b) (most ? vmaxq_u16(a, b) : vminq_u16(a, b))
    for (; n > 0; n -= 8, a += 8, b += 8, c += 8, d += 8, e += 8, out += 8)
        vst1q_u16(out, OF(OF(OF(vld1q_u16(a), vld1q_u16(b)), OF(vld1q_u16(c), vld1q_u16(d))), vld1q_u16(e)));
#else
#define OF(a, b) (most ? ((a) > (b) ? (a) : (b)) : ((a) < (b) ? (a) : (b)))
    for (int i = 0; i < n; i++) {
        uint16_t ab = OF(a[i], b[i]), cd = OF(c[i], d[i]), abcd = OF(ab, cd);
        out[i] = OF(abcd, e[i]);
    }
#endif
#undef OF
}

/* a row's distances from the background, d, held for 2 px at both ends; and the row in k, all of it faded away */
static void measure(const Cutter *c, const unsigned char *p, int w, uint16_t *d, unsigned char *k)
{
    uint32_t before = ~pixel(p);
    uint16_t v = 0;
    for (int x = 0; x < w; x++, p += 4, k += 4) {
        uint32_t now = pixel(p);
        if (now != before) v = (uint16_t)(c->off[0][p[0]] + c->off[1][p[1]] + c->off[2][p[2]]);
        before = now;
        d[x + NEAR] = v;
        memcpy(k, &now, 4);
        k[3] = 0;
    }
    d[0] = d[1] = d[NEAR];
    d[w + NEAR] = d[w + NEAR + 1] = v;
}

/* A logo cut out of its background, of colour m: k is the icon with that faded to transparent, key how much of each
 * pixel is there by a plain key (the logo's box and size are from it).
 *
 * A logo's edge pixels are part background. How far one is from the background, against how far
 * the logo's ink is nearby (the most within 2 px), says how much of it is logo; taking the
 * background's part out of its colour leaves the ink's. On the icon's own colour the tile looks
 * the same; on a look's tile no rim of the old background shows round the logo.
 *
 * It goes down the icon once, with five rows' distances at hand. 0: no memory for them. */
static int cut_out(const unsigned char *px, int w, int h, const double m[3], float ref, unsigned char *k, unsigned char *key, Logo *l)
{
    size_t room = ((size_t)w + 7) / 8 * 8 + 8;
    Cutter *c = calloc(1, sizeof *c + room * (3 * ROWS + 2) * sizeof *c->rows);
    if (!c) return 0;
    uint16_t *dist = c->rows, *most = dist + ROWS * room, *least = most + ROWS * room;
    uint16_t *ink_near = least + ROWS * room, *bg_near = ink_near + room;
    for (int i = 0; i < 3; i++)
        for (int v = 0; v < 256; v++) c->off[i][v] = fabs(v - m[i]);
    for (int d = 0; d <= 72; d++) c->there[d] = smooth01(24, 72, (float)d);
    memset(key, 0, (size_t)w * h);
    for (int y = 0, made = 0; y < h; y++, px += w * 4, k += w * 4, key += w) {
        for (; made < h && made <= y + NEAR; made++) {
            size_t at = (size_t)(made % ROWS) * room, down = (size_t)(made - y) * w * 4;
            const uint16_t *d = dist + at, *const five[ROWS] = { d, d + 1, d + 2, d + 3, d + 4 };
            measure(c, px + down, w, dist + at, k + down);
            of_five(five, most + at, w, 1);
            of_five(five, least + at, w, 0);
        }
        const uint16_t *high[ROWS], *low[ROWS], *d = dist + (size_t)(y % ROWS) * room + NEAR;
        for (int i = 0; i < ROWS; i++) {
            size_t at = (size_t)(clampi(y + i - NEAR, 0, h - 1) % ROWS) * room;
            high[i] = most + at, low[i] = least + at;
        }
        of_five(high, ink_near, w, 1);
        of_five(low, bg_near, w, 0);
        int first = 0, end = 0;
        for (int x = 0, n; x < w; x += n) {
            for (n = 0; x + n < w && ink_near[x + n] <= 24; n++) {} /* nothing but background here: it's faded away */
            if (n) continue;
            const unsigned char *p = px + x * 4;
            unsigned char *q = k + x * 4;
            int far = d[x], nn = ink_near[x];
            n = 1;
            if (bg_near[x] >= 72) { /* inside the logo, all there: often a stretch of one colour */
                uint32_t v = pixel(p);
                while (x + n < w && bg_near[x + n] >= 72 && pixel(p + n * 4) == v) n++;
                memcpy(q, p, (size_t)n * 4);
                memset(key + x, p[3], (size_t)n);
            } else {
                /* only where the background is near is a pixel part of it: inside, two inks meet */
                float logo = bg_near[x] >= 24 ? 1 : far <= 12 ? 0 : (far - 12) / (float)(nn - 12);
                key[x] = (unsigned char)(p[3] * c->there[far < 72 ? far : 72]);
                q[3] = (unsigned char)(p[3] * (logo * c->there[nn < 72 ? nn : 72]));
                if (logo > 0.02f && logo < 1)
                    for (int i = 0; i < 3; i++) {
                        double v = m[i] + (p[i] - m[i]) / logo + 0.5;
                        q[i] = v <= 0 ? 0 : v >= 255 ? 255 : (unsigned char)v;
                    }
            }
            if (key[x] <= 40) continue;
            if (!end) first = x;
            end = x + n;
            l->stand[step_of(q, ref)] += n;
            if (far > 200) { /* the ink itself, not its edge blending into the background */
                int hi = p[0] > p[1] ? (p[0] > p[2] ? p[0] : p[2]) : (p[1] > p[2] ? p[1] : p[2]);
                int lo = p[0] < p[1] ? (p[0] < p[2] ? p[0] : p[2]) : (p[1] < p[2] ? p[1] : p[2]);
                l->far += n;
                if (hi - lo < 40) l->grey += n;
            }
        }
        widen(l, first, end, y);
    }
    free(c);
    return 1;
}

IconPrep *icon_prepare(const unsigned char *px, int w, int h)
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

    /* what the logo's ink stands out from, for the looks: the icon's background, or none (its own luminance counts) */
    float ref = mode == CLEAR ? 0 : (float)((0.299 * m[0] + 0.587 * m[1] + 0.114 * m[2]) / 255);
    Logo l = { .x0 = w, .y0 = h, .x1 = -1, .y1 = -1 };
    const unsigned char *from = px; /* what the logo is cut from */
    unsigned char *k = NULL, *key = NULL;
    if (mode == SOLID) {
        k = malloc((size_t)w * h * 5);
        if (!k) return NULL;
        key = k + (size_t)w * h * 4;
        if (!cut_out(px, w, h, m, ref, k, key, &l)) {
            free(k);
            return NULL;
        }
        from = k;
    } else {
        look_over(px, w, h, ref, &l);
    }
    /* the most it stands out: past all but its 5% that stand out most (a few stray pixels don't count) */
    o.ink_ref = mode == CLEAR ? -1 : ref;
    o.ink_span = 1;
    int all = 0;
    for (int b = 0; b < 32; b++) all += l.stand[b];
    for (int b = 31, acc = 0; b >= 0; b--)
        if ((acc += l.stand[b]) > all / 20.0) {
            o.ink_span = (b + 1) / 32.0f;
            break;
        }
    int hi = (int)fmax(m[0], fmax(m[1], m[2])), lo = (int)fmin(m[0], fmin(m[1], m[2]));
    o.ink_tint = mode == SOLID && hi - lo > 60 && l.far && l.grey > l.far * 0.85;
    if (l.x1 < l.x0) { /* nothing but background: keep the whole icon */
        l.x0 = l.y0 = 0;
        l.x1 = w - 1;
        l.y1 = h - 1;
        mode = PICTURE;
        from = px;
        o.ink_ref = -1;
        o.ink_span = 1;
    }
    int x0 = l.x0 > 2 ? l.x0 - 2 : 0, y0 = l.y0 > 2 ? l.y0 - 2 : 0;
    int x1 = l.x1 < w - 3 ? l.x1 + 2 : w - 1, y1 = l.y1 < h - 3 ? l.y1 + 2 : h - 1;
    int cw = x1 - x0 + 1, ch = y1 - y0 + 1;
    size_t cover_bytes = sizeof(float) * COVER_W * COVER_H * 3;
    IconPrep *ip = malloc(sizeof *ip + cover_bytes + (size_t)cw * ch * 4); /* one block: it's freed whole */
    if (!ip) {
        free(k);
        return NULL;
    }
    *ip = o;
    ip->cover = (float *)(ip + 1);
    ip->crop = (unsigned char *)ip->cover + cover_bytes;
    ip->cw = cw, ip->ch = ch;
    uint64_t ink = 0; /* how much logo there is, in 255ths of a pixel: sizes logos by what you see, not their box */
    for (int y = 0; y < ch; y++) {
        size_t at = (size_t)(y0 + y) * w + x0;
        unsigned char *row = ip->crop + (size_t)y * cw * 4;
        memcpy(row, from + at * 4, (size_t)cw * 4);
        if (mode == PICTURE) continue;
        const unsigned char *there = key ? key + at : row + 3; /* how much of each pixel is */
        unsigned sum = 0;
        for (int x = 0, step = key ? 1 : 4; x < cw; x++, there += step) sum += *there;
        ink += sum;
    }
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
        float sc = TILE_H * 0.42f / sqrtf(ink > 255 ? (float)(ink / 255.0) : 1);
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
        double lum = all > 0 ? l.lum / all : 1;
        int light = lum < 0.25;
        ip->col[0] = ip->col[1] = light ? 236 : 40;
        ip->col[2] = light ? 240 : 46;
        ip->logo_lum = (float)lum;
    }
    ip->fullbleed = mode == SOLID;
    ip->has_cover = cover_base(px, w, h, ip->col, ip->cover);
    return ip;
}

/* Home+ native: picture.c, off the GPU: which of a title's pictures are too small for the screen, where such a one's
 * card goes, and the blurred copy that fills the screen behind it. `make -C native test` builds and runs it
 * (tools/test.sh native). */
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

static void sizes(void)
{
    puts("a picture is small if filling the screen would stretch it to more than twice its size");
    static const struct { int w, h, small; } P[] = {
        { 1920, 1080, 0 }, { 1280, 720, 0 }, { 960, 540, 0 }, { 1440, 1080, 0 },
        { 959, 540, 1 }, { 960, 539, 1 }, { 380, 215, 1 }, { 640, 480, 1 }, { 1280, 500, 1 }, { 700, 1000, 1 }, { 1, 1, 1 },
    };
    for (size_t i = 0; i < sizeof P / sizeof *P; i++)
        CHECK(picture_small(P[i].w, P[i].h) == P[i].small, "%d x %d: small %d", P[i].w, P[i].h, picture_small(P[i].w, P[i].h));
}

static void cards(void)
{
    puts("its card is 1.5 times its size, on the right, clear of the words, the top bar and the dock");
    static const struct { int w, h, cw, ch; } P[] = {
        { 380, 215, 570, 321 },  /* Netflix's */
        { 480, 270, 720, 405 },  /* Prime Video's */
        { 480, 360, 720, 405 },  /* YouTube's, black bars above and below: its middle */
        { 640, 480, 760, 428 },  /* as wide as a card gets */
        { 959, 540, 760, 428 },
        { 300, 450, 450, 253 },  /* tall: as wide as it is */
        { 640, 200, 533, 300 },  /* wide: as high as it is */
        { 1, 1, 2, 1 },
    };
    for (size_t i = 0; i < sizeof P / sizeof *P; i++) {
        float x, y, w, h;
        picture_card(P[i].w, P[i].h, &x, &y, &w, &h);
        CHECK(w == P[i].cw && h == P[i].ch, "%d x %d: a card of %g x %g, not %d x %d", P[i].w, P[i].h, w, h, P[i].cw, P[i].ch);
        CHECK(x + w == RIGHT && x >= LEFT + RAIL_TEXT_MAX_W + 100, "%d x %d: from %g to %g across", P[i].w, P[i].h, x, x + w);
        CHECK(y >= TOP_Y + BAR + 100 && y + h <= DOCK_Y - 100, "%d x %d: from %g to %g down", P[i].w, P[i].h, y, y + h);
    }
}

/* a w x h picture: colour a, and b from its middle across */
static unsigned char *picture(int w, int h, const unsigned char a[3], const unsigned char b[3])
{
    unsigned char *px = malloc((size_t)w * h * 4);
    for (int i = 0; i < w * h; i++) {
        memcpy(px + i * 4, i % w < w / 2 ? a : b, 3);
        px[i * 4 + 3] = 255;
    }
    return px;
}

static void copies(void)
{
    puts("behind it, its own colours: the same, darker, with no edge left in them");
    static const unsigned char clay[3] = { 200, 100, 40 }, black[3] = { 0, 0, 0 }, white[3] = { 255, 255, 255 };
    static const int P[][2] = { { 380, 215 }, { 640, 480 }, { 1, 1 }, { 1, 500 }, { 500, 1 }, { 3, 7 } };
    for (size_t i = 0; i < sizeof P / sizeof *P; i++) {
        unsigned char *px = picture(P[i][0], P[i][1], clay, clay), *soft = picture_soft(px, P[i][0], P[i][1]);
        CHECK(soft, "%d x %d: no copy", P[i][0], P[i][1]);
        for (int k = 0, off = 0; soft && k < COVER_W * COVER_H && !off; k++) {
            const unsigned char *p = soft + k * 4;
            off = abs(p[0] - 160) > 1 || abs(p[1] - 80) > 1 || abs(p[2] - 32) > 1 || p[3] != 255;
            CHECK(!off, "%d x %d: one colour, 200,100,40, comes out as %d,%d,%d,%d", P[i][0], P[i][1], p[0], p[1], p[2], p[3]);
        }
        free(soft);
        free(px);
    }
    unsigned char *px = picture(380, 215, black, white), *soft = picture_soft(px, 380, 215);
    CHECK(soft, "no copy of a hard edge");
    for (int y = 0; soft && y < COVER_H; y += COVER_H - 1) {
        const unsigned char *row = soft + y * COVER_W * 4;
        int most = 0, back = 0;
        for (int x = 1; x < COVER_W; x++) {
            int d = row[x * 4] - row[(x - 1) * 4];
            most = d > most ? d : most;
            back += d < 0;
        }
        CHECK(row[0] == 0 && abs(row[(COVER_W - 1) * 4] - 204) <= 1, "a hard edge: from %d to %d", row[0], row[(COVER_W - 1) * 4]);
        CHECK(most <= 16 && !back, "a hard edge: steps of up to %d, %d of them back", most, back);
    }
    free(soft);
    free(px);
}

static void worker(void)
{
    puts("the network worker makes the copy of a small picture, and of no other");
    static const unsigned char grey[3] = { 90, 90, 90 };
    Result small = { .w = 380, .h = 215, .rgba = picture(380, 215, grey, grey) }, large = { .w = 1280, .h = 720, .rgba = picture(1280, 720, grey, grey) };
    prepare_picture(&small);
    prepare_picture(&large);
    CHECK(small.prep, "none of a 380 x 215 picture");
    CHECK(!large.prep, "one of a 1280 x 720 picture");
    free(small.prep), free(small.rgba);
    free(large.prep), free(large.rgba);
}

int main(void)
{
    sizes();
    cards();
    copies();
    worker();
    printf(failures ? "picture: %d failed\n" : "picture: all passed\n", failures);
    return failures ? 1 : 0;
}

/* Home+ native: a title's picture that's too small for the screen. The Top Shelf draws a picture over all of the
 * screen, where one of 380 x 215 (Netflix's) is five times its size, and looks it. So it's a card instead, near its
 * own size, beside the title's words, and what fills the screen is its own colours, blurred: a copy a network worker
 * makes as the picture arrives (net_prepare; no GPU here, nor S). shelf.c draws the two. */
#include <math.h>
#include <stdlib.h>

#include "home.h"

#define CARD_SCALE 1.5f /* a card is this many times its picture's size, */
#define CARD_MAX_W 760  /* and no wider than this: clear of the words on its left */
#define SOFT_LEVEL 0.8f /* the copy is this bright, so that the card stands out from it */

/* 1: filling the screen would stretch a w x h picture to more than twice its size */
int picture_small(int w, int h)
{
    return w * 2 < W || h * 2 < H;
}

/* Where a w x h picture's card goes: on the right, ending where the top bar and the dock do, halfway between the two.
 * It's 16:9, as pictures are; one that isn't shows its middle. */
void picture_card(int w, int h, float *x, float *y, float *cw, float *ch)
{
    *cw = roundf(fminf(fminf(w, h * 16 / 9.0f) * CARD_SCALE, CARD_MAX_W));
    *ch = roundf(*cw * 9 / 16);
    *x = RIGHT - *cw;
    *y = roundf((TOP_Y + BAR + DOCK_Y - *ch) / 2);
}

/* A w x h picture's colours, blurred: COVER_W x COVER_H, RGBA, to be freed. NULL: no memory for it. */
unsigned char *picture_soft(const unsigned char *px, int w, int h)
{
    static const unsigned char black[3] = { 0, 0, 0 }; /* what's behind it, where it's transparent */
    float *f = malloc(sizeof(float) * COVER_W * COVER_H * 3);
    unsigned char *out = f && cover_base(px, w, h, black, f) ? malloc((size_t)COVER_W * COVER_H * 4) : NULL;
    for (int i = 0; out && i < COVER_W * COVER_H; i++) {
        for (int c = 0; c < 3; c++) out[i * 4 + c] = (unsigned char)(f[i * 3 + c] * SOFT_LEVEL + 0.5f);
        out[i * 4 + 3] = 255;
    }
    free(f);
    return out;
}

/* a network worker's, as each title's picture arrives (net_prepare) */
void prepare_picture(Result *r)
{
    if (picture_small(r->w, r->h)) r->prep = picture_soft(r->rgba, r->w, r->h);
}

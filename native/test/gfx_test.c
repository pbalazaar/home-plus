/* Home+ native: glyphs and texts made the quick way are what the slow way makes, and a text asked for again is the
 * texture made the first time. gfx.c as the launcher has it, with a stand-in for the renderer that keeps
 * what it's handed.
 *   gfx-test <fonts folder> */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "render.h"

static unsigned char *last; /* the last texture's pixels */
static int made, live;

Tex *r_tex(const unsigned char *rgba, int w, int h)
{
    (void)rgba, (void)w, (void)h;
    return NULL;
}

Tex *r_tex_alpha(const unsigned char *alpha, int w, int h)
{
    free(last);
    last = malloc((size_t)w * h);
    memcpy(last, alpha, (size_t)w * h);
    Tex *t = calloc(1, sizeof *t);
    t->w = w, t->h = h, t->alpha = 1;
    made++, live++;
    return t;
}

Tex *r_tex_share(Tex *t)
{
    if (t) t->shared++;
    return t;
}

void r_tex_free(Tex **t)
{
    if (!*t) return;
    if ((*t)->shared) (*t)->shared--;
    else free(*t), live--;
    *t = NULL;
}

#include "gfx.c"

static int failures;

static void expect(int ok, const char *what)
{
    if (!ok) {
        printf("FAIL: %s\n", what);
        failures++;
    }
}

/* a glyph with each of its points asked */
static void whole_glyph(int kind, int size, unsigned char *out)
{
    for (int i = 0; i < size * size; i++) {
        int n = 0;
        for (int s = 0; s < 16; s++)
            n += icon_inside(kind, (i % size + (s % 4 + 0.5f) / 4) / size - 0.5f, (i / size + (s / 4 + 0.5f) / 4) / size - 0.5f);
        out[i] = (unsigned char)(255 * n / 16);
    }
}

static void glyphs(void)
{
    static unsigned char want[128 * 128];
    for (int size = 64; size <= 128; size += 64) /* (the two the launcher asks for, and the overlay's PNGs) */
        for (int kind = 0; kind < ICON_COUNT; kind++) {
            char what[128];
            int off = 0, most = 0, drawn = 0;
            Tex *t = gfx_icon(kind, size);
            whole_glyph(kind, size, want);
            for (int i = 0; i < size * size; i++) {
                int d = abs(last[i] - want[i]);
                off += d > 0, most = d > most ? d : most, drawn += want[i] > 0;
            }
            snprintf(what, sizeof what, "glyph %d at %d px: %d of its pixels are off, by %d of 255 at most", kind, size, off, most);
            expect(off <= 3 && most <= 80 && drawn, what); /* (a tip or a notch smaller than a pixel) */
            r_tex_free(&t);
        }
}

/* The text cut to max_w is the longest start of it that fits with an ellipsis. */
static void cut_to(Font *f, float px, const char *words, int max_w)
{
    char what[160], shorter[2100];
    Tex *t = text_render(f, px, words, max_w, NULL, NULL);
    size_t n = t ? (size_t)t->w * t->h : 0;
    unsigned char *got = malloc(n);
    if (t) memcpy(got, last, n);
    size_t len = strlen(words);
    snprintf(shorter, sizeof shorter, "%s", words);
    while (text_width(f, px, shorter) - 4 > max_w) {
        if (!len) break; /* (room for not even that: the ellipsis alone all the same) */
        do len--; while (len && ((unsigned char)words[len] & 0xC0) == 0x80);
        snprintf(shorter, sizeof shorter, "%.*s\xE2\x80\xA6", (int)len, words);
    }
    kept_forget(NULL);
    Tex *want = text_render(f, px, shorter, 0, NULL, NULL);
    snprintf(what, sizeof what, "%.40s... at %g px cut to %d px", words, px, max_w);
    expect(t && want && t->w == want->w && t->h == want->h && !memcmp(got, last, n), what);
    free(got);
    r_tex_free(&t);
    r_tex_free(&want);
    kept_forget(NULL);
}

static void cuts(Font *f)
{
    static const char *const WORDS[] = {
        "The Assassination of Jesse James by the Coward Robert Ford, or a title that goes on for much longer than its line has room for",
        "WAVE To. AV. LTa. Yo, Ty: letters that lean on each other, AWAY AWAY AWAY AWAY AWAY AWAY AWAY AWAY AWAY AWAY",
        "iiiiiiiiiiiiiiiiiiiiiiiiiiiiiiiiiiiiiiiiiiiiiiiiiiiiiiiiiiiiiiiiiiiiiiiiiiiiiiiiiiiiiiiiiiiiiiiiiiiiiiiiiiii",
        "\xC3\x89t\xC3\xA9 \xC3\xA0 No\xC3\xABl, na\xC3\xAFve \xC5\x93uvre: accents of two bytes, all the way to the end of the line and past it",
        "Short, but not that short",
    };
    for (size_t i = 0; i < sizeof WORDS / sizeof *WORDS; i++)
        for (int max_w = 40; max_w <= 1200; max_w += 97)
            for (int px = 22; px <= 84; px += 31)
                if (text_width(f, (float)px, WORDS[i]) - 4 > max_w) cut_to(f, (float)px, WORDS[i], max_w);
    char endless[2048]; /* more letters than a line is laid out with */
    for (size_t i = 0; i < sizeof endless - 1; i++) endless[i] = "Endless words "[i % 14];
    endless[sizeof endless - 1] = 0;
    Tex *t = text_render(f, 26, endless, 900, NULL, NULL);
    expect(t && t->w <= 904, "a text without an end is cut to its room");
    r_tex_free(&t);
    kept_forget(NULL);
}

static void kept(Font *f, Font *g)
{
    int w = 0, h = 0, before = made;
    Tex *a = text_render(f, 26, "Settings", 0, &w, &h), *b = text_render(f, 26, "Settings", 0, NULL, NULL);
    expect(a && a == b && made == before + 1 && w == a->w && h == a->h, "asked for twice, a text is made once");
    r_tex_free(&a);
    expect(live == 1 && b->shared == 1, "freed by one of its owners, it stays");
    r_tex_free(&b);
    w = h = 0;
    a = text_render(f, 26, "Settings", 0, &w, &h);
    expect(a && made == before + 1 && w == a->w && h == a->h, "freed by both, it's there when it's asked for again");
    Tex *others[] = { text_render(g, 26, "Settings", 0, NULL, NULL), text_render(f, 27, "Settings", 0, NULL, NULL),
                      text_render(f, 26, "Settings", 60, NULL, NULL), text_render(f, 26, "Setting", 0, NULL, NULL) };
    expect(made == before + 5, "another font, size, room or word is another text");
    for (int i = 0; i < 4; i++) expect(others[i] && others[i] != a, "...and another texture"), r_tex_free(&others[i]);
    text_forget();
    expect(live == 1 && K.n == 1, "hidden, those nobody shows are let go, and one on show isn't");
    font_prefer_tc(1);
    expect(live == 1 && K.n == 0 && a->shared == 0, "with other forms of Chinese none is kept, and one on show stays its owner's");
    font_prefer_tc(0);
    r_tex_free(&a);
    expect(!live, "and goes with it");

    /* the last used ones are kept, up to a limit */
    char words[40];
    before = made;
    for (int i = 0; i < 400; i++) {
        snprintf(words, sizeof words, "Row number %d", i);
        a = text_render(f, 60, words, 0, NULL, NULL);
        r_tex_free(&a);
        a = text_render(f, 60, "Row number 0", 0, NULL, NULL);
        r_tex_free(&a);
    }
    size_t bytes = 0;
    for (int i = 0; i < K.n; i++) bytes += (size_t)K.t[i].tex->w * K.t[i].tex->h;
    expect(made == before + 400, "one that's used all along is kept");
    expect(K.n < 400 && bytes > KEPT_BYTES / 2 && bytes <= KEPT_BYTES + 60 * 1000, "the others go once they hold too much");
    a = text_render(f, 60, "Row number 399", 0, NULL, NULL);
    expect(made == before + 400, "the oldest first");
    r_tex_free(&a);

    /* more on show than there's room to keep: they're made, and each stays its owner's */
    static Tex *shown[KEPT_TEXTS + 40];
    kept_forget(NULL);
    for (int i = 0; i < KEPT_TEXTS + 40; i++) {
        snprintf(words, sizeof words, "%d", i);
        shown[i] = text_render(f, 12, words, 0, NULL, NULL);
    }
    expect(K.n == KEPT_TEXTS && live == KEPT_TEXTS + 40 && shown[KEPT_TEXTS + 39], "a full list keeps no more, and makes them all the same");
    for (int i = 0; i < KEPT_TEXTS + 40; i++) r_tex_free(&shown[i]);
    text_forget();
    expect(!live && !K.n, "and all of them go");
}

/* The middle of a letter is that of what's drawn of it (people_picture() puts it in the middle of a circle) */
static void middles(Font *f)
{
    for (const char *c = "AHBTMZ"; *c; c++) {
        char letter[2] = { *c };
        float x, y;
        int w, h, x0 = 9999, x1 = 0, y0 = 9999, y1 = 0;
        kept_forget(NULL);
        Tex *t = text_render(f, 92, letter, 0, &w, &h);
        for (int i = 0; i < w * h; i++) {
            if (last[i] < 128) continue;
            if (i % w < x0) x0 = i % w;
            if (i % w > x1) x1 = i % w;
            if (i / w < y0) y0 = i / w;
            if (i / w > y1) y1 = i / w;
        }
        text_middle(f, 92, letter, &x, &y);
        expect(fabsf(x - (x0 + x1 + 1) / 2.0f) < 0.8f && fabsf(y - (y0 + y1 + 1) / 2.0f) < 1.3f, letter);
        r_tex_free(&t);
    }
}

int main(int argc, char **argv)
{
    char path[1024];
    snprintf(path, sizeof path, "%s/Inter-Medium.ttf", argc > 1 ? argv[1] : "assets/fonts");
    Font *f = font_load(path);
    snprintf(path, sizeof path, "%s/Inter-Bold.ttf", argc > 1 ? argv[1] : "assets/fonts");
    Font *g = font_load(path);
    if (!f || !g) {
        printf("gfx: no fonts at %s\n", path);
        return 1;
    }
    glyphs();
    cuts(f);
    kept(f, g);
    middles(f);
    Tex *t = text_render(f, 26, "Of a font that goes", 0, NULL, NULL);
    r_tex_free(&t);
    font_free(f);
    font_free(g);
    expect(!live && !K.n, "a font takes its texts with it");
    free(last);
    if (!failures) printf("gfx: ok\n");
    return failures != 0;
}

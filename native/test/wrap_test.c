/* Home+ native: a text broken into lines (gfx.c's text_wrap(), as the Top Shelf and a sheet's words use it), with a
 * stand-in for the renderer. Chinese here is drawn as the font's box for a missing character, one width for each: where
 * a line breaks is the same.
 *   wrap-test <fonts folder> */
#include "gfx.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int render_calls;
Tex *r_tex_alpha(const unsigned char *alpha, int w, int h) /* (the text is laid out, and drawn nowhere) */
{
    (void)alpha;
    Tex *t = calloc(1, sizeof *t);
    if (t) t->w = w, t->h = h;
    render_calls++;
    return t;
}
Tex *r_tex(const unsigned char *rgba, int w, int h) { return r_tex_alpha(rgba, w, h); }
Tex *r_tex_share(Tex *t)
{
    if (t) t->shared++;
    return t;
}
void r_tex_free(Tex **t)
{
    if (*t && (*t)->shared) (*t)->shared--;
    else free(*t);
    *t = NULL;
}

static int failures;

static void expect(int ok, const char *what)
{
    if (!ok) {
        printf("FAIL: %s\n", what);
        failures++;
    }
}

int main(int argc, char **argv)
{
    char path[1024], line[64];
    snprintf(path, sizeof path, "%s/Inter-Medium.ttf", argc > 1 ? argv[1] : "assets/fonts");
    Font *f = font_load(path);
    if (!f) {
        printf("wrap: no font at %s\n", path);
        return 1;
    }
    const float px = 26;
    const char *next;

    /* between words, at the widest that fits; the next line starts after the spaces */
    next = text_wrap(f, px, text_width(f, px, "one two"), "  one two   three four", line, sizeof line, 0);
    expect(!strcmp(line, "one two") && !strcmp(next, "three four"), "words: as many as fit, without the spaces around them");
    next = text_wrap(f, px, 2000, "one two", line, sizeof line, 0);
    expect(!strcmp(line, "one two") && !*next, "a text that fits is one line");
    next = text_wrap(f, px, text_width(f, px, "one"), "extraordinarily long", line, sizeof line, 0);
    expect(!strcmp(line, "extraordinarily") && !strcmp(next, "long"), "a word wider than the line is the line (text_render cuts it)");

    /* the last line there's room for: an ellipsis if the text goes on, and room for it */
    int w = text_width(f, px, "one two\xE2\x80\xA6");
    next = text_wrap(f, px, w, "one two three", line, sizeof line, 1);
    expect(!strcmp(line, "one two\xE2\x80\xA6") && !strcmp(next, "three"), "the last line ends in an ellipsis");
    next = text_wrap(f, px, w - 2, "one two three", line, sizeof line, 1);
    expect(!strcmp(line, "one\xE2\x80\xA6"), "the ellipsis is measured too");
    next = text_wrap(f, px, 2000, "one two", line, sizeof line, 1);
    expect(!strcmp(line, "one two"), "no ellipsis when nothing's left");

    /* Chinese: between two characters, but a line never starts with closing punctuation nor ends with opening */
    const char *zh = "\xE8\xAE\xBE\xE7\xBD\xAE\xE5\x9C\xA8\xE7\x94\xB5\xE8\xA7\x86\xE4\xB8\x8A"; /* 设置在电视上 */
    next = text_wrap(f, px, text_width(f, px, "\xE8\xAE\xBE\xE7\xBD\xAE\xE5\x9C\xA8"), zh, line, sizeof line, 0);
    expect(!strcmp(line, "\xE8\xAE\xBE\xE7\xBD\xAE\xE5\x9C\xA8") && !strcmp(next, "\xE7\x94\xB5\xE8\xA7\x86\xE4\xB8\x8A"),
           "Chinese breaks between two characters");
    next = text_wrap(f, px, text_width(f, px, "\xE8\xAE\xBE\xE7\xBD\xAE"), "\xE8\xAE\xBE\xE7\xBD\xAE\xEF\xBC\x8C\xE7\x94\xB5\xE8\xA7\x86",
                     line, sizeof line, 0); /* 设置，电视: not 设置 then ，电视 */
    expect(!strcmp(line, "\xE8\xAE\xBE") && !strncmp(next, "\xE7\xBD\xAE", 3), "a comma isn't at a line's start");
    next = text_wrap(f, px, text_width(f, px, "\xE8\xAE\xBE\xE7\xBD\xAE\xE3\x80\x8C"),
                     "\xE8\xAE\xBE\xE7\xBD\xAE\xE3\x80\x8C\xE7\x94\xB5\xE8\xA7\x86\xE3\x80\x8D", line, sizeof line, 0); /* 设置「电视」 */
    expect(!strcmp(line, "\xE8\xAE\xBE\xE7\xBD\xAE") && !strncmp(next, "\xE3\x80\x8C", 3), "an opening quote isn't at a line's end");
    next = text_wrap(f, px, text_width(f, px, "Home+"), "Home+\xE8\xAE\xBE\xE7\xBD\xAE", line, sizeof line, 0); /* Home+设置 */
    expect(!strcmp(line, "Home+") && !strcmp(next, "\xE8\xAE\xBE\xE7\xBD\xAE"), "and between a name and a Chinese character");

    /* a line longer than its buffer: cut between two characters, and the next line goes on from there */
    char small[8];
    next = text_wrap(f, px, 2000, "\xE7\x94\xB5\xE8\xA7\x86\xE7\x94\xB5", small, sizeof small, 0); /* 电视电 */
    expect(!strcmp(small, "\xE7\x94\xB5") && !strcmp(next, "\xE8\xA7\x86\xE7\x94\xB5"), "a buffer's worth of Chinese, whole characters");
    next = text_wrap(f, px, 2000, "abcdefghij", small, sizeof small, 0);
    expect(!strcmp(small, "abcd") && !strcmp(next, "efghij"), "a word longer than the buffer goes on in the next line");
    next = text_wrap(f, px, 2000, "\xC3\xA9\xC3\xA9\xC3\xA9\xC3\xA9", small, sizeof small, 0); /* éééé */
    expect(!strcmp(small, "\xC3\xA9\xC3\xA9") && !strcmp(next, "\xC3\xA9\xC3\xA9"), "and isn't cut inside a character");

    /* toggling Traditional Chinese fallback preference keeps CJK measurement and wrapping valid */
    font_prefer_tc(1);
    expect(text_width(f, px, "\xE8\xA8\xAD\xE5\xAE\x9A") > 0, "Traditional Chinese preference measures text"); /* 設定 */
    font_prefer_tc(0);

    /* tiny buffer cap <= 4 does not underflow or crash */
    char tiny[4] = "xyz";
    next = text_wrap(f, px, 200, "hello world", tiny, sizeof tiny, 1);
    expect(tiny[0] == 0 && !strcmp(next, "hello world"), "cap <= 4 returns cleanly without underflow");

    /* text_render width matches text_width for LTR, RTL, mixed, and truncated strings */
    int rw = 0, rh = 0;
    int tw = text_width(f, px, "Hello World");
    Tex *t;
    render_calls = 0;
    t = text_render(f, px, "Hello World", 0, &rw, &rh);
    r_tex_free(&t);
    expect(render_calls == 1 && rw == tw && rh > 0, "LTR text_render width matches text_width");
    rw = rh = 0;
    t = text_render(f, px, "Hello World", tw + 10, &rw, &rh);
    r_tex_free(&t);
    expect(rw == tw && rh > 0, "LTR text_render with max_w skips redundant layout identically");
    rw = rh = 0;
    t = text_render(f, px, "Hello World", tw / 2, &rw, &rh);
    r_tex_free(&t);
    expect(rw > 0 && rw <= tw / 2 + 4 && rh > 0, "truncated text_render respects max_w");
    rw = rh = 0;
    t = text_render(f, px, "\xD7\xA9\xD7\x9C\xD7\x95\xD7\x9D 123", 400, &rw, &rh); /* שלום 123 */
    r_tex_free(&t);
    expect(rw > 0 && rh > 0, "RTL + digits text_render lays out cleanly");

    font_free(f);
    printf(failures ? "wrap: %d failed\n" : "wrap: all passed\n", failures);
    return failures != 0;
}

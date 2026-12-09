/* Home+ native: how wide the launcher draws a text. gfx.c as the launcher has it, with a stand-in for the
 * renderer. For tools/locales.mjs check --width (does a translation fit where its English is drawn?), and
 * a test of its own: every text in the list of places (test/text-places.tsv) fits its place, and is drawn.
 *   text-width <fonts folder> < lines          prints each line's width in pixels
 *   text-width <fonts folder> --fit < lines    fails if one is wider than its limit
 * A line is a place's, as that list has it: font<TAB>size<TAB>limit<TAB>words, "\n", "\t" and "\\" in the
 * words written so; one that starts with "#" says something about the file. */
#include "gfx.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

Tex *r_tex(const unsigned char *rgba, int w, int h) /* (no screen here: the text is laid out, and drawn nowhere) */
{
    (void)rgba, (void)w, (void)h;
    return NULL;
}

/* The font of that name in the folder, loaded once. */
static Font *font_named(const char *dir, const char *name)
{
    static struct { char name[48]; Font *f; } fonts[8];
    for (size_t i = 0; i < sizeof fonts / sizeof *fonts; i++) {
        if (fonts[i].f && !strcmp(fonts[i].name, name)) return fonts[i].f;
        if (fonts[i].f) continue;
        char path[1024];
        if (strchr(name, '/') || strlen(name) >= sizeof fonts[i].name) return NULL;
        snprintf(path, sizeof path, "%s/%s", dir, name);
        snprintf(fonts[i].name, sizeof fonts[i].name, "%s", name);
        return fonts[i].f = font_load(path);
    }
    return NULL;
}

/* The words as they were before they were written on a line. */
static void unescape(char *s)
{
    char *out = s;
    for (; *s; s++) {
        if (*s == '\\' && s[1]) {
            s++;
            *out++ = *s == 'n' ? '\n' : *s == 't' ? '\t' : *s;
        } else *out++ = *s;
    }
    *out = 0;
}

int main(int argc, char **argv)
{
    if (argc < 2) {
        fprintf(stderr, "usage: text-width <fonts folder> [--fit] < lines of font<TAB>size<TAB>limit<TAB>words\n");
        return 2;
    }
    int fit = argc > 2 && !strcmp(argv[2], "--fit"), lines = 0, wide = 0;
    static char line[8192];
    while (fgets(line, sizeof line, stdin)) {
        line[strcspn(line, "\r\n")] = 0;
        if (!line[0] || line[0] == '#') continue;
        char *size = strchr(line, '\t'), *limit = size ? strchr(size + 1, '\t') : NULL, *words = limit ? strchr(limit + 1, '\t') : NULL;
        if (!words) {
            fprintf(stderr, "text-width: not a place: %s\n", line);
            return 2;
        }
        *size++ = *limit++ = *words++ = 0;
        Font *f = font_named(argv[1], line);
        if (!f) {
            fprintf(stderr, "text-width: no font %s in %s\n", line, argv[1]);
            return 2;
        }
        float px = (float)atof(size);
        int max_w = atoi(limit);
        unescape(words);
        int w = text_width(f, px, words); /* (as text_render lays it out, and 4 px of margin) */
        lines++;
        if (!fit) {
            printf("%d\n", w);
            continue;
        }
        text_render(f, px, words, max_w, NULL, NULL); /* drawn too, so the sanitizers see all of it */
        if (max_w > 0 && w - 4 > max_w) {
            printf("text-width: \"%s\" is %d px wide where there's room for %d (%s at %g px)\n", words, w - 4, max_w, line, px);
            wide++;
        }
    }
    if (!fit) return 0;
    if (!lines) {
        printf("text-width: no places\n");
        return 1;
    }
    if (!wide) printf("text-width: all passed\n");
    return wide ? 1 : 0;
}

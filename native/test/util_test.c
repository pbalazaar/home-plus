/* Home+ native: util.c. Which media source an app's Top Shelf shows: by its id or name, and the Jellyfin and
 * Plex apps from Homebrew Channel whose names don't say so. `make -C native test` builds and runs it. */
#include <stdio.h>
#include <string.h>

#include "home.h"

/* what util.c's other helpers reach for, not needed here */
State S;
static Uint32 fake_ticks;
Uint32 SDL_GetTicks(void) { return fake_ticks; }
void net_post(const char *path, const char *body, int tag) {}
void r_tex_free(Tex **t) {}
Tex *text_render(Font *f, float px, const char *utf8, int max_w, int *out_w, int *out_h) { return NULL; }
Tex *text_fit(Font *f, int px, int minimum, const char *s, int limit, int *w, int *h) { return NULL; }

static int failures;

static void check(const char *id, const char *title, int want)
{
    App a;
    memset(&a, 0, sizeof a);
    snprintf(a.id, sizeof a.id, "%s", id);
    snprintf(a.title, sizeof a.title, "%s", title);
    int got = media_source(&a);
    if (got != want) {
        failures++;
        printf("  FAIL: %s (%s) is source %d, not %d\n", id, title, got, want);
    }
}

/* text_fmt into a buffer of cap bytes gives want */
static void fmt(size_t cap, const char *text, const char *want)
{
    char buf[64];
    memset(buf, 'x', sizeof buf);
    text_fmt(buf, cap, "%s", text);
    if (strcmp(buf, want)) {
        failures++;
        printf("  FAIL: \"%s\" in %zu bytes is \"%s\", not \"%s\"\n", text, cap, buf, want);
    }
}

/* A spring comes to rest however far it goes. Scrolled 500 px and more, as the home screen is below its first row, a float's
 * steps are too coarse to come within half a thousandth of a pixel: it stayed short of its target, and Home+ drew on for good */
static void rests(float from, float to, float response, float damping)
{
    static const float REFRESH[] = { 1 / 60.0f, 0.0163f, 0.0171f, 0.02f, 0.0083f }; /* (a frame's time is measured, so it's seldom 1/60) */
    for (size_t r = 0; r < sizeof REFRESH / sizeof *REFRESH; r++) {
        float x = from, v = 0, t = 0;
        int moving = 1;
        while (moving && t < 5) {
            moving = 0;
            spring(&x, &v, to, response, damping, REFRESH[r], &moving);
            t += REFRESH[r];
        }
        if (moving || x != to || v != 0) {
            failures++;
            printf("  FAIL: from %g to %g, %.1f ms a frame, a spring still moves after %.1f s, %g short of it\n", from, to, REFRESH[r] * 1000, t, fabsf(x - to));
        }
    }
}

/* text_truncate_chars into cap bytes with max_chars gives want */
static void trunc_check(size_t cap, int max_chars, const char *text, const char *want)
{
    char buf[128];
    memset(buf, 'x', sizeof buf);
    text_truncate_chars(text, buf, cap, max_chars);
    if (strcmp(buf, want)) {
        failures++;
        printf("  FAIL: trunc(%zu, %d, \"%s\") = \"%s\", want \"%s\"\n", cap, max_chars, text, buf, want);
    }
}

int main(void)
{
    /* text_fmt: a text cut short ends before a character it would cut in two */
    fmt(16, "plain", "plain");
    fmt(4, "abcdef", "abc");
    fmt(5, "\xC3\xA9\xC3\xA9\xC3\xA9", "\xC3\xA9\xC3\xA9");                 /* "ééé" in 4 bytes: "éé" */
    fmt(4, "\xC3\xA9\xC3\xA9\xC3\xA9", "\xC3\xA9");                         /* in 3: "é", not "é" and half of one */
    fmt(6, "\xE8\xAE\xBE\xE7\xBD\xAE\xE7\x94\xB5", "\xE8\xAE\xBE");         /* "设置电" in 5: "设" */
    fmt(7, "\xE8\xAE\xBE\xE7\xBD\xAE\xE7\x94\xB5", "\xE8\xAE\xBE\xE7\xBD\xAE"); /* in 6: "设置", whole */
    fmt(3, "a\xF0\x9F\x93\xBA", "a");                                       /* a four-byte one */
    fmt(1, "abc", "");

    /* text_truncate_chars: word-boundary + UTF-8 cap with ellipsis only when cut */
    trunc_check(64, 20, "Short synopsis.", "Short synopsis.");
    trunc_check(64, 15, "Short synopsis.   ", "Short synopsis.");
    trunc_check(64, 24, "  First line.\n\nSecond line. ", "First line. Second line.");
    trunc_check(64, 10, "one two three four", "one two\xE2\x80\xA6");
    trunc_check(64, 13, "one two three four", "one two three\xE2\x80\xA6");
    trunc_check(64, 13, "hello, world, more words", "hello, world\xE2\x80\xA6");
    trunc_check(64, 3, "\xE8\xAE\xBE\xE7\xBD\xAE\xE5\x9C\xA8\xE7\x94\xB5\xE8\xA7\x86", "\xE8\xAE\xBE\xE7\xBD\xAE\xE5\x9C\xA8\xE2\x80\xA6"); /* 设置在电视 -> 设置在… */
    trunc_check(10, 50, "abcdefghijk", "abcdef\xE2\x80\xA6");
    trunc_check(9, 50, "a\xE8\xAE\xBE\xE7\xBD\xAE\xE7\x94\xB5", "a\xE8\xAE\xBE\xE2\x80\xA6"); /* buffer cut between UTF-8 chars */
    trunc_check(4, 10, "abcdef", "");
    /* by name, as the store's builds differ */
    check("io.strem.tv", "Stremio", SRC_STREMIO);
    check(STREMIO_ORIGIN_APP, "Stremio Origin", SRC_STREMIO); /* (Homebrew Channel's: its Top Shelf is Stremio's too) */
    check("org.jellyfin.webos", "Jellyfin", SRC_JELLYFIN);
    check("cdp-30", "Plex", SRC_PLEX);
    check("com.plexapp.webos", "Plex: Stream Movies & TV", SRC_PLEX);
    check("tv.emby.example", "Emby", SRC_EMBY);
    check("1234", "Emby Theater", SRC_EMBY);
    /* Homebrew Channel's other clients (issue #37: Litefin) */
    check("org.litefin.app", "Litefin", SRC_JELLYFIN);
    check("org.moonfin.webos", "Moonfin", SRC_JELLYFIN);
    check("com.breezyfin.app", "Breezyfin", SRC_JELLYFIN);
    check("com.ocenfin.app", "OcenFin", SRC_JELLYFIN);
    check("com.sostk.nativejelly", "Native Jelly", SRC_JELLYFIN);
    check("com.beb.plxnative", "PlxNative", SRC_PLEX);
    /* and everything else has none */
    check("netflix", "Netflix", SRC_NONE);
    check("org.litefin.app.extra", "Something Else", SRC_NONE);
    check("com.example.assembly", "Assembly", SRC_NONE); /* (not "emby") */
    if (!media_source(NULL)) printf("ok: no app, no source\n");
    else failures++;

    /* parse_hex: strict 6 hex digits */
    Uint8 rgb[3] = { 0 };
    if (!parse_hex("#12aBcF", rgb) || rgb[0] != 0x12 || rgb[1] != 0xab || rgb[2] != 0xcf) {
        printf("  FAIL: valid hex #12aBcF rejected\n");
        failures++;
    }
    if (parse_hex("#123zzz", rgb) || parse_hex("#+12345", rgb) || parse_hex("#12345", rgb) || parse_hex("1234567", rgb)) {
        printf("  FAIL: invalid hex accepted\n");
        failures++;
    }

    static const char *const letters[][2] = { { "anna", "A" }, { "  Bea", "B" }, { "\xC3\xA9lodie", "\xC3\x89" }, { "\xC3\x9F", "\xC3\x9F" },
        { "\xD0\xB6\xD0\xB0", "\xD0\x96" }, { "\xD1\x8F", "\xD0\xAF" }, { "\xD1\x91", "\xD0\x81" }, { "\xC5\xBE", "\xC5\xBD" }, { "\xC5\xBD", "\xC5\xBD" },
        { "\xCF\x89", "\xCE\xA9" }, { "\xC4\x8D", "\xC4\x8C" }, { "\xC5\x82", "\xC5\x81" }, { "\xE7\x8E\x8B", "\xE7\x8E\x8B" }, { "7", "7" }, { "", "" }, { "\xE7\x8E", "" } };
    for (size_t i = 0; i < sizeof letters / sizeof *letters; i++) {
        char first[8];
        first_letter(letters[i][0], first, sizeof first);
        if (strcmp(first, letters[i][1])) { printf("  FAIL: first_letter \"%s\": \"%s\"\n", letters[i][0], first); failures++; }
    }

    /* name_cmp: whatever the case and accents; other scripts after Latin, broken UTF-8 read no further than its end */
    static const char *const names[] = { "", "3sat", "Apple TV", "arte", "\xC3\x89toile", "Eurosport", "\xC5\x81\xC3\xB3" "dka", "Netflix",
        "Netflix Kids", "\xE1\xBB\xA8ng d\xE1\xBB\xA5ng", "YouTube", "\xC5\xBD" "elva", "\xD0\x81\xD0\xBB\xD0\xBA\xD0\xB0", "\xD0\x96\xD1\x83\xD0\xBA" };
    for (int i = 0; i < (int)(sizeof names / sizeof *names); i++)
        for (int k = 0; k < (int)(sizeof names / sizeof *names); k++) {
            int d = name_cmp(names[i], names[k]);
            if ((d > 0) - (d < 0) != (i > k) - (i < k)) { printf("  FAIL: name_cmp \"%s\", \"%s\": %d\n", names[i], names[k], d); failures++; }
        }
    if (name_cmp("NETFLIX", "netflix") || name_cmp("\xC3\x89toile", "etoile") || name_cmp("\xD0\x96", "\xD0\xB6")) {
        printf("  FAIL: name_cmp tells cases or accents apart\n");
        failures++;
    }
    char *broken = strdup("a\xE2\x82"); /* on the heap: the sanitizer sees a read past its end */
    if (!name_cmp(broken, "a") || name_cmp(broken, broken)) { printf("  FAIL: name_cmp on broken UTF-8\n"); failures++; }
    free(broken);

    /* toast_on: wraparound-safe across 2^32 ms uptime */
    Tex dummy_tex = { 1, 10, 10, 1 };
    S.toast_tex = &dummy_tex;
    fake_ticks = 0xFFFFFFF0u;
    S.toast_until = fake_ticks + 1000u; /* wraps past 0 */
    if (!toast_on()) { printf("  FAIL: toast_on failed across wraparound\n"); failures++; }
    fake_ticks = 0x00000100u;
    if (!toast_on()) { printf("  FAIL: toast_on failed just after wraparound\n"); failures++; }
    fake_ticks = 0x00000400u;
    if (toast_on()) { printf("  FAIL: toast_on stayed on after expiry\n"); failures++; }
    fake_ticks = 0x80000100u;
    S.toast_until = fake_ticks; /* cancelled toast */
    if (toast_on()) { printf("  FAIL: cancelled toast stayed on past 2^31 ms\n"); failures++; }
    S.toast_tex = NULL;

    /* spring/approach fast-path on already-settled values */
    float sx = 1.0f, sv = 0.0f, av = 0.5f;
    int moving = 0;
    spring(&sx, &sv, 1.0f, 0.35f, 0.7f, 0.016f, &moving);
    approach(&av, 0.5f, 10.0f, 0.016f, &moving);
    if (moving || sx != 1.0f || sv != 0.0f || av != 0.5f) {
        printf("  FAIL: settled spring/approach marked moving\n");
        failures++;
    }
    spring(&sx, &sv, 0.0f, 0.35f, 0.7f, 0.016f, &moving);
    if (!moving || sx == 1.0f) {
        printf("  FAIL: active spring did not advance\n");
        failures++;
    }

    for (int row = 1; row <= 24; row++) { /* the home screen's scroll, to each row and back up one, then a tile's size */
        rests(0, 380 - (825 + row * 230), 0.5f, 1);
        rests(380 - (825 + row * 230), 380 - (825 + (row - 1) * 230), 0.5f, 1);
    }
    rests(0, 1, 0.35f, 0.7f);
    rests(1, 0, 0.35f, 0.7f);

    printf(failures ? "util: %d failed\n" : "util: all passed\n", failures);
    return failures != 0;
}

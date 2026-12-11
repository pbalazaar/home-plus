/* Home+ native: util.c. Which media source an app's Top Shelf shows: by its id or name, and the Jellyfin and
 * Plex apps from Homebrew Channel whose names don't say so. `make -C native test` builds and runs it. */
#include <stdio.h>
#include <string.h>

#include "home.h"

/* what util.c's other helpers reach for, not needed here */
State S;
Uint32 SDL_GetTicks(void) { return 0; }
void net_post(const char *path, const char *body, int tag) {}
void r_tex_free(Tex **t) {}
Tex *text_render(Font *f, float px, const char *utf8, int max_w, int *out_w, int *out_h) { return NULL; }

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
    check("com.beb.plxnative", "PlxNative", SRC_PLEX);
    /* and everything else has none */
    check("netflix", "Netflix", SRC_NONE);
    check("org.litefin.app.extra", "Something Else", SRC_NONE);
    check("com.example.assembly", "Assembly", SRC_NONE); /* (not "emby") */
    if (!media_source(NULL)) printf("ok: no app, no source\n");
    else failures++;

    printf(failures ? "util: %d failed\n" : "util: all passed\n", failures);
    return failures != 0;
}

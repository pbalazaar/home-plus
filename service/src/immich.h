/* Home+ native service: the wallpaper from an Immich album (immich.app), another of its photos as often as the owner
 * wants. The album comes by its share link, pasted on the phone's page, which lets Home+ see that album and nothing
 * else. What's asked of the server is what Immich's own page for a link asks (docs/plans/2026-12-25-immich-wallpaper-design.md).
 *
 * config.json's "immich": {server, key or slug, album, name, at, asset, changed}. No file but the picture on show
 * (wallpaper.c) is kept. Nothing of the link, the server or the album's name is logged. */
#ifndef HOMEPLUS_SVC_IMMICH_H
#define HOMEPLUS_SVC_IMMICH_H

#include <stdint.h>

#include "cJSON.h"
#include "lang.h"
#include "loop.h"
#include "wallpaper.h"
#include "work.h"

typedef struct Immich Immich;

typedef struct {
    Loop *loop;
    WorkPool *work;
    Wallpaper *wallpaper;
    int (*in_front)(void *ctx);                      /* Home+ is what the TV shows; NULL: always */
    int (*busy)(void *ctx);                          /* the phone's page is open for a wallpaper: none comes by itself; NULL: never */
    cJSON *(*read_config)(void *ctx);                /* NULL: config_read() */
    int (*write_config)(const cJSON *cfg, void *ctx); /* NULL: config_write() */
    int64_t (*monotonic)(void);                      /* what the waits after a failure go by; NULL: monotonic_ms() */
    void *ctx;
} ImmichOpts;

/* How a change went. err: NULL, or why there's no new picture, to be shown (the callback frees it). */
typedef void (*ImmichDoneFn)(LangProblem *err, void *ctx);
/* Whether who asked still wants it (the phone's page is still open), looked at before anything is kept */
typedef int (*ImmichWantedFn)(void *ctx);

Immich *immich_new(const ImmichOpts *opts);
void immich_free(Immich *im);
void immich_start(Immich *im); /* pictures change by themselves from now on */

/* The album behind a share link, and its first picture. Tried first: the album or the picture there was stays unless
 * all of it works. A later call, immich_forget(), or a picture from a phone (which calls that) goes before one still on
 * its way. done is called once, some before this returns. */
void immich_use(Immich *im, const char *link, ImmichWantedFn wanted, void *wanted_ctx, ImmichDoneFn done, void *ctx);
void immich_next(Immich *im, ImmichDoneFn done, void *ctx); /* the next picture, now; asked for twice, it's one */
int immich_forget(Immich *im);                              /* no album any more; the picture stays. -1: not written */
char *immich_album(Immich *im);                             /* its name (it may be ""), or NULL with no album; caller frees */
void immich_person(Immich *im);                             /* another person is in use: the album is theirs, or there's none */
void immich_seen(Immich *im);                               /* Home+ came to the front */

/* ---- its pieces, for the tests */

typedef struct {
    char server[1024]; /* "https://photos.example.com": what's before /share/ */
    char id[256];      /* the key, or the name its owner gave the link */
    int slug;          /* it's a name: /s/<slug> */
} ImmichLink;

int immich_link(const char *text, ImmichLink *out);        /* a share link in what was pasted: 1, or 0 if there's none */
int64_t immich_step(int64_t n);                            /* from one of n places to the next: each once before one again */
int immich_minutes(const cJSON *prefs);                    /* how often: 15, 60 or IMMICH_DAY */
int immich_due(int64_t now, int64_t last, int minutes);    /* by the TV's clock, in ms */
int64_t immich_wait(int failed);                           /* minutes until it tries again, after so many that failed before this one */
int immich_look(Immich *im);                               /* what a timer does each minute: a change, if one's due. 0: there's no album */

#define IMMICH_DAY 1440

#endif /* HOMEPLUS_SVC_IMMICH_H */

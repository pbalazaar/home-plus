/* Home+ native service: the owner's own picture, behind apps that have no artwork. One file,
 * wallpaper.jpg beside config.json: a JPEG, since the service has nothing to make one from another picture with. A phone
 * sends it through the keys page, already cut to the screen's shape and no larger than it; or it comes from an Immich
 * album (immich.c) as that server makes it, for the launcher to shrink. Its address carries its version, so a new
 * picture is a new address. */
#ifndef HOMEPLUS_SVC_WALLPAPER_H
#define HOMEPLUS_SVC_WALLPAPER_H

#include <stddef.h>
#include <stdint.h>

#include "cJSON.h"
#include "lang.h"

/* The largest file taken: a phone's (a 1920x1080 picture at quality 0.9 is a few hundred KB), and an album's. */
#define WALLPAPER_MAX_BYTES   (4 * 1024 * 1024)
#define WALLPAPER_ALBUM_BYTES (8 * 1024 * 1024)

typedef struct Wallpaper Wallpaper;

typedef struct {
    const char *dir;            /* NULL -> config_dir_path() */
    void (*changed)(void *ctx); /* one was saved or removed */
    void *ctx;
} WallpaperOpts;

/* dir is copied; changed may be NULL. */
Wallpaper *wallpaper_new(const WallpaperOpts *opts);
void wallpaper_free(Wallpaper *w);

/* Each person has their own (people.h): from now on it's this one's. from: they have the one that person has, till they change
 * it. gone: their file goes. */
void wallpaper_person(Wallpaper *w, const char *id);
void wallpaper_person_new(Wallpaper *w, const char *id, const char *from);
void wallpaper_person_gone(Wallpaper *w, const char *id);

int wallpaper_is_set(Wallpaper *w);
cJSON *wallpaper_status(Wallpaper *w);                             /* {"set":bool,"path":"/wallpaper/<version>" or ""}; caller frees */
LangProblem *wallpaper_save(Wallpaper *w, const void *data, size_t len); /* NULL: kept; else why not (caller frees) */
/* The same for one from an album, if it fits: a JPEG the launcher opens, large enough for a TV once it's cut */
LangProblem *wallpaper_save_album(Wallpaper *w, const void *data, size_t len);
typedef enum { WALLPAPER_FITS, WALLPAPER_NOT_JPEG, WALLPAPER_TOO_LARGE, WALLPAPER_TOO_SMALL } WallpaperFit;
WallpaperFit wallpaper_album_fit(const void *data, size_t len);    /* (on any thread) */
int wallpaper_remove(Wallpaper *w);                                /* 0, or -1 when the file can't be removed */
uint8_t *wallpaper_read(Wallpaper *w, const char *version, size_t *len); /* only the one there is now; caller frees */
int wallpaper_jpeg_size(const uint8_t *buf, size_t len, int *w, int *h); /* 1 if it's a JPEG the launcher opens */
int wallpaper_cut(int w, int h, int out[6]);                       /* sx, sy, sw, sh, w, h; 0 if it's too small */
const char *wallpaper_cut_js(void);                                /* the page's script's cut(), as text */

#endif /* HOMEPLUS_SVC_WALLPAPER_H */

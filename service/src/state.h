/* Home+'s service: its parts, and what the files that tie them together share.
 *   main.c      starts it
 *   parts.c     makes each part and joins it to the others
 *   api.c       the HTTP API (the launcher, the overlay's QML, LG's key filter)
 *   methods.c   the luna methods
 *   open.c      opens apps, and plays titles in them
 *   shelf.c     what the Top Shelf shows
 *   language.c  the language Home+ is in, and the files the launcher reads
 *   prefs.c     the launcher's preferences
 * Only the loop's thread touches any of this. */
#ifndef HOMEPLUS_SVC_STATE_H
#define HOMEPLUS_SVC_STATE_H

#include "ambient.h"
#include "apps.h"
#include "artwork_fallback.h"
#include "cJSON.h"
#include "control.h"
#include "emby.h"
#include "events.h"
#include "home.h"
#include "http_server.h"
#include "images.h"
#include "immich.h"
#include "inputs.h"
#include "jellyfin.h"
#include "keys.h"
#include "lang.h"
#include "loop.h"
#include "overlay.h"
#include "people.h"
#include "plex.h"
#include "recommendations.h"
#include "settings.h"
#include "speech.h"
#include "stremio.h"
#include "stremio_origin.h"
#include "stremio_server.h"
#include "tmdb.h"
#include "trakt.h"
#include "updates.h"
#include "wallpaper.h"
#include "work.h"
#include "youtube.h"

typedef struct {
    Loop *loop;
    WorkPool *work;
    HttpServer *http;
    int port;
    char token[49];          /* the API's: another at each start */
    const char *service_id;  /* its name on the bus */
    char service_dir[1024];  /* the folder it was installed in */
    char installed[1024];    /* the launcher's, beside it: webOS puts them in services/ and applications/ */
    char app_dir[1024];      /* the same, but for tests that have it elsewhere */

    Events *events;
    Inputs *inputs;
    Apps *apps;
    Images *images;
    Speech *speech;
    Home *home;
    Trakt *trakt;
    YouTube *youtube;
    Tmdb *tmdb;
    ArtworkFallback *artwork;
    Recommendations *recommendations;
    Jellyfin *jellyfin;
    Plex *plex;
    Emby *emby;
    Stremio *stremio;
    StremioServer *stremio_server;
    StremioOrigin *origin;
    Wallpaper *wallpaper;
    Immich *immich;
    KeysPage *keys;
    Ambient *ambient;
    Control *control;
    Overlay *overlay;
    Updates *updates;
    Settings *settings;
} State;

extern State S;

/* parts.c */
void parts_new(void);                     /* makes them; nothing is asked of the TV yet */
void parts_start(void);                   /* what they listen to and their timers, once the bus is up */
void emit(const char *event);             /* tells the launcher (GET /api/events) */
cJSON *accounts_status(void);             /* {"stremio","trakt","jellyfin",...}: each one's status; the caller frees it */
/* The people of the household (people.h), each saved at once; NULL, or why not (the caller frees it). Someone who comes into use,
 * as someone new does, brings their sign-ins and their lists: the launcher hears "people". */
LangProblem *person_use(const char *id);
void person_chosen(int asked); /* "Who's Watching?", asked for the TV's coming on number `asked`, is answered */
/* A picture is a form's text (faces.h), "" for none sent: whoever has one keeps it */
LangProblem *person_add(const char *mine, const char *mine_picture, const char *name, const char *picture, int stay); /* stay: not in use yet */
LangProblem *person_edit(const char *id, const char *name, const char *picture);
LangProblem *person_no_picture(const char *id);
LangProblem *person_color(const char *id, int color);
LangProblem *person_remove(const char *id);
LangProblem *config_save(const cJSON *c); /* NULL once config.json is written, else why it isn't (the caller frees it) */

/* api.c */
void api_headers(HttpReq *req, void *ctx); /* before a request's body: whether it may be a large one */
void api_handle(HttpReq *req, void *ctx);

/* methods.c */
void methods_register(void);

/* open.c. Every callback is called once. */
typedef void (*OpenCb)(cJSON *answer, void *ctx);              /* webOS's own answer; the callback frees it */
typedef void (*ReplyCb)(int status, cJSON *answer, void *ctx); /* an HTTP answer; the callback frees it */
/* params, toast (a line over the app once it's up) and recommendation (a Top Shelf card's id) may be NULL */
void open_app(const char *id, const cJSON *params, const char *toast, const char *recommendation, OpenCb cb, void *ctx);
void open_resume(const cJSON *body, ReplyCb cb, void *ctx);    /* OK on a Continue Watching card: {app, source, id, fromStart} */
void open_pair_origin(ReplyCb cb, void *ctx);                  /* opens Stremio Origin and asks it for a pairing code */
void open_nothing(void);                                       /* no title is waited for any more */
void open_foreground(const char *app_id);                      /* another app is in front */

/* shelf.c. The callback frees what it's given. */
typedef void (*ShelfCb)(cJSON *answer, void *ctx);
void shelf_featured(const char *app_id, ShelfCb cb, void *ctx); /* what's on an app, for its page */
void shelf_continue(ShelfCb cb, void *ctx);                     /* Continue Watching: Stremio's and Trakt's */
int shelf_is_media(const char *source);                         /* "jellyfin", "plex" or "emby" */
void shelf_media(const char *source, ShelfCb cb, void *ctx);    /* a media server's own */
void shelf_proxy(cJSON *item, const char *key, const char *fallback); /* item[key], a picture's address, through /img/ */
cJSON *shelf_title(const char *source, const char *id);         /* as it is in the list last shown, to be freed; NULL: it isn't */
void shelf_again(void);                                         /* an app's list is another now: it's asked for as the launcher next wants it */
void shelf_person(void);                                        /* another person is in use: their lists */
void shelf_person_gone(const char *id);
void shelf_forget(void);                                        /* someone signed out: no list is kept from before */

/* language.c */
int launcher_file(const char *name, const char *stand_in, const char *text); /* 1 once a file the launcher reads is written */
int launcher_file_data(const char *name, const char *stand_in, const void *data, size_t len); /* ...of bytes that aren't text */
int token_write(void);
void language_write(void);
void language_use(void);                      /* at start: before anything is said */
void language_watch(void);                    /* the TV's menu language, now and as it changes */
cJSON *language_state(void);                  /* the caller frees it */
LangProblem *language_set(const cJSON *body); /* NULL, or why not (the caller frees it) */
void language_person(void);                   /* another person is in use: theirs */

/* prefs.c */
typedef void (*PrefsCb)(cJSON *prefs, const LangProblem *err, void *ctx); /* prefs is the callback's to free; NULL with err */
cJSON *prefs_now(void);                                       /* as they stand, spoken guidance as the TV has it */
LangProblem *prefs_set(const cJSON *changes);                 /* NULL, or why not (the caller frees it) */
void prefs_save(const cJSON *changes, PrefsCb cb, void *ctx); /* spoken guidance is tried first */
void prefs_leaving(cJSON *cfg);                               /* before another person comes into use: spoken guidance is written down as it is */
void prefs_person(void);                                      /* ...and once they have: theirs */
cJSON *prefs_for_overlay(const cJSON *prefs, void *ctx);      /* those the Control Center over other apps goes by */
int prefs_want_frames(const cJSON *prefs, void *ctx);         /* its glass shows the video */

#endif /* HOMEPLUS_SVC_STATE_H */

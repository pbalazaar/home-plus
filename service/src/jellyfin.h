/* Home+ native service: Jellyfin Quick Connect sign-in, Continue Watching, and PlayNow. */
#ifndef HOMEPLUS_SVC_JELLYFIN_H
#define HOMEPLUS_SVC_JELLYFIN_H

#include <stdint.h>

#include "cJSON.h"
#include "lang.h"
#include "loop.h"
#include "media_server.h"
#include "work.h"

typedef struct Jellyfin Jellyfin;
typedef uint64_t JellyfinPlayId;

typedef struct {
    int session_ms;  /* <=0 -> 25000 ms */
    int start_ms;    /* <=0 -> 15000 ms */
    int poll_ms;     /* <=0 -> 1000 ms */
    int register_ms; /* <=0 -> 4000 ms */
    const char *app; /* the app that was opened, read during the call only; NULL: any but Native Jelly */
} JellyfinPlayOpts;

/* Async callbacks (always invoked on the Loop thread, never re-entrantly).
 * Returned status cJSON* is owned by callback (caller frees with cJSON_Delete). */
typedef void (*JellyfinStatusCb)(Loop *loop, cJSON *status, const char *err, void *ctx);
typedef int (*JellyfinStillWantedFn)(void *ctx);
/* started: 1 once it plays, 0 if it doesn't; JELLYFIN_OTHERS if the app is signed in as someone else than the person in use
 * here (jellyfin_app_user()), where it would play as theirs: only asked where Home+ has more than one person. */
#define JELLYFIN_OTHERS (-1)
typedef void (*JellyfinPlayCb)(Loop *loop, int started, void *ctx);

Jellyfin *jellyfin_new(Loop *loop, WorkPool *work, const MediaHooks *hooks);
void jellyfin_free(Jellyfin *jf);

/* Underlying MediaServer (for test seams / diagnostics). */
MediaServer *jellyfin_server(Jellyfin *jf);

/* Synchronous status: { connected, server, user, serverUrl, pending, notFound, error }.
 * Caller frees returned cJSON with cJSON_Delete. */
cJSON *jellyfin_status(Jellyfin *jf);

/* Whom the app on this TV was signed in as, at the last JELLYFIN_OTHERS */
const char *jellyfin_app_user(const Jellyfin *jf);

/* Another person is in use (their sign-in is in config.json by now): nothing of the one before stays here. */
void jellyfin_switched(Jellyfin *jf);

/* Synchronous setServer: validates & persists jellyfinServer, clears error/notFound.
 * Returns updated status JSON (caller frees), or NULL on invalid URL (setting *err_out). */
cJSON *jellyfin_set_server(Jellyfin *jf, const char *url, LangProblem **err_out);

/* Async Quick Connect link flow, sign-out, Continue Watching list, and known title lookup. */
int jellyfin_start_link(Jellyfin *jf, JellyfinStatusCb cb, void *ctx);
int jellyfin_disconnect(Jellyfin *jf, JellyfinStatusCb cb, void *ctx);
int jellyfin_items(Jellyfin *jf, int fresh, MediaItemsCb cb, void *ctx);
int jellyfin_known(Jellyfin *jf, const char *title_id, MediaKnownCb cb, void *ctx);

/* Async PlayNow on this TV's Jellyfin app.
 * still_wanted may be NULL (treated as always wanted).
 * opts may be NULL (uses 25000 / 15000 / 1000 / 4000 ms defaults).
 * Returns play handle (>0) cancellable via jellyfin_play_cancel(), or 0 on OOM/error. */
JellyfinPlayId jellyfin_play_on_tv(Jellyfin *jf, const char *item_id, int from_start,
                                   JellyfinStillWantedFn still_wanted, void *wanted_ctx,
                                   const JellyfinPlayOpts *opts,
                                   JellyfinPlayCb cb, void *cb_ctx);
void jellyfin_play_cancel(Jellyfin *jf, JellyfinPlayId id);

/* Test seam: override Quick Connect poll interval (default 3000 ms). */
void jellyfin_set_link_poll_ms(Jellyfin *jf, int poll_ms);

#endif /* HOMEPLUS_SVC_JELLYFIN_H */

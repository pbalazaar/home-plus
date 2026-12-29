/* Home+ native service: Plex PIN sign-in, server discovery/ranking, and Continue Watching. */
#ifndef HOMEPLUS_SVC_PLEX_H
#define HOMEPLUS_SVC_PLEX_H

#include "cJSON.h"
#include "loop.h"
#include "media_server.h"
#include "work.h"

typedef struct Plex Plex;

/* Async callbacks (always invoked on the Loop thread, never re-entrantly).
 * Returned cJSON * objects are owned by the callback (caller frees with cJSON_Delete). */
typedef void (*PlexStatusCb)(Loop *loop, cJSON *status, const char *err, void *ctx);
/* With err, items are the last list, as the server couldn't be asked for a new one, or NULL if there's none. */
typedef void (*PlexItemsCb)(Loop *loop, cJSON *items, const char *err, void *ctx);

Plex *plex_new(Loop *loop, WorkPool *work, const MediaHooks *hooks);
void plex_free(Plex *plex);

/* Synchronous status: { connected, server, user, pending, error }. Caller frees. */
cJSON *plex_status(Plex *plex);

/* Synchronous disconnect: removes config.plex, clears pending/error/cache/timers.
 * Returns updated status JSON (caller frees), or NULL and why in *err (caller frees) when config.json can't be written:
 * then it's still signed in. */
/* Another person is in use (their sign-in is in config.json by now): nothing of the one before stays here. */
void plex_switched(Plex *p);

cJSON *plex_disconnect(Plex *plex, LangProblem **err);

/* Async PIN sign-in startLink & Continue Watching (with /library/onDeck 404 fallback). */
int plex_start_link(Plex *plex, PlexStatusCb cb, void *ctx);
int plex_items(Plex *plex, PlexItemsCb cb, void *ctx);

/* Pure URI validator honoring HOMEPLUS_PLEX_CLIENTS / HOMEPLUS_PLEX_STRICT SSRF rules. */
int plex_valid_server_uri(const Plex *plex, const char *uri);

/* Test seam: override PIN poll interval (default 3000 ms). */
void plex_set_link_poll_ms(Plex *plex, int poll_ms);

#endif /* HOMEPLUS_SVC_PLEX_H */

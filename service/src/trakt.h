/* Home+ native service: Trakt.tv OAuth device flow, automatic token refresh,
 * and paused playback Continue Watching. */
#ifndef HOMEPLUS_SVC_TRAKT_H
#define HOMEPLUS_SVC_TRAKT_H

#include "cJSON.h"
#include "lang.h"
#include "loop.h"
#include "work.h"

typedef struct Trakt Trakt;

/* status is borrowed (valid only during cb) or NULL on error; error is NULL on success. */
typedef void (*TraktStatusCb)(const cJSON *status, const char *error, void *ctx);
/* items is a borrowed cJSON array of normalized Continue Watching items. With an error it's the last list, as Trakt
 * couldn't be asked for a new one, or NULL if there's none. */
typedef void (*TraktPlaybackCb)(const cJSON *items, const char *error, void *ctx);

Trakt *trakt_new(Loop *loop, WorkPool *work);
/* Requests under way still call their callback once, with error "cancelled". */
void trakt_free(Trakt *t);

/* Returns newly allocated {"configured":bool,"connected":bool,"pending":null|{"code","url"}}.
 * Caller must free with cJSON_Delete(). */
cJSON *trakt_status_json(Trakt *t);
int trakt_is_configured(Trakt *t);
int trakt_is_connected(Trakt *t);

/* Saves trimmed clientId and optional clientSecret to config.json. Returns newly allocated status JSON (caller frees),
 * or NULL and why in *err (caller frees) when it can't be written. */
cJSON *trakt_setup(Trakt *t, const char *client_id, const char *client_secret, LangProblem **err);

/* Starts Trakt OAuth device flow (/oauth/device/code + background /oauth/device/token polling). */
void trakt_start_device(Trakt *t, TraktStatusCb cb, void *ctx);

/* Removes saved tokens, stops polling, clears cache. Returns newly allocated status JSON, or NULL and why in *err (caller
 * frees) when config.json can't be written: then it's still signed in. */
/* Another person is in use (their sign-in is in config.json by now): nothing of the one before stays here. */
void trakt_switched(Trakt *t);

cJSON *trakt_disconnect(Trakt *t, LangProblem **err);

/* Fetches paused playback (/sync/playback?extended=full&limit=20) with 60 s cache,
 * automatic refresh 1 h before expiry, 401 auto-disconnect, and stale cache fallback on error.
 * Callers who ask while it's being fetched share that answer. */
void trakt_playback(Trakt *t, TraktPlaybackCb cb, void *ctx);

/* Pure conversion of a single Trakt /sync/playback item to Home+'s Continue Watching shape.
 * Returns newly allocated cJSON object or NULL if invalid. Caller frees. */
cJSON *trakt_to_item(const cJSON *entry);

#endif /* HOMEPLUS_SVC_TRAKT_H */

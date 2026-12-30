/* Home+ native service: Stremio API (datastoreGet/login/logout), TV link-code sign-in,
 * item normalization, and Stremio + Trakt Continue Watching merge. */
#ifndef HOMEPLUS_SVC_STREMIO_H
#define HOMEPLUS_SVC_STREMIO_H

#include "cJSON.h"
#include "loop.h"
#include "trakt.h"
#include "work.h"

typedef struct Stremio Stremio;

/* All cJSON pointers passed to async callbacks are borrowed (valid during cb only). */
typedef void (*StremioStatusCb)(const cJSON *status, const char *error, void *ctx);
typedef void (*StremioLoginCb)(int ok, const char *error, void *ctx);
typedef void (*StremioItemsCb)(const cJSON *items, const char *error, void *ctx);
typedef void (*StremioKnownCb)(const cJSON *item, void *ctx);

Stremio *stremio_new(Loop *loop, WorkPool *work);
/* Requests under way still call their callback once: with error "cancelled" (stremio_known: with NULL). */
void stremio_free(Stremio *st);

/* Test seam: override link-code poll interval in ms (default 3000 ms). */
void stremio_set_link_poll_ms(Stremio *st, int poll_ms);

/* HTTP /api/stremio/status shape:
 * {"connected":bool,"user":"...","pending":null|{"code","url","qr"},"error":"..."}. Caller frees. */
cJSON *stremio_status_json(Stremio *st);
/* Luna stremioStatus shape: {"returnValue":true,"connected":bool,"email":"..."}. Caller frees. */
cJSON *stremio_luna_status_json(Stremio *st);
int stremio_is_connected(Stremio *st);

/* TV link-code sign-in (/api/v2/create + 3 s poll /api/v2/read, 10 m TTL). */
void stremio_start_link(Stremio *st, StremioStatusCb cb, void *ctx);

/* Email/password login via Stremio API (Luna stremioLogin). */
void stremio_login(Stremio *st, const char *email, const char *password,
                   StremioLoginCb cb, void *ctx);

/* Signs out here at once (credentials, cache, the code on show), then tells Stremio (best effort) and
 * calls back with the status once it has answered. */
/* Another person is in use (their sign-in is in config.json by now): nothing of the one before stays here. */
void stremio_switched(Stremio *st);

void stremio_sign_out(Stremio *st, StremioStatusCb cb, void *ctx);

/* Fetches Stremio's own Continue Watching list (60 s cache; with an error, the last one, or NULL if there's none). */
void stremio_library_continue(Stremio *st, StremioItemsCb cb, void *ctx);

/* Fetches Stremio + Trakt (if trakt != NULL) in parallel, merges & dedupes newest-first
 * (top 16), updates the known-items table for /api/resume, and passes the merged array to cb. With an error, one of the
 * two couldn't be asked, and is in it with its last list. */
void stremio_continue_watching(Stremio *st, Trakt *trakt, StremioItemsCb cb, void *ctx);

/* How many times one of the two couldn't be asked, with no last list either: if there are more since, the list isn't whole. */
int stremio_failures(const Stremio *st);

/* Looks up a raw (unproxied) Continue Watching item by id from the last merged list.
 * Returns NULL if not present or if id starts with "trakt-". Borrowed pointer. */
const cJSON *stremio_known_get(const Stremio *st, const char *id);

/* Like stremioPlays.known(id): returns cached item immediately if known, else refreshes
 * Continue Watching once and looks it up again. */
void stremio_known(Stremio *st, Trakt *trakt, const char *id,
                   StremioKnownCb cb, void *ctx);

/* Pure helpers. */
void stremio_parse_video_id(const char *video_id, int *season_out, int *episode_out);
/* Normalizes one datastore libraryItem (includes "source":"stremio"). Caller frees. */
cJSON *stremio_to_item(const cJSON *li);
/* Filters, stable-sorts newest-first, caps at 15, and normalizes a datastoreGet array. Caller frees. */
cJSON *stremio_continue_from_lib(const cJSON *lib);
/* Merges Stremio + Trakt arrays, deduping by id (keeping newest lastWatched), stable-sorted
 * newest-first, capped at top 16. Caller frees. */
cJSON *stremio_merge_continue(const cJSON *stremio_items, const cJSON *trakt_items);

#endif /* HOMEPLUS_SVC_STREMIO_H */

/* Home+ native service: Emby AuthenticateByName sign-in, URL normalization,
 * server suggestion, and Continue Watching. */
#ifndef HOMEPLUS_SVC_EMBY_H
#define HOMEPLUS_SVC_EMBY_H

#include <stddef.h>

#include "cJSON.h"
#include "lang.h"
#include "loop.h"
#include "media_server.h"
#include "work.h"

typedef struct Emby Emby;

typedef int (*EmbyStillWantedFn)(void *ctx);

/* Async callbacks (always invoked on the Loop thread, never re-entrantly).
 * On sign-in success: status != NULL (caller frees with cJSON_Delete), err == NULL.
 * On sign-in failure: status == NULL, err != NULL (caller frees with problem_free). */
typedef void (*EmbySignInCb)(Loop *loop, cJSON *status, LangProblem *err, void *ctx);
typedef void (*EmbySuggestCb)(Loop *loop, const char *url, void *ctx);
typedef void (*EmbyStatusCb)(Loop *loop, cJSON *status, const char *err, void *ctx);

Emby *emby_new(Loop *loop, WorkPool *work, const MediaHooks *hooks);
void emby_free(Emby *emby);

/* Underlying MediaServer (for test seams / diagnostics). */
MediaServer *emby_server(Emby *emby);

/* Synchronous status: { connected, server, user, serverUrl }. Caller frees. */
cJSON *emby_status(Emby *emby);
void emby_switched(Emby *emby); /* another person is in use: nothing of the one before stays here */

/* Normalizes a browser-copied Emby URL, trimming /web/... and trailing /emby.
 * Returns 0 on success, -1 on invalid URL (setting *err_out if non-NULL; caller frees). */
int emby_base_url(const char *typed, char *out, size_t cap, LangProblem **err_out);

/* Async POST /emby/Users/AuthenticateByName (redirects strictly disabled; password is
 * never stored, cached, or logged). still_wanted may be NULL (treated as always wanted). */
int emby_sign_in(Emby *emby, const char *url, const char *user, const char *password,
                 EmbyStillWantedFn still_wanted, void *wanted_ctx,
                 EmbySignInCb cb, void *cb_ctx);

/* Async suggest: returns last saved embyServer, else first UDP-discovered URL, else "". */
int emby_suggest(Emby *emby, EmbySuggestCb cb, void *ctx);

/* Async disconnect (POST /emby/Sessions/Logout, preserves embyServer) and Continue Watching. */
int emby_disconnect(Emby *emby, EmbyStatusCb cb, void *ctx);
int emby_items(Emby *emby, int fresh, MediaItemsCb cb, void *ctx);

#endif /* HOMEPLUS_SVC_EMBY_H */

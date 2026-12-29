/* Home+ native service: shared Jellyfin / Emby media-server foundation.
 * UDP 7359 broadcast discovery, MediaBrowser
 * auth headers, URL validation, Resume + NextUp top-16 Continue Watching merge,
 * 60s cache (stale kept on error, 401 auto-forget), image URLs, and logout. */
#ifndef HOMEPLUS_SVC_MEDIA_SERVER_H
#define HOMEPLUS_SVC_MEDIA_SERVER_H

#include <stddef.h>
#include <stdint.h>

#include "cJSON.h"
#include "http_client.h"
#include "lang.h"
#include "loop.h"
#include "work.h"

#define MEDIA_TOKEN_MAX 4096 /* (a JWT may be some thousand characters; one longer is no sign-in) */

typedef struct MediaServer MediaServer;

/* Shared optional runtime/test hooks for MediaServer, Jellyfin, Emby, and Plex.
 * Pass NULL (or all-zero) in production to use config_read(), config_write(),
 * log_msg(), and HOMEPLUS_VERSION. */
typedef struct {
    cJSON *(*read_config)(void *ctx);
    int (*write_config)(const cJSON *cfg, void *ctx);
    void (*log_fn)(const char *line, void *ctx);
    const char *version; /* NULL/empty -> HOMEPLUS_VERSION */
    void *ctx;
} MediaHooks;

/* Optional unit-test seam for UDP discovery (feeds raw datagrams into real parser). */
typedef void (*MediaDiscoverFeedFn)(const char *msg, size_t len, void *feed_ctx);
typedef void (*MediaDiscoverMockFn)(const char *payload, int port, const char *addr,
                                    MediaDiscoverFeedFn feed, void *feed_ctx,
                                    void *mock_ctx);

/* Optional unit-test seam for HTTP JSON requests. */
typedef void (*MediaHttpMockFn)(const char *method, const char *url,
                                const HttpClientHeader *headers, size_t nheaders,
                                const void *body, size_t body_len,
                                int timeout_ms, HttpJsonResp *out, void *mock_ctx);

typedef struct {
    Loop *loop;
    WorkPool *work;
    const char *id;   /* config/source/log id: "jellyfin" or "emby" */
    const char *name; /* display name: "Jellyfin" or "Emby" */
    const char *api;  /* route prefix: "" or "/emby" */
    const char *const *resume_route_fmts; /* printf formats with one %s for userId */
    int resume_route_count;
    void (*on_forgotten)(void *ctx);
    void *forgotten_ctx;
    MediaHooks hooks; /* optional; zero-initialized uses defaults */
} MediaServerOpts;

typedef struct {
    int valid;
    char url[1024];
    char name[256];
    char user_id[128];
    char user[256];
    char token[MEDIA_TOKEN_MAX];
} MediaAccount;

typedef struct {
    char id[256];
    char url[1024];
    char name[256];
} MediaDiscovered;

/* All async callbacks execute on the Loop thread (never synchronously inside the caller),
 * exactly once for every call that returned success -- also after media_server_free(), when
 * HTTP results arrive as HTTP_ERR_CANCELLED and item lists as err "cancelled" (so a caller's
 * context never leaks). Returned cJSON * objects in MediaItemsCb/MediaKnownCb are owned by the
 * callback (free with cJSON_Delete); resp in MediaCallCb is borrowed for the callback duration. */
typedef void (*MediaDiscoverCb)(Loop *loop, const MediaDiscovered *servers,
                                int count, void *ctx);
/* err: why it's still signed in here, or NULL */
typedef void (*MediaSignOutCb)(Loop *loop, const char *err, void *ctx);
typedef void (*MediaCallCb)(Loop *loop, const HttpJsonResp *resp,
                            int signed_out, void *ctx);
/* With err, items are the last list, as the server couldn't be asked for a new one, or NULL if there's none. */
typedef void (*MediaItemsCb)(Loop *loop, cJSON *items, const char *err, void *ctx);
typedef void (*MediaKnownCb)(Loop *loop, cJSON *item, const char *err, void *ctx);

MediaServer *media_server_new(const MediaServerOpts *opts);
void media_server_free(MediaServer *ms);

/* Accessors & logging helper (loop thread). */
Loop *media_server_loop(const MediaServer *ms);
WorkPool *media_server_work(const MediaServer *ms);
void media_server_log(MediaServer *ms, const char *fmt, ...)
    __attribute__((format(printf, 2, 3)));

/* Account / device identity / MediaBrowser auth header (loop thread). */
int media_server_account(MediaServer *ms, MediaAccount *out);
const char *media_server_device_id(MediaServer *ms, char *buf, size_t cap);
int media_server_auth_header(MediaServer *ms, const char *token, char *buf, size_t cap);

/* Status JSON: { connected, server, user, serverUrl }. Caller frees. */
cJSON *media_server_status(MediaServer *ms);

/* URL validation & server address persistence (loop thread). */
int media_server_on_network(const char *address);
int media_server_address(const char *typed, char *out, size_t cap, LangProblem **err_out);
int media_server_set_server(MediaServer *ms, const char *url, LangProblem **err_out);

/* Account persistence & cache invalidation: 0, or -1 and nothing has changed (config.json can't be written). */
int media_server_remember(MediaServer *ms, const MediaAccount *acct);
/* Another person is in use (their sign-in is in config.json by now): nothing of the one before stays here. */
void media_server_switched(MediaServer *ms);
int media_server_forget(MediaServer *ms);

/* Async UDP discovery, sign-out, authenticated API calls, and raw JSON requests. */
int media_server_discover(MediaServer *ms, int window_ms,
                          MediaDiscoverCb cb, void *ctx);
int media_server_sign_out(MediaServer *ms, MediaSignOutCb cb, void *ctx);

/* Authenticated call (Authorization + X-Emby-Authorization; auto-forgets on 401). */
WorkId media_server_call(MediaServer *ms, const char *method,
                         const MediaAccount *acct, const char *path,
                         int timeout_ms, MediaCallCb cb, void *ctx);
WorkId media_server_get(MediaServer *ms, const MediaAccount *acct,
                        const char *path, MediaCallCb cb, void *ctx);

/* Unauthenticated / custom-header JSON HTTP call through WorkPool (or mock seam). */
WorkId media_server_request_json(MediaServer *ms, const char *method, const char *url,
                                 const HttpClientHeader *headers, size_t nheaders,
                                 const void *body, size_t body_len,
                                 int timeout_ms, HttpJsonCb cb, void *ctx);

/* Continue Watching list (Resume + NextUp merged top 16, 60s cache, stale kept on error). */
int media_server_items(MediaServer *ms, int fresh, MediaItemsCb cb, void *ctx);
/* Title lookup from cached list without network if cached, else fetches once. */
int media_server_known(MediaServer *ms, const char *title_id, MediaKnownCb cb, void *ctx);

/* 1 if the server has been freed (callbacks still arrive, but should do nothing). */
int media_server_destroyed(const MediaServer *ms);

/* Pure title normalizer exposed for direct testing. Caller frees returned cJSON. */
cJSON *media_server_to_item(const MediaServer *ms, const MediaAccount *acct,
                            const cJSON *raw_item);

/* Test seams for host unit tests. */
void media_server_set_discover_target(MediaServer *ms, const char *host,
                                      int port, int default_ms);
void media_server_set_discover_mock(MediaServer *ms, MediaDiscoverMockFn fn, void *ctx);
void media_server_set_http_mock(MediaServer *ms, MediaHttpMockFn fn, void *ctx);

#endif /* HOMEPLUS_SVC_MEDIA_SERVER_H */

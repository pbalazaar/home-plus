/* Home+ native service: Stremio Origin (tv.stremioorigin.app) launcher links & WebSocket
 * receiver client. */
#ifndef HOMEPLUS_SVC_STREMIO_ORIGIN_H
#define HOMEPLUS_SVC_STREMIO_ORIGIN_H

#include <stddef.h>

#include "cJSON.h"
#include "loop.h"

#define STREMIO_ORIGIN_APP "tv.stremioorigin.app"

typedef struct StremioOrigin StremioOrigin;

typedef struct {
    int paired;
    int pairing;
    int asking;
} StremioOriginStatus;

typedef struct {
    const char *id;
    const char *type;       /* NULL/empty defaults to "movie" */
    const char *name;       /* title; NULL defaults to "" */
    const char *video_id;   /* NULL/empty defaults to id */
    const char *poster;
    const char *background;
    const char *logo;
    int season;
    int episode;
    double position;        /* seconds (floored, clamped >= 0) */
} StremioOriginItem;

typedef int (*StremioOriginWantedFn)(void *ctx);
typedef void (*StremioOriginPairCb)(const char *error, void *ctx);
typedef void (*StremioOriginCodeCb)(int paired, const char *error, void *ctx);
typedef void (*StremioOriginPlayCb)(int played, int unpaired, void *ctx);
typedef void (*StremioOriginBoolCb)(int ok, void *ctx);

StremioOrigin *stremio_origin_new(Loop *loop);
void stremio_origin_free(StremioOrigin *so);

/* Current pairing/asking status. */
void stremio_origin_status(StremioOrigin *so, StremioOriginStatus *out);
/* Returns newly allocated cJSON {"paired":bool,"pairing":bool,"asking":bool}. Caller frees. */
cJSON *stremio_origin_status_json(StremioOrigin *so);

/* Builds launch link "stremio:///detail/<type>/<id>[/<videoId>]" (<400 UTF-16 units, no %-escapes,
 * no '/' inside parts, film without redundant videoId). Returns 0 on success, -1 if invalid. */
#define STREMIO_ORIGIN_LINK_MAX 1200 /* it takes under 400 characters, of 3 bytes at most */
int stremio_origin_link(const char *type, const char *id, const char *video_id,
                        char *out, size_t cap);

/* Populates a StremioOriginItem referencing fields inside a Continue Watching JSON item. */
void stremio_origin_item_from_json(const cJSON *obj, StremioOriginItem *out);

/* Pair flow: connects to receiver (retrying for HOMEPLUS_STREMIO_ORIGIN_REACH_MS), sends
 * {"t":"pair"}, waits 800 ms for refusal. error is NULL on success or "unreachable"|"locked"|"cancelled". */
void stremio_origin_pair(StremioOrigin *so, StremioOriginPairCb cb, void *ctx);

/* Submits 4-digit pairing code. On success saves stremioOriginToken, sends hello, and calls
 * cb(1, NULL, ctx); on failure calls cb(0, "wrong"|"locked"|"expired", ctx). */
void stremio_origin_code(StremioOrigin *so, const char *digits,
                         StremioOriginCodeCb cb, void *ctx);

/* Cancels in-progress pairing (closes unauthenticated connection so the app hides the code). */
void stremio_origin_cancel(StremioOrigin *so);

/* Removes saved token from config.json and closes the receiver connection: 0, or -1 and it's still paired (config.json
 * can't be written). */
int stremio_origin_forget(StremioOrigin *so, const char *why);

/* Plays item on receiver via hello + playbest (fromStart!=0 sets pos=0). Deep-copies item. */
void stremio_origin_play(StremioOrigin *so, const StremioOriginItem *item, int from_start,
                         StremioOriginWantedFn wanted, void *wanted_ctx,
                         StremioOriginPlayCb cb, void *ctx);

/* Checks whether installed Stremio Origin is >= 1.2.0 (reads <folderPath>/appinfo.json first,
 * falling back to getAppInfo version; missing/unparseable version returns 1). */
void stremio_origin_takes_links(StremioOrigin *so, StremioOriginBoolCb cb, void *ctx);

/* If tv.stremioorigin.app is running, closes it via closeByAppId and polls running() every
 * 150 ms up to HOMEPLUS_STREMIO_ORIGIN_CLOSE_MS (default 8000 ms). Passes wanted() to cb. */
void stremio_origin_closed(StremioOrigin *so, StremioOriginWantedFn wanted, void *wanted_ctx,
                           StremioOriginBoolCb cb, void *ctx);

/* The toasts about pairing, in the language in use. */
const char *stremio_origin_unpaired_toast(void);
const char *stremio_origin_pair_hint(void);
const char *stremio_origin_pair_failed_toast(const char *error);

#endif /* HOMEPLUS_SVC_STREMIO_ORIGIN_H */

/* Home+ native service: keyless HD backdrop fallback (TVmaze + Cinemeta/MetaHub).
 * 100% parity with service/artwork-fallback.js. */
#ifndef HOMEPLUS_SVC_ARTWORK_FALLBACK_H
#define HOMEPLUS_SVC_ARTWORK_FALLBACK_H

#include <stdint.h>

#include "loop.h"
#include "work.h"

typedef struct ArtworkFallback ArtworkFallback;
typedef uint64_t ArtworkFallbackReqId; /* 0 = completed synchronously / invalid */

typedef void (*ArtworkFallbackCb)(const char *url, void *ctx);

/* Creates a keyless artwork fallback resolver. Reads HOMEPLUS_TVMAZE, HOMEPLUS_CINEMETA,
 * HOMEPLUS_METAHUB, and HOMEPLUS_ARTWORK_CACHE_MAX from the environment. */
ArtworkFallback *artwork_fallback_new(Loop *loop, WorkPool *work);

/* Cancels in-flight lookups and releases resources. Pending caller callbacks will not fire
 * after this call. */
void artwork_fallback_free(ArtworkFallback *fb);

/* Resolves an HD backdrop URL for (input, provider_title, hint_year).
 * Always invokes cb(url, ctx) on the loop thread (url is "" if none found).
 * May invoke cb synchronously (on cache hit or invalid input), returning 0;
 * otherwise returns a non-zero request ID cancellable via artwork_fallback_cancel(). */
ArtworkFallbackReqId artwork_fallback_find(ArtworkFallback *fb, const char *input,
                                           const char *provider_title, int hint_year,
                                           ArtworkFallbackCb cb, void *ctx);

/* Cancels a single waiter returned by artwork_fallback_find(). The underlying lookup
 * continues to warm the cache for other waiters, while cb will not be called. */
void artwork_fallback_cancel(ArtworkFallback *fb, ArtworkFallbackReqId req_id);

#endif /* HOMEPLUS_SVC_ARTWORK_FALLBACK_H */

/* Home+ native service: LG Home app recommendations (getAllContents, $CONTENTID,
 * 6 CDN upscalers, ambiguity guard, TMDB/artwork-fallback enrichment, deep-link open). */
#ifndef HOMEPLUS_SVC_RECOMMENDATIONS_H
#define HOMEPLUS_SVC_RECOMMENDATIONS_H

#include <stdint.h>

#include "artwork_fallback.h"
#include "cJSON.h"
#include "loop.h"
#include "tmdb.h"

typedef struct Recommendations Recommendations;

/* Callback receives caller-owned cJSON* (free with cJSON_Delete) or NULL. */
typedef void (*RecommendationsCb)(cJSON *result, void *ctx);

/* Optional override hooks for unit testing (production passes .tmdb / .artwork_fallback). */
typedef TmdbReqId (*RecTmdbLookupFn)(const char *title, const char *provider_title,
                                     int hint_year, TmdbJsonCb cb, void *cb_ctx,
                                     void *hook_ctx);
typedef void (*RecTmdbCancelFn)(TmdbReqId req_id, void *hook_ctx);

typedef ArtworkFallbackReqId (*RecArtworkLookupFn)(const char *title, const char *provider_title,
                                                   int hint_year, ArtworkFallbackCb cb,
                                                   void *cb_ctx, void *hook_ctx);
typedef void (*RecArtworkCancelFn)(ArtworkFallbackReqId req_id, void *hook_ctx);

typedef struct {
    Loop *loop;
    Tmdb *tmdb;
    ArtworkFallback *artwork_fallback;

    /* Optional test hooks overriding tmdb / artwork_fallback when non-NULL. */
    RecTmdbLookupFn tmdb_lookup;
    RecTmdbCancelFn tmdb_cancel;
    RecArtworkLookupFn artwork_lookup;
    RecArtworkCancelFn artwork_cancel;
    void *hook_ctx;
} RecommendationsOpts;

Recommendations *recommendations_new(const RecommendationsOpts *opts);
void recommendations_free(Recommendations *rec);

/* How many of its questions webOS has left without an answer so far (busy, as it starts): what came of one isn't what an app
 * publishes. A refusal is an answer: it publishes none. */
int recommendations_failures(const Recommendations *rec);

/* Returns {"kind":"recommendations","provider":"","items":[...]} or NULL via cb.
 * details_enabled != 0 enriches with TMDB + keyless artwork fallback (3s deadline). */
void recommendations_featured(Recommendations *rec, const char *app_id,
                              const char *app_title, int details_enabled,
                              RecommendationsCb cb, void *ctx);

/* Launches a previously returned rec:<sha1> item after re-reading fresh rows and
 * verifying the title is unambiguous. Returns Luna launch response or NULL via cb. */
void recommendations_launch(Recommendations *rec, const char *app_id,
                            const char *rec_id, RecommendationsCb cb, void *ctx);

/* Opens a title directly in app_id via $CONTENTID deeplinkingParams if supported.
 * Returns Luna launch response or NULL via cb. */
void recommendations_open(Recommendations *rec, const char *app_id,
                          const char *content_id, RecommendationsCb cb, void *ctx);

#endif /* HOMEPLUS_SVC_RECOMMENDATIONS_H */

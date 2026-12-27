/* Home+ native service: TMDB popular/trending catalogs and title metadata. */
#ifndef HOMEPLUS_SVC_TMDB_H
#define HOMEPLUS_SVC_TMDB_H

#include <stddef.h>
#include <stdint.h>

#include "cJSON.h"
#include "lang.h"
#include "loop.h"
#include "work.h"

typedef struct Tmdb Tmdb;
typedef uint64_t TmdbReqId; /* 0 = completed synchronously / invalid */

typedef void (*TmdbRegionDoneCb)(const char *region, void *done_ctx);
typedef void (*TmdbTvRegionFn)(TmdbRegionDoneCb done, void *done_ctx, void *cb_ctx);

typedef struct {
    Loop *loop;
    WorkPool *work;
    /* Optional config hooks; if NULL, defaults to config_read() / config_write() from util.h. */
    cJSON *(*read_config)(void *cb_ctx);
    int (*write_config)(const cJSON *cfg, void *cb_ctx);
    /* Optional async TV store country lookup; if NULL, falls back to "US". */
    TmdbTvRegionFn tv_region;
    void *cb_ctx;
} TmdbOpts;

/* Callbacks receive caller-owned cJSON* (free with cJSON_Delete) or NULL. */
typedef void (*TmdbJsonCb)(cJSON *result, void *ctx);
/* On success: status != NULL, err == NULL. On failure: status == NULL, err != NULL.
 * Caller frees non-NULL status (cJSON_Delete) and non-NULL err (problem_free). */
typedef void (*TmdbSetKeyCb)(cJSON *status, LangProblem *err, void *ctx);

/* Creates a TMDB client reading HOMEPLUS_TMDB, HOMEPLUS_TMDB_IMAGES,
 * HOMEPLUS_TMDB_LISTS_MAX, and HOMEPLUS_TMDB_DETAILS_MAX from the environment. */
Tmdb *tmdb_new(const TmdbOpts *opts);

/* Cancels in-flight requests and releases resources. Pending callbacks will not fire after this. */
void tmdb_free(Tmdb *t);

/* Cancels a pending caller request returned by any async tmdb_* function. */
void tmdb_cancel(Tmdb *t, TmdbReqId req_id);

/* Returns caller-owned {"configured": bool, "region": string}. */
cJSON *tmdb_status(Tmdb *t);

/* Clears language-scoped caches (lists, details, titleDetails, genreLists). */
void tmdb_forget(Tmdb *t);

/* Sets or clears ("") the region override (two-letter country code).
 * Returns caller-owned status JSON on success, or NULL with English error in err_buf. */
cJSON *tmdb_set_region(Tmdb *t, const char *region, char *err_buf, size_t err_cap);

/* Validates key with TMDB /configuration before saving; "" removes the key.
 * May invoke cb synchronously when clearing the key (returns 0). */
TmdbReqId tmdb_set_key(Tmdb *t, const char *key, TmdbSetKeyCb cb, void *ctx);

/* Top Shelf catalog for an app: {"kind": "popular"|"trending"|"", "provider": ..., "items": [...]}.
 * Pass app_title == NULL when app is unknown (returns empty shelf). */
TmdbReqId tmdb_featured(Tmdb *t, const char *app_title, int has_art,
                        TmdbJsonCb cb, void *ctx);

/* How many times TMDB couldn't be asked for one: if there are more since, an empty shelf isn't what it has. */
int tmdb_failures(const Tmdb *t);

/* IMDb metadata lookup for Continue Watching: {"genre","year","rating","overview"} or NULL.
 * type must be "movie" or "series". */
TmdbReqId tmdb_details_by_imdb(Tmdb *t, const char *imdb_id, const char *type,
                               TmdbJsonCb cb, void *ctx);

/* Provider recommendation card lookup: {"type","genre","year","rating","overview","background","logo"} or NULL.
 * provider_title may be NULL/""; hint_year may be 0. */
TmdbReqId tmdb_details_by_title(Tmdb *t, const char *input,
                                const char *provider_title, int hint_year,
                                TmdbJsonCb cb, void *ctx);

#endif /* HOMEPLUS_SVC_TMDB_H */

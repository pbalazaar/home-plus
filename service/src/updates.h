/* Home+ native service: Homebrew Channel release checks and notices.
 * Never downloads or installs packages: notices direct the owner to Homebrew Channel. */
#ifndef HOMEPLUS_SVC_UPDATES_H
#define HOMEPLUS_SVC_UPDATES_H

#include <stddef.h>
#include <stdint.h>

#include "cJSON.h"
#include "lang.h"
#include "loop.h"
#include "work.h"

#define UPDATES_DEFAULT_URL \
    "https://repo.webosbrew.org/api/apps/com.github.pbalazaar.homeplus/releases/latest.json"

typedef struct Updates Updates;

/* Async completion callback for custom fetch_release hooks.
 * Transfers ownership of `err` (NULL on success) to Updates. */
typedef void (*UpdatesFetchDoneCb)(int ok, const char *id, const char *version,
                                   LangProblem *err, void *done_ctx);

typedef struct {
    Loop *loop;
    WorkPool *work;            /* required unless fetch_release is provided */
    const char *version;       /* current Home+ version; NULL -> HOMEPLUS_VERSION */
    int64_t startup_delay_ms;  /* <0 -> env HOMEPLUS_UPDATES_STARTUP_MS or 30000 ms */
    /* Optional injectable hooks (NULL -> production defaults) */
    cJSON *(*read_config)(void *ctx);
    int (*write_config)(const cJSON *cfg, void *ctx); /* 0 ok, -1 err */
    int64_t (*now_ms)(void *ctx);
    void (*fetch_release)(UpdatesFetchDoneCb done, void *done_ctx, void *ctx);
    void (*on_checked)(void *ctx); /* a check has ended: what updates_state_json() says may be new */
    void *ctx;
} UpdatesOpts;

/* Strict numeric stable semver parser (X.Y.Z, no leading zeros, each <= 999999).
 * Returns 0 on valid, -1 on invalid. */
int updates_parse_version(const char *value, int out[3]);

/* Compares two strict semver strings. Sets *out_cmp to -1, 0, or +1.
 * Returns 0 on success, -1 if either version string is invalid. */
int updates_compare_versions(const char *a, const char *b, int *out_cmp);

/* Strips ASCII control chars (0x00-0x08, 0x0b-0x1f, 0x7f) and truncates to `limit` UTF-16 units
 * (0 -> 4000), never inside a character. Always NUL-terminates `out`. */
void updates_plain(const char *src, char *out, size_t cap, size_t limit);

/* Blocking Homebrew Channel release fetch (for worker threads and unit tests).
 * `url_override`: if NULL, reads HOMEPLUS_UPDATES_URL or UPDATES_DEFAULT_URL.
 * Returns 0 on success (filling out_id and out_ver), -1 on failure (setting *out_err). */
int updates_fetch_release_sync(const char *url_override, WorkTask *task,
                               char *out_id, size_t id_cap,
                               char *out_ver, size_t ver_cap,
                               LangProblem **out_err);

Updates *updates_new(const UpdatesOpts *opts);
void updates_start(Updates *u);
void updates_close(Updates *u);
void updates_free(Updates *u);

/* Returns fresh JSON snapshot (re-translated on every call in the active language):
 * { returnValue, currentVersion, upstreamVersion, phase, automatic, prompt,
 *   ignoredVersion, title, summary, message }. */
cJSON *updates_state_json(Updates *u);

/* Handles POST /api/updates ({ action: "automatic"|"check"|"keep", ... }).
 * Returns fresh state cJSON on success, or NULL on error (setting *out_err; caller frees). */
cJSON *updates_act(Updates *u, const cJSON *body, LangProblem **out_err);

#endif /* HOMEPLUS_SVC_UPDATES_H */

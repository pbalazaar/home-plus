/* Home+ native service: closes spurious LG Quick Settings / Input picker popups
 * after compositor key-filter rebuilds (service/reload-guard.js parity). */
#ifndef HOMEPLUS_SVC_RELOAD_GUARD_H
#define HOMEPLUS_SVC_RELOAD_GUARD_H

#include <stdint.h>

#include "loop.h"

#define RELOAD_GUARD_QUICK_SETTINGS "com.webos.app.quicksettings"
#define RELOAD_GUARD_INPUT_PICKER   "com.webos.app.quickinputpicker"
#define RELOAD_GUARD_WATCH_MS       8000
#define RELOAD_GUARD_ASKED_MS       3000

typedef struct ReloadGuard ReloadGuard;

typedef struct {
    Loop *loop;
    /* Optional test seams (NULL -> production defaults) */
    int64_t (*now_ms)(void *ctx);
    void (*log_fn)(const char *msg, void *ctx);
    void *ctx;
} ReloadGuardOpts;

ReloadGuard *reload_guard_new(const ReloadGuardOpts *opts);
void reload_guard_free(ReloadGuard *rg);

void reload_guard_start(ReloadGuard *rg);
/* Compositor is rebuilding its key filters now (what: reason for log). */
void reload_guard_rebuilt(ReloadGuard *rg, const char *what);
/* Owner pressed a key handled by Home+, or Home+ intentionally opened app_id. */
void reload_guard_asked(ReloadGuard *rg, const char *app_id);

#endif /* HOMEPLUS_SVC_RELOAD_GUARD_H */

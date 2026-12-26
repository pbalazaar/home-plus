/* Home+'s service: LG's Quick Settings and Input picker, which can open by themselves when LG's compositor rebuilds its
 * key filters (a change to their list makes it). For a while after a rebuild, one that comes on screen unasked is closed
 * again, once a rebuild. CLAUDE.md has the rest (Known TV quirks). */
#ifndef HOMEPLUS_SVC_RELOAD_GUARD_H
#define HOMEPLUS_SVC_RELOAD_GUARD_H

#include <stdint.h>

#include "loop.h"

#define RELOAD_GUARD_QUICK_SETTINGS "com.webos.app.quicksettings"
#define RELOAD_GUARD_INPUT_PICKER   "com.webos.app.quickinputpicker"
#define RELOAD_GUARD_WATCH_MS       8000 /* after a rebuild (the view loads ~0.3 s after it on an idle C3; later as the TV starts) */
#define RELOAD_GUARD_ASKED_MS       3000 /* a key Home+ heard, or its own launch, this recently: the owner's */

typedef struct ReloadGuard ReloadGuard;

typedef struct {
    Loop *loop;
    void (*missing_fn)(void *ctx); /* reload_guard_missing() says something else now (NULL: nobody asks) */
    /* Optional test seams (NULL -> production defaults) */
    int64_t (*now_ms)(void *ctx);
    void (*log_fn)(const char *msg, void *ctx);
    void *ctx;
} ReloadGuardOpts;

ReloadGuard *reload_guard_new(const ReloadGuardOpts *opts);
void reload_guard_free(ReloadGuard *rg);

void reload_guard_start(ReloadGuard *rg);
/* The compositor rebuilds its key filters now (what: for the log). */
void reload_guard_rebuilt(ReloadGuard *rg, const char *what);
/* This TV has no LG system UI manager (webOS 4), which is also what puts the Control Center over other apps. 0 until LG
 * has said so. */
int reload_guard_missing(const ReloadGuard *rg);
/* The owner asked for this panel (its key, through Home+), or Home+ opens it itself. */
void reload_guard_asked(ReloadGuard *rg, const char *app_id);

#endif /* HOMEPLUS_SVC_RELOAD_GUARD_H */

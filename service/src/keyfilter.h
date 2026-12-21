/* Home+ native service: LG compositor JS key filter (service/keyfilter.js parity). */
#ifndef HOMEPLUS_SVC_KEYFILTER_H
#define HOMEPLUS_SVC_KEYFILTER_H

#include "cJSON.h"
#include "loop.h"

#define KEYFILTER_HANDLER "handleHomePlusKeys"
#define KEYFILTER_CONFIG  "com.webos.surfacemanager.keyFilters"

typedef struct KeyFilter KeyFilter;

typedef void (*KeyFilterCb)(int ok, const char *error_text, void *ctx);

typedef struct {
    Loop *loop;
    const char *(*dir_fn)(void *ctx);   /* config dir where keyfilter-*.js is written */
    const char *(*token_fn)(void *ctx); /* persistent 48-hex key-token */
    const char *api;                    /* e.g. http://127.0.0.1:47823/api/key */
    const char *app_id;                 /* com.github.pbalazaar.homeplus */
    const char *lg_home;                /* com.webos.app.home */
    void (*rebuilt_fn)(const char *what, void *ctx);
    void (*log_fn)(const char *msg, void *ctx); /* NULL -> log_msg */
    void *ctx;
} KeyFilterOpts;

/* Returns a new cJSON array with {file, handler: KEYFILTER_HANDLER} spliced before
 * handleSystemKeys (or stripped when file == NULL), or NULL if list is invalid/unknown. */
cJSON *keyfilter_with_filter(const cJSON *list, const char *file);

/* Generates the exact JS source loaded by LG's StarfishKeyFilterShell.js. Caller frees. */
char *keyfilter_source(int home, int settings, int input,
                       const char *api, const char *token,
                       const char *app_id, const char *lg_home);

KeyFilter *keyfilter_new(const KeyFilterOpts *opts);
void keyfilter_free(KeyFilter *kf);

void keyfilter_start(KeyFilter *kf);
int keyfilter_available(const KeyFilter *kf);
/* key is "home", "settings", or "input". */
int keyfilter_takes(const KeyFilter *kf, const char *key);

/* Updates keys taken by the filter. cb(ok, err, ctx) runs once settled (err is NULL when ok==1). */
void keyfilter_set(KeyFilter *kf, int home, int settings, int input,
                   KeyFilterCb cb, void *ctx);
/* Removes Home+'s filter from configd and deletes all keyfilter-*.js files. */
void keyfilter_remove(KeyFilter *kf, KeyFilterCb cb, void *ctx);

#endif /* HOMEPLUS_SVC_KEYFILTER_H */

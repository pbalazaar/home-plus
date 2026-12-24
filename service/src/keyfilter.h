/* Home+'s service: the remote's Home, Settings and Input keys without LG Input Hook. LG's compositor runs each key
 * through a list of small JavaScript filters, configd's com.webos.surfacemanager.keyFilters; Home+ writes one of its
 * own and puts it in that list, before LG's for Home. It's a volatile value: a reboot clears it. CLAUDE.md has the
 * rest (Known TV quirks). */
#ifndef HOMEPLUS_SVC_KEYFILTER_H
#define HOMEPLUS_SVC_KEYFILTER_H

#include "cJSON.h"
#include "loop.h"

#define KEYFILTER_HANDLER "handleHomePlusKeys"
#define KEYFILTER_CONFIG  "com.webos.surfacemanager.keyFilters"

typedef struct KeyFilter KeyFilter;

/* error_text: why configd refused it or didn't answer (NULL when ok), good until the callback returns */
typedef void (*KeyFilterCb)(int ok, const char *error_text, void *ctx);

typedef struct {
    Loop *loop;
    const char *(*dir_fn)(void *ctx);   /* config dir where keyfilter-*.js is written */
    const char *(*token_fn)(void *ctx); /* the one the filter sends, kept across restarts: a new one is a new file */
    const char *api;                    /* e.g. http://127.0.0.1:47823/api/key */
    const char *app_id;                 /* com.github.pbalazaar.homeplus */
    const char *(*lg_home_fn)(void *ctx); /* com.webos.app.home; NULL: LG's home is no app on this TV (keyfilter_source()) */
    void (*rebuilt_fn)(const char *what, void *ctx); /* the list changes now: the compositor rebuilds its filters */
    void (*log_fn)(const char *msg, void *ctx); /* NULL -> log_msg */
    void *ctx;
} KeyFilterOpts;

/* Returns a new cJSON array with {file, handler: KEYFILTER_HANDLER} spliced before
 * handleSystemKeys (or stripped when file == NULL), or NULL if list is invalid/unknown. */
cJSON *keyfilter_with_filter(const cJSON *list, const char *file);

/* Generates the exact JS source loaded by LG's StarfishKeyFilterShell.js. lg_home NULL: webOS 4.0, whose home isn't an app
 * but a part of the compositor, which the filter then asks for it. Caller frees. */
char *keyfilter_source(int home, int settings, int input,
                       const char *api, const char *token,
                       const char *app_id, const char *lg_home);

KeyFilter *keyfilter_new(const KeyFilterOpts *opts);
/* Whoever still waits is called first, with a failure. Not from one of its own callbacks. */
void keyfilter_free(KeyFilter *kf);

void keyfilter_start(KeyFilter *kf);
int keyfilter_available(const KeyFilter *kf);
/* key is "home", "settings", or "input". */
int keyfilter_takes(const KeyFilter *kf, const char *key);

/* The keys to take now. One change to the list at a time, in the order they're asked for, each with what's wanted by
 * then. cb runs once, maybe before this returns; ok too while the TV has no list to put a filter in. */
void keyfilter_set(KeyFilter *kf, int home, int settings, int input,
                   KeyFilterCb cb, void *ctx);
/* Remove Home+: out of the list, and its files gone */
void keyfilter_remove(KeyFilter *kf, KeyFilterCb cb, void *ctx);

#endif /* HOMEPLUS_SVC_KEYFILTER_H */

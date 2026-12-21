/* Home+ native service: Home Chooser detection & integration (service/home-chooser.js parity). */
#ifndef HOMEPLUS_SVC_HOME_CHOOSER_H
#define HOMEPLUS_SVC_HOME_CHOOSER_H

#include "lang.h"
#include "loop.h"

#define HOME_CHOOSER_ID "org.webosbrew.homechooser"

typedef struct HomeChooser HomeChooser;

typedef struct {
    Loop *loop;
    const char *apps_dir;     /* parent dir of installed apps */
    const char *release_file; /* NULL -> HOMEPLUS_STARFISH_RELEASE or /etc/starfish-release */
    int check_ms;             /* 0 -> HOMEPLUS_HOME_CHOOSER_CHECK_MS or 60000 */
    void (*on_change)(int installed, void *ctx);
    void *ctx;
} HomeChooserOpts;

/* Parses major version from /etc/starfish-release ("... release 9.2.1-..." -> 9), or 0. */
int home_chooser_release_major(const char *text);

HomeChooser *home_chooser_new(const HomeChooserOpts *opts);
void home_chooser_free(HomeChooser *hc);

int home_chooser_installed(const HomeChooser *hc);
int home_chooser_release(HomeChooser *hc);
/* 1 if Home Chooser is installed AND owns configd's keyFilters (webOS != 5 && < 10, incl. 0). */
int home_chooser_owns_key_filters(HomeChooser *hc);

void home_chooser_start(HomeChooser *hc);
void home_chooser_stop(HomeChooser *hc);

/* Launches Home Chooser requesting app_id as Home. cb receives ok (1/0) and optional err (freed by callee after cb). */
typedef void (*HomeChooserReqCb)(int ok, const LangProblem *err, void *ctx);
void home_chooser_request(HomeChooser *hc, const char *app_id, HomeChooserReqCb cb, void *ctx);

#endif /* HOMEPLUS_SVC_HOME_CHOOSER_H */

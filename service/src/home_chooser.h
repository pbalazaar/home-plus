/* Home+'s service: Home Chooser (org.webosbrew.homechooser), one app that sets what the remote's Home button opens, for
 * every launcher. While it's installed the Home button is its, so Home+ takes it no more (home.c), and asks it for Home+
 * instead. On webOS 4 and 6 to 9 it keeps the compositor's key filter list too, and won't change one that changed since
 * it last did: there Home+'s key filter (keyfilter.h) stays out. */
#ifndef HOMEPLUS_SVC_HOME_CHOOSER_H
#define HOMEPLUS_SVC_HOME_CHOOSER_H

#include "lang.h"
#include "loop.h"

#define HOME_CHOOSER_ID "org.webosbrew.homechooser"

typedef struct HomeChooser HomeChooser;

typedef struct {
    Loop *loop;
    const char *apps_dir;     /* the folder the TV's apps are installed in (Home+'s) */
    const char *release_file; /* NULL -> HOMEPLUS_STARFISH_RELEASE or /etc/starfish-release */
    const char *state_dir;    /* NULL -> HOMEPLUS_HOME_CHOOSER_DIR or /var/lib/webosbrew/homechooser: what it keeps */
    int check_ms;             /* 0 -> HOMEPLUS_HOME_CHOOSER_CHECK_MS or 60000: how often it's looked for besides when the folder changes */
    void (*on_change)(int installed, void *ctx); /* it came or went, and at start when it's there: from the loop, later */
    void *ctx;
} HomeChooserOpts;

/* Parses major version from /etc/starfish-release ("... release 9.2.1-..." -> 9), or 0. */
int home_chooser_release_major(const char *text);

HomeChooser *home_chooser_new(const HomeChooserOpts *opts);
/* Whoever still waits for a request is called first, with a failure. */
void home_chooser_free(HomeChooser *hc);

int home_chooser_installed(const HomeChooser *hc);
int home_chooser_release(HomeChooser *hc);
/* It's installed and sets the compositor's key filter list on this TV (a release that can't be read counts as one where
 * it does) */
int home_chooser_owns_key_filters(HomeChooser *hc);

/* It's about to open app_id in LG Home's place as the TV starts: the owner has chosen it there, and its redirect is on, on a
 * webOS where it does so (6 to 9). That's told by the two files its own gate goes by, which it may change: where they
 * aren't as they were in 0.3.0, it isn't said to. */
int home_chooser_opens_at_start(HomeChooser *hc, const char *app_id);

void home_chooser_start(HomeChooser *hc);
void home_chooser_stop(HomeChooser *hc);

/* Asks Home Chooser to make app_id the Home button's app: it opens and asks the owner, and nothing comes back of what
 * they say. cb runs once, maybe before this returns; err (NULL when ok) is good until it returns. */
typedef void (*HomeChooserReqCb)(int ok, const LangProblem *err, void *ctx);
void home_chooser_request(HomeChooser *hc, const char *app_id, HomeChooserReqCb cb, void *ctx);

#endif /* HOMEPLUS_SVC_HOME_CHOOSER_H */

/* Home+'s service: Home Chooser. See home_chooser.h. */
#include "home_chooser.h"
#include "js.h"
#include "luna_bus.h"
#include "util.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#ifdef __linux__
#include <sys/inotify.h>
#elif defined(__APPLE__)
#include <sys/event.h>
#endif

/* Asked to use an app, and not answered yet */
typedef struct Request {
    HomeChooser *hc;
    char *app_id;
    HomeChooserReqCb cb;
    void *ctx;
    LunaCallId id;
    int asking; /* in the call: it may be answered before its id is known */
    int over;
    struct Request *next;
} Request;

struct HomeChooser {
    Loop *loop;
    char *apps_dir;
    char *folder;       /* its own there, and its appinfo.json: what counts, as an app's folders can outlive it */
    char *appinfo;
    char *release_file;
    char *choice;       /* the app it opens for the Home button, by its id, */
    char *redirect;     /* and a file that's there while it does */
    int check_ms;
    void (*on_change)(int installed, void *ctx);
    void *ctx;

    int major_cached;   /* (the release doesn't change while the service runs) */
    int major_val;
    int was;
    Request *requests;

    int watch_fd;
#ifdef __APPLE__
    int dir_fd;
#endif
    LoopTimerId poll_timer;
    LoopTimerId soon_timer;
    LoopTimerId change_timer;
    int soon_tries;
};

int home_chooser_release_major(const char *text)
{
    if (!text) return 0;
    const char *p = text;
    while ((p = strstr(p, "release ")) != NULL) {
        p += 8;
        const char *q = p;
        if (!isdigit((unsigned char)*q)) continue;
        int major = 0;
        while (isdigit((unsigned char)*q)) { major = major * 10 + (*q - '0'); q++; }
        if (*q != '.') continue;
        q++;
        if (!isdigit((unsigned char)*q)) continue;
        while (isdigit((unsigned char)*q)) q++;
        if (*q != '.') continue;
        q++;
        if (!isdigit((unsigned char)*q)) continue;
        return major;
    }
    return 0;
}

HomeChooser *home_chooser_new(const HomeChooserOpts *opts)
{
    if (!opts || !opts->apps_dir) return NULL;
    HomeChooser *hc = calloc(1, sizeof *hc);
    if (!hc) return NULL;
    hc->loop = opts->loop;
    hc->apps_dir = strdup(opts->apps_dir);
    hc->folder = lang_fmt_dup("%s/" HOME_CHOOSER_ID, opts->apps_dir);
    hc->appinfo = lang_fmt_dup("%s/" HOME_CHOOSER_ID "/appinfo.json", opts->apps_dir);
    hc->release_file = strdup(opts->release_file ? opts->release_file
                                                 : env_str("HOMEPLUS_STARFISH_RELEASE", "/etc/starfish-release"));
    const char *state = opts->state_dir ? opts->state_dir
                                        : env_str("HOMEPLUS_HOME_CHOOSER_DIR", "/var/lib/webosbrew/homechooser");
    hc->choice = lang_fmt_dup("%s/home", state);
    hc->redirect = lang_fmt_dup("%s/homekey", state);
    hc->check_ms = opts->check_ms > 0 ? opts->check_ms
                                      : env_int("HOMEPLUS_HOME_CHOOSER_CHECK_MS", 60000);
    hc->on_change = opts->on_change;
    hc->ctx = opts->ctx;
    hc->watch_fd = -1;
#ifdef __APPLE__
    hc->dir_fd = -1;
#endif
    if (!hc->apps_dir || !hc->folder || !hc->appinfo || !hc->release_file || !hc->choice || !hc->redirect) {
        home_chooser_free(hc);
        return NULL;
    }
    return hc;
}

int home_chooser_installed(const HomeChooser *hc)
{
    return hc && access(hc->appinfo, F_OK) == 0;
}

int home_chooser_release(HomeChooser *hc)
{
    if (!hc) return 0;
    if (!hc->major_cached) {
        hc->major_cached = 1;
        char *raw = read_file_all(hc->release_file, 0, NULL);
        hc->major_val = raw ? home_chooser_release_major(raw) : 0;
        free(raw);
    }
    return hc->major_val;
}

int home_chooser_owns_key_filters(HomeChooser *hc)
{
    if (!home_chooser_installed(hc)) return 0;
    int rel = home_chooser_release(hc);
    return !(rel == 5 || rel >= 10);
}

int home_chooser_opens_at_start(HomeChooser *hc, const char *app_id)
{
    if (!home_chooser_installed(hc) || access(hc->redirect, F_OK) != 0) return 0;
    int rel = home_chooser_release(hc);
    if (rel < 6 || rel > 9) return 0;
    char *choice = read_file_all(hc->choice, 1024, NULL);
    if (choice) js_trim(choice);
    int chosen = choice && !strcmp(choice, app_id);
    free(choice);
    return chosen;
}

static void on_change_timer(Loop *loop, void *ctx)
{
    (void)loop;
    HomeChooser *hc = ctx;
    hc->change_timer = 0;
    if (hc->on_change) hc->on_change(hc->was, hc->ctx);
}

static void hc_check(HomeChooser *hc)
{
    int now = home_chooser_installed(hc);
    if (now == hc->was) return;
    hc->was = now;
    log_msg("Home Chooser %s", now ? "is installed: it sets what the Home button opens" : "was removed");
    if (!hc->loop) return;
    loop_timer_cancel(hc->loop, hc->change_timer);
    hc->change_timer = loop_timer_add(hc->loop, 0, 0, on_change_timer, hc);
}

static void on_soon_timer(Loop *loop, void *ctx);

/* 0.5 s after the apps' folder changes; then each second while Home Chooser's folder is there without its appinfo.json
 * (an install that's still unpacking), for up to 30 s */
static void hc_soon(HomeChooser *hc, int tries)
{
    if (!hc->loop) return;
    if (hc->soon_timer) loop_timer_cancel(hc->loop, hc->soon_timer);
    hc->soon_tries = tries;
    hc->soon_timer = loop_timer_add(hc->loop, tries ? 1000 : 500, 0, on_soon_timer, hc);
}

static void on_soon_timer(Loop *loop, void *ctx)
{
    (void)loop;
    HomeChooser *hc = ctx;
    hc->soon_timer = 0;
    hc_check(hc);
    if (!hc->was && hc->soon_tries < 30 && access(hc->folder, F_OK) == 0) hc_soon(hc, hc->soon_tries + 1);
}

static void on_poll_timer(Loop *loop, void *ctx)
{
    (void)loop;
    hc_check((HomeChooser *)ctx);
}

static void on_watch_event(Loop *loop, int fd, int events, void *ctx)
{
    (void)loop;
    (void)events;
    HomeChooser *hc = ctx;
#ifdef __linux__
    char buf[4096];
    while (read(fd, buf, sizeof buf) > 0) {
    }
#elif defined(__APPLE__)
    struct kevent evs[8];
    struct timespec zero = { 0, 0 };
    while (kevent(fd, NULL, 0, evs, 8, &zero) > 0) {
    }
#else
    (void)fd;
#endif
    hc_soon(hc, 0);
}

static void start_fs_watch(HomeChooser *hc)
{
    if (!hc->loop || hc->watch_fd >= 0) return;
#ifdef __linux__
    int ifd = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
    if (ifd < 0) return;
    if (inotify_add_watch(ifd, hc->apps_dir, IN_ATTRIB | IN_CREATE | IN_MODIFY | IN_DELETE | IN_DELETE_SELF |
                          IN_MOVE_SELF | IN_MOVED_FROM | IN_MOVED_TO) < 0) {
        close(ifd);
        return;
    }
    hc->watch_fd = ifd;
    loop_add_fd(hc->loop, hc->watch_fd, LOOP_READ, on_watch_event, hc);
#elif defined(__APPLE__)
    int dfd = open(hc->apps_dir, O_RDONLY | O_EVTONLY | O_CLOEXEC);
    if (dfd < 0) return;
    int kq = kqueue();
    if (kq < 0) { close(dfd); return; }
    (void)fcntl(kq, F_SETFD, FD_CLOEXEC);
    struct kevent ch;
    EV_SET(&ch, (uintptr_t)dfd, EVFILT_VNODE, EV_ADD | EV_CLEAR,
           NOTE_WRITE | NOTE_DELETE | NOTE_RENAME | NOTE_EXTEND, 0, NULL);
    if (kevent(kq, &ch, 1, NULL, 0, NULL) < 0) {
        close(kq);
        close(dfd);
        return;
    }
    hc->dir_fd = dfd;
    hc->watch_fd = kq;
    loop_add_fd(hc->loop, hc->watch_fd, LOOP_READ, on_watch_event, hc);
#endif
}

void home_chooser_start(HomeChooser *hc)
{
    if (!hc) return;
    start_fs_watch(hc);
    if (hc->loop && !hc->poll_timer) {
        hc->poll_timer = loop_timer_add(hc->loop, hc->check_ms, hc->check_ms, on_poll_timer, hc);
    }
    hc_check(hc);
}

void home_chooser_stop(HomeChooser *hc)
{
    if (!hc) return;
    if (hc->watch_fd >= 0) {
        if (hc->loop) loop_del_fd(hc->loop, hc->watch_fd);
        close(hc->watch_fd);
        hc->watch_fd = -1;
    }
#ifdef __APPLE__
    if (hc->dir_fd >= 0) {
        close(hc->dir_fd);
        hc->dir_fd = -1;
    }
#endif
    if (hc->loop) {
        if (hc->poll_timer) { loop_timer_cancel(hc->loop, hc->poll_timer); hc->poll_timer = 0; }
        if (hc->soon_timer) { loop_timer_cancel(hc->loop, hc->soon_timer); hc->soon_timer = 0; }
        if (hc->change_timer) { loop_timer_cancel(hc->loop, hc->change_timer); hc->change_timer = 0; }
    }
}

static void on_request_reply(const cJSON *payload, void *arg)
{
    Request *r = arg, **p = &r->hc->requests;
    while (*p && *p != r) p = &(*p)->next;
    if (*p) *p = r->next;
    LangProblem *err = NULL;
    if (!payload || cJSON_IsFalse(cJSON_GetObjectItemCaseSensitive(payload, "returnValue"))) {
        const char *why = js_str(payload, "errorText");
        err = problem("Home Chooser didn't open: %s", *why ? why : "no answer");
    } else {
        log_msg("Home Chooser asked to use %s", r->app_id);
    }
    if (r->cb) r->cb(!err, err, r->ctx);
    problem_free(err);
    free(r->app_id);
    r->app_id = NULL;
    if (r->asking) r->over = 1;
    else free(r);
}

void home_chooser_free(HomeChooser *hc)
{
    if (!hc) return;
    home_chooser_stop(hc);
    while (hc->requests) {
        luna_cancel(hc->requests->id);
        on_request_reply(NULL, hc->requests);
    }
    free(hc->apps_dir);
    free(hc->folder);
    free(hc->appinfo);
    free(hc->release_file);
    free(hc->choice);
    free(hc->redirect);
    free(hc);
}

void home_chooser_request(HomeChooser *hc, const char *app_id, HomeChooserReqCb cb, void *ctx)
{
    if (!home_chooser_installed(hc)) {
        LangProblem *err = problem_raw(tn("Home Chooser isn't installed"));
        if (cb) cb(0, err, ctx);
        problem_free(err);
        return;
    }
    Request *r = calloc(1, sizeof *r);
    char *id = strdup(app_id ? app_id : "");
    if (!r || !id) {
        free(r);
        free(id);
        LangProblem *err = problem_raw("out of memory");
        if (cb) cb(0, err, ctx);
        problem_free(err);
        return;
    }
    r->hc = hc;
    r->app_id = id;
    r->cb = cb;
    r->ctx = ctx;
    r->next = hc->requests;
    hc->requests = r;

    cJSON *params = cJSON_CreateObject();
    cJSON_AddStringToObject(params, "id", HOME_CHOOSER_ID);
    cJSON_AddStringToObject(cJSON_AddObjectToObject(params, "params"), "request", id);
    r->asking = 1;
    r->id = luna_call_obj("luna://com.webos.applicationManager/launch", params, 0, on_request_reply, r);
    cJSON_Delete(params);
    r->asking = 0;
    if (r->over) free(r);
    else if (!r->id) on_request_reply(NULL, r);
}

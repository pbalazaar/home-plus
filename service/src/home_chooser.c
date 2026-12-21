/* Home+ native service: Home Chooser detection & integration. See home_chooser.h. */
#include "home_chooser.h"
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

struct HomeChooser {
    Loop *loop;
    char apps_dir[1024];
    char release_file[1024];
    int check_ms;
    void (*on_change)(int installed, void *ctx);
    void *ctx;

    int major_cached;
    int major_val;
    int was;

    int watch_fd;
#ifdef __APPLE__
    int dir_fd;
#endif
    LoopTimerId poll_timer;
    LoopTimerId soon_timer;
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
    snprintf(hc->apps_dir, sizeof hc->apps_dir, "%s", opts->apps_dir);
    const char *rf = opts->release_file ? opts->release_file
                                        : env_str("HOMEPLUS_STARFISH_RELEASE", "/etc/starfish-release");
    snprintf(hc->release_file, sizeof hc->release_file, "%s", rf);
    hc->check_ms = opts->check_ms > 0 ? opts->check_ms
                                      : env_int("HOMEPLUS_HOME_CHOOSER_CHECK_MS", 60000);
    hc->on_change = opts->on_change;
    hc->ctx = opts->ctx;
    hc->watch_fd = -1;
#ifdef __APPLE__
    hc->dir_fd = -1;
#endif
    return hc;
}

int home_chooser_installed(const HomeChooser *hc)
{
    if (!hc) return 0;
    char p[1100];
    snprintf(p, sizeof p, "%s/%s/appinfo.json", hc->apps_dir, HOME_CHOOSER_ID);
    return access(p, F_OK) == 0 ? 1 : 0;
}

static int hc_dir_exists(const HomeChooser *hc)
{
    char p[1080];
    snprintf(p, sizeof p, "%s/%s", hc->apps_dir, HOME_CHOOSER_ID);
    return access(p, F_OK) == 0 ? 1 : 0;
}

int home_chooser_release(HomeChooser *hc)
{
    if (!hc) return 0;
    if (!hc->major_cached) {
        hc->major_cached = 1;
        char *raw = read_file_all(hc->release_file, 4096, NULL);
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

typedef struct {
    HomeChooser *hc;
    int installed;
} ChangeEv;

static void fire_change(Loop *loop, void *arg)
{
    (void)loop;
    ChangeEv *ev = arg;
    HomeChooser *hc = ev->hc;
    int installed = ev->installed;
    free(ev);
    if (hc->on_change) hc->on_change(installed, hc->ctx);
}

static void hc_check(HomeChooser *hc)
{
    int now = home_chooser_installed(hc);
    if (now == hc->was) return;
    hc->was = now;
    log_msg("Home Chooser %s", now ? "is installed: it sets what the Home button opens" : "was removed");
    if (hc->on_change) {
        if (hc->loop) {
            ChangeEv *ev = malloc(sizeof *ev);
            if (ev) {
                ev->hc = hc;
                ev->installed = now;
                if (loop_post(hc->loop, fire_change, ev) < 0) free(ev);
            }
        } else {
            hc->on_change(now, hc->ctx);
        }
    }
}

static void on_soon_timer(Loop *loop, void *ctx);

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
    if (!hc->was && hc->soon_tries < 30 && hc_dir_exists(hc)) {
        hc_soon(hc, hc->soon_tries + 1);
    }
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
    if (inotify_add_watch(ifd, hc->apps_dir,
                          IN_CREATE | IN_DELETE | IN_MOVED_TO | IN_MOVED_FROM | IN_ATTRIB) < 0) {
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
    }
}

void home_chooser_free(HomeChooser *hc)
{
    if (!hc) return;
    home_chooser_stop(hc);
    free(hc);
}

typedef struct {
    char app_id[160];
    HomeChooserReqCb cb;
    void *ctx;
} ReqCtx;

static void on_request_reply(const cJSON *payload, void *arg)
{
    ReqCtx *rc = arg;
    const cJSON *rv = payload ? cJSON_GetObjectItemCaseSensitive(payload, "returnValue") : NULL;
    if (!payload || cJSON_IsFalse(rv)) {
        const char *et = payload ? cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(payload, "errorText")) : NULL;
        LangProblem *err = problem("Home Chooser didn't open: %s", (et && *et) ? et : "no answer");
        if (rc->cb) rc->cb(0, err, rc->ctx);
        problem_free(err);
    } else {
        log_msg("Home Chooser asked to use %s", rc->app_id);
        if (rc->cb) rc->cb(1, NULL, rc->ctx);
    }
    free(rc);
}

void home_chooser_request(HomeChooser *hc, const char *app_id, HomeChooserReqCb cb, void *ctx)
{
    if (!home_chooser_installed(hc)) {
        LangProblem *err = problem_raw(tn("Home Chooser isn't installed"));
        if (cb) cb(0, err, ctx);
        problem_free(err);
        return;
    }
    ReqCtx *rc = calloc(1, sizeof *rc);
    if (!rc) {
        LangProblem *err = problem_raw("out of memory");
        if (cb) cb(0, err, ctx);
        problem_free(err);
        return;
    }
    snprintf(rc->app_id, sizeof rc->app_id, "%s", app_id ? app_id : "");
    rc->cb = cb;
    rc->ctx = ctx;

    cJSON *params = cJSON_CreateObject();
    cJSON_AddStringToObject(params, "id", HOME_CHOOSER_ID);
    cJSON *inner = cJSON_AddObjectToObject(params, "params");
    cJSON_AddStringToObject(inner, "request", rc->app_id);
    LunaCallId cid = luna_call_obj("luna://com.webos.applicationManager/launch", params, 0, on_request_reply, rc);
    cJSON_Delete(params);
    if (cid == 0) {
        LangProblem *err = problem("Home Chooser didn't open: %s", "no answer");
        if (cb) cb(0, err, ctx);
        problem_free(err);
        free(rc);
    }
}

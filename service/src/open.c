/* Opens apps, and has them play a title of the Top Shelf's. */
#include "state.h"

#include "js.h"
#include "luna_bus.h"
#include "service.h"
#include "util.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int answered_ok(const cJSON *r)
{
    return r && !cJSON_IsFalse(js_get(r, "returnValue"));
}

/* ------------------------------------------------------------------ the hint over an app */

#define HINT_MS 1500

static struct {
    char *message; /* the toast waiting for its app to open */
    LoopTimerId timer;
} hint;

static void show_toast(const char *message)
{
    char *line = js_first(message, 200);
    cJSON *p = cJSON_CreateObject();
    cJSON_AddStringToObject(p, "sourceId", NATIVE_ID);
    cJSON_AddStringToObject(p, "message", line ? line : "");
    luna_call_obj("luna://com.webos.notification/createToast", p, 0, NULL, NULL);
    cJSON_Delete(p);
    free(line);
}

static void on_hint_due(Loop *loop, void *ctx)
{
    (void)loop;
    (void)ctx;
    char *message = hint.message;
    hint.message = NULL;
    hint.timer = 0;
    show_toast(message);
    free(message);
}

static void hint_set(const char *message)
{
    loop_timer_cancel(S.loop, hint.timer);
    free(hint.message);
    hint.message = strdup(message);
    hint.timer = loop_timer_add(S.loop, HINT_MS, 0, on_hint_due, NULL);
}

/* What happened since: the hint says this instead, or, gone already, this follows it. */
static void tell_instead(const char *message)
{
    if (!hint.timer) {
        show_toast(message);
        return;
    }
    free(hint.message);
    hint.message = strdup(message);
}

/* ------------------------------------------------------------------ an app */

typedef struct {
    char *id, *toast;
    cJSON *params;
    char video[32]; /* one from the owner's YouTube subscriptions */
    OpenCb cb;
    void *ctx;
} Open;

static void open_done(Open *o, cJSON *answer, int title_opened)
{
    if (o->toast && *o->toast && !title_opened && answered_ok(answer)) hint_set(o->toast);
    OpenCb cb = o->cb;
    void *ctx = o->ctx;
    cJSON_Delete(o->params);
    free(o->id);
    free(o->toast);
    free(o);
    cb(answer, ctx);
}

static void on_launched(const cJSON *payload, void *ctx)
{
    open_done(ctx, cJSON_Duplicate(payload, 1), 0);
}

static void launch(Open *o, const cJSON *params, LunaCallCb cb)
{
    cJSON *p = cJSON_CreateObject();
    cJSON_AddStringToObject(p, "id", o->id);
    if (js_yes(params)) cJSON_AddItemToObject(p, "params", cJSON_Duplicate(params, 1));
    if (!luna_call_obj(LUNA_APPMGR "/launch", p, 0, cb, o)) cb(NULL, o);
    cJSON_Delete(p);
}

/* The title itself was asked for: where it didn't open, the app alone does */
static void title_asked(Open *o, cJSON *answer)
{
    if (answered_ok(answer)) {
        open_done(o, answer, 1);
        return;
    }
    cJSON_Delete(answer);
    launch(o, o->params, on_launched);
}

static void on_video_launched(const cJSON *payload, void *ctx)
{
    title_asked(ctx, cJSON_Duplicate(payload, 1));
}

/* Stock YouTube declares deeplinkingParams ($CONTENTID); YouTube AdFree (webosbrew/youtube-webos) omits it and reads
 * params.contentTarget directly on launch. */
static void on_title(cJSON *answer, void *ctx)
{
    Open *o = ctx;
    if (answer || !o->video[0]) {
        title_asked(o, answer);
        return;
    }
    cJSON *params = cJSON_CreateObject();
    cJSON_AddStringToObject(params, "contentTarget", o->video);
    launch(o, params, on_video_launched);
    cJSON_Delete(params);
}

void open_app(const char *id, const cJSON *params, const char *toast, const char *recommendation, OpenCb cb, void *ctx)
{
    home_clear_wake(S.home);
    Open *o = calloc(1, sizeof *o);
    o->id = strdup(id);
    o->toast = toast ? strdup(toast) : NULL;
    o->params = params ? cJSON_Duplicate(params, 1) : NULL;
    o->cb = cb;
    o->ctx = ctx;
    if (!recommendation || !*recommendation) launch(o, params, on_launched);
    else if (yt_content_id(id, recommendation, o->video, sizeof o->video)) recommendations_open(S.recommendations, id, o->video, on_title, o);
    else recommendations_launch(S.recommendations, id, recommendation, on_title, o);
}

/* ------------------------------------------------------------------ where a title is, when its app can't be told to play it */

typedef void (*WhereCb)(const char *line, void *ctx);

typedef struct {
    char *app, *name;
    WhereCb cb;
    void *ctx;
} Where;

static void where_say(Where *w)
{
    const char *title = apps_title(S.apps, w->app);
    char *line = lang_fmt_dup(tr("“%s” is in %s’s Continue Watching"), w->name, title ? title : w->app);
    w->cb(line, w->ctx);
    free(line);
    free(w->app);
    free(w->name);
    free(w);
}

static void on_where_apps(int err, const cJSON *result, const LangProblem *prob, void *ctx)
{
    where_say(ctx);
}

static void where_it_is(const char *app, const cJSON *item, WhereCb cb, void *ctx)
{
    Where *w = calloc(1, sizeof *w);
    w->app = strdup(app);
    w->name = strdup(js_str(item, "name"));
    w->cb = cb;
    w->ctx = ctx;
    if (apps_title(S.apps, app)) where_say(w);
    else apps_list(S.apps, on_where_apps, w);
}

/* ------------------------------------------------------------------ a title */

/* OK on a title in the Top Shelf: its app opens, then its server has it play the title. The launcher has its answer by
 * then: this takes seconds, and is all that polls, only after an OK. A new run replaces the last, and once the app has
 * been in front any other app there ends it for good (open_foreground; right after the launch Home+ still is, which
 * doesn't count), so nothing starts behind your back. If it can't be done, the toast OK has always shown. */
typedef struct {
    uint64_t run;
    char *app, *id;
    int origin; /* Stremio's titles play in Stremio Origin: by its own link, or, paired, through its receiver */
    int from_start;
    cJSON *item;
    char *hint;
    char *front; /* what was in front as it was asked */
    ReplyCb cb;
    void *ctx;
} Resume;

static struct {
    uint64_t last; /* how many there have been */
    uint64_t run;  /* the one still wanted, 0: none */
    char app[256];
    int seen;      /* its app has been in front */
} now;

void open_foreground(const char *app_id)
{
    if (!now.run) return;
    if (!strcmp(now.app, app_id)) now.seen = 1;
    else if (now.seen) now.run = 0; /* you left it: not wanted, even if you come back before it's ready */
}

void open_nothing(void) { now.run = 0; }

static int still_wanted(void *ctx)
{
    return ((Resume *)ctx)->run == now.run;
}

static int still_in_front(void *ctx)
{
    Resume *r = ctx;
    return still_wanted(r) && !strcmp(home_last_foreground(S.home), r->front);
}

static void resume_free(Resume *r)
{
    free(r->app);
    free(r->id);
    cJSON_Delete(r->item);
    free(r->hint);
    free(r->front);
    free(r);
}

static void answer(Resume *r, int status, cJSON *json)
{
    ReplyCb cb = r->cb;
    r->cb = NULL;
    cb(status, json, r->ctx);
}

static void refuse(Resume *r, int status, const char *why)
{
    cJSON *o = cJSON_CreateObject();
    cJSON_AddFalseToObject(o, "returnValue");
    cJSON_AddStringToObject(o, "errorText", why);
    answer(r, status, o);
    resume_free(r);
}

static void on_where_told(const char *line, void *ctx)
{
    tell_instead(line);
    resume_free(ctx);
}

static void played(Resume *r, int started)
{
    if (started || !still_wanted(r)) resume_free(r);
    else where_it_is(r->app, r->item, on_where_told, r);
}

static void on_jellyfin_played(Loop *loop, int started, void *ctx)
{
    (void)loop;
    if (started == JELLYFIN_OTHERS) {
        const char *user = jellyfin_app_user(S.jellyfin);
        char *line = lang_fmt_dup(tr("Jellyfin is signed in as %s"), *user ? user : "?");
        if (still_wanted(ctx)) tell_instead(line);
        free(line);
        started = 1; /* (said) */
    }
    played(ctx, started);
}

static void on_origin_played(int started, int unpaired, void *ctx)
{
    Resume *r = ctx;
    if (unpaired && still_wanted(r)) {
        tell_instead(stremio_origin_unpaired_toast());
        started = 1; /* (said) */
    }
    played(r, started);
}

/* The app has been opened, and answered for: now it's told what to play */
static void on_opened_to_play(cJSON *json, void *ctx)
{
    Resume *r = ctx;
    int opened = answered_ok(json);
    answer(r, 200, json);
    if (!opened) {
        resume_free(r);
    } else if (r->origin) {
        StremioOriginItem item;
        stremio_origin_item_from_json(r->item, &item);
        stremio_origin_play(S.origin, &item, r->from_start, still_wanted, r, on_origin_played, r);
    } else {
        JellyfinPlayOpts opts = { .app = r->app };
        if (!jellyfin_play_on_tv(S.jellyfin, js_str(r->item, "id"), r->from_start, still_wanted, r, &opts, on_jellyfin_played, r)) played(r, 0);
    }
}

static void on_opened(cJSON *json, void *ctx)
{
    answer(ctx, 200, json);
    resume_free(ctx);
}

static void play(Resume *r)
{
    cJSON *params = NULL;
    if (r->origin) { /* ("cast": no trailer before the title) */
        params = cJSON_CreateObject();
        cJSON_AddNumberToObject(params, "cast", 1);
    }
    open_app(r->app, params, r->hint, NULL, on_opened_to_play, r);
    cJSON_Delete(params);
}

static void on_where_to_look(const char *line, void *ctx)
{
    Resume *r = ctx;
    open_app(r->app, NULL, line, NULL, on_opened, r);
}

/* Stremio Origin isn't running now, so it reads the link it's launched with */
static void on_origin_closed(int wanted, void *ctx)
{
    Resume *r = ctx;
    if (!wanted) { /* another OK, or another app, came meanwhile */
        cJSON *o = cJSON_CreateObject();
        cJSON_AddTrueToObject(o, "returnValue");
        cJSON_AddTrueToObject(o, "superseded");
        on_opened(o, r);
        return;
    }
    char target[STREMIO_ORIGIN_LINK_MAX];
    stremio_origin_link(js_str(r->item, "type"), js_str(r->item, "id"), js_str(r->item, "videoId"), target, sizeof target);
    cJSON *params = cJSON_CreateObject();
    cJSON_AddStringToObject(params, "contentTarget", target);
    open_app(r->app, params, r->hint, NULL, on_opened, r);
    cJSON_Delete(params);
}

static void on_takes_links(int takes, void *ctx)
{
    Resume *r = ctx;
    if (takes) { /* it opens the title by its link, as its own Continue Watching card does */
        char target[STREMIO_ORIGIN_LINK_MAX];
        if (stremio_origin_link(js_str(r->item, "type"), js_str(r->item, "id"), js_str(r->item, "videoId"), target, sizeof target)) {
            refuse(r, 404, "Stremio Origin can't be sent to that title");
            return;
        }
        r->front = strdup(home_last_foreground(S.home));
        stremio_origin_closed(S.origin, still_in_front, r, on_origin_closed, r);
        return;
    }
    StremioOriginStatus st;
    stremio_origin_status(S.origin, &st);
    if (st.paired) play(r);
    else where_it_is(r->app, r->item, on_where_to_look, r); /* (one before 1.2, unpaired: it only opens) */
}

static void known(Resume *r)
{
    if (!r->item) {
        refuse(r, 404, "that title isn't in the list");
        return;
    }
    int under_way = js_yes(js_get(r->item, "positionTicks")) || js_yes(js_get(r->item, "position"));
    r->hint = lang_fmt_dup(under_way && !r->from_start ? tr("Resuming “%s”") : tr("Playing “%s”"), js_str(r->item, "name"));
    if (r->origin && !r->from_start) stremio_origin_takes_links(S.origin, on_takes_links, r);
    else play(r);
}

static void on_jellyfin_known(Loop *loop, cJSON *item, const char *err, void *ctx)
{
    (void)loop;
    Resume *r = ctx;
    if (err) {
        cJSON_Delete(item);
        refuse(r, 500, err);
        return;
    }
    r->item = item;
    known(r);
}

static void on_stremio_known(const cJSON *item, void *ctx)
{
    Resume *r = ctx;
    r->item = item ? cJSON_Duplicate(item, 1) : NULL;
    known(r);
}

void open_resume(const cJSON *body, ReplyCb cb, void *ctx)
{
    const char *source = js_str(body, "source"), *app = js_str(body, "app");
    Resume *r = calloc(1, sizeof *r);
    now.run = r->run = ++now.last;
    now.seen = 0;
    snprintf(now.app, sizeof now.app, "%s", app);
    r->app = strdup(app);
    r->id = strdup(js_str(body, "id"));
    r->origin = !strcmp(source, "stremio");
    r->from_start = js_yes(js_get(body, "fromStart"));
    r->cb = cb;
    r->ctx = ctx;
    if (!*app || (r->origin ? strcmp(app, STREMIO_ORIGIN_APP) : strcmp(source, "jellyfin"))) {
        refuse(r, 400, "app and a source that can play are required");
    } else if (strncmp(r->id, "trakt-", 6) && (r->item = shelf_title(source, r->id))) { /* (Stremio doesn't have Trakt's own) */
        known(r); /* at once: a card is there before its server has answered, which may be asleep */
    } else if (r->origin) {
        stremio_known(S.stremio, S.trakt, r->id, on_stremio_known, r);
    } else if (jellyfin_known(S.jellyfin, r->id, on_jellyfin_known, r) != 0) {
        known(r);
    }
}

/* ------------------------------------------------------------------ pairing with Stremio Origin */

typedef struct {
    ReplyCb cb;
    void *ctx;
} Pair;

static void on_paired(const char *error, void *ctx)
{
    (void)ctx;
    const char *line = stremio_origin_pair_failed_toast(error);
    if (line) tell_instead(line);
}

/* It's open, and shows its code once it's up: the launcher, hidden by then, asks when it's back */
static void on_opened_to_pair(cJSON *json, void *ctx)
{
    Pair p = *(Pair *)ctx;
    free(ctx);
    int opened = answered_ok(json);
    cJSON_Delete(json);
    if (!opened) {
        cJSON *o = cJSON_CreateObject();
        cJSON_AddStringToObject(o, "error", "unopened");
        p.cb(200, o, p.ctx);
        return;
    }
    stremio_origin_pair(S.origin, on_paired, NULL);
    p.cb(200, stremio_origin_status_json(S.origin), p.ctx);
}

void open_pair_origin(ReplyCb cb, void *ctx)
{
    Pair *p = calloc(1, sizeof *p);
    p->cb = cb;
    p->ctx = ctx;
    open_app(STREMIO_ORIGIN_APP, NULL, stremio_origin_pair_hint(), NULL, on_opened_to_pair, p);
}

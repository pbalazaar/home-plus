/* Home+'s service: LG's panels that open by themselves. See reload_guard.h. */
#include "reload_guard.h"
#include "js.h"
#include "lang.h"
#include "luna_bus.h"
#include "luna_util.h"
#include "util.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define SYSUI_URI "luna://com.webos.service.systemUIManager"

enum { PANEL_QS = 0, PANEL_IP = 1, NPANELS = 2 };

static const char *const PANEL_IDS[NPANELS] = {
    RELOAD_GUARD_QUICK_SETTINGS,
    RELOAD_GUARD_INPUT_PICKER
};
static const char *const PANEL_NAMES[NPANELS] = {
    "LG's Quick Settings",
    "LG's Input picker"
};

/* A panel being closed, till LG has answered */
typedef struct Closing {
    ReloadGuard *rg;
    int panel;
    LunaCallId id;
    int asking; /* in the call: it may be answered before its id is known */
    int over;
    struct Closing *next;
} Closing;

struct ReloadGuard {
    Loop *loop;
    void (*missing_fn)(void *ctx);
    int64_t (*now_ms)(void *ctx);
    void (*log_fn)(const char *msg, void *ctx);
    void *ctx;

    int64_t armed[NPANELS];
    int64_t asked[NPANELS];
    int has_asked[NPANELS];
    int64_t since;       /* the last rebuild, and what it was */
    char why[128];

    int has_shown;       /* (what's there as Home+ starts watching was there before) */
    char **shown;        /* the system UIs on screen, as LG last said */
    int nshown;
    Closing *closing;

    char *refused;       /* why LG didn't say, said once in the log (NULL: it did) */
    int missing;
    LunaSubId sub_id;
    LoopTimerId retry_timer;
    int watch_over;
};

static int64_t rg_now(const ReloadGuard *rg)
{
    return rg->now_ms ? rg->now_ms(rg->ctx) : clock_now_ms();
}

static void rg_log(const ReloadGuard *rg, const char *msg)
{
    if (rg->log_fn) rg->log_fn(msg, rg->ctx);
    else log_msg("%s", msg);
}

static int panel_index(const char *id)
{
    if (!id) return -1;
    for (int i = 0; i < NPANELS; i++) {
        if (!strcmp(id, PANEL_IDS[i])) return i;
    }
    return -1;
}

static void free_shown(ReloadGuard *rg)
{
    for (int i = 0; i < rg->nshown; i++) free(rg->shown[i]);
    free(rg->shown);
    rg->shown = NULL;
    rg->nshown = 0;
    rg->has_shown = 0;
}

static int in_list(char *const *list, int n, const char *id)
{
    for (int i = 0; i < n; i++) {
        if (!strcmp(list[i], id)) return 1;
    }
    return 0;
}

static void on_closed(const cJSON *payload, void *arg)
{
    Closing *c = arg, **p = &c->rg->closing;
    if (!payload || cJSON_IsFalse(cJSON_GetObjectItemCaseSensitive(payload, "returnValue"))) {
        const char *why = js_str(payload, "errorText");
        char *msg = lang_fmt_dup("key filters rebuilt: %s didn't close: %s", PANEL_NAMES[c->panel], *why ? why : "no answer");
        if (msg) rg_log(c->rg, msg);
        free(msg);
    }
    while (*p && *p != c) p = &(*p)->next;
    if (*p) *p = c->next;
    if (c->asking) c->over = 1;
    else free(c);
}

static void close_panel(ReloadGuard *rg, int panel)
{
    Closing *c = calloc(1, sizeof *c);
    if (!c) return;
    c->rg = rg;
    c->panel = panel;
    c->next = rg->closing;
    rg->closing = c;
    cJSON *p = cJSON_CreateObject();
    cJSON_AddStringToObject(p, "appId", PANEL_IDS[panel]);
    c->asking = 1;
    c->id = luna_call_obj(SYSUI_URI "/closeByAppId", p, 0, on_closed, c);
    cJSON_Delete(p);
    c->asking = 0;
    if (c->over) free(c);
    else if (!c->id) on_closed(NULL, c);
}

static void on_screen(ReloadGuard *rg, const cJSON *apps)
{
    int count = cJSON_GetArraySize(apps);
    char **ids = calloc((size_t)(count > 0 ? count : 1), sizeof *ids);
    if (!ids) return;
    int nids = 0;
    const cJSON *it;
    cJSON_ArrayForEach(it, apps) {
        const char *id = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(it, "appId"));
        if (id && *id) ids[nids++] = strdup(id);
    }

    int had_before = rg->has_shown;
    char **before = rg->shown;
    int nbefore = rg->nshown;

    rg->shown = ids;
    rg->nshown = nids;
    rg->has_shown = 1;

    if (had_before) {
        int64_t now = rg_now(rg);
        for (int i = 0; i < nids; i++) {
            const char *id = ids[i];
            if (in_list(before, nbefore, id)) continue;
            int pi = panel_index(id);
            if (pi < 0) continue;
            if (!(now < rg->armed[pi])) continue;
            if (rg->has_asked[pi] && (now - rg->asked[pi]) < RELOAD_GUARD_ASKED_MS) continue;

            rg->armed[pi] = 0;
            char msg[320];
            snprintf(msg, sizeof msg,
                     "key filters rebuilt: %s came on screen by itself %lld ms after %s; closing it",
                     PANEL_NAMES[pi], (long long)(now - rg->since), rg->why);
            rg_log(rg, msg);
            close_panel(rg, pi);
        }
    }

    for (int i = 0; i < nbefore; i++) free(before[i]);
    free(before);
}

static void rg_watch(ReloadGuard *rg);

static void on_retry_timer(Loop *loop, void *ctx)
{
    (void)loop;
    ReloadGuard *rg = ctx;
    rg->retry_timer = 0;
    rg_watch(rg);
}

static void rg_again(ReloadGuard *rg, int ms)
{
    if (rg->watch_over) return;
    rg->watch_over = 1;
    free_shown(rg);
    if (rg->loop) {
        if (rg->retry_timer) loop_timer_cancel(rg->loop, rg->retry_timer);
        rg->retry_timer = loop_timer_add(rg->loop, ms, 0, on_retry_timer, rg);
    }
}

static void set_missing(ReloadGuard *rg, int missing)
{
    if (rg->missing == missing) return;
    rg->missing = missing;
    if (rg->missing_fn) rg->missing_fn(rg->ctx);
}

static void on_sub_msg(const cJSON *payload, void *ctx)
{
    ReloadGuard *rg = ctx;
    const cJSON *fg = js_get(payload, "foregroundAppInfo");
    if (cJSON_IsArray(fg)) {
        free(rg->refused);
        rg->refused = NULL;
        on_screen(rg, fg);
        set_missing(rg, 0);
        return;
    }
    if (!cJSON_IsFalse(js_get(payload, "returnValue"))) return;
    const char *said = js_str(payload, "errorText"), *text = *said ? said : "refused";
    if (!rg->refused || strcmp(text, rg->refused) != 0) { /* (a TV without the method: asked again each minute) */
        char *msg = lang_fmt_dup("LG's system UIs on screen: can't watch them: %s", text);
        if (msg) rg_log(rg, msg);
        free(msg);
        free(rg->refused);
        rg->refused = strdup(text);
    }
    rg_again(rg, 60000);
    luna_cancel(rg->sub_id);
    rg->sub_id = 0;
    set_missing(rg, luna_no_service(payload));
}

static void on_sub_cancel(void *ctx)
{
    ReloadGuard *rg = ctx;
    rg->sub_id = 0;
    rg_again(rg, 3000);
}

static void rg_watch(ReloadGuard *rg)
{
    rg->watch_over = 0;
    LunaSubId id = luna_subscribe(SYSUI_URI "/getForegroundAppInfo", "{\"subscribe\":true}",
                                  on_sub_msg, on_sub_cancel, rg);
    if (rg->watch_over) { /* (refused at once) */
        luna_cancel(id);
    } else if (id) {
        rg->sub_id = id;
    } else {
        rg_log(rg, "LG's system UIs on screen: watch failed");
        rg_again(rg, 10000);
    }
}

ReloadGuard *reload_guard_new(const ReloadGuardOpts *opts)
{
    if (!opts) return NULL;
    ReloadGuard *rg = calloc(1, sizeof *rg);
    if (!rg) return NULL;
    rg->loop = opts->loop;
    rg->missing_fn = opts->missing_fn;
    rg->now_ms = opts->now_ms;
    rg->log_fn = opts->log_fn;
    rg->ctx = opts->ctx;
    return rg;
}

void reload_guard_free(ReloadGuard *rg)
{
    if (!rg) return;
    luna_cancel(rg->sub_id);
    if (rg->loop) loop_timer_cancel(rg->loop, rg->retry_timer);
    while (rg->closing) {
        Closing *c = rg->closing;
        rg->closing = c->next;
        luna_cancel(c->id);
        free(c);
    }
    free_shown(rg);
    free(rg->refused);
    free(rg);
}

void reload_guard_start(ReloadGuard *rg)
{
    if (!rg) return;
    rg_watch(rg);
}

void reload_guard_rebuilt(ReloadGuard *rg, const char *what)
{
    if (!rg) return;
    rg->since = rg_now(rg);
    snprintf(rg->why, sizeof rg->why, "%s", what ? what : "");
    for (int i = 0; i < NPANELS; i++) rg->armed[i] = rg->since + RELOAD_GUARD_WATCH_MS;
}

int reload_guard_missing(const ReloadGuard *rg)
{
    return rg && rg->missing;
}

void reload_guard_asked(ReloadGuard *rg, const char *app_id)
{
    if (!rg) return;
    int pi = panel_index(app_id);
    if (pi < 0) return;
    rg->asked[pi] = rg_now(rg);
    rg->has_asked[pi] = 1;
}

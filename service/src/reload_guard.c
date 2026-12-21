/* Home+ native service: reload guard. See reload_guard.h. */
#include "reload_guard.h"
#include "luna_bus.h"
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

struct ReloadGuard {
    Loop *loop;
    int64_t (*now_ms)(void *ctx);
    void (*log_fn)(const char *msg, void *ctx);
    void *ctx;

    int64_t armed[NPANELS];
    int64_t asked[NPANELS];
    int has_asked[NPANELS];
    int64_t since;
    char why[128];

    int has_shown;
    char **shown;
    int nshown;

    char refused[256];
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

typedef struct {
    ReloadGuard *rg;
    int pindex;
} CloseCtx;

static void on_close_reply(const cJSON *payload, void *arg)
{
    CloseCtx *cc = arg;
    const cJSON *rv = payload ? cJSON_GetObjectItemCaseSensitive(payload, "returnValue") : NULL;
    if (!payload || cJSON_IsFalse(rv)) {
        const char *et = payload ? cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(payload, "errorText")) : NULL;
        char buf[300];
        snprintf(buf, sizeof buf, "key filters rebuilt: %s didn't close: %s",
                 PANEL_NAMES[cc->pindex], (et && *et) ? et : "no answer");
        rg_log(cc->rg, buf);
    }
    free(cc);
}

static void on_screen(ReloadGuard *rg, const cJSON *apps)
{
    int count = cJSON_GetArraySize(apps);
    char **ids = calloc((size_t)(count > 0 ? count : 1), sizeof *ids);
    if (!ids) return;
    int nids = 0;
    for (int i = 0; i < count; i++) {
        const cJSON *it = cJSON_GetArrayItem(apps, i);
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

            cJSON *p = cJSON_CreateObject();
            cJSON_AddStringToObject(p, "appId", id);
            CloseCtx *cc = malloc(sizeof *cc);
            if (cc) {
                cc->rg = rg;
                cc->pindex = pi;
                if (luna_call_obj(SYSUI_URI "/closeByAppId", p, 0, on_close_reply, cc) == 0) free(cc);
            }
            cJSON_Delete(p);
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

static void on_sub_msg(const cJSON *payload, void *ctx)
{
    ReloadGuard *rg = ctx;
    const cJSON *fg = payload ? cJSON_GetObjectItemCaseSensitive(payload, "foregroundAppInfo") : NULL;
    if (cJSON_IsArray(fg)) {
        rg->refused[0] = '\0';
        on_screen(rg, fg);
        return;
    }
    const cJSON *rv = payload ? cJSON_GetObjectItemCaseSensitive(payload, "returnValue") : NULL;
    if (!cJSON_IsFalse(rv)) return;
    const char *et = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(payload, "errorText"));
    const char *text = (et && *et) ? et : "refused";
    if (strcmp(text, rg->refused) != 0) {
        char msg[320];
        snprintf(msg, sizeof msg, "LG's system UIs on screen: can't watch them: %s", text);
        rg_log(rg, msg);
        snprintf(rg->refused, sizeof rg->refused, "%s", text);
    }
    rg_again(rg, 60000);
    if (rg->sub_id) {
        LunaSubId s = rg->sub_id;
        rg->sub_id = 0;
        luna_cancel(s);
    }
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
    rg->sub_id = luna_subscribe(SYSUI_URI "/getForegroundAppInfo", "{\"subscribe\":true}",
                                on_sub_msg, on_sub_cancel, rg);
    if (rg->sub_id == 0) {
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
    rg->now_ms = opts->now_ms;
    rg->log_fn = opts->log_fn;
    rg->ctx = opts->ctx;
    return rg;
}

void reload_guard_free(ReloadGuard *rg)
{
    if (!rg) return;
    if (rg->sub_id) {
        luna_cancel(rg->sub_id);
        rg->sub_id = 0;
    }
    if (rg->loop && rg->retry_timer) {
        loop_timer_cancel(rg->loop, rg->retry_timer);
        rg->retry_timer = 0;
    }
    free_shown(rg);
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

void reload_guard_asked(ReloadGuard *rg, const char *app_id)
{
    if (!rg) return;
    int pi = panel_index(app_id);
    if (pi < 0) return;
    rg->asked[pi] = rg_now(rg);
    rg->has_asked[pi] = 1;
}

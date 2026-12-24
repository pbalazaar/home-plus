/* Home+ native service: the TV's inputs, for the launcher's row above the apps. */
#include "inputs.h"

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "control.h"
#include "js.h"
#include "luna_bus.h"
#include "util.h"

#define EIM          "luna://com.webos.service.eim/getAllInputStatus"
#define WAIT_MS      2000
#define KEPT_MS      10000 /* an answer that came late is good for this long */
#define RETRY_MS     10000
#define NOT_BEGUN_MS 30000

typedef struct Waiting Waiting;
struct Waiting {
    Inputs *in;
    LoopTimerId timer;
    InputsCb cb;
    void *ctx;
    Waiting *next;
};

struct Inputs {
    InputsOpts opts;
    LunaSubId sub;
    LoopTimerId retry;
    char *seen; /* what was plugged in as eim last said, NULL until it has */

    /* One call at a time: whoever asks while eim is still answering waits for the same answer. */
    int asking;
    LunaCallId call;
    Waiting *waiting;
    int late; /* someone has gone without its answer */
    cJSON *kept;
    int64_t kept_at;
};

int inputs_mode(const cJSON *prefs)
{
    return (cJSON_IsTrue(js_get(prefs, "inputsRow")) ? INPUTS_ROW : 0) |
           (cJSON_IsTrue(js_get(prefs, "inputsGrid")) ? INPUTS_GRID : 0);
}

static int inputs_on(void)
{
    cJSON *cfg = config_read();
    int on = inputs_mode(js_get(cfg, "prefs"));
    cJSON_Delete(cfg);
    return on;
}

/* ------------------------------------------------------------------ asked along with the apps */

static void answer(Waiting *w, const cJSON *eim)
{
    Waiting **at = &w->in->waiting;
    while (*at != w) at = &(*at)->next;
    *at = w->next;
    loop_timer_cancel(w->in->opts.loop, w->timer);
    w->cb(eim, w->ctx);
    free(w);
}

static void on_wait_over(Loop *loop, void *ctx)
{
    Waiting *w = ctx;
    log_msg("inputs: no answer from eim in time");
    w->in->late = 1;
    answer(w, NULL);
}

/* A late answer is kept, so that the request its "apps" brings doesn't ask eim again: that could be slow again, and so
 * on without an end. For the same reason a refusal says nothing (the bus's own, when eim never answers, is one too);
 * to those who still wait it's an answer like any other: Live TV isn't eim's to list. */
static void on_answer(const cJSON *eim, void *ctx)
{
    Inputs *in = ctx;
    int late = in->late;
    in->asking = in->late = 0;
    in->call = 0;
    if (late && eim && !cJSON_IsFalse(js_get(eim, "returnValue"))) {
        cJSON_Delete(in->kept);
        in->kept = cJSON_Duplicate(eim, 1);
        in->kept_at = clock_now_ms();
        in->opts.emit("apps", in->opts.ctx);
    }
    while (in->waiting) answer(in->waiting, eim);
}

static void ask_eim(Inputs *in)
{
    in->asking = 1;
    LunaCallId call = luna_call(EIM, "{}", 0, on_answer, in);
    if (!call) on_answer(NULL, in);
    else if (in->asking) in->call = call; /* (a test's bus can have answered already) */
}

void inputs_ask(Inputs *in, InputsCb cb, void *ctx)
{
    if (!in || !inputs_on()) {
        cb(NULL, ctx);
        return;
    }
    cJSON *kept = in->kept;
    in->kept = NULL;
    if (kept && clock_now_ms() - in->kept_at < KEPT_MS) {
        cb(kept, ctx);
        cJSON_Delete(kept);
        return;
    }
    cJSON_Delete(kept);

    Waiting *w = calloc(1, sizeof *w);
    if (!w) {
        cb(NULL, ctx);
        return;
    }
    *w = (Waiting){ .in = in, .cb = cb, .ctx = ctx, .next = in->waiting };
    w->timer = loop_timer_add(in->opts.loop, in->opts.wait_ms > 0 ? in->opts.wait_ms : WAIT_MS, 0, on_wait_over, w);
    in->waiting = w;
    if (!in->asking) ask_eim(in);
}

/* ------------------------------------------------------------------ followed */

/* The inputs with something plugged in, as the row names them. (One behind another changes there and not in its port's
 * hdmiPlugIn: a player behind an AV receiver turned on.) */
static char *plugged(const cJSON *eim)
{
    cJSON *list = control_inputs(eim, 0);
    const cJSON *d;
    StrBuf s;
    sb_init(&s);
    cJSON_ArrayForEach(d, list) {
        if (!cJSON_IsTrue(js_get(d, "plugged"))) continue;
        sb_printf(&s, "%s\t%s\t%s\n", js_str(d, "appId"), js_str(d, "label"), js_str(d, "device"));
    }
    cJSON_Delete(list);
    return sb_take(&s);
}

/* What eim says to a call from before the change may be from before it too, and so may what's kept: neither is used.
 * Those who wait still have an answer coming, to a call of now. */
static void start_over(Inputs *in)
{
    cJSON_Delete(in->kept);
    in->kept = NULL;
    if (!in->asking) return;
    luna_cancel(in->call);
    in->call = 0;
    in->asking = in->late = 0;
    if (in->waiting) ask_eim(in);
}

static void on_inputs(const cJSON *eim, void *ctx)
{
    Inputs *in = ctx;
    if (!cJSON_IsArray(js_get(eim, "devices"))) return;
    char *now = plugged(eim), *before = in->seen;
    int changed = before && now && strcmp(before, now); /* (its first is how things are) */
    in->seen = now;
    free(before);
    if (!changed) return;
    start_over(in);
    if (!inputs_on()) return;
    log_msg("inputs changed");
    in->opts.emit("apps", in->opts.ctx);
}

static void on_retry(Loop *loop, void *ctx)
{
    inputs_start(ctx);
}

static void follow_later(Inputs *in, int ms)
{
    in->retry = loop_timer_add(in->opts.loop, in->opts.retry_ms > 0 ? in->opts.retry_ms : ms, 0, on_retry, in);
}

static void on_ended(void *ctx)
{
    Inputs *in = ctx;
    in->sub = 0;
    log_msg("inputs subscription cancelled; retrying");
    follow_later(in, RETRY_MS);
}

void inputs_start(Inputs *in)
{
    in->sub = luna_subscribe(EIM, "{\"subscribe\":true}", on_inputs, on_ended, in);
    if (in->sub) return;
    log_msg("inputs watch failed");
    follow_later(in, NOT_BEGUN_MS);
}

/* ------------------------------------------------------------------ */

Inputs *inputs_new(const InputsOpts *opts)
{
    Inputs *in = calloc(1, sizeof *in);
    if (in) in->opts = *opts;
    return in;
}

void inputs_free(Inputs *in)
{
    if (!in) return;
    luna_cancel(in->sub);
    luna_cancel(in->call);
    loop_timer_cancel(in->opts.loop, in->retry);
    while (in->waiting) answer(in->waiting, NULL);
    cJSON_Delete(in->kept);
    free(in->seen);
    free(in);
}

/* Home+ native service: Spoken guidance & webOS Audio Guidance sync. */
#include "speech.h"
#include "js.h"
#include "luna_bus.h"
#include "util.h"

#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#define LUNA_SETTINGS_GET "luna://com.webos.settingsservice/getSystemSettings"
#define LUNA_SETTINGS_SET "luna://com.webos.settingsservice/setSystemSettings"
#define LUNA_TTS_SPEAK    "luna://com.webos.service.tts/speak"
#define LUNA_TTS_STOP     "luna://com.webos.service.tts/stop"

#define SPEECH_MAX_TEXT   512
#define SPEECH_MAX_TRIES  12
#define DEFAULT_RETRY_MS  150
#define DEFAULT_SUB_MS    3000
#define SUB_FAIL_MS       10000

typedef struct SetOp SetOp;
typedef struct SpeakOp SpeakOp;

struct Speech {
    Loop *loop;
    SpeechOpts opts;
    int stopped;
    int tv_audio_guidance; /* -1 unknown, 0 off, 1 on */
    int refused_logged;
    uint64_t speech_change;

    LunaSubId sub_id;
    LoopTimerId sub_retry_timer;

    SetOp *set_ops;
    SpeakOp *speak_ops;
};

struct SetOp {
    Speech *sp;
    uint64_t change;
    int enabled;
    int flipped_tv;
    int tries;
    unsigned step; /* one per call made: a later one's id isn't overwritten by an earlier's */
    int in_call;
    int done;
    LunaCallId call_id;
    LoopTimerId timer_id;
    SpeechSetCb cb;
    void *ctx;
    struct SetOp *prev;
    struct SetOp *next;
};

struct SpeakOp {
    Speech *sp;
    int in_call;
    int done;
    LunaCallId call_id;
    SpeechCb cb;
    void *ctx;
    struct SpeakOp *prev;
    struct SpeakOp *next;
};

static int is_uninstalling(const Speech *sp)
{
    return sp->stopped || (sp->opts.is_uninstalling && sp->opts.is_uninstalling(sp->opts.cb_ctx));
}

static int min_timeout(int cap_ms)
{
    int def = luna_default_timeout_ms();
    return def < cap_ms ? def : cap_ms;
}

static int reply_ok(const cJSON *r)
{
    return js_yes(js_get(r, "returnValue"));
}

static int is_audio_guidance_off(const cJSON *r)
{
    if (!r) return 0;
    const cJSON *code = cJSON_GetObjectItemCaseSensitive(r, "errorCode");
    if (cJSON_IsNumber(code) && code->valuedouble == 8101) return 1;
    if (cJSON_IsString(code) && code->valuestring && strcmp(code->valuestring, "8101") == 0) return 1;
    const cJSON *text = cJSON_GetObjectItemCaseSensitive(r, "errorText");
    if (cJSON_IsString(text) && contains_ci(text->valuestring, "audio guidance is off")) return 1;
    return 0;
}

static void noop_luna_cb(const cJSON *payload, void *ctx)
{
    (void)payload;
    (void)ctx;
}

/* ------------------------------------------------------------------ list helpers */

static void set_op_unlink(SetOp *op)
{
    Speech *sp = op->sp;
    if (!sp) return;
    if (op->prev) op->prev->next = op->next;
    else if (sp->set_ops == op) sp->set_ops = op->next;
    if (op->next) op->next->prev = op->prev;
    op->prev = op->next = NULL;
}

static void set_op_finish(SetOp *op, int err, LangProblem *prob, int superseded)
{
    if (op->done) {
        problem_free(prob);
        return;
    }
    op->done = 1;
    if (op->timer_id) {
        loop_timer_cancel(op->sp->loop, op->timer_id);
        op->timer_id = 0;
    }
    if (op->call_id) {
        luna_cancel(op->call_id);
        op->call_id = 0;
    }
    set_op_unlink(op);
    SpeechSetCb cb = op->cb;
    void *ctx = op->ctx;
    if (op->in_call == 0) free(op);
    if (cb) cb(err, prob, superseded, ctx);
    problem_free(prob);
}

static void set_op_begin_tv(SetOp *op, int on, LunaCallCb cb);
static void set_op_begin_speak(SetOp *op, const char *text, LunaCallCb cb);

static void speak_op_unlink(SpeakOp *op)
{
    Speech *sp = op->sp;
    if (!sp) return;
    if (op->prev) op->prev->next = op->next;
    else if (sp->speak_ops == op) sp->speak_ops = op->next;
    if (op->next) op->next->prev = op->prev;
    op->prev = op->next = NULL;
}

/* ------------------------------------------------------------------ subscription */

static void watch_audio_guidance(Speech *sp);

static void on_sub_retry(Loop *loop, void *ctx)
{
    (void)loop;
    Speech *sp = ctx;
    sp->sub_retry_timer = 0;
    watch_audio_guidance(sp);
}

static void on_audio_guidance_msg(const cJSON *p, void *ctx)
{
    Speech *sp = ctx;
    if (is_uninstalling(sp) || !p) return;

    const cJSON *settings = cJSON_GetObjectItemCaseSensitive(p, "settings");
    const cJSON *ag = cJSON_IsObject(settings)
        ? cJSON_GetObjectItemCaseSensitive(settings, "audioGuidance") : NULL;
    const char *val = cJSON_IsString(ag) ? ag->valuestring : NULL;

    if (!val || (strcmp(val, "on") != 0 && strcmp(val, "off") != 0)) {
        const cJSON *rv = cJSON_GetObjectItemCaseSensitive(p, "returnValue");
        if (cJSON_IsFalse(rv)) {
            if (!sp->refused_logged) {
                const cJSON *et = cJSON_GetObjectItemCaseSensitive(p, "errorText");
                log_msg("audio guidance setting unavailable: %s",
                        cJSON_IsString(et) && et->valuestring[0] ? et->valuestring : "no reason given");
                sp->refused_logged = 1;
            }
        }
        return;
    }

    int on = (strcmp(val, "on") == 0);
    if (sp->tv_audio_guidance == on) return;
    sp->tv_audio_guidance = on;
    log_msg("TV Audio Guidance is %s", val);
    if (sp->opts.emit) sp->opts.emit("prefs", sp->opts.cb_ctx);
}

static void on_audio_guidance_cancel(void *ctx)
{
    Speech *sp = ctx;
    sp->sub_id = 0;
    if (is_uninstalling(sp)) return;
    log_msg("TV Audio Guidance: subscription cancelled; retrying");
    if (sp->sub_retry_timer) loop_timer_cancel(sp->loop, sp->sub_retry_timer);
    int delay = sp->opts.sub_retry_ms > 0 ? sp->opts.sub_retry_ms : DEFAULT_SUB_MS;
    sp->sub_retry_timer = loop_timer_add(sp->loop, delay, 0, on_sub_retry, sp);
}

static void watch_audio_guidance(Speech *sp)
{
    if (is_uninstalling(sp) || sp->sub_id) return;
    sp->sub_id = luna_subscribe(
        LUNA_SETTINGS_GET,
        "{\"category\":\"option\",\"keys\":[\"audioGuidance\"],\"subscribe\":true}",
        on_audio_guidance_msg, on_audio_guidance_cancel, sp);
    if (!sp->sub_id) {
        log_msg("audio guidance watch failed");
        if (sp->sub_retry_timer) loop_timer_cancel(sp->loop, sp->sub_retry_timer);
        sp->sub_retry_timer = loop_timer_add(sp->loop, SUB_FAIL_MS, 0, on_sub_retry, sp);
    }
}

/* ------------------------------------------------------------------ lifecycle */

Speech *speech_new(Loop *loop, const SpeechOpts *opts)
{
    if (!loop) return NULL;
    Speech *sp = calloc(1, sizeof *sp);
    if (!sp) return NULL;
    sp->loop = loop;
    if (opts) sp->opts = *opts;
    sp->tv_audio_guidance = -1;
    return sp;
}

void speech_start(Speech *sp)
{
    if (!sp || sp->stopped) return;
    watch_audio_guidance(sp);
}

void speech_stop(Speech *sp)
{
    if (!sp) return;
    sp->stopped = 1;
    if (sp->sub_id) {
        luna_cancel(sp->sub_id);
        sp->sub_id = 0;
    }
    if (sp->sub_retry_timer) {
        loop_timer_cancel(sp->loop, sp->sub_retry_timer);
        sp->sub_retry_timer = 0;
    }
    while (sp->set_ops) {
        SetOp *op = sp->set_ops;
        set_op_finish(op, -1, problem("Spoken guidance is unavailable."), 0);
    }
    while (sp->speak_ops) {
        SpeakOp *op = sp->speak_ops;
        if (op->call_id) {
            luna_cancel(op->call_id);
            op->call_id = 0;
        }
        speak_op_unlink(op);
        SpeechCb cb = op->cb;
        void *ctx = op->ctx;
        free(op);
        if (cb) {
            LangProblem *p = problem("Spoken guidance is unavailable.");
            cb(-1, p, ctx);
            problem_free(p);
        }
    }
}

void speech_free(Speech *sp)
{
    if (!sp) return;
    speech_stop(sp);
    free(sp);
}

/* ------------------------------------------------------------------ state helpers */

int speech_tv_audio_guidance(const Speech *sp)
{
    return sp ? sp->tv_audio_guidance : -1;
}

int speech_enabled_for_prefs(const Speech *sp, const cJSON *prefs)
{
    if (sp && sp->tv_audio_guidance >= 0) return sp->tv_audio_guidance;
    return js_yes(js_get(prefs, "spoken"));
}

int speech_enabled(const Speech *sp, const cJSON *cfg)
{
    const cJSON *prefs = cJSON_IsObject(cfg) ? cJSON_GetObjectItemCaseSensitive(cfg, "prefs") : NULL;
    return speech_enabled_for_prefs(sp, prefs);
}

cJSON *speech_effective_prefs(const Speech *sp, const cJSON *cfg)
{
    const cJSON *src = cJSON_IsObject(cfg) ? cJSON_GetObjectItemCaseSensitive(cfg, "prefs") : NULL;
    cJSON *out = cJSON_IsObject(src) ? cJSON_Duplicate(src, 1) : cJSON_CreateObject();
    if (!out) return NULL;
    if (sp && sp->tv_audio_guidance >= 0) js_set(out, "spoken", cJSON_CreateBool(sp->tv_audio_guidance));
    return out;
}

/* ------------------------------------------------------------------ speech_set_spoken */

static LunaCallId call_set_tv_audio_guidance(int on, LunaCallCb cb, void *ctx)
{
    const char *params = on
        ? "{\"category\":\"option\",\"settings\":{\"audioGuidance\":\"on\"}}"
        : "{\"category\":\"option\",\"settings\":{\"audioGuidance\":\"off\"}}";
    return luna_call(LUNA_SETTINGS_SET, params, min_timeout(3000), cb, ctx);
}

static LunaCallId call_speak_once(const char *text, LunaCallCb cb, void *ctx)
{
    cJSON *p = cJSON_CreateObject();
    if (!p) return 0;
    cJSON_AddStringToObject(p, "text", text);
    cJSON_AddBoolToObject(p, "clear", 1);
    LunaCallId id = luna_call_obj(LUNA_TTS_SPEAK, p, min_timeout(2000), cb, ctx);
    cJSON_Delete(p);
    return id;
}

static void set_op_called(SetOp *op, unsigned step, LunaCallId id, LunaCallCb cb)
{
    op->in_call--;
    if (op->done) {
        if (op->in_call == 0) free(op);
        return;
    }
    if (!id) {
        cb(NULL, op);
        return;
    }
    if (op->step == step) op->call_id = id; /* (an answer that came at once may have made the next call) */
}

static void set_op_begin_tv(SetOp *op, int on, LunaCallCb cb)
{
    unsigned step = ++op->step;
    op->in_call++;
    set_op_called(op, step, call_set_tv_audio_guidance(on, cb, op), cb);
}

static void set_op_begin_speak(SetOp *op, const char *text, LunaCallCb cb)
{
    unsigned step = ++op->step;
    op->in_call++;
    set_op_called(op, step, call_speak_once(text, cb, op), cb);
}

static void on_revert_fail_done(const cJSON *payload, void *ctx)
{
    (void)payload;
    SetOp *op = ctx;
    op->call_id = 0;
    op->sp->tv_audio_guidance = 0;
    set_op_finish(op, -1, problem("Spoken guidance is unavailable."), 0);
}

static void on_revert_superseded_done(const cJSON *payload, void *ctx)
{
    (void)payload;
    SetOp *op = ctx;
    op->call_id = 0;
    op->sp->tv_audio_guidance = 0;
    set_op_finish(op, 0, NULL, 1);
}

static void probe_step(SetOp *op);

static void on_probe_timer(Loop *loop, void *ctx)
{
    (void)loop;
    SetOp *op = ctx;
    op->timer_id = 0;
    probe_step(op);
}

/* no sample: the TV's switch goes back if it was flipped for it, and it's refused */
static void probe_failed(SetOp *op)
{
    if (op->flipped_tv) {
        set_op_begin_tv(op, 0, on_revert_fail_done);
        return;
    }
    set_op_finish(op, -1, problem("Spoken guidance is unavailable."), 0);
}

static void on_probe_reply(const cJSON *payload, void *ctx)
{
    SetOp *op = ctx;
    op->call_id = 0;
    Speech *sp = op->sp;

    if (reply_ok(payload)) {
        if (op->change != sp->speech_change) {
            if (op->flipped_tv) {
                set_op_begin_tv(op, 0, on_revert_superseded_done);
                return;
            }
            set_op_finish(op, 0, NULL, 1);
            return;
        }
        if (op->flipped_tv) sp->tv_audio_guidance = 1;
        set_op_finish(op, 0, NULL, 0);
        return;
    }

    if (is_audio_guidance_off(payload)) { /* the TV's speech hasn't seen the switch yet */
        int delay = sp->opts.retry_delay_ms > 0 ? sp->opts.retry_delay_ms : DEFAULT_RETRY_MS;
        op->timer_id = loop_timer_add(sp->loop, delay, 0, on_probe_timer, op);
        if (op->timer_id) return;
    }
    probe_failed(op);
}

static void probe_step(SetOp *op)
{
    /* turned off meanwhile, or tried often enough: no sample came, as far as this switch-on goes */
    if (op->change != op->sp->speech_change || op->tries >= SPEECH_MAX_TRIES) {
        probe_failed(op);
        return;
    }
    op->tries++;
    set_op_begin_speak(op, tr("Spoken guidance is on."), on_probe_reply);
}

static void on_enable_tv_done(const cJSON *payload, void *ctx)
{
    SetOp *op = ctx;
    op->call_id = 0;
    if (!reply_ok(payload)) {
        set_op_finish(op, -1, problem("Spoken guidance is unavailable."), 0);
        return;
    }
    op->flipped_tv = 1;
    probe_step(op);
}

static void on_initial_sample_reply(const cJSON *payload, void *ctx)
{
    SetOp *op = ctx;
    op->call_id = 0;
    Speech *sp = op->sp;

    if (reply_ok(payload)) {
        set_op_finish(op, 0, NULL, op->change != sp->speech_change);
        return;
    }
    if (is_audio_guidance_off(payload)) {
        set_op_begin_tv(op, 1, on_enable_tv_done);
        return;
    }
    set_op_finish(op, -1, problem("Spoken guidance is unavailable."), 0);
}

static void on_disable_tv_done(const cJSON *payload, void *ctx)
{
    SetOp *op = ctx;
    op->call_id = 0;
    if (!reply_ok(payload)) {
        set_op_finish(op, -1, problem("Spoken guidance is unavailable."), 0);
        return;
    }
    op->sp->tv_audio_guidance = 0;
    luna_call(LUNA_TTS_STOP, "{}", 1000, noop_luna_cb, NULL);
    set_op_finish(op, 0, NULL, 0);
}

void speech_set_spoken(Speech *sp, int enabled, const cJSON *cfg,
                       SpeechSetCb cb, void *ctx)
{
    if (!sp || sp->stopped) {
        LangProblem *p = problem("Spoken guidance is unavailable.");
        if (cb) cb(-1, p, 0, ctx);
        problem_free(p);
        return;
    }

    uint64_t change = ++sp->speech_change;

    if (enabled && !speech_enabled(sp, cfg)) {
        SetOp *op = calloc(1, sizeof *op);
        if (!op) {
            LangProblem *p = problem("Spoken guidance is unavailable.");
            if (cb) cb(-1, p, 0, ctx);
            problem_free(p);
            return;
        }
        op->sp = sp;
        op->change = change;
        op->enabled = 1;
        op->cb = cb;
        op->ctx = ctx;
        op->next = sp->set_ops;
        if (sp->set_ops) sp->set_ops->prev = op;
        sp->set_ops = op;

        if (sp->tv_audio_guidance == 0) {
            set_op_begin_tv(op, 1, on_enable_tv_done);
        } else {
            set_op_begin_speak(op, tr("Spoken guidance is on."), on_initial_sample_reply);
        }
        return;
    }

    if (!enabled && sp->tv_audio_guidance == 1) {
        SetOp *op = calloc(1, sizeof *op);
        if (!op) {
            LangProblem *p = problem("Spoken guidance is unavailable.");
            if (cb) cb(-1, p, 0, ctx);
            problem_free(p);
            return;
        }
        op->sp = sp;
        op->change = change;
        op->enabled = 0;
        op->cb = cb;
        op->ctx = ctx;
        op->next = sp->set_ops;
        if (sp->set_ops) sp->set_ops->prev = op;
        sp->set_ops = op;

        set_op_begin_tv(op, 0, on_disable_tv_done);
        return;
    }

    if (cb) cb(0, NULL, 0, ctx);
}

/* ------------------------------------------------------------------ speech_speak */

/* anything but the white space and line ends String.prototype.trim() takes off */
static int has_non_space(const char *s)
{
    const unsigned char *p = (const unsigned char *)s;
    while (*p) {
        uint32_t c = *p;
        int n = 0;
        if (c >= 0xF0) { c &= 0x07; n = 3; }
        else if (c >= 0xE0) { c &= 0x0F; n = 2; }
        else if (c >= 0xC0) { c &= 0x1F; n = 1; }
        p++;
        for (; n && (*p & 0xC0) == 0x80; n--, p++) c = c << 6 | (*p & 0x3F);
        int space = (c >= 9 && c <= 13) || c == 0x20 || c == 0xA0 || c == 0x1680 || (c >= 0x2000 && c <= 0x200A) ||
                    c == 0x2028 || c == 0x2029 || c == 0x202F || c == 0x205F || c == 0x3000 || c == 0xFEFF;
        if (!space) return 1;
    }
    return 0;
}

static void on_speak_reply(const cJSON *payload, void *ctx)
{
    SpeakOp *op = ctx;
    if (op->done) return;
    op->done = 1;
    op->call_id = 0;
    speak_op_unlink(op);
    SpeechCb cb = op->cb;
    void *uctx = op->ctx;
    if (op->in_call == 0) free(op);

    if (reply_ok(payload)) {
        if (cb) cb(0, NULL, uctx);
    } else {
        LangProblem *p = problem("Spoken guidance is unavailable.");
        if (cb) cb(-1, p, uctx);
        problem_free(p);
    }
}

void speech_speak(Speech *sp, const char *text, const cJSON *cfg,
                  SpeechCb cb, void *ctx)
{
    if (!sp || sp->stopped || !speech_enabled(sp, cfg) ||
        !text || js_length(text) > SPEECH_MAX_TEXT || !has_non_space(text)) {
        LangProblem *p = problem("Spoken guidance is unavailable.");
        if (cb) cb(-1, p, ctx);
        problem_free(p);
        return;
    }

    SpeakOp *op = calloc(1, sizeof *op);
    if (!op) {
        LangProblem *p = problem("Spoken guidance is unavailable.");
        if (cb) cb(-1, p, ctx);
        problem_free(p);
        return;
    }
    op->sp = sp;
    op->cb = cb;
    op->ctx = ctx;
    op->next = sp->speak_ops;
    if (sp->speak_ops) sp->speak_ops->prev = op;
    sp->speak_ops = op;

    op->in_call++;
    LunaCallId id = call_speak_once(text, on_speak_reply, op);
    op->in_call--;
    if (op->done) {
        if (op->in_call == 0) free(op);
        return;
    }
    if (!id) {
        on_speak_reply(NULL, op);
        return;
    }
    op->call_id = id;
}

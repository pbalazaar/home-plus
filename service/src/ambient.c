/* Home+ native service: Ambient light controls — HyperHDR LEDs & PicCap capture
 * (service/ambient.js parity). */
#include "ambient.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "http_client.h"
#include "lang.h"
#include "luna_bus.h"
#include "util.h"

#define SERVICES_DIR  "/media/developer/apps/usr/palm/services"
#define LUNA_LOADER   "luna://org.webosbrew.hyperhdr.loader.service"
#define LUNA_PICCAP   "luna://org.webosbrew.piccap.service"
#define RPC_TIMEOUT   2000
#define RETRY_START_MS 2000

struct Ambient {
    int refcount;
    int alive;
    Loop *loop;
    WorkPool *work;

    char hyperhdr_url[512];
    char hyperhdr_dir[1024];
    char piccap_dir[1024];
    char paused_path[1024];
    int again_ms;

    int paused;
    LoopTimerId again_timer;
    LoopTimerId retry_timer;
    LoopTimerId recover_timer;

    ControlExtra controls[2];
};

static void amb_ref(Ambient *a)
{
    if (a) a->refcount++;
}

static void amb_unref(Ambient *a)
{
    if (!a) return;
    if (--a->refcount > 0) return;
    free(a);
}

static int luna_reply_ok(const cJSON *r)
{
    if (!r || !cJSON_IsObject(r)) return 0;
    return !cJSON_IsFalse(cJSON_GetObjectItemCaseSensitive(r, "returnValue"));
}

static const char *luna_err(const cJSON *r, const char *fallback)
{
    if (r) {
        const char *et = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(r, "errorText"));
        if (et && et[0]) return et;
    }
    return fallback;
}

static void call_luna_empty(const char *uri, LunaCallCb cb, void *ctx)
{
    LunaCallId id = luna_call(uri, "{}", 0, cb, ctx);
    if (id == 0 && cb) {
        cJSON *err = cJSON_CreateObject();
        cJSON_AddFalseToObject(err, "returnValue");
        cJSON_AddStringToObject(err, "errorText", "no answer");
        cb(err, ctx);
        cJSON_Delete(err);
    }
}

static void set_paused(Ambient *a, int on)
{
    a->paused = on ? 1 : 0;
    if (on) {
        (void)tmp_write(a->paused_path, "", 0);
    } else {
        (void)unlink(a->paused_path);
    }
}

/* ------------------------------------------------------------------ HyperHDR JSON-RPC */

typedef void (*RpcCb)(const cJSON *json, const char *err, void *ctx);

typedef struct {
    Ambient *amb;
    RpcCb cb;
    void *ctx;
} RpcJob;

static void on_rpc_done(Loop *loop, HttpJsonResp *resp, void *ctx)
{
    (void)loop;
    RpcJob *j = ctx;
    if (!j->amb->alive) {
        if (j->cb) j->cb(NULL, "ambient closed", j->ctx);
        amb_unref(j->amb);
        free(j);
        return;
    }
    if (resp->err != HTTP_OK || !resp->json ||
        cJSON_IsFalse(cJSON_GetObjectItemCaseSensitive(resp->json, "success"))) {
        char err[320];
        const char *je = resp->json ? cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(resp->json, "error")) : NULL;
        if (je && je[0]) {
            snprintf(err, sizeof err, "HyperHDR: %s", je);
        } else if (resp->err == HTTP_OK) {
            snprintf(err, sizeof err, "HyperHDR: %d", resp->status);
        } else {
            snprintf(err, sizeof err, "HyperHDR: %s", resp->error[0] ? resp->error : "request failed");
        }
        if (j->cb) j->cb(NULL, err, j->ctx);
    } else {
        if (j->cb) j->cb(resp->json, NULL, j->ctx);
    }
    amb_unref(j->amb);
    free(j);
}

static void hyperhdr_rpc(Ambient *a, const cJSON *cmd, RpcCb cb, void *ctx)
{
    cJSON *body = cJSON_Duplicate(cmd, 1);
    cJSON_AddNumberToObject(body, "tan", 1);
    char *s = cJSON_PrintUnformatted(body);
    cJSON_Delete(body);
    if (!s) {
        if (cb) cb(NULL, "HyperHDR: out of memory", ctx);
        return;
    }

    RpcJob *j = calloc(1, sizeof *j);
    if (!j) {
        free(s);
        if (cb) cb(NULL, "HyperHDR: out of memory", ctx);
        return;
    }
    amb_ref(a);
    j->amb = a;
    j->cb = cb;
    j->ctx = ctx;

    WorkId id = http_request_json_async(a->work, a->loop, "POST", a->hyperhdr_url,
                                        NULL, 0, s, strlen(s), RPC_TIMEOUT, on_rpc_done, j);
    free(s);
    if (id == 0) {
        amb_unref(a);
        free(j);
        if (cb) cb(NULL, "HyperHDR: failed to submit request", ctx);
    }
}

typedef void (*LedsCb)(int running, int on, void *ctx);

typedef struct {
    LedsCb cb;
    void *ctx;
} LedsJob;

static void on_serverinfo_done(const cJSON *json, const char *err, void *ctx)
{
    LedsJob *j = ctx;
    if (err || !json) {
        j->cb(0, 0, j->ctx);
        free(j);
        return;
    }
    const cJSON *info = cJSON_GetObjectItemCaseSensitive(json, "info");
    const cJSON *comps = info ? cJSON_GetObjectItemCaseSensitive(info, "components") : NULL;
    int on = 0;
    if (cJSON_IsArray(comps)) {
        const cJSON *c = NULL;
        cJSON_ArrayForEach(c, comps) {
            const char *name = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(c, "name"));
            if (name && strcmp(name, "LEDDEVICE") == 0) {
                on = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(c, "enabled")) ? 1 : 0;
                break;
            }
        }
    }
    j->cb(1, on, j->ctx);
    free(j);
}

static void read_leds(Ambient *a, LedsCb cb, void *ctx)
{
    LedsJob *j = calloc(1, sizeof *j);
    if (!j) { cb(0, 0, ctx); return; }
    j->cb = cb;
    j->ctx = ctx;
    cJSON *cmd = cJSON_CreateObject();
    cJSON_AddStringToObject(cmd, "command", "serverinfo");
    hyperhdr_rpc(a, cmd, on_serverinfo_done, j);
    cJSON_Delete(cmd);
}

/* ------------------------------------------------------------------ ambientLight control */

static void lights_avail(void *ctx, ControlBoolCb cb, void *cb_ctx)
{
    Ambient *a = ctx;
    cb(access(a->hyperhdr_dir, F_OK) == 0 ? 1 : 0, cb_ctx);
}

typedef struct {
    ControlReadCb cb;
    void *ctx;
} LightsReadCtx;

static void on_lights_read(int running, int on, void *ctx)
{
    (void)running;
    LightsReadCtx *c = ctx;
    c->cb(1, on ? 1 : 0, on ? tr("On") : tr("Off"), NULL, NULL, c->ctx);
    free(c);
}

static void lights_read(void *ctx, ControlReadCb cb, void *cb_ctx)
{
    Ambient *a = ctx;
    LightsReadCtx *c = calloc(1, sizeof *c);
    if (!c) { cb(0, -1, NULL, NULL, "out of memory", cb_ctx); return; }
    c->cb = cb;
    c->ctx = cb_ctx;
    read_leds(a, on_lights_read, c);
}

typedef struct {
    Ambient *amb;
    ControlDoneCb cb;
    void *ctx;
    int was_on;
} LightsRunCtx;

static void on_loader_start(const cJSON *r, void *ctx)
{
    LightsRunCtx *c = ctx;
    if (!luna_reply_ok(r)) {
        char err[256];
        snprintf(err, sizeof err, "HyperHDR didn't start: %s", luna_err(r, "no answer"));
        c->cb(err, c->ctx);
    } else {
        log_msg("ambient: HyperHDR started");
        c->cb(NULL, c->ctx);
    }
    amb_unref(c->amb);
    free(c);
}

static void on_componentstate_done(const cJSON *json, const char *err, void *ctx)
{
    (void)json;
    LightsRunCtx *c = ctx;
    if (err) {
        c->cb(err, c->ctx);
    } else {
        log_msg("ambient: LEDs %s", c->was_on ? "off" : "on");
        c->cb(NULL, c->ctx);
    }
    amb_unref(c->amb);
    free(c);
}

static void on_lights_run_leds(int running, int on, void *ctx)
{
    LightsRunCtx *c = ctx;
    if (!c->amb->alive) {
        c->cb("ambient closed", c->ctx);
        amb_unref(c->amb);
        free(c);
        return;
    }
    if (!running) {
        call_luna_empty(LUNA_LOADER "/start", on_loader_start, c);
        return;
    }
    c->was_on = on;
    cJSON *cmd = cJSON_CreateObject();
    cJSON_AddStringToObject(cmd, "command", "componentstate");
    cJSON *cs = cJSON_CreateObject();
    cJSON_AddStringToObject(cs, "component", "LEDDEVICE");
    cJSON_AddBoolToObject(cs, "state", !on);
    cJSON_AddItemToObject(cmd, "componentstate", cs);
    hyperhdr_rpc(c->amb, cmd, on_componentstate_done, c);
    cJSON_Delete(cmd);
}

static void lights_run(void *ctx, ControlDoneCb cb, void *cb_ctx)
{
    Ambient *a = ctx;
    LightsRunCtx *c = calloc(1, sizeof *c);
    if (!c) { cb("out of memory", cb_ctx); return; }
    amb_ref(a);
    c->amb = a;
    c->cb = cb;
    c->ctx = cb_ctx;
    read_leds(a, on_lights_run_leds, c);
}

/* ------------------------------------------------------------------ PicCap helpers & recovery */

typedef struct {
    Ambient *amb;
    int is_retry;
} StartPicCapCtx;

static void start_piccap(Ambient *a, int is_retry);

static void on_start_retry_timer(Loop *loop, void *ctx)
{
    (void)loop;
    Ambient *a = ctx;
    a->retry_timer = 0;
    if (!a->alive) return;
    start_piccap(a, 1);
}

static void on_start_piccap_reply(const cJSON *r, void *ctx)
{
    StartPicCapCtx *sc = ctx;
    Ambient *a = sc->amb;
    int is_retry = sc->is_retry;
    free(sc);

    if (luna_reply_ok(r)) {
        log_msg("ambient: capture started again");
    } else {
        log_msg("ambient: capture didn't start again: %s", luna_err(r, "no answer"));
        if (!is_retry && a->alive) {
            loop_timer_cancel(a->loop, a->retry_timer);
            a->retry_timer = loop_timer_add(a->loop, RETRY_START_MS, 0, on_start_retry_timer, a);
        }
    }
    amb_unref(a);
}

static void start_piccap(Ambient *a, int is_retry)
{
    StartPicCapCtx *sc = calloc(1, sizeof *sc);
    if (!sc) return;
    amb_ref(a);
    sc->amb = a;
    sc->is_retry = is_retry;
    call_luna_empty(LUNA_PICCAP "/start", on_start_piccap_reply, sc);
}

static void on_startup_recover(Loop *loop, void *ctx)
{
    (void)loop;
    Ambient *a = ctx;
    a->recover_timer = 0;
    if (!a->alive) return;
    start_piccap(a, 0);
}

static void on_again_timer(Loop *loop, void *ctx)
{
    (void)loop;
    Ambient *a = ctx;
    a->again_timer = 0;
    if (!a->alive || !a->paused) return;
    set_paused(a, 0);
    start_piccap(a, 0);
}

/* ------------------------------------------------------------------ screenCapture control */

static void capture_avail(void *ctx, ControlBoolCb cb, void *cb_ctx)
{
    Ambient *a = ctx;
    cb(access(a->piccap_dir, F_OK) == 0 ? 1 : 0, cb_ctx);
}

typedef struct {
    Ambient *amb;
    ControlReadCb cb;
    void *ctx;
} CapReadCtx;

static void on_cap_read_reply(const cJSON *r, void *ctx)
{
    CapReadCtx *c = ctx;
    if (!luna_reply_ok(r)) {
        char err[256];
        snprintf(err, sizeof err, "PicCap: %s", luna_err(r, "it didn't answer"));
        c->cb(0, -1, NULL, NULL, err, c->ctx);
    } else {
        int on = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(r, "isRunning")) ? 1 : 0;
        c->cb(1, on, on ? tr("On") : tr("Off"), NULL, NULL, c->ctx);
    }
    amb_unref(c->amb);
    free(c);
}

static void capture_read(void *ctx, ControlReadCb cb, void *cb_ctx)
{
    Ambient *a = ctx;
    if (a->paused) {
        cb(1, 1, tr("On"), NULL, NULL, cb_ctx);
        return;
    }
    CapReadCtx *c = calloc(1, sizeof *c);
    if (!c) { cb(0, -1, NULL, NULL, "out of memory", cb_ctx); return; }
    amb_ref(a);
    c->amb = a;
    c->cb = cb;
    c->ctx = cb_ctx;
    call_luna_empty(LUNA_PICCAP "/status", on_cap_read_reply, c);
}

typedef struct {
    Ambient *amb;
    ControlDoneCb cb;
    void *ctx;
    int was_on;
} CapRunCtx;

static void on_cap_toggle_reply(const cJSON *r, void *ctx)
{
    CapRunCtx *c = ctx;
    if (!luna_reply_ok(r)) {
        char err[256];
        snprintf(err, sizeof err, "PicCap: %s", luna_err(r, "it didn't answer"));
        c->cb(err, c->ctx);
    } else {
        log_msg("ambient: capture %s", c->was_on ? "stopped" : "started");
        c->cb(NULL, c->ctx);
    }
    amb_unref(c->amb);
    free(c);
}

static void on_cap_run_status(const cJSON *r, void *ctx)
{
    CapRunCtx *c = ctx;
    if (!c->amb->alive) {
        c->cb("ambient closed", c->ctx);
        amb_unref(c->amb);
        free(c);
        return;
    }
    if (!luna_reply_ok(r)) {
        char err[256];
        snprintf(err, sizeof err, "PicCap: %s", luna_err(r, "it didn't answer"));
        c->cb(err, c->ctx);
        amb_unref(c->amb);
        free(c);
        return;
    }
    int on = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(r, "isRunning")) ? 1 : 0;
    c->was_on = on;
    call_luna_empty(on ? (LUNA_PICCAP "/stop") : (LUNA_PICCAP "/start"), on_cap_toggle_reply, c);
}

static void capture_run(void *ctx, ControlDoneCb cb, void *cb_ctx)
{
    Ambient *a = ctx;
    if (a->paused) {
        set_paused(a, 0);
        log_msg("ambient: capture stays stopped");
        cb(NULL, cb_ctx);
        return;
    }
    CapRunCtx *c = calloc(1, sizeof *c);
    if (!c) { cb("out of memory", cb_ctx); return; }
    amb_ref(a);
    c->amb = a;
    c->cb = cb;
    c->ctx = cb_ctx;
    call_luna_empty(LUNA_PICCAP "/status", on_cap_run_status, c);
}

/* ------------------------------------------------------------------ pause / resume */

typedef struct {
    Ambient *amb;
    ControlBoolCb cb;
    void *ctx;
} PauseCtx;

static void on_pause_stop_reply(const cJSON *r, void *ctx)
{
    PauseCtx *p = ctx;
    if (!p->amb->alive || !luna_reply_ok(r)) {
        p->cb(0, p->ctx);
    } else {
        set_paused(p->amb, 1);
        log_msg("ambient: capture paused, for the Control Center's glass");
        p->cb(1, p->ctx);
    }
    amb_unref(p->amb);
    free(p);
}

static void on_pause_status_reply(const cJSON *r, void *ctx)
{
    PauseCtx *p = ctx;
    if (!p->amb->alive || !luna_reply_ok(r) ||
        !cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(r, "isRunning"))) {
        p->cb(0, p->ctx);
        amb_unref(p->amb);
        free(p);
        return;
    }
    call_luna_empty(LUNA_PICCAP "/stop", on_pause_stop_reply, p);
}

void ambient_pause_capture(Ambient *amb, ControlBoolCb cb, void *ctx)
{
    if (!amb || !amb->alive) { if (cb) cb(0, ctx); return; }
    if (amb->again_timer != 0) {
        loop_timer_cancel(amb->loop, amb->again_timer);
        amb->again_timer = 0;
        if (cb) cb(1, ctx);
        return;
    }
    if (amb->paused || access(amb->piccap_dir, F_OK) != 0) {
        if (cb) cb(0, ctx);
        return;
    }
    PauseCtx *p = calloc(1, sizeof *p);
    if (!p) { if (cb) cb(0, ctx); return; }
    amb_ref(amb);
    p->amb = amb;
    p->cb = cb;
    p->ctx = ctx;
    call_luna_empty(LUNA_PICCAP "/status", on_pause_status_reply, p);
}

void ambient_resume_capture(Ambient *amb)
{
    if (!amb || !amb->alive) return;
    if (!amb->paused || amb->again_timer != 0) return;
    amb->again_timer = loop_timer_add(amb->loop, amb->again_ms, 0, on_again_timer, amb);
}

/* ------------------------------------------------------------------ lifecycle */

Ambient *ambient_new(Loop *loop, WorkPool *work)
{
    Ambient *a = calloc(1, sizeof *a);
    if (!a) return NULL;
    a->refcount = 1;
    a->alive = 1;
    a->loop = loop;
    a->work = work;

    snprintf(a->hyperhdr_url, sizeof a->hyperhdr_url, "%s",
             env_str("HOMEPLUS_HYPERHDR", "http://127.0.0.1:8090/json-rpc"));
    snprintf(a->hyperhdr_dir, sizeof a->hyperhdr_dir, "%s",
             env_str("HOMEPLUS_HYPERHDR_DIR", SERVICES_DIR "/org.webosbrew.hyperhdr.loader.service"));
    snprintf(a->piccap_dir, sizeof a->piccap_dir, "%s",
             env_str("HOMEPLUS_PICCAP_DIR", SERVICES_DIR "/org.webosbrew.piccap.service"));
    snprintf(a->paused_path, sizeof a->paused_path, "%s",
             env_str("HOMEPLUS_PICCAP_PAUSED", "/tmp/homeplus-piccap-paused"));
    int again = env_int("HOMEPLUS_PICCAP_AGAIN_MS", 2000);
    a->again_ms = again > 0 ? again : 2000;

    a->controls[0] = (ControlExtra){
        .id = "ambientLight",
        .title = tn("Ambient Light"),
        .short_title = tn("Ambient"),
        .kind = "switch",
        .icon = "ambient",
        .group = tn("Ambient Light"),
        .sizes = { "wide", "small", NULL },
        .pinned = 0,
        .ctx = a,
        .available = lights_avail,
        .read = lights_read,
        .run = lights_run
    };
    a->controls[1] = (ControlExtra){
        .id = "screenCapture",
        .title = tn("Screen Capture"),
        .short_title = tn("Capture"),
        .kind = "switch",
        .icon = "capture",
        .group = tn("Ambient Light"),
        .sizes = { "wide", "small", NULL },
        .pinned = 0,
        .ctx = a,
        .available = capture_avail,
        .read = capture_read,
        .run = capture_run
    };

    /* Paused by a previous service instance that stopped before resuming: recover on next tick. */
    if (tmp_has(a->paused_path)) {
        set_paused(a, 0);
        if (a->loop) {
            a->recover_timer = loop_timer_add(a->loop, 0, 0, on_startup_recover, a);
        } else {
            start_piccap(a, 0);
        }
    }

    return a;
}

void ambient_free(Ambient *amb)
{
    if (!amb) return;
    amb->alive = 0;
    if (amb->loop) {
        if (amb->again_timer) { loop_timer_cancel(amb->loop, amb->again_timer); amb->again_timer = 0; }
        if (amb->retry_timer) { loop_timer_cancel(amb->loop, amb->retry_timer); amb->retry_timer = 0; }
        if (amb->recover_timer) { loop_timer_cancel(amb->loop, amb->recover_timer); amb->recover_timer = 0; }
    }
    amb_unref(amb);
}

const ControlExtra *ambient_controls(const Ambient *amb, int *out_count)
{
    if (!amb) {
        if (out_count) *out_count = 0;
        return NULL;
    }
    if (out_count) *out_count = 2;
    return amb->controls;
}

int ambient_piccap_installed(const Ambient *amb)
{
    if (!amb) return 0;
    return access(amb->piccap_dir, F_OK) == 0 ? 1 : 0;
}

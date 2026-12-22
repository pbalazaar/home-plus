/* The TV's luna bus: libluna-service2, with GLib's loop on a thread of its own. What it hears is handed to the
 * service's loop (loop_post), what the service asks is handed to it (g_main_context_invoke). See luna_bus.h.
 * It reads answers as Node's luna library did (nodejs-module-webos-service), which the rest was written against. */
#define _GNU_SOURCE /* RTLD_DEFAULT */
#include "luna_bus.h"
#include "callers.h"
#include "crash.h"
#include "util.h"

#include <dlfcn.h>
#include <glib.h>
#include <luna-service2/lunaservice.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define DEFAULT_SVC_NAME "com.github.pbalazaar.homeplus.service"

struct LunaReq {
    LSMessage *lsmsg;
    char *sender;
    char *method;
};

typedef struct {
    char *name;
    int trusted_only;
    LunaMethodCb cb;
    void *ctx;
} RegMethod;

typedef struct PendingCall {
    uint64_t id;
    LSMessageToken ls_token;
    char *uri;
    LunaCallCb cb;
    void *ctx;
    LoopTimerId timer;
    struct PendingCall *next;
} PendingCall;

typedef struct ActiveSub {
    uint64_t id;
    LSMessageToken ls_token;
    LunaSubMsgCb on_msg;
    LunaSubCancelCb on_cancel;
    void *ctx;
    struct ActiveSub *next;
} ActiveSub;

static struct {
    Loop *loop;
    char service_id[128];

    LSHandle *sh[2]; /* one, or the old private and public buses' (register_handles) */
    int nsh;
    LSHandle *out;   /* the one calls go out on */
    GMainContext *gctx;
    GMainLoop *gloop;
    pthread_t gthread;
    int started;

    RegMethod *methods;
    size_t nmethods, methods_cap;
    LSMethod *ls_methods;

    PendingCall *calls;
    ActiveSub *subs;
    uint64_t next_id;
} B;

int luna_default_timeout_ms(void)
{
    int ms = env_int("HOMEPLUS_LUNA_TIMEOUT_MS", 15000);
    return ms > 0 ? ms : 15000;
}

void luna_set_test_hooks(const LunaTestHooks *hooks)
{
    (void)hooks;
}

static PendingCall *pop_call(uint64_t id)
{
    PendingCall **pp = &B.calls;
    while (*pp) {
        if ((*pp)->id == id) {
            PendingCall *c = *pp;
            *pp = c->next;
            c->next = NULL;
            return c;
        }
        pp = &(*pp)->next;
    }
    return NULL;
}

static PendingCall *find_call(uint64_t id)
{
    for (PendingCall *c = B.calls; c; c = c->next) {
        if (c->id == id) return c;
    }
    return NULL;
}

static ActiveSub *find_sub(uint64_t id)
{
    for (ActiveSub *s = B.subs; s; s = s->next) {
        if (s->id == id) return s;
    }
    return NULL;
}

static ActiveSub *pop_sub(uint64_t id)
{
    ActiveSub **pp = &B.subs;
    while (*pp) {
        if ((*pp)->id == id) {
            ActiveSub *s = *pp;
            *pp = s->next;
            s->next = NULL;
            return s;
        }
        pp = &(*pp)->next;
    }
    return NULL;
}

/* ------------------------------------------------------------------ GLib -> Loop deliveries */

typedef struct {
    uint64_t id;
    int is_sub;
    int is_cancel;
    char *payload;
} BusDelivery;

/* An answer that isn't JSON is a failure whose words are the answer */
static cJSON *answer_json(const char *raw)
{
    cJSON *json = cJSON_Parse(raw ? raw : "{}");
    if (json) return json;
    json = cJSON_CreateObject();
    cJSON_AddFalseToObject(json, "subscribed");
    cJSON_AddFalseToObject(json, "returnValue");
    cJSON_AddStringToObject(json, "errorText", raw);
    cJSON_AddStringToObject(json, "badPayload", raw);
    return json;
}

static void cancel_token(LSMessageToken token);

static void deliver_on_loop(Loop *loop, void *arg)
{
    (void)loop;
    BusDelivery *d = arg;
    cJSON *json = answer_json(d->payload);

    if (!d->is_sub) {
        PendingCall *c = pop_call(d->id);
        if (c) {
            loop_timer_cancel(B.loop, c->timer);
            LunaCallCb cb = c->cb;
            void *ctx = c->ctx;
            free(c->uri);
            free(c);
            if (cb) cb(json, ctx);
        }
    } else if (d->is_cancel || cJSON_IsFalse(cJSON_GetObjectItemCaseSensitive(json, "subscribed"))) {
        /* (the other service has ended it, or never took it up) */
        ActiveSub *s = pop_sub(d->id);
        if (s) {
            LunaSubCancelCb on_cancel = s->on_cancel;
            void *ctx = s->ctx;
            cancel_token(s->ls_token);
            free(s);
            if (on_cancel) on_cancel(ctx);
        }
    } else {
        ActiveSub *s = find_sub(d->id);
        if (s && s->on_msg) s->on_msg(json, s->ctx);
    }

    cJSON_Delete(json);
    free(d->payload);
    free(d);
}

static bool ls_call_cb(LSHandle *sh, LSMessage *reply, void *ctx)
{
    (void)sh;
    uint64_t id = (uint64_t)(uintptr_t)ctx;
    const char *raw = LSMessageGetPayload(reply);
    BusDelivery *d = calloc(1, sizeof *d);
    if (!d) return true;
    d->id = id;
    d->is_sub = 0;
    d->payload = strdup(raw ? raw : "{}");
    if (loop_post(B.loop, deliver_on_loop, d) < 0) {
        free(d->payload);
        free(d);
    }
    return true;
}

static bool ls_sub_cb(LSHandle *sh, LSMessage *reply, void *ctx)
{
    (void)sh;
    uint64_t id = (uint64_t)(uintptr_t)ctx;
    const char *raw = LSMessageGetPayload(reply);
    BusDelivery *d = calloc(1, sizeof *d);
    if (!d) return true;
    d->id = id;
    d->is_sub = 1;
    d->payload = strdup(raw ? raw : "{}");
    if (loop_post(B.loop, deliver_on_loop, d) < 0) {
        free(d->payload);
        free(d);
    }
    return true;
}

/* ------------------------------------------------------------------ Inbound LS2 methods */

typedef struct {
    LunaReq *req;
    char *payload;
} MethodDelivery;

static void deliver_method_on_loop(Loop *loop, void *arg)
{
    (void)loop;
    MethodDelivery *d = arg;
    LunaReq *req = d->req;
    cJSON *json = d->payload ? cJSON_Parse(d->payload) : NULL;
    if (!json) json = cJSON_CreateObject(); /* (a caller's payload that isn't JSON is none) */
    free(d->payload);
    free(d);

    RegMethod *found = NULL;
    for (size_t i = 0; i < B.nmethods; i++) {
        if (!strcmp(B.methods[i].name, req->method)) { found = &B.methods[i]; break; }
    }
    if (!found) {
        luna_reply_fail(req, "Unknown method");
    } else if (found->trusted_only && !callers_trusted(req->sender)) {
        log_msg("luna: refused %s from %.80s", req->method, req->sender[0] ? req->sender : "?");
        luna_reply_fail(req, "not permitted: Home+ answers only luna-send and Home+");
    } else {
        found->cb(req, json, found->ctx);
    }
    cJSON_Delete(json);
}

static bool ls_method_trampoline(LSHandle *sh, LSMessage *msg, void *ctx)
{
    (void)sh;
    (void)ctx;
    const char *method = LSMessageGetMethod(msg);
    /* An app is "<id> <pid>", a service its name on the bus, and one without either (the launcher's handle) "" */
    const char *app = LSMessageGetApplicationID(msg);
    const char *service = LSMessageGetSenderServiceName(msg);
    const char *raw = LSMessageGetPayload(msg);

    LunaReq *req = calloc(1, sizeof *req);
    MethodDelivery *d = calloc(1, sizeof *d);
    if (!req || !d) {
        free(req);
        free(d);
        return false;
    }
    LSMessageRef(msg);
    req->lsmsg = msg;
    req->sender = app && *app ? strndup(app, strcspn(app, " ")) : strdup(service ? service : "");
    req->method = strdup(method ? method : "");
    d->req = req;
    d->payload = strdup(raw ? raw : "{}");
    if (loop_post(B.loop, deliver_method_on_loop, d) < 0) {
        LSMessageUnref(msg);
        free(req->sender);
        free(req->method);
        free(req);
        free(d->payload);
        free(d);
        return false;
    }
    return true;
}

/* ------------------------------------------------------------------ Loop -> GLib commands */

typedef struct {
    uint64_t id;
    int is_sub;
    char *uri;
    char *params;
} CallCmd;

typedef struct {
    uint64_t id;
    int is_sub;
    LSMessageToken token;
} TokenAck;

static void record_token_on_loop(Loop *loop, void *arg)
{
    (void)loop;
    TokenAck *a = arg;
    PendingCall *c = a->is_sub ? NULL : find_call(a->id);
    ActiveSub *s = a->is_sub ? find_sub(a->id) : NULL;
    if (c) c->ls_token = a->token;
    else if (s) s->ls_token = a->token;
    else cancel_token(a->token); /* given up (luna_cancel, or no answer in time) before it had gone out */
    free(a);
}

static gboolean g_do_call(gpointer data)
{
    CallCmd *cmd = data;
    LSError err;
    LSErrorInit(&err);
    LSMessageToken tok = LSMESSAGE_TOKEN_INVALID;
    bool ok = cmd->is_sub
        ? LSCall(B.out, cmd->uri, cmd->params, ls_sub_cb, (void *)(uintptr_t)cmd->id, &tok, &err)
        : LSCallOneReply(B.out, cmd->uri, cmd->params, ls_call_cb, (void *)(uintptr_t)cmd->id, &tok, &err);
    if (!ok) {
        BusDelivery *d = calloc(1, sizeof *d);
        if (d) {
            d->id = cmd->id;
            d->is_sub = cmd->is_sub;
            d->is_cancel = cmd->is_sub ? 1 : 0;
            cJSON *e = cJSON_CreateObject();
            cJSON_AddFalseToObject(e, "returnValue");
            cJSON_AddStringToObject(e, "errorText", err.message ? err.message : "LSCall failed");
            d->payload = cJSON_PrintUnformatted(e);
            cJSON_Delete(e);
            if (loop_post(B.loop, deliver_on_loop, d) < 0) {
                free(d->payload);
                free(d);
            }
        }
        LSErrorFree(&err);
    } else if (tok != LSMESSAGE_TOKEN_INVALID) {
        TokenAck *a = malloc(sizeof *a);
        if (a) {
            a->id = cmd->id;
            a->is_sub = cmd->is_sub;
            a->token = tok;
            if (loop_post(B.loop, record_token_on_loop, a) < 0) free(a);
        }
    }
    free(cmd->uri);
    free(cmd->params);
    free(cmd);
    return G_SOURCE_REMOVE;
}

typedef struct {
    LSMessageToken token;
} CancelCmd;

static gboolean g_do_cancel(gpointer data)
{
    CancelCmd *cmd = data;
    LSError err;
    LSErrorInit(&err);
    if (B.out && !LSCallCancel(B.out, cmd->token, &err)) LSErrorFree(&err);
    free(cmd);
    return G_SOURCE_REMOVE;
}

static void cancel_token(LSMessageToken token)
{
    if (!B.started || token == LSMESSAGE_TOKEN_INVALID) return;
    CancelCmd *cmd = malloc(sizeof *cmd);
    if (!cmd) return;
    cmd->token = token;
    g_main_context_invoke(B.gctx, g_do_cancel, cmd);
}

typedef struct {
    LSMessage *lsmsg;
    char *payload;
} ReplyCmd;

static gboolean g_do_reply(gpointer data)
{
    ReplyCmd *cmd = data;
    if (B.out && cmd->lsmsg) {
        LSError err;
        LSErrorInit(&err);
        if (!LSMessageReply(LSMessageGetConnection(cmd->lsmsg), cmd->lsmsg, cmd->payload, &err)) {
            log_msg("luna: LSMessageReply failed: %s", err.message ? err.message : "?");
            LSErrorFree(&err);
        }
        LSMessageUnref(cmd->lsmsg);
    }
    free(cmd->payload);
    free(cmd);
    return G_SOURCE_REMOVE;
}

static void unregister_handles(void)
{
    while (B.nsh > 0) {
        LSError err;
        LSErrorInit(&err);
        if (!LSUnregister(B.sh[--B.nsh], &err)) LSErrorFree(&err);
    }
    B.out = NULL;
}

static gboolean g_do_quit(gpointer data)
{
    (void)data;
    unregister_handles();
    if (B.gloop) g_main_loop_quit(B.gloop);
    return G_SOURCE_REMOVE;
}

static void *glib_thread_main(void *arg)
{
    (void)arg;
    crash_thread();
    g_main_context_push_thread_default(B.gctx);
    g_main_loop_run(B.gloop);
    g_main_context_pop_thread_default(B.gctx);
    return NULL;
}

/* ------------------------------------------------------------------ Public API */

int luna_init(Loop *loop, const char *service_id)
{
    memset(&B, 0, sizeof B);
    B.loop = loop;
    B.next_id = 1;
    const char *sid = (service_id && *service_id)
        ? service_id
        : env_str("HOMEPLUS_SERVICE_ID", DEFAULT_SVC_NAME);
    snprintf(B.service_id, sizeof B.service_id, "%s", sid);
    return 0;
}

int luna_register(const char *method, int trusted_only, LunaMethodCb cb, void *ctx)
{
    if (!method || !*method || !cb) return -1;
    if (B.nmethods == B.methods_cap) {
        size_t cap = B.methods_cap ? B.methods_cap * 2 : 16;
        RegMethod *p = realloc(B.methods, cap * sizeof *p);
        if (!p) return -1;
        B.methods = p;
        B.methods_cap = cap;
    }
    char *copy = strdup(method);
    if (!copy) return -1;
    B.methods[B.nmethods++] = (RegMethod){
        .name = copy, .trusted_only = trusted_only, .cb = cb, .ctx = ctx
    };
    return 0;
}

/* webOS 10 and older can also register on the public and the private bus there were before access groups. Node's
 * library did where the bus refused the plain name, and sent an app's service's calls over the public one. Asked for
 * by name: webOS 11's library, and the toolchain's, haven't got it. */
typedef bool (*RegisterPubPriv)(const char *name, LSHandle **sh, bool public_bus, LSError *err);

static int register_handles(void)
{
    LSError err;
    LSErrorInit(&err);
    if (LSRegister(B.service_id, &B.sh[0], &err)) {
        B.nsh = 1;
        B.out = B.sh[0];
        return 0;
    }
    log_msg("luna: LSRegister(%s) failed: %s", B.service_id, err.message ? err.message : "?");
    LSErrorFree(&err);
    RegisterPubPriv register_old = (RegisterPubPriv)dlsym(RTLD_DEFAULT, "LSRegisterPubPriv");
    for (int public_bus = 0; register_old && public_bus < 2; public_bus++) {
        LSErrorInit(&err);
        if (!register_old(B.service_id, &B.sh[B.nsh], public_bus, &err)) {
            log_msg("luna: LSRegisterPubPriv(%s, %d) failed: %s", B.service_id, public_bus,
                    err.message ? err.message : "?");
            LSErrorFree(&err);
            break;
        }
        B.out = B.sh[B.nsh++];
    }
    if (B.nsh == 2) return 0;
    unregister_handles();
    return -1;
}

int luna_start(void)
{
    if (register_handles() < 0) return -1;

    B.ls_methods = calloc(B.nmethods + 1, sizeof *B.ls_methods);
    B.gctx = g_main_context_new();
    B.gloop = g_main_loop_new(B.gctx, FALSE);
    int ok = B.ls_methods != NULL;
    for (size_t i = 0; ok && i < B.nmethods; i++) {
        B.ls_methods[i].name = B.methods[i].name;
        B.ls_methods[i].function = ls_method_trampoline;
        B.ls_methods[i].flags = LUNA_METHOD_FLAGS_NONE;
    }
    for (int i = 0; ok && i < B.nsh; i++) {
        LSError err;
        LSErrorInit(&err);
        ok = LSRegisterCategory(B.sh[i], "/", B.ls_methods, NULL, NULL, &err) &&
             LSGmainContextAttach(B.sh[i], B.gctx, &err);
        if (!ok) {
            log_msg("luna: couldn't take calls: %s", err.message ? err.message : "?");
            LSErrorFree(&err);
        }
    }
    if (ok && pthread_create(&B.gthread, NULL, glib_thread_main, NULL) == 0) {
        B.started = 1;
        return 0;
    }
    unregister_handles();
    return -1; /* (what's left is luna_shutdown's) */
}

void luna_ready(void)
{
    /* No-op on real LS2; subscriptions are active as soon as sent. */
}

void luna_shutdown(void)
{
    if (B.started) {
        g_main_context_invoke(B.gctx, g_do_quit, NULL);
        pthread_join(B.gthread, NULL);
        B.started = 0;
    }
    if (B.gloop) { g_main_loop_unref(B.gloop); B.gloop = NULL; }
    if (B.gctx) { g_main_context_unref(B.gctx); B.gctx = NULL; }
    while (B.calls) {
        PendingCall *c = B.calls;
        B.calls = c->next;
        if (B.loop) loop_timer_cancel(B.loop, c->timer);
        free(c->uri);
        free(c);
    }
    while (B.subs) {
        ActiveSub *s = B.subs;
        B.subs = s->next;
        free(s);
    }
    for (size_t i = 0; i < B.nmethods; i++) free(B.methods[i].name);
    free(B.methods);
    free(B.ls_methods);
    B.methods = NULL;
    B.ls_methods = NULL;
    B.nmethods = B.methods_cap = 0;
    B.loop = NULL;
}

static void on_call_timeout(Loop *loop, void *ctx)
{
    (void)loop;
    uint64_t id = (uint64_t)(uintptr_t)ctx;
    PendingCall *c = pop_call(id);
    if (!c) return;
    log_msg("luna: no answer from %s", c->uri);

    cancel_token(c->ls_token);

    cJSON *err = cJSON_CreateObject();
    cJSON_AddFalseToObject(err, "returnValue");
    char msg[512];
    snprintf(msg, sizeof msg, "no answer from %s", c->uri);
    cJSON_AddStringToObject(err, "errorText", msg);

    LunaCallCb cb = c->cb;
    void *cctx = c->ctx;
    free(c->uri);
    free(c);
    if (cb) cb(err, cctx);
    cJSON_Delete(err);
}

LunaCallId luna_call(const char *uri, const char *params_json, int timeout_ms,
                     LunaCallCb cb, void *ctx)
{
    if (!uri || !B.started) return 0;
    PendingCall *c = calloc(1, sizeof *c);
    CallCmd *cmd = calloc(1, sizeof *cmd);
    if (!c || !cmd) { free(c); free(cmd); return 0; }

    uint64_t id = B.next_id++;
    if (id == 0) id = B.next_id++;
    c->id = id;
    c->ls_token = LSMESSAGE_TOKEN_INVALID;
    c->uri = strdup(uri);
    c->cb = cb;
    c->ctx = ctx;

    cmd->id = id;
    cmd->is_sub = 0;
    cmd->uri = strdup(uri);
    cmd->params = strdup((params_json && *params_json) ? params_json : "{}");
    if (!c->uri || !cmd->uri || !cmd->params) {
        free(c->uri); free(c);
        free(cmd->uri); free(cmd->params); free(cmd);
        return 0;
    }

    int tms = timeout_ms > 0 ? timeout_ms : luna_default_timeout_ms();
    c->timer = loop_timer_add(B.loop, tms, 0, on_call_timeout, (void *)(uintptr_t)id);
    c->next = B.calls;
    B.calls = c;

    g_main_context_invoke(B.gctx, g_do_call, cmd);
    return id;
}

LunaCallId luna_call_obj(const char *uri, const cJSON *params, int timeout_ms,
                         LunaCallCb cb, void *ctx)
{
    char *s = params ? cJSON_PrintUnformatted(params) : NULL;
    LunaCallId id = luna_call(uri, s, timeout_ms, cb, ctx);
    free(s);
    return id;
}

LunaSubId luna_subscribe(const char *uri, const char *params_json,
                         LunaSubMsgCb on_msg, LunaSubCancelCb on_cancel, void *ctx)
{
    if (!uri || !B.started) return 0;
    ActiveSub *s = calloc(1, sizeof *s);
    CallCmd *cmd = calloc(1, sizeof *cmd);
    if (!s || !cmd) { free(s); free(cmd); return 0; }

    uint64_t id = B.next_id++;
    if (id == 0) id = B.next_id++;
    s->id = id;
    s->ls_token = LSMESSAGE_TOKEN_INVALID;
    s->on_msg = on_msg;
    s->on_cancel = on_cancel;
    s->ctx = ctx;

    cmd->id = id;
    cmd->is_sub = 1;
    cmd->uri = strdup(uri);
    cmd->params = strdup((params_json && *params_json) ? params_json : "{}");
    if (!cmd->uri || !cmd->params) {
        free(s); free(cmd->uri); free(cmd->params); free(cmd);
        return 0;
    }

    s->next = B.subs;
    B.subs = s;
    g_main_context_invoke(B.gctx, g_do_call, cmd);
    return id;
}

LunaSubId luna_subscribe_obj(const char *uri, const cJSON *params,
                             LunaSubMsgCb on_msg, LunaSubCancelCb on_cancel, void *ctx)
{
    char *s = params ? cJSON_PrintUnformatted(params) : NULL;
    LunaSubId id = luna_subscribe(uri, s, on_msg, on_cancel, ctx);
    free(s);
    return id;
}

void luna_cancel(uint64_t handle)
{
    if (handle == 0) return;
    LSMessageToken tok = LSMESSAGE_TOKEN_INVALID;
    PendingCall *c = pop_call(handle);
    if (c) {
        loop_timer_cancel(B.loop, c->timer);
        tok = c->ls_token;
        free(c->uri);
        free(c);
    }
    ActiveSub *s = pop_sub(handle);
    if (s) {
        tok = s->ls_token;
        free(s);
    }
    cancel_token(tok);
}

void luna_reply(LunaReq *req, const char *payload_json)
{
    if (!req) return;
    if (B.started && req->lsmsg) {
        ReplyCmd *cmd = malloc(sizeof *cmd);
        if (cmd) {
            cmd->lsmsg = req->lsmsg;
            cmd->payload = strdup((payload_json && *payload_json) ? payload_json : "{}");
            g_main_context_invoke(B.gctx, g_do_reply, cmd);
        } else {
            LSMessageUnref(req->lsmsg);
        }
    } else if (req->lsmsg) {
        LSMessageUnref(req->lsmsg);
    }
    free(req->sender);
    free(req->method);
    free(req);
}

void luna_reply_obj(LunaReq *req, const cJSON *payload)
{
    char *s = payload ? cJSON_PrintUnformatted(payload) : NULL;
    luna_reply(req, s ? s : "{}");
    free(s);
}

void luna_reply_fail(LunaReq *req, const char *error_text)
{
    cJSON *obj = cJSON_CreateObject();
    cJSON_AddFalseToObject(obj, "returnValue");
    cJSON_AddStringToObject(obj, "errorText", error_text ? error_text : "error");
    luna_reply_obj(req, obj);
    cJSON_Delete(obj);
}

const char *luna_req_sender(const LunaReq *req)
{
    return req && req->sender ? req->sender : "";
}

const char *luna_req_method(const LunaReq *req)
{
    return req && req->method ? req->method : "";
}

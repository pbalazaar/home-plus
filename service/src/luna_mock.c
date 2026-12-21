/* Home+ native service: NDJSON loopback TCP mock-Luna transport (host builds & tests).
 * Protocol (HOMEPLUS_LUNA_MOCK=127.0.0.1:<port>):
 *   Service -> Harness: register, ready, call, subscribe, cancel, reply
 *   Harness -> Service: response, cancel, invoke
 * See luna_bus.h. */
#include "luna_bus.h"
#include "callers.h"
#include "util.h"

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#define DEFAULT_SVC_NAME "com.github.pbalazaar.homeplus.service"

struct LunaReq {
    uint64_t req_id;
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
    char *uri;
    LunaCallCb cb;
    void *ctx;
    LoopTimerId timer;
    struct PendingCall *next;
} PendingCall;

typedef struct ActiveSub {
    uint64_t id;
    LunaSubMsgCb on_msg;
    LunaSubCancelCb on_cancel;
    void *ctx;
    struct ActiveSub *next;
} ActiveSub;

static struct {
    Loop *loop;
    char service_id[128];
    int sock;
    StrBuf inbuf;
    StrBuf outbuf;

    RegMethod *methods;
    size_t nmethods, methods_cap;

    PendingCall *calls;
    ActiveSub *subs;
    uint64_t next_id;

    LunaTestHooks hooks;
    int has_hooks;
} M;

int luna_default_timeout_ms(void)
{
    int ms = env_int("HOMEPLUS_LUNA_TIMEOUT_MS", 15000);
    return ms > 0 ? ms : 15000;
}

void luna_set_test_hooks(const LunaTestHooks *hooks)
{
    if (!hooks || (!hooks->call && !hooks->subscribe && !hooks->cancel)) {
        memset(&M.hooks, 0, sizeof M.hooks);
        M.has_hooks = 0;
        return;
    }
    M.hooks = *hooks;
    M.has_hooks = 1;
}

static void update_sock_events(void)
{
    if (M.sock < 0 || !M.loop) return;
    int ev = LOOP_READ | (M.outbuf.len > 0 ? LOOP_WRITE : 0);
    loop_mod_fd(M.loop, M.sock, ev);
}

static void flush_outbuf(void)
{
    if (M.sock < 0 || M.outbuf.len == 0) return;
    while (M.outbuf.len > 0) {
        ssize_t n = send(M.sock, M.outbuf.data, M.outbuf.len, MSG_NOSIGNAL);
        if (n < 0 && errno == EINTR) continue;
        if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) break;
        if (n <= 0) {
            /* Connection dropped */
            loop_del_fd(M.loop, M.sock);
            close(M.sock);
            M.sock = -1;
            sb_clear(&M.outbuf);
            return;
        }
        size_t sent = (size_t)n;
        if (sent < M.outbuf.len) {
            memmove(M.outbuf.data, M.outbuf.data + sent, M.outbuf.len - sent);
        }
        M.outbuf.len -= sent;
        M.outbuf.data[M.outbuf.len] = '\0';
    }
    update_sock_events();
}

static int send_json_line(const cJSON *obj)
{
    if (M.sock < 0 || !obj) return -1;
    char *s = cJSON_PrintUnformatted(obj);
    if (!s) return -1;
    int rc = sb_puts(&M.outbuf, s);
    free(s);
    if (rc == 0) rc = sb_putc(&M.outbuf, '\n');
    if (rc == 0) flush_outbuf();
    return rc;
}

static PendingCall *pop_call(uint64_t id)
{
    PendingCall **pp = &M.calls;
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

static ActiveSub *find_sub(uint64_t id)
{
    for (ActiveSub *s = M.subs; s; s = s->next) {
        if (s->id == id) return s;
    }
    return NULL;
}

static ActiveSub *pop_sub(uint64_t id)
{
    ActiveSub **pp = &M.subs;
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

static void handle_wire_line(const char *line)
{
    if (!line || !*line) return;
    cJSON *msg = cJSON_Parse(line);
    if (!msg || !cJSON_IsObject(msg)) {
        cJSON_Delete(msg);
        return;
    }
    cJSON *op = cJSON_GetObjectItemCaseSensitive(msg, "op");
    if (!cJSON_IsString(op)) {
        cJSON_Delete(msg);
        return;
    }

    if (!strcmp(op->valuestring, "response")) {
        cJSON *jid = cJSON_GetObjectItemCaseSensitive(msg, "id");
        cJSON *payload = cJSON_GetObjectItemCaseSensitive(msg, "payload");
        uint64_t id = cJSON_IsNumber(jid) ? (uint64_t)jid->valuedouble : 0;
        PendingCall *c = pop_call(id);
        if (c) {
            loop_timer_cancel(M.loop, c->timer);
            LunaCallCb cb = c->cb;
            void *ctx = c->ctx;
            free(c->uri);
            free(c);
            cJSON *empty = NULL;
            if (!payload) empty = cJSON_CreateObject();
            if (cb) cb(payload ? payload : empty, ctx);
            cJSON_Delete(empty);
        } else {
            ActiveSub *s = find_sub(id);
            if (s && s->on_msg) {
                cJSON *empty = NULL;
                if (!payload) empty = cJSON_CreateObject();
                s->on_msg(payload ? payload : empty, s->ctx);
                cJSON_Delete(empty);
            }
        }
    } else if (!strcmp(op->valuestring, "cancel")) {
        cJSON *jid = cJSON_GetObjectItemCaseSensitive(msg, "id");
        uint64_t id = cJSON_IsNumber(jid) ? (uint64_t)jid->valuedouble : 0;
        ActiveSub *s = pop_sub(id);
        if (s) {
            LunaSubCancelCb on_cancel = s->on_cancel;
            void *ctx = s->ctx;
            free(s);
            if (on_cancel) on_cancel(ctx);
        }
    } else if (!strcmp(op->valuestring, "invoke")) {
        cJSON *jreq = cJSON_GetObjectItemCaseSensitive(msg, "reqId");
        cJSON *jmeth = cJSON_GetObjectItemCaseSensitive(msg, "method");
        cJSON *jsender = cJSON_GetObjectItemCaseSensitive(msg, "sender");
        cJSON *payload = cJSON_GetObjectItemCaseSensitive(msg, "payload");
        uint64_t req_id = cJSON_IsNumber(jreq) ? (uint64_t)jreq->valuedouble : 0;
        const char *method = cJSON_IsString(jmeth) ? jmeth->valuestring : "";
        const char *sender = cJSON_IsString(jsender) ? jsender->valuestring : "";

        LunaReq *req = calloc(1, sizeof *req);
        if (req) {
            req->req_id = req_id;
            req->sender = strdup(sender);
            req->method = strdup(method);
            RegMethod *found = NULL;
            for (size_t i = 0; i < M.nmethods; i++) {
                if (!strcmp(M.methods[i].name, method)) { found = &M.methods[i]; break; }
            }
            if (!found) {
                luna_reply_fail(req, "Unknown method");
            } else if (found->trusted_only && !callers_trusted(sender)) {
                log_msg("luna: refused %s from %.80s", method, sender[0] ? sender : "?");
                luna_reply_fail(req, "not permitted: Home+ answers only luna-send and Home+");
            } else {
                cJSON *empty = NULL;
                if (!payload) empty = cJSON_CreateObject();
                found->cb(req, payload ? payload : empty, found->ctx);
                cJSON_Delete(empty);
            }
        }
    }
    cJSON_Delete(msg);
}

static void on_sock_event(Loop *loop, int fd, int events, void *ctx)
{
    (void)loop;
    (void)ctx;
    if (events & LOOP_WRITE) {
        flush_outbuf();
        if (M.sock < 0) return;
    }
    if (events & (LOOP_READ | LOOP_ERR)) {
        char buf[8192];
        for (;;) {
            ssize_t r = recv(fd, buf, sizeof buf, 0);
            if (r < 0 && errno == EINTR) continue;
            if (r < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) break;
            if (r <= 0) {
                loop_del_fd(M.loop, M.sock);
                close(M.sock);
                M.sock = -1;
                /* Cancel any active subscriptions on disconnect */
                while (M.subs) {
                    ActiveSub *s = M.subs;
                    M.subs = s->next;
                    LunaSubCancelCb on_cancel = s->on_cancel;
                    void *sctx = s->ctx;
                    free(s);
                    if (on_cancel) on_cancel(sctx);
                }
                return;
            }
            sb_append(&M.inbuf, buf, (size_t)r);
            /* Process complete \n-delimited lines */
            for (;;) {
                char *nl = M.inbuf.data ? memchr(M.inbuf.data, '\n', M.inbuf.len) : NULL;
                if (!nl) break;
                size_t llen = (size_t)(nl - M.inbuf.data);
                char *line = malloc(llen + 1);
                if (line) {
                    memcpy(line, M.inbuf.data, llen);
                    if (llen > 0 && line[llen - 1] == '\r') line[llen - 1] = '\0';
                    else line[llen] = '\0';
                }
                size_t rem = M.inbuf.len - (llen + 1);
                if (rem > 0) memmove(M.inbuf.data, nl + 1, rem);
                M.inbuf.len = rem;
                M.inbuf.data[rem] = '\0';
                if (line) {
                    handle_wire_line(line);
                    free(line);
                }
                if (M.sock < 0) return;
            }
        }
    }
}

int luna_init(Loop *loop, const char *service_id)
{
    memset(&M, 0, sizeof M);
    M.loop = loop;
    M.sock = -1;
    M.next_id = 1;
    sb_init(&M.inbuf);
    sb_init(&M.outbuf);
    const char *sid = (service_id && *service_id)
        ? service_id
        : env_str("HOMEPLUS_SERVICE_ID", DEFAULT_SVC_NAME);
    snprintf(M.service_id, sizeof M.service_id, "%s", sid);
    return 0;
}

void luna_shutdown(void)
{
    if (M.sock >= 0) {
        if (M.loop) loop_del_fd(M.loop, M.sock);
        close(M.sock);
        M.sock = -1;
    }
    while (M.calls) {
        PendingCall *c = M.calls;
        M.calls = c->next;
        if (M.loop) loop_timer_cancel(M.loop, c->timer);
        free(c->uri);
        free(c);
    }
    while (M.subs) {
        ActiveSub *s = M.subs;
        M.subs = s->next;
        free(s);
    }
    for (size_t i = 0; i < M.nmethods; i++) free(M.methods[i].name);
    free(M.methods);
    M.methods = NULL;
    M.nmethods = M.methods_cap = 0;
    sb_free(&M.inbuf);
    sb_free(&M.outbuf);
    memset(&M.hooks, 0, sizeof M.hooks);
    M.has_hooks = 0;
    M.loop = NULL;
}

int luna_register(const char *method, int trusted_only, LunaMethodCb cb, void *ctx)
{
    if (!method || !*method || !cb) return -1;
    if (M.nmethods == M.methods_cap) {
        size_t cap = M.methods_cap ? M.methods_cap * 2 : 16;
        RegMethod *p = realloc(M.methods, cap * sizeof *p);
        if (!p) return -1;
        M.methods = p;
        M.methods_cap = cap;
    }
    char *copy = strdup(method);
    if (!copy) return -1;
    M.methods[M.nmethods++] = (RegMethod){
        .name = copy, .trusted_only = trusted_only, .cb = cb, .ctx = ctx
    };
    return 0;
}

static int parse_host_port(const char *addr, char *host, size_t hcap, int *port)
{
    const char *colon = strrchr(addr, ':');
    if (!colon || colon == addr) return -1;
    size_t hlen = (size_t)(colon - addr);
    if (hlen >= hcap) return -1;
    memcpy(host, addr, hlen);
    host[hlen] = '\0';
    int p = atoi(colon + 1);
    if (p <= 0 || p > 65535) return -1;
    *port = p;
    return 0;
}

int luna_start(void)
{
    const char *addr = env_str("HOMEPLUS_LUNA_MOCK", NULL);
    if (!addr) return 0; /* In-process unit test mode (hooks or no bus) */

    char host[128];
    int port = 0;
    if (parse_host_port(addr, host, sizeof host, &port) < 0) return -1;

    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return -1;
    (void)fcntl(fd, F_SETFD, FD_CLOEXEC);
    int one = 1;
    setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);

    struct sockaddr_in sa;
    memset(&sa, 0, sizeof sa);
    sa.sin_family = AF_INET;
    sa.sin_port = htons((uint16_t)port);
    if (inet_pton(AF_INET, host, &sa.sin_addr) != 1) {
        close(fd);
        return -1;
    }
    if (connect(fd, (struct sockaddr *)&sa, sizeof sa) < 0) {
        close(fd);
        return -1;
    }
    (void)fcntl(fd, F_SETFL, O_NONBLOCK);
    M.sock = fd;
    if (loop_add_fd(M.loop, M.sock, LOOP_READ, on_sock_event, NULL) < 0) {
        close(M.sock);
        M.sock = -1;
        return -1;
    }

    cJSON *reg = cJSON_CreateObject();
    cJSON_AddStringToObject(reg, "op", "register");
    cJSON_AddStringToObject(reg, "service", M.service_id);
    cJSON *arr = cJSON_AddArrayToObject(reg, "methods");
    for (size_t i = 0; i < M.nmethods; i++) {
        cJSON_AddItemToArray(arr, cJSON_CreateString(M.methods[i].name));
    }
    int rc = send_json_line(reg);
    cJSON_Delete(reg);
    return rc;
}

void luna_ready(void)
{
    if (M.sock < 0) return;
    cJSON *obj = cJSON_CreateObject();
    cJSON_AddStringToObject(obj, "op", "ready");
    send_json_line(obj);
    cJSON_Delete(obj);
}

static void on_call_timeout(Loop *loop, void *ctx)
{
    (void)loop;
    uint64_t id = (uint64_t)(uintptr_t)ctx;
    PendingCall *c = pop_call(id);
    if (!c) return;
    log_msg("luna: no answer from %s", c->uri);

    if (M.sock >= 0) {
        cJSON *cancel = cJSON_CreateObject();
        cJSON_AddStringToObject(cancel, "op", "cancel");
        cJSON_AddNumberToObject(cancel, "id", (double)id);
        send_json_line(cancel);
        cJSON_Delete(cancel);
    }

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

static cJSON *parse_params_or_empty(const char *params_json)
{
    if (params_json && *params_json) {
        cJSON *p = cJSON_Parse(params_json);
        if (p) return p;
    }
    return cJSON_CreateObject();
}

LunaCallId luna_call(const char *uri, const char *params_json, int timeout_ms,
                     LunaCallCb cb, void *ctx)
{
    if (!uri) return 0;
    if (M.has_hooks && M.hooks.call) {
        return M.hooks.call(uri, params_json ? params_json : "{}",
                            timeout_ms > 0 ? timeout_ms : luna_default_timeout_ms(),
                            cb, ctx, M.hooks.hook_ctx);
    }
    if (M.sock < 0) return 0;

    PendingCall *c = calloc(1, sizeof *c);
    if (!c) return 0;
    uint64_t id = M.next_id++;
    if (id == 0) id = M.next_id++;
    c->id = id;
    c->uri = strdup(uri);
    c->cb = cb;
    c->ctx = ctx;
    if (!c->uri) { free(c); return 0; }

    int tms = timeout_ms > 0 ? timeout_ms : luna_default_timeout_ms();
    c->timer = loop_timer_add(M.loop, tms, 0, on_call_timeout, (void *)(uintptr_t)id);
    c->next = M.calls;
    M.calls = c;

    cJSON *msg = cJSON_CreateObject();
    cJSON_AddStringToObject(msg, "op", "call");
    cJSON_AddNumberToObject(msg, "id", (double)id);
    cJSON_AddStringToObject(msg, "uri", uri);
    cJSON_AddItemToObject(msg, "params", parse_params_or_empty(params_json));
    int rc = send_json_line(msg);
    cJSON_Delete(msg);
    if (rc < 0) {
        pop_call(id);
        loop_timer_cancel(M.loop, c->timer);
        free(c->uri);
        free(c);
        return 0;
    }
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
    if (!uri) return 0;
    if (M.has_hooks && M.hooks.subscribe) {
        return M.hooks.subscribe(uri, params_json ? params_json : "{}",
                                 on_msg, on_cancel, ctx, M.hooks.hook_ctx);
    }
    if (M.sock < 0) return 0;

    ActiveSub *s = calloc(1, sizeof *s);
    if (!s) return 0;
    uint64_t id = M.next_id++;
    if (id == 0) id = M.next_id++;
    s->id = id;
    s->on_msg = on_msg;
    s->on_cancel = on_cancel;
    s->ctx = ctx;
    s->next = M.subs;
    M.subs = s;

    cJSON *msg = cJSON_CreateObject();
    cJSON_AddStringToObject(msg, "op", "subscribe");
    cJSON_AddNumberToObject(msg, "id", (double)id);
    cJSON_AddStringToObject(msg, "uri", uri);
    cJSON_AddItemToObject(msg, "params", parse_params_or_empty(params_json));
    int rc = send_json_line(msg);
    cJSON_Delete(msg);
    if (rc < 0) {
        pop_sub(id);
        free(s);
        return 0;
    }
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
    if (M.has_hooks && M.hooks.cancel) {
        M.hooks.cancel(handle, M.hooks.hook_ctx);
        return;
    }
    int found = 0;
    PendingCall *c = pop_call(handle);
    if (c) {
        loop_timer_cancel(M.loop, c->timer);
        free(c->uri);
        free(c);
        found = 1;
    }
    ActiveSub *s = pop_sub(handle);
    if (s) {
        free(s);
        found = 1;
    }
    if (found && M.sock >= 0) {
        cJSON *msg = cJSON_CreateObject();
        cJSON_AddStringToObject(msg, "op", "cancel");
        cJSON_AddNumberToObject(msg, "id", (double)handle);
        send_json_line(msg);
        cJSON_Delete(msg);
    }
}

void luna_reply(LunaReq *req, const char *payload_json)
{
    if (!req) return;
    if (M.sock >= 0) {
        cJSON *msg = cJSON_CreateObject();
        cJSON_AddStringToObject(msg, "op", "reply");
        cJSON_AddNumberToObject(msg, "reqId", (double)req->req_id);
        cJSON_AddItemToObject(msg, "payload", parse_params_or_empty(payload_json));
        send_json_line(msg);
        cJSON_Delete(msg);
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

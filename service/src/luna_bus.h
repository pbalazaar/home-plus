/* Home+ native service: Luna bus abstraction.
 *   - webOS build links luna_ls2.c (libluna-service2 + GLib on a dedicated thread).
 *   - Host build links luna_mock.c (NDJSON loopback TCP to HOMEPLUS_LUNA_MOCK).
 * All callbacks run on the main Loop thread. */
#ifndef HOMEPLUS_SVC_LUNA_BUS_H
#define HOMEPLUS_SVC_LUNA_BUS_H

#include <stdint.h>

#include "cJSON.h"
#include "loop.h"

typedef struct LunaReq LunaReq;
typedef uint64_t LunaCallId; /* 0 = error */
typedef uint64_t LunaSubId;  /* 0 = error */

typedef void (*LunaCallCb)(const cJSON *payload, void *ctx);
typedef void (*LunaSubMsgCb)(const cJSON *payload, void *ctx);
typedef void (*LunaSubCancelCb)(void *ctx);
typedef void (*LunaMethodCb)(LunaReq *req, const cJSON *payload, void *ctx);

/* Initialize bus state (does not connect/register yet). service_id defaults to
 * HOMEPLUS_SERVICE_ID or "com.github.pbalazaar.homeplus.service". Returns 0 ok, -1 err. */
int luna_init(Loop *loop, const char *service_id);
void luna_shutdown(void);

/* Register an inbound Luna method before luna_start().
 * If trusted_only != 0, callers_trusted(sender) is enforced automatically. */
int luna_register(const char *method, int trusted_only, LunaMethodCb cb, void *ctx);

/* Connect to LS2 (or HOMEPLUS_LUNA_MOCK) and publish registered methods. Returns 0 ok, -1 err. */
int luna_start(void);

/* Signal startup subscriptions are registered (sends {"op":"ready"} in mock mode so
 * harness triggers synchronized scripted subscriptions deterministically). */
void luna_ready(void);

/* One-shot Luna call. params_json may be NULL (sends "{}").
 * timeout_ms <= 0 uses HOMEPLUS_LUNA_TIMEOUT_MS (default 15000).
 * On timeout, logs and invokes cb with {"returnValue":false,"errorText":"no answer from <uri>"}. */
LunaCallId luna_call(const char *uri, const char *params_json, int timeout_ms,
                     LunaCallCb cb, void *ctx);
LunaCallId luna_call_obj(const char *uri, const cJSON *params, int timeout_ms,
                         LunaCallCb cb, void *ctx);

/* Long-lived Luna subscription. on_msg runs for each response; on_cancel on cancellation. */
LunaSubId luna_subscribe(const char *uri, const char *params_json,
                         LunaSubMsgCb on_msg, LunaSubCancelCb on_cancel, void *ctx);
LunaSubId luna_subscribe_obj(const char *uri, const cJSON *params,
                             LunaSubMsgCb on_msg, LunaSubCancelCb on_cancel, void *ctx);

/* Cancel a pending call or active subscription. Safe no-op if id is 0 or already finished. */
void luna_cancel(uint64_t handle);

/* Reply to an inbound Luna method request. Always consumes and frees req. */
void luna_reply(LunaReq *req, const char *payload_json);
void luna_reply_obj(LunaReq *req, const cJSON *payload);
void luna_reply_fail(LunaReq *req, const char *error_text);

const char *luna_req_sender(const LunaReq *req);
const char *luna_req_method(const LunaReq *req);

/* Default Luna timeout in ms (HOMEPLUS_LUNA_TIMEOUT_MS, default 15000). */
int luna_default_timeout_ms(void);

/* Unit-test hook seam (mock/host builds): intercept outbound calls/subscriptions in-process
 * without needing a TCP socket. Pass all NULLs to clear hooks. */
typedef struct {
    LunaCallId (*call)(const char *uri, const char *params_json, int timeout_ms,
                       LunaCallCb cb, void *ctx, void *hook_ctx);
    LunaSubId (*subscribe)(const char *uri, const char *params_json,
                           LunaSubMsgCb on_msg, LunaSubCancelCb on_cancel,
                           void *ctx, void *hook_ctx);
    void (*cancel)(uint64_t handle, void *hook_ctx);
    void *hook_ctx;
} LunaTestHooks;

void luna_set_test_hooks(const LunaTestHooks *hooks);

#endif /* HOMEPLUS_SVC_LUNA_BUS_H */

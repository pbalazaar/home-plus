/* A bus call's answer, as every module reads it. See luna_util.h. */
#include "luna_util.h"

#include "js.h"

int luna_ok(const cJSON *answer)
{
    return cJSON_IsObject(answer) && !cJSON_IsFalse(js_get(answer, "returnValue"));
}

const char *luna_error(const cJSON *answer, const char *otherwise)
{
    const char *text = js_str(answer, "errorText");
    return text[0] ? text : otherwise;
}

void luna_ask(const char *uri, const cJSON *params, LunaCallCb cb, void *ctx)
{
    if (luna_call_obj(uri, params, 0, cb, ctx) || !cb) return;
    cJSON *failed = cJSON_CreateObject();
    cJSON_AddFalseToObject(failed, "returnValue");
    cb(failed, ctx);
    cJSON_Delete(failed);
}

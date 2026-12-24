/* A bus call's answer, as every module reads it. See luna_util.h. */
#include "luna_util.h"

#include "js.h"

#include <string.h>

int luna_ok(const cJSON *answer)
{
    return cJSON_IsObject(answer) && !cJSON_IsFalse(js_get(answer, "returnValue"));
}

const char *luna_error(const cJSON *answer, const char *otherwise)
{
    const char *text = js_str(answer, "errorText");
    return text[0] ? text : otherwise;
}

static int refused_with(const cJSON *answer, const char *words)
{
    return !luna_ok(answer) && strstr(luna_error(answer, ""), words) != NULL;
}

int luna_no_service(const cJSON *answer)
{
    return refused_with(answer, "Service does not exist");
}

int luna_no_method(const cJSON *answer)
{
    return luna_no_service(answer) || refused_with(answer, "Unknown method");
}

void luna_ask(const char *uri, const cJSON *params, LunaCallCb cb, void *ctx)
{
    if (luna_call_obj(uri, params, 0, cb, ctx) || !cb) return;
    cJSON *failed = cJSON_CreateObject();
    cJSON_AddFalseToObject(failed, "returnValue");
    cb(failed, ctx);
    cJSON_Delete(failed);
}

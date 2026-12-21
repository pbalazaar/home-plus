/* A bus call's answer, as every module reads it. */
#ifndef HOMEPLUS_SVC_LUNA_UTIL_H
#define HOMEPLUS_SVC_LUNA_UTIL_H

#include "luna_bus.h"

int luna_ok(const cJSON *answer);                                    /* there's one, and its returnValue isn't false */
const char *luna_error(const cJSON *answer, const char *otherwise);  /* its errorText, else `otherwise` */

/* luna_call_obj(), but cb is always called: with {"returnValue": false} at once where the call can't be made */
void luna_ask(const char *uri, const cJSON *params, LunaCallCb cb, void *ctx);

#endif /* HOMEPLUS_SVC_LUNA_UTIL_H */

/* A bus call's answer, as every module reads it. */
#ifndef HOMEPLUS_SVC_LUNA_UTIL_H
#define HOMEPLUS_SVC_LUNA_UTIL_H

#include "luna_bus.h"

int luna_ok(const cJSON *answer);                                    /* there's one, and its returnValue isn't false */
const char *luna_error(const cJSON *answer, const char *otherwise);  /* its errorText, else `otherwise` */
/* This webOS has no such service: luna's own words for one it doesn't know (one that isn't up yet "is not running").
 * webOS 4 lacks some that newer ones have. */
int luna_no_service(const cJSON *answer);
/* That, or its service has no such method */
int luna_no_method(const cJSON *answer);

/* luna_call_obj(), but cb is always called: with {"returnValue": false} at once where the call can't be made */
void luna_ask(const char *uri, const cJSON *params, LunaCallCb cb, void *ctx);

#endif /* HOMEPLUS_SVC_LUNA_UTIL_H */

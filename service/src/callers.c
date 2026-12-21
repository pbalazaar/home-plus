/* Home+ native service: Luna caller allowlist (service/callers.js parity). */
#include "callers.h"

#include <ctype.h>
#include <string.h>

#define OWN_APP "com.github.pbalazaar.homeplus"
#define LUNASEND_PREFIX "com.webos.lunasend-"

int callers_trusted(const char *sender)
{
    if (!sender || !*sender) return 0;
    if (!strcmp(sender, OWN_APP)) return 1;
    const size_t plen = sizeof(LUNASEND_PREFIX) - 1;
    if (strncmp(sender, LUNASEND_PREFIX, plen) != 0) return 0;
    const char *p = sender + plen;
    if (!*p) return 0;
    for (; *p; p++) {
        if (!isdigit((unsigned char)*p)) return 0;
    }
    return 1;
}

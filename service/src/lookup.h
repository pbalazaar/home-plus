/* Home+'s service: a host's addresses. getaddrinfo() can take half a minute with a name server that doesn't answer, and
 * nothing hurries it: it runs on a thread of its own, and whoever asks waits only as long as they want to. Those who
 * want the same host share the answer, and it's asked for again once the last question is two seconds old. */
#ifndef HOMEPLUS_SVC_LOOKUP_H
#define HOMEPLUS_SVC_LOOKUP_H

#include <netdb.h>

typedef struct Lookup Lookup;

/* How many ms more to wait (it's asked every so often); 0 gives up. It may not look anything up itself. */
typedef int (*LookupLeft)(void *ctx);

/* Blocks. NULL: the host has no address, or left() gave up. Else lookup_free() it. */
Lookup *lookup_host(const char *host, LookupLeft left, void *ctx);
const struct addrinfo *lookup_addresses(const Lookup *l); /* of a TCP connection each, with port 0 */
void lookup_free(Lookup *l);

/* For the tests: what's asked in getaddrinfo()'s place, but for an address in numbers (NULL: getaddrinfo() again).
 * freeaddrinfo() frees what it finds. */
typedef int (*LookupFn)(const char *host, const char *port, const struct addrinfo *hints, struct addrinfo **found);
void lookup_set_fn(LookupFn fn);

#endif /* HOMEPLUS_SVC_LOOKUP_H */

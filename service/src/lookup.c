/* A host's addresses, looked up on a thread of their own. See lookup.h. */
#include "lookup.h"

#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>

#include "crash.h"
#include "util.h"

#define STACK_BYTES (1024 * 1024)
#define ASK_LEFT_MS 100 /* how soon someone who gives up is let go */
#define SHARED_MS 2000 /* one that has taken this long may have been asked before the network was there */

/* A host whose addresses are wanted. Whoever wants them SHARED_MS after it was last asked for asks again, on another
 * thread. The first to find them has them for everyone, and there are none once the last has found none. */
struct Lookup {
    char *host;
    LookupFn fn;
    int users;  /* its threads, and those who wait for it or read it */
    int asking; /* its threads */
    int done;
    int64_t since; /* when it was last asked for */
    struct addrinfo *found;
    pthread_cond_t ready;
    Lookup *next;
};

static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
static Lookup *under_way;
static LookupFn the_fn = getaddrinfo;

static struct addrinfo *resolve(LookupFn fn, const char *host, int flags)
{
    struct addrinfo hints = { .ai_family = AF_UNSPEC, .ai_socktype = SOCK_STREAM, .ai_flags = flags }, *found = NULL;
    return fn(host, NULL, &hints, &found) == 0 ? found : NULL;
}

/* With mu held */
static void let_go(Lookup *l)
{
    if (--l->users > 0) return;
    if (l->found) freeaddrinfo(l->found);
    pthread_cond_destroy(&l->ready);
    free(l->host);
    free(l);
}

static void *lookup_main(void *arg)
{
    Lookup *l = arg;
    crash_thread();
    struct addrinfo *found = resolve(l->fn, l->host, 0);
    pthread_mutex_lock(&mu);
    l->asking--;
    if (!l->done && (found || !l->asking)) {
        Lookup **pp = &under_way;
        while (*pp != l) pp = &(*pp)->next;
        *pp = l->next;
        l->found = found;
        found = NULL;
        l->done = 1;
        pthread_cond_broadcast(&l->ready);
    }
    let_go(l);
    pthread_mutex_unlock(&mu);
    if (found) freeaddrinfo(found);
    return NULL;
}

static int start_thread(Lookup *l)
{
    pthread_t th;
    pthread_attr_t attr;
    if (pthread_attr_init(&attr) != 0) return 0;
    pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
    pthread_attr_setstacksize(&attr, STACK_BYTES);
    int ok = pthread_create(&th, &attr, lookup_main, l) == 0;
    pthread_attr_destroy(&attr);
    return ok;
}

/* One user's, with nothing found yet */
static Lookup *lookup_new(const char *host)
{
    Lookup *l = calloc(1, sizeof *l);
    char *copy = strdup(host);
    if (!l || !copy) {
        free(l);
        free(copy);
        return NULL;
    }
    l->host = copy;
    l->users = 1;
    cond_init(&l->ready);
    return l;
}

Lookup *lookup_host(const char *host, LookupLeft left, void *ctx)
{
    struct addrinfo *as_it_is = resolve(getaddrinfo, host, AI_NUMERICHOST);
    if (as_it_is) {
        Lookup *l = lookup_new(host);
        if (l) l->found = as_it_is;
        else freeaddrinfo(as_it_is);
        return l;
    }

    pthread_mutex_lock(&mu);
    Lookup *l = under_way;
    while (l && strcmp(l->host, host) != 0) l = l->next;
    if (l) {
        l->users++;
    } else if ((l = lookup_new(host)) != NULL) {
        l->fn = the_fn;
        l->next = under_way;
        under_way = l;
    }
    if (l && (!l->asking || monotonic_ms() - l->since >= SHARED_MS)) {
        l->since = monotonic_ms();
        l->users++;
        l->asking++;
        if (!start_thread(l)) { /* (then it's up to whoever asks) */
            pthread_mutex_unlock(&mu);
            lookup_main(l);
            pthread_mutex_lock(&mu);
        }
    }
    while (l && !l->done) {
        int ms = left(ctx);
        if (ms <= 0) break;
        cond_wait_ms(&l->ready, &mu, ms < ASK_LEFT_MS ? ms : ASK_LEFT_MS);
    }
    if (l && !l->found) {
        let_go(l);
        l = NULL;
    }
    pthread_mutex_unlock(&mu);
    return l;
}

const struct addrinfo *lookup_addresses(const Lookup *l)
{
    return l->found;
}

void lookup_free(Lookup *l)
{
    if (!l) return;
    pthread_mutex_lock(&mu);
    let_go(l);
    pthread_mutex_unlock(&mu);
}

void lookup_set_fn(LookupFn fn)
{
    pthread_mutex_lock(&mu);
    the_fn = fn ? fn : getaddrinfo;
    pthread_mutex_unlock(&mu);
}

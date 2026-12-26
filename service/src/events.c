/* Home+ native service: /api/events long-poll JSON event queue. */
#include "events.h"
#include "util.h"

#include <stdlib.h>
#include <string.h>

typedef struct {
    char *name;
    int64_t at;
} UnheardEvent;

typedef struct EventWaiter {
    Events *ev;
    HttpReq *req;
    LoopTimerId timer;
    struct EventWaiter *prev;
    struct EventWaiter *next;
} EventWaiter;

struct Events {
    Loop *loop;
    int poll_timeout_ms;
    int unheard_ttl_ms;

    EventWaiter *waiters;
    size_t nwaiters;

    UnheardEvent unheard[EVENTS_UNHEARD_MAX];
    size_t nunheard;
};

static void waiter_unlink(EventWaiter *w)
{
    Events *ev = w->ev;
    if (!ev) return;
    if (w->prev) w->prev->next = w->next;
    else if (ev->waiters == w) ev->waiters = w->next;
    if (w->next) w->next->prev = w->prev;
    w->prev = w->next = NULL;
    if (ev->nwaiters > 0) ev->nwaiters--;
    w->ev = NULL;
}

static void prune_unheard(Events *ev, int64_t now)
{
    size_t dst = 0;
    for (size_t i = 0; i < ev->nunheard; i++) {
        if (now - ev->unheard[i].at < ev->unheard_ttl_ms) {
            if (dst != i) ev->unheard[dst] = ev->unheard[i];
            dst++;
        } else {
            free(ev->unheard[i].name);
        }
    }
    ev->nunheard = dst;
}

static void on_waiter_close(HttpReq *req, void *ctx)
{
    (void)req;
    EventWaiter *w = ctx;
    if (w->timer && w->ev) {
        loop_timer_cancel(w->ev->loop, w->timer);
        w->timer = 0;
    }
    waiter_unlink(w);
    free(w);
}

static void on_waiter_timeout(Loop *loop, void *ctx)
{
    (void)loop;
    EventWaiter *w = ctx;
    w->timer = 0;
    HttpReq *req = w->req;
    waiter_unlink(w);
    free(w);
    if (req && http_req_is_open(req)) {
        http_reply_json_str(req, 200, "{\"events\":[]}");
    }
}

Events *events_new(Loop *loop)
{
    if (!loop) return NULL;
    Events *ev = calloc(1, sizeof *ev);
    if (!ev) return NULL;
    ev->loop = loop;
    ev->poll_timeout_ms = EVENTS_POLL_MS;
    ev->unheard_ttl_ms = EVENTS_UNHEARD_TTL_MS;
    return ev;
}

void events_free(Events *ev)
{
    if (!ev) return;
    while (ev->waiters) {
        EventWaiter *w = ev->waiters;
        if (w->timer) {
            loop_timer_cancel(ev->loop, w->timer);
            w->timer = 0;
        }
        HttpReq *req = w->req;
        waiter_unlink(w);
        free(w);
        if (req && http_req_is_open(req)) {
            http_reply_abort(req);
        }
    }
    for (size_t i = 0; i < ev->nunheard; i++) {
        free(ev->unheard[i].name);
    }
    ev->nunheard = 0;
    free(ev);
}

void events_set_timeouts(Events *ev, int poll_timeout_ms, int unheard_ttl_ms)
{
    if (!ev) return;
    if (poll_timeout_ms > 0) ev->poll_timeout_ms = poll_timeout_ms;
    if (unheard_ttl_ms > 0) ev->unheard_ttl_ms = unheard_ttl_ms;
}

void events_emit(Events *ev, const char *name)
{
    if (!ev || !name || !name[0]) return;

    if (!ev->waiters) {
        int64_t now = monotonic_ms();
        prune_unheard(ev, now);
        if (ev->nunheard >= EVENTS_UNHEARD_MAX) {
            free(ev->unheard[0].name);
            memmove(&ev->unheard[0], &ev->unheard[1],
                    (EVENTS_UNHEARD_MAX - 1) * sizeof ev->unheard[0]);
            ev->nunheard = EVENTS_UNHEARD_MAX - 1;
        }
        char *dup = strdup(name);
        if (!dup) return;
        ev->unheard[ev->nunheard].name = dup;
        ev->unheard[ev->nunheard].at = now;
        ev->nunheard++;
        return;
    }

    cJSON *root = cJSON_CreateObject();
    cJSON *arr = cJSON_CreateArray();
    if (!root || !arr) {
        cJSON_Delete(root);
        cJSON_Delete(arr);
        return;
    }
    cJSON_AddItemToArray(arr, cJSON_CreateString(name));
    cJSON_AddItemToObject(root, "events", arr);
    char *json = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    if (!json) return;

    EventWaiter *list = ev->waiters;
    ev->waiters = NULL;
    ev->nwaiters = 0;

    while (list) {
        EventWaiter *w = list;
        list = w->next;
        w->prev = w->next = NULL;
        w->ev = NULL;
        if (w->timer) {
            loop_timer_cancel(ev->loop, w->timer);
            w->timer = 0;
        }
        HttpReq *req = w->req;
        free(w);
        if (req && http_req_is_open(req)) {
            http_reply_json_str(req, 200, json);
        }
    }
    free(json);
}

void events_handle_poll(Events *ev, HttpReq *req)
{
    if (!ev || !req) return;

    int64_t now = monotonic_ms();
    prune_unheard(ev, now);
    if (ev->nunheard > 0) {
        cJSON *root = cJSON_CreateObject();
        cJSON *arr = cJSON_CreateArray();
        if (!root || !arr) {
            cJSON_Delete(root);
            cJSON_Delete(arr);
            http_reply_empty(req, 500);
            return;
        }
        for (size_t i = 0; i < ev->nunheard; i++) {
            cJSON_AddItemToArray(arr, cJSON_CreateString(ev->unheard[i].name));
            free(ev->unheard[i].name);
        }
        ev->nunheard = 0;
        cJSON_AddItemToObject(root, "events", arr);
        http_reply_json(req, 200, root);
        cJSON_Delete(root);
        return;
    }

    EventWaiter *w = calloc(1, sizeof *w);
    if (!w) {
        http_reply_empty(req, 500);
        return;
    }
    w->ev = ev;
    w->req = req;
    w->next = ev->waiters;
    if (ev->waiters) ev->waiters->prev = w;
    ev->waiters = w;
    ev->nwaiters++;

    char *asked = http_req_query_param(req, "wait");
    int wait = asked ? atoi(asked) : 0;
    free(asked);
    if (wait > EVENTS_WAIT_MAX) wait = EVENTS_WAIT_MAX;
    w->timer = loop_timer_add(ev->loop, wait > 0 ? wait * 1000 : ev->poll_timeout_ms, 0, on_waiter_timeout, w);
    http_req_hold(req, on_waiter_close, w);
}

size_t events_waiter_count(const Events *ev)
{
    return ev ? ev->nwaiters : 0;
}

size_t events_unheard_count(const Events *ev)
{
    return ev ? ev->nunheard : 0;
}

/* Home+ native service: /api/events long-poll JSON event queue.
 * Holds GET /api/events requests open for up to 15 s (?wait=<seconds>: that long, 55 at most), or replies
 * immediately when an event fires or arrived within the last 3 s while no request was open. */
#ifndef HOMEPLUS_SVC_EVENTS_H
#define HOMEPLUS_SVC_EVENTS_H

#include <stddef.h>

#include "http_server.h"
#include "loop.h"

#define EVENTS_UNHEARD_MAX    64
#define EVENTS_UNHEARD_TTL_MS 3000
#define EVENTS_POLL_MS        15000
#define EVENTS_WAIT_MAX       55 /* s */

typedef struct Events Events;

Events *events_new(Loop *loop);
/* Cancels timers, detaches/aborts any still-held waiters, and frees ev. */
void events_free(Events *ev);

/* Emits an event name (e.g. "wake", "controlCenter", "inputs", "keys", "apps", "featured",
 * "language", "prefs", or any overlay homeTarget). Wakes all waiting /api/events
 * requests with {"events":[name]}, or queues in unheard (3 s TTL, max 64) if none wait. */
void events_emit(Events *ev, const char *name);

/* Handles GET /api/events: replies immediately if unexpired unheard events exist,
 * otherwise holds req for up to 15 s, or its ?wait= (replying {"events":[]} on timeout), and
 * cleans up automatically on client disconnect or server stop. */
void events_handle_poll(Events *ev, HttpReq *req);

/* Test seams & introspection. Passing <= 0 leaves a timeout unchanged. */
void events_set_timeouts(Events *ev, int poll_timeout_ms, int unheard_ttl_ms);
size_t events_waiter_count(const Events *ev);
size_t events_unheard_count(const Events *ev);

#endif /* HOMEPLUS_SVC_EVENTS_H */

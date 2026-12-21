/* Home+ native service: stops Stremio's lingering streaming server (io.strem.tv.server)
 * once io.strem.tv has closed and stayed closed past the grace period (service/stremio-server.js parity). */
#ifndef HOMEPLUS_SVC_STREMIO_SERVER_H
#define HOMEPLUS_SVC_STREMIO_SERVER_H

#include <sys/types.h>

#include "loop.h"

#define STREMIO_LG_APP_ID   "io.strem.tv"
#define STREMIO_SERVER_PROC "io.strem.tv.server"

typedef struct StremioServer StremioServer;

/* Injectable kill callback for unit testing (NULL uses POSIX kill(pid, sig)).
 * Must return 0 on success, -1 on error (with errno set). */
typedef int (*StremioServerKillFn)(pid_t pid, int sig, void *ctx);

StremioServer *stremio_server_new(Loop *loop, StremioServerKillFn kill_fn, void *kill_ctx);
void stremio_server_free(StremioServer *s);

/* Handle getAppLifeEvents notifications: schedules stop on io.strem.tv close/stop,
 * cancels pending stop on any other io.strem.tv life event (e.g. launch). */
void stremio_server_on_life(StremioServer *s, const char *app_id, const char *event);

/* Call when getAppLifeEvents subscription starts/renews to catch a server left behind. */
void stremio_server_check(StremioServer *s);

#endif /* HOMEPLUS_SVC_STREMIO_SERVER_H */

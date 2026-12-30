/* Home+'s service: a native webOS service, root once Homebrew Channel has elevated it (docs/ARCHITECTURE.md). The
 * launcher asks it for everything over HTTP (api.c); the luna methods are for a terminal (methods.c).
 * One thread, the loop's, owns all of it; what blocks (a request, a tree of files) goes to the pool's (work.h). */
#include "state.h"

#include "crash.h"
#include "default_home_guard.h"
#include "luna_bus.h"
#include "service.h"
#include "util.h"

#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#ifdef __GLIBC__
#include <malloc.h>
#endif

#define THREADS 32                    /* at most: they come as they're needed */
#define SETTLED_MS (10 * 60 * 1000)
#define PORT_AGAIN_MS 250             /* a port that's taken is tried again so soon, then after twice as long each time... */
#define PORT_AGAIN_MOST_MS 4000       /* ...up to this */

static void on_settled(Loop *loop, void *ctx)
{
    crash_settled();
}

static int give_up(const char *why)
{
    log_msg("%s", why);
    fprintf(stderr, "%s\n", why);
    return 1;
}

/* .../applications/<the launcher's id> for .../services/<the service's>, with no ".." left in it: it's what the boot
 * script's link says and what LG Input Hook's binds test for, which are compared with those an earlier Home+ made */
static int launcher_dir(char *out, size_t cap, const char *service_dir)
{
    size_t n = strlen(service_dir);
    for (int up = 0; up < 2; up++) {
        while (n && service_dir[n - 1] == '/') n--;
        while (n && service_dir[n - 1] != '/') n--;
    }
    return snprintf(out, cap, "%.*sapplications/" NATIVE_ID, (int)n, service_dir) < (int)cap;
}

/* Nothing asked of anyone for a while: no connection stays open, and the memory the last answers took goes back to the
 * TV (a library of thousands of titles leaves megabytes of it) */
static void on_quiet(void)
{
    http_client_quiet();
#ifdef __GLIBC__
    malloc_trim(0);
#endif
}

static int listen_on_port(void)
{
    static const HttpServerOpts limits = { .max_body_bytes = 64 * 1024, .headers_timeout_ms = 10000, .request_timeout_ms = 30000,
                                           .on_headers = api_headers };
    S.http = http_server_start_opts(S.loop, "127.0.0.1", S.port, &limits, api_handle, NULL);
    return S.http != NULL;
}

/* Someone else has the port: the service before this one, still ending, or the old Home+'s till it's uninstalled. Without
 * it the launcher gets no answer, and nothing starts this one again as long as it runs. */
static void on_port_again(Loop *loop, void *ctx)
{
    static int wait = PORT_AGAIN_MS;
    if (listen_on_port()) {
        token_write(); /* (whoever had the port may have written its own) */
        log_msg("image server listening on %d, which was taken", S.port);
        return;
    }
    wait = wait * 2 < PORT_AGAIN_MOST_MS ? wait * 2 : PORT_AGAIN_MOST_MS;
    loop_timer_add(loop, wait, 0, on_port_again, NULL);
}

int main(int argc, char **argv)
{
    signal(SIGCHLD, SIG_DFL); /* (whoever starts it may have it ignored: how a command ended couldn't be known then) */
    if (argc > 1 && !strcmp(argv[1], "--default-home-guard")) return default_home_guard_main(argc, argv);

    openssl_start();
    signal(SIGPIPE, SIG_IGN); /* (whoever hung up is found out by the write) */
#ifdef __GLIBC__
    mallopt(M_ARENA_MAX, 2); /* (each thread's own memory would add up to megabytes) */
#endif
    const char *log = env_str("HOMEPLUS_LOG", "/tmp/homeplus-service.log");
    log_init(log);
    log_msg("start {\"version\":\"%s\",\"uid\":%d}", HOMEPLUS_VERSION, is_root() ? 0 : (int)getuid());
    crash_init(argv, log);
    if (crash_count()) log_msg("started again after a crash (%d in a row): %s.1 ends with it", crash_count(), log);

    S.port = env_int("HOMEPLUS_PORT", 0);
    if (S.port <= 0) S.port = DEFAULT_HTTP_PORT;
    S.service_id = env_str("HOMEPLUS_SERVICE_ID", DEFAULT_SVC_ID);
    snprintf(S.service_dir, sizeof S.service_dir, "%s", env_str("HOMEPLUS_SERVICE_DIR", exe_dir()));
    if (!launcher_dir(S.installed, sizeof S.installed, S.service_dir)) return give_up("installed in too deep a folder");
    snprintf(S.app_dir, sizeof S.app_dir, "%s", env_str("HOMEPLUS_APP_DIR", S.installed));
    if (random_hex(S.token, 24) != 0) return give_up("no random numbers");
    S.loop = loop_new();
    S.work = work_pool_new(S.loop, THREADS);
    if (!S.loop || !S.work || luna_init(S.loop, S.service_id) != 0) return give_up("not enough memory to start");
    work_pool_on_quiet(S.work, on_quiet);

    /* The port first: whoever comes while the rest is made ready waits for the loop, and needn't try again. */
    token_write();
    int taken = listen_on_port() ? 0 : errno;
    language_use();
    parts_new();
    methods_register();
    if (luna_start() != 0) return give_up("webOS's bus didn't take the service"); /* (webOS starts it again when it's asked for) */
    parts_start();

    if (S.http) log_msg("image server listening on %d", S.port);
    else {
        log_msg("image server error listen: %s 127.0.0.1:%d", strerror(taken), S.port);
        loop_timer_add(S.loop, PORT_AGAIN_MS, 0, on_port_again, NULL);
    }

    loop_timer_add(S.loop, SETTLED_MS, 0, on_settled, NULL);
    luna_ready();
    if (loop_run(S.loop) < 0) { /* (on the TV it ends no other way: webOS stops the process) */
        log_msg("the loop failed: %s", strerror(errno));
        abort(); /* (crash.c starts it again) */
    }
    http_server_stop(S.http);
    work_pool_free(S.work);
    return 0;
}

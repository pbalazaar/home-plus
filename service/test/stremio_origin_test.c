/* Unit tests for service/src/stremio_origin.c
 * Pairing, playing and launch links (14 cases), with a real
 * loopback RFC 6455 WebSocket receiver stand-in matching tools/native-preview/stremio-origin.js. */
#include "stremio_origin.h"

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#include "cJSON.h"
#include "loop.h"
#include "luna_bus.h"
#include "util.h"

#ifndef MSG_NOSIGNAL
#define MSG_NOSIGNAL 0
#endif

static int failures;
static int tests_run;

#define CHECK(cond, ...)                                    \
    do {                                                    \
        if (!(cond)) {                                      \
            failures++;                                     \
            printf("  FAIL (line %d): ", __LINE__);         \
            printf(__VA_ARGS__);                            \
            printf("\n");                                   \
        }                                                   \
    } while (0)

#define RX_GUID "258EAFA5-E914-47DA-95CA-C5AB0DC85B11"
#define RX_CODE "4821"

/* ------------------------------------------------------------------ loopback WS stand-in */

typedef struct {
    int fd;
    int ws;
    int auth;
    StrBuf inbuf;
} RxClient;

typedef struct {
    pthread_mutex_t mu;
    pthread_t th;
    int running;
    int stop_pipe[2];
    int listen_fd;
    int port;
    int ping_ms;
    int64_t next_ping_ms;

    RxClient clients[8];
    int nclients;

    char tokens[16][33];
    int ntokens;
    int pairing_idx; /* index into clients, or -1 */
    int wrong;
    int64_t locked_until;
    int pongs;
    int phones;
    int saw_unmasked;
    int close_echoes;
    size_t close_echo_len;

    /* what it does wrong, for one of the tests */
    const char *hang_up_on;  /* drops the client when it says this ("hello", "pair", "code", "playbest") */
    const char *glued_id;    /* "ready" and a "playing" state of this title, in one write */
    int long_frame;          /* answers hello with a frame that says it's longer than 65535 */
    int close_frame;         /* answers playbest with a close frame */
    int flood;               /* after "ready", so many pings of 65535 bytes, before it reads again */
    int mute;                /* takes connections and says nothing */

    cJSON *got; /* JSON array of all received messages */
} MockRx;

static int g_dribble; /* the mock's bytes go one at a time */

static void rx_send_raw(int fd, const void *data, size_t len)
{
    const uint8_t *p = data;
    while (len > 0) {
        if (g_dribble) usleep(1000);
        ssize_t n = send(fd, p, g_dribble ? 1 : len, MSG_NOSIGNAL);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) break;
        p += n;
        len -= (size_t)n;
    }
}

static void rx_send_frame(int fd, uint8_t op, const void *payload, size_t len)
{
    uint8_t head[4];
    size_t hlen = 0;
    head[0] = (uint8_t)(0x80 | (op & 0x0f));
    if (len < 126) {
        head[1] = (uint8_t)len;
        hlen = 2;
    } else {
        head[1] = 126;
        head[2] = (uint8_t)((len >> 8) & 0xff);
        head[3] = (uint8_t)(len & 0xff);
        hlen = 4;
    }
    rx_send_raw(fd, head, hlen);
    if (len > 0) rx_send_raw(fd, payload, len);
}

static void rx_say(RxClient *c, const char *json)
{
    if (c->fd >= 0) rx_send_frame(c->fd, 1, json, strlen(json));
}

static void rx_drop_client(MockRx *rx, int idx)
{
    RxClient *c = &rx->clients[idx];
    if (c->fd >= 0) close(c->fd);
    sb_free(&c->inbuf);
    if (c->auth) rx->phones--;
    if (rx->pairing_idx == idx) rx->pairing_idx = -1;
    else if (rx->pairing_idx > idx) rx->pairing_idx--;
    for (int j = idx; j + 1 < rx->nclients; j++) {
        rx->clients[j] = rx->clients[j + 1];
    }
    rx->nclients--;
}

static int rx_has_token(const MockRx *rx, const char *tok)
{
    if (!tok) return 0;
    for (int i = 0; i < rx->ntokens; i++) {
        if (strcmp(rx->tokens[i], tok) == 0) return 1;
    }
    return 0;
}

static int rx_handle_msg(MockRx *rx, int idx, cJSON *m)
{
    RxClient *c = &rx->clients[idx];
    cJSON_AddItemToArray(rx->got, cJSON_Duplicate(m, 1));
    const char *t = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(m, "t"));
    if (!t) return 0;

    const char *step = t;
    if (strcmp(t, "pair") == 0 && cJSON_GetObjectItemCaseSensitive(m, "code")) step = "code";
    if (rx->hang_up_on && strcmp(step, rx->hang_up_on) == 0) return -1;

    if (rx->long_frame && strcmp(t, "hello") == 0) {
        const uint8_t head[10] = { 0x81, 127, 0, 0, 0, 0, 0, 1, 0, 0 };
        rx_send_raw(c->fd, head, sizeof head);
        return 0;
    }
    if (rx->close_frame && strcmp(t, "playbest") == 0) {
        rx_send_frame(c->fd, 8, "\x03\xe8gone", 6);
        return 0;
    }

    if (strcmp(t, "pair") == 0) {
        if (clock_now_ms() < rx->locked_until) {
            rx_say(c, "{\"t\":\"error\",\"msg\":\"locked\"}");
            return 0;
        }
        const char *code = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(m, "code"));
        if (!code || !code[0]) {
            rx->pairing_idx = idx;
            rx->wrong = 0;
            return 0;
        }
        if (rx->pairing_idx == idx && strcmp(code, RX_CODE) == 0) {
            char tok[33];
            random_hex(tok, 16);
            if (rx->ntokens < 16) {
                memmove(&rx->tokens[1], &rx->tokens[0], (size_t)rx->ntokens * sizeof rx->tokens[0]);
                rx->ntokens++;
            } else {
                memmove(&rx->tokens[1], &rx->tokens[0], 15 * sizeof rx->tokens[0]);
            }
            memcpy(rx->tokens[0], tok, 33);
            rx->pairing_idx = -1;
            char resp[128];
            snprintf(resp, sizeof resp, "{\"t\":\"paired\",\"token\":\"%s\"}", tok);
            rx_say(c, resp);
            return 0;
        }
        if (++rx->wrong >= 3) {
            rx->locked_until = clock_now_ms() + 60000;
            rx->pairing_idx = -1;
            rx->wrong = 0;
            rx_say(c, "{\"t\":\"error\",\"msg\":\"locked\"}");
            return 0;
        }
        rx_say(c, "{\"t\":\"error\",\"msg\":\"wrong code\"}");
        return 0;
    }

    if (strcmp(t, "hello") == 0) {
        const char *tok = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(m, "token"));
        if (!rx_has_token(rx, tok)) {
            rx_say(c, "{\"t\":\"denied\"}");
            return -1; /* close client */
        }
        c->auth = 1;
        rx->phones++;
        if (rx->glued_id) {
            char ready[] = "{\"t\":\"ready\"}", state[128], both[256];
            snprintf(state, sizeof state, "{\"t\":\"state\",\"s\":\"playing\",\"id\":\"%s\"}", rx->glued_id);
            size_t a = strlen(ready), b = strlen(state);
            both[0] = (char)0x81; both[1] = (char)a; memcpy(both + 2, ready, a);
            both[2 + a] = (char)0x81; both[3 + a] = (char)b; memcpy(both + 4 + a, state, b);
            rx_send_raw(c->fd, both, 4 + a + b);
            return 0;
        }
        rx_say(c, "{\"t\":\"ready\",\"name\":\"LG C3\",\"caps\":[\"best\"]}");
        rx_say(c, "{\"t\":\"state\",\"s\":\"idle\",\"pos\":0,\"dur\":0,\"title\":\"\"}");
        static const char filler[65535];
        for (int i = 0; i < rx->flood; i++) rx_send_frame(c->fd, 9, filler, sizeof filler);
        return 0;
    }

    if (!c->auth) return 0;

    if (strcmp(t, "playbest") == 0) {
        const cJSON *meta = cJSON_GetObjectItemCaseSensitive(m, "meta");
        const char *id = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(meta, "id"));
        if (!id || !id[0]) {
            rx_say(c, "{\"t\":\"error\",\"msg\":\"no id\"}");
            return 0;
        }
        cJSON *st = cJSON_CreateObject();
        cJSON_AddStringToObject(st, "t", "state");
        cJSON_AddStringToObject(st, "s", "choosing");
        cJSON_AddNumberToObject(st, "pos", 0);
        cJSON_AddNumberToObject(st, "dur", 0);
        const char *title = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(m, "title"));
        const char *type = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(meta, "type"));
        const char *vid = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(meta, "vid"));
        cJSON_AddStringToObject(st, "title", title ? title : "");
        cJSON_AddStringToObject(st, "type", type ? type : "");
        cJSON_AddStringToObject(st, "id", id);
        cJSON_AddStringToObject(st, "vid", vid ? vid : "");
        char *s = cJSON_PrintUnformatted(st);
        rx_say(c, s);
        free(s);
        cJSON_Delete(st);
    }
    return 0;
}

static int rx_process_client(MockRx *rx, int idx)
{
    RxClient *c = &rx->clients[idx];
    if (!c->ws) {
        const char *sep = NULL;
        for (size_t i = 0; i + 3 < c->inbuf.len; i++) {
            if (c->inbuf.data[i] == '\r' && c->inbuf.data[i + 1] == '\n' &&
                c->inbuf.data[i + 2] == '\r' && c->inbuf.data[i + 3] == '\n') {
                sep = c->inbuf.data + i;
                break;
            }
        }
        if (!sep || rx->mute) return 0;
        size_t hlen = (size_t)(sep - c->inbuf.data);
        char *head = malloc(hlen + 1);
        memcpy(head, c->inbuf.data, hlen);
        head[hlen] = '\0';
        size_t rem = c->inbuf.len - (hlen + 4);
        if (rem) memmove(c->inbuf.data, sep + 4, rem);
        c->inbuf.len = rem;
        c->inbuf.data[rem] = '\0';

        const char *k = strstr(head, "Sec-WebSocket-Key:");
        if (!k) k = strstr(head, "sec-websocket-key:");
        if (strncmp(head, "GET ", 4) != 0 || !k) {
            const char *bad = "HTTP/1.1 400 Bad Request\r\nContent-Length: 0\r\n\r\n";
            rx_send_raw(c->fd, bad, strlen(bad));
            free(head);
            return -1;
        }
        k += strlen("Sec-WebSocket-Key:");
        while (*k == ' ') k++;
        const char *ke = k;
        while (*ke && *ke != '\r' && *ke != '\n' && *ke != ' ') ke++;
        char key[128];
        size_t klen = (size_t)(ke - k);
        if (klen >= sizeof key) { free(head); return -1; }
        memcpy(key, k, klen);
        key[klen] = '\0';
        free(head);

        char concat[256];
        snprintf(concat, sizeof concat, "%s%s", key, RX_GUID);
        unsigned char dig[20];
        sha1_bytes(concat, strlen(concat), dig);
        char *acc = base64_encode(dig, 20);
        char resp[256];
        snprintf(resp, sizeof resp,
                 "HTTP/1.1 101 Switching Protocols\r\n"
                 "Upgrade: websocket\r\n"
                 "Connection: Upgrade\r\n"
                 "Sec-WebSocket-Accept: %s\r\n\r\n", acc);
        free(acc);
        rx_send_raw(c->fd, resp, strlen(resp));
        c->ws = 1;
    }

    while (c->inbuf.len >= 2) {
        const uint8_t *b = (const uint8_t *)c->inbuf.data;
        if (!(b[1] & 0x80)) {
            rx->saw_unmasked = 1;
            return -1;
        }
        size_t n = b[1] & 0x7f;
        size_t at = 2;
        if (n == 126) {
            if (c->inbuf.len < 4) break;
            n = ((size_t)b[2] << 8) | (size_t)b[3];
            at = 4;
        }
        if (c->inbuf.len < at + 4 + n) break;
        uint8_t mask[4];
        memcpy(mask, b + at, 4);
        char *data = malloc(n + 1);
        for (size_t i = 0; i < n; i++) data[i] = (char)(b[at + 4 + i] ^ mask[i & 3]);
        data[n] = '\0';
        uint8_t op = b[0] & 0x0f;

        size_t rem = c->inbuf.len - (at + 4 + n);
        if (rem) memmove(c->inbuf.data, c->inbuf.data + at + 4 + n, rem);
        c->inbuf.len = rem;
        c->inbuf.data[rem] = '\0';

        if (op == 10) {
            rx->pongs++;
        } else if (op == 8) {
            rx->close_echoes++;
            rx->close_echo_len = n;
            rx_send_frame(c->fd, 8, "", 0);
            free(data);
            return -1;
        } else if (op == 1) {
            cJSON *m = cJSON_ParseWithLength(data, n);
            if (m && cJSON_IsObject(m)) {
                int drop = rx_handle_msg(rx, idx, m);
                cJSON_Delete(m);
                if (drop < 0) { free(data); return -1; }
            } else {
                cJSON_Delete(m);
            }
        }
        free(data);
    }
    return 0;
}

static void *rx_thread(void *arg)
{
    MockRx *rx = arg;
    for (;;) {
        struct pollfd pfds[10];
        int nfds = 0;
        pthread_mutex_lock(&rx->mu);
        if (!rx->running) {
            pthread_mutex_unlock(&rx->mu);
            break;
        }
        pfds[nfds++] = (struct pollfd){ .fd = rx->stop_pipe[0], .events = POLLIN };
        int lidx = -1;
        if (rx->listen_fd >= 0) {
            lidx = nfds;
            pfds[nfds++] = (struct pollfd){ .fd = rx->listen_fd, .events = POLLIN };
        }
        int cstart = nfds;
        for (int i = 0; i < rx->nclients; i++) {
            pfds[nfds++] = (struct pollfd){ .fd = rx->clients[i].fd, .events = POLLIN };
        }
        int timeout = 25;
        if (rx->ping_ms > 0) {
            int64_t now = monotonic_ms();
            int64_t rem = rx->next_ping_ms - now;
            if (rem < 1) rem = 1;
            if (rem < timeout) timeout = (int)rem;
        }
        pthread_mutex_unlock(&rx->mu);

        int pr = poll(pfds, (nfds_t)nfds, timeout);
        if (pr < 0) {
            if (errno == EINTR) continue;
            break;
        }

        pthread_mutex_lock(&rx->mu);
        if (!rx->running) {
            pthread_mutex_unlock(&rx->mu);
            break;
        }
        if (pfds[0].revents & POLLIN) {
            char drain[32];
            ssize_t told = read(rx->stop_pipe[0], drain, sizeof drain);
            if (told < 0 || !rx->running) {
                pthread_mutex_unlock(&rx->mu);
                break;
            }
        }
        if (lidx >= 0 && (pfds[lidx].revents & POLLIN)) {
            int cfd = accept(rx->listen_fd, NULL, NULL);
            if (cfd >= 0) {
                int one = 1;
                setsockopt(cfd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
#ifdef SO_NOSIGPIPE
                setsockopt(cfd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof one);
#endif
                if (rx->nclients < 8) {
                    RxClient *nc = &rx->clients[rx->nclients++];
                    memset(nc, 0, sizeof *nc);
                    nc->fd = cfd;
                    sb_init(&nc->inbuf);
                } else {
                    close(cfd);
                }
            }
        }
        for (int i = rx->nclients - 1; i >= 0; i--) {
            int pi = cstart + i;
            if (pi >= nfds) continue;
            if (!(pfds[pi].revents & (POLLIN | POLLHUP | POLLERR))) continue;
            char buf[4096];
            ssize_t r = recv(rx->clients[i].fd, buf, sizeof buf, 0);
            if (r <= 0) {
                rx_drop_client(rx, i);
                continue;
            }
            sb_append(&rx->clients[i].inbuf, buf, (size_t)r);
            if (rx_process_client(rx, i) < 0) {
                rx_drop_client(rx, i);
            }
        }
        if (rx->ping_ms > 0 && monotonic_ms() >= rx->next_ping_ms) {
            rx->next_ping_ms = monotonic_ms() + rx->ping_ms;
            for (int i = 0; i < rx->nclients; i++) {
                if (rx->clients[i].ws) rx_send_frame(rx->clients[i].fd, 9, "", 0);
            }
        }
        pthread_mutex_unlock(&rx->mu);
    }
    return NULL;
}

static void rx_init(MockRx *rx, const char *initial_token, int ping_ms)
{
    memset(rx, 0, sizeof *rx);
    pthread_mutex_init(&rx->mu, NULL);
    rx->listen_fd = -1;
    rx->stop_pipe[0] = rx->stop_pipe[1] = -1;
    rx->pairing_idx = -1;
    rx->ping_ms = ping_ms;
    rx->got = cJSON_CreateArray();
    if (initial_token && initial_token[0]) {
        snprintf(rx->tokens[0], sizeof rx->tokens[0], "%s", initial_token);
        rx->ntokens = 1;
    }
}

static int rx_listen(MockRx *rx, int port)
{
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return -1;
    int one = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    struct sockaddr_in sa;
    memset(&sa, 0, sizeof sa);
    sa.sin_family = AF_INET;
    sa.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    sa.sin_port = htons((uint16_t)port);
    if (bind(fd, (struct sockaddr *)&sa, sizeof sa) < 0 || listen(fd, 8) < 0) {
        close(fd);
        return -1;
    }
    socklen_t slen = sizeof sa;
    getsockname(fd, (struct sockaddr *)&sa, &slen);

    if (pipe(rx->stop_pipe) < 0) {
        close(fd);
        return -1;
    }
    fcntl(rx->stop_pipe[0], F_SETFL, O_NONBLOCK);
    rx->listen_fd = fd;
    rx->port = ntohs(sa.sin_port);
    rx->running = 1;
    rx->next_ping_ms = monotonic_ms() + rx->ping_ms;
    pthread_create(&rx->th, NULL, rx_thread, rx);
    return rx->port;
}

static void rx_close(MockRx *rx)
{
    pthread_mutex_lock(&rx->mu);
    int was_running = rx->running;
    rx->running = 0;
    if (rx->stop_pipe[1] >= 0 && write(rx->stop_pipe[1], "x", 1) != 1) printf("the receiver wasn't told to stop\n");
    pthread_mutex_unlock(&rx->mu);

    if (was_running) pthread_join(rx->th, NULL);

    pthread_mutex_lock(&rx->mu);
    while (rx->nclients > 0) rx_drop_client(rx, 0);
    if (rx->listen_fd >= 0) { close(rx->listen_fd); rx->listen_fd = -1; }
    if (rx->stop_pipe[0] >= 0) { close(rx->stop_pipe[0]); rx->stop_pipe[0] = -1; }
    if (rx->stop_pipe[1] >= 0) { close(rx->stop_pipe[1]); rx->stop_pipe[1] = -1; }
    pthread_mutex_unlock(&rx->mu);
}

static void rx_destroy(MockRx *rx)
{
    rx_close(rx);
    cJSON_Delete(rx->got);
    pthread_mutex_destroy(&rx->mu);
}

static int rx_count_sent(MockRx *rx, const char *type)
{
    pthread_mutex_lock(&rx->mu);
    int n = 0;
    const cJSON *m = NULL;
    cJSON_ArrayForEach(m, rx->got) {
        const char *t = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(m, "t"));
        if (t && strcmp(t, type) == 0) n++;
    }
    pthread_mutex_unlock(&rx->mu);
    return n;
}

/* whether the n-th message of a type (0 the first) is exactly want, no more and no less */
static int rx_sent_is(MockRx *rx, const char *type, int n, const char *want)
{
    pthread_mutex_lock(&rx->mu);
    int same = 0;
    const cJSON *m = NULL;
    cJSON_ArrayForEach(m, rx->got) {
        const char *t = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(m, "t"));
        if (!t || strcmp(t, type) != 0 || n--) continue;
        cJSON *w = cJSON_Parse(want);
        same = cJSON_Compare(m, w, 1);
        cJSON_Delete(w);
        break;
    }
    pthread_mutex_unlock(&rx->mu);
    return same;
}

/* ------------------------------------------------------------------ test helpers */

static char g_cfg_dir[256];
static char g_log[264];

/* a line of the log: what follows its time */
static int logged(const char *line)
{
    size_t len = 0;
    char *all = read_file_all(g_log, 1024 * 1024, &len);
    int found = all && strstr(all, line) != NULL;
    free(all);
    return found;
}

static void reset_config(const char *token)
{
    rm_rf(g_cfg_dir);
    mkdir_p(g_cfg_dir, 0755);
    setenv("HOMEPLUS_CONFIG_DIR", g_cfg_dir, 1);
    config_reset_cache();
    cJSON *cfg = cJSON_CreateObject();
    if (token && token[0]) cJSON_AddStringToObject(cfg, "stremioOriginToken", token);
    config_write(cfg);
    cJSON_Delete(cfg);
}

static void set_origin_env(int port, int reach_ms)
{
    char ep[64], rms[32];
    snprintf(ep, sizeof ep, "127.0.0.1:%d", port);
    snprintf(rms, sizeof rms, "%d", reach_ms);
    setenv("HOMEPLUS_STREMIO_ORIGIN", ep, 1);
    setenv("HOMEPLUS_STREMIO_ORIGIN_REACH_MS", rms, 1);
}

static void spin_until(Loop *loop, int *flag, int max_ms)
{
    int64_t end = monotonic_ms() + max_ms;
    while (!*flag && monotonic_ms() < end) {
        loop_step(loop, 20);
    }
}

static void spin_ms(Loop *loop, int ms)
{
    int64_t end = monotonic_ms() + ms;
    while (monotonic_ms() < end) {
        int64_t rem = end - monotonic_ms();
        loop_step(loop, (int)(rem > 20 ? 20 : rem));
    }
}

typedef struct {
    int done;
    char error[64];
} PairRes;

static void on_pair_cb(const char *error, void *ctx)
{
    PairRes *r = ctx;
    r->done = 1;
    snprintf(r->error, sizeof r->error, "%s", error ? error : "");
}

typedef struct {
    int done;
    int paired;
    char error[64];
} CodeRes;

static void on_code_cb(int paired, const char *error, void *ctx)
{
    CodeRes *r = ctx;
    r->done = 1;
    r->paired = paired;
    snprintf(r->error, sizeof r->error, "%s", error ? error : "");
}

typedef struct {
    int done;
    int played;
    int unpaired;
} PlayRes;

static void on_play_cb(int played, int unpaired, void *ctx)
{
    PlayRes *r = ctx;
    r->done = 1;
    r->played = played;
    r->unpaired = unpaired;
}

typedef struct {
    int done;
    int ok;
} BoolRes;

static void on_bool_cb(int ok, void *ctx)
{
    BoolRes *r = ctx;
    r->done = 1;
    r->ok = ok;
}

static const StremioOriginItem EPISODE = {
    .id = "tt0903747",
    .type = "series",
    .name = "Breaking Bad",
    .video_id = "tt0903747:2:5",
    .poster = "https://images.metahub.space/poster/medium/tt0903747/img",
    .background = "https://images.metahub.space/background/large/tt0903747/img",
    .logo = "https://images.metahub.space/logo/medium/tt0903747/img",
    .season = 2,
    .episode = 5,
    .position = 1234.6
};

static const StremioOriginItem MOVIE = {
    .id = "tt0133093",
    .type = "movie",
    .name = "The Matrix",
    .video_id = "tt0133093",
    .season = 0,
    .episode = 0,
    .position = 600.0
};

/* ------------------------------------------------------------------ the 14 cases */

/* 1. code pairs Home+, token kept in config.json, hello sent on same connection */
static void test_01_pair_and_token(void)
{
    tests_run++;
    reset_config(NULL);
    MockRx rx;
    rx_init(&rx, NULL, 0);
    int port = rx_listen(&rx, 0);
    set_origin_env(port, 1500);

    Loop *loop = loop_new();
    StremioOrigin *so = stremio_origin_new(loop);

    StremioOriginStatus st;
    stremio_origin_status(so, &st);
    CHECK(!st.paired && !st.pairing && !st.asking, "initial status all false");

    PairRes pr = {0};
    stremio_origin_pair(so, on_pair_cb, &pr);
    spin_until(loop, &pr.done, 3000);
    CHECK(pr.done && pr.error[0] == '\0', "pair succeeded (err='%s')", pr.error);
    CHECK(rx_count_sent(&rx, "pair") == 1, "sent pair request");
    CHECK(rx_sent_is(&rx, "pair", 0, "{\"t\":\"pair\"}"), "and nothing in it but that");

    stremio_origin_status(so, &st);
    CHECK(st.pairing == 1, "code is up");

    CodeRes cr = {0};
    stremio_origin_code(so, RX_CODE, on_code_cb, &cr);
    spin_until(loop, &cr.done, 3000);
    CHECK(cr.done && cr.paired == 1 && cr.error[0] == '\0', "code paired");

    cJSON *cfg = config_read();
    const char *saved = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(cfg, "stremioOriginToken"));
    pthread_mutex_lock(&rx.mu);
    CHECK(saved && strcmp(saved, rx.tokens[0]) == 0, "token saved to config.json");
    CHECK(rx.phones == 1, "hello authenticated on same connection (phones=%d)", rx.phones);
    CHECK(!rx.saw_unmasked, "all outgoing frames were masked");
    pthread_mutex_unlock(&rx.mu);
    cJSON_Delete(cfg);

    stremio_origin_status(so, &st);
    CHECK(st.paired && !st.pairing && !st.asking, "paired status");
    CHECK(rx_count_sent(&rx, "hello") == 1, "sent 1 hello");
    char hello[96];
    snprintf(hello, sizeof hello, "{\"t\":\"hello\",\"token\":\"%s\"}", rx.tokens[0]);
    CHECK(rx_sent_is(&rx, "hello", 0, hello), "hello says the token, and nothing more");

    stremio_origin_free(so);
    loop_free(loop);
    rx_destroy(&rx);
}

/* 2. wrong code retries; 3 wrong lock pairing & drop code */
static void test_02_wrong_code_and_lock(void)
{
    tests_run++;
    reset_config(NULL);
    MockRx rx;
    rx_init(&rx, NULL, 0);
    int port = rx_listen(&rx, 0);
    set_origin_env(port, 1500);

    Loop *loop = loop_new();
    StremioOrigin *so = stremio_origin_new(loop);

    PairRes pr = {0};
    stremio_origin_pair(so, on_pair_cb, &pr);
    spin_until(loop, &pr.done, 3000);
    CHECK(pr.done && pr.error[0] == '\0', "pair ok");

    CodeRes cr1 = {0};
    stremio_origin_code(so, "0000", on_code_cb, &cr1);
    spin_until(loop, &cr1.done, 3000);
    CHECK(cr1.done && !cr1.paired && strcmp(cr1.error, "wrong") == 0, "1st wrong");

    StremioOriginStatus st;
    stremio_origin_status(so, &st);
    CHECK(st.pairing == 1, "still asking after wrong code");

    CodeRes cr2 = {0};
    stremio_origin_code(so, "1111", on_code_cb, &cr2);
    spin_until(loop, &cr2.done, 3000);
    CHECK(cr2.done && !cr2.paired && strcmp(cr2.error, "wrong") == 0, "2nd wrong");

    CodeRes cr3 = {0};
    stremio_origin_code(so, "2222", on_code_cb, &cr3);
    spin_until(loop, &cr3.done, 3000);
    CHECK(cr3.done && !cr3.paired && strcmp(cr3.error, "locked") == 0, "3rd locks");

    stremio_origin_status(so, &st);
    CHECK(st.pairing == 0, "pairing cleared on lock");

    CodeRes cr4 = {0};
    stremio_origin_code(so, RX_CODE, on_code_cb, &cr4);
    spin_until(loop, &cr4.done, 1000);
    CHECK(cr4.done && strcmp(cr4.error, "expired") == 0, "code expired once locked");

    PairRes pr2 = {0};
    stremio_origin_pair(so, on_pair_cb, &pr2);
    spin_until(loop, &pr2.done, 3000);
    CHECK(pr2.done && strcmp(pr2.error, "locked") == 0, "pair reports locked");

    stremio_origin_free(so);
    loop_free(loop);
    rx_destroy(&rx);
}

/* 3. play from place or start on one persistent connection */
static void test_03_play_persistent_conn(void)
{
    tests_run++;
    const char *tok = "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa";
    reset_config(tok);
    MockRx rx;
    rx_init(&rx, tok, 0);
    int port = rx_listen(&rx, 0);
    set_origin_env(port, 1500);

    Loop *loop = loop_new();
    StremioOrigin *so = stremio_origin_new(loop);

    PlayRes r1 = {0};
    stremio_origin_play(so, &EPISODE, 0, NULL, NULL, on_play_cb, &r1);
    spin_until(loop, &r1.done, 3000);
    CHECK(r1.done && r1.played && !r1.unpaired, "episode played");

    PlayRes r2 = {0};
    stremio_origin_play(so, &MOVIE, 1, NULL, NULL, on_play_cb, &r2);
    spin_until(loop, &r2.done, 3000);
    CHECK(r2.done && r2.played && !r2.unpaired, "movie played from start");

    CHECK(rx_count_sent(&rx, "hello") == 1, "only 1 hello across 2 plays");
    CHECK(rx_count_sent(&rx, "playbest") == 2, "2 playbest messages sent");
    CHECK(rx_sent_is(&rx, "playbest", 0,
                     "{\"t\":\"playbest\",\"title\":\"Breaking Bad\",\"pos\":1234,\"meta\":{\"type\":\"series\","
                     "\"id\":\"tt0903747\",\"vid\":\"tt0903747:2:5\","
                     "\"poster\":\"https://images.metahub.space/poster/medium/tt0903747/img\","
                     "\"background\":\"https://images.metahub.space/background/large/tt0903747/img\","
                     "\"logo\":\"https://images.metahub.space/logo/medium/tt0903747/img\","
                     "\"season\":2,\"episode\":5}}"),
          "the episode as it's asked for, whole");

    pthread_mutex_lock(&rx.mu);
    CHECK(rx.phones == 1, "1 phone connected");
    int pb_idx = 0;
    const cJSON *m = NULL;
    cJSON_ArrayForEach(m, rx.got) {
        const char *t = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(m, "t"));
        if (!t || strcmp(t, "playbest") != 0) continue;
        const cJSON *meta = cJSON_GetObjectItemCaseSensitive(m, "meta");
        if (pb_idx == 0) {
            CHECK((int)cJSON_GetNumberValue(cJSON_GetObjectItemCaseSensitive(m, "pos")) == 1234, "floored pos 1234");
            CHECK(strcmp(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(m, "title")), "Breaking Bad") == 0, "title");
            CHECK(strcmp(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(meta, "vid")), "tt0903747:2:5") == 0, "ep vid");
            CHECK((int)cJSON_GetNumberValue(cJSON_GetObjectItemCaseSensitive(meta, "season")) == 2, "season 2");
            CHECK((int)cJSON_GetNumberValue(cJSON_GetObjectItemCaseSensitive(meta, "episode")) == 5, "episode 5");
        } else if (pb_idx == 1) {
            CHECK((int)cJSON_GetNumberValue(cJSON_GetObjectItemCaseSensitive(m, "pos")) == 0, "fromStart pos 0");
            CHECK(strcmp(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(meta, "vid")), "tt0133093") == 0, "movie vid");
        }
        pb_idx++;
    }
    pthread_mutex_unlock(&rx.mu);

    stremio_origin_free(so);
    loop_free(loop);
    rx_destroy(&rx);
}

typedef struct {
    MockRx *rx;
    int port;
} DelayedListenCtx;

static void on_delayed_listen(Loop *loop, void *ctx)
{
    (void)loop;
    DelayedListenCtx *dl = ctx;
    rx_listen(dl->rx, dl->port);
}

static int flag_wanted(void *ctx)
{
    return *(int *)ctx;
}

static void clear_flag_timer(Loop *loop, void *ctx)
{
    (void)loop;
    *(int *)ctx = 0;
}

/* 4. starting app waited for; stopped when unwanted */
static void test_04_wait_for_app_and_cancel_wanted(void)
{
    tests_run++;
    const char *tok = "bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb";
    reset_config(tok);
    MockRx rx;
    rx_init(&rx, tok, 0);
    int port = rx_listen(&rx, 0);
    rx_close(&rx);
    set_origin_env(port, 3000);

    Loop *loop = loop_new();
    StremioOrigin *so = stremio_origin_new(loop);

    DelayedListenCtx dl = { .rx = &rx, .port = port };
    loop_timer_add(loop, 800, 0, on_delayed_listen, &dl);

    int64_t t0 = monotonic_ms();
    PlayRes r1 = {0};
    stremio_origin_play(so, &MOVIE, 0, NULL, NULL, on_play_cb, &r1);
    spin_until(loop, &r1.done, 4000);
    int64_t elapsed1 = monotonic_ms() - t0;
    CHECK(r1.done && r1.played && !r1.unpaired, "waited and played");
    CHECK(elapsed1 >= 700, "waited for app startup (%lld ms)", (long long)elapsed1);

    rx_close(&rx);
    spin_ms(loop, 80); /* let loop see close */

    int wanted = 1;
    loop_timer_add(loop, 350, 0, clear_flag_timer, &wanted);
    int64_t t1 = monotonic_ms();
    PlayRes r2 = {0};
    stremio_origin_play(so, &MOVIE, 0, flag_wanted, &wanted, on_play_cb, &r2);
    spin_until(loop, &r2.done, 3000);
    int64_t elapsed2 = monotonic_ms() - t1;
    CHECK(r2.done && !r2.played && !r2.unpaired, "stopped when unwanted");
    CHECK(elapsed2 < 1800, "gave up quickly when unwanted (%lld ms)", (long long)elapsed2);

    stremio_origin_free(so);
    loop_free(loop);
    rx_destroy(&rx);
}

/* 5. unknown token forgotten on denied */
static void test_05_denied_token_forgotten(void)
{
    tests_run++;
    const char *tok = "cccccccccccccccccccccccccccccccc";
    reset_config(tok);
    MockRx rx;
    rx_init(&rx, NULL, 0); /* empty token list */
    int port = rx_listen(&rx, 0);
    set_origin_env(port, 1500);

    Loop *loop = loop_new();
    StremioOrigin *so = stremio_origin_new(loop);

    PlayRes r1 = {0};
    stremio_origin_play(so, &MOVIE, 0, NULL, NULL, on_play_cb, &r1);
    spin_until(loop, &r1.done, 3000);
    CHECK(r1.done && !r1.played && r1.unpaired, "denied -> unpaired");

    cJSON *cfg = config_read();
    CHECK(cJSON_GetObjectItemCaseSensitive(cfg, "stremioOriginToken") == NULL, "token deleted from config");
    cJSON_Delete(cfg);

    StremioOriginStatus st;
    stremio_origin_status(so, &st);
    CHECK(!st.paired, "status paired=false");

    PlayRes r2 = {0};
    stremio_origin_play(so, &MOVIE, 0, NULL, NULL, on_play_cb, &r2);
    spin_until(loop, &r2.done, 1000);
    CHECK(r2.done && !r2.played && r2.unpaired, "unpaired returns immediately without trying");
    CHECK(rx_count_sent(&rx, "hello") == 1, "still only 1 hello sent");

    stremio_origin_free(so);
    loop_free(loop);
    rx_destroy(&rx);
}

/* 6. pings answered with pongs, reconnect after app closes & reopens */
static void test_06_pings_and_reconnect(void)
{
    tests_run++;
    const char *tok = "dddddddddddddddddddddddddddddddd";
    reset_config(tok);
    MockRx rx;
    rx_init(&rx, tok, 80);
    int port = rx_listen(&rx, 0);
    set_origin_env(port, 1500);

    Loop *loop = loop_new();
    StremioOrigin *so = stremio_origin_new(loop);

    PlayRes r1 = {0};
    stremio_origin_play(so, &MOVIE, 0, NULL, NULL, on_play_cb, &r1);
    spin_until(loop, &r1.done, 3000);
    CHECK(r1.done && r1.played, "first play ok");

    int64_t end = monotonic_ms() + 1500;
    while (monotonic_ms() < end) {
        loop_step(loop, 20);
        pthread_mutex_lock(&rx.mu);
        int pongs = rx.pongs;
        pthread_mutex_unlock(&rx.mu);
        if (pongs >= 2) break;
    }
    pthread_mutex_lock(&rx.mu);
    CHECK(rx.pongs >= 2, "answered >=2 pings with pongs (got %d)", rx.pongs);
    pthread_mutex_unlock(&rx.mu);

    rx_close(&rx);
    spin_ms(loop, 100);
    CHECK(rx_listen(&rx, port) == port, "receiver reopened on same port");

    PlayRes r2 = {0};
    stremio_origin_play(so, &EPISODE, 0, NULL, NULL, on_play_cb, &r2);
    spin_until(loop, &r2.done, 3000);
    CHECK(r2.done && r2.played, "reconnected and played");
    CHECK(rx_count_sent(&rx, "hello") == 2, "sent hello on new connection");

    stremio_origin_free(so);
    loop_free(loop);
    rx_destroy(&rx);
}

/* 7. cancel closes pairing connection and clears code; forget clears state */
static void test_07_cancel_and_forget(void)
{
    tests_run++;
    reset_config(NULL);
    MockRx rx;
    rx_init(&rx, NULL, 0);
    int port = rx_listen(&rx, 0);
    set_origin_env(port, 1500);

    Loop *loop = loop_new();
    StremioOrigin *so = stremio_origin_new(loop);

    PairRes pr = {0};
    stremio_origin_pair(so, on_pair_cb, &pr);
    spin_until(loop, &pr.done, 3000);
    CHECK(pr.done && pr.error[0] == '\0', "pair ok");

    pthread_mutex_lock(&rx.mu);
    CHECK(rx.pairing_idx >= 0, "receiver is showing code");
    pthread_mutex_unlock(&rx.mu);

    stremio_origin_cancel(so);

    int64_t end = monotonic_ms() + 1500;
    while (monotonic_ms() < end) {
        loop_step(loop, 20);
        pthread_mutex_lock(&rx.mu);
        int p = rx.pairing_idx;
        pthread_mutex_unlock(&rx.mu);
        if (p < 0) break;
    }
    pthread_mutex_lock(&rx.mu);
    CHECK(rx.pairing_idx < 0, "code left receiver screen");
    pthread_mutex_unlock(&rx.mu);

    CodeRes cr = {0};
    stremio_origin_code(so, RX_CODE, on_code_cb, &cr);
    spin_until(loop, &cr.done, 1000);
    CHECK(cr.done && strcmp(cr.error, "expired") == 0, "code expired after cancel");

    stremio_origin_forget(so, "a test");
    StremioOriginStatus st;
    stremio_origin_status(so, &st);
    CHECK(!st.paired, "unpaired after forget");

    stremio_origin_free(so);
    loop_free(loop);
    rx_destroy(&rx);
}

/* 8. cancel while app still starting asks receiver for nothing */
static void test_08_cancel_while_starting(void)
{
    tests_run++;
    reset_config(NULL);
    MockRx rx;
    rx_init(&rx, NULL, 0);
    int port = rx_listen(&rx, 0);
    rx_close(&rx);
    set_origin_env(port, 3000);

    Loop *loop = loop_new();
    StremioOrigin *so = stremio_origin_new(loop);

    PairRes pr = {0};
    stremio_origin_pair(so, on_pair_cb, &pr);
    spin_ms(loop, 150);

    StremioOriginStatus st;
    stremio_origin_status(so, &st);
    CHECK(st.asking == 1, "asking=true while connecting");

    stremio_origin_cancel(so);
    stremio_origin_status(so, &st);
    CHECK(st.asking == 0, "asking=false after cancel");

    rx_listen(&rx, port);
    spin_until(loop, &pr.done, 2000);
    CHECK(pr.done && strcmp(pr.error, "cancelled") == 0, "pair returned cancelled (got '%s')", pr.error);

    spin_ms(loop, 250);
    pthread_mutex_lock(&rx.mu);
    CHECK(cJSON_GetArraySize(rx.got) == 0, "receiver got no messages");
    pthread_mutex_unlock(&rx.mu);

    stremio_origin_free(so);
    loop_free(loop);
    rx_destroy(&rx);
}

/* 9. no receiver running -> pair returns unreachable */
static void test_09_unreachable_pair(void)
{
    tests_run++;
    reset_config(NULL);
    MockRx rx;
    rx_init(&rx, NULL, 0);
    int port = rx_listen(&rx, 0);
    rx_close(&rx);
    set_origin_env(port, 400);

    Loop *loop = loop_new();
    StremioOrigin *so = stremio_origin_new(loop);

    PairRes pr = {0};
    stremio_origin_pair(so, on_pair_cb, &pr);
    spin_until(loop, &pr.done, 3000);
    CHECK(pr.done && strcmp(pr.error, "unreachable") == 0, "unreachable (got '%s')", pr.error);

    StremioOriginStatus st;
    stremio_origin_status(so, &st);
    CHECK(!st.asking, "asking=false after unreachable");

    stremio_origin_free(so);
    loop_free(loop);
    rx_destroy(&rx);
}

/* 10. title launch link formatting & validation */
static void test_10_title_links(void)
{
    tests_run++;
    char buf[512];

    CHECK(stremio_origin_link("series", "tt0903747", "tt0903747:2:5", buf, sizeof buf) == 0 &&
          strcmp(buf, "stremio:///detail/series/tt0903747/tt0903747:2:5") == 0, "episode link");

    CHECK(stremio_origin_link("movie", "tt0133093", "tt0133093", buf, sizeof buf) == 0 &&
          strcmp(buf, "stremio:///detail/movie/tt0133093") == 0, "movie omits identical vid");

    CHECK(stremio_origin_link("series", "tt0903747", "tt0903747", buf, sizeof buf) == 0 &&
          strcmp(buf, "stremio:///detail/series/tt0903747") == 0, "series without episode");

    CHECK(stremio_origin_link("series", "kitsu:42189", "kitsu:42189:1", buf, sizeof buf) == 0 &&
          strcmp(buf, "stremio:///detail/series/kitsu:42189/kitsu:42189:1") == 0, "no %%-escapes");

    CHECK(stremio_origin_link(NULL, "tt0133093", NULL, buf, sizeof buf) == 0 &&
          strcmp(buf, "stremio:///detail/movie/tt0133093") == 0, "default type movie");

    CHECK(stremio_origin_link("movie", "a/b", "a/b", buf, sizeof buf) < 0, "slash in id rejected");
    CHECK(stremio_origin_link("series", "tt1", "tt1:1/2", buf, sizeof buf) < 0, "slash in vid rejected");
    CHECK(stremio_origin_link("movie", "", NULL, buf, sizeof buf) < 0, "empty id rejected");

    char id375[376], id376[377];
    memset(id375, 'x', 375); id375[375] = '\0';
    memset(id376, 'x', 376); id376[376] = '\0';
    CHECK(stremio_origin_link("movie", id375, NULL, buf, sizeof buf) == 0 &&
          strlen(buf) == 399, "length 399 accepted");
    CHECK(stremio_origin_link("movie", id376, NULL, buf, sizeof buf) < 0, "length 400 rejected");

    /* the length is JavaScript's, in UTF-16 units, not bytes */
    static char wide[1600], id[800];
    id[0] = '\0';
    for (int i = 0; i < 375; i++) strcat(id, "\xc3\xa9");
    CHECK(stremio_origin_link("movie", id, NULL, wide, sizeof wide) == 0 && strlen(wide) == 24 + 750,
          "375 two-byte characters accepted");
    strcat(id, "\xc3\xa9");
    CHECK(stremio_origin_link("movie", id, NULL, wide, sizeof wide) < 0, "376 rejected");
    id[0] = '\0';
    for (int i = 0; i < 187; i++) strcat(id, "\xf0\x9d\x95\x8f");
    CHECK(stremio_origin_link("movie", id, NULL, wide, sizeof wide) == 0, "398 units accepted");
    strcat(id, "\xf0\x9d\x95\x8f");
    CHECK(stremio_origin_link("movie", id, NULL, wide, sizeof wide) < 0, "400 units rejected");
}

static LunaCallId refused_call(const char *uri, const char *params, int timeout_ms,
                               LunaCallCb cb, void *ctx, void *hook_ctx)
{
    (void)uri; (void)params; (void)timeout_ms; (void)cb; (void)ctx; (void)hook_ctx;
    return 0;
}

/* 11. takesLinks version check via getAppInfo */
typedef struct {
    const char *version;
    const char *folder;
    int fail;
} AppInfoMock;

static LunaCallId fake_appinfo_call(const char *uri, const char *params, int timeout_ms,
                                    LunaCallCb cb, void *ctx, void *hook_ctx)
{
    (void)timeout_ms;
    AppInfoMock *m = hook_ctx;
    cJSON *r = cJSON_CreateObject();
    cJSON *p = cJSON_Parse(params ? params : "{}");
    const char *id = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(p, "id"));
    if (!m->fail && uri && strstr(uri, "/getAppInfo") && id && strcmp(id, STREMIO_ORIGIN_APP) == 0) {
        cJSON_AddTrueToObject(r, "returnValue");
        cJSON *info = cJSON_AddObjectToObject(r, "appInfo");
        cJSON_AddStringToObject(info, "id", id);
        if (m->version) cJSON_AddStringToObject(info, "version", m->version);
        if (m->folder) cJSON_AddStringToObject(info, "folderPath", m->folder);
    } else {
        cJSON_AddFalseToObject(r, "returnValue");
        cJSON_AddStringToObject(r, "errorText", "no such app");
    }
    cJSON_Delete(p);
    if (cb) cb(r, ctx);
    cJSON_Delete(r);
    return 1;
}

static void test_11_takes_links_versions(void)
{
    tests_run++;
    Loop *loop = loop_new();
    StremioOrigin *so = stremio_origin_new(loop);

    const struct { const char *ver; int want; } cases[] = {
        { "1.2.0", 1 }, { "1.2.1", 1 }, { "1.10.0", 1 }, { "2.0.0", 1 },
        { "1.1.1", 0 }, { "0.9.0", 0 }, { "", 1 }
    };
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        AppInfoMock m = { .version = cases[i].ver };
        LunaTestHooks h = { .call = fake_appinfo_call, .hook_ctx = &m };
        luna_set_test_hooks(&h);
        BoolRes br = {0};
        stremio_origin_takes_links(so, on_bool_cb, &br);
        CHECK(br.done && br.ok == cases[i].want, "version '%s' -> %d (want %d)",
              cases[i].ver, br.ok, cases[i].want);
    }

    AppInfoMock fail_m = { .fail = 1 };
    LunaTestHooks hf = { .call = fake_appinfo_call, .hook_ctx = &fail_m };
    luna_set_test_hooks(&hf);
    BoolRes brf = {0};
    stremio_origin_takes_links(so, on_bool_cb, &brf);
    CHECK(brf.done && brf.ok == 1, "failed getAppInfo defaults to takesLinks=1");

    /* a call that can't be made is a failed answer */
    LunaTestHooks hr = { .call = refused_call };
    luna_set_test_hooks(&hr);
    BoolRes brr = {0};
    stremio_origin_takes_links(so, on_bool_cb, &brr);
    CHECK(brr.done && brr.ok == 1, "getAppInfo that can't be asked: takesLinks=1");
    BoolRes brc = {0};
    stremio_origin_closed(so, NULL, NULL, on_bool_cb, &brc);
    CHECK(brc.done && brc.ok == 1, "running that can't be asked: as if not running");

    luna_set_test_hooks(NULL);
    stremio_origin_free(so);
    loop_free(loop);
}

/* 12. version on disk in <folderPath>/appinfo.json overrides getAppInfo version */
static void test_12_takes_links_disk_version(void)
{
    tests_run++;
    char tmpl[] = "/tmp/homeplus-so-disk-XXXXXX";
    char *folder = mkdtemp(tmpl);
    CHECK(folder != NULL, "mkdtemp");
    if (!folder) return;

    char appinfo[512], gone[512];
    snprintf(appinfo, sizeof appinfo, "%s/appinfo.json", folder);
    snprintf(gone, sizeof gone, "%s/gone", folder);

    Loop *loop = loop_new();
    StremioOrigin *so = stremio_origin_new(loop);

    const char *j1 = "{\"id\":\"tv.stremioorigin.app\",\"version\":\"1.2.1\"}";
    write_file_atomic(appinfo, j1, strlen(j1), 0644);
    AppInfoMock m = { .version = "1.1.1", .folder = folder };
    LunaTestHooks h = { .call = fake_appinfo_call, .hook_ctx = &m };
    luna_set_test_hooks(&h);
    BoolRes br = {0};
    stremio_origin_takes_links(so, on_bool_cb, &br);
    CHECK(br.done && br.ok == 1, "disk 1.2.1 overrides webOS 1.1.1");

    const char *j2 = "{\"id\":\"tv.stremioorigin.app\",\"version\":\"1.1.1\"}";
    write_file_atomic(appinfo, j2, strlen(j2), 0644);
    m.version = "1.2.0";
    memset(&br, 0, sizeof br);
    stremio_origin_takes_links(so, on_bool_cb, &br);
    CHECK(br.done && br.ok == 0, "disk 1.1.1 overrides webOS 1.2.0");

    const char *j3 = "{\"id\":\"tv.stremioorigin.app\"}";
    write_file_atomic(appinfo, j3, strlen(j3), 0644);
    m.version = "1.1.1";
    memset(&br, 0, sizeof br);
    stremio_origin_takes_links(so, on_bool_cb, &br);
    CHECK(br.done && br.ok == 0, "disk missing version falls back to webOS 1.1.1");

    const char *j4 = "{ not json";
    write_file_atomic(appinfo, j4, strlen(j4), 0644);
    memset(&br, 0, sizeof br);
    stremio_origin_takes_links(so, on_bool_cb, &br);
    CHECK(br.done && br.ok == 0, "disk invalid JSON falls back to webOS 1.1.1");

    m.version = "1.2.0";
    m.folder = gone;
    memset(&br, 0, sizeof br);
    stremio_origin_takes_links(so, on_bool_cb, &br);
    CHECK(br.done && br.ok == 1, "missing folder falls back to webOS 1.2.0");

    luna_set_test_hooks(NULL);
    stremio_origin_free(so);
    loop_free(loop);
    rm_rf(folder);
}

/* 13 & 14. closed(): not running, closes & polls until gone, timeout fallback, wanted() cancel */
typedef struct {
    int has_origin;
    int has_netflix;
    int polls_before_quit; /* <0 means never quits */
    int closing;
    int polls;
    int fail_all;
    char methods[32][32];
    int nmethods;
    char closed_id[64];
    int closed_keys;
} AppMgrMock;

static LunaCallId fake_appmgr_call(const char *uri, const char *params, int timeout_ms,
                                   LunaCallCb cb, void *ctx, void *hook_ctx)
{
    (void)timeout_ms;
    AppMgrMock *am = hook_ctx;
    const char *slash = uri ? strrchr(uri, '/') : NULL;
    const char *method = slash ? slash + 1 : "";
    if (am->nmethods < 32) {
        snprintf(am->methods[am->nmethods++], 32, "%s", method);
    }

    cJSON *r = cJSON_CreateObject();
    if (am->fail_all) {
        cJSON_AddFalseToObject(r, "returnValue");
    } else if (strcmp(method, "running") == 0) {
        if (am->closing && am->polls_before_quit >= 0 && am->polls++ == am->polls_before_quit) {
            am->has_origin = 0;
        }
        cJSON_AddTrueToObject(r, "returnValue");
        cJSON *arr = cJSON_AddArrayToObject(r, "running");
        if (am->has_origin) {
            cJSON *o = cJSON_CreateObject();
            cJSON_AddStringToObject(o, "id", STREMIO_ORIGIN_APP);
            cJSON_AddItemToArray(arr, o);
        }
        if (am->has_netflix) {
            cJSON *o = cJSON_CreateObject();
            cJSON_AddStringToObject(o, "id", "netflix");
            cJSON_AddItemToArray(arr, o);
        }
    } else if (strcmp(method, "closeByAppId") == 0) {
        cJSON *p = cJSON_Parse(params ? params : "{}");
        const char *id = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(p, "id"));
        snprintf(am->closed_id, sizeof am->closed_id, "%s", id ? id : "");
        am->closed_keys = cJSON_GetArraySize(p);
        cJSON_Delete(p);
        am->closing = 1;
        cJSON_AddTrueToObject(r, "returnValue");
    } else {
        cJSON_AddFalseToObject(r, "returnValue");
    }

    if (cb) cb(r, ctx);
    cJSON_Delete(r);
    return 1;
}

static void test_13_closed_closes_and_polls(void)
{
    tests_run++;
    Loop *loop = loop_new();
    StremioOrigin *so = stremio_origin_new(loop);

    /* Not running -> nothing closed */
    AppMgrMock idle = { .has_origin = 0, .has_netflix = 1 };
    LunaTestHooks h1 = { .call = fake_appmgr_call, .hook_ctx = &idle };
    luna_set_test_hooks(&h1);
    BoolRes br1 = {0};
    stremio_origin_closed(so, NULL, NULL, on_bool_cb, &br1);
    CHECK(br1.done && br1.ok == 1, "not running returns true");
    CHECK(idle.nmethods == 1 && strcmp(idle.methods[0], "running") == 0, "only running called");

    /* Failed luna -> as if not running */
    AppMgrMock fail = { .fail_all = 1 };
    LunaTestHooks h2 = { .call = fake_appmgr_call, .hook_ctx = &fail };
    luna_set_test_hooks(&h2);
    BoolRes br2 = {0};
    stremio_origin_closed(so, NULL, NULL, on_bool_cb, &br2);
    CHECK(br2.done && br2.ok == 1, "failed luna returns true");

    /* Running -> closeByAppId, then poll until stopped (polls_before_quit = 1) */
    AppMgrMock am = { .has_origin = 1, .has_netflix = 1, .polls_before_quit = 1 };
    LunaTestHooks h3 = { .call = fake_appmgr_call, .hook_ctx = &am };
    luna_set_test_hooks(&h3);
    BoolRes br3 = {0};
    stremio_origin_closed(so, NULL, NULL, on_bool_cb, &br3);
    spin_until(loop, &br3.done, 2000);
    CHECK(br3.done && br3.ok == 1, "closed returns true once stopped");
    CHECK(logged(" stremio origin: closing it, to open it with the title (it reads one only as it starts)\n"),
          "said it closes it");
    CHECK(strcmp(am.closed_id, STREMIO_ORIGIN_APP) == 0 && am.closed_keys == 1, "closed tv.stremioorigin.app, only it");
    CHECK(am.nmethods == 4 &&
          strcmp(am.methods[0], "running") == 0 &&
          strcmp(am.methods[1], "closeByAppId") == 0 &&
          strcmp(am.methods[2], "running") == 0 &&
          strcmp(am.methods[3], "running") == 0,
          "exact sequence running, closeByAppId, running, running (got %d)", am.nmethods);

    luna_set_test_hooks(NULL);
    stremio_origin_free(so);
    loop_free(loop);
}

static void test_14_closed_timeout_and_cancel(void)
{
    tests_run++;
    setenv("HOMEPLUS_STREMIO_ORIGIN_CLOSE_MS", "400", 1);

    Loop *loop = loop_new();
    StremioOrigin *so = stremio_origin_new(loop);

    /* Never quits -> proceeds after CLOSE_MS */
    AppMgrMock stuck = { .has_origin = 1, .polls_before_quit = -1 };
    LunaTestHooks h1 = { .call = fake_appmgr_call, .hook_ctx = &stuck };
    luna_set_test_hooks(&h1);
    int64_t t0 = monotonic_ms();
    BoolRes br1 = {0};
    stremio_origin_closed(so, NULL, NULL, on_bool_cb, &br1);
    spin_until(loop, &br1.done, 2000);
    int64_t el = monotonic_ms() - t0;
    CHECK(br1.done && br1.ok == 1, "stuck app still proceeds after timeout");
    CHECK(el >= 400, "waited >= CLOSE_MS (%lld ms)", (long long)el);
    CHECK(logged(" stremio origin: still running 400 ms after it was closed\n"), "said it's still running");

    /* Another OK flips wanted=0 -> stops polling and returns 0 */
    AppMgrMock other = { .has_origin = 1, .polls_before_quit = -1 };
    LunaTestHooks h2 = { .call = fake_appmgr_call, .hook_ctx = &other };
    luna_set_test_hooks(&h2);
    int wanted = 1;
    loop_timer_add(loop, 80, 0, clear_flag_timer, &wanted);
    BoolRes br2 = {0};
    stremio_origin_closed(so, flag_wanted, &wanted, on_bool_cb, &br2);
    spin_until(loop, &br2.done, 2000);
    CHECK(br2.done && br2.ok == 0, "returns false when unwanted");
    int calls_at_stop = other.nmethods;
    spin_ms(loop, 250);
    CHECK(other.nmethods == calls_at_stop, "no further Luna calls after stop");

    unsetenv("HOMEPLUS_STREMIO_ORIGIN_CLOSE_MS");
    luna_set_test_hooks(NULL);
    stremio_origin_free(so);
    loop_free(loop);
}

/* 15. pairing again over the connection already paired: the hello after the code answers at once */
static void test_15_pair_again_on_live_link(void)
{
    tests_run++;
    reset_config(NULL);
    MockRx rx;
    rx_init(&rx, NULL, 0);
    int port = rx_listen(&rx, 0);
    set_origin_env(port, 1500);

    Loop *loop = loop_new();
    StremioOrigin *so = stremio_origin_new(loop);

    for (int round = 0; round < 2; round++) {
        PairRes pr = {0};
        stremio_origin_pair(so, on_pair_cb, &pr);
        spin_until(loop, &pr.done, 3000);
        CHECK(pr.done && pr.error[0] == '\0', "pair %d (err='%s')", round, pr.error);
        CodeRes cr = {0};
        stremio_origin_code(so, RX_CODE, on_code_cb, &cr);
        spin_until(loop, &cr.done, 3000);
        CHECK(cr.done && cr.paired == 1, "code %d", round);
    }
    CHECK(rx_count_sent(&rx, "hello") == 1, "one hello for the connection");

    /* and a play not wanted by the time it has the connection is answered once, with nothing sent */
    int wanted = 0;
    PlayRes r = {0};
    stremio_origin_play(so, &MOVIE, 0, flag_wanted, &wanted, on_play_cb, &r);
    CHECK(r.done && !r.played && !r.unpaired, "not wanted");
    spin_ms(loop, 50);
    CHECK(rx_count_sent(&rx, "playbest") == 0, "nothing sent");

    stremio_origin_free(so);
    loop_free(loop);
    rx_destroy(&rx);
}

/* 16. a message that came with "ready" isn't the answer to the playbest sent because of it */
static void test_16_messages_in_one_read(void)
{
    tests_run++;
    const char *tok = "eeeeeeeeeeeeeeeeeeeeeeeeeeeeeeee";
    reset_config(tok);
    MockRx rx;
    rx_init(&rx, tok, 0);
    rx.glued_id = "tt0133093";
    int port = rx_listen(&rx, 0);
    set_origin_env(port, 1500);

    Loop *loop = loop_new();
    StremioOrigin *so = stremio_origin_new(loop);

    PlayRes r = {0};
    stremio_origin_play(so, &MOVIE, 0, NULL, NULL, on_play_cb, &r);
    spin_until(loop, &r.done, 3000);
    CHECK(r.done && r.played, "played");
    CHECK(logged(" stremio origin: play tt0133093 choosing\n"), "answered by what came after it");

    stremio_origin_free(so);
    loop_free(loop);
    rx_destroy(&rx);
}

/* 17. the app hanging up at each step */
static void test_17_hang_ups(void)
{
    tests_run++;
    const char *tok = "ffffffffffffffffffffffffffffffff";
    const char *steps[] = { "hello", "playbest" };
    for (int i = 0; i < 2; i++) {
        reset_config(tok);
        MockRx rx;
        rx_init(&rx, tok, 0);
        rx.hang_up_on = steps[i];
        int port = rx_listen(&rx, 0);
        set_origin_env(port, 1500);
        Loop *loop = loop_new();
        StremioOrigin *so = stremio_origin_new(loop);

        PlayRes r = {0};
        stremio_origin_play(so, &MOVIE, 0, NULL, NULL, on_play_cb, &r);
        spin_until(loop, &r.done, 3000);
        CHECK(r.done && !r.played && !r.unpaired, "hung up on %s: not played", steps[i]);
        StremioOriginStatus st;
        stremio_origin_status(so, &st);
        CHECK(st.paired, "still paired");

        stremio_origin_free(so);
        loop_free(loop);
        rx_destroy(&rx);
    }
    CHECK(logged(" stremio origin: play tt0133093 no answer\n"), "no answer to the playbest");

    reset_config(NULL);
    const struct { const char *step; const char *pair_error; const char *code_error; } cases[] = {
        { "pair", "cancelled", "expired" }, { "code", "", "expired" }
    };
    for (int i = 0; i < 2; i++) {
        MockRx rx;
        rx_init(&rx, NULL, 0);
        rx.hang_up_on = cases[i].step;
        int port = rx_listen(&rx, 0);
        set_origin_env(port, 1500);
        Loop *loop = loop_new();
        StremioOrigin *so = stremio_origin_new(loop);

        PairRes pr = {0};
        stremio_origin_pair(so, on_pair_cb, &pr);
        spin_until(loop, &pr.done, 3000);
        CHECK(pr.done && strcmp(pr.error, cases[i].pair_error) == 0, "hung up on %s: pair '%s'",
              cases[i].step, pr.error);
        CodeRes cr = {0};
        stremio_origin_code(so, RX_CODE, on_code_cb, &cr);
        spin_until(loop, &cr.done, 3000);
        CHECK(cr.done && !cr.paired && strcmp(cr.error, cases[i].code_error) == 0, "code '%s'", cr.error);

        stremio_origin_free(so);
        loop_free(loop);
        rx_destroy(&rx);
    }
}

/* 18. frames: one too long ends the connection, a close frame is echoed with its status, bytes one at a
 * time are waited for */
static void test_18_frames(void)
{
    tests_run++;
    const char *tok = "abababababababababababababababab";
    for (int i = 0; i < 2; i++) {
        reset_config(tok);
        MockRx rx;
        rx_init(&rx, tok, 0);
        rx.long_frame = i == 0;
        rx.close_frame = i == 1;
        int port = rx_listen(&rx, 0);
        set_origin_env(port, 1500);
        Loop *loop = loop_new();
        StremioOrigin *so = stremio_origin_new(loop);

        int64_t t0 = monotonic_ms();
        PlayRes r = {0};
        stremio_origin_play(so, &MOVIE, 0, NULL, NULL, on_play_cb, &r);
        spin_until(loop, &r.done, 3000);
        CHECK(r.done && !r.played, "not played");
        CHECK(monotonic_ms() - t0 < 2000, "at once, not after its wait");
        spin_ms(loop, 100);
        pthread_mutex_lock(&rx.mu);
        CHECK(rx.nclients == 0, "connection closed");
        if (i == 1) CHECK(rx.close_echoes == 1 && rx.close_echo_len == 2, "close echoed with the status");
        pthread_mutex_unlock(&rx.mu);

        stremio_origin_free(so);
        loop_free(loop);
        rx_destroy(&rx);
    }

    reset_config(NULL);
    MockRx rx;
    rx_init(&rx, NULL, 0);
    int port = rx_listen(&rx, 0);
    set_origin_env(port, 1500);
    Loop *loop = loop_new();
    StremioOrigin *so = stremio_origin_new(loop);
    g_dribble = 1;
    PairRes pr = {0};
    stremio_origin_pair(so, on_pair_cb, &pr);
    spin_until(loop, &pr.done, 4000);
    CHECK(pr.done && pr.error[0] == '\0', "paired up, a byte at a time (err='%s')", pr.error);
    CodeRes cr = {0};
    stremio_origin_code(so, RX_CODE, on_code_cb, &cr);
    spin_until(loop, &cr.done, 4000);
    CHECK(cr.done && cr.paired, "code, a byte at a time");
    g_dribble = 0;
    stremio_origin_free(so);
    loop_free(loop);
    rx_destroy(&rx);
}

static int64_t g_skew;
static int64_t skewed_clock(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000 + g_skew;
}

/* 19. the time limits: an upgrade that never comes is left after 3 s, a code is good for two minutes */
static void test_19_time_limits(void)
{
    tests_run++;
    reset_config(NULL);
    MockRx rx;
    rx_init(&rx, NULL, 0);
    rx.mute = 1;
    int port = rx_listen(&rx, 0);
    set_origin_env(port, 500);
    Loop *loop = loop_new();
    StremioOrigin *so = stremio_origin_new(loop);

    int64_t t0 = monotonic_ms();
    PairRes pr = {0};
    stremio_origin_pair(so, on_pair_cb, &pr);
    spin_until(loop, &pr.done, 6000);
    int64_t el = monotonic_ms() - t0;
    CHECK(pr.done && strcmp(pr.error, "unreachable") == 0, "unreachable (got '%s')", pr.error);
    CHECK(el >= 2900 && el < 4500, "after the upgrade's 3 s (%lld ms)", (long long)el);

    pthread_mutex_lock(&rx.mu);
    rx.mute = 0;
    pthread_mutex_unlock(&rx.mu);
    PairRes pr2 = {0};
    stremio_origin_pair(so, on_pair_cb, &pr2);
    spin_until(loop, &pr2.done, 3000);
    CHECK(pr2.done && pr2.error[0] == '\0', "pair ok");

    g_skew = 121000;
    util_set_clock_fn(skewed_clock);
    StremioOriginStatus st;
    stremio_origin_status(so, &st);
    CHECK(!st.pairing, "no code after two minutes");
    CodeRes cr = {0};
    stremio_origin_code(so, RX_CODE, on_code_cb, &cr);
    CHECK(cr.done && strcmp(cr.error, "expired") == 0, "expired (got '%s')", cr.error);
    spin_ms(loop, 50);
    CHECK(rx_count_sent(&rx, "pair") == 1, "the code isn't sent");
    util_set_clock_fn(NULL);
    g_skew = 0;

    stremio_origin_free(so);
    loop_free(loop);
    rx_destroy(&rx);
}

/* 20. config.json can't be written: the code's sheet says so, and Home+ isn't paired; nor is it unpaired */
static void test_20_not_saved(void)
{
    tests_run++;
    reset_config(NULL);
    MockRx rx;
    rx_init(&rx, NULL, 0);
    int port = rx_listen(&rx, 0);
    set_origin_env(port, 1500);
    char in_the_way[400]; /* a folder with its temporary file's name */
    snprintf(in_the_way, sizeof in_the_way, "%s/config.json.%ld.tmp", g_cfg_dir, (long)getpid());

    Loop *loop = loop_new();
    StremioOrigin *so = stremio_origin_new(loop);
    StremioOriginStatus st;
    for (int locked = 1; locked >= 0; locked--) {
        if (locked) mkdir_p(in_the_way, 0755);
        else rm_rf(in_the_way);
        PairRes pr = {0};
        stremio_origin_pair(so, on_pair_cb, &pr);
        spin_until(loop, &pr.done, 3000);
        CHECK(pr.done && !pr.error[0], "a code is up");
        CodeRes cr = {0};
        stremio_origin_code(so, RX_CODE, on_code_cb, &cr);
        spin_until(loop, &cr.done, 3000);
        CHECK(cr.done && cr.paired == !locked && !strcmp(cr.error, locked ? CONFIG_NOT_WRITTEN : ""),
              "locked %d: paired %d, '%s'", locked, cr.paired, cr.error);
        stremio_origin_status(so, &st);
        CHECK(st.paired == !locked, "locked %d: paired: %d", locked, st.paired);
    }
    mkdir_p(in_the_way, 0755);
    CHECK(stremio_origin_forget(so, "a test") == -1, "not forgotten");
    stremio_origin_status(so, &st);
    CHECK(st.paired, "still paired");
    rm_rf(in_the_way);
    CHECK(stremio_origin_forget(so, "a test") == 0, "forgotten once it can be written");

    stremio_origin_free(so);
    loop_free(loop);
    rx_destroy(&rx);
}

/* 21. pings it reads no answers to: those that don't fit aren't kept, and the connection goes on */
static void test_21_ping_flood(void)
{
    tests_run++;
    enum { PINGS = 300 }; /* (19 MB: more than the sockets' own buffers take) */
    const char *tok = "abababababababababababababababab";
    reset_config(tok);
    MockRx rx;
    rx_init(&rx, tok, 0);
    rx.flood = PINGS;
    int port = rx_listen(&rx, 0);
    int small = 65536;
    setsockopt(rx.listen_fd, SOL_SOCKET, SO_RCVBUF, &small, sizeof small);
    set_origin_env(port, 10000);
    Loop *loop = loop_new();
    StremioOrigin *so = stremio_origin_new(loop);

    PlayRes r = {0};
    stremio_origin_play(so, &MOVIE, 0, NULL, NULL, on_play_cb, &r);
    spin_until(loop, &r.done, 20000);
    CHECK(r.done && r.played, "played after the pings");
    /* the answers went out after "playbest", so the receiver may still be reading them: they're counted once it's
     * done (no more for 200 ms) */
    int pongs = 0;
    for (int i = 0, same = 0; i < 500 && same < 10; i++) {
        spin_ms(loop, 20);
        pthread_mutex_lock(&rx.mu);
        same = rx.pongs > 0 && rx.pongs == pongs ? same + 1 : 0;
        pongs = rx.pongs;
        pthread_mutex_unlock(&rx.mu);
    }
    CHECK(pongs > 0 && pongs < PINGS, "%d of %d pings answered", pongs, PINGS);

    stremio_origin_free(so);
    loop_free(loop);
    rx_destroy(&rx);
}

int main(void)
{
    char tmpl[] = "/tmp/homeplus-so-cfg-XXXXXX";
    char *dir = mkdtemp(tmpl);
    if (!dir) {
        perror("mkdtemp");
        return 1;
    }
    snprintf(g_cfg_dir, sizeof g_cfg_dir, "%s", dir);
    snprintf(g_log, sizeof g_log, "%s.log", dir);
    log_init(g_log);

    test_01_pair_and_token();
    test_02_wrong_code_and_lock();
    test_03_play_persistent_conn();
    test_04_wait_for_app_and_cancel_wanted();
    test_05_denied_token_forgotten();
    test_06_pings_and_reconnect();
    test_07_cancel_and_forget();
    test_08_cancel_while_starting();
    test_09_unreachable_pair();
    test_10_title_links();
    test_11_takes_links_versions();
    test_12_takes_links_disk_version();
    test_13_closed_closes_and_polls();
    test_14_closed_timeout_and_cancel();
    test_15_pair_again_on_live_link();
    test_16_messages_in_one_read();
    test_17_hang_ups();
    test_18_frames();
    test_19_time_limits();
    test_20_not_saved();
    test_21_ping_flood();

    rm_rf(g_cfg_dir);
    unlink(g_log);
    char before[300];
    snprintf(before, sizeof before, "%s.1", g_log);
    unlink(before);

    printf("stremio_origin_test: %d tests, %d failures\n", tests_run, failures);
    return failures ? 1 : 0;
}

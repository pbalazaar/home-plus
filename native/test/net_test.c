/* Home+ native: net.c against a stand-in service. An action gets through while pictures hang, and a picture
 * while answers do; the request for events is held as long as the service holds it; pictures dropped on their
 * way hang up; answers and pictures fail at their deadline; pictures are decoded within their allowance, one
 * whole one at a time, and the decoded ones waiting stay within theirs; the ones wanted soonest go first, and
 * one asked for twice is asked for once; and pictures that aren't pictures.
 * And what the pictures look like: JPEGs read by the TV's library (jpeg.c), and without it, and pictures
 * shrunk, each compared with how it was done before, by stb_image's plain code and a plain loop.
 * `make -C native test` builds and runs it (tools/test.sh native), with test/make-fixtures.py's pictures. */
#include <arpa/inet.h>
#include <dlfcn.h>
#include <math.h>
#include <netinet/in.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>

#include "jpeg.h"
#include "net.h"

/* stb_image without its code for a kind of processor: what net.c's is compared with */
#define STBIDEF static __attribute__((unused))
#define STB_IMAGE_IMPLEMENTATION
#define STBI_NO_SIMD
#define STBI_NO_STDIO
#define STBI_ONLY_PNG
#define STBI_ONLY_JPEG
#define STBI_ONLY_GIF
#include "stb_image.h"

#define DEADLINE_MS 2000 /* HOMEPLUS_NET_DEADLINE_MS for these tests (on the TV: 30 s, a picture 40) */
#define W_FIT 1920       /* what the Top Shelf's pictures are asked for at */
#define H_FIT 1080

static const char *fixtures;
static int failures;

#define CHECK(cond, ...)                                    \
    do {                                                    \
        if (!(cond)) {                                      \
            failures++;                                     \
            printf("  FAIL (line %d): ", __LINE__);         \
            printf(__VA_ARGS__);                            \
            printf("\n");                                   \
        }                                                   \
    } while (0)

/* ------------------------------------------------------------------ the stand-in service */

static SDL_mutex *slock;
static char seen[256][256]; /* the paths asked for, in order */
static int nseen, hung_up; /* hung_up: requests left hanging that the launcher closed */

static void note(const char *path)
{
    SDL_LockMutex(slock);
    if (nseen < 256) snprintf(seen[nseen++], sizeof seen[0], "%s", path);
    SDL_UnlockMutex(slock);
}

static char *slurp(const char *name, size_t *len)
{
    char file[512];
    snprintf(file, sizeof file, "%s/%s", fixtures, name);
    FILE *f = fopen(file, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    char *buf = malloc(n > 0 ? (size_t)n : 1);
    *len = buf ? fread(buf, 1, (size_t)n, f) : 0;
    fclose(f);
    return buf;
}

static void send_all(int fd, const char *p, size_t n)
{
    while (n) {
        ssize_t k = send(fd, p, n, MSG_NOSIGNAL);
        if (k <= 0) return;
        p += k, n -= (size_t)k;
    }
}

/* one request: /hang never answers (until the launcher hangs up), /api/events does after longer than an answer's
 * deadline (then has an event), /trickle sends a byte every 100 ms,
 * /img/<file> sends a picture, /slow/<file> the same 200 ms later, and anything else is {"ok":true} */
static int serve(void *arg)
{
    int fd = (int)(intptr_t)arg;
    char req[2048] = "", path[256] = "";
    size_t n = 0;
    while (n < sizeof req - 1 && !strstr(req, "\r\n\r\n")) {
        ssize_t k = recv(fd, req + n, sizeof req - 1 - n, 0);
        if (k <= 0) break;
        req[n += (size_t)k] = 0;
    }
    sscanf(req, "%*s %255s", path);
    note(path);
    if (!strcmp(path, "/hang")) {
        char c;
        while (recv(fd, &c, 1, 0) > 0) {
        }
        SDL_LockMutex(slock);
        hung_up++;
        SDL_UnlockMutex(slock);
    } else if (!strncmp(path, "/api/events", 11)) {
        SDL_Delay(DEADLINE_MS + 500);
        const char *late = "HTTP/1.0 200 OK\r\n\r\n{\"events\":[\"late\"]}";
        send_all(fd, late, strlen(late));
    } else if (!strcmp(path, "/trickle")) {
        send_all(fd, "HTTP/1.0 200 OK\r\n\r\n", 19);
        for (int i = 0; i < 300 && send(fd, "x", 1, MSG_NOSIGNAL) == 1; i++) SDL_Delay(100);
    } else if (!strncmp(path, "/short/", 7) || !strncmp(path, "/reset/", 7)) { /* half of a picture: less than was said, or a reset */
        size_t len = 0;
        char *body = slurp(path + 7, &len), head[128];
        int said = path[1] == 's', hn = snprintf(head, sizeof head, said ? "HTTP/1.0 200 OK\r\ncontent-length: %zu\r\n\r\n" : "HTTP/1.0 200 OK\r\n\r\n", len);
        send_all(fd, head, (size_t)hn);
        send_all(fd, body, len / 2);
        free(body);
        if (!said) {
            SDL_Delay(100);
            struct linger now = { 1, 0 };
            setsockopt(fd, SOL_SOCKET, SO_LINGER, &now, sizeof now);
        }
    } else if (!strncmp(path, "/img/", 5) || !strncmp(path, "/slow/", 6)) {
        if (path[1] == 's') SDL_Delay(200);
        size_t len = 0;
        char *body = slurp(strchr(path + 1, '/') + 1, &len), head[128];
        if (body) {
            int hn = snprintf(head, sizeof head, "HTTP/1.0 200 OK\r\nContent-Length: %zu\r\n\r\n", len);
            send_all(fd, head, (size_t)hn);
            send_all(fd, body, len);
            free(body);
        } else {
            send_all(fd, "HTTP/1.0 404 Not Found\r\n\r\n", 26);
        }
    } else {
        const char *ok = "HTTP/1.0 200 OK\r\nContent-Type: application/json\r\n\r\n{\"ok\":true}";
        send_all(fd, ok, strlen(ok));
    }
    close(fd);
    return 0;
}

static int listener;

static int accept_loop(void *arg)
{
    (void)arg;
    for (;;) {
        int fd = accept(listener, NULL, NULL);
        if (fd < 0) return 0;
        SDL_DetachThread(SDL_CreateThread(serve, "serve", (void *)(intptr_t)fd));
    }
}

static int start_service(void)
{
    listener = socket(AF_INET, SOCK_STREAM, 0);
    int on = 1;
    setsockopt(listener, SOL_SOCKET, SO_REUSEADDR, &on, sizeof on);
    struct sockaddr_in a = { 0 };
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    socklen_t al = sizeof a;
    if (bind(listener, (struct sockaddr *)&a, sizeof a) || listen(listener, 64) || getsockname(listener, (struct sockaddr *)&a, &al)) return 0;
    SDL_DetachThread(SDL_CreateThread(accept_loop, "accept", NULL));
    return ntohs(a.sin_port);
}

/* ------------------------------------------------------------------ answers */

static Result got[256];
static int ngot;

static void pump(void)
{
    Result r;
    while (net_poll(&r, 1)) {
        if (ngot < 256) got[ngot++] = r;
        else net_result_free(&r);
    }
}

/* the next answer tagged tag, waiting up to ms for it (others that come meanwhile are kept) */
static int take(int tag, int ms, Result *out)
{
    Uint32 end = SDL_GetTicks() + (Uint32)ms;
    for (;;) {
        pump();
        for (int i = 0; i < ngot; i++)
            if (got[i].tag == tag) {
                *out = got[i];
                got[i] = got[--ngot];
                return 1;
            }
        if (SDL_GetTicks() >= end) return 0;
        SDL_Delay(5);
    }
}

static int seen_at(const char *path, int from)
{
    SDL_LockMutex(slock);
    int at = -1;
    for (int i = from; i < nseen && at < 0; i++)
        if (!strcmp(seen[i], path)) at = i;
    SDL_UnlockMutex(slock);
    return at;
}

/* ------------------------------------------------------------------ tests */

static void actions_get_through(void)
{
    puts("an action gets through while pictures hang; dropped, they hang up");
    for (int i = 0; i < 4; i++) net_get_image("/hang", 10, i, 1, 0, 0, 0, PRIO_NOW);
    SDL_Delay(300); /* (the three workers that take pictures are each waiting on one) */
    Uint32 t0 = SDL_GetTicks();
    net_post("/api/launch", "{\"id\":\"netflix\"}", 11);
    Result r;
    int answered = take(11, 1000, &r);
    CHECK(answered && r.status == 200, "the launch wasn't answered while pictures hang");
    CHECK(SDL_GetTicks() - t0 < 500, "the launch took %u ms", SDL_GetTicks() - t0);
    if (answered) net_result_free(&r);
    int before = hung_up, n = net_drop(10, -1, 1);
    CHECK(n == 4, "net_drop dropped %d, not 4 (3 on their way, 1 waiting)", n);
    SDL_Delay(400);
    CHECK(hung_up - before == 3, "the service saw %d of the 3 on their way hang up", hung_up - before);
    CHECK(!take(10, 300, &r), "a dropped picture answered");
}

static void pictures_get_through(void)
{
    puts("a picture gets through while answers hang");
    for (int i = 0; i < 4; i++) net_get_json("/hang", 12, i, 0); /* (lists that come from the internet) */
    SDL_Delay(200);
    Uint32 t0 = SDL_GetTicks();
    net_get_image("/img/hd.png", 13, 0, 1, 0, 0, 0, PRIO_NOW);
    Result r;
    int answered = take(13, 1500, &r);
    CHECK(answered && r.rgba, "the picture didn't come while answers hang");
    CHECK(SDL_GetTicks() - t0 < 1000, "the picture took %u ms", SDL_GetTicks() - t0);
    if (answered) net_result_free(&r);
    int n = 0;
    while (n < 4 && take(12, 2 * DEADLINE_MS + 1000, &r)) n++, net_result_free(&r); /* (three at once, then the fourth) */
    CHECK(n == 4, "%d of the 4 failed at their deadline", n);
}

static void deadlines(void)
{
    puts("a picture trickling in, and an answer that never comes, fail at their deadline");
    NetStats s;
    net_stats(&s);
    Uint32 t0 = SDL_GetTicks();
    net_get_image("/trickle", 20, 0, 1, 0, 0, 0, PRIO_NOW);
    net_get_json("/hang", 21, 0, 0);
    Result r;
    int failed = take(20, DEADLINE_MS + 2000, &r);
    Uint32 took = SDL_GetTicks() - t0;
    CHECK(failed && r.status == 0 && !r.rgba, "the trickling picture didn't fail");
    CHECK(took >= DEADLINE_MS - 100 && took < DEADLINE_MS + 1000, "it failed after %u ms (its deadline: %d)", took, DEADLINE_MS);
    if (failed) net_result_free(&r);
    failed = take(21, 1500, &r);
    CHECK(failed && r.status == 0, "the answer that never came didn't fail");
    if (failed) net_result_free(&r);
    net_stats(&s);
    CHECK(s.late == 1, "%d pictures counted too slow, not 1", s.late);
}

/* (a JPEG that's half there decodes, the rest of it grey) */
static void cut_short(void)
{
    puts("a picture that stops halfway is no picture");
    static const char *const paths[] = { "/short/420.jpg", "/reset/420.jpg", "/img/420.jpg" };
    for (int i = 0; i < 3; i++) {
        net_get_image(paths[i], 25, 0, 1, 0, 0, 0, PRIO_NOW);
        Result r;
        int came = take(25, 8000, &r), whole = i == 2;
        CHECK(came && r.status == (whole ? 200 : 0) && !!r.rgba == whole, "%s: status %d, %s", paths[i], came ? r.status : -1, came && r.rgba ? "a picture" : "none");
        if (came) net_result_free(&r);
    }
}

static void one_decode_at_a_time(void)
{
    puts("pictures are decoded whole one at a time (8 MB ones, two of which the waiting allowance lets through)");
    NetStats s;
    net_stats(&s);
    for (int i = 0; i < 6; i++) net_get_image("/img/hd.png", 30, i, 1, 0, 0, 0, PRIO_NOW);
    int n = 0;
    Result r;
    for (int i = 0; i < 6; i++)
        if (take(30, 8000, &r)) {
            n += r.rgba && r.w == 1920 && r.h == 1080;
            net_result_free(&r);
        }
    CHECK(n == 6, "%d of 6 decoded", n);
    net_stats(&s);
    CHECK(s.pictures == 6 && s.decoding == 1, "%d decoded, %d at once at most", s.pictures, s.decoding);
}

static void waiting_one_always_goes(void)
{
    puts("a picture bigger than the waiting allowance still goes, when none are waiting");
    for (int i = 0; i < 2; i++) net_get_image("/img/big.png", 35, i, 1, 0, 0, 0, PRIO_NOW);
    int n = 0;
    Result r;
    for (int i = 0; i < 2; i++)
        if (take(35, 8000, &r)) {
            n += r.rgba && r.w == 2048;
            net_result_free(&r);
        }
    CHECK(n == 2, "%d of 2 decoded", n);
}

static void decode_allowance(void)
{
    puts("a picture past the decode allowance isn't decoded; TMDB's largest is, kept at what it's drawn at");
    NetStats s;
    net_stats(&s);
    net_get_image("/img/huge.png", 40, 0, 1, 0, W_FIT, H_FIT, PRIO_NOW);
    net_get_image("/img/uhd.png", 40, 1, 1, 0, W_FIT, H_FIT, PRIO_NOW);
    int huge = 0, uhd = 0;
    Result r;
    for (int i = 0; i < 2; i++)
        if (take(40, 10000, &r)) {
            if (r.index == 0) huge = r.status == 200 && !r.rgba ? 1 : -1;
            if (r.index == 1) uhd = r.rgba && r.w == W_FIT && r.h == H_FIT ? 1 : -1;
            net_result_free(&r);
        }
    CHECK(huge == 1, "the 4000 x 4000 picture (and its 1920 x 1920 copy) wasn't refused");
    CHECK(uhd == 1, "the 3840 x 2160 picture wasn't decoded to 1920 x 1080");
    net_stats(&s);
    CHECK(s.refused == 1 && s.pictures == 1, "%d refused, %d decoded", s.refused, s.pictures);
}

static void waiting_allowance(void)
{
    puts("decoded pictures waiting to be taken stay within their allowance");
    NetStats s;
    net_stats(&s);
    for (int i = 0; i < 5; i++) net_get_image("/img/hd.png", 50, i, 1, 0, 0, 0, PRIO_NOW);
    SDL_Delay(1500); /* (none taken meanwhile) */
    net_stats(&s);
    CHECK(s.pictures == 2, "%d decoded before any were taken (room for 2 of 8 MB)", s.pictures);
    CHECK(s.waiting_peak <= (16 << 20), "%.1f MB waiting", s.waiting_peak / 1048576.0);
    int n = 0;
    Result r;
    for (int i = 0; i < 5; i++)
        if (take(50, 8000, &r)) {
            n += r.rgba != NULL;
            net_result_free(&r);
        }
    CHECK(n == 5, "%d of 5 came once taken", n);
}

static void order(void)
{
    puts("pictures wanted soonest go first; one asked for twice is asked for once; a bumped one goes ahead");
    for (int i = 0; i < 3; i++) net_get_image("/hang", 60, i, 1, 0, 0, 0, PRIO_NOW);
    SDL_Delay(300);
    int from = nseen;
    net_get_image("/slow/a.png", 61, 0, 1, 0, 0, 0, PRIO_LATER);
    net_get_image("/slow/b.png", 61, 1, 1, 0, 0, 0, PRIO_LATER);
    net_get_image("/slow/c.png", 61, 2, 1, 0, 0, 0, PRIO_NOW);
    net_get_image("/slow/d.png", 61, 3, 1, 0, 0, 0, PRIO_SOON);
    net_get_image("/slow/a.png", 61, 0, 1, 0, 0, 0, PRIO_LATER); /* again */
    net_get_image("/slow/x.png", 61, 4, 1, 0, 0, 0, PRIO_LATER);
    net_bump(61, 4, 1);
    net_drop(60, 0, 1); /* one worker free: they go one at a time, in order */
    int n = 0;
    Result r;
    for (int i = 0; i < 5; i++)
        if (take(61, 3000, &r)) {
            n++;
            net_result_free(&r);
        }
    CHECK(n == 5 && !take(61, 400, &r), "%d answers, not 5", n);
    int x = seen_at("/slow/x.png", from), c = seen_at("/slow/c.png", from), d = seen_at("/slow/d.png", from);
    int a = seen_at("/slow/a.png", from), b = seen_at("/slow/b.png", from);
    CHECK(x >= 0 && x < c && c < d && d < a && a < b, "asked for in the order x %d, c %d, d %d, a %d, b %d", x, c, d, a, b);
    CHECK(seen_at("/slow/a.png", a + 1) < 0, "a was asked for twice");
    net_drop(60, -1, 1);
}

static void big_ones_passed_over(void)
{
    puts("while one big picture goes to the GPU, the next waits, and what came after it doesn't");
    NetStats s;
    net_stats(&s);
    int decoded = 0;
    net_get_image("/img/hd.png", 95, 0, 1, 0, 0, 0, PRIO_NOW);
    for (int i = 0; i < 300 && !decoded; i++, decoded += s.pictures) {
        SDL_Delay(10);
        net_stats(&s);
    }
    net_get_image("/img/a.png", 96, 0, 1, 0, 0, 0, PRIO_NOW);
    net_get_image("/img/b.png", 96, 1, 1, 0, 0, 0, PRIO_NOW);
    SDL_Delay(300);
    Result r;
    int small = 0, last = -1;
    while (net_poll(&r, 0)) {
        small += r.tag == 96 && r.rgba && r.w == 64;
        last = r.tag;
        net_result_free(&r);
    }
    CHECK(small == 2 && last == 96, "%d small ones got past it, the last a %d", small, last);
    CHECK(net_poll(&r, 1) && r.tag == 95 && r.w == 1920 && NET_BIG(&r), "the big one was still there");
    net_result_free(&r);
    CHECK(!net_poll(&r, 1), "and nothing else");
    net_get_image("/img/c.png", 96, 2, 1, 0, 0, 0, PRIO_NOW); /* (the list's end is where it should be) */
    CHECK(take(96, 3000, &r) && r.index == 2, "another after that");
    net_result_free(&r);
}

static void drop_answered(void)
{
    puts("a picture answered but not yet taken is dropped too, its room among those waiting given back");
    NetStats s, t;
    net_stats(&t); /* (the counts from before) */
    int decoded = 0;
    net_get_image("/img/hd.png", 90, 0, 1, 0, 0, 0, PRIO_NOW);
    for (int i = 0; i < 300 && !decoded; i++) { /* (decoded: it's answered at once after) */
        SDL_Delay(10);
        net_stats(&t);
        decoded += t.pictures;
    }
    CHECK(decoded == 1, "the picture to drop wasn't decoded");
    SDL_Delay(50);
    int n = net_drop(90, -1, 1);
    CHECK(n == 1, "net_drop dropped %d, not the 1 answered", n);
    Result r;
    CHECK(!take(90, 300, &r), "the dropped picture was still taken");
    for (int i = 0; i < 2; i++) net_get_image("/img/hd.png", 91, i, 1, 0, 0, 0, PRIO_NOW);
    SDL_Delay(1500); /* (none taken meanwhile: two of 8 MB fit in 16, beside nothing) */
    net_stats(&s);
    CHECK(s.pictures == 2, "%d of 2 decoded with none taken: the dropped one's room wasn't given back", s.pictures);
    for (int i = 0; i < 2; i++)
        if (take(91, 3000, &r)) net_result_free(&r);
}

static void not_pictures(void)
{
    puts("what isn't a picture, is half of one or has no pixels gives none");
    net_get_image("/img/garbage.bin", 70, 0, 1, 0, 0, 0, PRIO_NOW);
    net_get_image("/img/truncated.png", 70, 1, 1, 0, 0, 0, PRIO_NOW);
    net_get_image("/img/missing.png", 70, 2, 1, 0, 0, 0, PRIO_NOW);
    net_get_image("/img/empty.gif", 70, 3, 1, 1, 0, 0, PRIO_NOW); /* (as an icon: sampled, had it pixels) */
    int n = 0;
    Result r;
    for (int i = 0; i < 4; i++)
        if (take(70, 3000, &r)) {
            n += !r.rgba;
            CHECK(r.index != 2 || r.status == 404, "a missing picture's status is %d", r.status);
            net_result_free(&r);
        }
    CHECK(n == 4, "%d of 4 gave no picture", n);
}

/* ------------------------------------------------------------------ what pictures look like */

/* How a picture was shrunk before it came by rows (net.c up to 0.32.0, but for running out of memory). */
static void plain_add_row(float *acc, const float *row, int n, float w)
{
    for (int i = 0; i < n * 4; i++) acc[i] += w * row[i];
}

static void plain_put_row(unsigned char *out, const float *acc, int n, float area)
{
    for (int i = 0; i < n; i++, acc += 4, out += 4) {
        float a = acc[3];
        for (int c = 0; c < 3; c++) out[c] = a > 0 ? (unsigned char)fminf(acc[c] / a + 0.5f, 255) : 0;
        out[3] = (unsigned char)fminf(a / area + 0.5f, 255);
    }
}

static unsigned char *plain_shrink(const unsigned char *px, int w, int h, int nw, int nh)
{
    float sx = (float)w / nw, sy = (float)h / nh;
    float *row = malloc(sizeof(float) * 4 * (size_t)nw), *acc = calloc((size_t)nw * 4, sizeof(float));
    unsigned char *out = malloc((size_t)nw * nh * 4);
    int oy = 0;
    for (int y = 0; y < h && oy < nh; y++) {
        const unsigned char *s = px + (size_t)y * w * 4;
        for (int ox = 0; ox < nw; ox++) {
            float fx0 = ox * sx, fx1 = fx0 + sx, sum[4] = { 0 };
            int x0 = (int)fx0, x1 = (int)ceilf(fx1) - 1;
            if (x0 >= w) x0 = w - 1;
            if (x1 < x0) x1 = x0;
            if (x1 >= w) x1 = w - 1;
            for (int x = x0; x <= x1; x++) {
                const unsigned char *p = s + (size_t)x * 4;
                float k = (fminf((float)(x + 1), fx1) - fmaxf((float)x, fx0)) * p[3];
                for (int c = 0; c < 3; c++) sum[c] += k * p[c];
                sum[3] += k;
            }
            memcpy(row + (size_t)ox * 4, sum, sizeof sum);
        }
        float top = (float)y;
        while (oy < nh) {
            float end = (oy + 1) * sy;
            if (y + 1 < end) {
                plain_add_row(acc, row, nw, y + 1 - top);
                break;
            }
            plain_add_row(acc, row, nw, end - top);
            plain_put_row(out + (size_t)oy * nw * 4, acc, nw, sx * sy);
            memset(acc, 0, sizeof(float) * 4 * (size_t)nw);
            oy++;
            top = end;
            if (top >= y + 1) break;
        }
    }
    if (oy < nh) plain_put_row(out + (size_t)oy * nw * 4, acc, nw, sx * sy);
    free(row);
    free(acc);
    return out;
}

/* a fixture decoded and shrunk to w x h as before (0 x 0: at its own size); NULL: it didn't decode */
static unsigned char *before(const char *name, int *w, int *h)
{
    size_t len;
    char *file = slurp(name, &len);
    int fw, fh, n;
    unsigned char *px = file ? stbi_load_from_memory((unsigned char *)file, (int)len, &fw, &fh, &n, 4) : NULL;
    free(file);
    if (!px) return NULL;
    if (!*w) *w = fw, *h = fh;
    if (*w == fw && *h == fh) return px;
    unsigned char *small = plain_shrink(px, fw, fh, *w, *h);
    stbi_image_free(px);
    return small;
}

typedef struct { int most; double mean, lighter; } Diff; /* of 255: the most, on average, and how much lighter b is than a */

static Diff differ(const unsigned char *a, const unsigned char *b, int w, int h)
{
    Diff d = { 0 };
    size_t n = (size_t)w * h * 4;
    for (size_t i = 0; i < n; i++) {
        int by = b[i] - a[i];
        if (abs(by) > d.most) d.most = abs(by);
        d.mean += abs(by), d.lighter += by;
    }
    d.mean /= n, d.lighter /= n;
    return d;
}

static int get(const char *name, int fit_w, int fit_h, Result *r)
{
    char path[128];
    snprintf(path, sizeof path, "/img/%s", name);
    net_get_image(path, 80, 0, 1, 0, fit_w, fit_h, PRIO_NOW);
    return take(80, 20000, r);
}

/* name kept at w x h when it's to cover fit_w x fit_h (0 x 0: at its own size), by the library or not, no more than
 * most and mean off how it was before, and as light */
static void looks_like_before(const char *name, int fit_w, int fit_h, int w, int h, int library, int most, double mean)
{
    NetStats s;
    Result r;
    net_stats(&s);
    int got_it = get(name, fit_w, fit_h, &r);
    net_stats(&s);
    CHECK(got_it && r.rgba && r.w == w && r.h == h, "%s for %d x %d: %d x %d, not %d x %d", name, fit_w, fit_h, r.w, r.h, w, h);
    CHECK(s.pictures == 1 && s.by_rows == library, "%s: read by %s", name, s.by_rows ? "the library" : "stb_image");
    unsigned char *was = before(name, &w, &h);
    if (got_it && r.rgba && was && r.w == w && r.h == h) {
        Diff d = differ(was, r.rgba, w, h);
        CHECK(d.most <= most && d.mean <= mean && fabs(d.lighter) < 0.25, "%s at %d x %d is %d of 255 off at most, %.2f on average, %.2f lighter",
              name, w, h, d.most, d.mean, d.lighter);
    }
    stbi_image_free(was);
    if (got_it) net_result_free(&r);
}

/* library: whether the JPEGs are read by it (else by stb_image, and exactly as before) */
static void jpegs(int library)
{
    printf("JPEGs %s look as they did\n", library ? "read by the TV's library" : "without the TV's library");
    static const struct { const char *name; int w, h, most; } own[] = {
        { "444.jpg", 1280, 720, 4 }, { "444-progressive.jpg", 1280, 720, 4 }, { "420.jpg", 1280, 720, 4 },
        { "420-progressive.jpg", 1280, 720, 4 }, { "grey.jpg", 1280, 720, 2 }, { "grey-progressive.jpg", 1280, 720, 2 },
        { "odd.jpg", 1001, 563, 4 },
        { "422.jpg", 1280, 720, 16 }, { "422-progressive.jpg", 1280, 720, 16 }, /* (stb slips on its last column) */
    };
    for (size_t i = 0; i < sizeof own / sizeof *own; i++)
        looks_like_before(own[i].name, 0, 0, own[i].w, own[i].h, library, library ? own[i].most : 0, 0.25);
    /* the odd ones are left to stb_image */
    looks_like_before("cmyk.jpg", 0, 0, 1280, 720, 0, 0, 0);
    looks_like_before("named-rgb.jpg", 0, 0, 1280, 720, 0, 0, 0);
    /* Smaller ones, at exactly the size they always were: some the library makes just so, others it makes larger. It
     * blurs less than an average does, so a hard edge can be far off; these moved by one pixel would be 2.6 off on
     * average, the last but one 3.9. */
    static const struct { const char *name; int fit_w, fit_h, w, h; double mean; } less[] = {
        { "420.jpg", 160, 90, 160, 90, 1.5 }, { "444.jpg", 320, 180, 320, 180, 1.5 }, { "420.jpg", 480, 270, 480, 270, 1.5 },
        { "420-progressive.jpg", 640, 360, 640, 360, 1.5 }, { "420.jpg", 800, 450, 800, 450, 1.5 },
        { "grey-progressive.jpg", 960, 540, 960, 540, 1.5 }, { "422.jpg", 1120, 630, 1120, 630, 1.5 },
        { "420-progressive.jpg", 700, 300, 700, 394, 1.5 }, { "444.jpg", 100, 500, 889, 500, 1.5 },
        { "odd.jpg", 333, 10, 333, 187, 3 }, { "odd.jpg", 1000, 562, 1000, 562, 0.25 },
    };
    for (size_t i = 0; i < sizeof less / sizeof *less; i++)
        looks_like_before(less[i].name, less[i].fit_w, less[i].fit_h, less[i].w, less[i].h, library, library ? 255 : 1, library ? less[i].mean : 0.25);
}

static void broken_jpegs(void)
{
    puts("a broken JPEG gives what it gave: what stb_image makes of it, or none");
    /* same: it's the same at each run (of the others stb_image leaves some as it finds the memory) */
    static const struct { const char *name; int same; } broken[] = {
        { "420-cut.jpg", 1 }, { "420-progressive-cut.jpg", 0 }, { "420-progressive-broken.jpg", 0 }, { "header.jpg", 0 },
    };
    for (size_t i = 0; i < sizeof broken / sizeof *broken; i++)
        for (int fit = 0; fit < 2; fit++) {
            Result r;
            int w = fit * 640, h = fit * 360, got_it = get(broken[i].name, w, h, &r);
            unsigned char *was = before(broken[i].name, &w, &h);
            CHECK(got_it && !r.rgba == !was, "%s gave %s", broken[i].name, got_it && r.rgba ? "a picture" : "none");
            if (got_it && r.rgba && was) {
                CHECK(r.w == w && r.h == h, "%s: %d x %d, not %d x %d", broken[i].name, r.w, r.h, w, h);
                if (broken[i].same && r.w == w && r.h == h) CHECK(differ(was, r.rgba, w, h).most <= fit, "%s isn't as it was", broken[i].name);
            }
            stbi_image_free(was);
            if (got_it) net_result_free(&r);
        }
    Result r; /* (its middle is nonsense, but one that can be read, by either) */
    int got_it = get("420-broken.jpg", 0, 0, &r);
    CHECK(got_it && r.rgba && r.w == 1280 && r.h == 720, "the one with nonsense in its middle gave none");
    if (got_it) net_result_free(&r);
}

static void shrunk(void)
{
    puts("a picture shrunk is within 1 of 255 of how it was, see-through ones too");
    static const struct { const char *name; int w, h; } small[] = {
        { "opaque.png", 500, 282 }, { "opaque.png", 999, 562 }, { "opaque.png", 640, 360 }, { "opaque.png", 33, 19 },
        { "clear.png", 350, 250 }, { "clear.png", 640, 457 }, { "clear.png", 256, 183 }, { "clear.png", 7, 5 }, { "clear.png", 699, 499 },
    };
    for (size_t i = 0; i < sizeof small / sizeof *small; i++)
        looks_like_before(small[i].name, small[i].w, 1, small[i].w, small[i].h, 0, 1, 0.25);
}

/* The library's first use, by many threads at once, and many pictures read side by side: each comes out the same. */
enum { READERS = 8 };
static const char *const read_by_all[] = { "420.jpg", "444-progressive.jpg", "grey.jpg", "odd.jpg" };
static char *file_of[4];
static size_t len_of[4];
static SDL_sem *all_there;

static int reader(void *arg)
{
    unsigned sum = 0;
    SDL_SemWait(all_there);
    for (int i = 0; i < 4; i++) {
        Jpeg *j = jpeg_open((unsigned char *)file_of[i], len_of[i], 500, 200);
        unsigned char *row = j ? malloc((size_t)j->w * 4) : NULL;
        int y = 0;
        for (; row && y < j->h && jpeg_row(j, row); y++)
            for (int x = 0; x < j->w * 4; x++) sum = sum * 31 + row[x];
        *(int *)arg += j && y == j->h;
        free(row);
        jpeg_close(j);
    }
    return (int)(sum & 0x7fffffff);
}

static void side_by_side(int library)
{
    puts("many threads read JPEGs side by side, from the first use of the library on");
    SDL_Thread *t[READERS];
    int read[READERS] = { 0 }, sum[READERS];
    all_there = SDL_CreateSemaphore(0);
    for (int i = 0; i < 4; i++) file_of[i] = slurp(read_by_all[i], &len_of[i]);
    for (int i = 0; i < READERS; i++) t[i] = SDL_CreateThread(reader, "reader", &read[i]);
    for (int i = 0; i < READERS; i++) SDL_SemPost(all_there);
    for (int i = 0; i < READERS; i++) {
        SDL_WaitThread(t[i], &sum[i]);
        CHECK(read[i] == (library ? 4 : 0) && sum[i] == sum[0], "thread %d read %d of 4, %s", i, read[i], sum[i] == sum[0] ? "the same" : "something else");
    }
    for (int i = 0; i < 4; i++) free(file_of[i]);
    SDL_DestroySemaphore(all_there);
}

/* the size a JPEG of 1280 x 720 is read at, for one wanted at least so large: the next of its eighths */
static void eighths(int library)
{
    puts("a JPEG is read at the fewest eighths of its size that are enough, and not at all when it's smaller than that");
    static const struct { int w, h, gives; } asked[] = {
        { 1, 1, 1 }, { 160, 90, 1 }, { 161, 90, 2 }, { 160, 91, 2 }, { 640, 360, 4 }, { 641, 1, 5 }, { 1120, 630, 7 }, { 1279, 720, 8 },
        { 1280, 720, 8 }, { 1281, 720, 0 }, { 1280, 721, 0 },
    };
    size_t len;
    char *file = slurp("420.jpg", &len);
    for (size_t i = 0; file && i < sizeof asked / sizeof *asked; i++) {
        Jpeg *j = jpeg_open((unsigned char *)file, len, asked[i].w, asked[i].h);
        int gives = library ? asked[i].gives : 0;
        CHECK(!j == !gives && (!j || (j->w == 160 * gives && j->h == 90 * gives)), "%d x %d asked: %d x %d", asked[i].w, asked[i].h, j ? j->w : 0, j ? j->h : 0);
        jpeg_close(j);
    }
    free(file);
}

static void jpeg_allowance(int library)
{
    puts("a large JPEG by rows holds its copy, and its coefficients if it's progressive; whole, all of it");
    static const struct { const char *name; double by_rows, whole; } large[] = {
        { "uhd.jpg", 7.91, 39.55 }, { "uhd-progressive.jpg", 31.65, 39.55 }, { "huge.jpg", 14.06, 0 /* (refused) */ },
    };
    for (size_t i = 0; i < sizeof large / sizeof *large; i++) {
        NetStats s;
        Result r;
        net_stats(&s);
        int got_it = get(large[i].name, W_FIT, H_FIT, &r);
        double held = library ? large[i].by_rows : large[i].whole;
        net_stats(&s);
        CHECK(got_it && !r.rgba == !held && s.refused == !held, "%s gave %s, %d refused", large[i].name, got_it && r.rgba ? "a picture" : "none", s.refused);
        CHECK(fabs(s.decode_peak / 1048576.0 - held) < 0.1, "%s held %.2f MB, not %.2f", large[i].name, s.decode_peak / 1048576.0, held);
        if (got_it) net_result_free(&r);
    }
    if (!library) return;
    NetStats s;
    net_stats(&s);
    for (int i = 0; i < 8; i++) net_get_image(i % 2 ? "/img/uhd-progressive.jpg" : "/img/uhd.png", 85, i, 1, 0, W_FIT, H_FIT, PRIO_NOW);
    int n = 0;
    Result r;
    for (int i = 0; i < 8; i++)
        if (take(85, 20000, &r)) {
            n += r.rgba && r.w == W_FIT && r.h == H_FIT;
            net_result_free(&r);
        }
    net_stats(&s);
    CHECK(n == 8 && s.by_rows == 4, "%d of 8 decoded, %d of 4 by the library", n, s.by_rows);
    CHECK(s.decode_peak <= (64 << 20), "%.1f MB held at once", s.decode_peak / 1048576.0);
}

static void oversized_header_and_events(void)
{
    puts("an oversized request path fails cleanly without over-read; events thread stops promptly");
    char big[1024];
    memset(big, 'a', sizeof big - 1);
    big[0] = '/';
    big[sizeof big - 1] = 0;
    char *body = NULL;
    size_t len = 0;
    int st = http_request(big, NULL, 4096, &body, &len);
    CHECK(st == 0 && !body && len == 0, "oversized path returned status %d", st);
    free(body);

    /* verify shrunk uhd.png (3840x2160 solid 80,120,40 -> 640x360) has exact RGB/alpha */
    net_get_image("/img/uhd.png", 95, 0, 1, 0, 640, 360, PRIO_NOW);
    Result r;
    int got = take(95, 8000, &r);
    CHECK(got && r.rgba && r.w == 640 && r.h == 360, "shrunk uhd -> %dx%d (got=%d)", r.w, r.h, got);
    if (got && r.rgba) {
        size_t last = ((size_t)359 * 640 + 639) * 4;
        CHECK(r.rgba[0] == 80 && r.rgba[1] == 120 && r.rgba[2] == 40 && r.rgba[3] == 255 &&
              r.rgba[last] == 80 && r.rgba[last + 1] == 120 && r.rgba[last + 2] == 40 && r.rgba[last + 3] == 255,
              "shrunk uhd corner rgba (%u,%u,%u,%u) / (%u,%u,%u,%u)",
              r.rgba[0], r.rgba[1], r.rgba[2], r.rgba[3],
              r.rgba[last], r.rgba[last + 1], r.rgba[last + 2], r.rgba[last + 3]);
    }
    if (got) net_result_free(&r);

    /* the service is pinged once at a time: each ping holds a worker until it's up (here there's no bus) */
    for (int i = 0; i < 20; i++) net_wake_service(97);
    CHECK(take(97, 8000, &r) && r.kind == JOB_WAKE && r.status == 0, "a ping's answer comes under its tag");
    net_result_free(&r);
    CHECK(!take(97, 200, &r), "20 at once are one");

    /* the request for events outlasts the others' deadline; net_stop() ends the next one while it's held */
    int from = nseen;
    net_events(99);
    CHECK(take(99, DEADLINE_MS + 2000, &r) && r.status == 200 && strstr(r.body, "\"late\""), "an event that came late");
    net_result_free(&r);
    SDL_Delay(50);
    int first = seen_at("/api/events?wait=55", from), second = seen_at("/api/events?wait=55", first + 1);
    CHECK(first == from && second == from + 1 && nseen == from + 2, "one request till then, and another at once: %d, %d of %d", first, second, nseen);
}

int main(int argc, char **argv)
{
    if (argc < 2) {
        fprintf(stderr, "usage: net-test <fixtures dir>\n");
        return 2;
    }
    fixtures = argv[1];
    signal(SIGPIPE, SIG_IGN);
    /* the pictures twice: first as on a TV without the library, in a process of its own (it's looked up once) */
    void *lib = dlopen("libjpeg.so.62", RTLD_NOW);
    int library = lib && dlsym(lib, "jpeg_mem_src"); /* (the first libjpeg, not libjpeg-turbo, can't read from memory) */
    pid_t without = library ? fork() : 0;
    if (without) {
        int st = 0;
        waitpid(without, &st, 0);
        CHECK(WIFEXITED(st) && !WEXITSTATUS(st), "the pictures failed without the library");
    } else {
        if (!library) puts("(no libjpeg-turbo's libjpeg.so.62 here: how it reads JPEGs isn't tested)");
        setenv("HOMEPLUS_LIBJPEG", "libjpeg-missing.so", 1);
    }
    if (SDL_Init(SDL_INIT_EVENTS) != 0) {
        fprintf(stderr, "SDL_Init: %s\n", SDL_GetError());
        return 2;
    }
    slock = SDL_CreateMutex();
    int port = start_service();
    if (!port) {
        fprintf(stderr, "no port for the stand-in service\n");
        return 2;
    }
    char p[16], d[16];
    snprintf(p, sizeof p, "%d", port);
    snprintf(d, sizeof d, "%d", DEADLINE_MS);
    setenv("HOMEPLUS_PORT", p, 1);
    setenv("HOMEPLUS_NET_DEADLINE_MS", d, 1);
    setenv("HOMEPLUS_TOKEN_FILE", "/nonexistent/api-token", 1);
    side_by_side(without != 0);
    net_start();
    eighths(without != 0);
    jpegs(without != 0);
    broken_jpegs();
    jpeg_allowance(without != 0);
    if (library && !without) {
        net_stop();
        fflush(stdout);
        return failures ? 1 : 0;
    }
    shrunk();
    actions_get_through();
    pictures_get_through();
    deadlines();
    cut_short();
    one_decode_at_a_time();
    waiting_one_always_goes();
    decode_allowance();
    waiting_allowance();
    order();
    big_ones_passed_over();
    drop_answered();
    not_pictures();
    oversized_header_and_events();
    Uint32 t0 = SDL_GetTicks();
    net_stop();
    CHECK(SDL_GetTicks() - t0 < 1500, "net_stop took %u ms", SDL_GetTicks() - t0);
    printf(failures ? "net: %d failed\n" : "net: all passed\n", failures);
    return failures ? 1 : 0;
}

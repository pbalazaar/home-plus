/* Home+ native: HTTP to the service + background workers. See net.h. */
#include "net.h"
#include "jpeg.h"
#include "luna.h"

#include <arpa/inet.h>
#include <errno.h>
#include <math.h>
#include <netinet/in.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/wait.h>
#include <unistd.h>

#ifdef __ARM_NEON
#include <arm_neon.h>
#define STBI_NEON /* (it uses it only when told to) */
#endif
#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_PNG
#define STBI_ONLY_JPEG
#define STBI_ONLY_GIF
#define STBI_MAX_DIMENSIONS 8192 /* MAX_SIDE */
#include "stb_image.h"

#define WORKERS 4 /* the first never takes a picture: actions (a launch, a control) don't wait behind downloads. The last
                   * takes nothing else: the icons don't wait behind lists that come from the internet */
#define MAX_PATH_LEN 512

/* What the launcher takes from the service: its answers are a few KB, and a picture is at most 8 MB
 * (the service's cap). A picture is decoded only if it's no more than MAX_SIDE a side and MAX_PIXELS
 * (TMDB's largest are 3840 x 2160): decoded, it's 4 bytes a pixel, on a TV whose memory PicCap and
 * HyperHDR share. Kept, no side is over MAX_TEX: every webOS GPU takes a texture that size, and past
 * its limit glTexImage2D fails without a word (a black picture). */
#define MAX_JSON_BODY (4 << 20)
#define MAX_IMAGE_BODY (12 << 20)
#define MAX_SIDE 8192
#define MAX_PIXELS (16L << 20)
#define MAX_TEX 4096

/* Memory: what the pictures being decoded hold is at most DECODE_BUDGET together, and one that needs more by
 * itself isn't decoded. A JPEG the TV's library reads (jpeg.h) comes by rows, so it holds what's kept of it, and
 * its coefficients if it's progressive. The others are decoded whole, one at a time: their pixels, then their
 * shrunk copy beside them. The files (up to MAX_IMAGE_BODY), a few rows and stb's own scratch come on top.
 * Decoded pictures the main thread hasn't taken yet stay within WAITING_BUDGET: past it the next waits before
 * it's decoded (one always goes). */
#define DECODE_BUDGET (64L << 20)
#define WAITING_BUDGET (16L << 20)

/* Time: a request fails when the service sends nothing for IDLE_MS, or takes longer than its deadline in
 * all, so a picture trickling in a byte at a time can't keep a worker for good. A picture's is longer than
 * the service's for its server (30 s, every redirect included), so that's the one that answers first. */
#define IDLE_MS 20000
#define EVENTS_WAIT "55" /* s: the service holds a request for events so long */
#define EVENTS_MS 75000  /* (and that one's IDLE_MS and deadline) */
#define DEADLINE_MS 30000
#define IMAGE_DEADLINE_MS 40000

static int service_port = SERVICE_PORT; /* (tests: HOMEPLUS_PORT, as the service's) */
static Uint32 deadline_ms = DEADLINE_MS, image_deadline_ms = IMAGE_DEADLINE_MS; /* (tests: HOMEPLUS_NET_DEADLINE_MS) */

typedef struct Job {
    JobKind kind;
    int tag, index, generation, sample, fit_w, fit_h, prio;
    char path[MAX_PATH_LEN];
    char *post;
    size_t post_len;
    Uint32 queued_at;
    int fd;             /* its connection while it downloads, else -1 (under lock) */
    SDL_atomic_t cancel; /* dropped on its way (net_drop): it stops, and never answers */
    int late;           /* it went past its deadline */
    int held;           /* the one for events: the service holds it till something happens */
    struct Job *next;
} Job;

static SDL_mutex *lock;
static int waking; /* the service is being pinged (under lock), last at woke_at */
static Uint32 woke_at;

/* ------------------------------------------------------------------ HTTP */

/* The service answers only the launcher: each request carries the token it
 * writes into our folder when it starts (token_write(), service/src/language.c). It's read again
 * when the service has restarted and refuses the old one (403). */
static char token_path[600];
static char token[128];
static SDL_mutex *token_lock;

static void load_token(void)
{
    char buf[128] = "";
    FILE *f = token_path[0] ? fopen(token_path, "r") : NULL;
    if (f) {
        size_t n = fread(buf, 1, sizeof buf - 1, f);
        fclose(f);
        buf[n] = 0;
        buf[strcspn(buf, "\r\n")] = 0;
    }
    SDL_LockMutex(token_lock);
    snprintf(token, sizeof token, "%s", buf);
    SDL_UnlockMutex(token_lock);
}

static void current_token(char *out, size_t cap)
{
    SDL_LockMutex(token_lock);
    snprintf(out, cap, "%s", token);
    SDL_UnlockMutex(token_lock);
}

/* a job's connection, while it has one: net_drop shuts it down to stop the job (fd -1: it's closed) */
static void job_fd(Job *j, int fd)
{
    if (!j) return;
    SDL_LockMutex(lock);
    j->fd = fd;
    SDL_UnlockMutex(lock);
}

static void hang_up(Job *j, int fd)
{
    job_fd(j, -1);
    close(fd);
}

static int send_all(int fd, const char *buf, size_t n)
{
    while (n > 0) {
        ssize_t k = send(fd, buf, n, MSG_NOSIGNAL);
        if (k < 0 && errno == EINTR) continue;
        if (k <= 0) return 0;
        buf += k;
        n -= (size_t)k;
    }
    return 1;
}

/* The Content-Length in the n bytes of an answer's head; -1: it doesn't say */
static long long told_length(const char *head, size_t n)
{
    static const char name[] = "\r\ncontent-length:";
    for (size_t i = 0; i + sizeof name - 1 <= n; i++)
        if (head[i] == '\r' && !strncasecmp(head + i, name, sizeof name - 1)) return strtoll(head + i + sizeof name - 1, NULL, 10);
    return -1;
}

/* j: the job it's for (its deadline, and net_drop can stop it), or NULL. An answer that was cut short is none (0). */
static int http_once(const char *path, const char *post_body, size_t blen, const char *tok, size_t max, char **body, size_t *len, Job *j)
{
    *body = NULL;
    if (len) *len = 0;
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return 0;
    struct timeval tv = { IDLE_MS / 1000, 0 };
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
    struct sockaddr_in a = { 0 };
    a.sin_family = AF_INET;
    a.sin_port = htons(service_port);
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    job_fd(j, fd);
    if ((j && SDL_AtomicGet(&j->cancel)) || connect(fd, (struct sockaddr *)&a, sizeof a) < 0) {
        hang_up(j, fd);
        return 0;
    }
    int held = j && j->held;
    Uint32 start = SDL_GetTicks(), heard = start, deadline = held ? EVENTS_MS : j && j->kind == JOB_IMAGE ? image_deadline_ms : deadline_ms;

    char head[MAX_PATH_LEN + 384];
    int hn = snprintf(head, sizeof head,
                      "%s %s HTTP/1.0\r\nHost: 127.0.0.1\r\nX-Homeplus-Token: %s\r\n%s%s%zu\r\n\r\n",
                      post_body ? "POST" : "GET", path, tok,
                      post_body ? "Content-Type: application/json\r\n" : "",
                      "Content-Length: ", blen);
    /* (MSG_NOSIGNAL: sending on a connection net_drop shut, or the service closed, fails the request
     * rather than ending Home+ with a SIGPIPE) */
    if (hn < 0 || (size_t)hn >= sizeof head || !send_all(fd, head, (size_t)hn) || (blen && !send_all(fd, post_body, blen))) {
        hang_up(j, fd);
        return 0;
    }

    size_t cap = j && j->kind == JOB_IMAGE ? 65536 : 4096, n = 0;
    if (cap > max) cap = max;
    char *buf = malloc(cap + 1);
    int cut = 0;
    for (;;) {
        if (buf && n == cap) { /* full: room for more, up to max */
            size_t more = cap * 2 < max ? cap * 2 : max;
            char *grown = more > cap ? realloc(buf, more + 1) : NULL;
            if (!grown) free(buf);
            buf = grown;
            cap = more;
        }
        /* the rest of the answer: by its deadline, and something every IDLE_MS (one poll: nothing wakes it
         * meanwhile, net_drop included, which shuts the connection) */
        Uint32 now = SDL_GetTicks();
        int left = (int)(deadline - (now - start)), quiet = (int)((held ? EVENTS_MS : IDLE_MS) - (now - heard));
        if (!buf || left <= 0 || quiet <= 0) { /* more than max, no memory for it, or too slow: the request fails */
            if (buf && left <= 0 && j) j->late = 1;
            free(buf);
            hang_up(j, fd);
            return 0;
        }
        struct pollfd p = { fd, POLLIN, 0 };
        int ready = poll(&p, 1, left < quiet ? left : quiet);
        if (ready < 0 && errno != EINTR) cut = 1;
        if (cut) break;
        if (ready <= 0) continue;
        ssize_t k = recv(fd, buf + n, cap - n, 0);
        if (k < 0 && errno == EINTR) continue;
        cut = k < 0; /* (reset: the service couldn't send the rest) */
        if (k <= 0) break;
        n += k;
        heard = SDL_GetTicks();
    }
    hang_up(j, fd);
    if (j && SDL_AtomicGet(&j->cancel)) { /* (shut down: what came of it is no answer) */
        free(buf);
        return 0;
    }
    buf[n] = 0;

    int status = 0;
    if (sscanf(buf, "HTTP/%*s %d", &status) != 1) status = 0;
    char *sep = strstr(buf, "\r\n\r\n");
    size_t off = sep ? (size_t)(sep + 4 - buf) : n;
    size_t bn = n - off;
    if (cut || (sep && told_length(buf, off) > (long long)bn)) {
        free(buf);
        return 0;
    }
    memmove(buf, buf + off, bn); /* the body, in the same buffer */
    buf[bn] = 0;
    *body = buf;
    if (len) *len = bn;
    return status;
}

static int http_job(const char *path, const char *post_body, size_t blen, size_t max, char **body, size_t *len, Job *j)
{
    char tok[128];
    current_token(tok, sizeof tok);
    int status = http_once(path, post_body, blen, tok, max, body, len, j);
    if (status == 403) { /* a new token: the service restarted, or our folder was reinstalled */
        free(*body);
        char *st = NULL;
        http_once("/api/status", NULL, 0, "", MAX_JSON_BODY, &st, NULL, NULL); /* makes the service write it again */
        free(st);
        load_token();
        current_token(tok, sizeof tok);
        status = http_once(path, post_body, blen, tok, max, body, len, j);
    }
    return status;
}

int http_request(const char *path, const char *post_body, size_t max, char **body, size_t *len)
{
    return http_job(path, post_body, post_body ? strlen(post_body) : 0, max, body, len, NULL);
}

/* ------------------------------------------------------------------ icon colour */

/* If the icon's edges are one solid colour, the tile can extend it so the icon
 * reads as full-bleed. Otherwise use a dimmed average. Same idea as the web UI. */
static void sample_icon(const unsigned char *px, int w, int h, Result *r)
{
    enum { N = 48, INSET = 10 };
    int edge_n = 0;
    double em[3] = { 0 }, all[4] = { 0 };
    unsigned char edge[4 * N][3]; /* per call: two workers run this concurrently */
    for (int y = 0; y < N; y++) {
        for (int x = 0; x < N; x++) {
            const unsigned char *p = px + ((size_t)(y * h / N) * w + (x * w / N)) * 4;
            if (p[3] < 220) continue;
            all[0] += p[0]; all[1] += p[1]; all[2] += p[2]; all[3]++;
            int ring = (x == INSET || x == N - 1 - INSET || y == INSET || y == N - 1 - INSET) &&
                       x >= INSET && x <= N - 1 - INSET && y >= INSET && y <= N - 1 - INSET;
            if (ring && edge_n < 4 * N) {
                memcpy(edge[edge_n++], p, 3);
                em[0] += p[0]; em[1] += p[1]; em[2] += p[2];
            }
        }
    }
    int ring_size = 4 * (N - 2 * INSET) - 4;
    r->sampled = 1;
    if (edge_n > ring_size * 0.85) {
        for (int c = 0; c < 3; c++) em[c] /= edge_n;
        double dev = 0;
        for (int i = 0; i < edge_n; i++)
            dev += fabs(edge[i][0] - em[0]) + fabs(edge[i][1] - em[1]) + fabs(edge[i][2] - em[2]);
        if (dev / edge_n < 30) {
            r->fullbleed = 1;
            for (int c = 0; c < 3; c++) r->rgb[c] = (unsigned char)(em[c] + 0.5);
            return;
        }
    }
    if (all[3] > 0) {
        for (int c = 0; c < 3; c++) r->rgb[c] = (unsigned char)(all[c] / all[3] * 0.6);
    } else {
        r->sampled = 0;
    }
}

/* ------------------------------------------------------------------ shrinking */

/* the pixels of a row that a new one covers, the first to the last, and how much of those two */
typedef struct { int x0, x1; float w0, w1; } Span;

/* Shrinks RGBA pixels to nw x nh (each no larger than the source) by averaging the area of the source each
 * new pixel covers. Colour is weighted by alpha, so the transparent pixels around an icon don't darken its
 * edges. The source comes a row at a time: a JPEG's rows as they're decoded (decode_rows), or shrink(). */
typedef struct {
    int w, nw, nh;
    float sx, sy;
    int y, oy;  /* the source row that comes next, and the new row it goes to */
    float *acc; /* that new row's source rows added up: each pixel's colour times its alpha, and its alpha */
    float *row; /* ...averaged across */
    Span *spans;
    unsigned char *out;
} Shrink;

/* k times a row of n pixels, added to acc */
static void add_row(float *acc, const unsigned char *px, int n, float k)
{
#ifdef __ARM_NEON
    /* two pixels at a time, each times (a, a, a, 1): exact in 16 bits */
    const uint8x8_t alphas = vcreate_u8(0xff070707ff030303u), one = vcreate_u8(0x0100000001000000u);
    const float32x4_t ks = vdupq_n_f32(k);
    for (; n >= 2; n -= 2, px += 8, acc += 8) {
        uint8x8_t p = vld1_u8(px);
        uint16x8_t v = vmull_u8(p, vorr_u8(vtbl1_u8(p, alphas), one));
        vst1q_f32(acc, vmlaq_f32(vld1q_f32(acc), vcvtq_f32_u32(vmovl_u16(vget_low_u16(v))), ks));
        vst1q_f32(acc + 4, vmlaq_f32(vld1q_f32(acc + 4), vcvtq_f32_u32(vmovl_u16(vget_high_u16(v))), ks));
    }
#endif
    for (; n > 0; n--, px += 4, acc += 4) {
        float a = k * px[3];
        acc[0] += a * px[0];
        acc[1] += a * px[1];
        acc[2] += a * px[2];
        acc[3] += a;
    }
}

/* acc averaged across into n pixels (w1 is 0 when the first is the last too) */
static void across(float *row, const float *acc, const Span *s, int n)
{
    for (; n > 0; n--, s++, row += 4) {
        const float *p = acc + (size_t)s->x0 * 4, *last = acc + (size_t)s->x1 * 4;
#ifdef __ARM_NEON
        float32x4_t v = vmlaq_n_f32(vmulq_n_f32(vld1q_f32(p), s->w0), vld1q_f32(last), s->w1);
        while ((p += 4) < last) v = vaddq_f32(v, vld1q_f32(p));
        vst1q_f32(row, v);
#else
        for (int c = 0; c < 4; c++) row[c] = s->w0 * p[c] + s->w1 * last[c];
        while ((p += 4) < last)
            for (int c = 0; c < 4; c++) row[c] += p[c];
#endif
    }
}

/* ...and as pixels: the colour divided by the alpha it was weighted with, the alpha by the area */
static void put_row(unsigned char *out, const float *row, int n, float area)
{
#ifdef __ARM_NEON
    /* Four at a time. 32-bit NEON has no division, but guesses at 1/a that two steps make good to a hair: a
     * value halfway between two (common in a picture halved) is helped over it, to be rounded up as below. */
    const float32x4_t half = vdupq_n_f32(0.5f + 1 / 4096.0f), per_area = vdupq_n_f32(1 / area);
    const uint32x4_t most = vdupq_n_u32(255);
    for (; n >= 4; n -= 4, row += 16, out += 16) {
        float32x4x4_t p = vld4q_f32(row);
        float32x4_t a = p.val[3], k = vrecpeq_f32(a);
        k = vmulq_f32(k, vrecpsq_f32(a, k));
        k = vmulq_f32(k, vrecpsq_f32(a, k)); /* (of no alpha at all: 0 x infinity, which is stored as 0) */
        uint32x4_t v = vminq_u32(vcvtq_u32_f32(vmlaq_f32(half, p.val[0], k)), most);
        v = vsliq_n_u32(v, vminq_u32(vcvtq_u32_f32(vmlaq_f32(half, p.val[1], k)), most), 8);
        v = vsliq_n_u32(v, vminq_u32(vcvtq_u32_f32(vmlaq_f32(half, p.val[2], k)), most), 16);
        v = vsliq_n_u32(v, vminq_u32(vcvtq_u32_f32(vmlaq_f32(half, a, per_area)), most), 24);
        vst1q_u8(out, vreinterpretq_u8_u32(v));
    }
#endif
    for (; n > 0; n--, row += 4, out += 4) {
        float a = row[3];
        for (int c = 0; c < 3; c++) out[c] = a > 0 ? (unsigned char)fminf(row[c] / a + 0.5f, 255) : 0;
        out[3] = (unsigned char)fminf(a / area + 0.5f, 255);
    }
}

/* For a w x h picture; 0: no memory. */
static int shrink_start(Shrink *s, int w, int h, int nw, int nh)
{
    *s = (Shrink){ .w = w, .nw = nw, .nh = nh, .sx = (float)w / nw, .sy = (float)h / nh };
    s->acc = calloc((size_t)w * 4, sizeof(float));
    s->row = malloc((size_t)nw * 4 * sizeof(float));
    s->spans = malloc((size_t)nw * sizeof(Span));
    s->out = malloc((size_t)nw * nh * 4);
    if (!s->acc || !s->row || !s->spans || !s->out) {
        free(s->acc);
        free(s->row);
        free(s->spans);
        free(s->out);
        return 0;
    }
    for (int ox = 0; ox < nw; ox++) {
        float fx0 = ox * s->sx, fx1 = fx0 + s->sx;
        int x0 = (int)fx0, x1 = (int)ceilf(fx1) - 1;
        if (x0 >= w) x0 = w - 1;
        if (x1 < x0) x1 = x0;
        if (x1 >= w) x1 = w - 1;
        s->spans[ox] = (Span){ x0, x1, fminf((float)(x0 + 1), fx1) - fx0, x1 > x0 ? fminf((float)(x1 + 1), fx1) - (float)x1 : 0 };
    }
    return 1;
}

/* the new row being added up is complete */
static void shrink_put(Shrink *s)
{
    across(s->row, s->acc, s->spans, s->nw);
    put_row(s->out + (size_t)s->oy++ * s->nw * 4, s->row, s->nw, s->sx * s->sy);
    memset(s->acc, 0, (size_t)s->w * 4 * sizeof(float));
}

/* The source's next row, shared between the new rows it overlaps (at most two when shrinking). */
static void shrink_row(Shrink *s, const unsigned char *px)
{
    float top = (float)s->y, bottom = top + 1;
    s->y++;
    while (s->oy < s->nh) {
        float end = (s->oy + 1) * s->sy;
        if (bottom < end) {
            add_row(s->acc, px, s->w, bottom - top);
            break;
        }
        add_row(s->acc, px, s->w, end - top);
        shrink_put(s);
        top = end;
        if (top >= bottom) break;
    }
}

/* No more rows: the shrunk picture (the caller's). */
static unsigned char *shrink_end(Shrink *s)
{
    if (s->oy < s->nh) shrink_put(s); /* float rounding left the last row open */
    free(s->acc);
    free(s->row);
    free(s->spans);
    return s->out;
}

/* ...of a picture that's whole in memory. NULL when out of memory. */
static unsigned char *shrink(const unsigned char *px, int w, int h, int nw, int nh)
{
    Shrink s;
    if (!shrink_start(&s, w, h, nw, nh)) return NULL;
    for (int y = 0; y < h; y++) shrink_row(&s, px + (size_t)y * w * 4);
    return shrink_end(&s);
}

/* ------------------------------------------------------------------ job queue */

typedef struct Done {
    Result r;
    struct Done *next;
} Done;

static SDL_cond *wake, *taken; /* taken: net_poll took a decoded picture, or one is done decoding (room for the next) */
static Job *jobs_head, *jobs_tail;
static Job *active[WORKERS];   /* what each worker is doing */
static Done *done_head, *done_tail;
static size_t waiting;         /* decoded pictures in the done list, bytes (held, under lock) */
static int decoding, decoding_whole; /* pictures being decoded now, and those of them decoded whole: one at most (under lock) */
static size_t decode_held;     /* what they hold, bytes (under lock) */
static NetStats stats;         /* (under lock) */
static SDL_Thread *threads[WORKERS], *events_thread;
static SDL_atomic_t running;
static Job events_job;
static struct { int tag; void (*fn)(Result *r); } preps[4]; /* net_prepare's */
static int npreps;
Uint32 net_event = (Uint32)-1;

static int same_picture(const Job *a, const Job *b)
{
    return a->kind == JOB_IMAGE && b->kind == JOB_IMAGE && a->tag == b->tag && a->index == b->index && a->generation == b->generation &&
           a->sample == b->sample && a->fit_w == b->fit_w && a->fit_h == b->fit_h && !strcmp(a->path, b->path);
}

/* Queues a job. Pictures wait behind everything else (a slow download shouldn't hold up the service's
 * answers), the ones wanted soonest first, in the order they were asked for. The same picture asked for
 * again while it waits isn't queued twice: it keeps its place, or goes ahead if it's wanted sooner now. */
static void push_job(Job *j)
{
    if (!j) return;
    j->fd = -1;
    j->queued_at = SDL_GetTicks();
    SDL_LockMutex(lock);
    for (Job **p = &jobs_head, *prev = NULL; *p; prev = *p, p = &(*p)->next) {
        if (!same_picture(*p, j)) continue;
        Job *had = *p;
        if (had->prio >= j->prio) { /* (it keeps its place) */
            SDL_UnlockMutex(lock);
            free(j->post);
            free(j);
            return;
        }
        *p = had->next; /* sooner now: queued again, below */
        if (jobs_tail == had) jobs_tail = prev;
        j->queued_at = had->queued_at;
        free(had->post);
        free(had);
        break;
    }
    Job **p = &jobs_head;
    if (j->kind != JOB_IMAGE) while (*p && (*p)->kind != JOB_IMAGE) p = &(*p)->next;
    else while (*p && ((*p)->kind != JOB_IMAGE || (*p)->prio >= j->prio)) p = &(*p)->next;
    j->next = *p;
    *p = j;
    if (!j->next) jobs_tail = j;
    SDL_CondBroadcast(wake); /* (all of them: the actions' worker leaves a picture to the others) */
    SDL_UnlockMutex(lock);
}

/* r goes to the main thread (net_poll), which is woken for it; 0: no memory to (it never comes) */
static int deliver(Result *r)
{
    Done *d = calloc(1, sizeof *d);
    if (!d) return 0;
    d->r = *r;
    SDL_LockMutex(lock);
    if (done_tail) done_tail->next = d; else done_head = d;
    done_tail = d;
    SDL_UnlockMutex(lock);
    /* wake the render loop, which sleeps while nothing is animating */
    SDL_Event e = { 0 };
    e.type = net_event;
    SDL_PushEvent(&e);
    return 1;
}

/* a decoded picture's room among those waiting, given back */
static void give_back(size_t held)
{
    if (!held) return;
    SDL_LockMutex(lock);
    waiting -= held;
    SDL_CondBroadcast(taken);
    SDL_UnlockMutex(lock);
}

/* A worker is done with j: its answer goes to the main thread, unless net_drop dropped it on its way. */
static void finish(int w, Job *j, Result *r)
{
    SDL_LockMutex(lock);
    active[w] = NULL;
    if (j->kind == JOB_WAKE) waking = 0;
    int dropped = SDL_AtomicGet(&j->cancel);
    if (j->kind == JOB_IMAGE) stats.cancelled += dropped, stats.late += j->late;
    SDL_UnlockMutex(lock);
    if (dropped || !deliver(r)) {
        give_back(r->held);
        r->held = 0;
        net_result_free(r);
    }
}

/* the size a picture is kept at: no larger than it's drawn (just covering fit_w x fit_h), nor than a
 * texture can be (MAX_TEX a side) */
static void kept_size(const Job *j, int w, int h, int *kw, int *kh)
{
    float s = j->fit_w > 0 ? fmaxf((float)j->fit_w / w, (float)j->fit_h / h) : 1;
    *kw = w, *kh = h;
    if (s < 1) {
        *kw = (int)lroundf(w * s), *kh = (int)lroundf(h * s);
        if (*kw < j->fit_w) *kw = j->fit_w;
        if (*kh < j->fit_h) *kh = j->fit_h;
    }
    if (*kw > MAX_TEX || *kh > MAX_TEX) {
        float k = fminf((float)MAX_TEX / *kw, (float)MAX_TEX / *kh);
        *kw = (int)lroundf(*kw * k), *kh = (int)lroundf(*kh * k);
        if (*kw < 1) *kw = 1;
        if (*kh < 1) *kh = 1;
    }
}

/* Waits for the room to decode a picture: for what's kept of it, among the decoded ones waiting; and for what it
 * holds meanwhile (need, kept included), beside the others being decoded, of which only one is decoded whole.
 * 0: it was dropped meanwhile, or Home+ is closing. */
static int decode_begin(Job *j, size_t kept, size_t need, int whole)
{
    int wanted, full;
    SDL_LockMutex(lock);
    for (;;) {
        wanted = SDL_AtomicGet(&running) && !SDL_AtomicGet(&j->cancel);
        full = (waiting && waiting + kept > WAITING_BUDGET) || (decode_held && decode_held + need > DECODE_BUDGET) ||
               (whole && decoding_whole);
        if (!wanted || !full) break;
        SDL_CondWait(taken, lock);
    }
    if (wanted) {
        waiting += kept; /* (held for it now: given back if it fails) */
        decode_held += need;
        decoding_whole += whole;
        if (++decoding > stats.decoding) stats.decoding = decoding;
        if (waiting > stats.waiting_peak) stats.waiting_peak = waiting;
        if (decode_held > stats.decode_peak) stats.decode_peak = decode_held;
    }
    SDL_UnlockMutex(lock);
    return wanted;
}

static void decode_end(Result *r, size_t kept, size_t need, int whole, Uint32 took)
{
    SDL_LockMutex(lock);
    decoding--;
    decoding_whole -= whole;
    decode_held -= need;
    if (r->rgba) {
        r->held = kept;
        stats.pictures++;
        stats.by_rows += !whole;
        if (took > stats.decode_ms) stats.decode_ms = (float)took;
    } else {
        waiting -= kept;
    }
    SDL_CondBroadcast(taken);
    SDL_UnlockMutex(lock);
}

static void refuse(void)
{
    SDL_LockMutex(lock);
    stats.refused++;
    SDL_UnlockMutex(lock);
}

/* jpeg's rows into a picture of kw x kh, shrunk as they come if they're larger. NULL: the file is broken, there's no
 * memory, or the picture was dropped on the way. */
static unsigned char *read_rows(Job *j, Jpeg *jpeg, int kw, int kh)
{
    int as_is = jpeg->w == kw && jpeg->h == kh, y = 0;
    unsigned char *out = NULL, *row = malloc((size_t)jpeg->w * 4 * (as_is ? jpeg->h : 1));
    Shrink s = { 0 };
    if (!row || (!as_is && !shrink_start(&s, jpeg->w, jpeg->h, kw, kh))) {
        free(row);
        return NULL;
    }
    while (y < jpeg->h && !SDL_AtomicGet(&j->cancel) && jpeg_row(jpeg, as_is ? row + (size_t)y * kw * 4 : row)) {
        if (!as_is) shrink_row(&s, row);
        y++;
    }
    if (as_is) {
        out = row;
    } else {
        out = shrink_end(&s);
        free(row);
    }
    if (y == jpeg->h) return out;
    free(out);
    return NULL;
}

/* A JPEG into r->rgba by the TV's own library (jpeg.h), if it's one for it and it goes well. */
static void decode_rows(Job *j, Result *r, const unsigned char *body, size_t len, int kw, int kh)
{
    Jpeg *jpeg = jpeg_open(body, len, kw, kh);
    if (!jpeg) return;
    size_t kept = (size_t)kw * kh * 4, need = kept + jpeg->holds;
    if (need <= DECODE_BUDGET && decode_begin(j, kept, need, 0)) {
        Uint32 t0 = SDL_GetTicks();
        r->rgba = read_rows(j, jpeg, kw, kh);
        r->w = kw;
        r->h = kh;
        jpeg_close(jpeg); /* (what it holds is freed before another picture gets its room) */
        decode_end(r, kept, need, 0, SDL_GetTicks() - t0);
    } else {
        jpeg_close(jpeg);
    }
}

static void decode_pixels(const Job *j, Result *r, const unsigned char *body, size_t len);

/* A picture into r->rgba, shrunk to what it's drawn at; left NULL (the picture fails: the glow, or
 * none) when it doesn't decode, is too big to (MAX_SIDE, MAX_PIXELS, DECODE_BUDGET), or is dropped
 * while it waits for room among the decoded pictures waiting. */
static void decode_image(Job *j, Result *r, const unsigned char *body, size_t len)
{
    int w = 0, h = 0, n, kw, kh;
    if (!stbi_info_from_memory(body, (int)len, &w, &h, &n) || w < 1 || h < 1) return; /* (not a picture: stb lets a GIF have no pixels) */
    if (w > MAX_SIDE || h > MAX_SIDE || (long)w * h > MAX_PIXELS) {
        refuse();
        return;
    }
    kept_size(j, w, h, &kw, &kh);
    if (!j->sample) decode_rows(j, r, body, len, kw, kh); /* (an icon's colour is taken from all its pixels: sample_icon) */
    if (r->rgba || SDL_AtomicGet(&j->cancel)) return;
    size_t kept = (size_t)kw * kh * 4, need = (size_t)w * h * 4 + (kw != w || kh != h ? kept : 0);
    if (need > DECODE_BUDGET) {
        refuse();
        return;
    }
    if (!decode_begin(j, kept, need, 1)) return;
    Uint32 t0 = SDL_GetTicks();
    decode_pixels(j, r, body, len);
    decode_end(r, kept, need, 1, SDL_GetTicks() - t0);
}

/* (decode_image's work, by stb: a picture whole) */
static void decode_pixels(const Job *j, Result *r, const unsigned char *body, size_t len)
{
    int n;
    r->rgba = stbi_load_from_memory(body, (int)len, &r->w, &r->h, &n, 4);
    if (!r->rgba) return;
    if (j->sample) sample_icon(r->rgba, r->w, r->h, r);
    /* bigger than it's ever drawn: shrink to just cover the fit box */
    float s = j->fit_w > 0 ? fmaxf((float)j->fit_w / r->w, (float)j->fit_h / r->h) : 1;
    if (s < 1) {
        int nw = (int)lroundf(r->w * s), nh = (int)lroundf(r->h * s);
        if (nw < j->fit_w) nw = j->fit_w;
        if (nh < j->fit_h) nh = j->fit_h;
        unsigned char *small = shrink(r->rgba, r->w, r->h, nw, nh);
        if (small) {
            stbi_image_free(r->rgba);
            r->rgba = small; /* malloc'd like stb's own buffers: net_result_free frees either */
            r->w = nw;
            r->h = nh;
        }
    }
    /* still too long for a texture (a 10000 x 200 banner covers the box as it is): shrunk to fit MAX_TEX */
    if (r->w > MAX_TEX || r->h > MAX_TEX) {
        float k = fminf((float)MAX_TEX / r->w, (float)MAX_TEX / r->h);
        int nw = (int)lroundf(r->w * k), nh = (int)lroundf(r->h * k);
        if (nw < 1) nw = 1;
        if (nh < 1) nh = 1;
        unsigned char *small = shrink(r->rgba, r->w, r->h, nw, nh);
        stbi_image_free(r->rgba); /* (no memory to shrink it: no picture, rather than a black one) */
        r->rgba = small;
        r->w = nw;
        r->h = nh;
    }
}

/* Runs luna-send directly (no shell) as fallback when libluna-service2 isn't available. */
static char *run_luna_send(const char *uri, const char *payload, const char *wait_ms, int *exit_ok)
{
    int pfd[2];
    if (exit_ok) *exit_ok = 0;
    if (pipe(pfd) != 0) return NULL;
    pid_t pid = fork();
    if (pid < 0) {
        close(pfd[0]);
        close(pfd[1]);
        return NULL;
    }
    if (pid == 0) {
        close(pfd[0]);
        dup2(pfd[1], STDOUT_FILENO);
        dup2(pfd[1], STDERR_FILENO);
        close(pfd[1]);
        char *argv[] = { "luna-send", "-n", "1", "-w", (char *)wait_ms, (char *)uri, (char *)payload, NULL };
        execvp("luna-send", argv);
        _exit(127);
    }
    close(pfd[1]);
    size_t cap = 4096, n = 0;
    char *out = malloc(cap + 1);
    ssize_t k;
    char sink[256];
    while ((k = read(pfd[0], out && n < cap ? out + n : sink, out && n < cap ? cap - n : sizeof sink)) > 0) {
        if (out && n < cap) n += (size_t)k;
    }
    close(pfd[0]);
    int st = 0;
    while (waitpid(pid, &st, 0) < 0 && errno == EINTR) {
    }
    if (exit_ok) *exit_ok = WIFEXITED(st) && WEXITSTATUS(st) == 0;
    if (out) out[n] = 0;
    return out;
}

/* j's work, its answer into *res */
static void run_job(Job *j, Result *res)
{
    Result r = { 0 };
    r.kind = j->kind;
    r.tag = j->tag;
    r.index = j->index;
    r.generation = j->generation;

    if (j->kind == JOB_LUNA) {
        /* the bus directly, as our app id; luna-send only where that's unavailable */
        char *reply = NULL;
        int rc = luna_call(j->path, j->post ? j->post : "{}", 20000, &reply);
        if (rc >= 0) {
            r.body = reply ? reply : strdup("");
            r.status = rc == 1 ? 200 : 0;
            *res = r;
            return;
        }
        char *out = run_luna_send(j->path, j->post ? j->post : "{}", "20000", NULL);
        luna_diag("luna-send %s -> %.300s", j->path, out ? out : "");
        r.body = out;
        r.status = out && (strstr(out, "\"returnValue\":true") || strstr(out, "\"returnValue\": true")) ? 200 : 0;
        *res = r;
        return;
    }
    if (j->kind == JOB_WAKE) {
        /* any call starts a webOS service; ping it on the bus, else with luna-send */
        int rc = luna_call("luna://" SERVICE_ID "/ping", "{}", 8000, NULL);
        if (rc < 0) {
            int ok = 0;
            char *out = run_luna_send("luna://" SERVICE_ID "/ping", "{}", "5000", &ok);
            free(out);
            rc = ok;
        }
        r.status = rc == 1 ? 200 : 0;
        *res = r;
        return;
    }

    char *body = NULL;
    size_t len = 0;
    int image = j->kind == JOB_IMAGE;
    r.status = http_job(j->path, j->kind == JOB_POST ? (j->post ? j->post : "{}") : NULL, j->post ? j->post_len : j->kind == JOB_POST ? 2 : 0, image ? MAX_IMAGE_BODY : MAX_JSON_BODY, &body, &len, j);
    if (image) {
        if (r.status == 200 && body && len && !SDL_AtomicGet(&j->cancel)) decode_image(j, &r, (unsigned char *)body, len);
        free(body);
        for (int i = 0; i < npreps && r.rgba && !SDL_AtomicGet(&j->cancel); i++)
            if (preps[i].tag == j->tag) preps[i].fn(&r); /* (the decode is over: another picture's goes on meanwhile) */
    } else {
        r.body = body;
    }
    *res = r;
}

/* The job worker w takes next (before: the one ahead of it in the queue), or NULL: it waits. Pictures are behind
 * everything else in the queue: one at its head means only pictures. */
static Job *next_job(int w, Job **before)
{
    Job *j = jobs_head;
    *before = NULL;
    if (w == 0) return j && j->kind != JOB_IMAGE ? j : NULL;
    if (w == WORKERS - 1) while (j && j->kind != JOB_IMAGE) *before = j, j = j->next;
    return j;
}

static int worker(void *arg)
{
    int w = (int)(intptr_t)arg;
    for (;;) {
        SDL_LockMutex(lock);
        Job *j = NULL, *before = NULL;
        while (SDL_AtomicGet(&running) && !(j = next_job(w, &before))) SDL_CondWait(wake, lock);
        if (!SDL_AtomicGet(&running)) {
            SDL_UnlockMutex(lock);
            return 0;
        }
        *(before ? &before->next : &jobs_head) = j->next;
        if (jobs_tail == j) jobs_tail = before;
        active[w] = j;
        float waited = (float)(SDL_GetTicks() - j->queued_at);
        float *most = j->kind == JOB_IMAGE ? &stats.picture_wait_ms : &stats.action_wait_ms;
        if (waited > *most) *most = waited;
        SDL_UnlockMutex(lock);
        Result r;
        run_job(j, &r);
        finish(w, j, &r);
        free(j->post);
        free(j);
    }
}

void net_start(void)
{
    net_event = SDL_RegisterEvents(1);
    luna_setup();
    const char *port = getenv("HOMEPLUS_PORT"), *deadline = getenv("HOMEPLUS_NET_DEADLINE_MS");
    if (port && atoi(port) > 0) service_port = atoi(port);
    if (deadline && atoi(deadline) > 0) deadline_ms = image_deadline_ms = (Uint32)atoi(deadline);
    lock = SDL_CreateMutex();
    wake = SDL_CreateCond();
    taken = SDL_CreateCond();
    /* the token sits next to the binary on the TV; HOMEPLUS_TOKEN_FILE for the desktop preview */
    const char *env = getenv("HOMEPLUS_TOKEN_FILE");
    char *base = env ? NULL : SDL_GetBasePath();
    snprintf(token_path, sizeof token_path, "%s%s", env ? env : base ? base : "./", env ? "" : "api-token");
    SDL_free(base);
    token_lock = SDL_CreateMutex();
    load_token();
    SDL_AtomicSet(&running, 1);
    waking = 0, woke_at = 0;
    events_job.fd = -1;
    events_job.held = 1;
    SDL_AtomicSet(&events_job.cancel, 0);
    events_thread = NULL;
    for (int i = 0; i < WORKERS; i++) threads[i] = SDL_CreateThread(worker, "homeplus-net", (void *)(intptr_t)i);
}

/* The service's events (the remote's Settings key while Home+ is in front): a request it answers
 * when one happens, or after a minute or so, kept open by a thread of its own. Each answer arrives in
 * net_poll as a JSON result with this tag. */
static int events_tag;

static int events_loop(void *arg)
{
    (void)arg;
    while (SDL_AtomicGet(&running)) {
        Result r = { 0 };
        r.kind = JOB_JSON;
        r.tag = events_tag;
        r.status = http_job("/api/events?wait=" EVENTS_WAIT, NULL, 0, MAX_JSON_BODY, &r.body, NULL, &events_job);
        if (!SDL_AtomicGet(&running)) {
            free(r.body);
            break;
        }
        if (r.status == 200 && r.body && strstr(r.body, "\"events\":[\"") && deliver(&r)) continue;
        free(r.body);
        if (r.status != 200) { /* the service isn't up yet; wake promptly on net_stop */
            SDL_LockMutex(lock);
            if (SDL_AtomicGet(&running)) SDL_CondWaitTimeout(wake, lock, 500);
            SDL_UnlockMutex(lock);
        }
    }
    return 0;
}

void net_events(int tag)
{
    if (events_tag) return;
    events_tag = tag;
    events_thread = SDL_CreateThread(events_loop, "homeplus-events", NULL);
}

void net_stop(void)
{
    SDL_LockMutex(lock);
    SDL_AtomicSet(&running, 0);
    SDL_AtomicSet(&events_job.cancel, 1);
    if (events_job.fd >= 0) shutdown(events_job.fd, SHUT_RDWR);
    SDL_CondBroadcast(wake);
    SDL_CondBroadcast(taken);
    for (int i = 0; i < WORKERS; i++)
        if (active[i] && active[i]->fd >= 0) shutdown(active[i]->fd, SHUT_RDWR); /* (a picture downloading) */
    SDL_UnlockMutex(lock);
    for (int i = 0; i < WORKERS; i++) SDL_WaitThread(threads[i], NULL);
    if (events_thread) {
        SDL_WaitThread(events_thread, NULL);
        events_thread = NULL;
    }
    events_tag = 0;
    SDL_LockMutex(lock);
    while (jobs_head) {
        Job *j = jobs_head;
        jobs_head = j->next;
        free(j->post);
        free(j);
    }
    jobs_tail = NULL;
    while (done_head) {
        Done *d = done_head;
        done_head = d->next;
        d->r.held = 0;
        net_result_free(&d->r);
        free(d);
    }
    done_tail = NULL;
    waiting = 0;
    SDL_UnlockMutex(lock);
}

static Job *new_job(JobKind kind, const char *path, int tag, int index, int generation)
{
    Job *j = calloc(1, sizeof *j);
    if (!j) return NULL;
    j->kind = kind;
    j->tag = tag;
    j->index = index;
    j->generation = generation;
    if (path) snprintf(j->path, sizeof j->path, "%s", path);
    return j;
}

void net_get_json(const char *path, int tag, int index, int generation)
{
    push_job(new_job(JOB_JSON, path, tag, index, generation));
}

void net_post_for(const char *path, const char *body, int tag, int index, int generation)
{
    Job *j = new_job(JOB_POST, path, tag, index, generation);
    if (!j) return;
    j->post = body ? strdup(body) : NULL;
    j->post_len = j->post ? strlen(j->post) : 0;
    push_job(j);
}

void net_post(const char *path, const char *body, int tag) { net_post_for(path, body, tag, 0, 0); }

void net_post_data(const char *path, unsigned char *data, size_t len)
{
    Job *j = new_job(JOB_POST, path, 0, 0, 0);
    if (!j) {
        free(data);
        return;
    }
    j->post = (char *)data;
    j->post_len = len;
    push_job(j);
}

void net_get_image(const char *path, int tag, int index, int generation, int sample, int fit_w, int fit_h, int prio)
{
    Job *j = new_job(JOB_IMAGE, path, tag, index, generation);
    if (!j) return;
    j->sample = sample;
    j->fit_w = fit_w;
    j->fit_h = fit_h;
    j->prio = prio;
    push_job(j);
}

void net_bump(int tag, int index, int generation)
{
    SDL_LockMutex(lock);
    Job **first = &jobs_head, *prev = NULL; /* first: where the pictures start */
    while (*first && (*first)->kind != JOB_IMAGE) first = &(*first)->next;
    for (Job **p = first; *p; prev = *p, p = &(*p)->next) {
        Job *j = *p;
        if (j->kind != JOB_IMAGE || j->tag != tag || j->index != index || j->generation != generation) continue;
        j->prio = PRIO_NOW; /* (what's asked for now from here on goes after it) */
        if (p != first) {
            *p = j->next;
            if (jobs_tail == j) jobs_tail = prev;
            j->next = *first;
            *first = j;
        }
        break;
    }
    SDL_UnlockMutex(lock);
}

int net_drop(int tag, int index, int generation)
{
    int n = 0;
    SDL_LockMutex(lock);
    for (Job **p = &jobs_head, *prev = NULL; *p;) {
        Job *j = *p;
        if (j->kind == JOB_IMAGE && j->tag == tag && (index < 0 || j->index == index) && j->generation == generation) {
            *p = j->next;
            if (jobs_tail == j) jobs_tail = prev;
            free(j->post);
            free(j);
            n++;
        } else {
            prev = j;
            p = &j->next;
        }
    }
    /* ...on their way: the download stops (its connection shut, so the service sees it go), and what
     * came of it is never decoded nor answered (finish) */
    for (int i = 0; i < WORKERS; i++) {
        Job *j = active[i];
        if (!j || j->kind != JOB_IMAGE || j->tag != tag || (index >= 0 && j->index != index) || j->generation != generation) continue;
        if (SDL_AtomicGet(&j->cancel)) continue;
        SDL_AtomicSet(&j->cancel, 1);
        if (j->fd >= 0) shutdown(j->fd, SHUT_RDWR);
        SDL_CondBroadcast(taken); /* (one waiting for room gives up) */
        n++;
    }
    /* ...and answered, but not yet taken (net_poll): never taken, their room among those waiting given back */
    Done *gone = NULL;
    for (Done **p = &done_head, *prev = NULL; *p;) {
        Done *d = *p;
        if (d->r.kind == JOB_IMAGE && d->r.tag == tag && (index < 0 || d->r.index == index) && d->r.generation == generation) {
            *p = d->next;
            if (done_tail == d) done_tail = prev;
            if (d->r.held) {
                waiting -= d->r.held;
                SDL_CondBroadcast(taken);
            }
            d->next = gone;
            gone = d;
            n++;
        } else {
            prev = d;
            p = &d->next;
        }
    }
    SDL_UnlockMutex(lock);
    while (gone) { /* (their pixels freed outside the lock) */
        Done *d = gone;
        gone = d->next;
        d->r.held = 0;
        net_result_free(&d->r);
        free(d);
    }
    return n;
}

void net_luna(const char *uri, const char *payload, int tag)
{
    Job *j = new_job(JOB_LUNA, uri, tag, 0, 0);
    if (!j) return;
    j->post = payload ? strdup(payload) : NULL;
    push_job(j);
}

/* One ping at a time, and one a second at most: it waits on the bus, and a worker with it, until the service is up. */
void net_wake_service(int tag)
{
    Uint32 now = SDL_GetTicks();
    SDL_LockMutex(lock);
    int go = !waking && (!woke_at || now - woke_at >= 1000);
    if (go) waking = 1, woke_at = now ? now : 1;
    SDL_UnlockMutex(lock);
    if (go) push_job(new_job(JOB_WAKE, NULL, tag, 0, 0));
}

int net_poll(Result *out, int big)
{
    SDL_LockMutex(lock);
    Done *d = done_head, *before = NULL;
    while (d && !big && NET_BIG(&d->r)) before = d, d = d->next;
    if (d) {
        if (before) before->next = d->next;
        else done_head = d->next;
        if (done_tail == d) done_tail = before;
        if (d->r.held) { /* taken: room for the next picture */
            waiting -= d->r.held;
            SDL_CondBroadcast(taken);
        }
    }
    SDL_UnlockMutex(lock);
    if (!d) return 0;
    *out = d->r;
    out->held = 0;
    free(d);
    return 1;
}

void net_result_free(Result *r)
{
    free(r->body);
    if (r->rgba) stbi_image_free(r->rgba);
    free(r->prep);
    r->body = NULL;
    r->rgba = NULL;
    r->prep = NULL;
}

void net_prepare(int tag, void (*prepare)(Result *r))
{
    if (npreps < (int)(sizeof preps / sizeof *preps)) preps[npreps].tag = tag, preps[npreps++].fn = prepare;
}

void net_stats(NetStats *out)
{
    memset(out, 0, sizeof *out);
    if (!lock) return; /* (not started yet) */
    SDL_LockMutex(lock);
    *out = stats;
    memset(&stats, 0, sizeof stats);
    SDL_UnlockMutex(lock);
}

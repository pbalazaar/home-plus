/* Home+ native: the shader programs kept on disk. See programs.h. */
#include "programs.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <SDL.h>

#define MAGIC 0x50535048u /* "HPSP" */
#define LAYOUT 1u

typedef struct { /* (the TV's own byte order: the file never leaves it) */
    uint32_t magic, layout;
    uint64_t sum, key; /* sum: of all that's after it */
    uint32_t tries, n; /* tries: how often they went wrong, for this key */
} Head;

typedef struct {
    uint32_t format, len;
} Entry;

static struct {
    uint64_t key;
    unsigned char *file; /* NULL: nothing to try */
    size_t len;
    SavedProgram p[PROGRAMS_N];
    int n, marked, wanted;
    uint32_t tries;
    char mark[600];
} P;

uint64_t programs_hash(uint64_t h, const void *p, size_t n)
{
    const unsigned char *b = p;
    if (!h) h = 14695981039346656037ULL;
    for (size_t i = 0; i < n; i++) h = (h ^ b[i]) * 1099511628211ULL;
    return h;
}

/* The same, four bytes at a time: the file may be some hundred KB, and this is in the start. Any one word that differs shows. */
static uint64_t sum_of(const unsigned char *b, size_t n)
{
    uint64_t h = 14695981039346656037ULL;
    size_t i = 0;
    for (; i + 4 <= n; i += 4) {
        uint32_t w;
        memcpy(&w, b + i, 4);
        h = (h ^ w) * 1099511628211ULL;
    }
    return programs_hash(h, b + i, n - i);
}

#define SUMMED offsetof(Head, key)

static unsigned char *read_file(const char *path, size_t *len)
{
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return NULL;
    off_t size = lseek(fd, 0, SEEK_END);
    unsigned char *b = size >= (off_t)sizeof(Head) && size <= PROGRAMS_MAX ? malloc((size_t)size) : NULL;
    size_t n = 0;
    if (b) lseek(fd, 0, SEEK_SET);
    while (b && n < (size_t)size) {
        ssize_t k = read(fd, b + n, (size_t)size - n);
        if (k < 0 && errno == EINTR) continue;
        if (k <= 0) break;
        n += (size_t)k;
    }
    close(fd);
    if (b && n < (size_t)size) {
        free(b);
        b = NULL;
    }
    *len = n;
    return b;
}

/* What's in the file, if all of it is as it was written, for this key */
static int parse(int n)
{
    Head h;
    memcpy(&h, P.file, sizeof h);
    if (h.magic != MAGIC || h.layout != LAYOUT || h.key != P.key || h.n != (uint32_t)n) return 0;
    size_t at = sizeof h + (size_t)n * sizeof(Entry);
    if (at > P.len || sum_of(P.file + SUMMED, P.len - SUMMED) != h.sum) return 0;
    for (int i = 0; i < n; i++) {
        Entry e;
        memcpy(&e, P.file + sizeof h + (size_t)i * sizeof e, sizeof e);
        if (e.len > P.len - at) return 0;
        P.p[i] = (SavedProgram){ e.format, e.len, P.file + at };
        at += e.len;
    }
    P.tries = h.tries;
    return at == P.len;
}

static void let_go(void)
{
    free(P.file);
    P.file = NULL;
    memset(P.p, 0, sizeof P.p);
}

int programs_open(uint64_t key, int n)
{
    let_go();
    P.key = key;
    P.n = n;
    P.tries = 0;
    P.marked = 0;
    P.wanted = 1;
    if (n > PROGRAMS_N) return P.wanted = 0;
    char path[600];
    const char *env = getenv("HOMEPLUS_SHADERS_FILE"); /* (tests, the preview) */
    char *base = env ? NULL : SDL_GetBasePath();
    snprintf(path, sizeof path, "%s%s", env ? env : base ? base : "./", env ? "" : "shaders.bin");
    SDL_free(base);
    snprintf(P.mark, sizeof P.mark, "%.580s%s", env ? env : "/tmp/homeplus-shaders", ".trying");

    P.file = read_file(path, &P.len);
    if (!P.file || !parse(n)) {
        let_go();
        P.tries = 0;
        unlink(P.mark); /* (it was about other programs than those saved next) */
        return 0;
    }
    if (P.tries >= PROGRAMS_TRIES) {
        let_go();
        return P.wanted = 0;
    }
    int fd = open(P.mark, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
    if (fd < 0) { /* the start before didn't get past them (or there's no telling, then): compiled this time, and saved anew */
        if (errno == EEXIST) P.marked = 1, P.tries++;
        else P.wanted = 0;
        let_go();
        return 0;
    }
    close(fd);
    P.marked = 1;
    P.wanted = 0;
    return 1;
}

int programs_get(int i, SavedProgram *out)
{
    if (!P.file || i < 0 || i >= P.n || !P.p[i].len) return 0; /* (0 bytes: the driver had none to give) */
    *out = P.p[i];
    return 1;
}

void programs_refused(void)
{
    if (!P.file) return;
    P.tries++;
    P.wanted = 1;
    let_go(); /* (the rest would be too, most likely: they're compiled) */
}

int programs_wanted(void) { return P.wanted; }

void programs_settled(void)
{
    let_go();
    if (P.marked) unlink(P.mark);
    P.marked = 0;
}

unsigned char *programs_pack(const SavedProgram *p, int n, size_t *len)
{
    int give_up = P.tries >= PROGRAMS_TRIES; /* (then the file only says so) */
    size_t size = sizeof(Head) + (size_t)n * sizeof(Entry);
    for (int i = 0; i < n && !give_up; i++) {
        if (p[i].len > PROGRAMS_MAX - size) return NULL;
        size += p[i].len;
    }
    unsigned char *b = size <= PROGRAMS_MAX ? malloc(size) : NULL;
    if (!b) return NULL;
    Head h = { MAGIC, LAYOUT, 0, P.key, P.tries, (uint32_t)n };
    size_t at = sizeof h + (size_t)n * sizeof(Entry);
    memcpy(b, &h, sizeof h);
    for (int i = 0; i < n; i++) {
        Entry e = { p[i].format, give_up ? 0 : p[i].len };
        memcpy(b + sizeof h + (size_t)i * sizeof e, &e, sizeof e);
        if (e.len) memcpy(b + at, p[i].data, e.len);
        at += e.len;
    }
    h.sum = sum_of(b + SUMMED, size - SUMMED);
    memcpy(b, &h, sizeof h);
    *len = size;
    return b;
}

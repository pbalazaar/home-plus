/* Home+'s service: the last answers of servers elsewhere, given at once while they're asked again. See kept.h.
 *
 * The file is lines: what it is, then two for each answer, "<whose> <when, s> <key>" and the answer, which is JSON
 * without a line break in it. So a start reads it without parsing the answers nobody asks for. */
#include "kept.h"

#include "util.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define FILE_NAME  "top-shelf"
#define FILE_IS    "Home+ lists 1"
#define MOST       24                    /* answers; the one asked for longest ago goes */
#define MOST_BYTES (512 * 1024)          /* of them all */
#define TOO_OLD_S  (30LL * 24 * 3600)    /* in the file */
#define AGAIN_MS   10000                 /* a return to Home+ asks for the same list two or three times */
#define RETRY_MS   10000                 /* one that couldn't be had is asked for again after so long, as the TV starts; */
#define STARTING_MS (2 * 60 * 1000)      /* once it has been on for so long, after twice as long each time, */
#define RETRY_MOST 6                     /* so many times as long at most, */
#define FAILING_MS (10 * 60 * 1000)      /* until nobody has wanted it for so long. The last one is given for so long as well */
#define SOON_MS    5000                  /* the file is written so long after a change, */
#define WRITE_MS   (60 * 1000)           /* and so long after it was last written at least */

typedef struct Waiter {
    struct Waiter *next;
    KeptCb cb;
    void *ctx;
} Waiter;

typedef struct List {
    struct List *next; /* the last one asked for first */
    Kept *kept;
    char *key;
    char whose[41];
    char *text;             /* NULL: none */
    int64_t at;             /* when it came, by the clock, s */
    int64_t asked, failing; /* when it was last asked for, and since when that has failed (monotonic; 0: it hasn't been, in this run) */
    int64_t wanted;         /* when someone last wanted it (monotonic) */
    int alone;              /* it was last asked for by itself (on_retry), and nobody has wanted it since */
    unsigned number;        /* the question under way (0: none) */
    int giving;             /* it's asked for as it's given: an answer that comes at once is the one given */
    int gave_part;          /* the last one given wasn't whole, or was none */
    int again;              /* asked anew since whose it is changed under way */
    LoopTimerId retry;
    int wait;               /* its last wait, ms (0: the last answer was whole) */
    Waiter *waiters;
} List;

typedef struct Write Write;

struct Kept {
    KeptOpts o;
    char *file;
    List *lists;
    unsigned numbers;
    int loaded, dirty;
    int64_t started, wrote;
    LoopTimerId write_timer;
    Write *write;  /* the one under way to this file, */
    Write *writes; /* and all of them: another person's may be too */
};

static void ask(List *l);
static void write_later(Kept *k);

/* ------------------------------------------------------------------ the lists */

static void drop_text(List *l)
{
    if (!l->text) return;
    free(l->text);
    l->text = NULL;
    l->failing = 0;
    write_later(l->kept);
}

static void no_retry(List *l)
{
    if (l->retry) loop_timer_cancel(l->kept->o.loop, l->retry), l->retry = 0;
}

static void list_free(List *l)
{
    no_retry(l);
    free(l->key);
    free(l->text);
    free(l);
}

static List *look(const Kept *k, const char *key)
{
    List *l = k->lists;
    while (l && strcmp(l->key, key)) l = l->next;
    return l;
}

static List *find(Kept *k, const char *key)
{
    for (List **p = &k->lists; *p; p = &(*p)->next) {
        List *l = *p;
        if (strcmp(l->key, key)) continue;
        *p = l->next;
        l->next = k->lists;
        k->lists = l;
        return l;
    }
    return NULL;
}

/* The ones asked for longest ago go, beyond what's kept; not one that's being asked for */
static void trim(Kept *k)
{
    int n = 0;
    size_t bytes = 0;
    for (List **p = &k->lists; *p;) {
        List *l = *p;
        bytes += l->text ? strlen(l->text) : 0;
        if ((++n > MOST || bytes > MOST_BYTES) && l != k->lists && !l->number && !l->waiters) {
            *p = l->next;
            list_free(l);
        } else {
            p = &l->next;
        }
    }
}

static List *list_new(Kept *k, const char *key)
{
    List *l = calloc(1, sizeof *l);
    if (!l || !(l->key = strdup(key))) {
        free(l);
        return NULL;
    }
    l->kept = k;
    l->next = k->lists;
    k->lists = l;
    return l;
}

/* A key that can stand in a line of the file */
static int plain(const char *key)
{
    size_t n = strspn(key, "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789._-:");
    return n && n <= 200 && !key[n];
}

/* ------------------------------------------------------------------ the file */

static const char *file_path(Kept *k)
{
    if (!k->file && k->o.file) k->file = strdup(k->o.file);
    if (!k->file) {
        char path[1100];
        const char *dir = config_dir_path();
        if (dir && snprintf(path, sizeof path, "%s/" FILE_NAME, dir) < (int)sizeof path) k->file = strdup(path);
    }
    return k->file;
}

static char *line(char **at) /* the next one, its break cut off */
{
    char *s = *at, *end = s ? strchr(s, '\n') : NULL;
    if (!end) return NULL;
    *end = 0;
    *at = end + 1;
    return s;
}

static void load(Kept *k)
{
    if (k->loaded) return;
    k->loaded = 1;
    size_t len = 0;
    char *data = file_path(k) ? read_file_all(file_path(k), 2 * MOST_BYTES, &len) : NULL, *at = data;
    const char *is = line(&at);
    int64_t now = clock_now_ms() / 1000;
    if (is && !strcmp(is, FILE_IS)) {
        const char *head, *text;
        List **end = &k->lists;
        while ((head = line(&at)) && (text = line(&at))) {
            char whose[41], key[201];
            long long when;
            if (sscanf(head, "%40[0-9a-f] %lld %200s", whose, &when, key) != 3 || strlen(whose) != 40 || !plain(key)) continue;
            if (now - when > TOO_OLD_S) continue; /* (one from tomorrow is good: the TV's clock may not be set yet) */
            List *l = calloc(1, sizeof *l);
            if (!l || !(l->key = strdup(key)) || !(l->text = strdup(text))) {
                if (l) free(l->key);
                free(l);
                break;
            }
            l->kept = k;
            memcpy(l->whose, whose, sizeof whose);
            l->at = when;
            *end = l;
            end = &l->next;
        }
    }
    free(data);
    trim(k);
}

struct Write {
    Write *next;
    Kept *kept; /* NULL: it's gone */
    char *path, *text;
    size_t len;
    int failed;
    int forgotten; /* someone signed out meanwhile: it mustn't stay */
};

static void write_run(WorkTask *task, void *ctx)
{
    Write *w = ctx;
    (void)task;
    w->failed = write_file_atomic(w->path, w->text, w->len, 0600) != 0;
}

static void write_done(Loop *loop, void *ctx, int cancelled)
{
    Write *w = ctx;
    (void)loop;
    if (w->failed && !cancelled) log_msg("top shelf: %s not written", w->path);
    if (w->forgotten) unlink(w->path);
    Kept *k = w->kept;
    if (k) {
        for (Write **p = &k->writes; *p; p = &(*p)->next) {
            if (*p != w) continue;
            *p = w->next;
            break;
        }
        if (k->write == w) {
            k->write = NULL;
            if (k->dirty) write_later(k);
        }
    }
    free(w->path);
    free(w->text);
    free(w);
}

static void write_out(Kept *k)
{
    if (!file_path(k)) return;
    size_t cap = sizeof FILE_IS + 1;
    for (const List *l = k->lists; l; l = l->next)
        if (l->text && plain(l->key)) cap += strlen(l->text) + strlen(l->key) + 80;
    Write *w = calloc(1, sizeof *w);
    if (w) w->path = strdup(k->file), w->text = malloc(cap);
    if (!w || !w->path || !w->text) {
        if (w) free(w->path), free(w->text);
        free(w);
        return;
    }
    w->len = (size_t)snprintf(w->text, cap, FILE_IS "\n");
    for (const List *l = k->lists; l; l = l->next)
        if (l->text && plain(l->key))
            w->len += (size_t)snprintf(w->text + w->len, cap - w->len, "%s %lld %s\n%s\n", l->whose, (long long)l->at, l->key, l->text);
    k->dirty = 0;
    k->wrote = monotonic_ms();
    if (work_submit(k->o.work, write_run, write_done, w)) {
        w->kept = k;
        w->next = k->writes;
        k->writes = k->write = w;
    } else { /* (stopping, or no memory: the next change tries again) */
        k->dirty = 1;
        write_done(k->o.loop, w, 1);
    }
}

static void write_now(Loop *loop, void *ctx)
{
    Kept *k = ctx;
    (void)loop;
    k->write_timer = 0;
    if (!k->write) write_out(k);
}

static void write_later(Kept *k)
{
    k->dirty = 1;
    if (k->write_timer || k->write || !k->o.work) return;
    int64_t rest = k->wrote ? k->wrote + k->o.write_ms - monotonic_ms() : 0;
    int soon = k->o.write_ms < SOON_MS ? k->o.write_ms : SOON_MS;
    k->write_timer = loop_timer_add(k->o.loop, rest > soon ? rest : soon, 0, write_now, k);
}

/* ------------------------------------------------------------------ asking, and answers */

static void on_retry(Loop *loop, void *ctx)
{
    List *l = ctx;
    (void)loop;
    l->retry = 0;
    if (l->number) return;
    l->alone = 1;
    ask(l);
}

/* It couldn't be had, or not a new one: again after a while, with nobody asking. The TV's network may not be up yet, minutes after a
 * power cut or a wake from standby, and nobody has to come back to Home+ once it is. Someone who does begins the waits anew. */
static void retry_later(List *l)
{
    Kept *k = l->kept;
    int first = k->o.retry_ms, starting = monotonic_ms() - k->started < k->o.starting_ms;
    l->wait = !l->alone || starting ? first : l->wait < RETRY_MOST / 2 * first ? 2 * l->wait : RETRY_MOST * first;
    no_retry(l);
    l->retry = loop_timer_add(k->o.loop, l->wait, 0, on_retry, l);
}

static void ask(List *l)
{
    Kept *k = l->kept;
    no_retry(l);
    if (!++k->numbers) ++k->numbers;
    l->number = k->numbers;
    l->asked = monotonic_ms();
    k->o.ask(l->key, l->number, k->o.ctx);
}

static void tell_waiters(List *l, const char *text)
{
    while (l->waiters) {
        Waiter *w = l->waiters;
        l->waiters = w->next;
        w->cb(text ? cJSON_Parse(text) : NULL, w->ctx);
        free(w);
    }
}

void kept_get(Kept *k, const char *key, KeptCb cb, void *ctx)
{
    load(k);
    List *l = find(k, key);
    if (!l) l = list_new(k, key);
    if (!l) {
        cb(NULL, ctx);
        return;
    }
    l->wanted = monotonic_ms();
    l->alone = 0;
    char whose[41] = "";
    k->o.whose(key, whose, k->o.ctx);
    if (strcmp(l->whose, whose)) { /* another account's, or in another language: its answer isn't this one's */
        drop_text(l);
        memcpy(l->whose, whose, sizeof whose);
        l->number = 0;
        l->asked = 0;
    }
    if (!l->text) {
        Waiter *w = calloc(1, sizeof *w), **end = &l->waiters;
        if (!w) {
            cb(NULL, ctx);
            return;
        }
        w->cb = cb;
        w->ctx = ctx;
        while (*end) end = &(*end)->next;
        *end = w;
        if (!l->number) l->again = 0, ask(l);
    } else {
        if (!l->number && (!l->asked || monotonic_ms() - l->asked >= k->o.again_ms)) {
            l->giving = 1;
            ask(l);
            l->giving = 0;
        } else if (!l->number && l->wait) { /* (asked for just now, in vain) */
            retry_later(l);
        }
        cJSON *answer = l->text ? cJSON_Parse(l->text) : NULL;
        if (!answer) drop_text(l); /* (a file someone changed) */
        l->gave_part = !answer;
        cb(answer, ctx);
    }
    trim(k);
}

cJSON *kept_look(Kept *k, const char *key)
{
    load(k);
    const List *l = look(k, key);
    if (!l || !l->text) return NULL;
    char whose[41] = "";
    k->o.whose(key, whose, k->o.ctx);
    return strcmp(l->whose, whose) ? NULL : cJSON_Parse(l->text);
}

void kept_answer(Kept *k, const char *key, unsigned number, cJSON *answer, int whole)
{
    List *l = look(k, key);
    if (!l || !number || l->number != number) { /* (asked for one that isn't wanted any more) */
        cJSON_Delete(answer);
        return;
    }
    l->number = 0;
    char whose[41] = "";
    k->o.whose(key, whose, k->o.ctx);
    if (strcmp(l->whose, whose)) { /* it changed under way: this may be of the one before */
        int shown = l->text != NULL || l->gave_part;
        drop_text(l);
        l->gave_part = 0;
        memcpy(l->whose, whose, sizeof whose);
        if (!l->waiters || l->again++ < 2) {
            cJSON_Delete(answer);
            if (l->waiters) ask(l);
            else if (shown && !l->giving) k->o.changed(key, k->o.ctx); /* its server has signed it out, say */
            return;
        }
        whole = 0; /* (it keeps changing: they've waited long enough) */
    }
    char *text = answer ? cJSON_PrintUnformatted(answer) : NULL;
    cJSON_Delete(answer);
    if (!text) whole = 0;

    int waited = l->waiters != NULL, given = l->text != NULL || l->gave_part;
    if (whole) {
        int other = !l->text || strcmp(l->text, text) != 0;
        int64_t now = clock_now_ms() / 1000;
        l->failing = 0;
        if (whole != KEPT_LAST) l->wait = 0;
        if (other) {
            free(l->text);
            l->text = strdup(text);
        }
        if (other || now - l->at > 24 * 3600) write_later(k); /* (one that stays the same is still of today) */
        l->at = now;
        l->gave_part = 0;
        tell_waiters(l, text);
        if (other && given && !waited && !l->giving) k->o.changed(key, k->o.ctx);
    } else {
        int64_t now = monotonic_ms();
        if (!l->failing) l->failing = now;
        if (waited) l->gave_part = 1;
        tell_waiters(l, text);
        /* its server is off, or gone. (Only as someone wants it: none leaves the screen because it was asked for by itself.) */
        if (l->text && !l->alone && now - l->failing >= k->o.failing_ms) {
            drop_text(l);
            l->gave_part = 1;
            if (!l->giving) k->o.changed(key, k->o.ctx);
        }
    }
    if (whole != 1 && !l->number && monotonic_ms() - l->wanted < k->o.failing_ms) retry_later(l);
    free(text);
}

void kept_again(Kept *k, const char *begins)
{
    for (List *l = k->lists; l; l = l->next)
        if (!strncmp(l->key, begins, strlen(begins))) l->asked = 0;
}

static void drop_file(Kept *k, const char *file)
{
    for (Write *w = k->writes; w; w = w->next)
        if (!strcmp(w->path, file)) w->forgotten = 1;
    unlink(file);
}

void kept_drop(Kept *k, const char *file)
{
    if (file_path(k) && !strcmp(k->file, file)) kept_forget(k);
    else drop_file(k, file);
}

void kept_move(Kept *k, const char *file)
{
    if (k->write_timer) loop_timer_cancel(k->o.loop, k->write_timer), k->write_timer = 0;
    if (k->dirty && k->o.work) write_out(k);
    k->write = NULL; /* (it goes on by itself) */
    List *were = k->lists;
    k->lists = NULL;
    k->loaded = 0;
    k->dirty = 0;
    k->wrote = 0;
    free(k->file);
    k->file = file ? strdup(file) : NULL;
    k->o.file = NULL;
    for (List *l = were; l; l = l->next) {
        while (l->waiters) {
            Waiter *w = l->waiters;
            l->waiters = w->next;
            kept_get(k, l->key, w->cb, w->ctx);
            free(w);
        }
    }
    while (were) {
        List *l = were;
        were = l->next;
        list_free(l);
    }
}

void kept_forget(Kept *k)
{
    k->loaded = 1; /* (what's in the file goes with it) */
    for (List *l = k->lists; l; l = l->next) {
        drop_text(l);
        no_retry(l);
        l->gave_part = 0;
        l->asked = 0;
        l->number = 0;
    }
    if (k->write_timer) loop_timer_cancel(k->o.loop, k->write_timer), k->write_timer = 0;
    k->dirty = 0;
    if (file_path(k)) drop_file(k, k->file);
    for (List *l = k->lists; l; l = l->next)
        if (l->waiters) ask(l);
}

/* ------------------------------------------------------------------ lifecycle */

Kept *kept_new(const KeptOpts *o)
{
    Kept *k = calloc(1, sizeof *k);
    if (!k) return NULL;
    k->o = *o;
    if (!k->o.again_ms) k->o.again_ms = AGAIN_MS;
    if (!k->o.retry_ms) k->o.retry_ms = RETRY_MS;
    if (!k->o.starting_ms) k->o.starting_ms = STARTING_MS;
    if (!k->o.failing_ms) k->o.failing_ms = FAILING_MS;
    if (!k->o.write_ms) k->o.write_ms = WRITE_MS;
    k->started = monotonic_ms();
    return k;
}

void kept_free(Kept *k)
{
    if (!k) return;
    if (k->write_timer) loop_timer_cancel(k->o.loop, k->write_timer);
    for (Write *w = k->writes; w; w = w->next) w->kept = NULL;
    k->o.work = NULL; /* (nothing more is written) */
    while (k->lists) {
        List *l = k->lists;
        k->lists = l->next;
        l->number = 0;
        tell_waiters(l, NULL);
        list_free(l);
    }
    free(k->file);
    free(k);
}

/* Home+'s service: the last answers of servers elsewhere (what the Top Shelf shows), given at once while they're asked
 * again behind. A list comes in a few tenths of a second or in many, and as the TV starts, its network may not be up
 * yet; the one from last time is right more often than not, and one that isn't is put right as soon as the new one is in. One that
 * couldn't be had is asked for again by itself, less and less often, until nobody has wanted it for ten minutes. They're
 * kept in one file beside config.json as well, for the next start. Only the loop's thread touches any of this. */
#ifndef HOMEPLUS_SVC_KEPT_H
#define HOMEPLUS_SVC_KEPT_H

#include "cJSON.h"
#include "loop.h"
#include "work.h"

typedef struct Kept Kept;

typedef struct {
    Loop *loop;
    WorkPool *work;   /* writes the file; NULL: it isn't written */
    const char *file; /* NULL: "top-shelf" beside config.json */
    /* Asks for the answer to key. It comes back through kept_answer(), once, with the same number; also before this returns. */
    void (*ask)(const char *key, unsigned number, void *ctx);
    /* What the answer to key depends on as it is now (an account, the language, a setting), as a SHA-1: with another,
     * the one kept isn't an answer any more. */
    void (*whose)(const char *key, char sha1[41], void *ctx);
    /* The answer to key is another than the one last given, or isn't anyone's any more. */
    void (*changed)(const char *key, void *ctx);
    void *ctx;
    /* for the tests, in ms (0: as kept.c has them) */
    int again_ms, retry_ms, starting_ms, failing_ms, write_ms;
} KeptOpts;

Kept *kept_new(const KeptOpts *opts);
void kept_free(Kept *k); /* (those who still wait get NULL) */

/* The answer to key: the one kept at once, or else the one asked for now, once it's in. The callback is called once and frees
 * what it's given; NULL if there's none. */
typedef void (*KeptCb)(cJSON *answer, void *ctx);
void kept_get(Kept *k, const char *key, KeptCb cb, void *ctx);

/* The answer kept, to be freed; NULL if there's none. Nobody is asked. */
cJSON *kept_look(Kept *k, const char *key);

/* An answer (taken over). whole: 0 if something it's made of couldn't be had: it's given to those who wait for one, and
 * doesn't take the place of one that was whole. KEPT_LAST if nothing is missing, but a server that couldn't be asked is in it
 * with its last list: that one does. Either is asked for again by itself. */
#define KEPT_LAST 2
void kept_answer(Kept *k, const char *key, unsigned number, cJSON *answer, int whole);

/* There's news of every answer whose key begins so: the next one who wants it has it asked for first, however lately it was. */
void kept_again(Kept *k, const char *begins);

/* Someone signed out: nothing stays, and the file goes at once (its pictures' addresses can have a server's token). */
void kept_forget(Kept *k);

/* Another person's lists, from their file (NULL: "top-shelf" beside config.json): those here are written to theirs first. Whoever
 * waits for one gets the other person's. */
void kept_move(Kept *k, const char *file);
/* The lists in that file go for good, those on their way to it too. */
void kept_drop(Kept *k, const char *file);

#endif /* HOMEPLUS_SVC_KEPT_H */

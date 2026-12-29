/* service/src/kept.c: the last answers of servers elsewhere, given at once while they're asked again */
#include "kept.h"
#include "loop.h"
#include "util.h"
#include "work.h"

#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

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

/* ------------------------------------------------------------------ whoever is asked, and whoever asks */

static struct {
    Kept *kept;
    int asks;            /* how many times, */
    int64_t at[40];      /* and when */
    unsigned number;     /* the last question's */
    char key[64];
    char whose[41];
    const char *at_once; /* the answer that comes before the question is over; NULL: it comes later */
    int whole;
    int changes;
    char changed[64];
    int starting_ms;     /* for the next start(); 0: as kept.c has it */
} T;

static void ask(const char *key, unsigned number, void *ctx)
{
    (void)ctx;
    if (T.asks < (int)(sizeof T.at / sizeof *T.at)) T.at[T.asks] = monotonic_ms();
    T.asks++;
    T.number = number;
    snprintf(T.key, sizeof T.key, "%s", key);
    if (T.at_once) kept_answer(T.kept, key, number, cJSON_Parse(T.at_once), T.whole);
}

static void whose(const char *key, char sha1[41], void *ctx)
{
    (void)key;
    (void)ctx;
    memcpy(sha1, T.whose, 41);
}

static void changed(const char *key, void *ctx)
{
    (void)ctx;
    T.changes++;
    snprintf(T.changed, sizeof T.changed, "%s", key);
}

static void account(char c) /* whose the answers are now */
{
    memset(T.whose, c, 40);
    T.whose[40] = 0;
}

typedef struct {
    int n;
    char text[256];
} Got;

static void got(cJSON *answer, void *ctx)
{
    Got *g = ctx;
    char *s = answer ? cJSON_PrintUnformatted(answer) : NULL;
    g->n++;
    snprintf(g->text, sizeof g->text, "%s", s ? s : "nothing");
    free(s);
    cJSON_Delete(answer);
}

static Got get(const char *key)
{
    static Got any[256]; /* (one that has to wait is answered after this returns) */
    static size_t i;
    Got *g = &any[i++ % 256];
    *g = (Got){ 0 };
    kept_get(T.kept, key, got, g);
    return *g;
}

/* a list that waits is answered; one given at once is, with nothing waiting */
static int is(Got g, const char *want) { return g.n == 1 && !strcmp(g.text, want); }

static void answer(const char *json, int whole) { kept_answer(T.kept, T.key, T.number, json ? cJSON_Parse(json) : NULL, whole); }

static void start(Loop *loop, WorkPool *work, const char *file, int again_ms, int retry_ms, int failing_ms, int write_ms)
{
    T.asks = T.changes = 0;
    T.at_once = NULL;
    T.kept = kept_new(&(KeptOpts){ .loop = loop, .work = work, .file = file, .ask = ask, .whose = whose, .changed = changed,
                                   .again_ms = again_ms, .retry_ms = retry_ms, .failing_ms = failing_ms, .write_ms = write_ms,
                                   .starting_ms = T.starting_ms });
}

static void wait_ms(Loop *loop, int ms)
{
    int64_t end = monotonic_ms() + ms;
    while (monotonic_ms() < end) loop_step(loop, 5);
}

#define UNTIL(cond) for (int64_t end_ = monotonic_ms() + 5000; !(cond) && monotonic_ms() < end_;) loop_step(loop, 5)

/* ------------------------------------------------------------------ */

static void test_given_at_once(Loop *loop)
{
    start(loop, NULL, "/nonexistent/lists", 60, 100000, 100000, 100000);
    account('a');
    Got one = { 0 }, two = { 0 };
    kept_get(T.kept, "films", got, &one);
    kept_get(T.kept, "films", got, &two);
    CHECK(!one.n && !two.n && T.asks == 1, "nothing is kept: both wait, for one question");
    answer("[1]", 1);
    CHECK(is(one, "[1]") && is(two, "[1]") && !T.changes, "both have it, and nothing changed");
    CHECK(is(get("films"), "[1]") && T.asks == 1, "it's kept, and not asked for again at once");
    wait_ms(loop, 80);
    CHECK(is(get("films"), "[1]") && T.asks == 2, "a while later it's given at once, and asked for behind");
    answer("[1]", 1);
    CHECK(!T.changes, "the same again: no news");
    wait_ms(loop, 80);
    get("films");
    unsigned old = T.number;
    answer("[2]", 1);
    CHECK(T.changes == 1 && !strcmp(T.changed, "films"), "another list: that's news");
    kept_answer(T.kept, "films", old, cJSON_Parse("[3]"), 1);
    CHECK(is(get("films"), "[2]") && T.changes == 1 && T.asks == 3, "the new one is given, and a question is answered once");

    /* answered before the question is over (its module had it): the new one is given, without a word */
    wait_ms(loop, 80);
    T.at_once = "[4]", T.whole = 1;
    CHECK(is(get("films"), "[4]") && T.changes == 1, "what's at hand is given at once");
    /* the module says itself that its list changed: asked for however lately it was */
    T.at_once = "[5]";
    CHECK(is(get("films"), "[4]"), "(not yet)");
    kept_again(T.kept, "fil");
    CHECK(is(get("films"), "[5]") && T.changes == 1, "after news of it, it's asked for first");
    T.at_once = "[]";
    kept_again(T.kept, "films");
    CHECK(is(get("films"), "[]"), "an empty list that's whole is a list");
    kept_free(T.kept);
}

static void test_not_whole(Loop *loop)
{
    start(loop, NULL, "/nonexistent/lists", 10, 60, 150, 100000);
    account('a');
    Got g = { 0 };
    kept_get(T.kept, "films", got, &g);
    answer("[]", 0);
    CHECK(is(g, "[]") && !T.changes, "something couldn't be asked: they have what there is");
    UNTIL(T.asks == 2);
    CHECK(T.asks == 2, "as the TV starts it's tried again by itself");
    answer("[1]", 1);
    CHECK(T.changes == 1 && is(get("films"), "[1]"), "and once it's there, that's news");
    wait_ms(loop, 20);
    get("films");
    answer("[]", 0);
    CHECK(T.changes == 1 && is(get("films"), "[1]"), "a whole one isn't given up for one that isn't");
    kept_free(T.kept);

    /* a server that's gone: its list is given for a while, then no more */
    T.whole = 0;
    start(loop, NULL, "/nonexistent/lists", 10, 20, 150, 100000);
    get("films");
    answer("[1]", 1);
    T.at_once = "[]";
    wait_ms(loop, 20);
    CHECK(is(get("films"), "[1]"), "its server doesn't answer: the last one");
    wait_ms(loop, 60);
    CHECK(is(get("films"), "[1]") && !T.changes, "...still");
    kept_free(T.kept);
}

/* "films" is there, and can't be had again: asked for once more, in vain */
static void goes_missing(Loop *loop, int failing_ms)
{
    start(loop, NULL, "/nonexistent/lists", 100000, 20, failing_ms, 100000);
    account('a');
    T.at_once = "[1]", T.whole = 1;
    get("films");
    T.at_once = "[]", T.whole = 0;
    kept_again(T.kept, "films");
    CHECK(is(get("films"), "[1]") && T.asks == 2, "it can't be had again: the last one");
}

static int stays(void) /* ...where it's shown, with nobody asked */
{
    cJSON *there = kept_look(T.kept, "films");
    int is_there = there != NULL && !T.changes;
    cJSON_Delete(there);
    return is_there;
}

/* The network may be up late, after a power cut or a wake from standby, and nobody goes back to Home+ just then: a list that couldn't
 * be had is asked for again by itself, for as long as someone has wanted it lately */
static void test_by_itself(Loop *loop)
{
    goes_missing(loop, 100000);
    int64_t from = monotonic_ms();
    UNTIL(T.asks == 32);
    CHECK(T.asks == 32 && monotonic_ms() - from < 2500, "as the TV starts, as soon each time (30 in %d ms)", (int)(monotonic_ms() - from));
    kept_free(T.kept);

    T.starting_ms = 1; /* (it has been on for a while from here on) */
    goes_missing(loop, 100000);
    UNTIL(T.asks == 11);
    CHECK(T.asks == 11, "later as well, and never after much longer (%d)", T.asks);
    static const int WAITS[] = { 20, 40, 80, 120, 120 };
    for (int i = 0; T.asks == 11 && i < 5; i++)
        CHECK(T.at[i + 2] - T.at[i + 1] >= WAITS[i] - 5, "but after longer each time (%d: %d ms)", i, (int)(T.at[i + 2] - T.at[i + 1]));

    int64_t soonest = 100000; /* (of three: this computer may be busy) */
    for (int i = 0; i < 3; i++) {
        int asks = T.asks;
        from = monotonic_ms();
        CHECK(is(get("films"), "[1]") && T.asks == asks, "someone's back, and it was asked for just now");
        UNTIL(T.asks > asks);
        if (monotonic_ms() - from < soonest) soonest = monotonic_ms() - from;
        UNTIL(T.asks > asks + 3); /* (the longest wait is next) */
    }
    CHECK(soonest < 100, "it's asked for again as soon as at first (%d ms)", (int)soonest);
    CHECK(stays(), "all that time the last one stays");
    T.at_once = "[2]", T.whole = 1;
    UNTIL(T.changes);
    CHECK(T.changes == 1 && !strcmp(T.changed, "films") && is(get("films"), "[2]"), "until it's there: whoever shows it is told");
    int asks = T.asks;
    wait_ms(loop, 300);
    CHECK(T.asks == asks, "and that's the end of it");
    kept_free(T.kept);

    /* nobody wants it any more */
    goes_missing(loop, 150);
    do asks = T.asks, wait_ms(loop, 300); /* (more than the longest wait) */
    while (T.asks > asks && asks < 20);
    CHECK(asks > 2, "it was asked for again (%d)", asks);
    CHECK(T.asks == asks, "nobody has wanted it for a while: it's left alone");
    CHECK(stays(), "but doesn't leave the screen for that");
    CHECK(is(get("films"), "[1]") && T.asks == asks, "someone wants it, and it was asked for just now");
    UNTIL(T.asks > asks);
    CHECK(T.asks > asks, "so it's asked for again");
    kept_again(T.kept, "films");
    CHECK(is(get("films"), "nothing"), "one that's still not there when it's wanted goes, as its server may be gone for good");
    kept_free(T.kept);

    /* a server that can't be asked, there with its last list beside another's new one: as good as whole till there's a new one */
    goes_missing(loop, 100000);
    T.at_once = "[1,2]", T.whole = KEPT_LAST;
    UNTIL(T.changes);
    asks = T.asks;
    UNTIL(T.asks > asks + 1);
    CHECK(T.asks > asks + 1, "it's asked for again by itself");
    CHECK(T.changes == 1 && is(get("films"), "[1,2]"), "nothing's missing, so it's shown, and the same again is no news");
    asks = T.asks;
    T.whole = 1;
    UNTIL(T.asks > asks);
    wait_ms(loop, 300);
    CHECK(T.asks == asks + 1 && T.changes == 1, "until it's all of now");
    kept_free(T.kept);
    goes_missing(loop, 50);
    T.at_once = "[1,2]", T.whole = KEPT_LAST;
    UNTIL(T.changes);
    wait_ms(loop, 100);
    kept_again(T.kept, "films");
    CHECK(is(get("films"), "[1,2]") && T.changes == 1, "it doesn't go, however long that takes");
    kept_free(T.kept);

    /* wanted while it's being asked for: that counts as asked for them */
    goes_missing(loop, 100);
    T.at_once = NULL;
    asks = T.asks;
    UNTIL(T.asks > asks);
    wait_ms(loop, 110);
    answer("[]", 0);
    CHECK(stays(), "nobody wanted it since: it stays");
    kept_free(T.kept);
    goes_missing(loop, 100);
    T.at_once = NULL;
    asks = T.asks;
    UNTIL(T.asks > asks);
    wait_ms(loop, 110);
    CHECK(is(get("films"), "[1]") && T.asks == asks + 1, "(on its way already)");
    answer("[]", 0);
    CHECK(T.changes == 1 && !kept_look(T.kept, "films"), "someone did: it goes");
    kept_free(T.kept);

    /* signed out, or signed in as another, while it waits */
    goes_missing(loop, 100000);
    kept_forget(T.kept);
    asks = T.asks;
    wait_ms(loop, 200);
    CHECK(T.asks == asks, "signed out: that account's list isn't asked for again");
    kept_free(T.kept);
    goes_missing(loop, 100000);
    account('b');
    UNTIL(T.changes);
    CHECK(T.changes == 1 && !kept_look(T.kept, "films"), "another account: whoever shows the list of the one before is told");
    asks = T.asks;
    wait_ms(loop, 200);
    CHECK(T.asks == asks, "who asks for their own");
    kept_free(T.kept);
    T.starting_ms = 0;
}

static void test_whose(Loop *loop)
{
    start(loop, NULL, "/nonexistent/lists", 100000, 100000, 100000, 100000);
    account('a');
    Got a = { 0 }, b = { 0 };
    kept_get(T.kept, "films", got, &a);
    answer("[\"a\"]", 1);
    account('b');
    kept_get(T.kept, "films", got, &b);
    CHECK(!b.n && T.asks == 2, "another account: it doesn't see the list of the one before");
    answer("[\"b\"]", 1);
    CHECK(is(b, "[\"b\"]"), "it gets its own");

    /* signed in as another while the question was under way */
    a = b = (Got){ 0 };
    account('c');
    kept_get(T.kept, "films", got, &a);
    unsigned of_c = T.number;
    account('d');
    kept_get(T.kept, "films", got, &b);
    CHECK(T.asks == 4 && T.number != of_c, "it's asked for anew");
    kept_answer(T.kept, "films", of_c, cJSON_Parse("[\"c\"]"), 1);
    CHECK(!a.n && !b.n, "an answer for the account before is nobody's");
    answer("[\"d\"]", 1);
    CHECK(is(a, "[\"d\"]") && is(b, "[\"d\"]"), "those who wait have the one of now");
    a = (Got){ 0 };
    account('e');
    kept_get(T.kept, "films", got, &a);
    account('f');
    answer("[\"e?\"]", 1);
    CHECK(!a.n && T.asks == 6, "nobody asked since: the answer isn't trusted, and it's asked for again");
    answer("[\"f\"]", 1);
    CHECK(is(a, "[\"f\"]") && is(get("films"), "[\"f\"]"), "until it's of the account it's for");
    a = (Got){ 0 };
    kept_forget(T.kept);
    for (int i = 0; i < 5 && !a.n; i++) {
        if (!i) kept_get(T.kept, "films", got, &a);
        account((char)('0' + i));
        answer("[\"?\"]", 1);
    }
    CHECK(is(a, "[\"?\"]"), "one that never settles is still answered");
    int asks = T.asks;
    get("films");
    CHECK(T.asks > asks, "but not kept");

    /* its server signs it out as it's asked, behind the list on show */
    account('g');
    get("films");
    answer("[\"g\"]", 1);
    kept_again(T.kept, "films");
    CHECK(is(get("films"), "[\"g\"]"), "on show, and asked for again");
    cJSON *there = kept_look(T.kept, "films");
    CHECK(cJSON_GetArraySize(there) == 1 && !kept_look(T.kept, "series"), "it can be looked at");
    cJSON_Delete(there);
    int changes = T.changes;
    account('0');
    CHECK(!kept_look(T.kept, "films"), "not by another account");
    answer("[]", 1);
    CHECK(T.changes == changes + 1, "whoever shows it is told");
    asks = T.asks;
    kept_get(T.kept, "films", got, &b);
    CHECK(T.asks == asks + 1, "and it's gone");
    kept_free(T.kept);
}

/* the one thread of a pool does nothing else until it may */
static void hold(WorkTask *task, void *ctx)
{
    (void)task;
    while (!atomic_load((atomic_int *)ctx)) usleep(1000);
}

static void held(Loop *loop, void *ctx, int cancelled) { (void)loop, (void)ctx, (void)cancelled; }

static char *file_text(const char *path)
{
    char *s = read_file_all(path, 1 << 20, NULL);
    return s ? s : strdup("");
}

static int has(const char *path, const char *what)
{
    char *s = file_text(path);
    int yes = strstr(s, what) != NULL;
    free(s);
    return yes;
}

static void put(const char *path, const char *text)
{
    CHECK(!write_file_atomic(path, text, strlen(text), 0600), "%s is written", path);
}

static void test_file(Loop *loop, WorkPool *work, const char *dir)
{
    char path[300], text[600];
    snprintf(path, sizeof path, "%s/lists", dir);
    start(loop, work, path, 100000, 100000, 100000, 20);
    account('a');
    get("films");
    answer("[{\"name\":\"Caf\\u00e9\\nNoir\"}]", 1);
    get("app:one");
    answer("{\"kind\":\"popular\"}", 1);
    get("not a key\nfor a line");
    answer("[3]", 1);
    UNTIL(has(path, "popular"));
    struct stat st;
    CHECK(!stat(path, &st) && (st.st_mode & 0777) == 0600, "the file is written, for its owner alone");
    CHECK(has(path, "films") && !has(path, "[3]"), "with each answer whose key can stand in it");
    kept_free(T.kept);

    /* the next start */
    start(loop, work, path, 100000, 100000, 100000, 20);
    Got g = get("films");
    CHECK(is(g, "[{\"name\":\"Café\\nNoir\"}]") && T.asks == 1, "the next start gives it at once, and asks: %s", g.text);
    answer("[1]", 1);
    CHECK(T.changes == 1, "and has news when it's another");
    CHECK(is(get("app:one"), "{\"kind\":\"popular\"}"), "the others too");
    UNTIL(has(path, "[1]"));
    CHECK(has(path, "[1]") && !has(path, "Caf") && has(path, "popular"), "the file follows");
    kept_forget(T.kept);
    CHECK(access(path, F_OK) != 0, "signed out: the file is gone, before anything else happens");
    get("films");
    answer("[2]", 1);
    UNTIL(has(path, "[2]"));
    CHECK(has(path, "[2]") && !has(path, "popular"), "the next has what's new alone");
    kept_free(T.kept);

    /* before a list of the last start is even asked for */
    start(loop, work, path, 100000, 100000, 100000, 20);
    kept_forget(T.kept);
    CHECK(access(path, F_OK) != 0 && !is(get("films"), "[2]"), "nor does one from the start before stay");
    kept_free(T.kept);

    /* while it's being written */
    atomic_int go = 0;
    WorkPool *one = work_pool_new(loop, 1);
    work_submit(one, hold, held, &go);
    start(loop, one, path, 100000, 100000, 100000, 20);
    get("films");
    answer("[3]", 1);
    wait_ms(loop, 60);
    kept_forget(T.kept);
    atomic_store(&go, 1);
    for (int i = 0; i < 1000 && access(path, F_OK) != 0; i++) usleep(5000);
    CHECK(has(path, "[3]"), "(a write that was under way)");
    UNTIL(access(path, F_OK) != 0);
    CHECK(access(path, F_OK) != 0, "is undone");
    kept_free(T.kept);
    work_pool_free(one);

    /* another account's; one too old, or from tomorrow (the clock isn't set yet as the TV starts); a file cut short, or that isn't one */
    long long now = clock_now_ms() / 1000;
    char a[41];
    memset(a, 'a', 40), a[40] = 0;
    static const struct { const char *is; int days; const char *whose, *end; int kept; const char *json; } FILES[] = {
        { "Home+ lists 1", 1, "a", "\n", 1 },
        { "Home+ lists 1", 31, "a", "\n", 0 },
        { "Home+ lists 1", -2, "a", "\n", 1 },
        { "Home+ lists 1", 1, "b", "\n", 0 },
        { "Home+ lists 1", 1, "a", "", 0 },
        { "Home+ lists 2", 1, "a", "\n", 0 },
        { "Home+ lists 1", 1, "a", "\n", 0, "[1" },
        { "", 1, "a", "\n", 0 },
    };
    for (size_t i = 0; i < sizeof FILES / sizeof *FILES; i++) {
        char w[41];
        memset(w, *FILES[i].whose, 40), w[40] = 0;
        snprintf(text, sizeof text, "%s\n%s %lld films\n%s%s", FILES[i].is, w, now - FILES[i].days * 24LL * 3600,
                 FILES[i].json ? FILES[i].json : "[1]", FILES[i].end);
        put(path, text);
        start(loop, NULL, path, 100000, 100000, 100000, 20);
        account('a');
        g = get("films");
        CHECK(T.asks == 1 && (FILES[i].kept ? is(g, "[1]") : !g.n || is(g, "nothing")), "file %zu: %d, %s", i, g.n, g.text);
        kept_free(T.kept);
    }

    /* it's written once a while, however often a list changes, and a write under way as it all ends is no harm */
    unlink(path);
    start(loop, work, path, 0, 100000, 100000, 60);
    for (int i = 0; i < 20; i++) {
        snprintf(text, sizeof text, "[%d]", i);
        T.at_once = text, T.whole = 1;
        kept_again(T.kept, "");
        get("films");
    }
    CHECK(access(path, F_OK) != 0, "not at every change");
    UNTIL(has(path, "[19]"));
    CHECK(has(path, "[19]"), "but a little later, with the last");
    T.at_once = "[20]";
    kept_again(T.kept, "");
    get("films");
    wait_ms(loop, 62);
    kept_free(T.kept);
    wait_ms(loop, 30);
    unlink(path);
}

static void test_limits(Loop *loop)
{
    char key[40];
    start(loop, NULL, "/nonexistent/lists", 100000, 100000, 100000, 100000);
    account('a');
    T.at_once = "[1]", T.whole = 1;
    for (int i = 0; i < 40; i++) {
        snprintf(key, sizeof key, "app:%d", i);
        get(key);
        get("continue");
    }
    int asks = T.asks;
    get("app:39");
    get("continue");
    CHECK(T.asks == asks, "the lately wanted ones are kept");
    get("app:0");
    CHECK(T.asks == asks + 1, "the one wanted longest ago isn't");
    size_t len = 200 * 1024;
    char *big = malloc(len + 3);
    memset(big, 'a', len);
    memcpy(big, "[\"", 2), memcpy(big + len, "\"]", 3);
    T.at_once = big;
    get("big:1"), get("big:2"), get("big:3");
    asks = T.asks;
    get("big:3");
    get("big:2");
    CHECK(T.asks == asks, "nor are more than half a megabyte of them");
    get("big:1");
    CHECK(T.asks == asks + 1, "(the first went)");
    free(big);
    kept_free(T.kept);

    /* everyone who asks is answered, as it ends too */
    start(loop, NULL, "/nonexistent/lists", 0, 0, 0, 0);
    Got g = { 0 };
    kept_get(T.kept, "films", got, &g);
    kept_free(T.kept);
    CHECK(is(g, "nothing"), "one who waits as it ends has no answer, and hears so");
    kept_free(NULL);
}

int main(void)
{
    char dir[] = "/tmp/homeplus-kept-test-XXXXXX";
    if (!mkdtemp(dir)) return 1;
    char log[200];
    snprintf(log, sizeof log, "%s/log", dir);
    log_init(log);
    Loop *loop = loop_new();
    WorkPool *work = work_pool_new(loop, 2);
    test_given_at_once(loop);
    test_not_whole(loop);
    test_by_itself(loop);
    test_whose(loop);
    test_file(loop, work, dir);
    test_limits(loop);
    work_pool_free(work);
    loop_free(loop);
    unlink(log);
    rmdir(dir);
    if (failures) {
        printf("kept_test: %d failure(s)\n", failures);
        return 1;
    }
    printf("kept_test: ok\n");
    return 0;
}
